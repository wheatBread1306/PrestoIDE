#include "app/git_client.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <set>
#include <utility>

#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"
#include "editor/file_text.h"

namespace app {

namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxDiff = 1024 * 1024;
constexpr size_t kMaxHeadFile = 8 * 1024 * 1024;
constexpr size_t kMaxArgs = 24000;  // コマンドラインは 32767 文字まで
constexpr int kMaxUnpushed = 200;
constexpr DWORD kPushTimeoutMs = 5 * 60 * 1000;
const char* tooLargeText() { return core::tr("1MB を超えるので表示しません"); }
const char* binaryText() { return core::tr("バイナリファイルなので表示しません"); }

std::string trimCr(std::string_view s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    return std::string(s);
}

// [ ] * などを文字どおりに扱わせる
std::wstring pathspec(const std::string& path) { return L":(literal)" + core::toWide(path); }

std::vector<std::string_view> lines(std::string_view s) {
    std::vector<std::string_view> r;
    while (!s.empty()) {
        const size_t at = s.find('\n');
        r.push_back(s.substr(0, at));
        s.remove_prefix(at == std::string_view::npos ? s.size() : at + 1);
    }
    return r;
}

// ファイルの文字コードのまま出てくるので、UTF-8 でなければ行ごとに直す (見出しのパスは UTF-8)
std::string toUtf8Lines(const std::string& s) {
    if (core::ensureUtf8(s) == s) return s;
    std::string r;
    for (const auto line : lines(s)) (r += core::ensureUtf8(line)) += '\n';
    return r;
}

bool isBinaryDiff(const std::string& s) {
    for (const auto line : lines(s)) {
        if (line.starts_with("@@")) return false;
        if (line.starts_with("Binary files ")) return true;
    }
    return false;
}

struct TempFile {
    fs::path path;
    ~TempFile() {
        std::error_code ec;
        if (!path.empty()) fs::remove(path, ec);
    }
};

// 多くてコマンドラインに入らないときは、ファイルに書いて渡す
bool addPaths(std::vector<std::wstring>& args, const std::vector<std::string>& paths, TempFile& file) {
    size_t length = 0;
    for (const auto& p : paths) length += p.size() + 16;
    if (length < kMaxArgs) {
        args.push_back(L"--");
        for (const auto& p : paths) args.push_back(pathspec(p));
        return true;
    }
    std::string list;
    for (const auto& p : paths) (list += ":(literal)" + p) += '\0';
    file.path = core::dataDir() / (L"git-paths-" + std::to_wstring(GetCurrentProcessId()) + L".tmp");
    args.push_back(L"--pathspec-from-file=" + file.path.wstring());
    args.push_back(L"--pathspec-file-nul");
    return core::writeFileAtomic(file.path, list);
}

}  // namespace

std::string GitClient::Output::text() const {
    if (timedOut) return core::tr("git の返事がありません");
    std::string s = core::ensureUtf8(err + (err.empty() || err.ends_with('\n') ? "" : "\n") + out);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s.empty() ? core::trf("git が終了コード {} で終わりました", exitCode) : s;
}

GitClient::GitClient(fs::path folder, core::Post post) : folder_(std::move(folder)), post_(std::move(post)) {}

GitClient::~GitClient() {
    {
        std::lock_guard lock(m_);
        stop_ = true;
    }
    cv_.notify_all();
    if (pushThread_.joinable()) pushThread_.join();
}

template <class T>
void GitClient::add(std::function<T()> work, std::function<void(T)> done) {
    worker_.add([work = std::move(work), done = std::move(done), post = post_, alive = std::weak_ptr<int>(alive_)] {
        T result{};
        try {
            result = work();
        } catch (const std::exception& e) {  // 返事がないと、次の更新が始まらなくなる
            OutputDebugStringA(e.what());
        }
        post([done, alive, result = std::move(result)]() mutable {
            if (!alive.expired()) done(std::move(result));
        });
    });
}

void GitClient::status(bool full, core::Environment search, std::function<void(GitSnapshot)> done) {
    add<GitSnapshot>([this, full, search = std::move(search)] { return readStatus(full, search); }, std::move(done));
}

void GitClient::diff(GitEntry entry, std::function<void(std::string)> done) {
    unsigned number = 0;
    {
        std::lock_guard lock(m_);
        number = ++latestDiff_;
    }
    const auto old = [this, number] {
        std::lock_guard lock(m_);
        return number != latestDiff_;
    };
    add<std::string>([this, old, entry = std::move(entry)] { return old() ? std::string() : readDiff(entry); },
                     [old, done = std::move(done)](std::string s) {
                         if (!old()) done(std::move(s));
                     });
}

void GitClient::log(int skip, int count, core::Environment search, std::function<void(GitLogPage)> done) {
    add<GitLogPage>([this, skip, count, search = std::move(search)] { return readLog(skip, count, search); }, std::move(done));
}

void GitClient::showCommit(std::string hash, std::function<void(std::string)> done) {
    unsigned number = 0;
    {
        std::lock_guard lock(m_);
        number = ++latestDiff_;
    }
    const auto old = [this, number] {
        std::lock_guard lock(m_);
        return number != latestDiff_;
    };
    add<std::string>([this, old, hash = std::move(hash)] { return old() ? std::string() : readCommitDiff(hash); },
                     [old, done = std::move(done)](std::string s) {
                         if (!old()) done(std::move(s));
                     });
}

void GitClient::commit(std::vector<std::string> paths, std::string message, std::function<void(GitCommitResult)> done) {
    add<GitCommitResult>([this, paths = std::move(paths), message = std::move(message)] { return makeCommit(paths, message); }, std::move(done));
}

void GitClient::amendInfo(std::function<void(GitAmendInfo)> done) {
    add<GitAmendInfo>([this] { return readAmendInfo(); }, std::move(done));
}

