// 起動チェック解析 (UI 非依存)。
// 読み込み、作成 (SR × ブロック長)、ブロック長の揺れ、無音・非正規化数、大きな入力、
// リセット、遅延、チャンネル、パラメーター (ABI 2) を順に検査し、項目ごとに判定を返す。
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <numbers>
#include <string>
#include <vector>

#include "../processor.h"

namespace dsp_scope {

enum class HealthStatus { Pass, Warn, Fail, Skip };

inline const char* healthStatusKey(HealthStatus s) {
    switch (s) {
        case HealthStatus::Pass: return "pass";
        case HealthStatus::Warn: return "warn";
        case HealthStatus::Fail: return "fail";
        case HealthStatus::Skip: return "skip";
    }
    return "fail";
}

struct HealthItem {
    std::string key;
    std::string title;
    HealthStatus status = HealthStatus::Fail;
    std::string detail;
};

struct HealthResult {
    bool ok = false;
    std::string error;
    std::vector<HealthItem> items;
    int passCount = 0;
    int warnCount = 0;
    int failCount = 0;
    int skipCount = 0;
};

namespace health_detail {

inline std::string fmtDouble(const char* fmt, double v) {
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), fmt, v);
    return buf;
}

// 任意のブロック長列で入力信号を Processor に流す共通ヘルパー
inline bool runBlocks(Processor& proc, int inCh, int outCh, const std::vector<float> (&inData)[2],
                      std::vector<float> (&outData)[2], const std::vector<int>& blockSizes, std::string& err) {
    const int ch = std::max(inCh, outCh);
    const size_t total = inData[0].size();
    for (int c = 0; c < outCh; ++c) outData[c].assign(total, 0.0f);

    int maxBlk = 1;
    for (int b : blockSizes) maxBlk = std::max(maxBlk, b);

    std::vector<std::vector<float>> inBuf(static_cast<size_t>(ch), std::vector<float>(static_cast<size_t>(maxBlk), 0.0f));
    std::vector<std::vector<float>> outBuf(static_cast<size_t>(ch), std::vector<float>(static_cast<size_t>(maxBlk), 0.0f));
    std::vector<const float*> inPtrs(static_cast<size_t>(ch));
    std::vector<float*> outPtrs(static_cast<size_t>(ch));
    for (int c = 0; c < ch; ++c) {
        inPtrs[static_cast<size_t>(c)] = inBuf[static_cast<size_t>(c)].data();
        outPtrs[static_cast<size_t>(c)] = outBuf[static_cast<size_t>(c)].data();
    }

    size_t pos = 0;
    for (int blk : blockSizes) {
        if (pos >= total) break;
        const int frames = static_cast<int>(std::min<size_t>(static_cast<size_t>(blk), total - pos));
        if (frames <= 0) continue;
        for (int c = 0; c < ch; ++c) {
            std::fill(inBuf[static_cast<size_t>(c)].begin(), inBuf[static_cast<size_t>(c)].begin() + frames, 0.0f);
            std::fill(outBuf[static_cast<size_t>(c)].begin(), outBuf[static_cast<size_t>(c)].begin() + frames, 0.0f);
        }
        for (int c = 0; c < inCh; ++c) {
            std::copy_n(inData[c].data() + pos, frames, inBuf[static_cast<size_t>(c)].data());
        }
        if (!proc.process(inPtrs.data(), outPtrs.data(), frames, err)) {
            if (err.empty()) err = "process に失敗しました";
            return false;
        }
        for (int c = 0; c < outCh; ++c) {
            std::copy_n(outBuf[static_cast<size_t>(c)].data(), frames, outData[c].data() + pos);
        }
        pos += static_cast<size_t>(frames);
    }
    return true;
}

