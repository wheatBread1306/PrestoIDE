// vtune プラグインの判断の部分。Win32 の画面や起動を含まないので、単体テストできる
#pragma once

#include <algorithm>
#include <cwctype>
#include <filesystem>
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

inline constexpr Analysis kAnalyses[] = {
    {"hotspots", "hotspots", "Hotspots", false},
    {"threading", "threading", "Threading", false},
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