void GitClient::amend(std::vector<std::string> paths, std::string message, std::function<void(GitCommitResult)> done) {
    add<GitCommitResult>([this, paths = std::move(paths), message = std::move(message)] { return makeCommit(paths, message, true); }, std::move(done));
}

bool GitClient::push(std::string branch, core::Environment search, std::function<void(GitPushResult)> done) {
    {
        std::lock_guard lock(m_);
        if (pushing_ || stop_) return false;
        pushing_ = true;
    }
    if (pushThread_.joinable()) pushThread_.join();
    pushThread_ = std::thread([this, branch = std::move(branch), search = std::move(search), done = std::move(done), post = post_, alive = std::weak_ptr<int>(alive_)] {
        GitPushResult result{};
        try {
            result = makePush(branch, search);
        } catch (const std::exception& e) {
            OutputDebugStringA(e.what());
            result = {false, false, e.what()};
        }
        bool stopped = false;
        {
            std::lock_guard lock(m_);
            pushing_ = false;
            stopped = stop_;
        }
        if (stopped) return;
        post([done = std::move(done), alive, result = std::move(result)]() mutable {
            if (!alive.expired()) done(std::move(result));
        });
    });
    return true;
}

bool GitClient::startNet(std::function<GitSyncResult()> work, std::function<void(GitSyncResult)> done) {
    {
        std::lock_guard lock(m_);
        if (pushing_ || stop_) return false;
        pushing_ = true;
    }
    if (pushThread_.joinable()) pushThread_.join();
    pushThread_ = std::thread([this, work = std::move(work), done = std::move(done), post = post_, alive = std::weak_ptr<int>(alive_)] {
        GitSyncResult result{};
        try {
            result = work();
        } catch (const std::exception& e) {
            OutputDebugStringA(e.what());
            result = {};
            result.output = e.what();
        }
        bool stopped = false;
        {
            std::lock_guard lock(m_);
            pushing_ = false;
            stopped = stop_;
        }
        if (stopped) return;
        post([done = std::move(done), alive, result = std::move(result)]() mutable {
            if (!alive.expired()) done(std::move(result));
        });
    });
    return true;
}

bool GitClient::fetch(core::Environment search, std::function<void(GitSyncResult)> done) {
    return startNet([this, search = std::move(search)] { return makeFetch(search); }, std::move(done));
}

bool GitClient::pull(std::string branch, core::Environment search, std::function<void(GitSyncResult)> done) {
    return startNet([this, branch = std::move(branch), search = std::move(search)] { return makePull(branch, search); }, std::move(done));
}

void GitClient::showHead(fs::path file, core::Environment search, std::function<void(GitHeadContent)> done) {
    add<GitHeadContent>([this, file = std::move(file), search = std::move(search)] { return readHead(file, search); }, std::move(done));
}

void GitClient::branches(core::Environment search, std::function<void(GitBranchList)> done) {
    add<GitBranchList>([this, search = std::move(search)] { return readBranches(search); }, std::move(done));
}

void GitClient::switchBranch(std::string name, bool create, std::function<void(GitSwitchResult)> done, std::string startPoint) {
    add<GitSwitchResult>([this, name = std::move(name), create, startPoint = std::move(startPoint)] { return makeSwitch(name, create, startPoint); }, std::move(done));
}

void GitClient::checkoutCommit(std::string hash, std::function<void(GitSwitchResult)> done) {
    add<GitSwitchResult>([this, hash = std::move(hash)] { return makeCheckoutCommit(hash); }, std::move(done));
}

void GitClient::checkoutRemoteBranch(std::string remoteRef, std::string localName, std::function<void(GitSwitchResult)> done) {
    add<GitSwitchResult>(
        [this, remoteRef = std::move(remoteRef), localName = std::move(localName)] { return makeCheckoutRemoteBranch(remoteRef, localName); },
        std::move(done));
}

void GitClient::deleteBranch(std::string name, bool force, std::function<void(GitDeleteBranchResult)> done) {
    add<GitDeleteBranchResult>([this, name = std::move(name), force] { return makeDeleteBranch(name, force); }, std::move(done));
}

void GitClient::stashList(std::function<void(GitStashList)> done) {
    add<GitStashList>([this] { return readStashes(); }, std::move(done));
}

void GitClient::stash(std::string message, std::function<void(GitStashResult)> done) {
    add<GitStashResult>([this, message = std::move(message)] { return makeStash(message); }, std::move(done));
}

void GitClient::stashOp(StashOp op, GitStash expected, std::function<void(GitStashResult)> done) {
    add<GitStashResult>([this, op, expected = std::move(expected)] { return makeStashOp(op, expected); }, std::move(done));
}

void GitClient::discard(GitEntry entry, std::function<void(GitDiscardResult)> done) {
    add<GitDiscardResult>([this, entry = std::move(entry)] { return makeDiscard(entry); }, std::move(done));
}

void GitClient::createRemote(GhCreateOptions options, core::Environment search, std::function<void(GitRemoteResult)> done) {
    add<GitRemoteResult>([this, options = std::move(options), search = std::move(search)] { return makeRemote(options, search); }, std::move(done));
}

