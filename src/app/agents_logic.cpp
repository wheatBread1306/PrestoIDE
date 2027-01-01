#include "app/agents_logic.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <set>
#include <utility>

#include "app/session_adapter.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;

namespace {

std::string trimLine(std::string_view s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
    }
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    return std::string(s);
}

std::vector<std::string_view> splitLines(std::string_view s) {
    std::vector<std::string_view> out;
    while (!s.empty()) {
        const size_t nl = s.find('\n');
        std::string_view line = (nl == std::string_view::npos) ? s : s.substr(0, nl);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        out.push_back(line);
        if (nl == std::string_view::npos) break;
        s.remove_prefix(nl + 1);
    }
    return out;
}

bool isInvalidBranchChar(unsigned char ch) {
    if (ch <= 0x20 || ch == 0x7F) return true;
    switch (ch) {
        case '~':
        case '^':
        case ':':
        case '?':
        case '*':
        case '[':
        case ']':
        case '\\':
        case '/':
        case '<':
        case '>':
        case '|':
        case '"':
        case '@':
        case '{':
        case '}':
            return true;
        default:
            return false;
    }
}

bool equalsIgnoreCaseAscii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        auto ca = static_cast<unsigned char>(a[i]);
        auto cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

int countTextLines(const fs::path& file) {
    const auto opt = core::readFile(file);
    if (!opt) return 0;
    const std::string& content = *opt;
    // バイナリらしければ行数に足さない
    const size_t probe = std::min<size_t>(content.size(), 8192);
    if (content.find('\0', 0) != std::string::npos && content.find('\0', 0) < probe) return 0;
    if (content.empty()) return 0;
    int lines = 0;
    for (const char ch : content) {
        if (ch == '\n') ++lines;
    }
    if (content.back() != '\n') ++lines;
    return lines;
}

// 保存されたコマンドは端末 (PowerShell) にそのまま打ち込むので、自分で作る形だけを通す
bool isOwnToolCommand(std::string_view command) {
    if (command.empty() || command == "claude" || command == "codex" || command == "agy") return true;
    constexpr std::string_view kResume = "claude --resume ";
    return command.starts_with(kResume) && isSafeSessionId(command.substr(kResume.size()));
}

// git の引数にするので、オプションに見える名前と制御文字は使わない
bool isSafeRefName(std::string_view name) {
    return !name.starts_with('-') &&
           std::ranges::none_of(name, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7F; });
}

}  // namespace

std::string sanitizeAgentName(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    bool prevDash = false;
    for (size_t i = 0; i < raw.size(); ++i) {
        const auto ch = static_cast<unsigned char>(raw[i]);
        if (isInvalidBranchChar(ch) || ch == '-') {
            if (!out.empty() && !prevDash) {
                out.push_back('-');
                prevDash = true;
            }
            continue;
        }
        if (ch == '.' && !out.empty() && out.back() == '.') {
            // ".." は git の参照名に使えないので '-' に置き換える
            while (!out.empty() && out.back() == '.') out.pop_back();
            if (!out.empty() && !prevDash) {
                out.push_back('-');
                prevDash = true;
            }
            continue;
        }
        out.push_back(static_cast<char>(ch));
        prevDash = false;
    }
    while (!out.empty() && (out.front() == '-' || out.front() == '.')) out.erase(out.begin());
    while (!out.empty() && (out.back() == '-' || out.back() == '.')) out.pop_back();
    if (out.ends_with(".lock")) {
        out.resize(out.size() - 5);
        while (!out.empty() && (out.back() == '-' || out.back() == '.')) out.pop_back();
    }
    return out;
}

std::string agentBranchName(std::string_view sanitizedName) {
    return "agent/" + std::string(sanitizedName);
}

fs::path agentWorktreesRoot(const fs::path& repoRoot) {
    fs::path clean = repoRoot;
    while (clean.has_filename() && clean.filename() == L".") clean = clean.parent_path();
    const std::wstring name = clean.filename().wstring();
    const fs::path parent = clean.parent_path();
    if (parent.empty() || name.empty()) return clean / L".worktrees";
    return parent / (name + L".worktrees");
}

