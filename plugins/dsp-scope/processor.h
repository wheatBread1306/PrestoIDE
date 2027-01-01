// DSP 処理の抽象インターフェースと DLL 読み込み実装 (VST3 は vst3_processor.h にある、同じ Processor の別の実装)
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "presto_dsp.h"

namespace dsp_scope {

// パラメーター 1 つの説明
struct ParamInfo {
    std::string id;
    std::string name;
    std::string unit;
    double minValue = 0.0;
    double maxValue = 1.0;
    double defaultValue = 0.0;
    int stepCount = 0;  // 0 は連続。n (>0) なら、値は n 段階 (VST3 の ParameterInfo::stepCount)
};

// 信号処理の抽象基底クラス (DLL 以外のバックエンドにも差し替え可能)
// 使う順: (load 等) → prepare → params() / setParam → reset → process
class Processor {
public:
    virtual ~Processor() = default;
    virtual bool prepare(double sr, int maxFrames, int ch, std::string& err) = 0;
    virtual bool process(const float* const* in, float* const* out, int frames, std::string& err) = 0;
    virtual std::string name() const = 0;

    // ---- 以下は任意。既定は「ABI 1 相当」(パラメーターなし、遅延 0、2 入力 2 出力) ----
    virtual int abiVersion() const { return 1; }
    virtual int inputChannels() const { return 2; }
    virtual int outputChannels() const { return 2; }
    // prepare の後に確定する
    virtual const std::vector<ParamInfo>& params() const {
        static const std::vector<ParamInfo> none;
        return none;
    }
    virtual bool setParam(int index, double value, std::string& err) {
        (void)index;
        (void)value;
        err = "パラメーターはありません";
        return false;
    }
    virtual double getParam(int index) const {
        (void)index;
        return 0.0;
    }
    // 内部状態を消す (パラメーターの値は保つ)
    virtual bool reset(std::string& err) {
        (void)err;
        return true;
    }
    virtual int latency() const { return 0; }
    // ABI 2 の任意エクスポート関数の数 (非 DLL バックエンドは -1)
    virtual int optionalExportCount() const { return -1; }
    virtual bool hasResetExport() const { return true; }
    // パラメーターの値の表示用の文字列 (単位は含まない)。空なら数値をそのまま出す (VST3 は 0〜1 の値をプラグインの表記にする)
    virtual std::string paramDisplay(int index, double value) {
        (void)index;
        (void)value;
        return {};
    }
    // 読み込みの確認の説明 (空でなければ、起動チェックの「読み込み」にそのまま出す)
    virtual std::string loadSummary() const { return {}; }
};

namespace detail {

// SEH (__try/__except) は C++ の自動巻き戻しが必要な関数では使えないため、
// POD 型のみを扱う小さな関数に分離する。
inline bool callAbiSeh(presto_dsp_abi_fn fn, int* outAbi, DWORD* outCode) noexcept {
    __try {
        if (outAbi) *outAbi = fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return false;
    }
}

inline bool callCreateSeh(presto_dsp_create_fn fn, double sr, int maxFrames, int ch, void** outState,
                          DWORD* outCode) noexcept {
    __try {
        if (outState) *outState = fn(sr, maxFrames, ch);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return false;
    }
}

inline bool callProcessSeh(presto_dsp_process_fn fn, void* state, const float* const* in, float* const* out, int frames,
                           DWORD* outCode) noexcept {
    __try {
        fn(state, in, out, frames);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return false;
    }
}

inline bool callDestroySeh(presto_dsp_destroy_fn fn, void* state, DWORD* outCode) noexcept {
    __try {
        fn(state);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return false;
    }
}

// ---- ABI 2 ----
inline bool callParamCountSeh(presto_dsp_param_count_fn fn, void* state, int* out, DWORD* outCode) noexcept {
    __try {
        if (out) *out = fn(state);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return false;
    }
}

inline bool callParamInfoSeh(presto_dsp_param_info_fn fn, void* state, int index, presto_dsp_param_t* info, int* ok,
                             DWORD* outCode) noexcept {
    __try {
        if (ok) *ok = fn(state, index, info);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return false;
    }
}

inline bool callParamSetSeh(presto_dsp_param_set_fn fn, void* state, int index, double value, DWORD* outCode) noexcept {
    __try {
        fn(state, index, value);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return false;
    }
}

inline bool callParamGetSeh(presto_dsp_param_get_fn fn, void* state, int index, double* out, DWORD* outCode) noexcept {
    __try {
        if (out) *out = fn(state, index);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return false;
    }
}

inline bool callResetSeh(presto_dsp_reset_fn fn, void* state, int* handled, DWORD* outCode) noexcept {
    __try {
        if (handled) *handled = fn(state);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return false;
    }
}

inline bool callLatencySeh(presto_dsp_latency_fn fn, void* state, int* out, DWORD* outCode) noexcept {
    __try {
        if (out) *out = fn(state);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return false;
    }
}

inline bool callChannelsSeh(presto_dsp_channels_fn fn, int* inputs, int* outputs, DWORD* outCode) noexcept {
    __try {
        fn(inputs, outputs);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return false;
    }
}

inline std::string formatWin32Error(DWORD code) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "0x%08lX", static_cast<unsigned long>(code));
    return std::string(buf);
}