GitClient::Output GitClient::run(const Run& r) {
    core::Environment env = core::currentEnvironment();
    // 別のリポジトリを指したまま起動されていても、開いたフォルダのものを使う
    for (const wchar_t* name : {L"GIT_DIR", L"GIT_WORK_TREE", L"GIT_INDEX_FILE", L"GIT_PREFIX"}) env.erase(name);
    env[L"GIT_TERMINAL_PROMPT"] = L"0";
    env[L"GIT_EDITOR"] = L"true";
    env[L"GH_PROMPT_DISABLED"] = L"1";  // gh が対話を始めて止まらないように
    if (r.readOnly) env[L"GIT_OPTIONAL_LOCKS"] = L"0";
    core::ProcessOptions o;
    {
        std::lock_guard lock(m_);
        if (stop_) return {};  // 終了の途中で、次の git を始めない
        o.exe = r.exe.empty() ? exe_ : r.exe;
    }
    if (o.exe.empty()) return {};
    o.cwd = r.cwd;
    o.env = &env;
    o.args = {L"-c", L"core.quotepath=off"};
    o.args.insert(o.args.end(), r.args.begin(), r.args.end());

    Output result;
    bool done = false;
    std::string error;
    auto process = core::Process::start(
        o,
        [&](std::string_view s) {
            std::lock_guard lock(m_);
            if (result.tooLarge) return;
            result.out += s;
            result.tooLarge = result.out.size() > r.limit;
            if (result.tooLarge) cv_.notify_all();
        },
        [&](std::string_view s) {
            std::lock_guard lock(m_);
            result.err += s;
        },
        [&](int code) {
            std::lock_guard lock(m_);
            result.exitCode = code;
            done = true;
            cv_.notify_all();
        },
        &error);
    if (!process) {
        result.err = error;
        return result;
    }
    process->write(r.input);
    process->closeStdin();
    bool finished = false;
    {
        std::unique_lock lock(m_);
        result.started = true;
        const auto over = [&] { return done || stop_ || result.tooLarge; };
        if (r.timeoutMs == INFINITE) cv_.wait(lock, over);
        else result.timedOut = !cv_.wait_for(lock, std::chrono::milliseconds(r.timeoutMs), over);
        finished = done;
    }
    if (!finished) process->kill();
    process.reset();  // 受け取りが終わるのを待つ。この後 result を触るスレッドはない
    if (!finished) result.exitCode = -1;
    return result;
}

bool GitClient::locate(const core::Environment& search) {
    if (exe_.empty()) {
        fs::path found = core::findOnPath(search, L"git.exe");
        std::lock_guard lock(m_);
        exe_ = std::move(found);
    }
    if (exe_.empty()) return false;
    if (!root_.empty()) return true;
    const Output o = run({folder_, {L"rev-parse", L"--show-toplevel", L"--absolute-git-dir"}});
    const auto found = lines(o.out);
    if (!o.ok() || found.size() < 2) return false;
    fs::path newRoot = core::pathFromUtf8(trimCr(found[0])).make_preferred();
    fs::path newGitDir = core::pathFromUtf8(trimCr(found[1])).make_preferred();
    {
        std::lock_guard lock(m_);
        root_ = std::move(newRoot);
        gitDir_ = std::move(newGitDir);
    }
    return true;
}

GitSnapshot GitClient::readStatus(bool full, const core::Environment& search) {
    GitSnapshot s;
    s.full = full;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!locate(search)) return s;
        s.root = root_;
        s.gitDir = gitDir_;
        Output o;
        if (full) {
            o = run({root_, {L"status", L"--porcelain=v2", L"--branch", L"-z", L"--untracked-files=all"}});
            if (o.ok()) {
                s.status = parseStatus(o.out);
                const Output rem = run({root_, {L"remote"}});
                if (rem.ok()) {
                    for (const auto line : lines(rem.out)) {
                        if (!trimCr(line).empty()) {
                            s.hasRemote = true;
                            break;
                        }
                    }
                }
                readUnpushed(s);
            }
        } else {  // 枝の名前だけなら、作業中のファイルを見て回らない
            o = run({root_, {L"symbolic-ref", L"--short", L"-q", L"HEAD"}});
            const bool detached = o.started && !o.timedOut && o.exitCode == 1;
            if (o.ok() || detached) {
                s.status.branch = detached || o.out.empty() ? "(detached)" : trimCr(lines(o.out).front());
                o.exitCode = 0;
            }
        }
        if (o.ok()) {
            s.repository = true;
            s.error.clear();
            return s;
        }
        s.error = o.text();
        {
            std::lock_guard lock(m_);
            root_.clear();  // .git が消えたか、作り直された。もう一度探す
        }
    }
    s.repository = true;
    return s;
}

void GitClient::readUnpushed(GitSnapshot& s) {
    s.hasUpstream = !s.status.upstream.empty();
    s.upstreamGone = s.hasUpstream && !s.status.unborn && !s.status.hasAb;
    if (s.status.unborn) return;

    const auto fetch = [&](const std::vector<std::wstring>& revArgs, int knownCount) -> bool {
        Run r{root_, {L"log", L"--decorate=full", L"-z", L"--max-count=" + std::to_wstring(kMaxUnpushed),
                      L"--format=%H%x1f%P%x1f%D%x1f%an%x1f%ct%x1f%s"}};
        r.args.insert(r.args.end(), revArgs.begin(), revArgs.end());
        const Output o = run(r);
        if (!o.ok()) return false;
        s.unpushed = parseLog(o.out);
        if (knownCount >= 0) {
            s.unpushedTotal = knownCount;
        } else if (static_cast<int>(s.unpushed.size()) < kMaxUnpushed) {
            s.unpushedTotal = static_cast<int>(s.unpushed.size());
        } else {
            Run cnt{root_, {L"rev-list", L"--count"}};
            cnt.args.insert(cnt.args.end(), revArgs.begin(), revArgs.end());
            const Output co = run(cnt);
            int total = static_cast<int>(s.unpushed.size());
            if (co.ok()) {
                const std::string t = trimCr(co.out);
                std::from_chars(t.data(), t.data() + t.size(), total);
            }
            s.unpushedTotal = total;
        }
        return true;
    };

    if (s.hasUpstream && !s.upstreamGone) {
        if (s.status.ahead <= 0) {
            s.unpushedTotal = 0;
            return;
        }
        if (fetch({L"@{upstream}..HEAD"}, s.status.ahead)) return;
        s.upstreamGone = true;
    }
    fetch({L"HEAD", L"--not", L"--remotes"}, -1);
}

