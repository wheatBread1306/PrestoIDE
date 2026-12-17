// 1 ファイルを Release と同じ引数でコンパイルし、アセンブリのリストを作る。出力はすべて dataDir() の一時フォルダへ
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#include "asm/asm_view.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/process.h"
#include "core/text.h"

namespace fs = std::filesystem;

namespace asmview {
namespace {

using Args = std::vector<std::wstring>;

Result failure(std::string message) {
    Result r;
    r.message = std::move(message);
    return r;
}

// 一時フォルダ。途中で失敗しても消す
class TempDir {
public:
    TempDir() {
        static std::atomic<unsigned> counter = 0;
        path_ = core::dataDir() / L"asm" / (std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++counter));
        std::error_code ec;
        fs::remove_all(path_, ec);
        fs::create_directories(path_);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

bool isHeader(const fs::path& p) {
    static constexpr std::array kExtensions{L"c", L"cc", L"cpp", L"cxx", L"c++", L"cppm", L"ixx"};
    const std::wstring ext = p.extension().native();
    return ext.empty() || std::none_of(kExtensions.begin(), kExtensions.end(),
                                       [&](const wchar_t* e) { return core::samePath(ext.substr(1), e); });
}

// 元のビルドの引数から、出力先に関わるものと /GL を外して、リストの出力を足す
Args listingArgs(const project::CompileCommand& command, const fs::path& source, const fs::path& temp, bool& ltoRemoved) {
    static constexpr std::array kExact{L"FS", L"Zi", L"ZI", L"Z7", L"showIncludes"};
    static constexpr std::array kPrefix{L"Fo", L"Fd", L"Fa", L"FA", L"Fp", L"Yu", L"Yc", L"sourceDependencies",
                                        L"MP", L"FR", L"Fe", L"Fm", L"doc"};
    // ビルドに入っていない .cpp は、引数だけ借りて本人をコンパイルする。ヘッダは借りた .cpp ごとコンパイルする
    const bool replaceInput = !isHeader(source) && !core::samePath(command.file, source);
    Args out;
    for (size_t i = 1; i < command.args.size(); ++i) {
        const std::wstring& arg = command.args[i];
        if (arg.size() > 1 && (arg[0] == L'/' || arg[0] == L'-')) {
            const std::wstring_view name = std::wstring_view(arg).substr(1);
            if (name == L"GL") {
                ltoRemoved = true;
                continue;
            }
            if (name == L"ifcOutput") {  // モジュールの出力もビルドフォルダに書かせない
                out.push_back(arg);
                out.push_back((temp / L"out.ifc").native());
                ++i;
                continue;
            }
            if (std::find(kExact.begin(), kExact.end(), name) != kExact.end()) continue;
            if (std::any_of(kPrefix.begin(), kPrefix.end(), [&](const wchar_t* p) { return name.starts_with(p); })) {
                // 値が次の引数にある形
                if (name.ends_with(L':') || name == L"sourceDependencies" || name == L"sourceDependencies:directives") ++i;
                continue;
            }
        }
        if (replaceInput && core::samePath(command.directory / arg, command.file)) out.push_back(source.native());
        else out.push_back(arg);
    }
    out.push_back(L"/FAsu");
    out.push_back(L"/Fa" + (temp / L"out.asm").native());
    out.push_back(L"/Fo" + (temp / L"out.obj").native());
    return out;
}

// 引数は応答ファイルで渡す。元の応答ファイルを展開した後では、コマンドラインの長さの上限を超えうる
bool writeResponseFile(const fs::path& path, const Args& args) {
    std::wstring text = L"\xFEFF";
    for (const auto& a : args) text += core::quoteArg(a) + L"\r\n";
    return core::writeFileAtomic(path, {reinterpret_cast<const char*>(text.data()), text.size() * sizeof(wchar_t)});
}

struct Job {
    std::thread thread;
    std::atomic<bool> finished = false;

    // どのスレッドからでも。動いている cl を止める
    void cancel() {
        std::lock_guard lock(mutex_);
        canceled_ = true;
        if (process_) process_->kill();
    }

