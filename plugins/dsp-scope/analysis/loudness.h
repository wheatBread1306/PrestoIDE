// 音量の測定 (UI 非依存)。ITU-R BS.1770 の LUFS、トゥルーピーク、1 オクターブごとの音量
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <vector>

#include "spectrum.h"

namespace dsp_scope {

struct LoudnessResult {
    double integratedLufs = -std::numeric_limits<double>::infinity();
    double shortTermMaxLufs = -std::numeric_limits<double>::infinity();  // 3 秒の窓の最大
    double samplePeakDb = -std::numeric_limits<double>::infinity();
    double truePeakDb = -std::numeric_limits<double>::infinity();  // 4 倍にして測る
    std::vector<double> bandHz;  // 1 オクターブごとの中心
    std::vector<double> bandDb;  // その帯域の RMS [dBFS] (チャンネルの電力の平均)
};

namespace detail {

struct Biquad {
    double b0, b1, b2, a1, a2;
    double z1 = 0.0, z2 = 0.0;
    double run(double x) {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// K 特性の 1 段目 (高域の棚)。規格の 48 kHz の係数を、どのサンプルレートでも作れる形にしたもの
inline Biquad kShelf(double sr) {
    const double k = std::tan(std::numbers::pi * 1681.974450955533 / sr);
    const double q = 0.7071752369554196;
    const double vh = std::pow(10.0, 3.999843853973347 / 20.0);
    const double vb = std::pow(vh, 0.4996667741545416);
    const double a0 = 1.0 + k / q + k * k;
    return {(vh + vb * k / q + k * k) / a0, 2.0 * (k * k - vh) / a0, (vh - vb * k / q + k * k) / a0, 2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0};
}
// 2 段目 (低域を落とす)
inline Biquad kHighpass(double sr) {
    const double k = std::tan(std::numbers::pi * 38.13547087602444 / sr);
    const double q = 0.5003270373238773;
    const double a0 = 1.0 + k / q + k * k;
    return {1.0, -2.0, 1.0, 2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0};
}

inline double truePeak(const std::vector<float>& x) {
    constexpr int kUp = 4, kHalf = 16;
    double coef[kUp][2 * kHalf]{};
    for (int p = 1; p < kUp; ++p) {
        double sum = 0.0;
        for (int i = 0; i < 2 * kHalf; ++i) {
            const double t = (i - kHalf + 1) - static_cast<double>(p) / kUp;
            const double win = 0.5 + 0.5 * std::cos(std::numbers::pi * t / kHalf);
            coef[p][i] = std::sin(std::numbers::pi * t) / (std::numbers::pi * t) * win;
            sum += coef[p][i];
        }
        for (double& v : coef[p]) v /= sum;
    }
    double peak = 0.0;
    const long long n = static_cast<long long>(x.size());
    for (long long i = 0; i < n; ++i) {
        peak = std::max(peak, std::abs(static_cast<double>(x[static_cast<size_t>(i)])));
        for (int p = 1; p < kUp; ++p) {
            double y = 0.0;
            for (int j = 0; j < 2 * kHalf; ++j) {
                const long long s = i + j - kHalf + 1;
                if (s >= 0 && s < n) y += coef[p][j] * static_cast<double>(x[static_cast<size_t>(s)]);
            }
            peak = std::max(peak, std::abs(y));
        }
    }
    return peak;
}

}  // namespace detail

inline LoudnessResult measureLoudness(const std::vector<std::vector<float>>& ch, double sr) {
    LoudnessResult r;
    const double inf = std::numeric_limits<double>::infinity();
    if (ch.empty() || ch[0].empty()) return r;
    const size_t n = ch[0].size();
    const auto db = [&](double a) { return a > 0.0 ? 20.0 * std::log10(a) : -inf; };
    const auto lufs = [&](double p) { return p > 0.0 ? -0.691 + 10.0 * std::log10(p) : -inf; };

    const size_t hop = static_cast<size_t>(std::llround(sr * 0.1));
    std::vector<double> hopPower(n / hop, 0.0);  // 100 ms ごとの、K 特性をかけた電力 (チャンネルの和)
    double peak = 0.0, tp = 0.0;
    for (const auto& x : ch) {
        auto f1 = detail::kShelf(sr);
        auto f2 = detail::kHighpass(sr);
        for (size_t i = 0; i < n; ++i) {
            const double y = f2.run(f1.run(static_cast<double>(x[i])));
            if (i / hop < hopPower.size()) hopPower[i / hop] += y * y / static_cast<double>(hop);
            peak = std::max(peak, std::abs(static_cast<double>(x[i])));
        }
        tp = std::max(tp, detail::truePeak(x));
    }
    r.samplePeakDb = db(peak);
    r.truePeakDb = db(tp);

    const auto windows = [&](size_t len) {
        std::vector<double> out;
        for (size_t i = 0; i + len <= hopPower.size(); ++i) {
            double s = 0.0;
            for (size_t k = 0; k < len; ++k) s += hopPower[i + k];
            out.push_back(s / static_cast<double>(len));
        }
        return out;
    };
    const auto blocks = windows(4);
    const auto gatedMean = [&](double gate) {
        double s = 0.0;
        size_t count = 0;
        for (const double p : blocks) {
            if (lufs(p) > gate) {
                s += p;
                ++count;
            }
        }
        return count ? s / static_cast<double>(count) : 0.0;
    };
    const double first = gatedMean(-70.0);
    if (first > 0.0) r.integratedLufs = lufs(gatedMean(std::max(-70.0, lufs(first) - 10.0)));
    for (const double p : windows(30)) r.shortTermMaxLufs = std::max(r.shortTermMaxLufs, lufs(p));

    // 1 オクターブごとの音量: 窓をかけた FFT の電力を、曲の全体で平均する
    constexpr size_t kFft = 16384;
    std::vector<double> mean(kFft / 2 + 1, 0.0);
    size_t frames = 0;
    for (const auto& x : ch) {
        for (size_t at = 0; at + kFft <= n; at += kFft) {
            const auto s = analyzeSpectrum(std::vector<double>(x.begin() + static_cast<std::ptrdiff_t>(at), x.begin() + static_cast<std::ptrdiff_t>(at + kFft)));
            for (size_t k = 0; k < mean.size(); ++k) mean[k] += s.power[k];
            ++frames;
        }
    }
    if (frames) {
        for (double f = 31.25; f < 17000.0 && f * std::numbers::sqrt2 < sr * 0.5; f *= 2.0) {
            double p = 0.0;
            for (size_t k = 1; k + 1 < mean.size(); ++k) {
                const double hz = binFreq(static_cast<int>(k), sr, static_cast<int>(kFft));
                if (hz >= f / std::numbers::sqrt2 && hz < f * std::numbers::sqrt2) p += mean[k];
            }
            r.bandHz.push_back(f);
            r.bandDb.push_back(p > 0.0 ? 10.0 * std::log10(p / static_cast<double>(frames)) : -inf);
        }
    }
    return r;
}

}  // namespace dsp_scope