std::string GitClient::wholeFile(const std::string& path) const {
    if (path.ends_with('/')) return core::tr("別の Git リポジトリのフォルダーです");
    const fs::path file = root_ / core::pathFromUtf8(path);
    std::error_code ec;
    const auto size = fs::file_size(file, ec);
    if (ec) return core::tr("ファイルを読めません");
    if (size > kMaxDiff) return tooLargeText();
    const auto bytes = core::readFile(file);
    if (!bytes) return core::tr("ファイルを読めません");
    if (bytes->empty()) return core::tr("空のファイルです");
    const auto text = editor::decodeFile(*bytes);
    if (!text) return binaryText();
    std::string r;
    for (const auto line : lines(text->text)) ((r += '+') += line) += '\n';
    return r;
}

std::string GitClient::readDiff(const GitEntry& e) {
    if (exe_.empty() || root_.empty()) return {};
    if (e.index == '?') return wholeFile(e.path);
    if (!run({root_, {L"rev-parse", L"--verify", L"-q", L"HEAD"}}).ok()) return wholeFile(e.path);  // まだ 1 つもコミットがない
    Run r{root_, {L"diff", L"--no-ext-diff", L"--no-color", L"-M", L"HEAD", L"--"}};
    if (!e.oldPath.empty()) r.args.push_back(pathspec(e.oldPath));
    r.args.push_back(pathspec(e.path));
    r.limit = kMaxDiff;
    const Output o = run(r);
    if (o.tooLarge) return tooLargeText();
    if (!o.ok()) return o.text();
    if (o.out.empty()) return core::tr("差分はありません");
    if (isBinaryDiff(o.out)) return binaryText();
    return toUtf8Lines(o.out);
}

GitLogPage GitClient::readLog(int skip, int count, const core::Environment& search) {
    GitLogPage page;
    if (!locate(search)) return page;
    if (count <= 0) count = 500;
    Run r{root_, {L"log", L"--exclude=refs/stash", L"--all", L"--topo-order", L"--decorate=full", L"-z",
                  L"--skip=" + std::to_wstring(std::max(skip, 0)),
                  L"--max-count=" + std::to_wstring(count),
                  L"--format=%H%x1f%P%x1f%D%x1f%an%x1f%ct%x1f%s"}};
    const Output o = run(r);
    if (o.ok()) {
        page.ok = true;
        page.commits = parseLog(o.out);
        page.hasMore = static_cast<int>(page.commits.size()) >= count;
        return page;
    }
    // コミットが 1 つもないリポジトリでは git log が失敗することがある
    if (o.out.empty() && !run({root_, {L"rev-parse", L"--verify", L"-q", L"HEAD"}}).ok() &&
        run({root_, {L"for-each-ref", L"--count=1"}}).out.empty()) {
        page.ok = true;
        return page;
    }
    page.error = o.text();
    return page;
}

std::string GitClient::readCommitDiff(const std::string& hash) {
    if (exe_.empty() || root_.empty() || hash.empty()) return {};
    Run r{root_, {L"show", L"--no-color", L"--no-ext-diff", L"-m", L"--first-parent", L"--stat", L"-p", L"-M",
                  L"--date=format:%Y-%m-%d %H:%M:%S",
                  L"--format=commit %H%nAuthor: %an <%ae>%nDate:   %ad%n%n%B",
                  core::toWide(hash)}};
    r.limit = kMaxDiff;
    const Output o = run(r);
    if (o.tooLarge) return tooLargeText();
    if (!o.ok()) return o.text();
    return toUtf8Lines(o.out);
}

GitHeadContent GitClient::readHead(const fs::path& file, const core::Environment& search) {
    if (!locate(search)) return {};
    const fs::path rel = file.lexically_normal().lexically_relative(root_);
    if (rel.empty() || *rel.begin() == L".." || rel.is_absolute()) return {};
    std::string relUtf8 = core::pathUtf8(rel);
    std::ranges::replace(relUtf8, '\\', '/');
    Run r{root_, {L"show", L"HEAD:" + core::toWide(relUtf8)}};
    r.limit = kMaxHeadFile;
    const Output o = run(r);
    if (!o.ok()) return {};
    auto decoded = editor::decodeFile(o.out);
    if (!decoded) return {};
    return {true, std::move(decoded->text)};
}

GitBranchList GitClient::readBranches(const core::Environment& search) {
    GitBranchList list;
    if (!locate(search)) {
        list.error = core::tr("Git のリポジトリではありません");
        return list;
    }
    const Output o = run({root_, {L"branch", L"--no-color", L"--format=%(HEAD)%1f%(refname:short)%1f%(upstream:short)"}});
    if (!o.ok()) {
        list.error = o.text();
        return list;
    }
    list.ok = true;
    list.branches = parseBranches(o.out);
    return list;
}

GitSwitchResult GitClient::makeSwitch(const std::string& name, bool create, const std::string& startPoint) {
    if (exe_.empty() || root_.empty()) return {false, core::tr("Git のリポジトリではありません")};
    if (create && !isValidBranchName(name)) return {false, core::trf("ブランチ名に使えない文字や形式です: {}", name)};
    if (!create && (name.empty() || name.front() == '-')) return {false, core::trf("ブランチ名が正しくありません: {}", name)};
    if (create && !startPoint.empty() && !isValidCommitHash(startPoint))
        return {false, core::trf("コミットハッシュが正しくありません: {}", startPoint)};
    // --force や --discard-changes は付けない。作業中の変更と衝突すれば git が断る
    Run r{root_, {L"switch"}};
    r.args.push_back(create ? L"-c" : L"--no-guess");
    r.args.push_back(core::toWide(name));
    if (create && !startPoint.empty()) r.args.push_back(core::toWide(startPoint));
    r.readOnly = false;
    r.timeoutMs = INFINITE;  // フックの長さは分からない
    const Output o = run(r);
    return {o.ok(), o.ok() ? std::string() : o.text()};
}