inline void makeSine(std::vector<float> (&inData)[2], int inCh, size_t n, double sr, double freqHz, float amp) {
    const double w = 2.0 * std::numbers::pi * freqHz / sr;
    for (int c = 0; c < 2; ++c) inData[c].assign(n, 0.0f);
    for (size_t i = 0; i < n; ++i) {
        const float v = amp * static_cast<float>(std::sin(w * static_cast<double>(i)));
        for (int c = 0; c < inCh; ++c) inData[c][i] = v;
    }
}

inline void countAnomalies(const std::vector<float> (&outData)[2], int outCh, int& nonFinite, int& subnormal) {
    for (int c = 0; c < outCh; ++c) {
        for (float v : outData[c]) {
            if (!std::isfinite(v)) ++nonFinite;
            else if (std::fpclassify(v) == FP_SUBNORMAL) ++subnormal;
        }
    }
}

inline std::vector<int> fixedBlocks(size_t total, int block) {
    std::vector<int> out;
    size_t done = 0;
    while (done < total) {
        const int f = static_cast<int>(std::min<size_t>(static_cast<size_t>(block), total - done));
        out.push_back(f);
        done += static_cast<size_t>(f);
    }
    return out;
}

inline HealthItem checkLoad(const Processor& proc) {
    HealthItem item{"load", "読み込み", HealthStatus::Pass, ""};
    const int abi = proc.abiVersion();
    const int opt = proc.optionalExportCount();
    if (!proc.loadSummary().empty()) {
        item.detail = proc.loadSummary();
    } else if (abi < 1 || abi > 2) {
        item.status = HealthStatus::Fail;
        item.detail = "未対応の ABI バージョン (" + std::to_string(abi) + ")";
    } else if (abi == 1) {
        item.detail = "ABI 1（必須 4 関数を確認。ABI 2 の任意関数はなし）";
    } else if (opt < 0) {
        item.detail = "ABI 2（プロセス内 Processor）";
    } else if (opt == 0) {
        item.status = HealthStatus::Warn;
        item.detail = "ABI 2 を宣言していますが任意関数が 0/7 です";
    } else {
        item.detail = "ABI 2（必須 4 関数、任意 " + std::to_string(opt) + "/7 関数を確認）";
    }
    return item;
}

inline HealthItem checkCreate(Processor& proc, int inCh, int outCh) {
    HealthItem item{"create", "作成 (SR × ブロック長)", HealthStatus::Pass, ""};
    static constexpr double kSrs[] = {44100.0, 48000.0, 88200.0, 96000.0, 192000.0};
    static constexpr int kBlks[] = {32, 64, 512, 4096};
    const int ch = std::max(inCh, outCh);
    std::vector<float> inData[2], outData[2];
    int okCount = 0;
    for (double sr : kSrs) {
        for (int blk : kBlks) {
            std::string err;
            if (!proc.prepare(sr, blk, ch, err)) {
                item.status = HealthStatus::Fail;
                item.detail = fmtDouble("%.0f", sr) + " Hz / " + std::to_string(blk) + " で作成に失敗: " + err;
                return item;
            }
            const int probeFrames = std::min(blk, 64);
            inData[0].assign(static_cast<size_t>(probeFrames), 0.0f);
            inData[1].assign(static_cast<size_t>(probeFrames), 0.0f);
            if (!runBlocks(proc, inCh, outCh, inData, outData, {probeFrames}, err)) {
                item.status = HealthStatus::Fail;
                item.detail = fmtDouble("%.0f", sr) + " Hz / " + std::to_string(blk) + " の処理で失敗: " + err;
                return item;
            }
            ++okCount;
        }
    }
    item.detail = std::to_string(okCount) + "/20 組（44.1k〜192k Hz × 32〜4096）で作成・処理に成功";
    return item;
}

