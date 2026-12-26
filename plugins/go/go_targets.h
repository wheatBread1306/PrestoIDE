// go プラグインの対象の一覧。go.mod のあるフォルダーから、go build / go test / go vet と、main パッケージごとの go run を作る
#pragma once
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "../runtime-launcher/targets.h"

namespace go_targets {

namespace fs = std::filesystem;

// コンパイラと vet: .\main.go:5:2: undefined: x (先頭に "vet: " が付くことがある)。テストの失敗: "    C:/p/a_test.go:10: want 1" (桁はない)
inline constexpr const char* kProblems =
    R"([{"regex":"^(?:vet: )?(\\S.*?\\.go):(\\d+):(\\d+): (.*)$","file":1,"line":2,"col":3,"message":4},)"
    R"({"regex":"^\\s+(\\S.*?\\.go):(\\d+): (.*)$","file":1,"line":2,"message":3}])";

inline constexpr int kMaxDepth = 5;
inline constexpr size_t kMaxPackages = 30;
inline constexpr size_t kMaxFolders = 2000;  // 一覧は 10 秒で打ち切られる。大きなリポジトリでも十分に速く終わる数

// コメントを飛ばして最初の package 節を読み、main か。//go:build ignore のファイル (go run で単体で動かす道具) は数えない
inline bool isMainSource(std::string_view s) {
    if (s.starts_with("\xEF\xBB\xBF")) s.remove_prefix(3);
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n') {
            ++i;
        } else if (s.substr(i).starts_with("//")) {
            const size_t end = std::min(s.find('\n', i), s.size());
            std::string_view line = s.substr(i, end - i);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
            if (line == "//go:build ignore") return false;
            i = end;
        } else if (s.substr(i).starts_with("/*")) {
            const size_t end = s.find("*/", i + 2);
            if (end == std::string_view::npos) return false;
            i = end + 2;
        } else {
            break;
        }
    }
    s.remove_prefix(i);
    if (!s.starts_with("package")) return false;
    s.remove_prefix(7);
    const size_t name = s.find_first_not_of(" \t");
    if (name == 0 || name == std::string_view::npos) return false;
    s.remove_prefix(name);
    return s.starts_with("main") && (s.size() == 4 || std::string_view(" \t\r\n;/").find(s[4]) != std::string_view::npos);
}

inline bool hasMain(const fs::path& dir) {
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::wstring name = it->path().filename().wstring();
        std::error_code fileEc;
        if (!name.ends_with(L".go") || name.ends_with(L"_test.go") || name.starts_with(L"_") || name.starts_with(L".") ||
            !it->is_regular_file(fileEc))
            continue;
        std::ifstream f(it->path(), std::ios::binary);
        std::string head(16384, '\0');  // ライセンス文のあとの package 節まで届けばよい
        f.read(head.data(), static_cast<std::streamsize>(head.size()));
        head.resize(static_cast<size_t>(f.gcount()));
        if (isMainSource(head)) return true;
    }
    return false;
}

// main パッケージのフォルダー (folder からの相対。folder 自身は "")。go と同じく、_ と . で始まる名前、testdata、vendor、別のモジュールは見ない
inline std::vector<fs::path> mainPackages(const fs::path& folder) {
    std::vector<fs::path> out;
    std::vector<std::pair<fs::path, int>> queue{{fs::path(), 0}};
    for (size_t i = 0; i < queue.size() && i < kMaxFolders && out.size() < kMaxPackages; ++i) {
        const auto [rel, depth] = queue[i];
        const fs::path dir = rel.empty() ? folder : folder / rel;
        if (hasMain(dir)) out.push_back(rel);
        if (depth >= kMaxDepth) continue;
        std::vector<fs::path> children;
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code e;
            const std::wstring name = it->path().filename().wstring();
            if (!it->is_directory(e) || it->is_symlink(e) || name.starts_with(L".") || name.starts_with(L"_") || name == L"testdata" ||
                name == L"vendor" || name == L"node_modules" || fs::exists(it->path() / L"go.mod", e))
                continue;
            children.push_back(rel / it->path().filename());
        }
        std::ranges::sort(children);
        for (auto& c : children) queue.emplace_back(std::move(c), depth + 1);
    }
    return out;
}

inline std::string list(const fs::path& folder) {
    using targets::array;
    using targets::quote;
    using targets::str;
    std::error_code ec;
    if (!fs::exists(folder / L"go.mod", ec)) return "[]";
    const std::string launch = "{plugin}/bin/go-launch.exe";
    const std::string tail = ",\"cwd\":" + quote(str(folder)) + ",\"problems\":" + kProblems;
    const auto item = [&](const std::string& name, const char* kind, const std::vector<std::string>& command) {
        return "{\"name\":" + quote(name) + ",\"kind\":\"" + kind + "\",\"command\":" + array(command) + tail;
    };

    std::string out = "[" + item("go build", "build", {launch, "build", "./..."}) + "}";
    for (const fs::path& rel : mainPackages(folder)) {
        const auto generic = rel.generic_u8string();
        const std::string package = rel.empty() ? "." : "./" + std::string(generic.begin(), generic.end());
        out += "," + item("go run " + package, "run", {launch, "run", package}) +
               // dlv は dlvCwd でビルドし、cwd で動かす。remote: 出力をデバッグの画面に届ける
               ",\"debug\":{\"type\":\"go\",\"request\":\"launch\",\"mode\":\"debug\",\"program\":" + quote(str(folder / rel)) +
               ",\"dlvCwd\":" + quote(str(folder)) + ",\"cwd\":" + quote(str(folder)) + ",\"outputMode\":\"remote\"}}";
    }
    out += "," + item("go test", "run", {launch, "test", "-fullpath", "./..."}) + "}";
    out += "," + item("go vet", "build", {launch, "vet", "./..."}) + "}";
    return out + "]";
}

}  // namespace go_targets
