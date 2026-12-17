// 自作の FFT (UI 非依存。単体テストから直接 include する)
#pragma once

#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <utility>
#include <vector>

namespace dsp_scope {

using Complex = std::complex<double>;

inline bool isPowerOfTwo(int n) { return n > 0 && (n & (n - 1)) == 0; }

// 反復型 radix-2 DIT FFT (in-place)。inverse=false は順変換 exp(-i 2pi k n / N)、
// true は逆変換 (1/N 付き)。長さは 2 のべき乗であること
inline void fft(std::vector<Complex>& data, bool inverse = false) {
    const size_t n = data.size();
    if (n <= 1) return;

    // ビット反転並べ替え
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(data[i], data[j]);
    }

    // バタフライ演算
    const double sign = inverse ? 1.0 : -1.0;
    for (size_t len = 2; len <= n; len <<= 1) {
        const double angle = sign * 2.0 * std::numbers::pi / static_cast<double>(len);
        const Complex wlen(std::cos(angle), std::sin(angle));
        const size_t half = len >> 1;
        for (size_t i = 0; i < n; i += len) {
            Complex w(1.0, 0.0);
            for (size_t j = 0; j < half; ++j) {
                const Complex u = data[i + j];
                const Complex v = data[i + j + half] * w;
                data[i + j] = u + v;
                data[i + j + half] = u - v;
                w *= wlen;
            }
        }
    }
    if (inverse) {
        const double s = 1.0 / static_cast<double>(n);
        for (auto& c : data) c *= s;
    }
}

// 実数列の FFT。0 .. N/2 の N/2+1 本だけを返す
inline std::vector<Complex> fftReal(const std::vector<double>& x) {
    std::vector<Complex> buf(x.size());
    for (size_t i = 0; i < x.size(); ++i) buf[i] = Complex(x[i], 0.0);
    fft(buf);
    buf.resize(x.size() / 2 + 1);
    return buf;
}

// 位相 [度] を (-180, 180] に折り返す
inline double wrapPhaseDeg(double deg) {
    if (!std::isfinite(deg)) return deg;
    deg = std::fmod(deg, 360.0);
    if (deg > 180.0) deg -= 360.0;
    if (deg <= -180.0) deg += 360.0;
    return deg;
}

}  // namespace dsp_scope