std::pair<std::string, fs::path> allocateAgentNameAndWorktree(
    const fs::path& repoRoot,
    std::string_view rawName,
    const std::vector<std::string>& existingNames,
    const std::vector<std::string>& existingBranches) {
    const std::string base = sanitizeAgentName(rawName);
    if (base.empty()) return {{}, {}};

    const fs::path wtRoot = agentWorktreesRoot(repoRoot);
    auto isTaken = [&](const std::string& candidate) {
        for (const auto& n : existingNames) {
            if (equalsIgnoreCaseAscii(n, candidate)) return true;
        }
        const std::string branch = agentBranchName(candidate);
        for (const auto& b : existingBranches) {
            if (equalsIgnoreCaseAscii(b, branch)) return true;
        }
        std::error_code ec;
        if (fs::exists(wtRoot / core::pathFromUtf8(candidate), ec)) return true;
        return false;
    };

    std::string chosen = base;
    for (int suffix = 2; isTaken(chosen); ++suffix) {
        chosen = base + "-" + std::to_string(suffix);
    }
    return {chosen, wtRoot / core::pathFromUtf8(chosen)};
}

std::string defaultForkAgentName(const fs::path& repoRoot,
                                 std::string_view parentName,
                                 const std::vector<std::string>& existingNames,
                                 const std::vector<std::string>& existingBranches) {
    const std::string cleanParent = sanitizeAgentName(parentName);
    const std::string forkWord = "fork";  // ブランチ名に使うので、表示の言語によらず ASCII にする
    const std::string prefix = cleanParent.empty() ? forkWord : (cleanParent + "-" + forkWord);
    const fs::path wtRoot = repoRoot.empty() ? fs::path() : agentWorktreesRoot(repoRoot);

    auto isTaken = [&](const std::string& candidate) {
        for (const auto& n : existingNames) {
            if (equalsIgnoreCaseAscii(n, candidate)) return true;
        }
        const std::string branch = agentBranchName(candidate);
        for (const auto& b : existingBranches) {
            if (equalsIgnoreCaseAscii(b, branch)) return true;
        }
        if (!wtRoot.empty()) {
            std::error_code ec;
            if (fs::exists(wtRoot / core::pathFromUtf8(candidate), ec)) return true;
        }
        return false;
    };

    for (int n = 1;; ++n) {
        const std::string candidate = sanitizeAgentName(prefix + "-" + std::to_string(n));
        if (!isTaken(candidate)) return candidate;
    }
}

std::vector<AgentTaskTreeNode> buildAgentTaskTree(const std::vector<AgentTask>& tasks) {
    std::vector<AgentTaskTreeNode> out;
    out.reserve(tasks.size());
    std::vector<bool> visited(tasks.size(), false);

    auto hasParentInList = [&](const AgentTask& t) {
        if (t.parentName.empty()) return false;
        for (const auto& other : tasks) {
            if (other.name == t.parentName && other.name != t.name) return true;
        }
        return false;
    };

    auto visit = [&](auto&& self, size_t idx, int depth) -> void {
        if (visited[idx]) return;
        visited[idx] = true;
        out.push_back({idx, depth});
        const std::string& myName = tasks[idx].name;
        for (size_t i = 0; i < tasks.size(); ++i) {
            if (!visited[i] && tasks[i].parentName == myName) {
                self(self, i, depth + 1);
            }
        }
    };

    for (size_t i = 0; i < tasks.size(); ++i) {
        if (!hasParentInList(tasks[i])) {
            visit(visit, i, 0);
        }
    }
    // 念のため循環などで残った要素も出す
    for (size_t i = 0; i < tasks.size(); ++i) {
        if (!visited[i]) visit(visit, i, 0);
    }
    return out;
}

AgentStatus computeAgentStatus(bool terminalAlive, uint64_t lastOutputMs, uint64_t nowMs, uint64_t thresholdMs) {
    if (!terminalAlive) return AgentStatus::Exited;
    if (lastOutputMs > 0 && nowMs >= lastOutputMs && (nowMs - lastOutputMs) >= thresholdMs) {
        return AgentStatus::WaitingInput;
    }
    return AgentStatus::Running;
}