inline std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

// DLL が返す文字列は UTF-8 とは限らない (MCP の JSON が壊れないように、読めない所は U+FFFD にする)
inline std::string validUtf8(const char* s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
    w.resize(static_cast<size_t>(n - 1));
    return wideToUtf8(w);
}

inline std::filesystem::path tempBaseDir() {
    wchar_t tmp[MAX_PATH]{};
    const DWORD n = GetTempPathW(MAX_PATH, tmp);
    return (n > 0 && n < MAX_PATH) ? std::filesystem::path(tmp) : std::filesystem::temp_directory_path();
}

// 前に落ちたり止められたりした DSP スコープが残した作業フォルダー (presto_dsp_scope_<PID>、または <PID>-<番号>) を消す。
// 終了時の掃除は、強制終了 (テストの後始末や、IDE が 2 秒で止めたとき) では走らないため、起動のたびに片付ける。
// そのプロセスがまだ動いているものは消さない (PID が別のプロセスに使い回されているときも、消さない側に倒れる)
inline void cleanupOrphanWorkDirs(const std::filesystem::path& base = tempBaseDir()) {
    std::error_code ec;
    const std::wstring prefix = L"presto_dsp_scope_";
    for (const auto& entry : std::filesystem::directory_iterator(base, ec)) {
        if (!entry.is_directory(ec)) continue;
        const std::wstring name = entry.path().filename().wstring();
        if (name.rfind(prefix, 0) != 0) continue;
        std::wstring digits = name.substr(prefix.size());
        digits = digits.substr(0, digits.find(L'-'));
        if (digits.empty() || digits.find_first_not_of(L"0123456789") != std::wstring::npos || digits.size() > 10) continue;
        const DWORD pid = static_cast<DWORD>(std::stoull(digits));  // 10 桁は unsigned long に入らないことがある
        if (pid == GetCurrentProcessId()) continue;
        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
            DWORD code = 0;
            const bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
            CloseHandle(h);
            if (alive) continue;
        } else if (GetLastError() == ERROR_ACCESS_DENIED) {
            continue;  // 動いているが覗けないプロセス
        }
        std::error_code rmEc;
        std::filesystem::remove_all(entry.path(), rmEc);
    }
}

// 新しく作れたフォルダーだけを使う。名前は予想できるので、前からあるもの (中の DLL が依存として読まれる) や
// リンク (中のファイルの掃除が行き先に及ぶ) はそのまま使わない。remove_all はリンクの行き先をたどらない。作れなければ空
inline std::filesystem::path makeWorkDir(const std::filesystem::path& base, DWORD pid) {
    const std::wstring name = L"presto_dsp_scope_" + std::to_wstring(pid);
    for (int i = 0; i < 16; ++i) {
        const std::filesystem::path d = base / (i == 0 ? name : name + L"-" + std::to_wstring(i));
        std::error_code ec;
        std::filesystem::remove_all(d, ec);
        if (CreateDirectoryW(d.c_str(), nullptr)) return d;
    }
    return {};
}

inline std::filesystem::path& tempWorkDir() {
    static std::filesystem::path dir = makeWorkDir(tempBaseDir(), GetCurrentProcessId());
    return dir;
}

inline uint64_t nextCopySeq() {
    static std::atomic<uint64_t> seq{0};
    return ++seq;
}

}  // namespace detail

// Presto DSP ABI 1 / 2 の DLL を %TEMP% 下の連番コピー経由で読み込む実装
class DllProcessor final : public Processor {
public:
    DllProcessor() = default;
    ~DllProcessor() override { unload(); }

    DllProcessor(const DllProcessor&) = delete;
    DllProcessor& operator=(const DllProcessor&) = delete;

