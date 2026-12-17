// Project の本体。作業用スレッド 1 本で検出・構成・ビルドを順に処理し、結果はすべて Post で持ち主のスレッドへ渡す。
// 公開の状態 (shown_) は、Post の中でだけ書き換える
#include "project/project.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>
#include <thread>

#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"
#include "project/internal.h"

namespace project {

namespace {

using namespace detail;
using Clock = std::chrono::steady_clock;

struct BuildJob {
    std::string target;
    std::function<void(BuildResult)> done;  // 持ち主のスレッドだけが触る
    bool finished = false;                  // 同上
    std::atomic<bool> canceled = false;
};

// 画面側に見せる一式
struct Snapshot {
    State state = State::Detecting;
    bool configureReused = false;
    std::vector<Problem> problems;
    std::vector<Config> configs;
    size_t active = 0;  // configs が空のときは意味を持たない
    std::vector<Target> targets;
    std::vector<TargetInfo> details;
    core::Environment env;
    fs::path compileCommandsDir;
    fs::path cmake;
};

// cmake に渡すもの一式
struct Plan {
    fs::path source, buildDir, compiler;
    std::vector<std::string> args;
    std::string tool;     // これが変わったら --fresh
    bool preset = false;  // プリセットを使うか
    bool autoDir = false;
};

std::wstring lower(std::wstring s) {
    CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
    return s;
}

bool isSourceFile(const fs::path& p) {
    const std::wstring e = lower(p.extension().wstring());
    return e == L".cpp" || e == L".c" || e == L".cc" || e == L".cxx" || e == L".c++";
}

bool contains(const fs::path& dir, const std::wstring& key) {
    std::wstring d = core::pathKey(dir);
    if (!d.ends_with(L'\\')) d += L'\\';
    return key.starts_with(d);
}

// "[3/10] Building CXX object a.obj" の見出しの部分。見出しでなければ空
std::string_view ninjaHeader(std::string_view line) {
    if (!line.starts_with('[')) return {};
    size_t i = 1;
    const auto digits = [&] {
        const size_t from = i;
        while (i < line.size() && line[i] >= '0' && line[i] <= '9') ++i;
        return i > from;
    };
    if (!digits() || i >= line.size() || line[i++] != '/' || !digits()) return {};
    if (!line.substr(i).starts_with("] ")) return {};
    return line.substr(i + 2);
}

bool isIncludeNote(std::string_view line) {
    return line.starts_with("メモ: インクルード ファイル:") || line.starts_with("Note: including file:");
}

void addUnique(std::vector<Diagnostic>& to, const std::vector<Diagnostic>& from) {
    for (const auto& d : from) {
        const bool known = std::any_of(to.begin(), to.end(), [&](const Diagnostic& x) {
            return x.line == d.line && x.col == d.col && x.severity == d.severity && x.code == d.code &&
                   x.message == d.message && x.file == d.file;
        });
        if (!known) to.push_back(d);
    }
}

bool hasError(const std::vector<Diagnostic>& all) {
    return std::any_of(all.begin(), all.end(), [](const Diagnostic& d) { return d.severity == Severity::Error; });
}

Diagnostic makeError(std::string code, std::string message) {
    Diagnostic d;
    d.code = std::move(code);
    d.message = std::move(message);
    return d;
}

class ProjectImpl final : public Project {
public:
    ProjectImpl(const fs::path& path, core::Post post, Events events)
        : post_(std::move(post)), events_(std::move(events)) {
        std::error_code ec;
        fs::path p = fs::absolute(path, ec);
        if (ec) p = path;
        p = p.lexically_normal().make_preferred();
        if (!p.has_filename()) p = p.parent_path();  // 末尾の区切り
        single_ = isSourceFile(p) && !fs::is_directory(p, ec);
        root_ = single_ || fs::is_regular_file(p, ec) ? p.parent_path() : p;
        path_ = single_ ? p : root_;
        shown_.env = core::currentEnvironment();
        if (!single_) {
            watcher_ = std::make_unique<core::DirWatcher>(root_, post_,
                                                          [this](std::vector<fs::path> paths) { onFiles(paths); });
        }
        jobs_.push_back({[this] { refresh(Mode::Check); }, nullptr});
        worker_ = std::thread([this] { work(); });
    }

    ~ProjectImpl() override {
        *alive_ = false;
        watcher_.reset();
        {
            std::lock_guard lock(m_);
            stop_ = true;
        }
        cv_.notify_all();
        worker_.join();
    }

    const fs::path& root() const override { return root_; }
    State state() const override { return shown_.state; }
    bool configureReused() const override { return shown_.configureReused; }
    const std::vector<Problem>& problems() const override { return shown_.problems; }
    const std::vector<Config>& configs() const override { return shown_.configs; }
    const Config* activeConfig() const override {
        return shown_.active < shown_.configs.size() ? &shown_.configs[shown_.active] : nullptr;
    }
    const std::vector<Target>& targets() const override { return shown_.targets; }
    core::Environment environment() const override { return shown_.env; }
    fs::path compileCommandsDir() const override { return shown_.compileCommandsDir; }

    void setActiveConfig(const std::string& id) override {
        const bool known = std::any_of(shown_.configs.begin(), shown_.configs.end(),
                                       [&](const Config& c) { return c.id == id; });
        if (!shown_.configs.empty() && !known) return;
        cancelBuild();                    // 前の構成のビルドを待たずに切り替える
        const int number = ++requested_;  // 動いている構成は、これを見て自分から止まる
        push({[this, id, number] {
                  handled_ = number;
                  selectConfig(id);
              },
              nullptr});
    }

    void reconfigure() override {
        push({[this] {
                  paused_ = false;
                  refresh(Mode::Redetect);
              },
              nullptr});
    }

    void build(const std::string& target, std::function<void(BuildResult)> done) override {
        cancelBuild();
        auto job = std::make_shared<BuildJob>();
        job->target = target;
        job->done = std::move(done);
        currentBuild_ = job;
        push({[this, job] { runBuild(job); }, job});
    }

    void cancelBuild() override {
        const auto job = std::exchange(currentBuild_, nullptr);
        if (!job || job->finished) return;
        job->canceled = true;
        BuildResult r;
        r.canceled = true;
        finish(job, std::move(r));
    }

