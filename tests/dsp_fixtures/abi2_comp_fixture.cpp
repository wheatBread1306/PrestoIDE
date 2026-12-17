// テスト用の DLL (ABI 2、ステレオの簡単なコンプレッサー)。
// パラメーター: threshold [dB]、ratio、attack [ms]、release [ms]、makeup [dB]。
// アタック/リリースは 90% 到達時間 (τ = ms / ln(10)) として動く。
#include <algorithm>
#include <cmath>

#include "presto_dsp.h"

namespace {

class CompFixture {
public:
    static constexpr presto::dsp::Param kParams[] = {
        {"threshold", "しきい値", "dB", -60.0, 0.0, -20.0},
        {"ratio", "レシオ", "", 1.0, 20.0, 4.0},
        {"attack", "アタック", "ms", 1.0, 200.0, 20.0},
        {"release", "リリース", "ms", 5.0, 1000.0, 100.0},
        {"makeup", "メイクアップ", "dB", -12.0, 24.0, 0.0},
    };
    enum { kThreshold, kRatio, kAttack, kRelease, kMakeup, kCount };

    CompFixture(double sr, int, int) : sr_(sr > 0.0 ? sr : 48000.0) {
        for (int i = 0; i < kCount; ++i) val_[i] = kParams[i].defaultValue;
        rmsCoef_ = std::exp(-1.0 / (0.002 * sr_));
    }

    void setParam(int index, double value) { val_[index] = value; }
    double getParam(int index) const { return val_[index]; }
    void reset() {
        env2_ = 0.0;
        grDb_ = 0.0;
    }

    void process(const float* const* in, float* const* out, int frames) {
        const double ln10 = 2.302585092994046;
        const double atkTau = std::max(0.0005, (val_[kAttack] * 0.001) / ln10);
        const double relTau = std::max(0.001, (val_[kRelease] * 0.001) / ln10);
        const double aAtk = std::exp(-1.0 / (atkTau * sr_));
        const double aRel = std::exp(-1.0 / (relTau * sr_));
        const double thr = val_[kThreshold];
        const double ratio = std::max(1.0, val_[kRatio]);
        const double makeup = val_[kMakeup];

        for (int i = 0; i < frames; ++i) {
            const double l = in[0][i];
            const double r = in[1] ? in[1][i] : l;
            const double x2 = 0.5 * (l * l + r * r);
            env2_ = rmsCoef_ * env2_ + (1.0 - rmsCoef_) * x2;
            const double peak = std::sqrt(2.0 * std::max(env2_, 1e-18));
            const double inDb = 20.0 * std::log10(peak);
            const double targetGr = std::max(0.0, (inDb - thr) * (1.0 - 1.0 / ratio));
            const double c = targetGr > grDb_ ? aAtk : aRel;
            grDb_ = c * grDb_ + (1.0 - c) * targetGr;
            const float g = static_cast<float>(std::pow(10.0, (makeup - grDb_) / 20.0));
            out[0][i] = static_cast<float>(l) * g;
            if (out[1]) out[1][i] = static_cast<float>(r) * g;
        }
    }

private:
    double sr_ = 48000.0;
    double val_[kCount]{};
    double rmsCoef_ = 0.0;
    double env2_ = 0.0;
    double grDb_ = 0.0;
};

}  // namespace

PRESTO_DSP_EXPORT(CompFixture)