    // 元の DLL を %TEMP% 下へ連番コピーしてから読み込み、ABI を検証する (1 と 2 に対応)
    bool load(const std::filesystem::path& dllPath, std::string& err) {
        unload();
        cleanupStaleCopies();

        std::error_code ec;
        if (dllPath.empty() || !std::filesystem::exists(dllPath, ec)) {
            err = "DLL ファイルが見つかりません";
            return false;
        }

        const auto& workDir = detail::tempWorkDir();
        if (workDir.empty()) {
            err = "一時フォルダーを作れませんでした";
            return false;
        }
        std::filesystem::create_directories(workDir, ec);

        const uint64_t seq = detail::nextCopySeq();
        const std::wstring baseName = dllPath.filename().wstring();
        const std::filesystem::path copyPath = workDir / (std::to_wstring(seq) + L"_" + baseName);

        if (!CopyFileW(dllPath.c_str(), copyPath.c_str(), FALSE)) {
            err = "DLL を一時フォルダーへコピーできませんでした (エラー " + detail::formatWin32Error(GetLastError()) + ")";
            return false;
        }

        HMODULE mod = LoadLibraryW(copyPath.c_str());
        if (!mod) {
            const DWORD lastErr = GetLastError();
            DeleteFileW(copyPath.c_str());
            err = "DLL を読み込めませんでした (エラー " + detail::formatWin32Error(lastErr) + ")";
            return false;
        }

        auto abiFn = reinterpret_cast<presto_dsp_abi_fn>(GetProcAddress(mod, "presto_dsp_abi"));
        auto createFn = reinterpret_cast<presto_dsp_create_fn>(GetProcAddress(mod, "presto_dsp_create"));
        auto processFn = reinterpret_cast<presto_dsp_process_fn>(GetProcAddress(mod, "presto_dsp_process"));
        auto destroyFn = reinterpret_cast<presto_dsp_destroy_fn>(GetProcAddress(mod, "presto_dsp_destroy"));

        if (!abiFn || !createFn || !processFn || !destroyFn) {
            FreeLibrary(mod);
            DeleteFileW(copyPath.c_str());
            err = "Presto DSP のエクスポート関数 (presto_dsp_abi 等) が見つかりません";
            return false;
        }

        int abi = 0;
        DWORD exc = 0;
        if (!detail::callAbiSeh(abiFn, &abi, &exc)) {
            FreeLibrary(mod);
            DeleteFileW(copyPath.c_str());
            err = "presto_dsp_abi で例外が発生しました (" + detail::formatWin32Error(exc) + ")";
            return false;
        }
        if (abi < 1 || abi > PRESTO_DSP_ABI) {
            FreeLibrary(mod);
            DeleteFileW(copyPath.c_str());
            err = "未対応の DSP ABI バージョンです (取得: " + std::to_string(abi) + "、対応: 1 から " +
                  std::to_string(PRESTO_DSP_ABI) + ")";
            return false;
        }

        module_ = mod;
        copiedPath_ = copyPath;
        sourcePath_ = dllPath;
        name_ = detail::wideToUtf8(baseName);
        abi_ = abi;
        createFn_ = createFn;
        processFn_ = processFn;
        destroyFn_ = destroyFn;
        if (abi >= 2) {
            paramCountFn_ = reinterpret_cast<presto_dsp_param_count_fn>(GetProcAddress(mod, "presto_dsp_param_count"));
            paramInfoFn_ = reinterpret_cast<presto_dsp_param_info_fn>(GetProcAddress(mod, "presto_dsp_param_info"));
            paramSetFn_ = reinterpret_cast<presto_dsp_param_set_fn>(GetProcAddress(mod, "presto_dsp_param_set"));
            paramGetFn_ = reinterpret_cast<presto_dsp_param_get_fn>(GetProcAddress(mod, "presto_dsp_param_get"));
            resetFn_ = reinterpret_cast<presto_dsp_reset_fn>(GetProcAddress(mod, "presto_dsp_reset"));
            latencyFn_ = reinterpret_cast<presto_dsp_latency_fn>(GetProcAddress(mod, "presto_dsp_latency"));
            channelsFn_ = reinterpret_cast<presto_dsp_channels_fn>(GetProcAddress(mod, "presto_dsp_channels"));
        }
        // チャンネル数はインスタンスなしで聞ける。無ければ 2 入力 2 出力
        inCh_ = 2;
        outCh_ = 2;
        if (channelsFn_) {
            int i = 2;
            int o = 2;
            if (detail::callChannelsSeh(channelsFn_, &i, &o, &exc)) {
                inCh_ = std::clamp(i, 1, 2);
                outCh_ = std::clamp(o, 1, 2);
            }
        }
        return true;
    }