    std::optional<LaunchSpec> launchSpec(const std::string& name) const override {
        const auto it = std::find_if(shown_.details.begin(), shown_.details.end(),
                                     [&](const TargetInfo& t) { return t.target.name == name; });
        if (it == shown_.details.end() || !activeConfig()) return {};
        return buildLaunchSpec(*it, *activeConfig(), root_, shown_.cmake, shown_.env);
    }

    void prepareRelease(std::function<void(std::optional<fs::path>)> done) override {
        const auto shared = std::make_shared<decltype(done)>(std::move(done));
        Job job{[this, shared] {
                    std::optional<fs::path> dir;
                    try {
                        dir = releaseDir();
                    } catch (const std::exception&) {  // done は必ず呼ぶ
                    }
                    postAlive([shared, dir] {
                        if (*shared) (*shared)(dir);
                    });
                },
                nullptr};
        {
            // まだ始まっていないビルドより先に済ませる (アセンブリ表示を待たせない)
            std::lock_guard lock(m_);
            const auto at =
                std::find_if(jobs_.begin(), jobs_.end(), [](const Job& j) { return j.build != nullptr; });
            jobs_.insert(at, std::move(job));
        }
        cv_.notify_all();
    }

    void inspectCleanup(CleanupKind kind, std::function<void(CleanupPlan)> done) override {
        const auto shared = std::make_shared<decltype(done)>(std::move(done));
        push({[this, kind, shared] {
                  CleanupPlan plan;
                  try {
                      if (kind == CleanupKind::Cache) {
                          if (!configs_.empty() && active_ < configs_.size()) {
                              const fs::path dir = configs_[active_].config.buildDir;
                              std::error_code ec;
                              for (const wchar_t* name : {L"CMakeCache.txt", L"CMakeFiles"}) {
                                  const fs::path p = dir / name;
                                  if (fs::exists(p, ec)) {
                                      plan.bytes += measurePathBytes(p);
                                      plan.targets.push_back(p);
                                  }
                              }
                          }
                      } else if (kind == CleanupKind::BuildFiles) {
                          for (const fs::path& dir : collectRemovableBuildDirs()) {
                              plan.bytes += measurePathBytes(dir);
                              plan.targets.push_back(dir);
                          }
                      } else {
                          plan = planAppCacheCleanup(core::dataDir());
                      }
                  } catch (const std::exception&) {  // done は必ず呼ぶ
                  }
                  postAlive([shared, plan = std::move(plan)]() mutable {
                      if (*shared) (*shared)(std::move(plan));
                  });
              },
              nullptr});
    }

    void clearCache(std::function<void(CleanupResult)> done) override {
        cancelBuild();
        const auto shared = std::make_shared<decltype(done)>(std::move(done));
        push({[this, shared] {
                  CleanupResult result;
                  try {
                      if (!configs_.empty() && active_ < configs_.size()) {
                          const fs::path dir = configs_[active_].config.buildDir;
                          const BuildDirLock lock(dir, [this] { return stop_.load(); }, {}, 200);
                          if (!lock.held()) {
                              result.failures.push_back({dir, core::tr("ほかの処理が使用中です")});
                          } else {
                              removePathTree(dir / L"CMakeCache.txt", result);
                              removePathTree(dir / L"CMakeFiles", result);
                              removeConfigureState(dir);
                          }
                      }
                      paused_ = false;
                      refresh(Mode::Force);
                  } catch (const std::exception& e) {
                      result.failures.push_back({root_, core::ensureUtf8(e.what())});
                  }
                  postAlive([shared, result = std::move(result)]() mutable {
                      if (*shared) (*shared)(std::move(result));
                  });
              },
              nullptr});
    }

    void removeBuildFiles(std::function<void(CleanupResult)> done) override {
        cancelBuild();
        const auto shared = std::make_shared<decltype(done)>(std::move(done));
        push({[this, shared] {
                  CleanupResult result;
                  try {
                      for (const fs::path& dir : collectRemovableBuildDirs()) {
                          const BuildDirLock lock(dir, [this] { return stop_.load(); }, {}, 200);
                          if (!lock.held()) {
                              result.failures.push_back({dir, core::tr("ほかの処理が使用中です")});
                              continue;
                          }
                          removePathTree(dir, result);
                          removeConfigureState(dir);
                          removeDiagnosticsState(dir);
                      }
                      {
                          std::lock_guard lock(m_);
                          checkAt_.reset();
                      }
                      current_.reset();
                      currentDir_.clear();
                      configuredOk_ = false;
                      problems_.clear();
                      failure_.clear();
                      paused_ = true;
                      publish(State::Ready, false);
                  } catch (const std::exception& e) {
                      result.failures.push_back({root_, core::ensureUtf8(e.what())});
                  }
                  postAlive([shared, result = std::move(result)]() mutable {
                      if (*shared) (*shared)(std::move(result));
                  });
              },
              nullptr});
    }

    void clearAppCache(std::function<void(CleanupResult)> done) override {
        cancelBuild();
        const auto shared = std::make_shared<decltype(done)>(std::move(done));
        push({[this, shared] {
                  CleanupResult result;
                  try {
                      if (single_) {
                          for (const fs::path& dir : collectRemovableBuildDirs()) {
                              const BuildDirLock lock(dir, [this] { return stop_.load(); }, {}, 200);
                              if (!lock.held()) {
                                  result.failures.push_back({dir, core::tr("ほかの処理が使用中です")});
                                  continue;
                              }
                              removePathTree(dir, result);
                              removeConfigureState(dir);
                              removeDiagnosticsState(dir);
                          }
                      }
                      const CleanupResult app = cleanAppCache(core::dataDir());
                      result.freedBytes += app.freedBytes;
                      result.failures.insert(result.failures.end(), app.failures.begin(), app.failures.end());
                      if (single_) {
                          {
                              std::lock_guard lock(m_);
                              checkAt_.reset();
                          }
                          current_.reset();
                          currentDir_.clear();
                          configuredOk_ = false;
                          problems_.clear();
                          failure_.clear();
                          paused_ = true;
                          publish(State::Ready, false);
                      }
                  } catch (const std::exception& e) {
                      result.failures.push_back({core::dataDir(), core::ensureUtf8(e.what())});
                  }
                  postAlive([shared, result = std::move(result)]() mutable {
                      if (*shared) (*shared)(std::move(result));
                  });
              },
              nullptr});
    }

private:
    enum class Mode {
        Check,     // 変わっていれば構成し直す
        Force,     // 必ず構成し直す
        Redetect,  // 道具の検出からやり直す
    };
    struct Job {
        std::function<void()> run;
        std::shared_ptr<BuildJob> build;
    };

