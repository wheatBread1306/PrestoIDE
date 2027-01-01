// hlsl プラグインの検査の中身: 検査するファイルの選別、DXC の引数、DXC の出力から診断への変換
#pragma once
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "include_guard.h"
#include "presto_plugin.h"
#include "presto_text.h"

namespace hlsl {

namespace fs = std::filesystem;

// 取り込みを断ったときに、その中身として DXC に読ませる印 (compile.h)
inline constexpr std::string_view kRefusedInclude = "presto-remote-include";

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

// ファイルのフォルダーから root まで上に探した dxc_flags.txt。1 行に 1 つの引数、# で始まる行は注釈。なければ空。
// ネットワークを指すリンクになっているものは、開かずに飛ばす
inline fs::path findFlagsFile(const fs::path& file, const fs::path& root) {
    std::error_code ec;
    const std::wstring share = shareOf(file.native());
    for (fs::path dir = file.parent_path(); !dir.empty(); dir = dir.parent_path()) {
        if (safeToOpen((dir / L"dxc_flags.txt").native(), share) && fs::is_regular_file(dir / L"dxc_flags.txt", ec)) return dir / L"dxc_flags.txt";
        if (root.empty() || presto::samePath(dir, root) || dir == dir.root_path()) break;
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
        out.push_back(presto::toWide(line));
    }
    return out;
}

// dxc_flags.txt はプロジェクトの持ち主が書いたものとは限らない。DXC にはファイルを書くオプションがあるので、
// 検査に使うものだけを通す (DXC 1.10 で確かめた。大文字と小文字は区別され、頭は - と / のどちらでもよい)
struct Filtered {
    std::vector<std::wstring> flags, ignored;
};
inline Filtered filterFlags(const std::vector<std::wstring>& lines) {
    static constexpr std::wstring_view kSwitches[] = {
        L"all-resources-bound", L"disable-payload-qualifiers", L"enable-16bit-types", L"enable-lifetime-markers",
        L"enable-payload-qualifiers", L"export-shaders-only", L"ffinite-math-only", L"fno-finite-math-only",
        L"flegacy-macro-expansion", L"flegacy-resource-reservation", L"fnew-inlining-behavior", L"Gec", L"Ges", L"Gfa", L"Gfp",
        L"Gis", L"ignore-line-directives", L"no-warnings", L"O0", L"O1", L"O2", L"O3", L"Od", L"pack-optimized",
        L"pack-prefix-stable", L"Qembed_debug", L"Qstrip_debug", L"Qstrip_priv", L"Qstrip_reflect", L"Qstrip_rootsignature",
        L"res-may-alias", L"Vd", L"WX", L"Zi", L"Zpc", L"Zpr", L"Zs", L"Zsb", L"Zss",
        L"spirv", L"fspv-enable-maximal-reconvergence", L"fspv-flatten-resource-arrays", L"fspv-preserve-bindings",
        L"fspv-preserve-interface", L"fspv-reduce-load-size", L"fspv-reflect", L"fspv-use-descriptor-heap",
        L"fspv-use-emulated-heap", L"fspv-use-legacy-buffer-matrix-order", L"fspv-use-unknown-image-format",
        L"fspv-use-vulkan-memory-model", L"fvk-auto-shift-bindings", L"fvk-invert-y", L"fvk-support-nonzero-base-instance",
        L"fvk-support-nonzero-base-vertex", L"fvk-use-dx-layout", L"fvk-use-dx-position-w", L"fvk-use-gl-layout",
        L"fvk-use-scalar-layout"};
    // 後ろの行を値に取るもの。数は DXC が実際に取る数 (-fspv-max-id は説明と違って 1 つ)
    struct Valued {
        std::wstring_view name;
        size_t count;
    };
    static constexpr Valued kValued[] = {
        {L"D", 1}, {L"E", 1}, {L"I", 1}, {L"T", 1}, {L"HV", 1}, {L"auto-binding-space", 1}, {L"default-linkage", 1},
        {L"denorm", 1}, {L"exports", 1}, {L"force-rootsig-ver", 1}, {L"rootsig-define", 1}, {L"fspv-max-id", 1},
        {L"fvk-resource-heap-stride", 1}, {L"fvk-sampler-heap-stride", 1}, {L"fvk-b-shift", 2}, {L"fvk-s-shift", 2},
        {L"fvk-t-shift", 2}, {L"fvk-u-shift", 2}, {L"fvk-bind-counter-heap", 2}, {L"fvk-bind-globals", 2},
        {L"fvk-bind-resource-heap", 2}, {L"fvk-bind-sampler-heap", 2}, {L"fvk-bind-register", 4}};
    static constexpr std::wstring_view kJoined[] = {L"D", L"E", L"I", L"T", L"W", L"fspv-debug=", L"fspv-entrypoint-name=",
                                                    L"fspv-extension=", L"fspv-target-env="};
    // 通さないが、次の行が値のもの。値はオプションとして読み直さない
    static constexpr std::wstring_view kDropped[] = {L"Fc", L"Fd", L"Fe", L"Fh", L"Fi", L"Fo", L"Fre", L"Frs", L"Fsh", L"MF", L"Vn",
                                                     L"encoding", L"getprivate", L"setprivate", L"setrootsignature",
                                                     L"verifyrootsignature", L"validator-version"};
    Filtered out;
    const auto ignore = [&out](std::wstring item) {
        if (std::ranges::find(out.ignored, item) == out.ignored.end()) out.ignored.push_back(std::move(item));
    };
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::wstring& line = lines[i];
        // 制御文字 (NUL はコマンドラインを途中で切る) と、- / で始まらないもの (入力ファイル、@ の応答ファイル) は通さない
        if (line.size() < 2 || (line[0] != L'-' && line[0] != L'/') || std::ranges::any_of(line, [](wchar_t c) { return c < L' ' && c != L'\t'; })) {
            ignore(line);
            continue;
        }
        const std::wstring_view name = std::wstring_view(line).substr(1);
        if (std::ranges::find(kSwitches, name) != std::end(kSwitches)) {
            out.flags.push_back(line);
            continue;
        }
        // "-HV 2018" のように 1 行に書いた値も DXC は読む
        const size_t space = name.find_first_of(L" \t");
        const std::wstring_view head = name.substr(0, space);
        if (const auto v = std::ranges::find(kValued, head, &Valued::name); v != std::end(kValued)) {
            if (space != std::wstring_view::npos) {
                if (v->count == 1 && !(head == L"I" && remotePrefix(name.substr(space)))) out.flags.push_back(line);
                else ignore(line);
                continue;
            }
            const size_t count = std::min(v->count, lines.size() - i - 1);
            bool ok = count == v->count;
            for (size_t k = 1; k <= count; ++k) {
                const std::wstring& value = lines[i + k];
                if (value.starts_with(L'-') || value.starts_with(L'@') || (head == L"I" ? remotePrefix(value) : value.starts_with(L'/'))) ok = false;
            }
            if (ok) out.flags.insert(out.flags.end(), lines.begin() + i, lines.begin() + i + count + 1);
            else ignore(head == L"I" && count == 1 ? line + L" " + lines[i + 1] : line);
            i += count;
            continue;
        }
        const auto joined = std::ranges::find_if(kJoined, [name](std::wstring_view p) { return name.size() > p.size() && name.starts_with(p); });
        if (joined != std::end(kJoined) && !(*joined == L"I" && remotePrefix(name.substr(1)))) {
            out.flags.push_back(line);
            continue;
        }
        if (std::ranges::find(kDropped, head) != std::end(kDropped)) {
            ignore(line.substr(0, head.size() + 1));
            if (space == std::wstring_view::npos) ++i;
        } else {
            ignore(line);
        }
    }
    return out;
}