inline HealthItem checkBlockJitter(Processor& proc, int inCh, int outCh) {
    HealthItem item{"block", "ブロック長の揺れ", HealthStatus::Pass, ""};
    constexpr size_t kN = 2048;
    constexpr double kSr = 48000.0;
    constexpr int kMaxBlk = 512;
    const int ch = std::max(inCh, outCh);

    std::vector<float> inData[2];
    makeSine(inData, inCh, kN, kSr, 1000.0, 0.25f);
    for (int c = 0; c < inCh; ++c) inData[c][0] += 0.5f;

    std::string err;
    std::vector<float> refOut[2], varOut[2];
    if (!proc.prepare(kSr, kMaxBlk, ch, err) || !runBlocks(proc, inCh, outCh, inData, refOut, fixedBlocks(kN, kMaxBlk), err)) {
        item.status = HealthStatus::Fail;
        item.detail = "固定ブロック長の処理で失敗: " + err;
        return item;
    }

    static constexpr int kPattern[] = {1, 7, 256, 3, 13, 128, 64, 5, 255, 17, 31, 99};
    std::vector<int> varBlocks;
    size_t pos = 0;
    for (size_t idx = 0; pos < kN; ++idx) {
        const int b = kPattern[idx % std::size(kPattern)];
        const int f = static_cast<int>(std::min<size_t>(static_cast<size_t>(b), kN - pos));
        varBlocks.push_back(f);
        pos += static_cast<size_t>(f);
    }

    if (!proc.prepare(kSr, kMaxBlk, ch, err) || !runBlocks(proc, inCh, outCh, inData, varOut, varBlocks, err)) {
        item.status = HealthStatus::Fail;
        item.detail = "不規則ブロック長の処理で失敗: " + err;
        return item;
    }

    int nf = 0, sub = 0;
    countAnomalies(refOut, outCh, nf, sub);
    countAnomalies(varOut, outCh, nf, sub);
    if (nf > 0) {
        item.status = HealthStatus::Fail;
        item.detail = "ブロック長比較で NaN / Inf を " + std::to_string(nf) + " 件検出";
        return item;
    }

    double maxDiff = 0.0;
    for (int c = 0; c < outCh; ++c) {
        for (size_t i = 0; i < kN; ++i) {
            maxDiff = std::max(maxDiff, std::abs(static_cast<double>(refOut[c][i]) - static_cast<double>(varOut[c][i])));
        }
    }
    if (maxDiff > 1e-4) {
        item.status = HealthStatus::Warn;
        item.detail = "ブロック長により出力が変化（最大差 " + fmtDouble("%.2e", maxDiff) + "）";
    } else {
        item.detail = "固定 512 と不規則（1, 7, 256 等）で出力が一致（最大差 " + fmtDouble("%.2e", maxDiff) + "）";
    }
    return item;
}

inline HealthItem checkSilence(Processor& proc, int inCh, int outCh) {
    HealthItem item{"silence", "無音と非正規化数", HealthStatus::Pass, ""};
    const int ch = std::max(inCh, outCh);
    std::string err;
    if (!proc.prepare(48000.0, 512, ch, err)) {
        item.status = HealthStatus::Fail;
        item.detail = "準備に失敗: " + err;
        return item;
    }

    // 1) 完全な無音 4096 サンプル
    std::vector<float> inZero[2], outData[2];
    inZero[0].assign(4096, 0.0f);
    inZero[1].assign(4096, 0.0f);
    if (!runBlocks(proc, inCh, outCh, inZero, outData, fixedBlocks(4096, 512), err)) {
        item.status = HealthStatus::Fail;
        item.detail = "無音の処理で失敗: " + err;
        return item;
    }
    int nonFinite = 0, subnormal = 0;
    countAnomalies(outData, outCh, nonFinite, subnormal);

    // 2) 微小信号 (-80 dBFS) 512 サンプル + 無音 16384 サンプル
    constexpr size_t kTinyN = 512;
    constexpr size_t kTailN = 16384;
    std::vector<float> inDecay[2];
    makeSine(inDecay, inCh, kTinyN + kTailN, 48000.0, 1000.0, 1e-4f);
    for (int c = 0; c < inCh; ++c) std::fill(inDecay[c].begin() + kTinyN, inDecay[c].end(), 0.0f);
    if (!runBlocks(proc, inCh, outCh, inDecay, outData, fixedBlocks(kTinyN + kTailN, 512), err)) {
        item.status = HealthStatus::Fail;
        item.detail = "減衰テストの処理で失敗: " + err;
        return item;
    }
    countAnomalies(outData, outCh, nonFinite, subnormal);

    if (nonFinite > 0) {
        item.status = HealthStatus::Fail;
        item.detail = "無音・減衰中に NaN / Inf を " + std::to_string(nonFinite) + " 件検出";
    } else if (subnormal > 0) {
        item.status = HealthStatus::Warn;
        item.detail = "微小信号後の無音で非正規化数 (denormal) を " + std::to_string(subnormal) + " 件検出";
    } else {
        item.detail = "無音および微小信号後の減衰で NaN / Inf / 非正規化数なし";
    }
    return item;
}

