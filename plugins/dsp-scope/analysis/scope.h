// オシロスコープの解析 (UI 非依存)。サイン、矩形、のこぎり、ノイズを入れ、定常になった後の入力と出力の波形を
// 数周期分取る。L と R の相関係数と、ゴニオメーター用の (Mid, Side) の点列も出す。
#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include "drive.h"

namespace dsp_scope {

enum class Waveform { Sine, Square, Saw, Noise };
inline const char* waveformKey(Waveform w) {
    switch (w) {
        case Waveform::Sine: return "sine";
        case Waveform::Square: return "square";
        case Waveform::Saw: return "saw";
        case Waveform::Noise: return "noise";
    }
    return "sine";
}

struct ScopeOptions {
    Waveform wave = Waveform::Sine;
    double sampleRate = 48000.0;
    double freqHz = 1000.0;
    double levelDb = -6.0;  // ピーク [dBFS]
    int cycles = 4;         // 見る周期数 (ノイズは、この周期数ぶんの長さ)
    Wiring wiring = Wiring::Both;
    int block = 512;
};

struct ScopeResult {
    bool ok = false;
    std::string error;
    Waveform wave = Waveform::Sine;
    double sampleRate = 48000.0;
    double freqHz = 1000.0;
    double levelDb = -6.0;
    int cycles = 4;
    int inCh = 2;
    int outCh = 2;
    int nanCount = 0;
    std::vector<double> in[2];   // 入力 (配線を通したあと)
    std::vector<double> out[2];  // 出力
    double correlation = std::numeric_limits<double>::quiet_NaN();  // 出力の L と R の相関 (2 出力のときだけ)
    std::vector<double> mid;     // 出力の (L+R)/√2
    std::vector<double> side;    // 出力の (L-R)/√2
};

// 1 つの信号の値。ph は周期で数えた位相 (0 .. 1 が 1 周期)
inline double waveformValue(Waveform w, double ph) {
    const double f = ph - std::floor(ph);
    switch (w) {
        case Waveform::Sine: return std::sin(2.0 * std::numbers::pi * ph);
        case Waveform::Square: return f < 0.5 ? 1.0 : -1.0;
        case Waveform::Saw: {
            const double g = (ph + 0.5) - std::floor(ph + 0.5);
            return 2.0 * g - 1.0;
        }
        case Waveform::Noise: return 0.0;
    }
    return 0.0;
}

// 相関係数 (平均は引かない。直流を含む信号でも -1 .. +1 に収まる)。どちらかが無音なら NaN
inline double correlation(const std::vector<double>& a, const std::vector<double>& b) {
    const size_t n = std::min(a.size(), b.size());
    double ab = 0.0, aa = 0.0, bb = 0.0;
    for (size_t i = 0; i < n; ++i) {
        ab += a[i] * b[i];
        aa += a[i] * a[i];
        bb += b[i] * b[i];
    }
    if (aa < 1e-20 || bb < 1e-20) return std::numeric_limits<double>::quiet_NaN();
    return std::clamp(ab / std::sqrt(aa * bb), -1.0, 1.0);
}

inline ScopeResult measureScope(Processor& proc, const ScopeOptions& opt) {
    ScopeResult r;
    r.wave = opt.wave;
    r.sampleRate = opt.sampleRate;
    r.freqHz = opt.freqHz;
    r.levelDb = opt.levelDb;
    if (opt.sampleRate <= 0.0 || opt.freqHz <= 0.0 || opt.block <= 0) {
        r.error = "測定パラメーターが不正です";
        return r;
    }
    const int cycles = std::clamp(opt.cycles, 1, 50);
    r.cycles = cycles;
    const double period = opt.sampleRate / opt.freqHz;
    const double amp = std::pow(10.0, opt.levelDb / 20.0);
    const size_t keep = std::min<size_t>(static_cast<size_t>(std::llround(period * cycles)) + 1, 400000);
    // 過渡を捨てる長さ。捨てたあとの位相が 0 (波形が 0 を上向きに横切るところ) になるよう、整数周期にそろえる
    const double minSkip = 8192.0 + period;
    const double skipCycles = std::ceil(minSkip / period);
    const size_t skip = static_cast<size_t>(std::llround(skipCycles * period));

    uint32_t seed = 12345u;
    auto noise = [&seed]() {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<double>(seed >> 8) / 8388608.0 - 1.0;
    };
    DriveResult d;
    std::string err;
    const double inc = opt.freqHz / opt.sampleRate;
    const bool ok = driveProcessor(
        proc, opt.wiring, skip, keep, opt.block,
        [&](size_t i) { return opt.wave == Waveform::Noise ? amp * noise() : amp * waveformValue(opt.wave, inc * static_cast<double>(i)); }, d,
        err);
    if (!ok) {
        r.error = err;
        return r;
    }
    r.inCh = d.inCh;
    r.outCh = d.outCh;
    r.nanCount = d.nanCount;
    for (int c = 0; c < 2; ++c) {
        r.in[c] = std::move(d.in[c]);
        r.out[c] = std::move(d.out[c]);
    }
    if (r.outCh == 2) {
        r.correlation = correlation(r.out[0], r.out[1]);
        constexpr double s = std::numbers::sqrt2 / 2.0;
        r.mid.resize(r.out[0].size());
        r.side.resize(r.out[0].size());
        for (size_t i = 0; i < r.mid.size(); ++i) {
            r.mid[i] = (r.out[0][i] + r.out[1][i]) * s;
            r.side[i] = (r.out[0][i] - r.out[1][i]) * s;
        }
    }
    r.ok = true;
    return r;
}

}  // namespace dsp_scope
