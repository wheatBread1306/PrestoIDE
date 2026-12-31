// 線形解析 (UI 非依存)。インパルスを L だけ・R だけに入れて 2×2 の伝達を取り、
// 入力の配線ごとの周波数特性、位相、IR、群遅延、L と R の位相差と時間差を出す。
//
// 配線 (入力の混ぜ方) は 2×2 の結果の重ね合わせで作る。つまり線形で時間不変な処理を前提とし、
// 配線を変えても測り直さない。非線形な処理の解析は次の段階 (高調波、Hammerstein) で扱う。
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include "../processor.h"
#include "fft.h"

namespace dsp_scope {

// 入力の配線。Mid / Side は直交変換 (M = (L+R)/√2、S = (L-R)/√2) の向きで入れる
enum class Wiring { Both, LeftOnly, RightOnly, MidOnly, SideOnly };

struct WiringWeights {
    double l = 1.0;
    double r = 1.0;
};

inline WiringWeights wiringWeights(Wiring w) {
    constexpr double s = std::numbers::sqrt2 / 2.0;
    switch (w) {
        case Wiring::Both: return {1.0, 1.0};
        case Wiring::LeftOnly: return {1.0, 0.0};
        case Wiring::RightOnly: return {0.0, 1.0};
        case Wiring::MidOnly: return {s, s};
        case Wiring::SideOnly: return {s, -s};
    }
    return {1.0, 1.0};
}

inline const char* wiringKey(Wiring w) {
    switch (w) {
        case Wiring::Both: return "both";
        case Wiring::LeftOnly: return "left";
        case Wiring::RightOnly: return "right";
        case Wiring::MidOnly: return "mid";
        case Wiring::SideOnly: return "side";
    }
    return "both";
}

// 1 つの入力 → 1 つの出力の伝達。ir は時間波形、x は ir の FFT、y は n*ir の FFT (群遅延用)。
// どちらも 0 .. N/2 の N/2+1 本
struct Transfer {
    bool valid = false;
    std::vector<double> ir;
    std::vector<Complex> x;
    std::vector<Complex> y;
};

struct LinearResult {
    bool ok = false;
    std::string error;
    double sampleRate = 48000.0;
    int fftSize = 0;
    int inCh = 2;
    int outCh = 2;
    int nanCount = 0;           // NaN / Inf の出力サンプル数
    bool hasNonFinite = false;
    std::vector<double> freqHz;  // 0 .. N/2
    Transfer h[2][2];            // [出力][入力]: h[0][0]=L→L、h[1][0]=L→R、h[0][1]=R→L、h[1][1]=R→R
};

struct MeasureOptions {
    double sampleRate = 48000.0;
    int fftSize = 32768;
    int block = 512;
    double levelDb = 0.0;  // インパルスのピーク [dBFS]。コンプやリミッターを働かせずに測るときは下げる (結果は 0 dB に直して返す)
};

// proc は prepare 済み (パラメーターも設定済み) であること。入力ごとに reset してから測る
inline LinearResult measureLinear(Processor& proc, const MeasureOptions& opt = {}) {
    LinearResult r;
    r.sampleRate = opt.sampleRate;
    r.fftSize = opt.fftSize;
    if (opt.sampleRate <= 0.0 || !isPowerOfTwo(opt.fftSize) || opt.fftSize < 2 || opt.block <= 0) {
        r.error = "測定パラメーターが不正です";
        return r;
    }
    const int inCh = std::clamp(proc.inputChannels(), 1, 2);
    const int outCh = std::clamp(proc.outputChannels(), 1, 2);
    const int ch = std::max(inCh, outCh);
    r.inCh = inCh;
    r.outCh = outCh;
    const size_t n = static_cast<size_t>(opt.fftSize);
    const size_t blk = static_cast<size_t>(opt.block);

    std::vector<std::vector<float>> inBuf(static_cast<size_t>(ch), std::vector<float>(blk, 0.0f));
    std::vector<std::vector<float>> outBuf(static_cast<size_t>(ch), std::vector<float>(blk, 0.0f));
    std::vector<const float*> inPtrs(static_cast<size_t>(ch));
    std::vector<float*> outPtrs(static_cast<size_t>(ch));
    for (size_t c = 0; c < static_cast<size_t>(ch); ++c) {
        inPtrs[c] = inBuf[c].data();
        outPtrs[c] = outBuf[c].data();
    }

    const double amp = std::pow(10.0, opt.levelDb / 20.0);
    std::string err;
    for (int in = 0; in < inCh; ++in) {
        if (!proc.reset(err)) {
            r.error = err.empty() ? "reset に失敗しました" : err;
            return r;
        }
        std::vector<std::vector<double>> ir(static_cast<size_t>(outCh), std::vector<double>(n, 0.0));
        size_t done = 0;
        while (done < n) {
            const size_t frames = std::min(blk, n - done);
            for (size_t c = 0; c < static_cast<size_t>(ch); ++c) {
                std::fill(inBuf[c].begin(), inBuf[c].end(), 0.0f);
                std::fill(outBuf[c].begin(), outBuf[c].end(), 0.0f);
            }
            if (done == 0) inBuf[static_cast<size_t>(in)][0] = static_cast<float>(amp);
            if (!proc.process(inPtrs.data(), outPtrs.data(), static_cast<int>(frames), err)) {
                r.error = err.empty() ? "process に失敗しました" : err;
                return r;
            }
            for (size_t c = 0; c < static_cast<size_t>(outCh); ++c) {
                for (size_t i = 0; i < frames; ++i) {
                    const float v = outBuf[c][i];
                    if (std::isfinite(v)) {
                        ir[c][done + i] = static_cast<double>(v) / amp;
                    } else {
                        ++r.nanCount;
                    }
                }
            }
            done += frames;
        }
        for (int o = 0; o < outCh; ++o) {
            Transfer& t = r.h[o][in];
            t.ir = std::move(ir[static_cast<size_t>(o)]);
            t.x = fftReal(t.ir);
            std::vector<double> nir(n);
            for (size_t i = 0; i < n; ++i) nir[i] = static_cast<double>(i) * t.ir[i];
            t.y = fftReal(nir);
            t.valid = true;
        }
    }
    r.hasNonFinite = r.nanCount > 0;
    r.freqHz.resize(n / 2 + 1);
    for (size_t k = 0; k < r.freqHz.size(); ++k)
        r.freqHz[k] = opt.sampleRate * static_cast<double>(k) / static_cast<double>(n);
    r.ok = true;
    return r;
}

// ---- 表示用の曲線 ----

struct Curve {
    std::vector<double> magDb;         // 振幅 [dB]
    std::vector<double> phaseDeg;      // 位相 [度] (-180 .. 180)
    std::vector<double> groupDelayMs;  // 群遅延 [ms]。信号が小さすぎる帯域は NaN
    std::vector<double> ir;            // インパルス応答 (時間波形)
    bool valid() const { return !magDb.empty(); }
};

struct LinearView {
    bool ok = false;
    double sampleRate = 48000.0;
    int fftSize = 0;
    int inCh = 2;
    int outCh = 2;
    std::vector<double> freqHz;
    Curve out[2];     // 配線を通した出力 L、R
    Curve mid, side;  // 配線を通した出力の Mid、Side (2 出力のときだけ)
    bool hasMs = false;
    Curve h[2][2];    // 2×2 の伝達そのもの (配線に依存しない)
    std::vector<double> lrPhaseDiffDeg;  // R の位相 - L の位相 (配線を通した出力)
    std::vector<double> lrTimeDiffMs;    // R の群遅延 - L の群遅延 (正なら R が遅い)
};

namespace detail {

struct Term {
    const Transfer* t;
    double w;
};

constexpr double kMinMag = 1e-8;         // -160 dB 下限
constexpr double kGroupDelayMinMag = 1e-5;  // これより小さい帯域は群遅延を出さない (-100 dB)

inline Curve makeCurve(const LinearResult& r, const std::vector<Term>& terms) {
    Curve c;
    if (terms.empty()) return c;
    const size_t bins = r.freqHz.size();
    const size_t n = static_cast<size_t>(r.fftSize);
    c.magDb.resize(bins);
    c.phaseDeg.resize(bins);
    c.groupDelayMs.resize(bins);
    c.ir.assign(n, 0.0);
    for (const auto& term : terms) {
        for (size_t i = 0; i < n; ++i) c.ir[i] += term.w * term.t->ir[i];
    }
    constexpr double kRadToDeg = 180.0 / std::numbers::pi;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (size_t k = 0; k < bins; ++k) {
        Complex x(0.0, 0.0);
        Complex y(0.0, 0.0);
        for (const auto& term : terms) {
            x += term.w * term.t->x[k];
            y += term.w * term.t->y[k];
        }
        const double mag = std::abs(x);
        c.magDb[k] = 20.0 * std::log10(std::max(mag, kMinMag));
        c.phaseDeg[k] = std::atan2(x.imag(), x.real()) * kRadToDeg;
        // 群遅延 = -dφ/dω = Re( FFT(n·h) / FFT(h) ) [サンプル]
        c.groupDelayMs[k] = (mag >= kGroupDelayMinMag) ? (y / x).real() / r.sampleRate * 1000.0 : nan;
    }
    return c;
}

}  // namespace detail

// 測定結果から、配線を通した表示用の曲線をすべて作る
inline LinearView makeView(const LinearResult& r, Wiring wiring) {
    LinearView v;
    if (!r.ok) return v;
    v.sampleRate = r.sampleRate;
    v.fftSize = r.fftSize;
    v.inCh = r.inCh;
    v.outCh = r.outCh;
    v.freqHz = r.freqHz;

    // 入力が 1 本だけなら、配線によらずその 1 本を使う
    WiringWeights w = wiringWeights(wiring);
    if (r.inCh < 2) w = {1.0, 0.0};

    for (int o = 0; o < r.outCh; ++o) {
        for (int i = 0; i < r.inCh; ++i) v.h[o][i] = detail::makeCurve(r, {{&r.h[o][i], 1.0}});
        std::vector<detail::Term> terms;
        if (w.l != 0.0) terms.push_back({&r.h[o][0], w.l});
        if (r.inCh > 1 && w.r != 0.0) terms.push_back({&r.h[o][1], w.r});
        v.out[o] = detail::makeCurve(r, terms);
    }
    if (r.outCh == 2) {
        constexpr double s = std::numbers::sqrt2 / 2.0;
        std::vector<detail::Term> mid;
        std::vector<detail::Term> side;
        for (int i = 0; i < r.inCh; ++i) {
            const double wi = (i == 0) ? w.l : w.r;
            if (wi == 0.0) continue;
            mid.push_back({&r.h[0][i], wi * s});
            mid.push_back({&r.h[1][i], wi * s});
            side.push_back({&r.h[0][i], wi * s});
            side.push_back({&r.h[1][i], -wi * s});
        }
        v.mid = detail::makeCurve(r, mid);
        v.side = detail::makeCurve(r, side);
        v.hasMs = true;

        const size_t bins = v.freqHz.size();
        v.lrPhaseDiffDeg.resize(bins);
        v.lrTimeDiffMs.resize(bins);
        for (size_t k = 0; k < bins; ++k) {
            v.lrPhaseDiffDeg[k] = wrapPhaseDeg(v.out[1].phaseDeg[k] - v.out[0].phaseDeg[k]);
            v.lrTimeDiffMs[k] = v.out[1].groupDelayMs[k] - v.out[0].groupDelayMs[k];  // NaN はそのまま NaN
        }
    }
    v.ok = true;
    return v;
}

// ---- 周波数での値の取り出し (カーソルの表示、テスト用) ----

// 周波数 f での値を線形補間する。どちらかの隣が NaN なら NaN
inline double valueAtFreq(const std::vector<double>& freqHz, const std::vector<double>& values, double f) {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    if (freqHz.empty() || values.size() != freqHz.size()) return nan;
    if (f <= freqHz.front()) return values.front();
    if (f >= freqHz.back()) return values.back();
    const auto it = std::lower_bound(freqHz.begin(), freqHz.end(), f);
    const size_t hi = static_cast<size_t>(it - freqHz.begin());
    const size_t lo = hi - 1;
    const double t = (freqHz[hi] > freqHz[lo]) ? (f - freqHz[lo]) / (freqHz[hi] - freqHz[lo]) : 0.0;
    return values[lo] + (values[hi] - values[lo]) * t;
}

// 位相 [度] 用。折り返しをまたぐときは短い側を通って補間する
inline double phaseAtFreq(const std::vector<double>& freqHz, const std::vector<double>& phaseDeg, double f) {
    if (freqHz.empty() || phaseDeg.size() != freqHz.size()) return std::numeric_limits<double>::quiet_NaN();
    if (f <= freqHz.front()) return phaseDeg.front();
    if (f >= freqHz.back()) return phaseDeg.back();
    const auto it = std::lower_bound(freqHz.begin(), freqHz.end(), f);
    const size_t hi = static_cast<size_t>(it - freqHz.begin());
    const size_t lo = hi - 1;
    const double t = (freqHz[hi] > freqHz[lo]) ? (f - freqHz[lo]) / (freqHz[hi] - freqHz[lo]) : 0.0;
    return wrapPhaseDeg(phaseDeg[lo] + wrapPhaseDeg(phaseDeg[hi] - phaseDeg[lo]) * t);
}

}  // namespace dsp_scope