inline HealthItem checkHotInput(Processor& proc, int inCh, int outCh) {
    HealthItem item{"hot", "大きな入力 (+6 / +20 dBFS)", HealthStatus::Pass, ""};
    const int ch = std::max(inCh, outCh);
    std::string err;
    if (!proc.prepare(48000.0, 512, ch, err)) {
        item.status = HealthStatus::Fail;
        item.detail = "準備に失敗: " + err;
        return item;
    }

    int nonFinite = 0, sub = 0;
    const float amps[2] = {1.9952623f, 10.0f};  // +6 dBFS, +20 dBFS
    for (int k = 0; k < 2; ++k) {
        if (k > 0 && !proc.reset(err)) {
            item.status = HealthStatus::Fail;
            item.detail = "reset に失敗: " + err;
            return item;
        }
        std::vector<float> inData[2], outData[2];
        makeSine(inData, inCh, 2048, 48000.0, 1000.0, amps[k]);
        if (!runBlocks(proc, inCh, outCh, inData, outData, fixedBlocks(2048, 512), err)) {
            item.status = HealthStatus::Fail;
            item.detail = std::string(k == 0 ? "+6 dBFS" : "+20 dBFS") + " の処理で失敗: " + err;
            return item;
        }
        countAnomalies(outData, outCh, nonFinite, sub);
    }

    if (nonFinite > 0) {
        item.status = HealthStatus::Fail;
        item.detail = "過大入力で NaN / Inf を " + std::to_string(nonFinite) + " 件検出";
    } else {
        item.detail = "+6 dBFS / +20 dBFS の入力で NaN / Inf なし";
    }
    return item;
}

