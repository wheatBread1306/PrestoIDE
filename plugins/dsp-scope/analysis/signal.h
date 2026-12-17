// 測定用の信号生成 (UI 非依存)。段階 1 は線形解析のインパルスだけを使う。
// サイン、掃引、ノイズは次の段階 (高調波、Hammerstein、オシロスコープ) で使う。
#pragma once

#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

namespace dsp_scope {

// 先頭だけ amp のインパルス
inline std::vector<float> makeImpulse(int length, float amp = 1.0f) {
    std::vector<float> v(static_cast<size_t>(length > 0 ? length : 0), 0.0f);
    if (!v.empty()) v[0] = amp;
    return v;
}

// 周波数 freqHz、振幅 amp のサイン波
inline std::vector<float> makeSine(int length, double sampleRate, double freqHz, double amp = 1.0) {
    std::vector<float> v(static_cast<size_t>(length > 0 ? length : 0));
    const double w = 2.0 * std::numbers::pi * freqHz / sampleRate;
    for (size_t i = 0; i < v.size(); ++i) v[i] = static_cast<float>(amp * std::sin(w * static_cast<double>(i)));
    return v;
}

// 指数 (対数周波数) のサインスイープ f0 → f1
inline std::vector<float> makeLogSweep(int length, double sampleRate, double f0, double f1, double amp = 1.0) {
    std::vector<float> v(static_cast<size_t>(length > 0 ? length : 0));
    if (v.empty() || f0 <= 0.0 || f1 <= f0) return v;
    const double t = static_cast<double>(length) / sampleRate;
    const double k = std::log(f1 / f0);
    for (size_t i = 0; i < v.size(); ++i) {
        const double ts = static_cast<double>(i) / sampleRate;
        const double phase = 2.0 * std::numbers::pi * f0 * t / k * (std::exp(ts / t * k) - 1.0);
        v[i] = static_cast<float>(amp * std::sin(phase));
    }
    return v;
}

// 毎回同じになるホワイトノイズ (-amp .. +amp の一様分布。線形合同法)
inline std::vector<float> makeNoise(int length, uint32_t seed = 12345u, double amp = 1.0) {
    std::vector<float> v(static_cast<size_t>(length > 0 ? length : 0));
    uint32_t s = seed ? seed : 1u;
    for (auto& x : v) {
        s = s * 1664525u + 1013904223u;
        x = static_cast<float>(amp * (static_cast<double>(s >> 8) / 8388608.0 - 1.0));
    }
    return v;
}

}  // namespace dsp_scope
