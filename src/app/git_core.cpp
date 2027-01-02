#include "app/git_core.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <optional>

namespace app {

namespace {

// 空白で区切られた項目を 1 つ取り出す。無ければ nullopt
std::optional<std::string_view> field(std::string_view& s) {
    const size_t at = s.find(' ');
    if (at == std::string_view::npos) return std::nullopt;
    const std::string_view r = s.substr(0, at);
    s.remove_prefix(at + 1);
    return r;
}

int number(std::string_view s) {
    int n = 0;
    std::from_chars(s.data(), s.data() + s.size(), n);
    return n;
}

void parseHeader(std::string_view s, GitStatus& r) {
    const auto name = field(s);
    if (!name) return;
    if (*name == "branch.oid") {
        r.unborn = s == "(initial)";
        return;
    }
    if (*name == "branch.head") {
        r.branch = s;
        return;
    }
    if (*name == "branch.upstream") {
        r.upstream = s;
        return;
    }
    if (*name != "branch.ab") return;
    const auto ahead = field(s);
    if (!ahead || ahead->size() < 2 || s.size() < 2) return;
    r.hasAb = true;
    r.ahead = number(ahead->substr(1));
    r.behind = number(s.substr(1));
}

// 種類の文字より後ろ。skip は XY とパスの間の項目の数
std::optional<GitEntry> parseEntry(std::string_view s, int skip) {
    const auto xy = field(s);
    if (!xy || xy->size() != 2) return std::nullopt;
    for (int i = 0; i < skip; ++i)
        if (!field(s)) return std::nullopt;
    if (s.empty()) return std::nullopt;
    GitEntry e;
    e.path = s;
    e.index = (*xy)[0];
    e.work = (*xy)[1];
    return e;
}

}  // namespace

GitStatus parseStatus(std::string_view out) {
    GitStatus r;
    const auto next = [&] {
        const size_t at = out.find('\0');
        const std::string_view s = out.substr(0, at);
        out.remove_prefix(at == std::string_view::npos ? out.size() : at + 1);
        return s;
    };
    while (!out.empty()) {
        std::string_view s = next();
        const auto kind = field(s);
        if (!kind || kind->size() != 1) continue;
        std::optional<GitEntry> e;
        switch ((*kind)[0]) {
            case '#': parseHeader(s, r); break;
            case '1': e = parseEntry(s, 6); break;
            case '2': {
                e = parseEntry(s, 7);
                const std::string_view old = next();  // 元の名前は次の区切りに来る
                if (e) e->oldPath = old;
                break;
            }
            case 'u':
                e = parseEntry(s, 8);
                if (e) e->conflicted = true;
                break;
            case '?':
                if (s.empty()) break;
                e.emplace();
                e->path = s;
                e->index = e->work = '?';
                break;
            default: break;
        }
        if (e) r.entries.push_back(std::move(*e));
    }
    return r;
}

namespace {

std::string_view trimSpaces(std::string_view s) {
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
    return s;
}

std::vector<GitRef> parseRefs(std::string_view s, bool& head) {
    std::vector<GitRef> refs;
    while (!s.empty()) {
        const size_t at = s.find(',');
        std::string_view part = trimSpaces(s.substr(0, at));
        s.remove_prefix(at == std::string_view::npos ? s.size() : at + 1);
        if (part.empty()) continue;
        if (part == "HEAD") {
            head = true;
            refs.push_back({GitRef::Kind::Head, "HEAD"});
        } else if (part.starts_with("HEAD -> ")) {
            head = true;
            part.remove_prefix(8);
            if (part.starts_with("refs/heads/")) part.remove_prefix(11);
            refs.push_back({GitRef::Kind::Head, std::string(part)});
        } else if (part.starts_with("tag: ")) {
            part.remove_prefix(5);
            if (part.starts_with("refs/tags/")) part.remove_prefix(10);
            refs.push_back({GitRef::Kind::Tag, std::string(part)});
        } else if (part.starts_with("refs/heads/")) {
            part.remove_prefix(11);
            refs.push_back({GitRef::Kind::Local, std::string(part)});
        } else if (part.starts_with("refs/remotes/")) {
            part.remove_prefix(13);
            if (part.find(" -> ") != std::string_view::npos || part.ends_with("/HEAD")) continue;
            refs.push_back({GitRef::Kind::Remote, std::string(part)});
        } else if (part.starts_with("refs/tags/")) {
            part.remove_prefix(10);
            refs.push_back({GitRef::Kind::Tag, std::string(part)});
        } else {
            refs.push_back({GitRef::Kind::Other, std::string(part)});
        }
    }
    return refs;
}

}  // namespace

std::vector<GitCommit> parseLog(std::string_view out) {
    std::vector<GitCommit> commits;
    while (!out.empty()) {
        const size_t nul = out.find('\0');
        std::string_view rec = out.substr(0, nul);
        out.remove_prefix(nul == std::string_view::npos ? out.size() : nul + 1);
        if (rec.empty()) continue;

        auto take = [&]() -> std::optional<std::string_view> {
            const size_t sep = rec.find('\x1f');
            if (sep == std::string_view::npos) return std::nullopt;
            const std::string_view f = rec.substr(0, sep);
            rec.remove_prefix(sep + 1);
            return f;
        };
        const auto hash = take();
        const auto parents = take();
        const auto refs = take();
        const auto author = take();
        const auto timeStr = take();
        if (!hash || hash->empty() || !parents || !refs || !author || !timeStr) continue;

        GitCommit c;
        c.hash = std::string(*hash);
        std::string_view ps = *parents;
        while (!ps.empty()) {
            const size_t sp = ps.find(' ');
            const std::string_view p = ps.substr(0, sp);
            ps.remove_prefix(sp == std::string_view::npos ? ps.size() : sp + 1);
            if (!p.empty()) c.parents.emplace_back(p);
        }
        c.refs = parseRefs(*refs, c.head);
        c.author = std::string(*author);
        std::from_chars(timeStr->data(), timeStr->data() + timeStr->size(), c.time);
        c.subject = std::string(rec);
        commits.push_back(std::move(c));
    }
    return commits;
}

std::vector<GitBranch> parseBranches(std::string_view out) {
    std::vector<GitBranch> r;
    while (!out.empty()) {
        const size_t nl = out.find('\n');
        std::string_view line = out.substr(0, nl);
        out.remove_prefix(nl == std::string_view::npos ? out.size() : nl + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        const size_t a = line.find('\x1f');
        if (a == std::string_view::npos) continue;
        const std::string_view head = line.substr(0, a);
        line.remove_prefix(a + 1);
        const size_t b = line.find('\x1f');
        const std::string_view name = line.substr(0, b);
        if (name.empty() || name.front() == '(') continue;  // (HEAD detached at ...) など
        GitBranch br;
        br.name = std::string(name);
        if (b != std::string_view::npos) br.upstream = std::string(line.substr(b + 1));
        br.current = head == "*";
        r.push_back(std::move(br));
    }
    return r;
}

bool isValidBranchName(std::string_view name) {
    if (name.empty() || name == "@" || name.front() == '-' || name.front() == '/' || name.back() == '/' || name.back() == '.') return false;
    if (name.find("..") != std::string_view::npos || name.find("//") != std::string_view::npos || name.find("@{") != std::string_view::npos) return false;
    for (const char ch : name) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7f || std::string_view(" ~^:?*[\\").find(ch) != std::string_view::npos) return false;
    }
    size_t start = 0;
    while (start <= name.size()) {  // 各要素は "." で始まらず、".lock" で終わらない
        size_t end = name.find('/', start);
        if (end == std::string_view::npos) end = name.size();
        const std::string_view part = name.substr(start, end - start);
        if (part.front() == '.' || part.ends_with(".lock")) return false;
        start = end + 1;
    }
    return true;
}

