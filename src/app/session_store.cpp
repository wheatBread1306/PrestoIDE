#include "app/session_store.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <exception>
#include <set>

#include "core/files.h"
#include "core/safe_path.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;

namespace {

json::Value loadObject(const fs::path& p) {
    try {
        if (const auto bytes = core::readFile(p)) {
            auto v = json::parse(*bytes);
            if (v.isObject()) return v;
        }
    } catch (const std::exception&) {
        // 壊れた状態は捨てて、初回と同じに始める
    }
    return json::Value::makeObject();
}

fs::path sessionFile(const fs::path& root) {
    uint64_t h = 14695981039346656037ull;  // FNV-1a
    for (const wchar_t c : core::pathKey(root)) {
        h = (h ^ static_cast<uint64_t>(c)) * 1099511628211ull;
    }
    wchar_t hex[17];
    swprintf_s(hex, L"%016llx", static_cast<unsigned long long>(h));
    std::wstring name = root.filename().wstring();
    if (name.empty()) name = L"drive";
    return core::dataDir() / L"sessions" / (name.substr(0, 60) + L"-" + hex + L".json");
}

}  // namespace

std::optional<OpenTarget> resolveTarget(const fs::path& arg) {
    std::error_code ec;
    fs::path p = fs::absolute(arg, ec).lexically_normal();
    if (ec || !fs::exists(p, ec)) return std::nullopt;
    if (!p.has_filename() && p.has_relative_path()) p = p.parent_path();  // 末尾の区切り
    if (fs::is_directory(p, ec)) return OpenTarget{p, p, {}};

    fs::path cmake, repo;
    for (fs::path d = p.parent_path();; d = d.parent_path()) {
        if (fs::exists(d / L"CMakeLists.txt", ec) || fs::exists(d / L"CMakePresets.json", ec)) cmake = d;
        if (fs::exists(d / L".git", ec)) {
            repo = d;
            break;
        }
        if (d == d.parent_path()) break;
    }
    if (!cmake.empty()) return OpenTarget{cmake, cmake, p};
    static constexpr std::array<const wchar_t*, 4> sources{L".c", L".cc", L".cpp", L".cxx"};
    const std::wstring ext = p.extension().wstring();
    const bool lone = std::ranges::any_of(sources, [&](const wchar_t* e) { return _wcsicmp(ext.c_str(), e) == 0; });
    return OpenTarget{lone ? p : p.parent_path(), p.parent_path(), p};
}

std::optional<OpenTarget> chooseStartupTarget(std::span<const std::wstring> args, const json::Value& state, bool otherWindowOpen) {
    if (!args.empty()) {
        for (const auto& a : args) {
            if (a == kNewWindowArg) return std::nullopt;
        }
        return resolveTarget(args.front());
    }
    if (otherWindowOpen) return std::nullopt;
    if (const json::Value* last = state.find("lastClosed")) {
        if (last->isString() && !last->string.empty()) return resolveTarget(core::pathFromUtf8(last->string));
        return std::nullopt;
    }
    for (const auto& p : recentProjects(state))
        if (auto t = resolveTarget(p)) return t;
    return std::nullopt;
}

std::wstring windowInstanceName(const fs::path& dataDir) {
    uint64_t h = 14695981039346656037ull;  // FNV-1a
    for (const wchar_t c : core::pathKey(dataDir)) {
        h = (h ^ static_cast<uint64_t>(c)) * 1099511628211ull;
    }
    wchar_t hex[17];
    swprintf_s(hex, L"%016llx", static_cast<unsigned long long>(h));
    return std::wstring(L"Local\\PrestoIDE.Window.") + hex;
}

json::Value loadState() { return loadObject(core::dataDir() / L"state.json"); }
void saveState(const json::Value& v) { core::writeFileAtomic(core::dataDir() / L"state.json", json::dump(v)); }
json::Value loadSession(const fs::path& root) { return loadObject(sessionFile(root)); }
void saveSession(const fs::path& root, const json::Value& v) {
    const fs::path p = sessionFile(root);
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    core::writeFileAtomic(p, json::dump(v));
}

void addRecent(json::Value& state, const fs::path& project) {
    auto list = recentProjects(state);
    std::erase_if(list, [&](const fs::path& p) { return core::samePath(p, project); });
    list.insert(list.begin(), project.lexically_normal());
    auto v = json::Value::makeArray();
    for (size_t i = 0; i < std::min<size_t>(list.size(), 12); ++i) v.push(core::pathUtf8(list[i]));
    state.set("recent", std::move(v));
}

std::vector<fs::path> recentProjects(const json::Value& state) {
    std::vector<fs::path> r;
    for (const auto& v : state["recent"].array)
        if (v.isString() && !v.string.empty()) r.push_back(core::pathFromUtf8(v.string));
    return r;
}

namespace {

// .git (フォルダーかファイル) があるか。リンクはたどらない。調べられないときは、あることにする
bool hasOwnRepository(const fs::path& dir) {
    if (GetFileAttributesW((dir / L".git").c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    const DWORD error = GetLastError();
    return error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND;
}

}  // namespace

bool isTrusted(const json::Value& state, const fs::path& folder) {
    const std::wstring key = core::pathKey(folder);
    if (key.empty()) return false;
    std::set<std::wstring> named, real;  // 信頼した書き方と、そのリンクの先
    for (const auto& v : state["trusted"].array) {
        if (!v.isString() || v.string.empty()) continue;
        const fs::path base = core::pathFromUtf8(v.string);
        if (const std::wstring k = core::pathKey(base); !k.empty()) named.insert(k);
        if (core::isNetworkPath(base)) continue;  // ネットワークの先は調べに行かない
        if (const auto resolved = core::followLinks(base); resolved && !resolved->network) real.insert(core::pathKey(resolved->path));
    }
    if (named.contains(key)) return true;  // このフォルダー自体を信頼した
    // 配下は信頼する。ただし名前でなく本当の場所で決める (ジャンクションで別の場所を指していることがある)
    const auto opened = core::followLinks(folder);
    if (!opened || opened->network) return false;
    for (fs::path d = opened->path;;) {
        const std::wstring k = core::pathKey(d);
        if (named.contains(k) || real.contains(k)) return true;
        // 後から中に置かれたリポジトリ (clone など) は、上のフォルダーの信頼を受け継がない
        if (hasOwnRepository(d)) return false;
        const fs::path parent = d.parent_path();
        if (parent == d || d == d.root_path()) return false;
        d = parent;
    }
}

void addTrusted(json::Value& state, const fs::path& folder) {
    if (folder.empty() || isTrusted(state, folder)) return;
    auto v = state["trusted"].isArray() ? state["trusted"] : json::Value::makeArray();
    v.push(core::pathUtf8(folder.lexically_normal()));
    state.set("trusted", std::move(v));
}

}  // namespace app