inline HealthItem checkReset(Processor& proc, int inCh, int outCh) {
    HealthItem item{"reset", "リセット", HealthStatus::Pass, ""};
    const int ch = std::max(inCh, outCh);
    std::string err;
    if (!proc.prepare(48000.0, 512, ch, err)) {
        item.status = HealthStatus::Fail;
        item.detail = "準備に失敗: " + err;
        return item;
    }

    constexpr size_t kN = 1024;
    std::vector<float> sigA[2], sigB[2], out1[2], out2[2], tmp[2];
    makeSine(sigA, inCh, kN, 48000.0, 1000.0, 0.5f);
    for (int c = 0; c < inCh; ++c) sigA[c][0] += 0.5f;

    makeSine(sigB, inCh, 2048, 48000.0, 120.0, 0.6f);
    for (int c = 0; c < inCh; ++c) {
        for (float& v : sigB[c]) v += 0.25f;
    }

    if (!runBlocks(proc, inCh, outCh, sigA, out1, fixedBlocks(kN, 512), err) ||
        !runBlocks(proc, inCh, outCh, sigB, tmp, fixedBlocks(2048, 512), err)) {
        item.status = HealthStatus::Fail;
        item.detail = "リセット前処理で失敗: " + err;
        return item;
    }
    if (!proc.reset(err)) {
        item.status = HealthStatus::Fail;
        item.detail = "reset に失敗: " + err;
        return item;
    }
    if (!runBlocks(proc, inCh, outCh, sigA, out2, fixedBlocks(kN, 512), err)) {
        item.status = HealthStatus::Fail;
        item.detail = "リセット後処理で失敗: " + err;
        return item;
    }

    int nf = 0, sub = 0;
    countAnomalies(out1, outCh, nf, sub);
    countAnomalies(out2, outCh, nf, sub);
    if (nf > 0) {
        item.status = HealthStatus::Fail;
        item.detail = "リセットテスト中に NaN / Inf を検出";
        return item;
    }

    double maxDiff = 0.0;
    for (int c = 0; c < outCh; ++c) {
        for (size_t i = 0; i < kN; ++i) {
            maxDiff = std::max(maxDiff, std::abs(static_cast<double>(out1[c][i]) - static_cast<double>(out2[c][i])));
        }
    }
    if (maxDiff > 1e-4) {
        item.status = HealthStatus::Fail;
        item.detail = "reset 後に出力が一致しません（最大差 " + fmtDouble("%.2e", maxDiff) + "）";
    } else if (!proc.hasResetExport()) {
        item.detail = "reset 非対応のため再生成で出力一致を確認（最大差 " + fmtDouble("%.2e", maxDiff) + "）";
    } else {
        item.detail = "reset 前後で出力が一致（最大差 " + fmtDouble("%.2e", maxDiff) + "）";
    }
    return item;
}

inline HealthItem checkLatency(Processor& proc, int inCh, int outCh) {
    HealthItem item{"latency", "遅延の申告と実測", HealthStatus::Pass, ""};
    const int ch = std::max(inCh, outCh);
    std::string err;
    if (!proc.prepare(48000.0, 512, ch, err)) {
        item.status = HealthStatus::Fail;
        item.detail = "準備に失敗: " + err;
        return item;
    }
    const int declared = proc.latency();
    if (declared < 0) {
        item.status = HealthStatus::Fail;
        item.detail = "申告された遅延が負の値です (" + std::to_string(declared) + ")";
        return item;
    }

    constexpr size_t kN = 4096;
    std::vector<float> imp[2], outData[2];
    imp[0].assign(kN, 0.0f);
    imp[1].assign(kN, 0.0f);
    for (int c = 0; c < inCh; ++c) imp[c][0] = 1.0f;

    if (!runBlocks(proc, inCh, outCh, imp, outData, fixedBlocks(kN, 512), err)) {
        item.status = HealthStatus::Fail;
        item.detail = "インパルス応答の処理で失敗: " + err;
        return item;
    }

    int nf = 0, sub = 0;
    countAnomalies(outData, outCh, nf, sub);
    if (nf > 0) {
        item.status = HealthStatus::Fail;
        item.detail = "インパルス応答に NaN / Inf を検出";
        return item;
    }

    size_t peakIdx = 0;
    double peakVal = 0.0;
    for (size_t i = 0; i < kN; ++i) {
        const double v = std::abs(static_cast<double>(outData[0][i]));
        if (v > peakVal) {
            peakVal = v;
            peakIdx = i;
        }
    }
    if (peakVal < 1e-6) {
        item.status = HealthStatus::Warn;
        item.detail = "インパルス応答に明確なピークがありません（申告: " + std::to_string(declared) + " サンプル）";
    } else if (static_cast<int>(peakIdx) != declared) {
        item.status = HealthStatus::Warn;
        item.detail = "申告値 " + std::to_string(declared) + " サンプルに対し、実測ピークは " + std::to_string(peakIdx) +
                      " サンプル目";
    } else {
        item.detail = "申告値 " + std::to_string(declared) + " サンプルとインパルス応答のピーク位置が一致";
    }
    return item;
}