    // ---- どちらのスレッドからも使う ----

    void push(Job job) {
        {
            std::lock_guard lock(m_);
            jobs_.push_back(std::move(job));
        }
        cv_.notify_all();
    }

    template <class F>
    void postAlive(F f) {
        post_([alive = alive_, f = std::move(f)]() mutable {
            if (*alive) f();
        });
    }

    void finish(const std::shared_ptr<BuildJob>& job, BuildResult result) {
        postAlive([job, result = std::move(result)]() mutable {
            if (job->finished) return;
            job->finished = true;
            const auto done = std::move(job->done);
            job->done = nullptr;
            if (done) done(std::move(result));
        });
    }

    void scheduleCheck() {
        {
            std::lock_guard lock(m_);
            checkAt_ = Clock::now() + std::chrono::milliseconds(300);
        }
        cv_.notify_all();
    }

    // ---- 持ち主のスレッド ----

    void onFiles(const std::vector<fs::path>& paths) {
        bool relevant = paths.empty();  // 取りこぼし
        for (const fs::path& p : paths) {
            if (relevant) break;
            const std::wstring name = lower(p.filename().wstring());
            const bool byName = name == L"cmakelists.txt" || name.ends_with(L".cmake") ||
                                name == L"cmakepresets.json" || name == L"cmakeuserpresets.json";
            if (!byName && !watchedNames_.contains(name)) continue;
            const std::wstring key = core::pathKey(root_ / p);
            if (contains(root_ / L".git", key)) continue;
            relevant = std::none_of(shown_.configs.begin(), shown_.configs.end(),
                                    [&](const Config& c) { return contains(c.buildDir, key); });
        }
        if (relevant) scheduleCheck();
    }

    // ---- ここから下は作業用スレッドだけ ----

    void work() {
        for (;;) {
            Job job;
            {
                std::unique_lock lock(m_);
                for (;;) {
                    if (stop_) return;
                    if (!jobs_.empty()) {
                        job = std::move(jobs_.front());
                        jobs_.pop_front();
                        break;
                    }
                    if (!checkAt_) {
                        cv_.wait(lock);
                    } else if (Clock::now() >= *checkAt_) {
                        checkAt_.reset();
                        job.run = [this] {
                            if (!paused_) refresh(Mode::Check);
                        };
                        break;
                    } else {
                        const auto until = *checkAt_;
                        cv_.wait_until(lock, until);
                    }
                }
            }
            try {
                job.run();
            } catch (const std::exception& e) {
                // ディスクの空きが無いなど。待っている側を置き去りにしない
                configuredOk_ = false;
                fail({core::tr("内部エラーで続けられません"), core::ensureUtf8(e.what()), core::tr("「やり直し」を押してください")}, "");
                if (job.build) finish(job.build, {false, false, failure_});
            }
        }
    }

    bool aborted() const { return stop_ || requested_ != handled_; }

    void publish(State state, bool configureReused = false) {
        auto s = std::make_shared<Snapshot>();
        s->state = published_ = state;
        s->configureReused = configureReused;
        s->problems = problems_;
        for (const auto& c : configs_) s->configs.push_back(c.config);
        s->active = active_;
        s->env = env_.empty() ? core::currentEnvironment() : env_;
        s->cmake = tools_.cmake;
        std::set<std::wstring> names;
        if (current_) {
            s->details = current_->targets;
            for (const auto& t : current_->targets) s->targets.push_back(t.target);
            for (const auto& i : current_->inputs) names.insert(lower(i.filename().wstring()));
            s->compileCommandsDir = currentDir_;
        }
        for (const auto& i : presets_.files()) names.insert(lower(i.filename().wstring()));
        postAlive([this, s, names = std::move(names)]() mutable {
            // 失敗が続いたときや構成が切り替わったときも知らせる
            const bool notify = shown_.state != s->state || shown_.active != s->active || s->state == State::Ready || s->state == State::Failed;
            shown_ = std::move(*s);
            watchedNames_ = std::move(names);
            const auto callback = events_.onState;  // 呼び出しの中で自分が破棄されてもよいように写す
            if (notify && callback) callback(shown_.state);
        });
    }

    // 検出か構成の失敗。code は、続けて build されたときの診断に使う
    void fail(Problem p, const std::string& code) {
        failure_ = {makeError(code, p.title + (p.detail.empty() ? "" : ": " + p.detail))};
        problems_ = {std::move(p)};
        publish(State::Failed);
    }

    void output(OutputKind kind, const std::string& line) {
        if (!pendingOutput_.empty() && pendingKind_ != kind) flushOutput(true);
        pendingKind_ = kind;
        pendingOutput_ += line;
        pendingOutput_ += '\n';
        flushOutput(false);
    }
    void flushOutput(bool now) {
        if (pendingOutput_.empty() || (!now && Clock::now() - lastFlush_ < std::chrono::milliseconds(50))) return;
        lastFlush_ = Clock::now();
        const OutputKind kind = pendingKind_;
        postAlive([this, kind, text = std::exchange(pendingOutput_, {})]() mutable {
            const auto callback = events_.onOutput;
            if (callback) callback(kind, std::move(text));
        });
    }
    void waitingOutput(OutputKind kind) {
        output(kind, core::tr("同じビルド先を使っているほかの処理が終わるのを待っています…"));
        flushOutput(true);
    }

    fs::path singleDir() const { return core::dataDir() / L"single" / nameWithHash(path_); }
    fs::path sourceDir() const { return single_ ? singleDir() : root_; }

