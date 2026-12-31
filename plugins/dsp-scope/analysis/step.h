// 長い音量の段差 (UI 非依存)。小 → 大 → 小 と切り替えたあとの、ゲインの戻り方を時間で追う。
// dynamics.h の段差は 500 ms なので、ゆっくり戻るコンプはこちらで見る
#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include "drive.h"

namespace dsp_scope {

struct StepOptions {
    double sampleRate = 48000.0;
    double freqHz = 1000.0;
    double lowDb = -30.0;
    double highDb = -3.0;
    double highMs = 3000.0;
    double lowMs = 3000.0;
    int block = 512;
};

struct StepChannel {
    std::vector<double> attackGainDb;   // timesMs での、大きくなったあとのゲイン
    std::vector<double> releaseGainDb;  // timesMs での、小さくなったあとのゲイン
    double release63Ms = std::numeric_limits<double>::quiet_NaN();  // 戻りの 63% / 90% に届くまで
    double release90Ms = std::numeric_limits<double>::quiet_NaN();
};

struct StepResult {
    bool ok = false;
    std::string error;
    int outCh = 2;
    double windowMs = 0.0;  // 音量を測る窓。これより短い変化は見えない
    std::vector<double> timesMs;
    StepChannel ch[2];
};

inline StepResult measureStep(Processor& proc, const StepOptions& opt) {
    StepResult r;
    const double sr = opt.sampleRate;
    // 窓は 5 ms 以上で、サイン波の整数周期
    const double cycles = std::ceil(0.005 * opt.freqHz);
    const size_t win = static_cast<size_t>(std::llround(cycles * sr / opt.freqHz));
    r.windowMs = static_cast<double>(win) / sr * 1000.0;
    const size_t pre = static_cast<size_t>(0.5 * sr);
    const size_t hi = static_cast<size_t>(opt.highMs * sr / 1000.0);
    const size_t lo = static_cast<size_t>(opt.lowMs * sr / 1000.0);
    const size_t lat = static_cast<size_t>(std::max(0, proc.latency()));
    const double a0 = std::pow(10.0, opt.lowDb / 20.0), a1 = std::pow(10.0, opt.highDb / 20.0);
    const double w = 2.0 * std::numbers::pi * opt.freqHz / sr;
    if (hi < 2 * win || lo < 2 * win) {
        r.error = "段差が短すぎます";
        return r;
    }
    DriveResult d;
    if (!driveProcessor(proc, Wiring::Both, 0, pre + hi + lo + lat + win, opt.block,
                        [&](size_t i) { return (i >= pre && i < pre + hi ? a1 : a0) * std::sin(w * static_cast<double>(i)); }, d, r.error))
        return r;
    r.outCh = d.outCh;
    for (double t : {0.0, 5.0, 10.0, 20.0, 50.0, 100.0, 200.0, 300.0, 500.0, 750.0, 1000.0, 1500.0, 2000.0, 3000.0, 5000.0, 8000.0}) {
        if (t * sr / 1000.0 + static_cast<double>(win) <= static_cast<double>(std::min(hi, lo))) r.timesMs.push_back(t);
    }
    for (int c = 0; c < d.outCh; ++c) {
        std::vector<double> cum(d.out[c].size() + 1, 0.0);
        for (size_t i = 0; i < d.out[c].size(); ++i) cum[i + 1] = cum[i] + d.out[c][i] * d.out[c][i];
        const auto gain = [&](size_t at, double inDb) {
            const size_t b = at + lat;
            return dbFromLinear(std::sqrt(std::max(0.0, cum[b + win] - cum[b]) / static_cast<double>(win) * 2.0)) - inDb;
        };
        StepChannel& s = r.ch[c];
        for (const double t : r.timesMs) {
            const size_t o = static_cast<size_t>(t * sr / 1000.0);
            s.attackGainDb.push_back(gain(pre + o, opt.highDb));
            s.releaseGainDb.push_back(gain(pre + hi + o, opt.lowDb));
        }
        const double from = gain(pre + hi - win, opt.highDb);
        const double to = gain(pre + hi + lo - win, opt.lowDb);
        if (std::abs(to - from) < 0.1) continue;
        const size_t hop = std::max<size_t>(1, static_cast<size_t>(sr / 1000.0));
        for (size_t o = 0; o + win <= lo; o += hop) {
            const double done = (gain(pre + hi + o, opt.lowDb) - from) / (to - from);
            const double ms = static_cast<double>(o) / sr * 1000.0;
            if (done >= 0.632 && std::isnan(s.release63Ms)) s.release63Ms = ms;
            if (done >= 0.9) {
                s.release90Ms = ms;
                break;
            }
        }
    }
    r.ok = true;
    return r;
}

}  // namespace dsp_scope
