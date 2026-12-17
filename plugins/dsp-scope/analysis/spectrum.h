// 窓をかけたスペクトルの部品 (UI 非依存)。高調波と IMD が使う。
//
// 周波数は FFT のビンにそろえる (コヒーレント): 窓の長さにちょうど整数周期が入る周波数にすると、
// 基本波も倍音も混変調の成分も、ビンの真ん中に立ち、漏れがほとんど出ない。
// 窓は 4 項の Blackman-Harris (サイドローブ -92 dB)。成分のレベルは、主ローブの ±4 ビンの電力を足して出す。
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <vector>

#include "fft.h"

namespace dsp_scope {

constexpr int kLobeHalf = 4;  // Blackman-Harris の主ローブの半幅 (ビン)

inline std::vector<double> blackmanHarris(size_t n) {
    std::vector<double> w(n);
    constexpr double a0 = 0.35875, a1 = 0.48829, a2 = 0.14128, a3 = 0.01168;
    for (size_t i = 0; i < n; ++i) {
        const double t = 2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(n);
        w[i] = a0 - a1 * std::cos(t) + a2 * std::cos(2.0 * t) - a3 * std::cos(3.0 * t);
    }
    return w;
}

// 周波数 freq に最も近い、窓にちょうど整数周期が入るビン番号
inline int coherentBin(double freq, double sampleRate, int n, int minBin) {
    const int m = static_cast<int>(std::lround(freq * static_cast<double>(n) / sampleRate));
    return std::max(minBin, m);
}

inline double binFreq(int bin, double sampleRate, int n) { return sampleRate * static_cast<double>(bin) / static_cast<double>(n); }

struct Spectrum {
    std::vector<double> power;  // 片側の電力 p_k (k = 0 .. N/2)。正弦波 1 本の p の合計 = 振幅² / 2
    std::vector<double> ampDb;  // 表示用: 正弦波の振幅が dBFS で出る (ピークのビンで正しい値)
};

// x は先頭から N 個 (2 のべき乗) を使う
inline Spectrum analyzeSpectrum(const std::vector<double>& x) {
    Spectrum s;
    const size_t n = x.size();
    if (!isPowerOfTwo(static_cast<int>(n)) || n < 8) return s;
    const auto w = blackmanHarris(n);
    double sumW = 0.0, sumW2 = 0.0;
    std::vector<double> xw(n);
    for (size_t i = 0; i < n; ++i) {
        xw[i] = x[i] * w[i];
        sumW += w[i];
        sumW2 += w[i] * w[i];
    }
    const auto X = fftReal(xw);
    s.power.resize(X.size());
    s.ampDb.resize(X.size());
    for (size_t k = 0; k < X.size(); ++k) {
        const double m2 = std::norm(X[k]);
        s.power[k] = 2.0 * m2 / (static_cast<double>(n) * sumW2);
        const double amp = 2.0 * std::sqrt(m2) / sumW;
        s.ampDb[k] = amp > 1e-12 ? 20.0 * std::log10(amp) : -240.0;
    }
    return s;
}

// 中心ビンの前後 half ビンの電力の合計
inline double lobePower(const Spectrum& s, int center, int half = kLobeHalf) {
    double p = 0.0;
    for (int k = center - half; k <= center + half; ++k) {
        if (k < 1 || static_cast<size_t>(k) >= s.power.size() - 1) continue;
        p += s.power[static_cast<size_t>(k)];
    }
    return p;
}

// 電力 → 振幅の dBFS (正弦波: 電力 = 振幅² / 2)
inline double powerToAmpDb(double p) { return p > 1e-30 ? 10.0 * std::log10(2.0 * p) : -300.0; }
inline double powerRatioDb(double p, double ref) { return (p > 1e-30 && ref > 1e-30) ? 10.0 * std::log10(p / ref) : -300.0; }

}  // namespace dsp_scope
