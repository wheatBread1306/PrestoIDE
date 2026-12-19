// vtune プラグインの判断の部分。Win32 の画面や起動を含まないので、単体テストできる
#pragma once

#include <algorithm>
#include <cwctype>
#include <optional>
#include <string>
#include <string_view>

#include "presto_plugin.h"

namespace vtune {

// メニューの 1 項目 = 解析の 1 種類。elevate: 管理者権限が要る (ハードウェアイベントのドライバや計装を使う)
struct Analysis {
    std::string_view commandId;  // plugin.json の commands の id
    std::string_view collect;    // vtune -collect の引数
    std::string_view label;
    bool elevate;
};

inline constexpr Analysis kAnalyses[] = {
    {"hotspots", "hotspots", "Hotspots", false},
    {"threading", "threading", "Threading", false},
    {"memory-consumption", "memory-consumption", "Memory Consumption", true},
    {"uarch-exploration", "uarch-exploration", "Microarchitecture Exploration", true},
    {"memory-access", "memory-access", "Memory Access", true},
};

inline const Analysis* findAnalysis(std::string_view commandId) {
    for (const auto& a : kAnalyses)
        if (a.commandId == commandId) return &a;
    return nullptr;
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

inline std::wstring quoted(const std::wstring& s) { return L"\"" + s + L"\""; }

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

}  // namespace vtune
