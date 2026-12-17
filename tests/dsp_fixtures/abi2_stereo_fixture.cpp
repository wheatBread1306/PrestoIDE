// テスト用の DLL (ABI 2、ステレオ)。PRESTO_DSP_EXPORT で作る
//   yL = g * (xL + x * xR)
//   yR = g * delay_d(xR + x * xL)     (R 側だけ d サンプル遅れる)
// パラメーター: gain [dB]、xfeed [%]、delayR [サンプル]。遅延の申告は 3、reset はメモリを消す
#include <algorithm>
#include <cmath>
#include <vector>

#include "presto_dsp.h"

namespace {

class StereoFixture {
public:
    static constexpr presto::dsp::Param kParams[] = {
        {"gain", "ゲイン", "dB", -24.0, 24.0, 0.0},
        {"xfeed", "クロスフィード", "%", 0.0, 100.0, 0.0},
        {"delayR", "R の遅れ", "サンプル", 0.0, 64.0, 0.0},
    };

    StereoFixture(double, int, int) : line_(kMaxDelay + 1, 0.0f) {}

    void setParam(int index, double value) { value_[index] = value; }
    double getParam(int index) const { return value_[index]; }
    void reset() {
        std::fill(line_.begin(), line_.end(), 0.0f);
        pos_ = 0;
    }
    int latency() const { return 3; }

    void process(const float* const* in, float* const* out, int frames) {
        const float g = static_cast<float>(std::pow(10.0, value_[0] / 20.0));
        const float x = static_cast<float>(value_[1] / 100.0);
        const int d = static_cast<int>(value_[2]);
        for (int i = 0; i < frames; ++i) {
            const float l = in[0][i];
            const float r = in[1][i];
            out[0][i] = g * (l + x * r);
            line_[static_cast<size_t>(pos_)] = r + x * l;
            const int rd = (pos_ - d + kMaxDelay + 1) % (kMaxDelay + 1);
            out[1][i] = g * line_[static_cast<size_t>(rd)];
            pos_ = (pos_ + 1) % (kMaxDelay + 1);
        }
    }

private:
    static constexpr int kMaxDelay = 64;
    double value_[3] = {0.0, 0.0, 0.0};
    std::vector<float> line_;
    int pos_ = 0;
};

}  // namespace

PRESTO_DSP_EXPORT(StereoFixture)
