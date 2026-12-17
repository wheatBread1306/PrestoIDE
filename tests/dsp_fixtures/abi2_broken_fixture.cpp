// テスト用の壊れた DLL (ABI 2)。起動チェックが異常を検出できることを確かめるためのフィクスチャ:
//   - パラメーター "bad" を最大 (10.0) にすると NaN を出力する
//   - reset() が内部状態を消さない
//   - latency() が実測と異なる 25 サンプルを申告する
//   - ブロック長 (frames) によって出力が変わる
#include <cmath>
#include <limits>

#include "presto_dsp.h"

namespace {

class BrokenFixture {
public:
    static constexpr presto::dsp::Param kParams[] = {
        {"bad", "異常トリガー", "", 0.0, 10.0, 0.0},
    };

    BrokenFixture(double, int, int) {}

    void setParam(int, double value) { bad_ = value; }
    double getParam(int) const { return bad_; }
    void reset() {
        // わざと状態を消さない
    }
    int latency() const { return 25; }

    void process(const float* const* in, float* const* out, int frames) {
        const float blkScale = (frames == 512) ? 1.0f : 0.5f;
        for (int i = 0; i < frames; ++i) {
            if (bad_ >= 9.9) {
                out[0][i] = std::numeric_limits<float>::quiet_NaN();
                if (out[1]) out[1][i] = std::numeric_limits<float>::quiet_NaN();
                continue;
            }
            const float x0 = in[0] ? in[0][i] : 0.0f;
            const float x1 = in[1] ? in[1][i] : x0;
            state_ = 0.5f * state_ + 0.5f * x0;
            out[0][i] = blkScale * (0.5f * x0 + 0.5f * state_);
            if (out[1]) out[1][i] = blkScale * x1;
        }
    }

private:
    double bad_ = 0.0;
    float state_ = 0.0f;
};

}  // namespace

PRESTO_DSP_EXPORT(BrokenFixture)