    std::vector<fs::path> collectRemovableBuildDirs() const {
        const fs::path base = single_ ? singleDir() : root_;
        const fs::path src = sourceDir();
        std::vector<fs::path> candidates;
        for (const auto& c : configs_) candidates.push_back(c.config.buildDir);
        std::error_code ec;
        for (fs::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_directory(ec)) continue;
            const std::wstring name = it->path().filename().wstring();
            if (single_ || (name.size() >= core::kBuildDirPrefix.size() &&
                            CompareStringOrdinal(name.data(), static_cast<int>(core::kBuildDirPrefix.size()),
                                                 core::kBuildDirPrefix.data(), static_cast<int>(core::kBuildDirPrefix.size()),
                                                 TRUE) == CSTR_EQUAL)) {
                candidates.push_back(it->path());
            }
        }
        std::set<std::wstring> seen;
        std::vector<fs::path> out;
        for (const auto& dir : candidates) {
            const std::wstring key = core::pathKey(dir);
            if (key.empty() || !seen.insert(key).second) continue;
            if (removableBuildDir(base, src, dir)) out.push_back(dir);
        }
        std::sort(out.begin(), out.end(),
                  [](const fs::path& a, const fs::path& b) { return core::pathKey(a) < core::pathKey(b); });
        return out;
    }

    void selectConfig(const std::string& id) {
        paused_ = false;
        if (configs_.empty()) {
            wanted_ = id;  // 検出が終わってから選ぶ
        } else {
            const auto it = std::find_if(configs_.begin(), configs_.end(),
                                         [&](const ConfigInfo& c) { return c.config.id == id; });
            if (it != configs_.end()) {
                active_ = static_cast<size_t>(it - configs_.begin());
                wanted_ = id;
                saveActiveConfig(path_, id);
            }
        }
        refresh(Mode::Check);
    }

    bool presetsChanged() const {
        return std::any_of(presetStamps_.begin(), presetStamps_.end(),
                           [](const auto& x) { return fileStamp(x.first) != x.second; });
    }

    // 道具と構成の一覧を決める。だめなら Failed を知らせて false
    bool detect() {
        if (published_ != State::Detecting) publish(State::Detecting);
        tools_ = findBaseTools();
        if (tools_.cmake.empty() || tools_.ninja.empty()) {
            fail({tools_.cmake.empty() ? core::tr("CMake が見つかりません") : core::tr("Ninja が見つかりません"),
                  core::tr("tools フォルダーと PATH を探しました"),
                  core::tr("PrestoIDE のインストーラーをもう一度実行すると入ります")},
                 "");
            return false;
        }
        std::error_code ec;
        if (!single_ && !fs::exists(root_ / L"CMakeLists.txt", ec)) {
            // ターミナルのために、環境だけは用意する
            Problem ignored;
            if (!msvc_) msvc_ = detectMsvc([this] { return aborted(); }, ignored);
            if (aborted()) return false;
            env_ = makeEnvironment(tools_, msvc_ ? &*msvc_ : nullptr, nullptr);
            presets_ = {};
            configs_.clear();
            current_.reset();
            fail({core::tr("CMakeLists.txt がありません"), core::pathUtf8(root_),
                  core::tr("CMake のフォルダーか、単独の .cpp を開いてください")},
                 "");
            return false;
        }

        std::vector<ConfigInfo> found;
        presets_ = single_ ? Presets{} : Presets::load(root_);
        presetStamps_.clear();
        for (const auto& f : presets_.files()) presetStamps_[f] = fileStamp(f);
        if (presets_.present()) {
            Problem ignored;  // 足りなければ、使う構成を選んだところで知らせる
            if (!em_ && presets_.needsEmscripten(core::currentEnvironment())) em_ = detectEmscripten(ignored);
            const auto env = makeEnvironment(tools_, nullptr, em_ ? &*em_ : nullptr);
            core::ProcessOptions o;
            o.exe = tools_.cmake;
            o.args = {L"--list-presets"};
            o.cwd = root_;
            o.env = &env;
            o.mergeStderr = true;
            const ToolRun r = runTool(o, [this] { return aborted(); });
            if (r.canceled) return false;
            if (!r.ok()) {
                fail({core::tr("CMakePresets.json を読めません"), lastLines(r.started ? r.out : r.err, 10),
                      core::tr("示された行を直すと、自動でやり直します")},
                     "CMake");
                auto parsed = parseDiagnostics(r.out, root_);
                if (hasError(parsed)) failure_ = std::move(parsed);
                return false;
            }
            for (const auto& name : parsePresetList(r.out)) found.push_back(presets_.describe(name, env));
        }
        if (found.empty()) {
            Problem ignored;
            if (!msvc_) msvc_ = detectMsvc([this] { return aborted(); }, ignored);
            if (aborted()) return false;
            if (!clangCl_) clangCl_ = detectClangCl(msvc_ ? &*msvc_ : nullptr);
            struct Kind {
                const char* id;
                const char* label;
                bool release;
                bool relWithDebInfo;
            };
            static constexpr Kind kKinds[] = {
                {"debug", "Dev", false, false},
                {"release", "Release", true, false},
                {"relwithdebinfo", "RelWithDebInfo", true, true},
            };
            const auto addGroup = [&](Toolchain tc, const char* prefix, const char* suffix) {
                for (const Kind& k : kKinds) {
                    ConfigInfo c;
                    c.config.id = std::string(prefix) + k.id;
                    c.config.name = std::string(k.label) + suffix;
                    c.config.release = k.release;
                    c.config.toolchain = tc;
                    c.config.buildDir = single_ ? singleDir() / core::pathFromUtf8(c.config.id) : autoBuildDir(root_, c.config.id);
                    c.autoDir = !single_;
                    c.relWithDebInfo = k.relWithDebInfo;
                    found.push_back(std::move(c));
                }
            };
            addGroup(Toolchain::Msvc, "", " (MSVC)");
            if (clangCl_) addGroup(Toolchain::ClangCl, "clang-", " (LLVM)");
        }
        configs_ = std::move(found);
        if (wanted_.empty()) wanted_ = loadActiveConfig(path_);
        active_ = 0;
        for (size_t i = 0; i < configs_.size(); ++i) {
            if (configs_[i].config.id == wanted_) active_ = i;
        }
        if (single_) writeSingleProject();
        needDetect_ = false;
        return true;
    }