GitSwitchResult GitClient::makeCheckoutCommit(const std::string& hash) {
    if (exe_.empty() || root_.empty()) return {false, core::tr("Git のリポジトリではありません")};
    if (!isValidCommitHash(hash)) return {false, core::trf("コミットハッシュが正しくありません: {}", hash)};
    Run r{root_, {L"switch", L"--detach", core::toWide(hash)}};
    r.readOnly = false;
    r.timeoutMs = INFINITE;
    const Output o = run(r);
    return {o.ok(), o.ok() ? std::string() : o.text()};
}

GitSwitchResult GitClient::makeCheckoutRemoteBranch(const std::string& remoteRef, const std::string& localName) {
    if (exe_.empty() || root_.empty()) return {false, core::tr("Git のリポジトリではありません")};
    if (!isValidBranchName(localName)) return {false, core::trf("ブランチ名に使えない文字や形式です: {}", localName)};
    if (remoteRef.empty() || remoteRef.front() == '-') return {false, core::trf("リモートブランチ名が正しくありません: {}", remoteRef)};
    const Output exists = run({root_, {L"show-ref", L"--verify", L"--quiet", L"refs/heads/" + core::toWide(localName)}});
    Run r{root_, {L"switch"}};
    if (exists.ok()) {
        r.args.push_back(L"--no-guess");
        r.args.push_back(core::toWide(localName));
    } else {
        r.args.push_back(L"-c");
        r.args.push_back(core::toWide(localName));
        r.args.push_back(L"--track");
        r.args.push_back(core::toWide(remoteRef));
    }
    r.readOnly = false;
    r.timeoutMs = INFINITE;
    const Output o = run(r);
    return {o.ok(), o.ok() ? std::string() : o.text()};
}

GitDeleteBranchResult GitClient::makeDeleteBranch(const std::string& name, bool force) {
    if (exe_.empty() || root_.empty()) return {false, false, core::tr("Git のリポジトリではありません")};
    if (name.empty() || name.front() == '-') return {false, false, core::trf("ブランチ名が正しくありません: {}", name)};
    Run r{root_, {L"branch", force ? L"-D" : L"-d", core::toWide(name)}};
    r.readOnly = false;
    const Output o = run(r);
    if (o.ok()) return {true, false, {}};
    std::string text = o.text();
    const bool notMerged = !force && isBranchNotMerged(text);
    return {false, notMerged, std::move(text)};
}

GitStashList GitClient::readStashes() {
    GitStashList list;
    if (exe_.empty() || root_.empty()) {
        list.error = core::tr("Git のリポジトリではありません");
        return list;
    }
    const Output o = run({root_, {L"-c", L"i18n.logOutputEncoding=UTF-8", L"stash", L"list", L"--format=%gd%x1f%ct%x1f%gs"}});
    if (!o.ok()) {
        list.error = o.text();
        return list;
    }
    list.ok = true;
    list.stashes = parseStashList(core::ensureUtf8(o.out));
    return list;
}

GitStashResult GitClient::makeStash(const std::string& message) {
    if (exe_.empty() || root_.empty()) return {false, false, core::tr("Git のリポジトリではありません")};
    // 今の状態で決める。変更がなければ、空の退避は作らない
    const GitSnapshot now = readStatus(true, {});
    if (!now.repository || !now.error.empty()) return {false, false, now.error.empty() ? core::tr("Git のリポジトリではありません") : now.error};
    if (now.status.entries.empty()) return {true, true, {}};
    Run r{root_, {L"-c", L"i18n.commitEncoding=UTF-8"}};
    for (const std::string& a : stashPushArgs(message)) r.args.push_back(core::toWide(a));
    r.readOnly = false;
    r.timeoutMs = INFINITE;
    const Output o = run(r);
    return {o.ok(), false, o.ok() ? std::string() : o.text()};
}

GitStashResult GitClient::makeStashOp(StashOp op, const GitStash& expected) {
    if (exe_.empty() || root_.empty()) return {false, false, core::tr("Git のリポジトリではありません")};
    // 確認の後に番号がずれていたら、別の退避を触りかねない
    const GitStashList now = readStashes();
    if (!now.ok) return {false, false, now.error};
    const auto it = std::ranges::find_if(now.stashes, [&](const GitStash& s) {
        return s.index == expected.index && s.time == expected.time && s.message == expected.message;
    });
    if (it == now.stashes.end()) return {false, false, core::tr("退避の一覧が変わっています。何も変えていません。一覧を開き直してください")};
    const std::vector<std::string> args = stashArgs(op, now.stashes, expected.index);
    if (args.empty()) return {false, false, core::tr("この退避は操作できません")};
    Run r{root_, {}};
    for (const std::string& a : args) r.args.push_back(core::toWide(a));
    r.readOnly = false;
    const Output o = run(r);
    return {o.ok(), false, o.ok() ? std::string() : o.text()};
}