json::Value serializeAgentTasks(const std::vector<AgentTask>& tasks) {
    auto arr = json::Value::makeArray();
    for (const auto& t : tasks) {
        auto o = json::Value::makeObject();
        o.set("id", t.id)
            .set("name", t.name)
            .set("branch", t.branch)
            .set("baseBranch", t.baseBranch)
            .set("worktree", core::pathUtf8(t.worktree))
            .set("toolId", t.toolId)
            .set("toolName", t.toolName)
            .set("toolCommand", t.toolCommand);
        if (!t.parentName.empty() || !t.forkedPrompt.empty()) {
            auto p = json::Value::makeObject();
            p.set("name", t.parentName).set("prompt", t.forkedPrompt);
            o.set("parent", std::move(p));
        }
        if (!t.sessionId.empty()) {
            o.set("sessionId", t.sessionId);
        }
        arr.push(std::move(o));
    }
    return arr;
}

std::vector<AgentTask> deserializeAgentTasks(const json::Value& value) {
    std::vector<AgentTask> out;
    if (!value.isArray()) return out;
    for (const auto& item : value.array) {
        if (!item.isObject()) continue;
        AgentTask t;
        t.id = item["id"].str();
        t.name = item["name"].str();
        t.branch = item["branch"].str();
        t.baseBranch = item["baseBranch"].str();
        t.worktree = core::pathFromUtf8(item["worktree"].str());
        t.toolId = item["toolId"].str("shell");
        t.toolName = item["toolName"].str();
        t.toolCommand = item["toolCommand"].str();
        if (!isOwnToolCommand(t.toolCommand)) {
            t.toolCommand = t.toolId == "claude" || t.toolId == "codex" || t.toolId == "agy" ? t.toolId : std::string();
        }
        if (const json::Value* p = item.find("parent"); p && p->isObject()) {
            t.parentName = (*p)["name"].str();
            t.forkedPrompt = (*p)["prompt"].str();
        }
        t.sessionId = item["sessionId"].str();
        if (!isSafeSessionId(t.sessionId)) t.sessionId.clear();
        t.status = AgentStatus::Exited;
        if (t.name.empty() || t.branch.empty() || t.worktree.empty()) continue;
        if (!isSafeRefName(t.branch) || !t.worktree.is_absolute()) continue;
        if (!isSafeRefName(t.baseBranch)) t.baseBranch.clear();
        if (t.id.empty()) t.id = t.name;
        out.push_back(std::move(t));
    }
    return out;
}

AgentDiffStat parseGitNumstat(std::string_view output) {
    AgentDiffStat stat;
    for (const std::string_view line : splitLines(output)) {
        if (line.empty()) continue;
        const size_t t1 = line.find('\t');
        if (t1 == std::string_view::npos) continue;
        const size_t t2 = line.find('\t', t1 + 1);
        if (t2 == std::string_view::npos) continue;
        const std::string_view addStr = line.substr(0, t1);
        const std::string_view delStr = line.substr(t1 + 1, t2 - t1 - 1);
        int addVal = 0;
        int delVal = 0;
        if (addStr != "-") {
            std::from_chars(addStr.data(), addStr.data() + addStr.size(), addVal);
        }
        if (delStr != "-") {
            std::from_chars(delStr.data(), delStr.data() + delStr.size(), delVal);
        }
        stat.files += 1;
        stat.added += addVal;
        stat.deleted += delVal;
    }
    return stat;
}

std::vector<PorcelainEntry> parseGitStatusPorcelainV1Z(std::string_view output) {
    std::vector<PorcelainEntry> out;
    size_t pos = 0;
    while (pos < output.size()) {
        const size_t nul = output.find('\0', pos);
        const std::string_view rec =
            (nul == std::string_view::npos) ? output.substr(pos) : output.substr(pos, nul - pos);
        pos = (nul == std::string_view::npos) ? output.size() : nul + 1;
        if (rec.size() < 4 || rec[2] != ' ') continue;
        PorcelainEntry e;
        e.index = rec[0];
        e.work = rec[1];
        e.path = std::string(rec.substr(3));
        if (e.index == 'R' || e.index == 'C' || e.work == 'R' || e.work == 'C') {
            if (pos < output.size()) {
                const size_t nul2 = output.find('\0', pos);
                const std::string_view orig =
                    (nul2 == std::string_view::npos) ? output.substr(pos) : output.substr(pos, nul2 - pos);
                pos = (nul2 == std::string_view::npos) ? output.size() : nul2 + 1;
                e.origPath = std::string(orig);
            }
        }
        out.push_back(std::move(e));
    }
    return out;
}