    // 選んだ構成に要る道具だけを調べる
    bool prepareToolchain() {
        const Toolchain tc = configs_[active_].config.toolchain;
        Problem problem;
        if (tc == Toolchain::Emscripten) {
            if (!em_) em_ = detectEmscripten(problem);
        } else {
            if (!msvc_) msvc_ = detectMsvc([this] { return aborted(); }, problem);
            if (tc == Toolchain::ClangCl && msvc_ && !clangCl_) {
                clangCl_ = detectClangCl(&*msvc_);
                if (!clangCl_) {
                    problem = {core::tr("C++ コンパイラ (LLVM / clang-cl) が見つかりません"),
                               core::tr("Visual Studio の VC/Tools/Llvm/x64/bin、%ProgramFiles%/LLVM/bin、PATH を探しました"),
                               core::tr("Visual Studio Installer で「C++ Clang ツール」を追加し、「やり直し」を押してください")};
                }
            }
        }
        if (aborted()) return false;
        const bool ok = tc == Toolchain::Emscripten ? em_.has_value()
                        : tc == Toolchain::ClangCl  ? (msvc_.has_value() && clangCl_.has_value())
                                                    : msvc_.has_value();
        env_ = makeEnvironment(tools_, tc != Toolchain::Emscripten && msvc_ ? &*msvc_ : nullptr,
                               tc == Toolchain::Emscripten && em_ ? &*em_ : nullptr,
                               tc == Toolchain::ClangCl && clangCl_ ? &*clangCl_ : nullptr);
        if (!ok) {
            configuredOk_ = false;
            fail(std::move(problem), "");
        }
        return ok;
    }

    void writeSingleProject() const {
        const std::string name = core::toUtf8(path_.stem().native());
        static const std::set<std::string> reserved = {
            "all",     "test",       "clean",         "install",
            "help",    "package",    "edit_cache",    "rebuild_cache",
            "package_source",        "list_install_components"};
        const bool plain = !name.empty() && std::all_of(name.begin(), name.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        });
        const std::string target = plain && !reserved.contains(name) ? name : "program";
        const auto bracket = [](const std::string& s) { return "[==[" + s + "]==]"; };
        std::string file = core::pathUtf8(path_);
        std::replace(file.begin(), file.end(), '\\', '/');
        const std::string text =
            "# Generated by PrestoIDE for a standalone source file. Edits will be overwritten.\n"
            "cmake_minimum_required(VERSION 3.20)\nproject(single LANGUAGES C CXX)\n"
            "set(CMAKE_C_STANDARD 17)\nset(CMAKE_CXX_STANDARD 23)\nset(CMAKE_CXX_STANDARD_REQUIRED ON)\n"
            "set(CMAKE_CXX_EXTENSIONS OFF)\nadd_compile_options(/utf-8 /W4)\n"
            "add_executable(" + target + " " + bracket(file) + ")\n"
            "set_target_properties(" + target + " PROPERTIES OUTPUT_NAME " + bracket(name) + ")\n";
        const fs::path dir = singleDir();
        std::error_code ec;
        fs::create_directories(dir, ec);
        if (core::readFile(dir / L"CMakeLists.txt") != text) core::writeFileAtomic(dir / L"CMakeLists.txt", text);
    }

    Plan makePlan(const ConfigInfo& c) const {
        Plan p;
        p.source = sourceDir();
        p.buildDir = c.config.buildDir;
        p.preset = !c.presetName.empty();
        p.autoDir = c.autoDir;
        const std::string dir = core::pathUtf8(p.buildDir);
        if (p.preset) {
            p.args = {"--preset", c.presetName, "-B", dir};
            // -A と -T を空にするのは、Visual Studio 用の architecture / toolset を打ち消すため
            if (c.forceNinja) p.args.insert(p.args.end(), {"-G", "Ninja", "-A", "", "-T", ""});
            if (c.appendRelease) p.args.push_back("-DCMAKE_BUILD_TYPE=Release");
        } else {
            const char* buildType = c.relWithDebInfo ? "RelWithDebInfo" : c.config.release ? "Release" : "Debug";
            p.args = {"-S", core::pathUtf8(p.source), "-B", dir, "-G", "Ninja", "-Wno-unused-cli",
                      std::string("-DCMAKE_BUILD_TYPE=") + buildType};
            if (c.relWithDebInfo) {
                p.args.push_back("-DCMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO=/DEBUG /INCREMENTAL:NO");
            } else if (c.config.release) {
                for (const char* language : {"C", "CXX"}) {
                    p.args.push_back(std::string("-DCMAKE_") + language + "_FLAGS_RELEASE=/O2 /Ob2 /DNDEBUG /Zi");
                }
                for (const char* kind : {"EXE", "SHARED", "MODULE"}) {
                    p.args.push_back(std::string("-DCMAKE_") + kind +
                                     "_LINKER_FLAGS_RELEASE=/DEBUG /INCREMENTAL:NO /OPT:REF /OPT:ICF");
                }
            } else {
                p.args.push_back("-DCMAKE_EXE_LINKER_FLAGS_DEBUG=/DEBUG /INCREMENTAL:NO");  // D15
            }
            p.compiler = c.config.toolchain == Toolchain::ClangCl ? clangCl_->exe : msvc_->cl;
        }
        p.args.push_back("-DCMAKE_EXPORT_COMPILE_COMMANDS=ON");
        p.args.push_back("-DCMAKE_MAKE_PROGRAM=" + core::pathUtf8(tools_.ninja));
        if (c.config.toolchain == Toolchain::Msvc) {
            p.tool = core::pathUtf8(msvc_->cl);
        } else if (c.config.toolchain == Toolchain::ClangCl) {
            p.tool = core::pathUtf8(clangCl_->exe) + " " + clangCl_->stamp;
        } else {
            p.tool = core::pathUtf8(em_->root) + " " + em_->version;
        }
        return p;
    }

    static bool reusable(const Plan& p, const std::optional<SavedConfigure>& saved) {
        if (!saved || saved->args != p.args || saved->tool != p.tool) return false;
        std::error_code ec;
        for (const wchar_t* name : {L"CMakeCache.txt", L"build.ninja", L"compile_commands.json"}) {
            if (!fs::exists(p.buildDir / name, ec)) return false;
        }
        return !latestIndex(p.buildDir).empty();
    }
    static bool unchanged(const SavedConfigure& saved) {
        return saved.clean && std::all_of(saved.inputs.begin(), saved.inputs.end(), [](const auto& x) {
            return fileStamp(core::pathFromUtf8(x.first)) == x.second;
        });
    }

