// 混変調歪み (IMD) の解析 (UI 非依存)。2 つのサイン波を同時に入れ、混変調の成分を L と R 別に出す。
//   SMPTE: 60 Hz + 7 kHz、振幅比 4:1。f2 の両側 f2 ± n・f1 (n = 1..4) の成分を足し、f2 に対する比 (%)
//   CCIF : 19 kHz + 20 kHz、振幅比 1:1。f2-f1、2f1-f2、2f2-f1、3f1-2f2、3f2-2f1 を足し、2 つの音の合計に対する比 (%)
// 周波数は FFT のビンにそろえる (コヒーレント)。入力のピークの合計が levelDb [dBFS] になる
#pragma once

#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include "drive.h"
#include "harmonic.h"
#include "spectrum.h"

namespace dsp_scope {

enum class ImdKind { Smpte, Ccif };

struct ImdOptions {
    ImdKind kind = ImdKind::Smpte;
    double sampleRate = 48000.0;
    double levelDb = -6.0;  // 2 つの音のピークの合計 [dBFS]
    Wiring wiring = Wiring::Both;
    int block = 512;
};

struct ImdComponent {
    std::string label;
    int bin = 0;
    double freqHz = 0.0;
    double db = -300.0;  // 成分のレベル [dBFS]
    bool valid = false;  // ナイキストを超えるなど、出せないものは false
};

struct ImdChannel {
    bool valid = false;
    double toneDb[2]{};    // 2 つの音のレベル [dBFS]
    std::vector<ImdComponent> components;
    double imdPercent = 0.0;
    double imdDb = -300.0;
    std::vector<double> spectrumDb;
};

struct ImdResult {
    bool ok = false;
    std::string error;
    ImdKind kind = ImdKind::Smpte;
    double sampleRate = 48000.0;
    int fftSize = 0;
    int inCh = 2;
    int outCh = 2;
    int nanCount = 0;
    double toneHz[2]{};
    int toneBin[2]{};
    double levelDb = -6.0;
    std::vector<double> freqAxis;
    ImdChannel ch[2];
};

inline const char* imdKindName(ImdKind k) { return k == ImdKind::Smpte ? "SMPTE" : "CCIF"; }

inline ImdResult measureImd(Processor& proc, const ImdOptions& opt) {
    ImdResult r;
    r.kind = opt.kind;
    r.sampleRate = opt.sampleRate;
    if (opt.sampleRate <= 0.0 || opt.block <= 0) {
        r.error = "測定パラメーターが不正です";
        return r;
    }
    const int n = analysisFftSize(opt.sampleRate);
    r.fftSize = n;
    const bool smpte = opt.kind == ImdKind::Smpte;
    const double want1 = smpte ? 60.0 : 19000.0;
    const double want2 = smpte ? 7000.0 : 20000.0;
    const int m1 = coherentBin(want1, opt.sampleRate, n, 12);
    const int m2 = coherentBin(want2, opt.sampleRate, n, 12);
    if (m2 + kLobeHalf >= n / 2) {
        r.error = "サンプルレートが低すぎます";
        return r;
    }
    r.toneBin[0] = m1;
    r.toneBin[1] = m2;
    r.toneHz[0] = binFreq(m1, opt.sampleRate, n);
    r.toneHz[1] = binFreq(m2, opt.sampleRate, n);
    r.levelDb = opt.levelDb;
    const double total = std::pow(10.0, opt.levelDb / 20.0);
    const double a1 = smpte ? total * 0.8 : total * 0.5;
    const double a2 = smpte ? total * 0.2 : total * 0.5;
    const double w1 = 2.0 * std::numbers::pi * static_cast<double>(m1) / static_cast<double>(n);
    const double w2 = 2.0 * std::numbers::pi * static_cast<double>(m2) / static_cast<double>(n);

    // 成分の表 (どの成分を数えるか)
    struct Spec {
        const char* label;
        int bin;
    };
    std::vector<Spec> specs;
    if (smpte) {
        static const char* const minus[5] = {"", "f2-f1", "f2-2f1", "f2-3f1", "f2-4f1"};
        static const char* const plus[5] = {"", "f2+f1", "f2+2f1", "f2+3f1", "f2+4f1"};
        for (int j = 1; j <= 4; ++j) {
            specs.push_back({minus[j], m2 - j * m1});
            specs.push_back({plus[j], m2 + j * m1});
        }
    } else {
        specs = {{"f2-f1", m2 - m1}, {"2f1-f2", 2 * m1 - m2}, {"2f2-f1", 2 * m2 - m1}, {"3f1-2f2", 3 * m1 - 2 * m2}, {"3f2-2f1", 3 * m2 - 2 * m1}};
    }

    DriveResult d;
    std::string err;
    if (!driveProcessor(proc, opt.wiring, static_cast<size_t>(n) / 2, static_cast<size_t>(n), opt.block,
                        [&](size_t i) {
                            const double t = static_cast<double>(i);
                            return a1 * std::sin(w1 * t) + a2 * std::sin(w2 * t);
                        },
                        d, err)) {
        r.error = err;
        return r;
    }
    r.inCh = d.inCh;
    r.outCh = d.outCh;
    r.nanCount = d.nanCount;
    r.freqAxis.resize(static_cast<size_t>(n) / 2 + 1);
    for (size_t k = 0; k < r.freqAxis.size(); ++k) r.freqAxis[k] = binFreq(static_cast<int>(k), opt.sampleRate, n);

    for (int c = 0; c < d.outCh; ++c) {
        ImdChannel& h = r.ch[c];
        const Spectrum sp = analyzeSpectrum(d.out[c]);
        h.spectrumDb = sp.ampDb;
        const double p1 = lobePower(sp, m1);
        const double p2 = lobePower(sp, m2);
        h.toneDb[0] = powerToAmpDb(p1);
        h.toneDb[1] = powerToAmpDb(p2);
        const double ref = smpte ? p2 : p1 + p2;
        h.valid = ref > 1e-18;
        double pSum = 0.0;
        for (const auto& s : specs) {
            ImdComponent comp;
            comp.label = s.label;
            comp.bin = s.bin;
            comp.freqHz = binFreq(s.bin, opt.sampleRate, n);
            comp.valid = s.bin >= 12 && s.bin + kLobeHalf < n / 2;
            if (comp.valid) {
                const double pk = lobePower(sp, s.bin);
                comp.db = powerToAmpDb(pk);
                pSum += pk;
            }
            h.components.push_back(comp);
        }
        if (!h.valid) continue;
        h.imdPercent = 100.0 * std::sqrt(pSum / ref);
        h.imdDb = pSum > 1e-30 ? 10.0 * std::log10(pSum / ref) : -300.0;
    }
    r.ok = true;
    return r;
}

}  // namespace dsp_scope