std::vector<WorktreeInfo> parseGitWorktreeListPorcelain(std::string_view output) {
    std::vector<WorktreeInfo> out;
    WorktreeInfo current;
    bool active = false;
    auto flush = [&] {
        if (active && !current.path.empty()) {
            out.push_back(std::move(current));
        }
        current = {};
        active = false;
    };

    for (const std::string_view line : splitLines(output)) {
        if (line.empty()) {
            flush();
            continue;
        }
        if (line.starts_with("worktree ")) {
            flush();
            active = true;
            current.path = core::pathFromUtf8(line.substr(9)).make_preferred();
        } else if (line.starts_with("HEAD ")) {
            current.head = std::string(line.substr(5));
        } else if (line.starts_with("branch ")) {
            std::string_view ref = line.substr(7);
            constexpr std::string_view kHeads = "refs/heads/";
            if (ref.starts_with(kHeads)) ref.remove_prefix(kHeads.size());
            current.branch = std::string(ref);
        } else if (line == "bare") {
            current.bare = true;
        } else if (line == "detached") {
            current.detached = true;
        }
    }
    flush();
    return out;
}

std::vector<AgentDiffFile> parseGitDiffNameStatusZ(std::string_view output) {
    std::vector<AgentDiffFile> out;
    size_t pos = 0;
    auto nextToken = [&]() -> std::string_view {
        if (pos >= output.size()) return {};
        const size_t nul = output.find('\0', pos);
        const std::string_view tok =
            (nul == std::string_view::npos) ? output.substr(pos) : output.substr(pos, nul - pos);
        pos = (nul == std::string_view::npos) ? output.size() : nul + 1;
        return tok;
    };

    while (pos < output.size()) {
        const std::string_view statusTok = nextToken();
        if (statusTok.empty()) break;
        const char st = statusTok[0];
        if (st == 'R' || st == 'C') {
            const std::string_view oldP = nextToken();
            const std::string_view newP = nextToken();
            if (!newP.empty()) {
                out.push_back({st, std::string(newP), std::string(oldP), false});
            }
        } else {
            const std::string_view p = nextToken();
            if (!p.empty()) {
                out.push_back({st, std::string(p), {}, false});
            }
        }
    }
    return out;
}

int removeReparsePointsInDir(const fs::path& dir) {
    if (dir.empty()) return 0;
    const DWORD rootAttr = GetFileAttributesW(dir.c_str());
    if (rootAttr == INVALID_FILE_ATTRIBUTES || (rootAttr & FILE_ATTRIBUTE_DIRECTORY) == 0) return 0;
    if ((rootAttr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        // worktree 自体がリンクなら外すだけで中身はたどらない
        return RemoveDirectoryW(dir.c_str()) != FALSE ? 1 : 0;
    }

    int removed = 0;
    std::vector<fs::path> stack{dir};
    while (!stack.empty()) {
        const fs::path current = std::move(stack.back());
        stack.pop_back();
        const std::wstring pattern = (current / L"*").wstring();
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                    FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            const std::wstring_view name(fd.cFileName);
            if (name == L"." || name == L"..") continue;
            const fs::path entry = current / name;
            const bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const bool isReparse = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
            if (isReparse) {
                const BOOL ok = isDir ? RemoveDirectoryW(entry.c_str()) : DeleteFileW(entry.c_str());
                if (ok != FALSE) ++removed;
            } else if (isDir && name != L".git") {
                stack.push_back(entry);
            }
        } while (FindNextFileW(h, &fd) != FALSE);
        FindClose(h);
    }
    return removed;
}

// ---- git 子プロセス操作 ----

