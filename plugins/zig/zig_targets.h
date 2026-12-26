// zig プラグインの対象の一覧。build.zig があれば zig build とそのステップ、なければ main.zig の zig run / zig test / zig build-exe。
// ステップの名前は build.zig を読んで拾う。zig build -l は初回に build.zig をコンパイルするので、一覧の時間切れ (10 秒) に間に合わない
#pragma once
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "../runtime-launcher/targets.h"

namespace zig_targets {

namespace fs = std::filesystem;

// src\main.zig:5:2: error: message
inline constexpr const char* kProblems =
    R"([{"regex":"^(\\S.*?\\.(?:zig|zon)):(\\d+):(\\d+): (error|note): (.*)$","file":1,"line":2,"col":3,"severity":4,"message":5}])";

// 行コメントと、\\ で始まる複数行の文字列を空白にする (コメントの中の b.step を拾わない)。文字列の中の // は残す
inline std::string withoutComments(std::string s) {
    char quote = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (quote) {
            if (c == '\\') ++i;
            else if (c == quote || c == '\n') quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if ((c == '/' || c == '\\') && i + 1 < s.size() && s[i + 1] == c) {
            while (i < s.size() && s[i] != '\n') s[i++] = ' ';
        }
    }
    return s;
}

// at から空白を飛ばして、文字列リテラルがあれば中身。\ を含むもの (名前には使わない) と、リテラルでないものは空
inline std::string literalAt(std::string_view s, size_t at) {
    at = s.find_first_not_of(" \t\r\n", at);
    if (at == std::string_view::npos || s[at] != '"') return {};
    const size_t end = s.find_first_of("\"\\\n", at + 1);
    return end == std::string_view::npos || s[end] != '"' ? std::string() : std::string(s.substr(at + 1, end - at - 1));
}

struct BuildFile {
    std::vector<std::string> steps;  // b.step("名前", ...) の名前。書いた順
    std::string exe;                 // 最初の addExecutable の名前。変数で渡しているときなど、読めなければ空
};

inline BuildFile parseBuild(std::string text) {
    const std::string s = withoutComments(std::move(text));
    BuildFile out;
    constexpr std::string_view kStep = ".step(", kExe = ".addExecutable(", kName = ".name";
    for (size_t i = s.find(kStep); i != std::string::npos; i = s.find(kStep, i + 1)) {
        std::string name = literalAt(s, i + kStep.size());
        if (!name.empty() && std::ranges::find(out.steps, name) == out.steps.end()) out.steps.push_back(std::move(name));
    }
    if (const size_t i = s.find(kExe); i != std::string::npos) {
        if (const size_t n = s.find(kName, i); n != std::string::npos) {
            if (const size_t eq = s.find_first_not_of(" \t\r\n", n + kName.size()); eq != std::string::npos && s[eq] == '=')
                out.exe = literalAt(s, eq + 1);
        }
    }
    return out;
}

inline std::string readAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

inline std::string list(const fs::path& folder) {
    using targets::array;
    using targets::quote;
    using targets::str;
    const std::string launch = "{plugin}/bin/zig-launch.exe";
    // --color off: 進捗の表示も止まる。進捗は画面の行を消して書き直すので、残っていると、エラーの行が読み終えた行の上に出て拾えない
    const std::string cwd = quote(str(folder));
    std::string out = "[";
    // program: デバッグする exe。空ならデバッグなし。まだビルドしていなくても対象に付ける (一覧はビルドの後に作り直されない)
    const auto add = [&](const std::string& name, const char* kind, const std::vector<std::string>& command, const fs::path& program = {}) {
        if (out.size() > 1) out += ",";
        out += "{\"name\":" + quote(name) + ",\"kind\":\"" + kind + "\",\"command\":" + array(command) + ",\"cwd\":" + cwd + ",\"problems\":" + kProblems;
        if (!program.empty())
            out += ",\"debug\":{\"type\":\"lldb-zig\",\"request\":\"launch\",\"program\":" + quote(str(program)) + ",\"cwd\":" + cwd + ",\"terminal\":\"console\"}";
        out += "}";
    };

    std::error_code ec;
    if (fs::exists(folder / L"build.zig", ec)) {
        const BuildFile b = parseBuild(readAll(folder / L"build.zig"));
        const fs::path exe = b.exe.empty() ? fs::path() : folder / L"zig-out" / L"bin" / fs::path(std::u8string(b.exe.begin(), b.exe.end()) + u8".exe");
        add("zig build", "build", {launch, "build", "--color", "off"}, exe);
        for (const auto& step : b.steps) add("zig build " + step, step == "run" || step == "test" ? "run" : "build", {launch, "build", step, "--color", "off"}, step == "run" ? exe : fs::path());
    } else if (fs::exists(folder / L"main.zig", ec)) {
        add("zig run main.zig", "run", {launch, "run", "main.zig", "--color", "off"}, folder / L"main.exe");
        add("zig test main.zig", "run", {launch, "test", "main.zig", "--color", "off"});
        // -gdwarf32: LLDB は Zig の PDB から行しか読めず、変数が出ない。DWARF なら出る
        add("zig build-exe main.zig", "build", {launch, "build-exe", "main.zig", "-gdwarf32", "--color", "off"}, folder / L"main.exe");
    }
    return out + "]";
}

}  // namespace zig_targets
