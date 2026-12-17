// 高調波の解析 (UI 非依存)。指定した周波数とレベルのサイン波を入れ、過渡を捨ててから、
// 窓をかけた FFT で出力のスペクトルを取る。基本波と 2〜10 次の倍音、THD、THD+N を L と R 別に出す。
#pragma once

#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include "drive.h"
#include "spectrum.h"

namespace dsp_scope {

constexpr int kMaxHarmonic = 10;

struct HarmonicOptions {
    double sampleRate = 48000.0;
    double freqHz = 1000.0;   // 欲しい周波数 (実際は FFT のビンにそろえる)
    double levelDb = -6.0;    // サイン波のピーク [dBFS]
    Wiring wiring = Wiring::Both;
    int block = 512;
};

struct HarmonicChannel {
    bool valid = false;  // 基本波が出ていなければ false (配線で入れていないチャンネルなど)
    double fundDb = -300.0;                        // 基本波のレベル [dBFS]
    double harmDb[kMaxHarmonic + 1]{};             // [n] = n 次の倍音の、基本波との比 [dB] (n = 2..10。出せないものは NaN)
    double harmAbsDb[kMaxHarmonic + 1]{};          // [n] = n 次の倍音のレベル [dBFS]
    double thdPercent = 0.0;
    double thdDb = -300.0;
    double thdnPercent = 0.0;
    double thdnDb = -300.0;
    std::vector<double> spectrumDb;                // 0 .. N/2 の表示用スペクトル [dBFS]
};

struct HarmonicResult {
    bool ok = false;
    std::string error;
    double sampleRate = 48000.0;
    int fftSize = 0;
    int inCh = 2;
    int outCh = 2;
    int nanCount = 0;
    int fundBin = 0;
    double freqHz = 0.0;     // 実際に使った周波数 (ビンにそろえたもの)
    double levelDb = -6.0;
    std::vector<double> freqAxis;  // 0 .. N/2
    HarmonicChannel ch[2];
};

inline int analysisFftSize(double sampleRate) { return sampleRate > 60000.0 ? 65536 : 32768; }

inline HarmonicResult measureHarmonic(Processor& proc, const HarmonicOptions& opt) {
    HarmonicResult r;
    r.sampleRate = opt.sampleRate;
    if (opt.sampleRate <= 0.0 || opt.freqHz <= 0.0 || opt.block <= 0) {
        r.error = "測定パラメーターが不正です";
        return r;
    }
    const int n = analysisFftSize(opt.sampleRate);
    r.fftSize = n;
    const int m = coherentBin(opt.freqHz, opt.sampleRate, n, 12);
    if (m + kLobeHalf >= n / 2) {
        r.error = "周波数が高すぎます";
        return r;
    }
    r.fundBin = m;
    r.freqHz = binFreq(m, opt.sampleRate, n);
    r.levelDb = opt.levelDb;
    const double amp = std::pow(10.0, opt.levelDb / 20.0);
    const double w = 2.0 * std::numbers::pi * static_cast<double>(m) / static_cast<double>(n);

    DriveResult d;
    std::string err;
    if (!driveProcessor(proc, opt.wiring, static_cast<size_t>(n) / 2, static_cast<size_t>(n), opt.block,
                        [&](size_t i) { return amp * std::sin(w * static_cast<double>(i)); }, d, err)) {
        r.error = err;
        return r;
    }
    r.inCh = d.inCh;
    r.outCh = d.outCh;
    r.nanCount = d.nanCount;
    r.freqAxis.resize(static_cast<size_t>(n) / 2 + 1);
    for (size_t k = 0; k < r.freqAxis.size(); ++k) r.freqAxis[k] = binFreq(static_cast<int>(k), opt.sampleRate, n);

    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (int c = 0; c < d.outCh; ++c) {
        HarmonicChannel& h = r.ch[c];
        const Spectrum sp = analyzeSpectrum(d.out[c]);
        h.spectrumDb = sp.ampDb;
        const double p1 = lobePower(sp, m);
        for (int k = 0; k <= kMaxHarmonic; ++k) h.harmDb[k] = h.harmAbsDb[k] = nan;
        h.fundDb = powerToAmpDb(p1);
        h.valid = p1 > 1e-18;  // 振幅が約 -177 dBFS 未満なら「基本波が出ていない」
        if (!h.valid) continue;
        double pHarm = 0.0;
        for (int k = 2; k <= kMaxHarmonic; ++k) {
            const int bin = k * m;
            if (bin + kLobeHalf >= n / 2) continue;  // ナイキストを超える倍音は出せない
            const double pk = lobePower(sp, bin);
            h.harmDb[k] = powerRatioDb(pk, p1);
            h.harmAbsDb[k] = powerToAmpDb(pk);
            pHarm += pk;
        }
        // THD+N: 基本波の主ローブと、DC の近く (窓の主ローブ) を除く全部
        double pAll = 0.0;
        for (size_t k = static_cast<size_t>(kLobeHalf); k + 1 < sp.power.size(); ++k) {
            if (std::abs(static_cast<int>(k) - m) <= kLobeHalf) continue;
            pAll += sp.power[k];
        }
        h.thdPercent = 100.0 * std::sqrt(pHarm / p1);
        h.thdDb = pHarm > 1e-30 ? 10.0 * std::log10(pHarm / p1) : -300.0;
        h.thdnPercent = 100.0 * std::sqrt(pAll / p1);
        h.thdnDb = pAll > 1e-30 ? 10.0 * std::log10(pAll / p1) : -300.0;
    }
    r.ok = true;
    return r;
}

}  // namespace dsp_scope