fs::path findGitExe(const core::Environment& search) { return core::findOnPath(search, L"git.exe"); }

std::string GitCmdResult::combinedOutput() const {
    if (timedOut) return "git timed out";
    std::string s = core::ensureUtf8(err + (err.empty() || err.ends_with('\n') ? "" : "\n") + out);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

GitCmdResult runGitSync(const fs::path& gitExe,
                        const fs::path& cwd,
                        const std::vector<std::wstring>& args,
                        bool readOnly,
                        DWORD timeoutMs) {
    GitCmdResult res;
    if (gitExe.empty()) return res;

    core::Environment env = core::currentEnvironment();
    for (const wchar_t* name : {L"GIT_DIR", L"GIT_WORK_TREE", L"GIT_INDEX_FILE", L"GIT_PREFIX"}) env.erase(name);
    env[L"GIT_TERMINAL_PROMPT"] = L"0";
    env[L"GIT_EDITOR"] = L"true";
    if (readOnly) env[L"GIT_OPTIONAL_LOCKS"] = L"0";

    core::ProcessOptions o;
    o.exe = gitExe;
    o.cwd = cwd;
    o.env = &env;
    o.args = {L"-c", L"core.quotepath=off"};
    o.args.insert(o.args.end(), args.begin(), args.end());

    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    std::string startErr;
    auto proc = core::Process::start(
        o,
        [&](std::string_view s) {
            std::lock_guard lock(m);
            res.out += s;
        },
        [&](std::string_view s) {
            std::lock_guard lock(m);
            res.err += s;
        },
        [&](int code) {
            std::lock_guard lock(m);
            res.exitCode = code;
            done = true;
            cv.notify_all();
        },
        &startErr);
    if (!proc) {
        res.err = startErr;
        return res;
    }
    proc->closeStdin();
    res.started = true;
    {
        std::unique_lock lock(m);
        if (timeoutMs == INFINITE) {
            cv.wait(lock, [&] { return done; });
        } else {
            res.timedOut = !cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return done; });
        }
    }
    if (!done) {
        proc->kill();
        res.exitCode = -1;
    }
    proc.reset();
    return res;
}

GitRepoInfo queryGitRepoInfo(const fs::path& folder, const core::Environment& search) {
    GitRepoInfo info;
    const fs::path gitExe = findGitExe(search);
    if (gitExe.empty()) {
        info.error = "git not found";
        return info;
    }
    info.gitFound = true;
    if (folder.empty()) return info;

    const auto top = runGitSync(gitExe, folder, {L"rev-parse", L"--show-toplevel"}, true);
    if (!top.ok()) {
        info.error = top.combinedOutput();
        return info;
    }
    const auto topLines = splitLines(top.out);
    if (topLines.empty() || topLines.front().empty()) return info;
    info.isRepo = true;
    info.root = core::pathFromUtf8(trimLine(topLines.front())).make_preferred();

    const auto cur = runGitSync(gitExe, info.root, {L"symbolic-ref", L"--short", L"-q", L"HEAD"}, true);
    if (cur.ok() && isSafeRefName(trimLine(cur.out))) {
        info.currentBranch = trimLine(cur.out);
    }

    const auto refs =
        runGitSync(gitExe, info.root, {L"for-each-ref", L"--format=%(refname:short)", L"refs/heads"}, true);
    if (refs.ok()) {
        for (const auto line : splitLines(refs.out)) {
            const std::string b = trimLine(line);
            if (!b.empty() && isSafeRefName(b)) info.branches.push_back(b);
        }
    }
    if (!info.currentBranch.empty()) {
        auto it = std::ranges::find(info.branches, info.currentBranch);
        if (it != info.branches.end() && it != info.branches.begin()) {
            std::rotate(info.branches.begin(), it, it + 1);
        } else if (it == info.branches.end()) {
            info.branches.insert(info.branches.begin(), info.currentBranch);
        }
    }
    return info;
}

