// ダイナミクス解析 (UI 非依存)。
// 1) 静特性: 1 kHz サイン波を -60 〜 0 dBFS (1 dB 刻み) で入れ、定常での出力 RMS レベル [dBFS] を測る。
// 2) 時間の応答: -30 dBFS → 0 dBFS → -30 dBFS のステップを入れ、短い窓 (5 ms、1 ms 刻み) の出力包絡と、
//    アタック / リリース時間 (変化のピーク/谷から目標定常値の 90% に届くまでの時間 [ms]) を推定する。
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include "drive.h"

namespace dsp_scope {

struct DynamicsOptions {
    double sampleRate = 48000.0;
    double freqHz = 1000.0;
    double minLevelDb = -60.0;
    double maxLevelDb = 0.0;
    double stepDb = 1.0;
    double lowLevelDb = -30.0;
    double highLevelDb = 0.0;
    double settleMs = 200.0;  // 静特性で、1 段ごとに落ち着くのを待つ時間
    Wiring wiring = Wiring::Both;
    int block = 512;
};

struct DynamicsChannel {
    bool valid = false;
    std::vector<double> staticOutDb;  // staticInDb と同じ長さ
    double slopeHigh = std::numeric_limits<double>::quiet_NaN();  // -10 〜 0 dBFS 付近の傾き (コンプなら 1/比 に近い)
    std::vector<double> envOutDb;     // envTimeMs と同じ長さ
    double attackMs = std::numeric_limits<double>::quiet_NaN();   // ピークから 90% 減衰するまでの時間 [ms]
    double releaseMs = std::numeric_limits<double>::quiet_NaN();  // 谷から 90% 回復するまでの時間 [ms]
};

struct DynamicsResult {
    bool ok = false;
    std::string error;
    double sampleRate = 48000.0;
    int inCh = 2;
    int outCh = 2;
    int nanCount = 0;
    std::vector<double> staticInDb;
    std::vector<double> envTimeMs;
    std::vector<double> envInDb;
    double stepUpMs = 50.0;
    double stepDownMs = 550.0;
    DynamicsChannel ch[2];
};

inline double linearRegressionSlope(const std::vector<double>& x, const std::vector<double>& y, double xMin) {
    double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
    int cnt = 0;
    for (size_t i = 0; i < x.size() && i < y.size(); ++i) {
        if (x[i] < xMin || !std::isfinite(y[i]) || y[i] <= -140.0) continue;
        sx += x[i];
        sy += y[i];
        sxx += x[i] * x[i];
        sxy += x[i] * y[i];
        ++cnt;
    }
    if (cnt < 2) return std::numeric_limits<double>::quiet_NaN();
    const double den = cnt * sxx - sx * sx;
    if (std::abs(den) < 1e-12) return std::numeric_limits<double>::quiet_NaN();
    return (cnt * sxy - sx * sy) / den;
}

inline DynamicsResult measureDynamics(Processor& proc, const DynamicsOptions& opt = {}) {
    DynamicsResult r;
    r.sampleRate = opt.sampleRate;
    if (opt.sampleRate <= 0.0 || opt.freqHz <= 0.0 || opt.stepDb <= 0.0 || opt.maxLevelDb < opt.minLevelDb || opt.block <= 0) {
        r.error = "測定パラメーターが不正です";
        return r;
    }

    const double w = 2.0 * std::numbers::pi * opt.freqHz / opt.sampleRate;
    const double nan = std::numeric_limits<double>::quiet_NaN();

    // ---- 1. 静特性 ----
    for (double db = opt.minLevelDb; db <= opt.maxLevelDb + 1e-9; db += opt.stepDb) r.staticInDb.push_back(db);
    const size_t nSteps = r.staticInDb.size();
    const size_t settleN = static_cast<size_t>(std::max<long long>(1, std::llround(opt.settleMs / 1000.0 * opt.sampleRate)));
    const size_t measN = static_cast<size_t>(std::max<long long>(1, std::llround(0.05 * opt.sampleRate)));
    const size_t stepN = settleN + measN;
    std::vector<double> stepAmp(nSteps);
    for (size_t s = 0; s < nSteps; ++s) stepAmp[s] = std::pow(10.0, r.staticInDb[s] / 20.0);

    DriveResult dStat;
    std::string err;
    if (!driveProcessor(proc, opt.wiring, 0, nSteps * stepN, opt.block,
                        [&](size_t i) {
                            const size_t s = std::min(nSteps - 1, i / stepN);
                            return stepAmp[s] * std::sin(w * static_cast<double>(i));
                        },
                        dStat, err)) {
        r.error = err;
        return r;
    }
    r.inCh = dStat.inCh;
    r.outCh = dStat.outCh;
    r.nanCount = dStat.nanCount;

    for (int c = 0; c < dStat.outCh; ++c) {
        DynamicsChannel& dc = r.ch[c];
        dc.staticOutDb.resize(nSteps, -240.0);
        double maxOut = -240.0;
        for (size_t s = 0; s < nSteps; ++s) {
            const size_t b = s * stepN + settleN;
            double sum2 = 0.0;
            for (size_t k = 0; k < measN; ++k) {
                const double v = dStat.out[c][b + k];
                sum2 += v * v;
            }
            const double rms = std::sqrt(sum2 / static_cast<double>(measN));
            const double db = dbFromLinear(rms * std::numbers::sqrt2);
            dc.staticOutDb[s] = db;
            maxOut = std::max(maxOut, db);
        }
        dc.valid = maxOut > -140.0;
        if (dc.valid) dc.slopeHigh = linearRegressionSlope(r.staticInDb, dc.staticOutDb, -10.0);
    }

    // ---- 2. 時間の応答 ----
    const size_t preSkipN = static_cast<size_t>(std::llround(0.20 * opt.sampleRate));
    const size_t preKeepN = static_cast<size_t>(std::llround(0.05 * opt.sampleRate));
    const size_t highN = static_cast<size_t>(std::llround(0.50 * opt.sampleRate));
    const size_t lowN = static_cast<size_t>(std::llround(0.80 * opt.sampleRate));
    const size_t keepN = preKeepN + highN + lowN;
    const size_t upAt = preSkipN + preKeepN;
    const size_t downAt = upAt + highN;
    const double lowAmp = std::pow(10.0, opt.lowLevelDb / 20.0);
    const double highAmp = std::pow(10.0, opt.highLevelDb / 20.0);

    r.stepUpMs = static_cast<double>(preKeepN) / opt.sampleRate * 1000.0;
    r.stepDownMs = static_cast<double>(preKeepN + highN) / opt.sampleRate * 1000.0;

    DriveResult dTime;
    if (!driveProcessor(proc, opt.wiring, preSkipN, keepN, opt.block,
                        [&](size_t i) {
                            const double a = (i >= upAt && i < downAt) ? highAmp : lowAmp;
                            return a * std::sin(w * static_cast<double>(i));
                        },
                        dTime, err)) {
        r.error = err;
        return r;
    }
    r.nanCount += dTime.nanCount;

    const size_t winN = static_cast<size_t>(std::max<long long>(1, std::llround(0.005 * opt.sampleRate)));
    const size_t hopN = static_cast<size_t>(std::max<long long>(1, std::llround(0.001 * opt.sampleRate)));

    auto makeEnv = [&](const std::vector<double>& sig, std::vector<double>& outDb, bool fillTime) {
        outDb.clear();
        for (size_t pos = 0; pos + winN <= sig.size(); pos += hopN) {
            if (fillTime) r.envTimeMs.push_back((static_cast<double>(pos) + 0.5 * static_cast<double>(winN)) / opt.sampleRate * 1000.0);
            double sum2 = 0.0;
            for (size_t k = 0; k < winN; ++k) {
                const double v = sig[pos + k];
                sum2 += v * v;
            }
            const double rms = std::sqrt(sum2 / static_cast<double>(winN));
            outDb.push_back(dbFromLinear(rms * std::numbers::sqrt2));
        }
    };

    // 入力の包絡は、配線が L だけ/R だけのときも基準として見えるよう、使っている入力チャンネルから取る
    const int refIn = (dTime.inCh >= 2 && opt.wiring == Wiring::RightOnly) ? 1 : 0;
    makeEnv(dTime.in[refIn], r.envInDb, true);

    auto meanRange = [&](const std::vector<double>& env, double t0, double t1) {
        double s = 0.0;
        int cnt = 0;
        for (size_t i = 0; i < r.envTimeMs.size(); ++i) {
            if (r.envTimeMs[i] >= t0 && r.envTimeMs[i] <= t1) {
                s += env[i];
                ++cnt;
            }
        }
        return cnt > 0 ? s / cnt : nan;
    };

    const double totalMs = r.envTimeMs.empty() ? 0.0 : r.envTimeMs.back();
    for (int c = 0; c < dTime.outCh; ++c) {
        DynamicsChannel& dc = r.ch[c];
        makeEnv(dTime.out[c], dc.envOutDb, false);
        if (!dc.valid || r.envTimeMs.empty()) continue;

        // アタック: stepUpMs 以降のピークから、定常高レベル (stepDownMs 手前) との差の 90% 下がるまで
        size_t iPeak = 0;
        double peakDb = -1e300;
        for (size_t i = 0; i < r.envTimeMs.size(); ++i) {
            if (r.envTimeMs[i] < r.stepUpMs || r.envTimeMs[i] > r.stepUpMs + 60.0) continue;
            if (dc.envOutDb[i] > peakDb) {
                peakDb = dc.envOutDb[i];
                iPeak = i;
            }
        }
        const double highSteady = meanRange(dc.envOutDb, r.stepDownMs - 60.0, r.stepDownMs - 10.0);
        if (std::isfinite(highSteady) && peakDb - highSteady >= 1.0) {
            const double target = peakDb - 0.9 * (peakDb - highSteady);
            for (size_t i = iPeak + 1; i < r.envTimeMs.size() && r.envTimeMs[i] < r.stepDownMs; ++i) {
                if (dc.envOutDb[i] <= target) {
                    const double prev = dc.envOutDb[i - 1];
                    const double frac = (prev - dc.envOutDb[i]) > 1e-12 ? (prev - target) / (prev - dc.envOutDb[i]) : 0.0;
                    const double tCross = r.envTimeMs[i - 1] + std::clamp(frac, 0.0, 1.0) * (r.envTimeMs[i] - r.envTimeMs[i - 1]);
                    dc.attackMs = std::max(0.0, tCross - r.envTimeMs[iPeak]);
                    break;
                }
            }
        }

        // リリース: stepDownMs 以降の谷から、定常低レベル (末尾) との差の 90% 上がるまで
        size_t iDip = 0;
        double dipDb = 1e300;
        for (size_t i = 0; i < r.envTimeMs.size(); ++i) {
            if (r.envTimeMs[i] < r.stepDownMs || r.envTimeMs[i] > r.stepDownMs + 60.0) continue;
            if (dc.envOutDb[i] < dipDb) {
                dipDb = dc.envOutDb[i];
                iDip = i;
            }
        }
        const double lowSteady = meanRange(dc.envOutDb, totalMs - 60.0, totalMs - 10.0);
        if (std::isfinite(lowSteady) && lowSteady - dipDb >= 1.0) {
            const double target = dipDb + 0.9 * (lowSteady - dipDb);
            for (size_t i = iDip + 1; i < r.envTimeMs.size(); ++i) {
                if (dc.envOutDb[i] >= target) {
                    const double prev = dc.envOutDb[i - 1];
                    const double frac = (dc.envOutDb[i] - prev) > 1e-12 ? (target - prev) / (dc.envOutDb[i] - prev) : 0.0;
                    const double tCross = r.envTimeMs[i - 1] + std::clamp(frac, 0.0, 1.0) * (r.envTimeMs[i] - r.envTimeMs[i - 1]);
                    dc.releaseMs = std::max(0.0, tCross - r.envTimeMs[iDip]);
                    break;
                }
            }
        }
    }

    r.ok = true;
    return r;
}

}  // namespace dsp_scope
