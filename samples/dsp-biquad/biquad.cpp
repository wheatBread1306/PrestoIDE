// 見本 DSP: RBJ の 2 次ローパス フィルターのステレオ版 (ABI 2: パラメーター、リセット付き)
//
// ステレオの L と R の処理が違う例にしてある:
//   - R のフィルターだけ、周波数を「R の周波数ずれ」の分だけ上にずらす
//   - クロスフィード: 相手のチャンネルのフィルター出力を、小さく足す (L→R と R→L の漏れ)
//   - ドライブ: フィルターの前に tanh で飽和させる (0 で素通し)。DSP スコープの高調波、IMD で歪みが見える
// DSP スコープで、L と R の線が分かれ、2×2 の表示で L→R、R→L の破線が出る。
#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

#include "presto_dsp.h"

namespace {

class BiquadLowpass {
public:
    // パラメーターの表 (番号は kParams の並び順)
    static constexpr presto::dsp::Param kParams[] = {
        {"freq", "周波数", "Hz", 20.0, 20000.0, 1000.0},
        {"q", "Q", "", 0.1, 10.0, 0.7071},
        {"gain", "ゲイン", "dB", -24.0, 24.0, 0.0},
        {"rshift", "R の周波数ずれ", "%", -50.0, 100.0, 25.0},
        {"xfeed", "クロスフィード", "%", 0.0, 100.0, 20.0},
        {"drive", "ドライブ", "", 0.0, 10.0, 0.0},
    };
    enum ParamIndex { kFreq, kQ, kGain, kRShift, kXfeed, kDrive, kParamCount };

    BiquadLowpass(double sampleRate, int maxFrames, int channels) {
        (void)maxFrames;
        sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
        channels_ = std::clamp(channels, 1, 2);
        for (int i = 0; i < kParamCount; ++i) value_[i] = kParams[i].defaultValue;
        updateCoefficients();
    }

    void setParam(int index, double value) {
        value_[index] = value;
        updateCoefficients();
    }
    double getParam(int index) const { return value_[index]; }

    // 内部状態 (フィルターのメモリ) を消す。パラメーターは保つ
    void reset() {
        for (auto& s : state_) s = {};
    }

    int latency() const { return 0; }

    void process(const float* const* in, float* const* out, int frames) {
        if (!in || !out || frames <= 0) return;
        const bool stereo = channels_ >= 2 && in[1] && out[1];
        const double gain = std::pow(10.0, value_[kGain] / 20.0);
        const double cross = stereo ? value_[kXfeed] / 100.0 : 0.0;
        const double drive = value_[kDrive];
        // tanh(drive・x) / drive: 小さい信号ではゲイン 1 のまま、大きい信号だけ 1/drive に飽和する
        auto sat = [drive](double x) { return drive > 1e-6 ? std::tanh(drive * x) / drive : x; };
        for (int i = 0; i < frames; ++i) {
            const double yl = run(0, sat(in[0] ? static_cast<double>(in[0][i]) : 0.0));
            const double yr = stereo ? run(1, sat(static_cast<double>(in[1][i]))) : 0.0;
            if (out[0]) out[0][i] = static_cast<float>(gain * (yl + cross * yr));
            if (stereo) out[1][i] = static_cast<float>(gain * (yr + cross * yl));
        }
    }

private:
    struct Coef {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    };
    struct State {
        double z1 = 0.0;
        double z2 = 0.0;
    };

    double run(int ch, double x) {
        const Coef& c = coef_[ch];
        State& st = state_[ch];
        const double y = c.b0 * x + st.z1;
        st.z1 = c.b1 * x - c.a1 * y + st.z2;
        st.z2 = c.b2 * x - c.a2 * y;
        return y;
    }

    Coef design(double freqHz) const {
        const double fc = std::clamp(freqHz, 1.0, sampleRate_ * 0.49);
        const double w0 = 2.0 * std::numbers::pi * fc / sampleRate_;
        const double cosW0 = std::cos(w0);
        const double alpha = std::sin(w0) / (2.0 * value_[kQ]);
        const double a0 = 1.0 + alpha;
        Coef c;
        c.b0 = ((1.0 - cosW0) * 0.5) / a0;
        c.b1 = (1.0 - cosW0) / a0;
        c.b2 = c.b0;
        c.a1 = (-2.0 * cosW0) / a0;
        c.a2 = (1.0 - alpha) / a0;
        return c;
    }

    void updateCoefficients() {
        coef_[0] = design(value_[kFreq]);
        coef_[1] = design(value_[kFreq] * (1.0 + value_[kRShift] / 100.0));
    }

    double sampleRate_ = 48000.0;
    int channels_ = 2;
    double value_[kParamCount]{};
    Coef coef_[2];
    State state_[2];
};

}  // namespace

PRESTO_DSP_EXPORT(BiquadLowpass)