    void unload() {
        destroyInstance();
        if (module_) {
            FreeLibrary(module_);
            module_ = nullptr;
        }
        abi_ = 1;
        createFn_ = nullptr;
        processFn_ = nullptr;
        destroyFn_ = nullptr;
        paramCountFn_ = nullptr;
        paramInfoFn_ = nullptr;
        paramSetFn_ = nullptr;
        paramGetFn_ = nullptr;
        resetFn_ = nullptr;
        latencyFn_ = nullptr;
        channelsFn_ = nullptr;
        params_.clear();
        paramCache_.clear();
        inCh_ = 2;
        outCh_ = 2;
        latency_ = 0;
        if (!copiedPath_.empty()) {
            DeleteFileW(copiedPath_.c_str());
            copiedPath_.clear();
        }
    }

    bool prepare(double sr, int maxFrames, int ch, std::string& err) override {
        if (!module_ || !createFn_) {
            err = "DLL が読み込まれていません";
            return false;
        }
        prepSr_ = sr;
        prepMaxFrames_ = maxFrames;
        prepCh_ = ch;
        params_.clear();
        paramCache_.clear();
        if (!createInstance(err)) return false;
        queryParams();
        return true;
    }

    bool process(const float* const* in, float* const* out, int frames, std::string& err) override {
        if (!module_ || !processFn_ || !state_) {
            err = "DSP インスタンスが初期化されていません";
            return false;
        }
        DWORD exc = 0;
        if (!detail::callProcessSeh(processFn_, state_, in, out, frames, &exc)) {
            err = "presto_dsp_process で例外が発生しました (" + detail::formatWin32Error(exc) + ")";
            return false;
        }
        return true;
    }

    std::string name() const override { return name_; }
    int abiVersion() const override { return abi_; }
    int inputChannels() const override { return inCh_; }
    int outputChannels() const override { return outCh_; }
    const std::vector<ParamInfo>& params() const override { return params_; }

    bool setParam(int index, double value, std::string& err) override {
        if (!state_ || index < 0 || static_cast<size_t>(index) >= params_.size() || !paramSetFn_) {
            err = "パラメーターを設定できません";
            return false;
        }
        const auto& p = params_[static_cast<size_t>(index)];
        value = std::clamp(value, p.minValue, p.maxValue);
        DWORD exc = 0;
        if (!detail::callParamSetSeh(paramSetFn_, state_, index, value, &exc)) {
            err = "presto_dsp_param_set で例外が発生しました (" + detail::formatWin32Error(exc) + ")";
            return false;
        }
        paramCache_[static_cast<size_t>(index)] = value;
        return true;
    }

    double getParam(int index) const override {
        if (!state_ || !paramGetFn_ || index < 0 || static_cast<size_t>(index) >= params_.size()) return 0.0;
        double v = 0.0;
        DWORD exc = 0;
        if (!detail::callParamGetSeh(paramGetFn_, state_, index, &v, &exc)) return 0.0;
        return v;
    }

    // reset が無い DLL (ABI 1 など) は、作り直してパラメーターの値を入れ直す
    bool reset(std::string& err) override {
        if (!state_) {
            err = "DSP インスタンスが初期化されていません";
            return false;
        }
        if (resetFn_) {
            int handled = 0;
            DWORD exc = 0;
            if (!detail::callResetSeh(resetFn_, state_, &handled, &exc)) {
                err = "presto_dsp_reset で例外が発生しました (" + detail::formatWin32Error(exc) + ")";
                return false;
            }
            if (handled) return true;
        }
        const std::vector<double> keep = paramCache_;
        if (!createInstance(err)) return false;
        for (size_t i = 0; i < keep.size() && i < params_.size(); ++i) {
            std::string ignore;
            setParam(static_cast<int>(i), keep[i], ignore);
        }
        return true;
    }

    int latency() const override { return latency_; }

    int optionalExportCount() const override {
        if (abi_ < 2) return 0;
        int c = 0;
        if (paramCountFn_) ++c;
        if (paramInfoFn_) ++c;
        if (paramSetFn_) ++c;
        if (paramGetFn_) ++c;
        if (resetFn_) ++c;
        if (latencyFn_) ++c;
        if (channelsFn_) ++c;
        return c;
    }
    bool hasResetExport() const override { return resetFn_ != nullptr; }