// dxc_flags.txt を読み、通す引数と、使わなかったものを知らせる警告 (なければ空) を返す
struct Flags {
    std::vector<std::wstring> args;
    std::string warning;
};
inline constexpr size_t kMaxFlagsBytes = 64 * 1024;
inline Flags loadFlags(const fs::path& path) {
    std::error_code ec;
    if (const auto size = fs::file_size(path, ec); !ec && size > kMaxFlagsBytes) return {{}, "dxc_flags.txt は大きすぎるので使いません (64 KiB まで)"};
    const auto text = presto::readFile(path);
    if (!text) return {};
    Filtered f = filterFlags(parseFlags(*text));
    Flags out{std::move(f.flags), {}};
    if (f.ignored.empty()) return out;
    // 多すぎる、長すぎるものは省く
    constexpr size_t kShown = 8, kLength = 60;
    out.warning = "dxc_flags.txt の ";
    for (size_t i = 0; i < std::min(f.ignored.size(), kShown); ++i) {
        std::wstring item = f.ignored[i];
        if (item.size() > kLength) item = item.substr(0, kLength) + L"...";
        out.warning += (i ? "、" : "") + presto::toUtf8(item);
    }
    if (f.ignored.size() > kShown) out.warning += " ほか " + std::to_string(f.ignored.size() - kShown) + " 個";
    out.warning += " は無視しました (検査に使うオプションと手元のフォルダーだけを渡します)";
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
    // SPIR-V のデバッグ情報は、#line が指すファイルを取り込みの仕組みを通さずに読む (ネットワークのパスも)。
    // 診断には要らないので渡さない
    const bool spirv = std::ranges::any_of(flags, [](const std::wstring& f) { return f == L"-spirv" || f == L"/spirv"; });
    for (const std::wstring& f : flags) {
        const std::wstring_view name = std::wstring_view(f).substr(f.empty() ? 0 : 1);
        if (spirv && (name == L"Zi" || name == L"Qembed_debug" || name.starts_with(L"fspv-debug="))) continue;
        out.push_back(f);
    }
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
            if (const size_t colon = line.rfind(':'); colon != std::string_view::npos && presto::samePath(presto::pathFromUtf8(line.substr(0, colon)), source))
                std::from_chars(line.data() + colon + 1, line.data() + line.size(), includeLine);
            continue;
        }
        Located d;
        if (!parseLocated(line, d)) continue;
        // 断った取り込み。中身の代わりの #error か、DXC が自分で相対パスに読み替えて「無い」と言ったもの
        constexpr std::string_view kRefused = "ネットワークやデバイスのパスは取り込めません: ";
        if (d.message.starts_with(kRefusedInclude)) {
            std::string_view name = d.path;
            if (name.starts_with("./") || name.starts_with(".\\")) name.remove_prefix(2);
            d.message = std::string(kRefused) + std::string(name);
            if (includeLine > 0) out.push_back({includeLine - 1, 0, 1, d.message});
            includeLine = 0;
            continue;
        }
        if (constexpr std::string_view kEnd = "' file not found"; d.message.starts_with('\'') && d.message.ends_with(kEnd)) {
            const std::string name = d.message.substr(1, d.message.size() - 1 - kEnd.size());
            if (remotePrefix(presto::toWide(name))) d.message = std::string(kRefused) + name;
        }
        const fs::path where = presto::pathFromUtf8(d.path);
        if (presto::samePath(where, source)) {
            out.push_back({std::max(d.line - 1, 0), std::max(d.col - 1, 0), d.severity, d.message});
            includeLine = 0;
        } else if (includeLine > 0 && d.severity == 1) {
            out.push_back({includeLine - 1, 0, 1, presto::pathUtf8(where.filename()) + ":" + std::to_string(d.line) + ": " + d.message});
        }
    }
    return out;
}

inline presto::Json toLsp(const std::vector<Diag>& list) {
    presto::Json out = presto::Json::makeArray();
    for (const auto& d : list) {
        const auto pos = [&](int col) { return presto::Json::makeObject().set("line", d.line).set("character", col); };
        auto range = presto::Json::makeObject();
        range.set("start", pos(d.col)).set("end", pos(d.col + 1));
        auto item = presto::Json::makeObject();
        item.set("range", std::move(range)).set("severity", d.severity).set("source", "dxc").set("message", d.message);
        out.push(std::move(item));
    }
    return out;
}

}  // namespace hlsl