inline HealthItem checkChannels(Processor& proc, int inCh, int outCh) {
    HealthItem item{"channels", "チャンネル (1ch / 2ch)", HealthStatus::Pass, ""};
    if (inCh < 1 || inCh > 2 || outCh < 1 || outCh > 2) {
        item.status = HealthStatus::Fail;
        item.detail = "チャンネル数が範囲外です (入力 " + std::to_string(inCh) + " / 出力 " + std::to_string(outCh) + ")";
        return item;
    }
    std::vector<float> inData[2], outData[2];
    inData[0].assign(64, 0.0f);
    inData[1].assign(64, 0.0f);
    for (int testCh : {1, 2}) {
        std::string err;
        if (!proc.prepare(48000.0, 512, testCh, err)) {
            item.status = HealthStatus::Fail;
            item.detail = std::to_string(testCh) + "ch での作成に失敗: " + err;
            return item;
        }
        // channels 引数を無視して申告チャンネル数分アクセスする DLL もあるため、バッファは申告分確保する
        if (!runBlocks(proc, inCh, outCh, inData, outData, {64}, err)) {
            item.status = HealthStatus::Fail;
            item.detail = std::to_string(testCh) + "ch での処理に失敗: " + err;
            return item;
        }
    }
    item.detail = "1ch / 2ch で作成・処理に成功（申告: 入力 " + std::to_string(inCh) + " / 出力 " + std::to_string(outCh) + "）";
    return item;
}

inline HealthItem checkParams(Processor& proc, int inCh, int outCh) {
    HealthItem item{"params", "パラメーター (ABI 2)", HealthStatus::Pass, ""};
    if (proc.abiVersion() < 2) {
        item.status = HealthStatus::Skip;
        item.detail = "ABI 1 のため対象外";
        return item;
    }
    const int ch = std::max(inCh, outCh);
    std::string err;
    if (!proc.prepare(48000.0, 512, ch, err)) {
        item.status = HealthStatus::Fail;
        item.detail = "準備に失敗: " + err;
        return item;
    }
    const auto params = proc.params();
    if (params.empty()) {
        item.status = HealthStatus::Skip;
        item.detail = "パラメーターが 0 件のため対象外";
        return item;
    }

    int mismatchCount = 0;
    std::vector<float> inData[2], outData[2];
    makeSine(inData, inCh, 512, 48000.0, 1000.0, 0.5f);

    for (size_t i = 0; i < params.size(); ++i) {
        const auto& p = params[i];
        if (!std::isfinite(p.minValue) || !std::isfinite(p.maxValue) || !std::isfinite(p.defaultValue) ||
            !(p.minValue <= p.defaultValue && p.defaultValue <= p.maxValue)) {
            item.status = HealthStatus::Fail;
            item.detail = "パラメーター「" + p.name + "」の min/既定/max が不正です";
            return item;
        }
        const double span = std::max(1e-9, p.maxValue - p.minValue);
        const double tol = std::max(1e-4, span * 1e-3);
        const double targets[3] = {p.minValue, p.maxValue, p.defaultValue};
        for (double v : targets) {
            if (!proc.setParam(static_cast<int>(i), v, err)) {
                item.status = HealthStatus::Fail;
                item.detail = "param_set に失敗 (" + p.id + "): " + err;
                return item;
            }
            const double got = proc.getParam(static_cast<int>(i));
            if (!std::isfinite(got)) {
                item.status = HealthStatus::Fail;
                item.detail = "param_get が NaN / Inf を返しました (" + p.id + ")";
                return item;
            }
            if (std::abs(got - v) > tol) ++mismatchCount;

            if (!runBlocks(proc, inCh, outCh, inData, outData, {512}, err)) {
                item.status = HealthStatus::Fail;
                item.detail = "パラメーター「" + p.name + "」設定後の処理で失敗: " + err;
                return item;
            }
            int nf = 0, sub = 0;
            countAnomalies(outData, outCh, nf, sub);
            if (nf > 0) {
                item.status = HealthStatus::Fail;
                item.detail = "パラメーター「" + p.name + "」= " + fmtDouble("%.3g", v) + " で NaN / Inf を検出";
                return item;
            }
        }
    }

    if (mismatchCount > 0) {
        item.status = HealthStatus::Warn;
        item.detail = "param_get が param_set と異なる値を返した項目があります (" + std::to_string(mismatchCount) + " 件)";
    } else {
        item.detail = std::to_string(params.size()) + " 個のパラメーターの min/既定/max で範囲・読み書き・NaN/Inf なしを確認";
    }
    return item;
}

}  // namespace health_detail