GitCmdResult gitCreateWorktree(const fs::path& gitExe,
                               const fs::path& repoRoot,
                               const std::string& branch,
                               const fs::path& worktreePath,
                               const std::string& baseBranch) {
    std::error_code ec;
    fs::create_directories(worktreePath.parent_path(), ec);
    std::vector<std::wstring> args = {L"worktree", L"add", L"-b", core::toWide(branch), worktreePath.wstring()};
    if (!baseBranch.empty()) args.push_back(core::toWide(baseBranch));
    return runGitSync(gitExe, repoRoot, args, false);
}

GitCmdResult gitCreateWorktreeFromCurrentState(const fs::path& gitExe,
                                               const fs::path& repoRoot,
                                               const fs::path& sourceWorktree,
                                               const std::string& newBranch,
                                               const fs::path& newWorktreePath) {
    std::string startCommit;
    const auto stash = runGitSync(gitExe, sourceWorktree, {L"stash", L"create"}, false);
    if (stash.ok()) {
        startCommit = trimLine(stash.out);
    }
    if (startCommit.empty()) {
        const auto head = runGitSync(gitExe, sourceWorktree, {L"rev-parse", L"HEAD"}, true);
        if (!head.ok()) return head;
        startCommit = trimLine(head.out);
    }
    return gitCreateWorktree(gitExe, repoRoot, newBranch, newWorktreePath, startCommit);
}

WorktreeSummary queryWorktreeSummary(const fs::path& gitExe,
                                     const fs::path& worktreePath,
                                     const std::string& baseBranch) {
    WorktreeSummary s;
    std::error_code ec;
    if (gitExe.empty() || worktreePath.empty() || !fs::exists(worktreePath, ec)) return s;

    std::string mergeBase;
    if (!baseBranch.empty()) {
        const auto mb = runGitSync(gitExe, worktreePath, {L"merge-base", core::toWide(baseBranch), L"HEAD"}, true);
        if (mb.ok()) mergeBase = trimLine(mb.out);
    }
    if (mergeBase.empty()) {
        const auto head = runGitSync(gitExe, worktreePath, {L"rev-parse", L"HEAD"}, true);
        if (head.ok()) mergeBase = trimLine(head.out);
    }

    if (!mergeBase.empty()) {
        const auto num = runGitSync(gitExe, worktreePath, {L"diff", L"--numstat", core::toWide(mergeBase)}, true);
        if (num.ok()) {
            s.diff = parseGitNumstat(num.out);
            s.ok = true;
        }
        const auto rev =
            runGitSync(gitExe, worktreePath, {L"rev-list", L"--count", core::toWide(mergeBase + "..HEAD")}, true);
        if (rev.ok()) {
            const std::string cnt = trimLine(rev.out);
            int val = 0;
            std::from_chars(cnt.data(), cnt.data() + cnt.size(), val);
            s.aheadCommits = val;
        }
    }

    const auto st =
        runGitSync(gitExe, worktreePath, {L"status", L"--porcelain=v1", L"-z", L"--untracked-files=all"}, true);
    if (st.ok()) {
        s.ok = true;
        const auto entries = parseGitStatusPorcelainV1Z(st.out);
        s.hasUncommitted = !entries.empty();
        s.uncommittedFiles = static_cast<int>(entries.size());
        for (const auto& e : entries) {
            if (e.index == '?' && e.work == '?') {
                s.diff.files += 1;
                s.diff.added += countTextLines(worktreePath / core::pathFromUtf8(e.path));
            }
        }
    }
    return s;
}