    static bool needsFresh(const Plan& p, const std::optional<SavedConfigure>& saved) {
        const auto cache = core::readFile(p.buildDir / L"CMakeCache.txt");
        if (!cache) return false;
        if (saved && saved->tool != p.tool) return true;
        const auto entry = [&](std::string_view key) -> std::string {
            const size_t at = cache->find("\n" + std::string(key) + ":");
            if (at == std::string::npos) return {};
            const size_t eq = cache->find('=', at);
            const size_t end = std::min(cache->find_first_of("\r\n", at + 1), cache->size());
            return eq < end ? cache->substr(eq + 1, end - eq - 1) : std::string();
        };
        const std::string generator = entry("CMAKE_GENERATOR"), home = entry("CMAKE_HOME_DIRECTORY");
        return (!generator.empty() && generator != "Ninja") ||
               (!home.empty() && !core::samePath(core::pathFromUtf8(home), p.source));
    }

    struct Configured {
        std::optional<Reply> reply;  // 成功したときだけ
        bool canceled = false;
        bool changedMeanwhile = false;  // 構成している間に入力が変わった
        Problem problem;
        std::vector<Diagnostic> diagnostics;
    };

    // CMake を動かす。呼ぶ前に BuildDirLock を取っておくこと
    Configured configure(const Plan& p, bool showOutput) {
        Configured result;
        auto saved = loadConfigure(p.buildDir);
        // 構成中の編集を見落とさないよう、始める前の更新日時を覚える
        std::map<std::string, std::string> before;
        const auto remember = [&](const fs::path& f) { before[core::pathUtf8(f)] = fileStamp(f); };
        remember(p.source / L"CMakeLists.txt");
        for (const auto& f : presets_.files()) remember(f);
        if (saved) {
            for (const auto& [path, stamp] : saved->inputs) remember(core::pathFromUtf8(path));
        }
        const bool fresh = needsFresh(p, saved);
        if (saved && saved->clean) {
            saved->clean = false;  // 途中で落ちたら、次はやり直す
            saveConfigure(p.buildDir, *saved);
        }

        std::error_code ec;
        fs::create_directories(p.buildDir, ec);
        if (const fs::path ignore = p.buildDir / L".gitignore"; p.autoDir && !fs::exists(ignore, ec)) {
            // プロジェクトの .gitignore を書き換えずに、ビルド先を Git の対象から外す
            std::string why;
            if (!core::writeFileAtomic(ignore, "# Build directory created by PrestoIDE\n*\n", &why)) output(OutputKind::Configure, why);
        }
        writeQuery(p.buildDir);
        auto env = env_;
        // PATH に別のコンパイラ (MinGW など) があっても、検出したコンパイラを使う
        if (!p.compiler.empty()) env[L"CC"] = env[L"CXX"] = p.compiler.wstring();
        core::ProcessOptions o;
        o.exe = tools_.cmake;
        for (const auto& a : p.args) o.args.push_back(core::toWide(a));
        if (fresh) o.args.push_back(L"--fresh");
        o.cwd = p.source;
        o.env = &env;
        o.mergeStderr = true;
        const ToolRun r = runTool(
            o, [this] { return aborted(); },
            [&](const std::string& line) {
                if (showOutput) output(OutputKind::Configure, line);
            },
            [&] { flushOutput(false); });
        flushOutput(true);
        if (r.canceled) {
            result.canceled = true;
            return result;
        }
        if (r.ok()) result.reply = loadReply(p.buildDir);
        if (!result.reply) {
            result.diagnostics = parseDiagnostics(r.out, p.source);
            std::string detail;
            const auto first = std::find_if(result.diagnostics.begin(), result.diagnostics.end(),
                                            [](const Diagnostic& d) { return d.severity == Severity::Error; });
            if (first != result.diagnostics.end()) {
                if (!first->file.empty()) {
                    detail = core::pathUtf8(first->file) + ":" + std::to_string(first->line) + ": ";
                }
                detail += first->message;
            } else {
                detail = !r.started ? r.err
                         : r.ok()   ? std::string(core::tr("CMake の結果 (File API) を読めません"))
                                    : lastLines(r.out, 5);
            }
            // 受け手 (probe) は code が CMake のエラーで、構成の失敗と見分ける
            if (std::none_of(result.diagnostics.begin(), result.diagnostics.end(), [](const Diagnostic& d) {
                    return d.severity == Severity::Error && d.code == "CMake";
                })) {
                result.diagnostics.insert(result.diagnostics.begin(),
                                          makeError("CMake", core::trf("CMake の構成に失敗しました: {}", detail)));
            }
            result.problem = {core::tr("CMake の構成に失敗しました"), detail, core::tr("示された行を直すと、自動でやり直します")};
            return result;
        }

        SavedConfigure now;
        now.args = p.args;
        now.tool = p.tool;
        now.clean = true;
        auto inputs = result.reply->inputs;
        inputs.insert(inputs.end(), presets_.files().begin(), presets_.files().end());
        std::set<std::string> moved;
        for (const auto& f : inputs) {
            const std::string path = core::pathUtf8(f), stamp = fileStamp(f);
            const auto old = before.find(path);
            std::string& kept = now.inputs[path] = stamp;
            if (old == before.end() || old->second == stamp) continue;
            moved.insert(path);
            // 構成そのものが書き換えるファイルで延々とやり直さないように、2 度続いたら今のものを正とする
            if (unstable_.contains(path)) continue;
            kept = old->second;
            result.changedMeanwhile = true;
        }
        unstable_ = std::move(moved);
        saveConfigure(p.buildDir, now);
        return result;
    }