GitDiscardResult GitClient::makeDiscard(const GitEntry& expected) {
    if (exe_.empty() || root_.empty()) return {false, core::tr("Git のリポジトリではありません")};
    // 確認を出した後に、ターミナルなどで状態が変わっていたら、確認した内容と違うものを捨てかねない
    const GitSnapshot now = readStatus(true, {});
    if (!now.repository || !now.error.empty()) return {false, now.error.empty() ? core::tr("Git のリポジトリではありません") : now.error};
    const auto it = std::ranges::find_if(now.status.entries, [&](const GitEntry& e) {
        return e.path == expected.path && e.oldPath == expected.oldPath && e.index == expected.index && e.work == expected.work &&
               e.conflicted == expected.conflicted;
    });
    if (it == now.status.entries.end()) return {false, core::tr("ファイルの状態が変わっています。何も捨てていません。一覧を確かめてから、もう一度試してください")};
    const DiscardPlan plan = planDiscard(*it);
    const std::vector<std::string> args = discardArgs(plan);
    if (args.empty()) return {false, core::tr("このファイルの変更は破棄できません")};
    // どのパスも、リポジトリの中でなければ触らない
    for (const std::string& p : plan.paths) {
        const fs::path rel = (root_ / core::pathFromUtf8(p)).lexically_normal().lexically_relative(root_);
        if (rel.empty() || rel == L"." || *rel.begin() == L"..") return {false, core::tr("リポジトリの外のパスは破棄できません")};
    }
    Run r{root_, {}};
    for (const std::string& a : args) r.args.push_back(core::toWide(a));
    r.readOnly = false;
    const Output o = run(r);
    return {o.ok(), o.ok() ? std::string() : o.text()};
}

GitAmendInfo GitClient::readAmendInfo() {
    if (exe_.empty() || root_.empty()) return {false, {}, {}, core::tr("Git のリポジトリではありません")};
    GitAmendInfo info;
    if (!run({root_, {L"rev-parse", L"--verify", L"-q", L"HEAD"}}).ok()) {
        info.ok = true;  // コミットがまだない
        return info;
    }
    info.inputs.hasCommit = true;
    const Output parent2 = run({root_, {L"rev-parse", L"--verify", L"-q", L"HEAD^2"}});
    info.inputs.isMerge = parent2.ok();
    Run msg{root_, {L"-c", L"i18n.logOutputEncoding=UTF-8", L"log", L"-1", L"--format=%B"}};
    const Output m = run(msg);
    if (!m.ok()) {
        info.error = m.text();
        return info;
    }
    info.message = core::ensureUtf8(m.out);
    while (!info.message.empty() && (info.message.back() == '\n' || info.message.back() == '\r')) info.message.pop_back();
    // 追跡ブランチから辿れるなら、もう push 済み (直すと force push が要る)
    const Output remote = run({root_, {L"branch", L"-r", L"--contains", L"HEAD"}});
    if (!remote.ok()) {
        info.error = remote.text();
        return info;
    }
    info.inputs.pushed = !lines(remote.out).empty() && remote.out.find_first_not_of(" \t\r\n") != std::string::npos;
    info.ok = true;
    return info;
}

GitCommitResult GitClient::makeCommit(const std::vector<std::string>& paths, const std::string& message, bool amend) {
    if (exe_.empty() || root_.empty()) return {false, core::tr("Git のリポジトリではありません")};
    // 保存した直後や、ターミナルで git を使った直後でも、今の状態で決める
    const GitSnapshot now = readStatus(true, {});
    if (!now.repository || !now.error.empty()) return {false, now.error.empty() ? core::tr("Git のリポジトリではありません") : now.error};
    const std::set<std::string> chosen(paths.begin(), paths.end());
    std::vector<std::string> staged, committed;
    for (const GitEntry& e : now.status.entries) {
        if (e.conflicted) return {false, core::trf("衝突しているファイルがあります: {}", e.path)};
        if (!chosen.contains(e.path)) continue;
        const bool renamed = e.index == 'R' || e.work == 'R';
        // 既に index に入っている削除や名前の変更を git add に渡すと「見つからない」で失敗する
        if (e.work != '.') staged.push_back(e.path);
        if (e.work == 'R') staged.push_back(e.oldPath);
        // 足してからコミットする前に消したファイルは、git add の後はどこにも残らない
        const bool gone = e.work == 'D' && (e.index == 'A' || e.index == 'R' || e.index == 'C');
        if (!gone) committed.push_back(e.path);
        if (renamed) committed.push_back(e.oldPath);
    }
    if (staged.empty() && committed.empty() && !amend) return {false, core::tr("コミットする変更がありません")};
    if (amend && !run({root_, {L"rev-parse", L"--verify", L"-q", L"HEAD"}}).ok()) return {false, core::tr("修正するコミットがありません")};
    if (!staged.empty()) {  // パスなしの git add -A は全部を足してしまう
        TempFile file;
        Run r{root_, {L"add", L"-A"}};
        r.readOnly = false;
        if (!addPaths(r.args, staged, file)) return {false, core::tr("一時ファイルを書けません")};
        if (const Output o = run(r); !o.ok()) return {false, o.text()};
    }
    if (committed.empty() && !amend) return {false, core::tr("コミットする変更がありません")};
    TempFile file;
    Run r{root_, {L"-c", L"i18n.commitEncoding=UTF-8", L"commit", L"--only", L"-F", L"-"}};
    // メッセージだけを直すときは、index にある別の変更を巻き込まない (--only にパスなし)
    if (amend) r.args.insert(r.args.begin() + 3, L"--amend");
    r.readOnly = false;
    r.input = message;
    r.timeoutMs = INFINITE;  // フックの長さは分からない
    if (!committed.empty() && !addPaths(r.args, committed, file)) return {false, core::tr("一時ファイルを書けません")};
    const Output o = run(r);
    return {o.ok(), o.ok() ? std::string() : o.text()};
}