WorktreeChangedFiles queryWorktreeChangedFiles(const fs::path& gitExe,
                                               const fs::path& worktreePath,
                                               const std::string& baseBranch) {
    WorktreeChangedFiles res;
    std::error_code ec;
    if (gitExe.empty() || worktreePath.empty() || !fs::exists(worktreePath, ec)) {
        res.error = "worktree does not exist";
        return res;
    }

    if (!baseBranch.empty()) {
        const auto mb = runGitSync(gitExe, worktreePath, {L"merge-base", core::toWide(baseBranch), L"HEAD"}, true);
        if (mb.ok()) res.mergeBase = trimLine(mb.out);
    }
    if (res.mergeBase.empty()) {
        const auto head = runGitSync(gitExe, worktreePath, {L"rev-parse", L"HEAD"}, true);
        if (head.ok()) res.mergeBase = trimLine(head.out);
    }
    if (res.mergeBase.empty()) {
        res.error = "cannot determine merge-base";
        return res;
    }

    const auto diff =
        runGitSync(gitExe, worktreePath, {L"diff", L"--name-status", L"-z", core::toWide(res.mergeBase)}, true);
    if (!diff.ok()) {
        res.error = diff.combinedOutput();
        return res;
    }
    res.files = parseGitDiffNameStatusZ(diff.out);

    std::set<std::string> seen;
    for (const auto& f : res.files) seen.insert(f.path);

    const auto st =
        runGitSync(gitExe, worktreePath, {L"status", L"--porcelain=v1", L"-z", L"--untracked-files=all"}, true);
    if (st.ok()) {
        for (const auto& e : parseGitStatusPorcelainV1Z(st.out)) {
            if (e.index == '?' && e.work == '?' && !seen.contains(e.path)) {
                res.files.push_back({'?', e.path, {}, true});
                seen.insert(e.path);
            }
        }
    }
    res.ok = true;
    return res;
}

std::string gitShowFileAtCommit(const fs::path& gitExe,
                                const fs::path& worktreePath,
                                const std::string& commit,
                                const std::string& relPath) {
    if (gitExe.empty() || commit.empty() || relPath.empty()) return {};
    std::string spec = commit + ":" + relPath;
    std::ranges::replace(spec, '\\', '/');
    const auto r = runGitSync(gitExe, worktreePath, {L"show", core::toWide(spec)}, true);
    return r.ok() ? core::ensureUtf8(r.out) : std::string();
}

GitCmdResult gitCommitAll(const fs::path& gitExe, const fs::path& worktreePath, const std::string& message) {
    const auto add = runGitSync(gitExe, worktreePath, {L"add", L"-A"}, false);
    if (!add.ok()) return add;
    return runGitSync(gitExe, worktreePath, {L"commit", L"-m", core::toWide(message)}, false);
}

GitMergeResult gitMergeNoFf(const fs::path& gitExe, const fs::path& repoRoot, const std::string& branch) {
    GitMergeResult res;
    const auto r = runGitSync(gitExe, repoRoot, {L"merge", L"--no-ff", core::toWide(branch)}, false);
    res.ok = r.ok();
    res.output = r.combinedOutput();
    if (!res.ok) {
        const auto unmerged = runGitSync(gitExe, repoRoot, {L"diff", L"--name-only", L"--diff-filter=U"}, true);
        res.conflicted = (unmerged.ok() && !trimLine(unmerged.out).empty()) ||
                         res.output.find("CONFLICT") != std::string::npos;
    }
    return res;
}

GitDiscardResult gitRemoveWorktreeAndBranch(const fs::path& gitExe,
                                            const fs::path& repoRoot,
                                            const fs::path& worktreePath,
                                            const std::string& branch) {
    GitDiscardResult res;
    if (!worktreePath.empty()) {
        res.removedLinks = removeReparsePointsInDir(worktreePath);
    }

    std::string outputs;
    std::error_code ec;
    if (!worktreePath.empty()) {
        const auto rm =
            runGitSync(gitExe, repoRoot, {L"worktree", L"remove", L"--force", worktreePath.wstring()}, false);
        if (!rm.ok()) {
            // worktree が既に消えている場合は prune で整える
            const auto pr = runGitSync(gitExe, repoRoot, {L"worktree", L"prune"}, false);
            if (fs::exists(worktreePath, ec)) {
                outputs += rm.combinedOutput();
            } else if (!pr.ok()) {
                outputs += pr.combinedOutput();
            }
        }
    }

    if (!branch.empty()) {
        const auto br = runGitSync(gitExe, repoRoot, {L"branch", L"-D", core::toWide(branch)}, false);
        if (!br.ok()) {
            const std::string msg = br.combinedOutput();
            if (msg.find("not found") == std::string::npos) {
                if (!outputs.empty()) outputs += "\n";
                outputs += msg;
            }
        }
    }

    res.output = std::move(outputs);
    res.ok = res.output.empty();
    return res;
}

}  // namespace app
