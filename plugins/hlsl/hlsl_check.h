// hlsl プラグインの検査の中身: 検査するファイルの選別、DXC の引数、DXC の出力から診断への変換
#pragma once
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "core/files.h"
#include "core/json.h"
#include "core/text.h"

namespace hlsl {

namespace fs = std::filesystem;

struct Diag {
    int line = 0, col = 0;  // 0 始まり。col はバイト数
    int severity = 1;       // LSP: 1 エラー、2 警告
    std::string message;
};

// .hlsli は単体では成り立たないことがある (先に取り込むファイルの宣言を使う) ので検査しない。取り込む側の検査で誤りが見つかる
inline bool isChecked(const fs::path& file) {
    std::wstring e = file.extension().wstring();
    for (auto& c : e) c = static_cast<wchar_t>(towlower(c));
    return e == L".hlsl" || e == L".fx";
}

// ファイルのフォルダーから root まで上に探した dxc_flags.txt。1 行に 1 つの引数、# で始まる行は注釈。なければ空
inline fs::path findFlagsFile(const fs::path& file, const fs::path& root) {
    std::error_code ec;
    for (fs::path dir = file.parent_path(); !dir.empty(); dir = dir.parent_path()) {
        if (fs::is_regular_file(dir / L"dxc_flags.txt", ec)) return dir / L"dxc_flags.txt";
        if (root.empty() || core::samePath(dir, root) || dir == dir.root_path()) break;
    }
    return {};
}

inline std::vector<std::wstring> parseFlags(std::string_view text) {
    std::vector<std::wstring> out;
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    while (!text.empty()) {
        const size_t nl = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, nl);
        text.remove_prefix(std::min(nl + 1, text.size()));
        const size_t a = line.find_first_not_of(" \t\r");
        if (a == std::string_view::npos || line[a] == '#') continue;
        line = line.substr(a, line.find_last_not_of(" \t\r") - a + 1);
        out.push_back(core::toWide(line));
    }
    return out;
}

// source: 編集中の中身を書いた一時ファイル。取り込みは元のファイルの場所から探す
inline std::vector<std::wstring> arguments(const fs::path& file, const fs::path& source, const std::vector<std::wstring>& flags) {
    std::vector<std::wstring> out{L"-nologo", L"-Fo", L"NUL", L"-I", file.parent_path().wstring()};
    const bool profile = std::ranges::any_of(flags, [](const std::wstring& f) { return f.starts_with(L"-T") || f.starts_with(L"/T"); });
    if (!profile) {
        // ライブラリとして調べる: エントリーポイントの名前とシェーダーの種類を聞かなくても、すべての関数の誤りが見つかる
        out.insert(out.end(), {L"-T", L"lib_6_8", L"-Wno-misplaced-attributes", L"-Wno-effects-syntax"});
    }
    out.insert(out.end(), flags.begin(), flags.end());
    out.push_back(source.wstring());
    return out;
}

// "path:3:11: error: message" を分ける。path に : (ドライブ) があってもよい
struct Located {
    std::string path, message;
    int line = 0, col = 0, severity = 1;
};
inline bool parseLocated(std::string_view s, Located& out) {
    for (const auto& [word, severity] : {std::pair<std::string_view, int>{": fatal error: ", 1}, {": error: ", 1}, {": warning: ", 2}}) {
        const size_t at = s.find(word);
        if (at == std::string_view::npos) continue;
        std::string_view place = s.substr(0, at);
        const auto number = [&place](int& n) {
            const size_t colon = place.rfind(':');
            if (colon == std::string_view::npos) return false;
            const std::string_view digits = place.substr(colon + 1);
            const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), n);
            if (ec != std::errc{} || end != digits.data() + digits.size()) return false;
            place = place.substr(0, colon);
            return true;
        };
        if (!number(out.col) || !number(out.line) || place.empty()) return false;
        out.path = place;
        out.message = s.substr(at + word.size());
        out.severity = severity;
        return true;
    }
    return false;
}

// DXC の標準エラーを、source (一時ファイル) の診断にする。取り込んだファイルの中の誤りは、取り込んだ行に付ける
inline std::vector<Diag> parseOutput(std::string_view text, const fs::path& source) {
    std::vector<Diag> out;
    int includeLine = 0;  // 直前の "In file included from <source>:N:" の N
    while (!text.empty()) {
        const size_t nl = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, nl);
        text.remove_prefix(std::min(nl + 1, text.size()));
        if (line.ends_with('\r')) line.remove_suffix(1);

        // 入れ子なら、内側から順に 1 行ずつ並び、最後が source になる
        constexpr std::string_view kFrom = "In file included from ";
        if (line.starts_with(kFrom)) {
            line.remove_prefix(kFrom.size());
            if (line.ends_with(':')) line.remove_suffix(1);
            if (const size_t colon = line.rfind(':'); colon != std::string_view::npos && core::samePath(core::pathFromUtf8(line.substr(0, colon)), source))
                std::from_chars(line.data() + colon + 1, line.data() + line.size(), includeLine);
            continue;
        }
        Located d;
        if (!parseLocated(line, d)) continue;
        const fs::path where = core::pathFromUtf8(d.path);
        if (core::samePath(where, source)) {
            out.push_back({std::max(d.line - 1, 0), std::max(d.col - 1, 0), d.severity, d.message});
            includeLine = 0;
        } else if (includeLine > 0 && d.severity == 1) {
            out.push_back({includeLine - 1, 0, 1, core::pathUtf8(where.filename()) + ":" + std::to_string(d.line) + ": " + d.message});
        }
    }
    return out;
}

inline json::Value toLsp(const std::vector<Diag>& list) {
    json::Value out = json::Value::makeArray();
    for (const auto& d : list) {
        const auto pos = [&](int col) { return json::Value::makeObject().set("line", d.line).set("character", col); };
        auto range = json::Value::makeObject();
        range.set("start", pos(d.col)).set("end", pos(d.col + 1));
        auto item = json::Value::makeObject();
        item.set("range", std::move(range)).set("severity", d.severity).set("source", "dxc").set("message", d.message);
        out.push(std::move(item));
    }
    return out;
}

}  // namespace hlsl