std::string remoteBranchLocalName(std::string_view remoteRef) {
    if (remoteRef.empty() || remoteRef.front() == '/' || remoteRef.back() == '/') return {};
    const size_t slash = remoteRef.find('/');
    if (slash == std::string_view::npos) return {};
    const std::string_view local = remoteRef.substr(slash + 1);
    if (local.empty() || !isValidBranchName(local)) return {};
    return std::string(local);
}

bool isBranchNotMerged(std::string_view out) {
    return out.find("is not fully merged") != std::string_view::npos || out.find("not fully merged") != std::string_view::npos;
}

bool isValidCommitHash(std::string_view hash) {
    if (hash.size() < 4 || hash.size() > 64) return false;
    for (const char ch : hash) {
        const bool hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
        if (!hex) return false;
    }
    return true;
}

bool isPushRejected(std::string_view out) {
    return out.find("non-fast-forward") != std::string_view::npos ||
           out.find("fetch first") != std::string_view::npos ||
           out.find("tip of your current branch is behind") != std::string_view::npos ||
           out.find("remote contains work that you do") != std::string_view::npos;
}

bool isValidRepoName(std::string_view name) {
    if (name.empty() || name.size() > 100 || name == "." || name == ".." || name.ends_with(".git")) return false;
    for (const char ch : name) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-';
        if (!ok) return false;
    }
    return true;
}