GitPushResult GitClient::makePush(const std::string& expected, const core::Environment& search) {
    fs::path exe, root;
    {
        std::lock_guard lock(m_);
        exe = exe_;
        root = root_;
    }
    if (exe.empty()) exe = core::findOnPath(search, L"git.exe");
    if (exe.empty()) return {false, false, core::tr("git.exe が見つかりません")};
    if (root.empty()) {
        Run r{folder_, {L"rev-parse", L"--show-toplevel"}};
        r.exe = exe;
        const Output o = run(r);
        const auto found = lines(o.out);
        if (!o.ok() || found.empty()) return {false, false, core::tr("Git のリポジトリではありません")};
        root = core::pathFromUtf8(trimCr(found[0])).make_preferred();
    }

    auto runLocal = [&](std::vector<std::wstring> args, bool readOnly = true, DWORD timeoutMs = 60000) {
        Run r{root, std::move(args)};
        r.readOnly = readOnly;
        r.timeoutMs = timeoutMs;
        r.exe = exe;
        return run(r);
    };

    const Output br = runLocal({L"symbolic-ref", L"--short", L"-q", L"HEAD"});
    if (br.started && !br.timedOut && br.exitCode == 1)
        return {false, false, core::tr("ブランチにチェックアウトしていないためプッシュできません (detached HEAD)")};
    if (!br.ok()) return {false, false, br.text()};
    const std::string branch = br.out.empty() ? std::string() : trimCr(lines(br.out).front());
    if (branch.empty()) return {false, false, core::tr("ブランチにチェックアウトしていないためプッシュできません (detached HEAD)")};

    if (branch != expected) return {false, false, core::trf("ブランチが {} に変わっています。確かめてから、もう一度プッシュしてください", branch)};
    if (!runLocal({L"rev-parse", L"--verify", L"-q", L"HEAD"}).ok()) return {false, false, core::tr("プッシュするコミットがありません")};

    const auto config = [&](const std::wstring& key) {
        const Output c = runLocal({L"config", L"--get", key});
        return c.ok() && !c.out.empty() ? trimCr(lines(c.out).front()) : std::string();
    };
    const std::wstring section = L"branch." + core::toWide(branch);
    const std::string remote = config(section + L".remote"), merge = config(section + L".merge");
    // 送り先だけを別にする設定 (フォークなど)
    std::string pushRemote = config(section + L".pushRemote");
    if (pushRemote.empty()) pushRemote = config(L"remote.pushDefault");

    std::vector<std::wstring> args;
    const std::wstring localRef = L"refs/heads/" + core::toWide(branch);
    const std::string target = merge.starts_with("refs/") ? merge : "refs/heads/" + merge;
    // 追跡先が別の名前 (origin/main から作った枝など) なら、そちらを書き換えず、同じ名前で発行する
    if (!pushRemote.empty() && pushRemote != remote) {
        args = {L"push", core::toWide(pushRemote), localRef + L":" + localRef};
    } else if (!remote.empty() && remote != "." && target == "refs/heads/" + branch) {
        args = {L"push", core::toWide(remote), localRef + L":" + core::toWide(target)};
    } else {
        const Output remotes = runLocal({L"remote"});
        bool hasOrigin = false;
        if (remotes.ok()) {
            for (const auto line : lines(remotes.out)) {
                if (trimCr(line) == "origin") {
                    hasOrigin = true;
                    break;
                }
            }
        }
        if (!hasOrigin) return {false, false, core::tr("リモート \"origin\" が設定されていません（ターミナルで git remote add origin <URL> を実行してください）")};
        args = {L"push", L"-u", L"origin", localRef + L":" + localRef};
    }

    const Output o = runLocal(std::move(args), false, kPushTimeoutMs);
    if (o.ok()) return {true, false, {}};
    std::string text = o.text();
    const bool rejected = isPushRejected(text);
    return {false, rejected, std::move(text)};
}

std::string GitClient::prepare(const core::Environment& search, fs::path& exe, fs::path& root) {
    {
        std::lock_guard lock(m_);
        exe = exe_;
        root = root_;
    }
    if (exe.empty()) exe = core::findOnPath(search, L"git.exe");
    if (exe.empty()) return core::tr("git.exe が見つかりません");
    if (root.empty()) {
        Run r{folder_, {L"rev-parse", L"--show-toplevel"}};
        r.exe = exe;
        const Output o = run(r);
        const auto found = lines(o.out);
        if (!o.ok() || found.empty()) return core::tr("Git のリポジトリではありません");
        root = core::pathFromUtf8(trimCr(found[0])).make_preferred();
    }
    return {};
}

GitSyncResult GitClient::makeFetch(const core::Environment& search) {
    GitSyncResult result;
    fs::path exe, root;
    if (std::string why = prepare(search, exe, root); !why.empty()) {
        result.output = std::move(why);
        return result;
    }
    const auto runGit = [&](std::vector<std::wstring> args, bool readOnly, DWORD timeoutMs) {
        Run r{root, std::move(args)};
        r.readOnly = readOnly;
        r.timeoutMs = timeoutMs;
        r.exe = exe;
        return run(r);
    };
    // リモートの参照が動いたかを、前後で比べて知る
    const auto refs = [&] { return runGit({L"for-each-ref", L"--format=%(objectname) %(refname)", L"refs/remotes"}, true, 60000).out; };
    const std::string before = refs();
    // 追跡先があればそのリモート、なければ origin。リベースやマージはしない
    const Output o = runGit({L"fetch"}, false, kPushTimeoutMs);
    if (!o.ok()) {
        result.output = o.text();
        result.failure = classifySyncFailure(result.output);
        return result;
    }
    result.ok = true;
    result.changed = refs() != before;
    result.output = o.text();
    if (o.err.empty() && o.out.empty()) result.output.clear();
    return result;
}