    // 状態を最新にする。終わると configuredOk_ が、ビルドできるかを表す。
    // aborted() になったときは途中で戻る (続きは、後に控えている仕事が行う)
    void refresh(Mode mode) {
        if (mode == Mode::Redetect) {
            msvc_.reset();
            clangCl_.reset();
            em_.reset();
            needDetect_ = true;
        }
        if (!needDetect_ && presetsChanged()) needDetect_ = true;
        if (needDetect_) {
            configuredOk_ = false;
            if (!detect()) return;
        }
        if (!prepareToolchain()) return;
        if (single_) writeSingleProject();

        const Plan plan = makePlan(configs_[active_]);
        const bool moved = !core::samePath(currentDir_, plan.buildDir);
        if (moved) {
            current_.reset();
            currentDir_ = plan.buildDir;
            configuredOk_ = false;
        }
        const auto saved = loadConfigure(plan.buildDir);
        const bool reuse = reusable(plan, saved);
        bool reloaded = false;
        if (reuse && (!current_ || current_->index != latestIndex(plan.buildDir))) {
            if (auto reply = loadReply(plan.buildDir)) {
                current_ = std::move(reply);
                reloaded = true;
            }
        }
        const bool usable = reuse && current_;
        if (mode == Mode::Check && usable && unchanged(*saved)) {
            if (!configuredOk_ || reloaded || published_ != State::Ready) {
                configuredOk_ = true;
                problems_.clear();
                publish(State::Ready, true);
            }
            return;
        }
        problems_.clear();
        if (moved && usable) publish(State::Ready);  // 前の結果で、先に使えるようにする
        publish(State::Configuring);
        Configured done;
        bool reusedAfterWait = false;
        {
            const BuildDirLock lock(plan.buildDir, [this] { return aborted(); }, [this] { waitingOutput(OutputKind::Configure); });
            if (!lock.held()) return;
            if (lock.waited() && mode == Mode::Check) {
                // 待っている間に、ほかの probe やエディタが済ませたかもしれない
                const auto again = loadConfigure(plan.buildDir);
                if (reusable(plan, again) && unchanged(*again)) {
                    done.reply = loadReply(plan.buildDir);
                    reusedAfterWait = done.reply.has_value();
                }
            }
            if (!done.reply) done = configure(plan, true);
        }
        configuredOk_ = done.reply.has_value();
        if (done.canceled) return;
        if (done.reply) {
            current_ = std::move(done.reply);
            publish(State::Ready, reusedAfterWait);
            if (done.changedMeanwhile) scheduleCheck();
        } else {
            fail(std::move(done.problem), "CMake");
            failure_ = std::move(done.diagnostics);
        }
    }

    void runBuild(const std::shared_ptr<BuildJob>& job) {
        const Canceled canceled = [this, job] { return stop_ || job->canceled; };
        if (canceled()) return;
        paused_ = false;
        refresh(configuredOk_ ? Mode::Check : Mode::Force);
        if (canceled()) return;
        if (!configuredOk_) {
            finish(job, {false, false, failure_});
            return;
        }

        const ConfigInfo config = configs_[active_];
        const fs::path dir = config.config.buildDir;
        std::vector<std::wstring> args = {L"--build", dir.wstring()};
        if (!job->target.empty()) {
            const auto t = std::find_if(current_->targets.begin(), current_->targets.end(),
                                        [&](const TargetInfo& x) { return x.target.name == job->target; });
            // UTILITY は依存先だけ。本体は launchSpec で動かす (D10)
            const bool utility = t != current_->targets.end() && t->target.type == "UTILITY";
            const std::vector<std::string> names = utility ? t->dependencies : std::vector{job->target};
            if (names.empty()) {
                finish(job, {true, false, {}});
                return;
            }
            args.push_back(L"--target");
            for (const auto& n : names) args.push_back(core::toWide(n));
        }
        args.insert(args.end(), {L"--", L"-k", L"0"});  // 最後まで続けて、エラーを全部集める

        const BuildDirLock lock(dir, canceled, [this] { waitingOutput(OutputKind::Build); });
        if (!lock.held()) return;
        struct Chunk {
            std::string header, text;
        };
        std::vector<Chunk> chunks(1);  // 先頭は、最初の見出しより前の出力
        auto env = env_;
        env[L"NINJA_STATUS"] = L"[%f/%t] ";  // 見出しを見分けられる形に固定する
        core::ProcessOptions o;
        o.exe = tools_.cmake;
        o.args = std::move(args);
        o.cwd = sourceDir();
        o.env = &env;
        o.mergeStderr = true;
        const ToolRun r = runTool(
            o, canceled,
            [&](const std::string& line) {
                if (isIncludeNote(line)) return;
                if (const auto header = ninjaHeader(line); !header.empty()) {
                    chunks.push_back({std::string(header), {}});
                } else {
                    chunks.back().text += line + "\n";
                }
                output(OutputKind::Build, line);
            },
            [&] { flushOutput(false); });
        flushOutput(true);

        BuildResult result;
        DiagnosticStore store = loadDiagnostics(dir);
        for (const auto& chunk : chunks) {
            // ninja が CMake を動かし直した分は、ソースのフォルダからの相対で (D20)、次には引き継がない
            const bool cmake = chunk.header.empty() || chunk.header.starts_with("Re-");
            std::vector<Diagnostic> found;
            if (!chunk.text.empty()) found = parseDiagnostics(chunk.text, cmake ? sourceDir() : dir);
            for (auto& d : found) {
                if (d.code == "LNK1168") d.message = core::trf("{} (実行中のプログラムを終了してください)", d.message);
            }
            addUnique(result.diagnostics, found);
            if (!cmake) store[chunk.header] = std::move(found);
        }
        pruneDiagnostics(dir, store);
        std::error_code ec;
        for (auto& [header, list] : store) {
            std::erase_if(list, [&](const Diagnostic& d) {
                return d.severity == Severity::Error || (!d.file.empty() && !fs::exists(d.file, ec));
            });
            addUnique(result.diagnostics, list);
        }
        saveDiagnostics(dir, store);
        if (canceled()) return;  // done は cancelBuild が呼んでいる

        result.ok = r.ok();
        if (!r.started) {
            result.diagnostics.push_back(makeError("", core::trf("ビルドを始められません: {}", r.err)));
        } else if (!result.ok && !hasError(result.diagnostics)) {
            result.diagnostics.push_back(makeError(
                "", core::trf("ビルドに失敗しました (終了コード {})。出力を確認してください", r.exitCode)));
        }
        reloadAfterBuild(dir);
        finish(job, std::move(result));
    }

