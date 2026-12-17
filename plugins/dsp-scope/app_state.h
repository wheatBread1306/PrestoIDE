// DSP スコープの状態 (画面、裏スレッドとやり取りする型)
#pragma once

#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "measure.h"
#include "presto_plugin.h"
#include "render.h"

namespace scope {

namespace fs = std::filesystem;

// ---- 画面の選択肢 ----
enum class Mode { Linear, Harmonic, Imd, Hammerstein, Scope, Dynamics, Startup };
inline constexpr int kModeCount = 7;
inline const wchar_t* modeName(int m) {
    static const wchar_t* const names[kModeCount] = {L"線形",         L"高調波",     L"IMD",     L"Hammerstein",
                                                     L"オシロスコープ", L"ダイナミクス", L"起動チェック"};
    return names[m];
}

enum class GraphSet { MagPhase, Mag, Phase, Ir, GroupDelay, All };
inline constexpr int kGraphSetCount = 6;
inline const wchar_t* graphSetName(int g) {
    static const wchar_t* const names[kGraphSetCount] = {L"振幅と位相", L"振幅", L"位相", L"IR", L"群遅延", L"すべて"};
    return names[g];
}

enum class Display { LeftRight, MidSide, Matrix };
inline const wchar_t* displayName(int d) {
    static const wchar_t* const names[3] = {L"L と R を重ねる", L"Mid と Side", L"2×2 の全部"};
    return names[d];
}

inline const wchar_t* wiringName(int w) {
    static const wchar_t* const names[5] = {L"L と R に同じ", L"L だけ", L"R だけ", L"Mid だけ", L"Side だけ"};
    return names[w];
}

inline constexpr double kRates[3] = {44100.0, 48000.0, 96000.0};
inline const wchar_t* rateName(int r) {
    static const wchar_t* const names[3] = {L"44.1 kHz", L"48 kHz", L"96 kHz"};
    return names[r];
}

enum class PaneKind { Mag, Phase, Ir, GroupDelay, Spectrum, Wave, Hammerstein, DynStatic, DynTime };
inline constexpr int kPaneKindCount = 9;

// 上部のスライダー (モードごとに出すものが違う)
enum TopSlider {
    TsHarmFreq = 0,
    TsHarmLevel,
    TsImdLevel,
    TsScopeFreq,
    TsScopeLevel,
    TsScopeCycles,
    TsHammLevel,
    kTopSliderCount
};

inline const wchar_t* waveformName(int w) {
    static const wchar_t* const names[4] = {L"サイン", L"矩形", L"のこぎり", L"ノイズ"};
    return names[w];
}
inline const wchar_t* imdKindLabel(int k) {
    static const wchar_t* const names[2] = {L"SMPTE", L"CCIF"};
    return names[k];
}

// ---- 裏スレッドの仕事 ----
struct TargetCandidate {
    std::string targetName;
    fs::path dllPath;
};

struct TargetEntry {
    std::string label;
    fs::path dllPath;
    std::string fileName;
    int classIndex = -1;     // VST3 のクラスの番号 (Audio Module Class の中で何番目か)。DLL は -1
    bool installed = false;  // 標準のフォルダーのインストール済み VST3
};

struct WorkerJob {
    enum class Kind { ScanAndMeasure, MeasureSingle, HealthCheck };
    Kind kind = Kind::ScanAndMeasure;
    uint64_t generation = 0;
    std::vector<TargetCandidate> candidates;
    fs::path preferredPath;
    int preferredClass = -1;
    bool scanInstalled = true;  // インストール済みの VST3 を一覧の後ろに足す
    double sampleRate = 48000.0;
    std::map<std::string, double> params;  // パラメーターの id → 値 (無いものは DLL の既定のまま)
    // どのモードの測定をするか (線形は withLinear が true のとき、いつも測る)
    Mode mode = Mode::Linear;
    bool withLinear = true;
    dsp_scope::Wiring wiring = dsp_scope::Wiring::Both;
    double stimFreq = 1000.0;     // 高調波、オシロスコープ
    double stimLevelDb = -6.0;    // 高調波、IMD、オシロスコープ
    dsp_scope::ImdKind imdKind = dsp_scope::ImdKind::Smpte;
    dsp_scope::Waveform waveform = dsp_scope::Waveform::Sine;
    int cycles = 4;
    int hammersteinOrder = 5;
};

struct WorkerResult {
    uint64_t generation = 0;
    bool updatedTargets = false;
    std::vector<TargetEntry> validTargets;
    fs::path measuredPath;
    int measuredClass = -1;
    std::string measuredFileName;
    uint64_t measuredMtime = 0;
    bool hasMeasurement = false;
    std::shared_ptr<const dsp_scope::LinearResult> linear;  // 測らなかったときは空
    std::shared_ptr<const dsp_scope::HarmonicResult> harmonic;
    std::shared_ptr<const dsp_scope::ImdResult> imd;
    std::shared_ptr<const dsp_scope::HammersteinResult> hammerstein;
    std::shared_ptr<const dsp_scope::ScopeResult> scope;
    std::shared_ptr<const dsp_scope::DynamicsResult> dynamics;
    std::shared_ptr<const dsp_scope::HealthResult> health;
    bool isHealthProgress = false;
    bool isHammersteinPreview = false;  // 先に出す短いスイープの結果 (このあと長いスイープの結果が届く)
    int healthDone = 0;
    int healthTotal = 0;
    std::string healthCurrentTitle;
    std::vector<dsp_scope::ParamInfo> params;
    std::vector<double> paramValues;  // 測ったときの値 (params と同じ並び)
    std::vector<std::string> paramDisplay;  // 同じ値の表示用の文字列 (VST3 のプラグインの表記。無ければ空)
    int abi = 1;
    int inCh = 2;
    int outCh = 2;
    int latency = 0;
    double sampleRate = 48000.0;
    std::string error;
    std::string timestampText;
};

// ---- 画面の部品の当たり判定 (描くたびに作り直す) ----
enum class HitId {
    Tab,
    Combo,
    ComboItem,
    Graph,
    Measure,
    Hold,
    ClearHold,
    Overlay,
    PaneAuto,
    PaneZoomIn,
    PaneZoomOut,
    PaneUp,
    PaneDown,
    Slider,
    TopSlider,
    Sweep,
    ImdKind,
    HammOrder,
    HammCh,
    Wave,
    HealthStart,
    HealthArea,
    ParamsDefault,
    OpenEditor,
    Plot,
    ParamArea,
    Dismiss,
};

struct Hit {
    D2D1_RECT_F rect{};
    HitId id = HitId::Dismiss;
    int a = 0;
    int b = 0;
};

enum class ComboId { Target = 0, Rate = 1, Wiring = 2, Display = 3 };

struct AxisState {
    bool autoRange = true;
    double lo = 0.0;
    double hi = 1.0;
    double curLo = 0.0;  // 直近に描いた範囲 (手動に切り替えるときの出発点)
    double curHi = 1.0;
};

struct PaneRect {
    PaneKind kind = PaneKind::Mag;
    D2D1_RECT_F plot{};
    double yLo = 0.0;   // 縦軸の範囲 (描いたときのもの)
    double yHi = 1.0;
    double tMax = 1.0;  // IR の横軸の右端 [ms]
};

struct AppState {
    HWND hwnd = nullptr;
    presto::Plugin plugin;
    BackBuffer backBuffer;
    Renderer render;

