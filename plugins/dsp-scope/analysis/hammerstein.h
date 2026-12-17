// Hammerstein 解析 (Farina 法・UI 非依存)。
// 指数のサインスイープを入れ、逆フィルター (時間反転して +6 dB/oct 補正したスイープ) との畳み込みで、
// 1 次〜n 次の倍音ごとのインパルス応答を時間で切り分け、それぞれの周波数特性 (横軸は基本の周波数) を出す。
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include "drive.h"
#include "fft.h"

namespace dsp_scope {

constexpr int kMaxHammersteinOrder = 9;

struct HammersteinOptions {
    double sampleRate = 48000.0;
    double levelDb = -6.0;  // スイープの振幅 [dBFS]
    int maxOrder = 5;       // 2 .. 9
    int sweepLen = 0;       // 0 のときは自動 (2 の冪)
    Wiring wiring = Wiring::Both;
    int block = 512;
    // 途中で止めるかを返す (新しい測定の依頼が来たときなど)。区切りごとに見る
    std::function<bool()> cancelled;
};

struct HammersteinChannel {
    bool valid = false;
    // [order] = 1 .. maxOrder。各要素は freqAxis と同じ長さ。ナイキストを超える点は NaN
    std::vector<double> orderDb[kMaxHammersteinOrder + 1];
};

struct HammersteinResult {
    bool ok = false;
    std::string error;
    double sampleRate = 48000.0;
    int sweepLen = 0;
    bool refined = false;  // 長いスイープで測った結果か (先に出す短い結果は false)
    int maxOrder = 5;
    double levelDb = -6.0;
    int inCh = 2;
    int outCh = 2;
    int nanCount = 0;
    std::vector<double> freqAxis;  // 0 .. N_ir/2 (基本の周波数 [Hz])
    HammersteinChannel ch[2];
};

inline int defaultHammersteinSweepLen(double sampleRate) { return sampleRate > 60000.0 ? 262144 : 131072; }

// 2 回目の (精密な) 測定のスイープの長さ。既定の 4 倍 (48 kHz で約 11 秒) で、次数どうしの間隔が広がり、
// 隣の次数からの漏れが低い周波数で 20〜40 dB 減る。メモリと時間を抑えるため 2^19 までにする (96 kHz では 2 倍)
inline int refinedHammersteinSweepLen(double sampleRate) { return std::min(defaultHammersteinSweepLen(sampleRate) * 4, 524288); }

// 線形補間で周波数 f の値を読む (範囲外や NaN の隣は NaN)
inline double interpMagDb(const std::vector<double>& magDb, double sr, size_t nIr, double f) {
    if (f <= 0.0 || f >= sr * 0.5) return std::numeric_limits<double>::quiet_NaN();
    const double bin = f * static_cast<double>(nIr) / sr;
    const size_t i0 = static_cast<size_t>(std::floor(bin));
    const size_t i1 = i0 + 1;
    if (i1 >= magDb.size()) return std::numeric_limits<double>::quiet_NaN();
    const double frac = bin - static_cast<double>(i0);
    return magDb[i0] + frac * (magDb[i1] - magDb[i0]);
}

// 次数ごとの切り出し: 中心 c の前 pre、後ろ post を取る。両端の外側の半分ずつを Hann で絞る (Tukey 形)。
// 隣の次数の応答の尾や、帯域の端の揺れが、短い四角の窓で低い周波数へ広がる (漏れる) のを防ぐため、
// 窓は次数どうしの間隔いっぱいまで長く取り、端はなだらかにする。長い窓は低い周波数の分解能も上げる
struct HammersteinWindow {
    size_t pre = 0;
    size_t post = 0;
    size_t fftLen = 0;  // pre + post 以上の 2 の冪
};

inline HammersteinWindow makeHammersteinWindow(double pre, double post) {
    HammersteinWindow w;
    w.pre = static_cast<size_t>(std::max(16.0, pre));
    w.post = static_cast<size_t>(std::max(32.0, post));
    w.fftLen = 8192;
    while (w.fftLen < w.pre + w.post) w.fftLen *= 2;
    return w;
}

inline std::vector<double> hammersteinSlice(const std::vector<Complex>& buf, double center, const HammersteinWindow& w,
                                            double scale, double* peakOut = nullptr) {
    std::vector<double> ir(w.fftLen, 0.0);
    const ptrdiff_t start = static_cast<ptrdiff_t>(std::llround(center)) - static_cast<ptrdiff_t>(w.pre);
    const size_t len = w.pre + w.post;
    const double taperPre = std::max(1.0, static_cast<double>(w.pre) * 0.5);
    const double taperPost = std::max(1.0, static_cast<double>(w.post) * 0.5);
    double peak = 0.0;
    for (size_t i = 0; i < len; ++i) {
        const ptrdiff_t idx = start + static_cast<ptrdiff_t>(i);
        if (idx < 0 || static_cast<size_t>(idx) >= buf.size()) continue;
        double g = 1.0;
        const double fromStart = static_cast<double>(i);
        const double fromEnd = static_cast<double>(len - 1 - i);
        if (fromStart < taperPre) g = 0.5 * (1.0 - std::cos(std::numbers::pi * fromStart / taperPre));
        else if (fromEnd < taperPost) g = 0.5 * (1.0 - std::cos(std::numbers::pi * fromEnd / taperPost));
        const double v = buf[static_cast<size_t>(idx)].real() * scale * g;
        ir[i] = v;
        peak = std::max(peak, std::abs(v));
    }
    if (peakOut) *peakOut = peak;
    return ir;
}

inline HammersteinResult measureHammerstein(Processor& proc, const HammersteinOptions& opt) {
    HammersteinResult r;
    r.sampleRate = opt.sampleRate;
    r.levelDb = opt.levelDb;
    r.maxOrder = std::clamp(opt.maxOrder, 2, kMaxHammersteinOrder);
    const int ns = opt.sweepLen > 0 ? opt.sweepLen : defaultHammersteinSweepLen(opt.sampleRate);
    r.sweepLen = ns;
    if (opt.sampleRate <= 0.0 || opt.block <= 0 || !isPowerOfTwo(ns) || ns < 4096) {
        r.error = "測定パラメーターが不正です";
        return r;
    }

    // 20 Hz 〜 20 kHz の端で窓の揺れが出ないよう、少し広い範囲を掃引する
    const double f1 = 10.0;
    const double f2 = std::min(22000.0, opt.sampleRate * 0.48);
    if (f2 <= f1 * 2.0) {
        r.error = "サンプルレートが低すぎます";
        return r;
    }
    const double T = static_cast<double>(ns) / opt.sampleRate;
    const double K = std::log(f2 / f1);
    const double L = T / K;
    const double amp = std::pow(10.0, opt.levelDb / 20.0);

    // 単位振幅のスイープと、両端のフェード (20 Hz 〜 20 kHz の外側に収める)
    std::vector<double> sweepUnit(static_cast<size_t>(ns));
    const size_t fadeIn = std::min<size_t>(4096, static_cast<size_t>(ns) / 16);
    const size_t fadeOut = std::min<size_t>(512, static_cast<size_t>(ns) / 32);
    for (int i = 0; i < ns; ++i) {
        const double ts = static_cast<double>(i) / opt.sampleRate;
        const double phase = 2.0 * std::numbers::pi * f1 * L * (std::exp(ts / L) - 1.0);
        double w = 1.0;
        if (static_cast<size_t>(i) < fadeIn) {
            w = 0.5 * (1.0 - std::cos(std::numbers::pi * static_cast<double>(i) / static_cast<double>(fadeIn)));
        } else if (static_cast<size_t>(ns - 1 - i) < fadeOut) {
            w = 0.5 * (1.0 - std::cos(std::numbers::pi * static_cast<double>(ns - 1 - i) / static_cast<double>(fadeOut)));
        }
        sweepUnit[static_cast<size_t>(i)] = w * std::sin(phase);
    }

    if (opt.cancelled && opt.cancelled()) {
        r.error = "新しい測定の依頼が来たので、途中で止めました";
        return r;
    }

    // 逆フィルター: 時間反転して振幅を +6 dB/oct (exp(t/L)) で補正したもの
    const size_t nFft = static_cast<size_t>(ns) * 2;
    std::vector<Complex> invBuf(nFft, Complex(0.0, 0.0));
    for (int i = 0; i < ns; ++i) {
        const int src = ns - 1 - i;
        const double ts = static_cast<double>(src) / opt.sampleRate;
        invBuf[static_cast<size_t>(i)] = Complex(sweepUnit[static_cast<size_t>(src)] * std::exp(ts / L), 0.0);
    }
    fft(invBuf, false);

    // 基準 (素通し) の 1 次インパルス応答から、1 kHz でちょうど 0 dB になる正規化係数を決める
    std::vector<Complex> refBuf(nFft, Complex(0.0, 0.0));
    for (int i = 0; i < ns; ++i) refBuf[static_cast<size_t>(i)] = Complex(sweepUnit[static_cast<size_t>(i)], 0.0);
    fft(refBuf, false);
    for (size_t i = 0; i < nFft; ++i) refBuf[i] *= invBuf[i];
    fft(refBuf, true);

    constexpr size_t nIr = 8192;  // 画面の横軸の分解能 (各次数の計算はそれぞれの窓の長さで行う)

    // 各次数の中心インデックス c_k = (ns - 1) - sr * L * ln(k)。窓は隣の次数との間隔の 45% まで
    std::vector<double> center(static_cast<size_t>(r.maxOrder) + 2, 0.0);
    for (int k = 1; k <= r.maxOrder + 1; ++k) {
        center[static_cast<size_t>(k)] = static_cast<double>(ns - 1) - opt.sampleRate * L * std::log(static_cast<double>(k));
    }
    std::vector<HammersteinWindow> win(static_cast<size_t>(r.maxOrder) + 1);
    for (int k = 1; k <= r.maxOrder; ++k) {
        const double leftGap = center[static_cast<size_t>(k)] - center[static_cast<size_t>(k) + 1];
        // 1 次の後ろは、線形の尾 (残響やフィルターの長い応答) を取るため、前と同じだけ取る
        const double rightGap = k == 1 ? leftGap : center[static_cast<size_t>(k) - 1] - center[static_cast<size_t>(k)];
        win[static_cast<size_t>(k)] = makeHammersteinWindow(leftGap * 0.45, rightGap * 0.45);
    }

    double normScale = 1.0;
    {
        const auto& w1 = win[1];
        const auto H = fftReal(hammersteinSlice(refBuf, center[1], w1, 1.0));
        const size_t bin1k = std::clamp<size_t>(static_cast<size_t>(std::llround(1000.0 * static_cast<double>(w1.fftLen) / opt.sampleRate)), 1, H.size() - 1);
        const double m = std::abs(H[bin1k]);
        if (m > 1e-12) normScale = 1.0 / (m * amp);
    }

    // 末尾の無音を足して、線形系の尾 (1 次の窓の後ろ側) を取る
    const size_t tail = win[1].post + 64;
    DriveResult d;
    std::string err;
    if (!driveProcessor(proc, opt.wiring, 0, static_cast<size_t>(ns) + tail, opt.block,
                        [&](size_t i) { return i < static_cast<size_t>(ns) ? amp * sweepUnit[i] : 0.0; }, d, err)) {
        r.error = err;
        return r;
    }
    r.inCh = d.inCh;
    r.outCh = d.outCh;
    r.nanCount = d.nanCount;
    auto stopNow = [&] {
        if (opt.cancelled && opt.cancelled()) {
            r.error = "新しい測定の依頼が来たので、途中で止めました";
            return true;
        }
        return false;
    };
    if (stopNow()) return r;

    r.freqAxis.resize(nIr / 2 + 1);
    for (size_t k = 0; k < r.freqAxis.size(); ++k)
        r.freqAxis[k] = opt.sampleRate * static_cast<double>(k) / static_cast<double>(nIr);

    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (int c = 0; c < d.outCh; ++c) {
        if (stopNow()) return r;
        std::vector<Complex> yBuf(nFft, Complex(0.0, 0.0));
        const size_t copyN = std::min(d.out[c].size(), nFft);
        for (size_t i = 0; i < copyN; ++i) yBuf[i] = Complex(d.out[c][i], 0.0);
        fft(yBuf, false);
        for (size_t i = 0; i < nFft; ++i) yBuf[i] *= invBuf[i];
        fft(yBuf, true);

        HammersteinChannel& hc = r.ch[c];
        for (int k = 1; k <= r.maxOrder; ++k) {
            const auto& w = win[static_cast<size_t>(k)];
            double peak = 0.0;
            const auto ir = hammersteinSlice(yBuf, center[static_cast<size_t>(k)], w, normScale, &peak);
            if (k == 1) hc.valid = peak > 1e-7;

            const auto H = fftReal(ir);
            std::vector<double> magDb(H.size());
            for (size_t m = 0; m < H.size(); ++m) magDb[m] = dbFromLinear(std::abs(H[m]));

            hc.orderDb[k].assign(r.freqAxis.size(), nan);
            for (size_t m = 1; m < r.freqAxis.size(); ++m) {
                const double fFund = r.freqAxis[m];
                const double fHarm = static_cast<double>(k) * fFund;
                if (fFund < 15.0 || fHarm >= opt.sampleRate * 0.48 || fHarm > f2 * 0.95) continue;
                hc.orderDb[k][m] = interpMagDb(magDb, opt.sampleRate, w.fftLen, fHarm);
            }
        }
    }
    r.ok = true;
    return r;
}

}  // namespace dsp_scope
