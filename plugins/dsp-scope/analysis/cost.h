// 処理時間 (UI 非依存)。ブロック長ごとに、実時間の何 % を使うかを測る。
// ホストによっては長さの揃わない細切れのブロックが来るので、その場合も測る
#pragma once

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "../processor.h"
#include "signal.h"

namespace dsp_scope {

struct CostOptions {
    double sampleRate = 48000.0;
    double seconds = 2.0;  // 1 回に流す長さ
    int repeats = 3;       // 平均の負荷は、最も軽かった回を採る (ほかのプログラムの影響を減らす)
    double levelDb = -12.0;
};

struct CostRow {
    int maxBlock = 0;       // prepare に伝えた最大の長さ
    bool variable = false;  // true なら 1 〜 maxBlock のばらばらの長さ
    double loadPercent = 0.0;  // 処理時間の合計 / 音の長さ
    double p99Percent = 0.0;   // ブロックごとの (処理時間 / そのブロックの長さ) の 99 パーセンタイル
    double usPerCall = 0.0;    // 1 回の呼び出しの平均 [µs]
};

struct CostResult {
    bool ok = false;
    std::string error;
    std::vector<CostRow> rows;
};

// prepare をやり直しながら測る。終わったあと、呼び出し側で prepare し直すこと
inline CostResult measureCost(Processor& proc, const CostOptions& opt, const std::vector<std::pair<int, bool>>& cases) {
    CostResult r;
    LARGE_INTEGER hz{};
    QueryPerformanceFrequency(&hz);
    const int ch = std::max({proc.inputChannels(), proc.outputChannels(), 1});
    const int total = static_cast<int>(opt.seconds * opt.sampleRate);
    const std::vector<float> noise = makeNoise(total, 12345u, std::pow(10.0, opt.levelDb / 20.0));
    for (const auto& [maxBlock, variable] : cases) {
        if (!proc.prepare(opt.sampleRate, maxBlock, ch, r.error)) return r;
        std::vector<int> lengths;
        uint32_t seed = 1;
        for (int left = total; left > 0;) {
            int n = maxBlock;
            if (variable) {
                seed = seed * 1664525u + 1013904223u;
                n = 1 + static_cast<int>((seed >> 8) % static_cast<uint32_t>(maxBlock));
            }
            n = std::min(n, left);
            lengths.push_back(n);
            left -= n;
        }
        std::vector<std::vector<float>> out(static_cast<size_t>(ch), std::vector<float>(static_cast<size_t>(maxBlock)));
        std::vector<const float*> inP(static_cast<size_t>(ch));
        std::vector<float*> outP(static_cast<size_t>(ch));
        CostRow row;
        row.maxBlock = maxBlock;
        row.variable = variable;
        for (int rep = 0; rep < opt.repeats; ++rep) {
            if (!proc.reset(r.error)) return r;
            std::vector<double> ratio;
            double sum = 0.0;
            int pos = 0;
            for (const int n : lengths) {
                for (size_t c = 0; c < static_cast<size_t>(ch); ++c) {
                    inP[c] = noise.data() + pos;
                    outP[c] = out[c].data();
                }
                LARGE_INTEGER a{}, b{};
                QueryPerformanceCounter(&a);
                const bool ok = proc.process(inP.data(), outP.data(), n, r.error);
                QueryPerformanceCounter(&b);
                if (!ok) return r;
                const double sec = static_cast<double>(b.QuadPart - a.QuadPart) / static_cast<double>(hz.QuadPart);
                sum += sec;
                ratio.push_back(sec / (n / opt.sampleRate) * 100.0);
                pos += n;
            }
            const double load = sum / (total / opt.sampleRate) * 100.0;
            if (rep > 0 && load >= row.loadPercent) continue;
            const size_t k = std::min(ratio.size() - 1, ratio.size() * 99 / 100);
            std::nth_element(ratio.begin(), ratio.begin() + static_cast<std::ptrdiff_t>(k), ratio.end());
            row.loadPercent = load;
            row.p99Percent = ratio[k];
            row.usPerCall = sum / static_cast<double>(lengths.size()) * 1e6;
        }
        r.rows.push_back(row);
    }
    r.ok = true;
    return r;
}

}  // namespace dsp_scope