    bool attached = false;
    bool testMode = false;
    bool measuring = false;
    uint64_t generation = 0;

    // 対象
    std::vector<TargetEntry> targets;
    fs::path selectedPath;
    int selectedClass = -1;
    fs::path lastMeasuredPath;
    int lastMeasuredClass = -1;
    std::string lastMeasuredFileName;
    uint64_t lastMeasuredMtime = 0;
    std::string lastTimestamp;
    fs::path sdkHeaderPath;

    // 測定結果
    std::shared_ptr<const dsp_scope::LinearResult> linear;
    dsp_scope::LinearView view;
    std::shared_ptr<const dsp_scope::LinearResult> held;      // 「今の結果を残す」で残したもの
    std::shared_ptr<const dsp_scope::LinearResult> previous;  // 前回のビルドの結果
    std::string previousTimestamp;
    dsp_scope::LinearView refView;
    std::shared_ptr<const dsp_scope::HarmonicResult> harmonic;
    std::shared_ptr<const dsp_scope::ImdResult> imd;
    std::shared_ptr<const dsp_scope::HammersteinResult> hammerstein;
    std::shared_ptr<const dsp_scope::ScopeResult> scope;
    std::shared_ptr<const dsp_scope::DynamicsResult> dynamics;
    std::shared_ptr<const dsp_scope::HealthResult> health;
    bool healthRunning = false;
    bool editorOpen = false;  // VST3 のプラグインの画面を開いている
    int healthDone = 0;
    int healthTotal = 0;
    std::string healthCurrentTitle;
    float healthScroll = 0.0f;
    float healthContentH = 0.0f;
    float healthViewH = 0.0f;
    std::string errorText;
    std::vector<dsp_scope::ParamInfo> params;
    std::map<std::string, double> paramValues;  // 画面で動かした値だけ (id → 値。ビルドをまたいで保つ。動かしていないものは DLL の今の値に従う)
    std::vector<double> paramActual;            // 最後の測定のときの値 (params と同じ並び)
    std::vector<std::string> paramDisplay;      // 同じ値の表示用の文字列 (VST3)
    int abi = 1;
    int inCh = 2;
    int outCh = 2;
    int latency = 0;
    int measureCount = 0;

    // 画面の選択
    Mode mode = Mode::Linear;
    GraphSet graphSet = GraphSet::MagPhase;
    Display display = Display::LeftRight;
    dsp_scope::Wiring wiring = dsp_scope::Wiring::Both;
    int rateIndex = 1;  // 48 kHz
    bool overlay = true;
    AxisState axes[kPaneKindCount];
    double topValue[kTopSliderCount] = {1000.0, -6.0, -6.0, 1000.0, -6.0, 4.0, -6.0};  // 上部のスライダーの値
    dsp_scope::ImdKind imdKind = dsp_scope::ImdKind::Smpte;
    dsp_scope::Waveform waveform = dsp_scope::Waveform::Sine;
    int hammersteinOrder = 5;
    int hammersteinCh = 0;  // 0: L, 1: R
    bool hammersteinRefining = false;  // 短いスイープの結果を出していて、長いスイープで測り直している
    bool sweeping = false;  // 高調波の「自動で掃引する」
    int openCombo = -1;  // 開いているコンボ (ComboId)。-1 は閉じている
    D2D1_RECT_F openComboRect{};

    // マウス
    int mouseX = -10000;
    int mouseY = -10000;
    bool mouseTracking = false;
    int dragParam = -1;
    int dragTop = -1;
    float paramScroll = 0.0f;
    float paramContentH = 0.0f;
    float paramViewH = 0.0f;

    // 描いたときに決まる配置
    std::vector<Hit> hits;
    std::vector<PaneRect> panes;
    D2D1_RECT_F gonioRect{};  // オシロスコープのゴニオメーターと相関メーター (無いときは幅 0)
    D2D1_RECT_F corrRect{};
    std::string lastLayoutLog;
};

}  // namespace scope
