// 帯域間の連動 (UI 非依存)。小さい探り音の音量が、別の周波数の大きい音でどれだけ変わるかを測る
#pragma once

#include <cmath>
#include <cstdlib>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include "drive.h"
#include "harmonic.h"
#include "spectrum.h"

namespace dsp_scope {

struct CouplingOptions {
    double sampleRate = 48000.0;
    double loudHz = 60.0;
    double loudDb = -6.0;
    double probeDb = -40.0;
    std::vector<double> probeHz{45, 90, 180, 350, 700, 1400, 2800, 5600, 11200};
    int block = 512;
};

struct CouplingRow {
    double probeHz = 0.0;
    double changeDb[2]{};  // 大きい音があるときの、探り音の音量の変化
};

struct CouplingResult {
    bool ok = false;
    std::string error;
    int outCh = 2;
    double loudHz = 0.0;
    std::vector<CouplingRow> rows;
};

inline CouplingResult measureCoupling(Processor& proc, const CouplingOptions& opt) {
    CouplingResult r;
    const int n = analysisFftSize(opt.sampleRate);
    const int loud = coherentBin(opt.loudHz, opt.sampleRate, n, 12);
    r.loudHz = binFreq(loud, opt.sampleRate, n);
    const double loudAmp = std::pow(10.0, opt.loudDb / 20.0);
    const double probeAmp = std::pow(10.0, opt.probeDb / 20.0);
    const double k = 2.0 * std::numbers::pi / static_cast<double>(n);
    constexpr int kGap = 2 * kLobeHalf + 1;
    for (const double f : opt.probeHz) {
        int m = coherentBin(f, opt.sampleRate, n, 12);
        // 大きい音の倍音と重ならないところまでずらす
        for (int tries = 0; tries < 64; ++tries) {
            const int off = m % loud;
            if (std::min(off, loud - off) >= kGap || loud < 2 * kGap) break;
            ++m;
        }
        if (m + kLobeHalf >= n / 2 || std::abs(m - loud) < kGap) continue;
        CouplingRow row;
        row.probeHz = binFreq(m, opt.sampleRate, n);
        double level[2][2]{};
        for (int on = 0; on < 2; ++on) {
            DriveResult d;
            if (!driveProcessor(proc, Wiring::Both, static_cast<size_t>(opt.sampleRate), static_cast<size_t>(n), opt.block,
                                [&](size_t i) {
                                    const double t = k * static_cast<double>(i % static_cast<size_t>(n));
                                    return probeAmp * std::sin(m * t) + (on ? loudAmp * std::sin(loud * t) : 0.0);
                                },
                                d, r.error))
                return r;
            r.outCh = d.outCh;
            for (int c = 0; c < d.outCh; ++c) level[on][c] = powerToAmpDb(lobePower(analyzeSpectrum(d.out[c]), m));
        }
        for (int c = 0; c < r.outCh; ++c) row.changeDb[c] = level[1][c] - level[0][c];
        r.rows.push_back(row);
    }
    r.ok = true;
    return r;
}

}  // namespace dsp_scope