std::string defaultRepoName(std::string_view folderName) {
    std::string s;
    for (const char ch : folderName) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-';
        const char c = ok ? ch : '-';
        if (c == '-' && !s.empty() && s.back() == '-' && !ok) continue;  // 使えない文字が続くときは 1 つにまとめる
        s += c;
    }
    while (!s.empty() && s.front() == '-') s.erase(s.begin());
    while (!s.empty() && s.back() == '-') s.pop_back();
    if (s.size() > 100) s.resize(100);
    return isValidRepoName(s) ? s : std::string();
}

std::vector<std::string> ghCreateArgs(const GhCreateOptions& o) {
    std::vector<std::string> a = {"repo", "create", o.name, o.isPrivate ? "--private" : "--public", "--source", ".", "--remote", "origin"};
    if (!o.description.empty()) {
        a.push_back("--description");
        a.push_back(o.description);
    }
    return a;
}

GhAuth parseGhAuthStatus(int exitCode, std::string_view out) {
    GhAuth r;
    r.loggedIn = exitCode == 0;
    constexpr std::string_view key = " account ";
    const size_t at = out.find("Logged in to ");
    if (at != std::string_view::npos) {
        const size_t k = out.find(key, at);
        const size_t eol = out.find('\n', at);
        if (k != std::string_view::npos && (eol == std::string_view::npos || k < eol)) {
            std::string_view rest = out.substr(k + key.size());
            const size_t end = rest.find_first_of(" \r\n");
            r.account = std::string(rest.substr(0, end));
        }
    }
    return r;
}

GhFailure classifyGhCreateFailure(std::string_view out) {
    const auto has = [&](std::string_view s) { return out.find(s) != std::string_view::npos; };
    if (has("Name already exists") || has("already exists on this account") || has("name already exists")) return GhFailure::NameTaken;
    if (has("gh auth login") || has("not logged in") || has("HTTP 401") || has("Bad credentials")) return GhFailure::NotLoggedIn;
    return GhFailure::Other;
}

RemotePlan planRemote(bool isRepository, bool hasOrigin, bool hasCommits) {
    RemotePlan p;
    if (hasOrigin) {
        p.originExists = true;
        return p;
    }
    if (!isRepository) p.steps.push_back(RemoteStep::Init);
    p.steps.push_back(RemoteStep::Create);
    if (hasCommits) p.steps.push_back(RemoteStep::Push);
    return p;
}

SyncFailure classifySyncFailure(std::string_view out) {
    const auto has = [&](std::string_view needle) { return out.find(needle) != std::string_view::npos; };
    // 分かれてしまったブランチ (fast-forward できない)
    if (has("Not possible to fast-forward") || has("Diverging branches") || has("have diverged") || has("refusing to merge unrelated histories"))
        return SyncFailure::Diverged;
    // 作業中の変更や未追跡のファイルを上書きしてしまうとき
    if (has("would be overwritten by merge") || has("would be overwritten by checkout") || has("Please commit your changes or stash them") ||
        has("untracked working tree files would be overwritten"))
        return SyncFailure::WouldOverwrite;
    if (has("There is no tracking information") || has("no upstream configured") || has("has no upstream branch") ||
        has("You asked to pull from the remote") || has("Your configuration specifies to merge with the ref"))
        return SyncFailure::NoUpstream;
    if (has("No remote repository specified") || has("No configured push destination") || has("does not appear to be a git repository") ||
        has("No such remote"))
        return SyncFailure::NoRemote;
    if (has("Authentication failed") || has("could not read Username") || has("could not read Password") || has("Permission denied") ||
        has("terminal prompts disabled") || has("Invalid username or password") || has("Host key verification failed") ||
        has("Repository not found"))
        return SyncFailure::Auth;
    if (has("Could not resolve host") || has("unable to access") || has("Connection timed out") || has("Connection refused") ||
        has("Could not read from remote repository") || has("Failed to connect") || has("Network is unreachable"))
        return SyncFailure::Network;
    return SyncFailure::Other;
}

SyncButtons syncButtons(const SyncInputs& in) {
    SyncButtons b;
    if (in.busy || !in.hasRemote) return b;
    b.fetch = true;
    b.pull = in.hasUpstream && !in.detached;
    return b;
}

bool isSafeRepoPath(std::string_view path) {
    if (path.empty() || path.size() >= 32768) return false;
    if (path.front() == '/' || path.back() == '/' || path.find('\\') != std::string_view::npos || path.find(':') != std::string_view::npos) return false;
    if (path.find('\0') != std::string_view::npos) return false;
    while (!path.empty()) {
        const size_t at = path.find('/');
        const std::string_view part = path.substr(0, at);
        if (part.empty() || part == "." || part == "..") return false;
        std::string lower(part);
        for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lower == ".git") return false;
        if (at == std::string_view::npos) break;
        path.remove_prefix(at + 1);
    }
    return true;
}