    // ビルド中に ninja が CMake を動かし直していたら、ターゲットを読み直す
    void reloadAfterBuild(const fs::path& dir) {
        const std::string index = latestIndex(dir);
        if (index == current_->index) return;
        auto reply = loadReply(dir);
        if (!reply) return;
        std::error_code ec;
        const auto generated = fs::last_write_time(dir / L".cmake/api/v1/reply" / core::pathFromUtf8(index), ec);
        if (auto saved = loadConfigure(dir)) {
            saved->inputs.clear();
            auto inputs = reply->inputs;
            inputs.insert(inputs.end(), presets_.files().begin(), presets_.files().end());
            for (const auto& f : inputs) {
                std::error_code missing;
                const auto time = fs::last_write_time(f, missing);
                // 構成より後の編集は「変わった」と分かるようにしておく
                const bool newer = !missing && !ec && time > generated;
                saved->inputs[core::pathUtf8(f)] = newer ? "newer" : fileStamp(f);
            }
            saveConfigure(dir, *saved);
        }
        current_ = std::move(reply);
        publish(State::Ready);
    }

    std::optional<fs::path> releaseDir() {
        paused_ = false;
        refresh(Mode::Check);
        if (aborted() || needDetect_ || configs_.empty()) return {};
        ConfigInfo chosen = configs_[active_];
        // アセンブリ表示は cl /FAsu を使うので、LLVM 構成を選んでいても MSVC の Release を使う
        const Toolchain target = chosen.config.toolchain == Toolchain::ClangCl ? Toolchain::Msvc : chosen.config.toolchain;
        if (chosen.config.toolchain == target && chosen.config.release && (chosen.config.fromPreset || !chosen.relWithDebInfo))
            return configuredOk_ ? std::optional(chosen.config.buildDir) : std::nullopt;
        if (target == Toolchain::Emscripten ? !em_ : !msvc_) return {};
        const ConfigInfo* best = nullptr;
        for (const auto& c : configs_) {
            if (!c.config.release || c.config.toolchain != target) continue;
            if (!best || (best->relWithDebInfo && !c.relWithDebInfo)) best = &c;
        }
        if (best) {
            chosen = *best;
        } else {
            chosen.appendRelease = true;
            chosen.config.buildDir = autoBuildDir(root_, chosen.presetName + "-release");
            chosen.autoDir = true;
        }
        const Plan plan = makePlan(chosen);
        const auto ready = [&] {
            const auto saved = loadConfigure(plan.buildDir);
            return reusable(plan, saved) && unchanged(*saved);
        };
        if (ready()) return plan.buildDir;
        const BuildDirLock lock(plan.buildDir, [this] { return aborted(); }, {});
        if (!lock.held()) return {};
        if (lock.waited() && ready()) return plan.buildDir;
        if (!configure(plan, false).reply) return {};
        return plan.buildDir;
    }

    // ---- 変わらないもの ----
    const core::Post post_;
    const Events events_;
    fs::path path_;  // 開いたもの (単独ならファイル)
    fs::path root_;
    bool single_ = false;

    // ---- 持ち主のスレッド ----
    const std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    Snapshot shown_;
    std::set<std::wstring> watchedNames_;  // 見張るファイルの名前 (小文字)
    std::shared_ptr<BuildJob> currentBuild_;
    std::unique_ptr<core::DirWatcher> watcher_;

    // ---- 両方 (m_ で守る) ----
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;
    std::optional<Clock::time_point> checkAt_;
    std::atomic<bool> stop_ = false;
    std::atomic<int> requested_ = 0;  // setActiveConfig の通し番号

    // ---- 作業用スレッド ----
    int handled_ = 0;  // 処理した setActiveConfig の番号
    State published_ = State::Detecting;
    bool needDetect_ = true;
    bool configuredOk_ = false;
    bool paused_ = false;  // removeBuildFiles 後は、利用者の操作まで自動で構成しない
    BaseTools tools_;
    std::optional<MsvcTools> msvc_;
    std::optional<ClangClTools> clangCl_;
    std::optional<EmscriptenTools> em_;
    core::Environment env_;
    Presets presets_;
    std::map<fs::path, std::string> presetStamps_;
    std::vector<ConfigInfo> configs_;
    size_t active_ = 0;
    std::string wanted_;
    std::vector<Problem> problems_;
    std::vector<Diagnostic> failure_;  // 最後の失敗を、build の結果として返すためのもの
    std::optional<Reply> current_;
    fs::path currentDir_;
    std::set<std::string> unstable_;  // 前の構成の間に変わったファイル
    std::string pendingOutput_;
    OutputKind pendingKind_ = OutputKind::Configure;
    Clock::time_point lastFlush_;
    std::thread worker_;
};

}  // namespace

namespace detail {

std::optional<LaunchSpec> buildLaunchSpec(const TargetInfo& info, const Config& config, const fs::path& root,
                                          const fs::path& cmake, const core::Environment& env) {
    if (!info.target.runnable) return {};
    LaunchSpec s;
    s.env = env;
    s.cwd = root;
    if (info.target.type == "UTILITY") {
        s.exe = cmake;
        s.args = {L"--build", config.buildDir.wstring(), L"--target", core::toWide(info.target.name)};
        return s;
    }
    if (info.target.artifact.empty()) return {};
    if (config.toolchain != Toolchain::Emscripten) {
        s.exe = info.target.artifact;
        return s;
    }
    if (lower(info.target.artifact.extension().wstring()) == L".html") {
        s.html = info.target.artifact;
        s.cwd = info.target.artifact.parent_path();
        return s;
    }
    fs::path script = info.target.artifact;
    std::error_code ec;
    if (info.launcher.is_absolute() && fs::exists(info.launcher, ec)) {
        s.exe = info.launcher;
        s.args = info.launcherArgs;
    } else {
        s.exe = core::findOnPath(s.env, L"node.exe");
    }
    if (s.exe.empty()) return {};
    s.args.push_back(script.wstring());
    s.cwd = script.parent_path();
    return s;
}

}  // namespace detail

std::unique_ptr<Project> Project::open(const fs::path& path, core::Post post, Events events) {
    return std::make_unique<ProjectImpl>(path, std::move(post), std::move(events));
}

}  // namespace project
