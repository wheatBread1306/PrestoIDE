#include "app/git_core.h"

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

bool isPushRejected(std::string_view out) {
    return out.find("non-fast-forward") != std::string_view::npos ||
           out.find("fetch first") != std::string_view::npos ||
           out.find("tip of your current branch is behind") != std::string_view::npos ||
           out.find("remote contains work that you do") != std::string_view::npos;
}

}  // namespace app