template <class ProgressFn>
inline HealthResult measureHealth(Processor& proc, const std::string& loadError, ProgressFn&& onProgress) {
    HealthResult r;
    constexpr int kTotal = 9;
    auto push = [&](HealthItem item) {
        switch (item.status) {
            case HealthStatus::Pass: ++r.passCount; break;
            case HealthStatus::Warn: ++r.warnCount; break;
            case HealthStatus::Fail: ++r.failCount; break;
            case HealthStatus::Skip: ++r.skipCount; break;
        }
        r.items.push_back(std::move(item));
    };

    if (!loadError.empty()) {
        onProgress(0, kTotal, "読み込み");
        push({"load", "読み込み", HealthStatus::Fail, loadError});
        static constexpr std::pair<const char*, const char*> kRest[] = {
            {"create", "作成 (SR × ブロック長)"},
            {"block", "ブロック長の揺れ"},
            {"silence", "無音と非正規化数"},
            {"hot", "大きな入力 (+6 / +20 dBFS)"},
            {"reset", "リセット"},
            {"latency", "遅延の申告と実測"},
            {"channels", "チャンネル (1ch / 2ch)"},
            {"params", "パラメーター (ABI 2)"},
        };
        for (const auto& kv : kRest) {
            push({kv.first, kv.second, HealthStatus::Skip, "読み込みに失敗したため未実施"});
        }
        onProgress(kTotal, kTotal, "");
        r.ok = true;
        return r;
    }

    const int inCh = std::clamp(proc.inputChannels(), 1, 2);
    const int outCh = std::clamp(proc.outputChannels(), 1, 2);

    onProgress(0, kTotal, "読み込み");
    push(health_detail::checkLoad(proc));

    onProgress(1, kTotal, "作成 (SR × ブロック長)");
    push(health_detail::checkCreate(proc, inCh, outCh));

    onProgress(2, kTotal, "ブロック長の揺れ");
    push(health_detail::checkBlockJitter(proc, inCh, outCh));

    onProgress(3, kTotal, "無音と非正規化数");
    push(health_detail::checkSilence(proc, inCh, outCh));

    onProgress(4, kTotal, "大きな入力 (+6 / +20 dBFS)");
    push(health_detail::checkHotInput(proc, inCh, outCh));

    onProgress(5, kTotal, "リセット");
    push(health_detail::checkReset(proc, inCh, outCh));

    onProgress(6, kTotal, "遅延の申告と実測");
    push(health_detail::checkLatency(proc, inCh, outCh));

    onProgress(7, kTotal, "チャンネル (1ch / 2ch)");
    push(health_detail::checkChannels(proc, inCh, outCh));

    onProgress(8, kTotal, "パラメーター (ABI 2)");
    push(health_detail::checkParams(proc, inCh, outCh));

    onProgress(kTotal, kTotal, "");
    r.ok = true;
    return r;
}

inline HealthResult measureHealth(Processor& proc, const std::string& loadError = {}) {
    return measureHealth(proc, loadError, [](int, int, const std::string&) {});
}

}  // namespace dsp_scope
