// 信号を処理に流して、入力と出力を記録する共通の部品 (UI 非依存)。
// 高調波、IMD、オシロスコープが使う。モノラル入力の信号を、配線 (Wiring) に従って L と R に振り分ける。
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "../processor.h"
#include "linear.h"

namespace dsp_scope {

struct DriveResult {
    int inCh = 2;
    int outCh = 2;
    int nanCount = 0;
    std::vector<double> in[2];   // 実際に入れた信号 (配線を通したあと)
    std::vector<double> out[2];  // 出力 (NaN / Inf は 0 にして数える)
};

// 信号 gen(i) (i = 0 .. skip+keep-1) を流し、先頭 skip サンプルは捨てて、続く keep サンプルを記録する。
// proc は prepare 済み (パラメーターも設定済み) であること。最初に reset する
template <class Gen>
bool driveProcessor(Processor& proc, Wiring wiring, size_t skip, size_t keep, int block, Gen gen, DriveResult& r,
                    std::string& err) {
    const int inCh = std::clamp(proc.inputChannels(), 1, 2);
    const int outCh = std::clamp(proc.outputChannels(), 1, 2);
    const int ch = std::max(inCh, outCh);
    r = DriveResult{};
    r.inCh = inCh;
    r.outCh = outCh;
    for (int c = 0; c < inCh; ++c) r.in[c].reserve(keep);
    for (int c = 0; c < outCh; ++c) r.out[c].reserve(keep);

    WiringWeights w = wiringWeights(wiring);
    if (inCh < 2) w = {1.0, 0.0};
    const double weight[2] = {inCh < 2 ? 1.0 : w.l, w.r};

    const size_t blk = static_cast<size_t>(std::max(1, block));
    std::vector<std::vector<float>> inBuf(static_cast<size_t>(ch), std::vector<float>(blk, 0.0f));
    std::vector<std::vector<float>> outBuf(static_cast<size_t>(ch), std::vector<float>(blk, 0.0f));
    std::vector<const float*> inPtrs(static_cast<size_t>(ch));
    std::vector<float*> outPtrs(static_cast<size_t>(ch));
    for (size_t c = 0; c < static_cast<size_t>(ch); ++c) {
        inPtrs[c] = inBuf[c].data();
        outPtrs[c] = outBuf[c].data();
    }

    if (!proc.reset(err)) {
        if (err.empty()) err = "reset に失敗しました";
        return false;
    }
    const size_t total = skip + keep;
    size_t done = 0;
    while (done < total) {
        const size_t frames = std::min(blk, total - done);
        for (size_t c = 0; c < static_cast<size_t>(ch); ++c) {
            std::fill(inBuf[c].begin(), inBuf[c].end(), 0.0f);
            std::fill(outBuf[c].begin(), outBuf[c].end(), 0.0f);
        }
        for (size_t i = 0; i < frames; ++i) {
            const double x = gen(done + i);
            for (int c = 0; c < inCh; ++c) inBuf[static_cast<size_t>(c)][i] = static_cast<float>(weight[c] * x);
        }
        if (!proc.process(inPtrs.data(), outPtrs.data(), static_cast<int>(frames), err)) {
            if (err.empty()) err = "process に失敗しました";
            return false;
        }
        for (size_t i = 0; i < frames; ++i) {
            if (done + i < skip) continue;
            for (int c = 0; c < inCh; ++c) r.in[c].push_back(static_cast<double>(inBuf[static_cast<size_t>(c)][i]));
            for (int c = 0; c < outCh; ++c) {
                const float v = outBuf[static_cast<size_t>(c)][i];
                if (std::isfinite(v)) {
                    r.out[c].push_back(static_cast<double>(v));
                } else {
                    r.out[c].push_back(0.0);
                    ++r.nanCount;
                }
            }
        }
        done += frames;
    }
    return true;
}

inline double dbFromLinear(double lin, double floorDb = -240.0) {
    if (!(lin > 0.0)) return floorDb;
    return std::max(floorDb, 20.0 * std::log10(lin));
}

}  // namespace dsp_scope
