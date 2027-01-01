// vtune プラグインの判断の部分。Win32 の画面や起動を含まないので、単体テストできる
#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cwctype>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "presto_plugin.h"

namespace vtune {

// メニューの 1 項目 = 解析の 1 種類。elevate: 管理者権限が要る (ハードウェアイベントのドライバや計装を使う)
struct Analysis {
    std::string_view commandId;  // plugin.json の commands の id
    std::string_view collect;    // vtune -collect の引数
    std::string_view label;
    bool elevate;
};

// Windows で使える解析すべて。入れていないのは、Linux 専用 (io, memory-consumption, system-overview, graphics-rendering) と、
// VTune が廃止した解析 (gpu-offload, npu)。どれも結果は自前の結果画面に出す (概要は全解析、関数の表は取れる解析だけ)
inline constexpr Analysis kAnalyses[] = {
    {"performance-snapshot", "performance-snapshot", "Performance Snapshot", false},
    {"hotspots", "hotspots", "Hotspots", false},
    {"anomaly-detection", "anomaly-detection", "Anomaly Detection", true},
    {"threading", "threading", "Threading", false},
    {"uarch-exploration", "uarch-exploration", "Microarchitecture Exploration", true},
    {"memory-access", "memory-access", "Memory Access", true},
    {"hpc-performance", "hpc-performance", "HPC Performance Characterization", true},
    {"xpu-offload", "xpu-offload", "XPU Offload", false},
    {"gpu-hotspots", "gpu-hotspots", "GPU Hotspots", false},
    {"tsx-exploration", "tsx-exploration", "TSX Exploration", true},
    {"tsx-hotspots", "tsx-hotspots", "TSX Hotspots", true},
    {"sgx-hotspots", "sgx-hotspots", "SGX Hotspots", true},
};

inline const Analysis* findAnalysis(std::string_view commandId) {
    for (const auto& a : kAnalyses)
        if (a.commandId == commandId) return &a;
    return nullptr;
}

// 結果のフォルダーの名前 (<解析の id>-<日時>) から、その解析の名前を返す。分からなければ空
inline std::string analysisLabelOfResult(const std::wstring& folderName) {
    std::string name;
    for (const wchar_t c : folderName) name.push_back(c < 128 ? static_cast<char>(c) : '?');
    const Analysis* best = nullptr;
    for (const auto& a : kAnalyses)
        if (name.starts_with(std::string(a.commandId) + "-") && (!best || a.commandId.size() > best->commandId.size())) best = &a;
    return best ? std::string(best->label) : std::string();
}

struct Target {
    std::string name;
    std::string artifact;  // exe のパス (UTF-8)
};

inline bool endsWithExe(const std::string& path) {
    if (path.size() < 4) return false;
    std::string tail = path.substr(path.size() - 4);
    std::ranges::transform(tail, tail.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return tail == ".exe";
}

// presto_buildTargets の結果から計測する exe を選ぶ。選んでいる対象が実行できる exe ならそれ、
// なければ最初の実行できる exe。なければ nullopt
inline std::optional<Target> pickTarget(const presto::Json& buildTargets) {
    const std::string& selected = buildTargets["selectedTarget"].asString();
    std::optional<Target> first;
    const auto& list = buildTargets["targets"];
    if (!list.isArray()) return std::nullopt;
    for (const auto& t : list.array) {
        if (!t["runnable"].asBool(false)) continue;
        const std::string& artifact = t["artifact"].asString();
        if (!endsWithExe(artifact)) continue;
        Target cand{t["name"].asString(), artifact};
        if (!selected.empty() && cand.name == selected) return cand;
        if (!first) first = std::move(cand);
    }
    return first;
}

// cmd.exe の "…" の中に置けない文字が含まれるか (% は展開され、" は引用を壊す)
inline bool unsafeForCmd(const std::wstring& s) { return s.find_first_of(L"\"%") != std::wstring::npos; }

// "…" で囲む。末尾の \ は 2 倍にする ("C:\" のままだと、受け取る側の argv では \" が引用符になり、次の引数とつながる)
inline std::wstring quoted(const std::wstring& s) {
    const size_t last = s.find_last_not_of(L'\\');
    const size_t slashes = s.size() - (last == std::wstring::npos ? 0 : last + 1);
    return L"\"" + s + std::wstring(slashes, L'\\') + L"\"";
}

struct CollectPaths {
    std::wstring vtuneExe;
    std::wstring exe;
    std::wstring resultDir;
    std::wstring workDir;    // 計測する exe の作業フォルダー
    std::wstring sourceDir;  // ソースの探し先 (プロジェクトのルート)
};

// vtune.exe の引数 (exe の名前の後ろ)
inline std::wstring collectArgs(const Analysis& a, const CollectPaths& p) {
    std::wstring args = L"-collect " + std::wstring(a.collect.begin(), a.collect.end());
    args += L" -result-dir " + quoted(p.resultDir);
    args += L" -app-working-dir " + quoted(p.workDir);
    args += L" -search-dir " + quoted(p.workDir);
    if (!p.sourceDir.empty()) args += L" -source-search-dir " + quoted(p.sourceDir);
    args += L" -- " + quoted(p.exe);
    return args;
}

// cmd.exe に渡す引数。失敗したときは、メッセージを読めるようにコンソールを閉じずに待つ。
// 成功したときは何も待たずに閉じる。終了コードは vtune のものになる
inline std::wstring cmdParameters(const Analysis& a, const CollectPaths& p) {
    return L"/d /s /c \"" + quoted(p.vtuneExe) + L" " + collectArgs(a, p) +
           L" || (echo. & echo VTune failed. Press any key to close. & pause >nul & exit /b 1)\"";
}

// ---- 結果の読み取り ----

// 関数名、ファイル、行は、計測したプログラムとそのデバッグ情報から来る。大きさを区切ってから使う
inline constexpr size_t kMaxNameLength = 2000;   // 名前、パス、概要の 1 つの欄
inline constexpr size_t kMaxSummaryCells = 8;
inline constexpr double kMaxSourceLine = 10'000'000;

inline std::wstring clipped(std::wstring_view w) { return std::wstring(w.substr(0, kMaxNameLength)); }

inline std::vector<std::wstring_view> tabCells(std::wstring_view line) {
    std::vector<std::wstring_view> v;
    for (size_t start = 0;;) {
        const size_t tab = line.find(L'\t', start);
        v.push_back(line.substr(start, tab == std::wstring_view::npos ? std::wstring_view::npos : tab - start));
        if (tab == std::wstring_view::npos) break;
        start = tab + 1;
    }
    return v;
}

// 概要 (vtune -report summary) の CSV を出すコマンドの引数 (vtune.exe の名前の後ろ)。どの解析でも取れる
inline std::wstring summaryArgs(const std::wstring& resultDir, const std::wstring& csvPath) {
    return L"-report summary -result-dir " + quoted(resultDir) + L" -format csv -report-output " + quoted(csvPath);
}

struct SummaryRow {
    int level = 0;  // 0 が見出し、1, 2, ... が入れ子
    std::vector<std::wstring> cells;  // 名前、値、説明 ... (後ろの空は取る)
};

// 概要の CSV (タブ区切り。1 列目が階層の深さ) を読む。最初の見出しの行は飛ばす。深さが読めない行は飛ばす
inline std::vector<SummaryRow> parseSummaryCsv(std::wstring_view text, size_t maxRows = 400) {
    std::vector<SummaryRow> out;
    if (!text.empty() && text.front() == 0xFEFF) text.remove_prefix(1);
    for (size_t pos = 0; pos < text.size() && out.size() < maxRows;) {
        size_t end = text.find(L'\n', pos);
        if (end == std::wstring_view::npos) end = text.size();
        std::wstring_view row = text.substr(pos, end - pos);
        pos = end + 1;
        if (!row.empty() && row.back() == L'\r') row.remove_suffix(1);
        if (row.empty()) continue;
        const auto c = tabCells(row);
        int level = 0;
        bool digits = !c[0].empty() && c[0].size() <= 2;
        for (const wchar_t ch : c[0]) digits = digits && ch >= L'0' && ch <= L'9';
        if (!digits) continue;
        for (const wchar_t ch : c[0]) level = level * 10 + (ch - L'0');
        SummaryRow r{level, {}};
        for (size_t i = 1; i < c.size() && i <= kMaxSummaryCells; ++i) r.cells.push_back(clipped(c[i]));
        while (!r.cells.empty() && r.cells.back().find_first_not_of(L" \t") == std::wstring::npos) r.cells.pop_back();
        if (r.cells.empty()) continue;
        out.push_back(std::move(r));
    }
    return out;
}

// ---- 行の熱量 (エディタの行の背景) ----

// 結果の行別の CPU 時間を CSV にするコマンドの引数 (vtune.exe の名前の後ろ)。
// 関数・ファイル・行ごとの CPU 時間。区切りはタブ。Source File Path はフルパス (Source File は名前だけで、同名のファイルを区別できない)。
// ソースの分からない関数 (pdb のない DLL など) も、関数名 (DLL が公開していれば) とモジュール名つきで出る
inline std::wstring reportArgs(const std::wstring& resultDir, const std::wstring& csvPath) {
    return L"-report hotspots -result-dir " + quoted(resultDir) + L" -group-by function,source-file-path,source-line -format csv -report-output " +
           quoted(csvPath);
}

struct HotLine {
    std::wstring file;
    int line = 0;  // 1 始まり。0 は、ソースの行が分からない (デバッグ情報のない DLL や OS の中など。VTune は [Unknown] と出す)
    double seconds = 0.0;
    std::wstring function;  // 関数名。名前が分からなければ func@アドレス (VTune の出力のまま)
    std::wstring module;    // exe や DLL の名前
    double wait = 0.0;      // 待ち時間 (Threading の結果にある列。なければ 0)
};

// CPU 時間も待ち時間もない結果 (Anomaly Detection など) は、最初の Hardware Event Count 列の名前。ほかは空
inline std::wstring hotspotsEventName(std::wstring_view text) {
    if (!text.empty() && text.front() == 0xFEFF) text.remove_prefix(1);
    const size_t end = text.find(L'\n');
    std::wstring_view head = text.substr(0, end);
    if (!head.empty() && head.back() == L'\r') head.remove_suffix(1);
    std::wstring event;
    constexpr std::wstring_view prefix = L"Hardware Event Count:";
    for (const auto& c : tabCells(head)) {
        if (c == L"CPU Time" || c == L"Wait Time") return {};
        if (event.empty() && c.starts_with(prefix)) event = std::wstring(c.substr(prefix.size()));
    }
    return event;
}

// vtune -report のタブ区切りの出力を読む。列は見出しの名前で探す (Source File Path / Source Line / CPU Time)。
// CPU 時間も待ち時間も読めない (0 の) 行は飛ばす。ファイルや行が読めない行は、行 0 (ソースの行が分からない) として残す。
// 全体の CPU 時間に数えるため。必要な列がなければ空
inline std::vector<HotLine> parseHotspotsCsv(std::wstring_view text) {
    std::vector<HotLine> out;
    if (!text.empty() && text.front() == 0xFEFF) text.remove_prefix(1);
    int colFile = -1, colLine = -1, colTime = -1, colFunc = -1, colModule = -1, colWait = -1, colEvent = -1;
    bool header = true;
    for (size_t pos = 0; pos < text.size();) {
        size_t end = text.find(L'\n', pos);
        if (end == std::wstring_view::npos) end = text.size();
        std::wstring_view row = text.substr(pos, end - pos);
        pos = end + 1;
        if (!row.empty() && row.back() == L'\r') row.remove_suffix(1);
        if (row.empty()) continue;
        const auto c = tabCells(row);
        if (header) {
            header = false;
            for (size_t i = 0; i < c.size(); ++i) {
                if (c[i] == L"Source File Path") colFile = static_cast<int>(i);
                else if (c[i] == L"Source Line") colLine = static_cast<int>(i);
                else if (c[i] == L"CPU Time") colTime = static_cast<int>(i);
                else if (c[i] == L"Wait Time") colWait = static_cast<int>(i);
                else if (colEvent < 0 && c[i].starts_with(L"Hardware Event Count:")) colEvent = static_cast<int>(i);
                else if (c[i] == L"Function" && colFunc < 0) colFunc = static_cast<int>(i);
                else if (c[i] == L"Module" && colModule < 0) colModule = static_cast<int>(i);
            }
            if (colTime < 0 && colWait < 0) colTime = colEvent;  // 時間がない結果は、イベントの回数を重みにする
            if (colFile < 0 || colLine < 0 || (colTime < 0 && colWait < 0)) return {};
            continue;
        }
        const size_t need = static_cast<size_t>(std::max({colFile, colLine, colTime, colWait})) + 1;
        if (c.size() < need) continue;
        const auto number = [](std::wstring_view w) -> std::optional<double> {
            std::string s;
            for (const wchar_t ch : w) s.push_back(ch == L',' ? '.' : ch < 128 ? static_cast<char>(ch) : '?');  // 小数点がカンマの地域にも対応
            double v = 0.0;
            const auto r = std::from_chars(s.data(), s.data() + s.size(), v);
            if (r.ec != std::errc{} || r.ptr != s.data() + s.size() || !std::isfinite(v)) return std::nullopt;  // nan と inf は数にしない
            return v;
        };
        const auto line = number(c[static_cast<size_t>(colLine)]);
        const auto secs = colTime >= 0 ? number(c[static_cast<size_t>(colTime)]) : std::optional<double>(0.0);
        const auto waited = colWait >= 0 ? number(c[static_cast<size_t>(colWait)]) : std::optional<double>(0.0);
        const double cpu = secs ? std::max(*secs, 0.0) : 0.0, wait = waited ? std::max(*waited, 0.0) : 0.0;
        if (cpu <= 0.0 && wait <= 0.0) continue;
        const bool known = line && *line >= 1 && *line <= kMaxSourceLine && !c[static_cast<size_t>(colFile)].empty();
        const auto optional = [&](int col) { return col >= 0 && static_cast<size_t>(col) < c.size() ? clipped(c[static_cast<size_t>(col)]) : std::wstring(); };
        out.push_back({clipped(c[static_cast<size_t>(colFile)]), known ? static_cast<int>(*line) : 0, cpu, optional(colFunc), optional(colModule), wait});
    }
    return out;
}

inline constexpr int kHeatLevels = 10;

// 熱量の段階 (1 が一番薄い、10 が一番濃い) の背景色。暗い編集画面で、文字が読める濃さの範囲で、黄土色から赤茶色へ
inline uint32_t heatColor(int level) {
    level = std::clamp(level, 1, kHeatLevels);
    constexpr int lo[3] = {0x4A, 0x3E, 0x22}, hi[3] = {0x9A, 0x30, 0x24};
    const int t = level - 1, n = kHeatLevels - 1;
    uint32_t rgb = 0;
    for (int i = 0; i < 3; ++i) rgb = rgb << 8 | static_cast<uint32_t>(lo[i] + (hi[i] - lo[i]) * t / n);
    return rgb;
}

struct FileHeat {
    std::wstring file;
    std::vector<std::pair<int, uint32_t>> lines;  // 行 (1 始まり) と背景色。行の順
};

inline std::wstring slashed(std::wstring s) {
    for (auto& c : s) c = c == L'\\' ? L'/' : static_cast<wchar_t>(std::towlower(c));
    return s;
}

// path が root の中か (大文字小文字と区切りは区別しない)
inline bool isUnder(const std::wstring& path, const std::wstring& root) {
    std::wstring r = slashed(root);
    while (!r.empty() && r.back() == L'/') r.pop_back();
    const std::wstring p = slashed(path);
    return !r.empty() && p.size() > r.size() && p.compare(0, r.size(), r) == 0 && p[r.size()] == L'/';
}

// デバッグ情報にあるソースのパスを、読んだり開いたりしてよいか。デバッグ情報はどんなパスも書けるので、
// \\server\share (名前を開くだけで Windows の資格情報が送られることがある) やデバイス、相対パスは使わない。
// プロジェクトがネットワークの上にあるときは、その中だけ使う
inline bool safeSourcePath(const std::wstring& path, const std::wstring& root) {
    if (std::ranges::any_of(path, [](wchar_t c) { return c < 0x20; })) return false;
    const std::wstring p = slashed(path);
    if (p.size() >= 3 && p[0] >= L'a' && p[0] <= L'z' && p[1] == L':' && p[2] == L'/') return p.find(L':', 2) == std::wstring::npos;
    return isUnder(path, root) && p.find(L"/../") == std::wstring::npos;
}

// PATH のうち、vtune.exe を探してよいフォルダー。相対のもの (カレントから探すことになる) と、プロジェクトの中は除く
inline std::vector<std::filesystem::path> searchDirs(const std::wstring& pathVar, const std::wstring& root) {
    std::vector<std::filesystem::path> out;
    for (size_t start = 0; start <= pathVar.size();) {
        size_t end = pathVar.find(L';', start);
        if (end == std::wstring::npos) end = pathVar.size();
        std::wstring dir = pathVar.substr(start, end - start);
        start = end + 1;
        std::erase(dir, L'"');
        const std::filesystem::path p = std::filesystem::path(dir).lexically_normal();
        if (dir.empty() || !p.is_absolute()) continue;
        if (!root.empty() && (isUnder(p.wstring(), root) || slashed(p.wstring() + L"/x") == slashed(root + L"/x"))) continue;
        out.push_back(p);
    }
    return out;
}

// 行別の CPU 時間から、ファイルごとの背景色を作る。
// 同じ行の時間は足す。root が空でなければ、その中のファイルだけ (標準ライブラリなどの行は色を付けても役に立たない)。
// 一番熱い行を 1 として、割合の平方根を 10 段階にする (薄い行も見える)。minFraction 未満の行は付けない
inline std::vector<FileHeat> buildHeat(const std::vector<HotLine>& lines, const std::wstring& root, double minFraction = 0.02) {
    std::map<std::wstring, std::pair<std::wstring, std::map<int, double>>> byFile;  // 区別用の名前 → (元の名前, 行 → 時間)
    double top = 0.0;
    for (const auto& l : lines) {
        if (l.line < 1 || (!root.empty() && !isUnder(l.file, root))) continue;
        auto& entry = byFile[slashed(l.file)];
        if (entry.first.empty()) entry.first = l.file;
        top = std::max(top, entry.second[l.line] += l.seconds);
    }
    std::vector<FileHeat> out;
    if (top <= 0.0) return out;
    for (const auto& [key, entry] : byFile) {
        FileHeat fh{entry.first, {}};
        for (const auto& [line, secs] : entry.second) {
            const double f = secs / top;
            if (f < minFraction) continue;
            const int level = std::clamp(static_cast<int>(std::ceil(std::sqrt(f) * kHeatLevels)), 1, kHeatLevels);
            fh.lines.emplace_back(line, heatColor(level));
        }
        if (!fh.lines.empty()) out.push_back(std::move(fh));
    }
    return out;
}

// ---- 結果画面の一覧 (関数ごと、CPU 時間の長い順) ----

struct HotRow {
    std::wstring file;
    int line = 0;  // 1 始まり
    double seconds = 0.0;
    double fraction = 0.0;  // 計測全体 (プロジェクトの外も、ソースの行が分からない処理も含む) の CPU 時間に対する割合
    std::wstring text;      // その行のソース (呼び出す側が埋める)
};

struct HotFunction {
    std::wstring name;
    std::wstring module;
    double seconds = 0.0;
    double wait = 0.0;            // 待ち時間 (Threading)
    double fraction = 0.0;
    bool inProject = false;       // プロジェクトのファイルの行がある
    std::vector<HotRow> rows;     // その関数の中の、ソースの分かる行。長い順
};

// 計測全体 (プロジェクトの外も、行が分からない処理も含む) の CPU 時間
inline double totalSeconds(const std::vector<HotLine>& lines) {
    double sum = 0.0;
    for (const auto& l : lines) sum += l.seconds;
    return sum;
}

// 全体の内訳: プロジェクトの中のファイル / プロジェクトの外のファイル / ソースの行が分からない処理
struct TimeSplit {
    double project = 0.0, outside = 0.0, unknown = 0.0;
};

inline TimeSplit splitSeconds(const std::vector<HotLine>& lines, const std::wstring& root) {
    TimeSplit s;
    for (const auto& l : lines) {
        if (l.line < 1) s.unknown += l.seconds;
        else if (root.empty() || isUnder(l.file, root)) s.project += l.seconds;
        else s.outside += l.seconds;
    }
    return s;
}

// 関数ごとの CPU 時間を、長い順に並べる (プロジェクトの外や、pdb のない DLL の関数も含む)。
// 同じ名前でもモジュールが違えば別の関数。関数の時間は、その関数の全部の行の合計。
// maxFunctions 個まで、各関数の行は maxRows 行まで (多すぎると探せない)
inline std::vector<HotFunction> buildFunctions(const std::vector<HotLine>& lines, const std::wstring& root, size_t maxFunctions = 300,
                                               size_t maxRows = 30) {
    double all = totalSeconds(lines);
    std::vector<HotFunction> out;
    if (all <= 0.0 && std::ranges::none_of(lines, [](const HotLine& l) { return l.wait > 0.0; })) return out;
    if (all <= 0.0) all = 1.0;  // 待ち時間だけの結果。割合は 0
    std::map<std::wstring, size_t> index;                              // モジュール|関数 → out の番号
    std::vector<std::map<std::wstring, HotRow>> perLine;              // out と同じ順。ファイル|行 → 行
    for (const auto& l : lines) {
        const std::wstring key = slashed(l.module) + L"|" + l.function;
        auto [it, added] = index.try_emplace(key, out.size());
        if (added) {
            out.push_back({l.function.empty() ? L"(名前不明)" : l.function, l.module, 0.0, 0.0, 0.0, false, {}});
            perLine.emplace_back();
        }
        HotFunction& f = out[it->second];
        f.seconds += l.seconds;
        f.wait += l.wait;
        if (l.line < 1) continue;
        if (root.empty() || isUnder(l.file, root)) f.inProject = true;
        HotRow& row = perLine[it->second][slashed(l.file) + L"|" + std::to_wstring(l.line)];
        if (row.file.empty()) {
            row.file = l.file;
            row.line = l.line;
        }
        row.seconds += l.seconds;
    }
    for (size_t i = 0; i < out.size(); ++i) {
        out[i].fraction = out[i].seconds / all;
        for (auto& [k, row] : perLine[i]) {
            row.fraction = row.seconds / all;
            out[i].rows.push_back(std::move(row));
        }
        std::stable_sort(out[i].rows.begin(), out[i].rows.end(), [](const HotRow& a, const HotRow& b) { return a.seconds > b.seconds; });
        if (out[i].rows.size() > maxRows) out[i].rows.resize(maxRows);
    }
    std::stable_sort(out.begin(), out.end(), [](const HotFunction& a, const HotFunction& b) { return a.seconds != b.seconds ? a.seconds > b.seconds : a.wait > b.wait; });
    if (out.size() > maxFunctions) out.resize(maxFunctions);
    return out;
}

// ---- 失敗の理由 ----

// VTune の出力 (ログ) から、利用者に見せる失敗の理由を取り出す。"Error" を含む行を最大 3 行、なければ最後の空でない行。
// 通知は UTF-8 の JSON で送るので、ASCII 以外と制御文字は ? や空白に置き換える
inline std::string failureReason(const std::string& log) {
    std::vector<std::string> lines, errors;
    std::string cur;
    for (size_t i = 0; i <= log.size(); ++i) {
        const char c = i < log.size() ? log[i] : '\n';
        if (c == '\n' || c == '\r') {
            if (!cur.empty()) lines.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(static_cast<unsigned char>(c) >= 0x80 ? '?' : (static_cast<unsigned char>(c) < 0x20 && c != '\t' ? ' ' : c));
        }
    }
    for (auto& l : lines) {
        const size_t a = l.find_first_not_of(" \t"), b = l.find_last_not_of(" \t");
        l = a == std::string::npos ? std::string() : l.substr(a, b - a + 1);
    }
    std::erase_if(lines, [](const std::string& l) { return l.empty(); });
    for (const auto& l : lines) {
        std::string lower = l;
        std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower.find("error") == std::string::npos) continue;
        constexpr std::string_view kPrefix = "vtune: Error:";
        if (l.starts_with(kPrefix)) {
            const size_t k = l.find_first_not_of(' ', kPrefix.size());
            errors.push_back(k == std::string::npos ? l : l.substr(k));
        } else {
            errors.push_back(l);
        }
        if (errors.size() == 3) break;
    }
    if (errors.empty() && !lines.empty()) errors.push_back(lines.back());
    std::string out;
    for (const auto& e : errors) out += (out.empty() ? "" : " / ") + e;
    if (out.size() > 300) out.resize(300);
    return out;
}

// ---- 昇格して動かす呼び出し (presto-vtune.exe --elevated-run) ----
// 昇格するのは、UAC の確認を受けた 1 回の vtune.exe の実行だけ。任意の命令を昇格実行する入口にならないように、
// 受け付けるのは「vtune.exe」と、表にある解析と、ログと結果の置き場所の形をしたパスだけにする

inline constexpr std::wstring_view kHelperSwitch = L"--elevated-run";

inline std::wstring lowered(std::wstring s) {
    std::ranges::transform(s, s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

// パスの中に wheatBread1306 / PrestoIDE / vtune が続けて現れるか (結果とログの置き場所の形)
inline bool looksLikeResultsPath(const std::filesystem::path& p) {
    std::vector<std::wstring> parts;
    for (const auto& c : p.lexically_normal()) parts.push_back(lowered(c.wstring()));
    for (size_t i = 0; i + 2 < parts.size(); ++i)
        if (parts[i] == L"wheatbread1306" && parts[i + 1] == L"prestoide" && parts[i + 2] == L"vtune") return true;
    return false;
}

inline bool isVtuneExe(const std::filesystem::path& p) { return p.is_absolute() && lowered(p.filename().wstring()) == L"vtune.exe"; }

}  // namespace vtune