GitSyncResult GitClient::makePull(const std::string& expected, const core::Environment& search) {
    GitSyncResult result;
    fs::path exe, root;
    if (std::string why = prepare(search, exe, root); !why.empty()) {
        result.output = std::move(why);
        return result;
    }
    const auto runGit = [&](std::vector<std::wstring> args, bool readOnly, DWORD timeoutMs) {
        Run r{root, std::move(args)};
        r.readOnly = readOnly;
        r.timeoutMs = timeoutMs;
        r.exe = exe;
        return run(r);
    };
    const Output br = runGit({L"symbolic-ref", L"--short", L"-q", L"HEAD"}, true, 60000);
    if (br.started && !br.timedOut && br.exitCode == 1) {
        result.output = core::tr("ブランチにチェックアウトしていないためプルできません (detached HEAD)");
        return result;
    }
    if (!br.ok()) {
        result.output = br.text();
        return result;
    }
    const auto names = lines(br.out);
    const std::string branch = names.empty() ? std::string() : trimCr(names.front());
    if (branch.empty()) {
        result.output = core::tr("ブランチにチェックアウトしていないためプルできません (detached HEAD)");
        return result;
    }
    if (branch != expected) {
        result.output = core::trf("ブランチが {} に変わっています。確かめてから、もう一度プルしてください", branch);
        return result;
    }
    const auto head = [&] {
        const Output h = runGit({L"rev-parse", L"-q", L"--verify", L"HEAD"}, true, 60000);
        const auto l = lines(h.out);
        return h.ok() && !l.empty() ? trimCr(l.front()) : std::string();
    };
    const std::string before = head();
    // --ff-only: fast-forward できなければ何も変えずに断る。--no-rebase: pull.rebase の設定があっても、リベースしない
    const Output o = runGit({L"pull", L"--ff-only", L"--no-rebase"}, false, kPushTimeoutMs);
    result.output = o.text();
    if (!o.ok()) {
        result.failure = classifySyncFailure(result.output);
        return result;
    }
    result.ok = true;
    const std::string after = head();
    result.changed = after != before;
    if (result.changed && !before.empty()) {
        const Output n = runGit({L"rev-list", L"--count", core::toWide(before + ".." + after)}, true, 60000);
        const auto l = lines(n.out);
        if (n.ok() && !l.empty()) result.commits = std::atoi(trimCr(l.front()).c_str());
    }
    return result;
}

GitRemoteResult GitClient::makeRemote(const GhCreateOptions& options, const core::Environment& search) {
    using Stage = GitRemoteResult::Stage;
    GitRemoteResult result;
    const auto fail = [&](Stage s, std::string output = {}) {
        result.stage = s;
        result.output = std::move(output);
        return result;
    };
    if (!isValidRepoName(options.name)) return fail(Stage::CreateFailed, core::trf("リポジトリ名に使えない文字や形式です: {}", options.name));
    if (exe_.empty()) {
        fs::path found = core::findOnPath(search, L"git.exe");
        std::lock_guard lock(m_);
        exe_ = std::move(found);
    }
    if (exe_.empty()) return fail(Stage::NoGit);

    // gh は git と同じ PATH から探し、標準の場所 (C:\Program Files\GitHub CLI) も見る
    core::Environment ghSearch = search;
    const core::Environment current = core::currentEnvironment();
    for (const wchar_t* var : {L"ProgramFiles", L"ProgramW6432"}) {
        const auto it = current.find(var);
        if (it != current.end() && !it->second.empty()) core::prependPath(ghSearch, fs::path(it->second) / L"GitHub CLI");
    }
    const fs::path gh = core::findOnPath(ghSearch, L"gh.exe");
    if (gh.empty()) return fail(Stage::GhMissing);

    // ログインの確認。保存してある認証を gh が読むだけで、こちらはトークンを持たない
    {
        Run r{folder_, {L"auth", L"status"}};
        r.exe = gh;
        r.timeoutMs = 30000;
        const Output o = run(r);
        if (!o.started) return fail(Stage::GhMissing, o.err);
        if (!parseGhAuthStatus(o.exitCode, o.out + o.err).loggedIn) return fail(Stage::NotLoggedIn);
    }

    const bool isRepository = locate(search);
    bool hasOrigin = false, hasCommits = false;
    if (isRepository) {
        const Output remotes = run({root_, {L"remote"}});
        if (!remotes.ok()) return fail(Stage::CreateFailed, remotes.text());
        for (const auto line : lines(remotes.out))
            if (trimCr(line) == "origin") hasOrigin = true;
        hasCommits = run({root_, {L"rev-parse", L"--verify", L"-q", L"HEAD"}}).ok();
    }
    result.hasCommits = hasCommits;
    const RemotePlan plan = planRemote(isRepository, hasOrigin, hasCommits);
    if (plan.originExists) return fail(Stage::OriginExists);

    for (const RemoteStep step : plan.steps) {
        if (step == RemoteStep::Init) {
            Run r{folder_, {L"init"}};
            r.readOnly = false;
            const Output o = run(r);
            if (!o.ok() || !locate(search)) return fail(Stage::InitFailed, o.ok() ? core::tr("Git のリポジトリではありません") : o.text());
            result.initialized = true;
        } else if (step == RemoteStep::Create) {
            Run r{root_, {}};
            for (const std::string& a : ghCreateArgs(options)) r.args.push_back(core::toWide(a));
            r.exe = gh;
            r.readOnly = false;
            r.timeoutMs = 120000;
            const Output o = run(r);
            if (!o.ok()) {
                const std::string text = o.text();
                switch (classifyGhCreateFailure(o.err + o.out)) {
                case GhFailure::NameTaken: return fail(Stage::NameTaken, text);
                case GhFailure::NotLoggedIn: return fail(Stage::NotLoggedIn, text);
                default: return fail(Stage::CreateFailed, text);
                }
            }
        } else {
            const Output br = run({root_, {L"symbolic-ref", L"--short", L"-q", L"HEAD"}});
            const auto names = lines(br.out);
            const std::string branch = br.ok() && !names.empty() ? trimCr(names.front()) : std::string();
            const GitPushResult p = makePush(branch, search);
            if (!p.ok) return fail(Stage::PushFailed, p.output);
            result.pushed = true;
        }
    }
    result.stage = Stage::Done;
    return result;
}

}  // namespace app