DiscardPlan planDiscard(const GitEntry& e) {
    DiscardPlan p;
    if (e.conflicted || e.index == 'U' || e.work == 'U') {
        p.kind = DiscardKind::Conflicted;
        return p;
    }
    if (e.path.ends_with('/')) {  // 中にある別のリポジトリ
        p.kind = DiscardKind::Directory;
        return p;
    }
    if (!isSafeRepoPath(e.path)) return p;
    if (e.index == '?') {
        p.kind = DiscardKind::Delete;
        p.paths = {e.path};
    } else if (e.index == 'R' || e.work == 'R') {
        if (!isSafeRepoPath(e.oldPath)) return p;
        p.kind = DiscardKind::Rename;
        p.paths = {e.oldPath, e.path};
    } else if (e.index == 'A' || e.index == 'C' || e.work == 'A' || e.work == 'C') {
        p.kind = DiscardKind::RemoveNew;
        p.paths = {e.path};
    } else {
        p.kind = DiscardKind::Restore;
        p.paths = {e.path};
    }
    return p;
}

std::vector<std::string> discardArgs(const DiscardPlan& plan) {
    if (plan.refused() || plan.paths.empty()) return {};
    // --literal-pathspecs: "*" や "[" を含む名前を、パターンとして広げさせない
    std::vector<std::string> a = {"--literal-pathspecs"};
    if (plan.kind == DiscardKind::Delete) {
        // 未追跡のこの 1 つだけ。-d や -x は付けない
        a.insert(a.end(), {"clean", "-f", "--"});
    } else {
        // index と作業ツリーの両方を HEAD に戻す (ステージ済みでも戻る)。HEAD にないパスは消える
        a.insert(a.end(), {"restore", "--source=HEAD", "--staged", "--worktree", "--"});
    }
    a.insert(a.end(), plan.paths.begin(), plan.paths.end());
    return a;
}

AmendDecision planAmend(const AmendInputs& in) {
    if (!in.hasCommit) return AmendDecision::NoCommit;
    if (in.isMerge) return AmendDecision::Merge;  // マージコミットは直さない (ターミナルで)
    return in.pushed ? AmendDecision::Pushed : AmendDecision::Ok;
}

std::vector<GitStash> parseStashList(std::string_view out) {
    std::vector<GitStash> r;
    while (!out.empty()) {
        const size_t nl = out.find('\n');
        std::string_view line = out.substr(0, nl);
        out.remove_prefix(nl == std::string_view::npos ? out.size() : nl + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        const size_t a = line.find('\x1f');
        if (a == std::string_view::npos) continue;
        const std::string_view ref = line.substr(0, a);
        line.remove_prefix(a + 1);
        const size_t b = line.find('\x1f');
        if (b == std::string_view::npos) continue;
        const std::string_view time = line.substr(0, b);
        constexpr std::string_view prefix = "stash@{";
        if (!ref.starts_with(prefix) || !ref.ends_with('}')) continue;
        const std::string_view num = ref.substr(prefix.size(), ref.size() - prefix.size() - 1);
        if (num.empty() || num.size() > 6 || num.find_first_not_of("0123456789") != std::string_view::npos) continue;
        GitStash st;
        st.index = std::stoi(std::string(num));
        if (!time.empty() && time.size() < 19 && time.find_first_not_of("0123456789") == std::string_view::npos) st.time = std::stoll(std::string(time));
        st.message = std::string(line.substr(b + 1));
        r.push_back(std::move(st));
    }
    return r;
}

bool isStashIndexInList(const std::vector<GitStash>& list, int index) {
    return index >= 0 && std::ranges::any_of(list, [index](const GitStash& s) { return s.index == index; });
}

std::string stashRef(int index) { return "stash@{" + std::to_string(index) + "}"; }

std::vector<std::string> stashArgs(StashOp op, const std::vector<GitStash>& list, int index) {
    if (!isStashIndexInList(list, index)) return {};
    const char* verb = op == StashOp::Apply ? "apply" : op == StashOp::Pop ? "pop" : "drop";
    return {"stash", verb, stashRef(index)};
}

std::vector<std::string> stashPushArgs(const std::string& message) {
    std::vector<std::string> a{"stash", "push", "-u"};
    if (message.find_first_not_of(" \t\r\n") != std::string::npos) {
        a.push_back("-m");
        a.push_back(message);
    }
    return a;
}

StashAge stashAge(int64_t now, int64_t then) {
    const int64_t sec = now > then ? now - then : 0;
    if (sec < 60) return {0, 'm'};
    if (sec < 3600) return {static_cast<int>(sec / 60), 'm'};
    if (sec < 86400) return {static_cast<int>(sec / 3600), 'h'};
    return {static_cast<int>(std::min<int64_t>(sec / 86400, 99999)), 'd'};
}

}  // namespace app