    // 終了時に作業フォルダーごと掃除する
    static void cleanupWorkDir() {
        std::error_code ec;
        std::filesystem::remove_all(detail::tempWorkDir(), ec);
    }

private:
    bool createInstance(std::string& err) {
        destroyInstance();
        void* st = nullptr;
        DWORD exc = 0;
        if (!detail::callCreateSeh(createFn_, prepSr_, prepMaxFrames_, prepCh_, &st, &exc)) {
            err = "presto_dsp_create で例外が発生しました (" + detail::formatWin32Error(exc) + ")";
            return false;
        }
        if (!st) {
            err = "presto_dsp_create が nullptr を返しました";
            return false;
        }
        state_ = st;
        return true;
    }

    // ABI 2 のパラメーター一覧と遅延を、作ったばかりのインスタンスから読む
    void queryParams() {
        latency_ = 0;
        if (abi_ < 2) return;
        DWORD exc = 0;
        if (latencyFn_) {
            int l = 0;
            if (detail::callLatencySeh(latencyFn_, state_, &l, &exc)) latency_ = std::clamp(l, 0, 1 << 20);  // 測定はこの長さぶん余分に回して確保する
        }
        if (!paramCountFn_ || !paramInfoFn_ || !paramSetFn_ || !paramGetFn_) return;
        int n = 0;
        if (!detail::callParamCountSeh(paramCountFn_, state_, &n, &exc)) return;
        n = std::clamp(n, 0, 64);
        for (int i = 0; i < n; ++i) {
            presto_dsp_param_t raw{};
            int ok = 0;
            if (!detail::callParamInfoSeh(paramInfoFn_, state_, i, &raw, &ok, &exc) || !ok) continue;
            raw.id[sizeof(raw.id) - 1] = '\0';
            raw.name[sizeof(raw.name) - 1] = '\0';
            raw.unit[sizeof(raw.unit) - 1] = '\0';
            ParamInfo info;
            info.id = detail::validUtf8(raw.id);
            info.name = detail::validUtf8(raw.name);
            info.unit = detail::validUtf8(raw.unit);
            info.minValue = raw.min_value;
            info.maxValue = raw.max_value;
            info.defaultValue = raw.default_value;
            if (info.id.empty() || !(info.maxValue > info.minValue) || !std::isfinite(info.maxValue - info.minValue)) continue;
            params_.push_back(std::move(info));
        }
        // 取りこぼした番号があると index がずれるため、全部取れたときだけ使う
        if (static_cast<int>(params_.size()) != n) params_.clear();
        paramCache_.assign(params_.size(), 0.0);
        for (size_t i = 0; i < params_.size(); ++i) paramCache_[i] = getParam(static_cast<int>(i));
    }

    void destroyInstance() {
        if (state_ && destroyFn_) {
            DWORD exc = 0;
            detail::callDestroySeh(destroyFn_, state_, &exc);
        }
        state_ = nullptr;
    }

    void cleanupStaleCopies() {
        std::error_code ec;
        const auto& workDir = detail::tempWorkDir();
        if (!std::filesystem::exists(workDir, ec)) return;
        for (const auto& entry : std::filesystem::directory_iterator(workDir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            if (entry.path() == copiedPath_) continue;
            DeleteFileW(entry.path().c_str());
        }
    }

    HMODULE module_ = nullptr;
    void* state_ = nullptr;
    std::filesystem::path sourcePath_;
    std::filesystem::path copiedPath_;
    std::string name_;
    int abi_ = 1;
    int inCh_ = 2;
    int outCh_ = 2;
    int latency_ = 0;
    double prepSr_ = 48000.0;
    int prepMaxFrames_ = 512;
    int prepCh_ = 2;
    std::vector<ParamInfo> params_;
    std::vector<double> paramCache_;
    presto_dsp_create_fn createFn_ = nullptr;
    presto_dsp_process_fn processFn_ = nullptr;
    presto_dsp_destroy_fn destroyFn_ = nullptr;
    presto_dsp_param_count_fn paramCountFn_ = nullptr;
    presto_dsp_param_info_fn paramInfoFn_ = nullptr;
    presto_dsp_param_set_fn paramSetFn_ = nullptr;
    presto_dsp_param_get_fn paramGetFn_ = nullptr;
    presto_dsp_reset_fn resetFn_ = nullptr;
    presto_dsp_latency_fn latencyFn_ = nullptr;
    presto_dsp_channels_fn channelsFn_ = nullptr;
};

}  // namespace dsp_scope
