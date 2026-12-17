// テスト用の DLL (ABI 2、モノラル専用)。kInChannels = kOutChannels = 1。ゲインだけ
#include <cmath>

#include "presto_dsp.h"

namespace {

class MonoFixture {
public:
    static constexpr int kInChannels = 1;
    static constexpr int kOutChannels = 1;
    static constexpr presto::dsp::Param kParams[] = {
        {"gain", "ゲイン", "dB", -24.0, 24.0, -6.0},
    };

    MonoFixture(double, int, int) {}
    void setParam(int, double value) { gain_ = value; }
    double getParam(int) const { return gain_; }

    void process(const float* const* in, float* const* out, int frames) {
        const float g = static_cast<float>(std::pow(10.0, gain_ / 20.0));
        for (int i = 0; i < frames; ++i) out[0][i] = g * in[0][i];
    }

private:
    double gain_ = -6.0;
};

}  // namespace

PRESTO_DSP_EXPORT(MonoFixture)