    // 終了コードを返す。起動できなければ nullopt
    std::optional<int> run(const core::ProcessOptions& options, std::string& output) {
        struct Exit {
            std::mutex mutex;
            std::condition_variable changed;
            std::optional<int> code;
        } exit;
        std::string error;
        const auto process = core::Process::start(
            options, [&](std::string_view s) { output += s; }, nullptr,
            [&](int code) {
                std::lock_guard lock(exit.mutex);
                exit.code = code;
                exit.changed.notify_all();
            },
            &error);
        if (!process) {
            output = error;
            return std::nullopt;
        }
        {
            std::lock_guard lock(mutex_);
            process_ = process.get();
            if (canceled_) process->kill();
        }
        {
            std::unique_lock lock(exit.mutex);
            exit.changed.wait(lock, [&] { return exit.code.has_value(); });
        }
        std::lock_guard lock(mutex_);
        process_ = nullptr;
        return exit.code;
    }

private:
    std::mutex mutex_;
    bool canceled_ = false;
    core::Process* process_ = nullptr;
};

Result compile(Job& job, const fs::path& source, const fs::path& commandsDir, const core::Environment& env) {
    const auto command = project::findCompileCommand(commandsDir, source);
    if (!command) return failure(core::tr("このファイルはビルドに含まれていないので、コンパイルの引数が分かりません"));

    fs::path compiler = command->args[0];
    if (!core::samePath(compiler.stem(), L"cl"))
        return failure(core::trf("アセンブリ表示は MSVC (cl.exe) だけに対応しています: {}", core::pathUtf8(compiler.filename())));
    if (!compiler.is_absolute()) compiler = core::findOnPath(env, L"cl.exe");
    if (compiler.empty()) return failure(core::tr("cl.exe が見つかりません"));

    const TempDir temp;
    Result result;
    const Args args = listingArgs(*command, source, temp.path(), result.ltoRemoved);
    const fs::path response = temp.path() / L"args.rsp";
    if (!writeResponseFile(response, args)) return failure(core::trf("一時ファイルを書けません: {}", core::pathUtf8(response)));

    core::ProcessOptions options;
    options.exe = compiler;
    options.args = {L"@" + response.native()};
    options.cwd = command->directory;
    options.env = &env;
    options.mergeStderr = true;
    std::string output;
    const auto code = job.run(options, output);
    if (!code) return failure(core::trf("cl.exe を起動できません: {}", output));
    if (*code != 0) {
        result.errors = project::parseDiagnostics(output, command->directory);
        result.message = core::tr("コンパイルエラーがあります");
        return result;
    }
    const auto listing = core::readFile(temp.path() / L"out.asm");
    if (!listing) {
        result.message = core::tr("アセンブリの出力が作られませんでした");
        return result;
    }
    result.lines = parseMsvcListing(*listing, source);
    result.ok = true;
    return result;
}

}  // namespace

struct Generator::Impl {
    project::Project& project;
    core::Post post;
    // 最後の要求の番号。持ち主のスレッドだけが触る。0 は破棄済み
    std::shared_ptr<std::uint64_t> current = std::make_shared<std::uint64_t>(0);
    std::uint64_t last = 0;
    std::vector<std::unique_ptr<Job>> jobs;

    Impl(project::Project& p, core::Post q) : project(p), post(std::move(q)) {}

    ~Impl() {
        *current = 0;
        for (auto& j : jobs) j->cancel();
        for (auto& j : jobs) j->thread.join();
    }

    void cancelOld() {
        for (auto& j : jobs) j->cancel();
        // 止まるのは待たない。終わったものだけ片付ける
        std::erase_if(jobs, [](const std::unique_ptr<Job>& j) {
            if (!j->finished) return false;
            j->thread.join();
            return true;
        });
    }

    static void deliver(const core::Post& post, const std::shared_ptr<std::uint64_t>& current, std::uint64_t id,
                        const std::function<void(Result)>& done, Result result) {
        post([current, id, done, r = std::move(result)]() mutable {
            if (*current == id && done) done(std::move(r));
        });
    }

    void start(std::uint64_t id, const fs::path& source, const fs::path& commandsDir, std::function<void(Result)> done) {
        auto job = std::make_unique<Job>();
        job->thread = std::thread([job = job.get(), post = post, current = current, id, source, commandsDir,
                                   env = project.environment(), done = std::move(done)] {
            Result result;
            try {
                result = compile(*job, source, commandsDir, env);
            } catch (const std::exception& e) {
                result = failure(core::trf("アセンブリを生成できません: {}", core::ensureUtf8(e.what())));
            }
            deliver(post, current, id, done, std::move(result));
            job->finished = true;
        });
        jobs.push_back(std::move(job));
    }
};

Generator::Generator(project::Project& project, core::Post post) : impl_(std::make_unique<Impl>(project, std::move(post))) {}
Generator::~Generator() = default;

void Generator::generate(const fs::path& source, std::function<void(Result)> done) {
    Impl& impl = *impl_;
    impl.cancelOld();
    const std::uint64_t id = *impl.current = ++impl.last;

    const project::Config* config = impl.project.activeConfig();
    if (!config || config->toolchain == project::Toolchain::Emscripten) {
        Impl::deliver(impl.post, impl.current, id, done,
                      failure(config ? core::tr("WebAssembly の命令表示には対応していません") : core::tr("プロジェクトの準備が終わっていません")));
        return;
    }
    impl.project.prepareRelease([&impl, current = impl.current, id, source, done = std::move(done)](std::optional<fs::path> dir) {
        if (*current != id) return;  // 新しい要求が来たか、破棄された。impl にも触れない
        if (dir) impl.start(id, source, *dir, done);
        else Impl::deliver(impl.post, current, id, done, failure(core::tr("Release の構成を用意できませんでした。構成の出力を確認してください")));
    });
}

}  // namespace asmview
