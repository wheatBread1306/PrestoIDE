#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include "mcp_stdio.h"
#include "measure.h"
#include "vst3_processor.h"

using namespace dsp_scope;

namespace {

constexpr double kPi = std::numbers::pi;

// ---- テスト用の処理 (プロセス内) ----

// 2×2 の行列と、R 側の遅れ (サンプル) で作れる素直な処理
//   yL = a*xL + b*xR
//   yR = delay_d(c*xL + e*xR)
class MatrixProcessor : public Processor {
public:
    MatrixProcessor(double a, double b, double c, double e, int delayR, int in = 2, int out = 2)
        : a_(a), b_(b), c_(c), e_(e), d_(delayR), in_(in), out_(out) {}

    bool prepare(double, int, int, std::string&) override {
        line_.assign(static_cast<size_t>(d_) + 1, 0.0f);
        pos_ = 0;
        return true;
    }
    bool reset(std::string&) override {
        std::fill(line_.begin(), line_.end(), 0.0f);
        pos_ = 0;
        return true;
    }
    bool process(const float* const* in, float* const* out, int frames, std::string&) override {
        const size_t n = line_.size();
        for (int i = 0; i < frames; ++i) {
            const double l = in[0][i];
            const double r = in_ > 1 ? in[1][i] : 0.0;
            out[0][i] = static_cast<float>(a_ * l + b_ * r);
            line_[pos_] = static_cast<float>(c_ * l + e_ * r);
            if (out_ > 1) out[1][i] = line_[(pos_ + n - static_cast<size_t>(d_)) % n];
            pos_ = (pos_ + 1) % n;
        }
        return true;
    }
    std::string name() const override { return "matrix"; }
    int inputChannels() const override { return in_; }
    int outputChannels() const override { return out_; }

private:
    double a_, b_, c_, e_;
    int d_;
    int in_, out_;
    std::vector<float> line_;
    size_t pos_ = 0;
};

// 双一次変換の 1 次ローパス (L も R も同じ)
class OnePole : public Processor {
public:
    explicit OnePole(double fc) : fc_(fc) {}
    bool prepare(double sr, int, int, std::string&) override {
        const double k = std::tan(kPi * fc_ / sr);
        b0_ = k / (1.0 + k);
        a1_ = (k - 1.0) / (1.0 + k);
        reset_();
        return true;
    }
    bool reset(std::string&) override {
        reset_();
        return true;
    }
    bool process(const float* const* in, float* const* out, int frames, std::string&) override {
        for (int c = 0; c < 2; ++c) {
            for (int i = 0; i < frames; ++i) {
                const double x = in[c][i];
                const double y = b0_ * x + b0_ * px_[c] - a1_ * py_[c];
                px_[c] = x;
                py_[c] = y;
                out[c][i] = static_cast<float>(y);
            }
        }
        return true;
    }
    std::string name() const override { return "onepole"; }
    double b0_ = 1.0, a1_ = 0.0;

private:
    void reset_() { px_[0] = px_[1] = py_[0] = py_[1] = 0.0; }
    double fc_;
    double px_[2]{}, py_[2]{};
};

class NanProcessor : public Processor {
public:
    bool prepare(double, int, int, std::string&) override {
        first_ = true;
        return true;
    }
    bool reset(std::string&) override {
        first_ = true;
        return true;
    }
    bool process(const float* const*, float* const* out, int frames, std::string&) override {
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < frames; ++i) out[c][i] = 0.0f;
        if (first_ && frames > 0) {
            out[0][0] = std::numeric_limits<float>::quiet_NaN();
            first_ = false;
        }
        return true;
    }
    std::string name() const override { return "nan"; }

private:
    bool first_ = true;
};

LinearResult run(Processor& p, double sr = 48000.0, int n = 32768, int block = 512) {
    std::string err;
    REQUIRE(p.prepare(sr, block, std::max(p.inputChannels(), p.outputChannels()), err));
    MeasureOptions o;
    o.sampleRate = sr;
    o.fftSize = n;
    o.block = block;
    return measureLinear(p, o);
}

double at(const LinearView& v, const Curve& c, double f) { return valueAtFreq(v.freqHz, c.magDb, f); }
double phaseAt(const LinearView& v, const Curve& c, double f) { return phaseAtFreq(v.freqHz, c.phaseDeg, f); }
double gdAt(const LinearView& v, const Curve& c, double f) { return valueAtFreq(v.freqHz, c.groupDelayMs, f); }
double db(double lin) { return 20.0 * std::log10(lin); }

}  // namespace

// ---- FFT と信号生成 ----

TEST_CASE("fft: 既知のサイン波のピークと、逆変換で元に戻ること") {
    const int n = 1024;
    std::vector<Complex> x(n);
    for (int i = 0; i < n; ++i) x[static_cast<size_t>(i)] = Complex(std::sin(2.0 * kPi * 64.0 * i / n), 0.0);
    auto y = x;
    fft(y);
    CHECK(std::abs(y[64]) == doctest::Approx(n / 2.0).epsilon(1e-9));
    CHECK(std::abs(y[10]) < 1e-8);
    fft(y, true);
    for (int i = 0; i < n; i += 97) CHECK(y[static_cast<size_t>(i)].real() == doctest::Approx(x[static_cast<size_t>(i)].real()).epsilon(1e-9));
}

TEST_CASE("signal: インパルス、サイン、ノイズ") {
    const auto imp = makeImpulse(16, 0.5f);
    CHECK(imp[0] == 0.5f);
    CHECK(imp[1] == 0.0f);
    const auto sine = makeSine(48000, 48000.0, 1000.0, 0.5);
    double peak = 0;
    for (float v : sine) peak = std::max(peak, static_cast<double>(std::abs(v)));
    CHECK(peak == doctest::Approx(0.5).epsilon(1e-3));
    CHECK(makeNoise(100, 7) == makeNoise(100, 7));
    CHECK(makeNoise(100, 7) != makeNoise(100, 8));
    const auto sweep = makeLogSweep(4800, 48000.0, 20.0, 20000.0);
    CHECK(sweep.size() == 4800);
}

// ---- 線形解析 ----

TEST_CASE("線形: 何もしない処理は 2×2 が単位行列 (全帯域 0 dB / 0 度 / 群遅延 0)") {
    MatrixProcessor p(1, 0, 0, 1, 0);
    const auto r = run(p);
    REQUIRE(r.ok);
    CHECK_FALSE(r.hasNonFinite);
    const auto v = makeView(r, Wiring::Both);
    REQUIRE(v.ok);
    for (double f : {20.0, 100.0, 1000.0, 5000.0, 10000.0, 20000.0}) {
        CHECK(at(v, v.h[0][0], f) == doctest::Approx(0.0).epsilon(0.01));
        CHECK(at(v, v.h[1][1], f) == doctest::Approx(0.0).epsilon(0.01));
        CHECK(phaseAt(v, v.h[0][0], f) == doctest::Approx(0.0).epsilon(0.05));
        CHECK(gdAt(v, v.h[0][0], f) == doctest::Approx(0.0).epsilon(1e-6));
        CHECK(at(v, v.h[1][0], f) < -150.0);  // 漏れなし
        CHECK(at(v, v.h[0][1], f) < -150.0);
    }
}

TEST_CASE("線形: クロスフィードの 2×2 と、配線ごとの L/R/Mid/Side") {
    const double c = 0.25;
    MatrixProcessor p(1, c, c, 1, 0);
    const auto r = run(p);
    REQUIRE(r.ok);
    const double leak = db(c);  // -12.04 dB
    {
        const auto v = makeView(r, Wiring::Both);
        for (double f : {100.0, 1000.0, 10000.0}) {
            CHECK(at(v, v.h[1][0], f) == doctest::Approx(leak).epsilon(0.001));  // L→R
            CHECK(at(v, v.h[0][1], f) == doctest::Approx(leak).epsilon(0.001));  // R→L
            CHECK(at(v, v.h[0][0], f) == doctest::Approx(0.0).epsilon(0.01));
            CHECK(at(v, v.out[0], f) == doctest::Approx(db(1.0 + c)).epsilon(0.001));  // L と R に同じ入力
            CHECK(at(v, v.out[1], f) == doctest::Approx(db(1.0 + c)).epsilon(0.001));
            CHECK(at(v, v.mid, f) == doctest::Approx(db(std::numbers::sqrt2 * (1.0 + c))).epsilon(0.001));  // M = (L+R)/√2 は出力 L=R=1+c の √2 倍
            CHECK(at(v, v.side, f) < -150.0);
        }
    }
    {
        const auto v = makeView(r, Wiring::LeftOnly);
        CHECK(at(v, v.out[0], 1000.0) == doctest::Approx(0.0).epsilon(0.01));
        CHECK(at(v, v.out[1], 1000.0) == doctest::Approx(leak).epsilon(0.001));
    }
    {
        const auto v = makeView(r, Wiring::RightOnly);
        CHECK(at(v, v.out[0], 1000.0) == doctest::Approx(leak).epsilon(0.001));
        CHECK(at(v, v.out[1], 1000.0) == doctest::Approx(0.0).epsilon(0.01));
    }
    {
        const auto v = makeView(r, Wiring::MidOnly);  // L = R = 1/√2
        CHECK(at(v, v.mid, 1000.0) == doctest::Approx(db(1.0 + c)).epsilon(0.001));
        CHECK(at(v, v.side, 1000.0) < -150.0);
    }
    {
        const auto v = makeView(r, Wiring::SideOnly);  // L = 1/√2、R = -1/√2
        CHECK(at(v, v.side, 1000.0) == doctest::Approx(db(1.0 - c)).epsilon(0.001));
        CHECK(at(v, v.mid, 1000.0) < -150.0);
    }
}

TEST_CASE("線形: 1 サンプル遅延は位相 -7.5 度 (1 kHz) と群遅延 1 サンプル") {
    // L も R も 1 サンプル遅らせる処理を、行列ではなく専用に作る
    class Delay1 : public Processor {
    public:
        bool prepare(double, int, int, std::string&) override { z_[0] = z_[1] = 0.0f; return true; }
        bool reset(std::string&) override { z_[0] = z_[1] = 0.0f; return true; }
        bool process(const float* const* in, float* const* out, int n, std::string&) override {
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < n; ++i) { const float x = in[c][i]; out[c][i] = z_[c]; z_[c] = x; }
            return true;
        }
        std::string name() const override { return "delay1"; }
    private:
        float z_[2]{};
    } d;
    for (double sr : {44100.0, 48000.0, 96000.0}) {
        const auto r = run(d, sr);
        REQUIRE(r.ok);
        const auto v = makeView(r, Wiring::Both);
        CHECK(at(v, v.out[0], 1000.0) == doctest::Approx(0.0).epsilon(0.01));
        CHECK(phaseAt(v, v.out[0], 1000.0) == doctest::Approx(-360.0 * 1000.0 / sr).epsilon(0.02));
        CHECK(gdAt(v, v.out[0], 1000.0) == doctest::Approx(1000.0 / sr).epsilon(1e-4));
        CHECK(valueAtFreq(v.freqHz, v.lrTimeDiffMs, 1000.0) == doctest::Approx(0.0).epsilon(1e-6));
    }
}

TEST_CASE("線形: 既知の 1 次ローパス (-3 dB、-45 度、群遅延は位相の微分と一致)") {
    OnePole p(1000.0);
    const auto r = run(p);
    REQUIRE(r.ok);
    const auto v = makeView(r, Wiring::Both);
    CHECK(at(v, v.out[0], 20.0) == doctest::Approx(0.0).epsilon(0.05));
    CHECK(at(v, v.out[0], 1000.0) == doctest::Approx(-3.0103).epsilon(0.02));
    CHECK(phaseAt(v, v.out[0], 1000.0) == doctest::Approx(-45.0).epsilon(0.01));
    CHECK(at(v, v.out[0], 10000.0) < -18.0);
    // 群遅延: 解析的な伝達関数の位相を数値微分した値と比べる
    const double sr = 48000.0;
    auto phase = [&](double f) {
        const Complex z = std::polar(1.0, -2.0 * kPi * f / sr);
        const Complex h = p.b0_ * (1.0 + z) / (1.0 + p.a1_ * z);
        return std::arg(h);
    };
    for (double f : {200.0, 1000.0, 3000.0}) {
        const double d = 0.5;
        const double expectMs = -(phase(f + d) - phase(f - d)) / (2.0 * kPi * 2.0 * d) * 1000.0;
        CHECK(gdAt(v, v.out[0], f) == doctest::Approx(expectMs).epsilon(0.005));
    }
}

TEST_CASE("線形: R だけ 8 サンプル遅れるときの位相差と時間差 (3 つのサンプルレート)") {
    MatrixProcessor p(1, 0, 0, 1, 8);
    for (double sr : {44100.0, 48000.0, 96000.0}) {
        const auto r = run(p, sr);
        REQUIRE(r.ok);
        CHECK(r.freqHz.back() == doctest::Approx(sr / 2.0));
        const auto v = makeView(r, Wiring::Both);
        const double expectMs = 8.0 / sr * 1000.0;
        for (double f : {100.0, 1000.0, 5000.0}) {
            CHECK(valueAtFreq(v.freqHz, v.lrTimeDiffMs, f) == doctest::Approx(expectMs).epsilon(1e-4));
            const double expectDeg = wrapPhaseDeg(-360.0 * f * 8.0 / sr);
            CHECK(phaseAtFreq(v.freqHz, v.lrPhaseDiffDeg, f) == doctest::Approx(expectDeg).epsilon(0.01).scale(1.0));
        }
        CHECK(gdAt(v, v.out[1], 1000.0) == doctest::Approx(expectMs).epsilon(1e-4));
        CHECK(gdAt(v, v.out[0], 1000.0) == doctest::Approx(0.0).epsilon(1e-6));
        // IR は R のほうが 8 サンプル後ろにピークを持つ
        CHECK(v.out[0].ir[0] == doctest::Approx(1.0));
        CHECK(v.out[1].ir[8] == doctest::Approx(1.0));
    }
}

TEST_CASE("線形: モノラル (1 入力 1 出力) は 1 本だけで、Mid/Side を作らない") {
    MatrixProcessor p(0.5, 0, 0, 0, 0, 1, 1);
    const auto r = run(p);
    REQUIRE(r.ok);
    CHECK(r.inCh == 1);
    CHECK(r.outCh == 1);
    const auto v = makeView(r, Wiring::SideOnly);  // 配線は無視される
    REQUIRE(v.ok);
    CHECK_FALSE(v.hasMs);
    CHECK(at(v, v.out[0], 1000.0) == doctest::Approx(db(0.5)).epsilon(0.001));
    CHECK_FALSE(v.out[1].valid());
}

TEST_CASE("線形: NaN を出す処理に印が付く。測定パラメーターが不正ならエラー") {
    NanProcessor p;
    const auto r = run(p, 48000.0, 4096, 256);
    REQUIRE(r.ok);
    CHECK(r.hasNonFinite);
    CHECK(r.nanCount == 2);  // L だけ、R だけの 2 回の測定で 1 回ずつ

    MatrixProcessor q(1, 0, 0, 1, 0);
    std::string err;
    q.prepare(48000.0, 512, 2, err);
    MeasureOptions bad;
    bad.fftSize = 1000;  // 2 のべき乗でない
    CHECK_FALSE(measureLinear(q, bad).ok);
}

// ---- DLL (ABI 1 と ABI 2) ----

namespace {
LinearResult runDll(DllProcessor& p, double sr = 48000.0) {
    std::string err;
    REQUIRE(p.prepare(sr, 512, std::max(p.inputChannels(), p.outputChannels()), err));
    MeasureOptions o;
    o.sampleRate = sr;
    return measureLinear(p, o);
}
}  // namespace

TEST_CASE("DLL: ABI 1 のステレオ DLL (拡張なし) は、パラメーターなし・2 入力 2 出力で読め、R の遅れが出る") {
    DllProcessor p;
    std::string err;
    REQUIRE_MESSAGE(p.load(FIXTURE_ABI1_DLL, err), err);
    CHECK(p.abiVersion() == 1);
    CHECK(p.inputChannels() == 2);
    CHECK(p.outputChannels() == 2);
    const auto r1 = runDll(p);
    REQUIRE(r1.ok);
    CHECK(p.params().empty());
    CHECK(p.latency() == 0);
    const auto v1 = makeView(r1, Wiring::Both);
    CHECK(valueAtFreq(v1.freqHz, v1.lrTimeDiffMs, 1000.0) == doctest::Approx(8.0 / 48.0).epsilon(1e-4));
    // reset が無いので作り直しで状態が消える: もう一度測っても同じ
    const auto r2 = runDll(p);
    REQUIRE(r2.ok);
    for (size_t i = 0; i < 64; ++i) CHECK(r2.h[1][1].ir[i] == r1.h[1][1].ir[i]);
    CHECK(r2.h[1][1].ir[8] == doctest::Approx(1.0));
    // パラメーターを設定しようとしても失敗する (落ちない)
    CHECK_FALSE(p.setParam(0, 1.0, err));
}

TEST_CASE("DLL: ABI 2 のステレオ DLL。パラメーター、reset、遅延の申告、2×2") {
    DllProcessor p;
    std::string err;
    REQUIRE_MESSAGE(p.load(FIXTURE_ABI2_STEREO_DLL, err), err);
    CHECK(p.abiVersion() == 2);
    CHECK(p.inputChannels() == 2);
    CHECK(p.outputChannels() == 2);
    const auto r0 = runDll(p);
    REQUIRE(r0.ok);
    REQUIRE(p.params().size() == 3);
    CHECK(p.params()[0].id == "gain");
    CHECK(p.params()[1].name == "クロスフィード");
    CHECK(p.params()[2].unit == "サンプル");
    CHECK(p.params()[1].maxValue == doctest::Approx(100.0));
    CHECK(p.latency() == 3);
    CHECK(p.getParam(1) == doctest::Approx(0.0));

    // 範囲外の値は範囲に丸められる
    REQUIRE(p.setParam(0, 100.0, err));
    CHECK(p.getParam(0) == doctest::Approx(24.0));
    REQUIRE(p.setParam(0, -6.0, err));
    REQUIRE(p.setParam(1, 50.0, err));
    REQUIRE(p.setParam(2, 8.0, err));
    const auto r = measureLinear(p, MeasureOptions{});  // prepare 済みのまま、パラメーターを保って測る
    REQUIRE(r.ok);
    CHECK(p.getParam(1) == doctest::Approx(50.0));  // reset してもパラメーターは保たれる
    const auto v = makeView(r, Wiring::Both);
    const double g = std::pow(10.0, -6.0 / 20.0);
    CHECK(at(v, v.h[0][0], 1000.0) == doctest::Approx(db(g)).epsilon(0.001));
    CHECK(at(v, v.h[0][1], 1000.0) == doctest::Approx(db(g * 0.5)).epsilon(0.001));
    CHECK(at(v, v.h[1][1], 1000.0) == doctest::Approx(db(g)).epsilon(0.001));
    CHECK(at(v, v.h[1][0], 1000.0) == doctest::Approx(db(g * 0.5)).epsilon(0.001));
    // R 側の 2 本だけ 8 サンプル遅れる
    CHECK(r.h[0][0].ir[0] == doctest::Approx(g).epsilon(1e-5));
    CHECK(r.h[1][1].ir[8] == doctest::Approx(g).epsilon(1e-5));
    CHECK(r.h[1][1].ir[0] == doctest::Approx(0.0));
    CHECK(gdAt(v, v.h[1][1], 1000.0) == doctest::Approx(8.0 / 48.0).epsilon(1e-3));
    CHECK(gdAt(v, v.h[0][0], 1000.0) == doctest::Approx(0.0).epsilon(1e-6));
}

TEST_CASE("DLL: ABI 2 のモノラル専用 DLL は channels が 1 / 1 で、1 本だけ測れる") {
    DllProcessor p;
    std::string err;
    REQUIRE_MESSAGE(p.load(FIXTURE_ABI2_MONO_DLL, err), err);
    CHECK(p.abiVersion() == 2);
    CHECK(p.inputChannels() == 1);
    CHECK(p.outputChannels() == 1);
    const auto r = runDll(p, 96000.0);
    REQUIRE(r.ok);
    CHECK(r.inCh == 1);
    CHECK(r.outCh == 1);
    CHECK(p.getParam(0) == doctest::Approx(-6.0));  // 既定値
    const auto v = makeView(r, Wiring::Both);
    CHECK_FALSE(v.hasMs);
    CHECK(at(v, v.out[0], 1000.0) == doctest::Approx(-6.0).epsilon(0.001));
}

TEST_CASE("DLL: 見本 dsp-biquad (ABI 2): L と R が違い、クロスフィードの漏れがある") {
    DllProcessor p;
    std::string err;
    REQUIRE_MESSAGE(p.load(SAMPLE_BIQUAD_DLL, err), err);
    CHECK(p.abiVersion() == 2);
    const auto r = runDll(p);
    REQUIRE(r.ok);
    REQUIRE(p.params().size() == 6);
    CHECK(p.params()[0].id == "freq");
    CHECK(p.params()[0].defaultValue == doctest::Approx(1000.0));
    const auto v = makeView(r, Wiring::Both);
    CHECK(at(v, v.h[0][0], 1000.0) == doctest::Approx(-3.01).epsilon(0.01));  // L→L: 1 kHz の 2 次ローパス
    CHECK(at(v, v.h[1][1], 1000.0) > at(v, v.h[0][0], 1000.0) + 0.5);       // R は周波数が高い
    CHECK(at(v, v.h[1][0], 100.0) == doctest::Approx(db(0.2)).epsilon(0.02));  // 漏れ (クロスフィード 20%)
    CHECK(at(v, v.h[0][1], 100.0) == doctest::Approx(db(0.2)).epsilon(0.02));
    // クロスフィードを 0 にすると漏れがなくなる
    REQUIRE(p.setParam(4, 0.0, err));
    const auto r2 = measureLinear(p, MeasureOptions{});
    const auto v2 = makeView(r2, Wiring::Both);
    CHECK(at(v2, v2.h[1][0], 100.0) < -100.0);
}

// ---- 高調波、IMD、オシロスコープ ----

namespace {

// y = x + k2・x² + k3・x³ (チャンネルごとに係数を変えられる。1 入力 1 出力にもできる)
class PolyProcessor : public Processor {
public:
    PolyProcessor(double k2L, double k3L, double k2R, double k3R, int ch = 2) : ch_(ch) {
        k2_[0] = k2L;
        k3_[0] = k3L;
        k2_[1] = k2R;
        k3_[1] = k3R;
    }
    bool prepare(double, int, int, std::string&) override { return true; }
    bool process(const float* const* in, float* const* out, int frames, std::string&) override {
        for (int c = 0; c < ch_; ++c) {
            for (int i = 0; i < frames; ++i) {
                const double x = in[c][i];
                out[c][i] = static_cast<float>(x + k2_[c] * x * x + k3_[c] * x * x * x);
            }
        }
        return true;
    }
    std::string name() const override { return "poly"; }
    int inputChannels() const override { return ch_; }
    int outputChannels() const override { return ch_; }

private:
    int ch_;
    double k2_[2]{}, k3_[2]{};
};

HarmonicResult harm(Processor& p, double freq = 1000.0, double level = -6.0, double sr = 48000.0, Wiring w = Wiring::Both) {
    std::string err;
    REQUIRE(p.prepare(sr, 512, 2, err));
    HarmonicOptions o;
    o.sampleRate = sr;
    o.freqHz = freq;
    o.levelDb = level;
    o.wiring = w;
    return measureHarmonic(p, o);
}

ImdResult imd(Processor& p, ImdKind kind, double level = -6.0, double sr = 48000.0) {
    std::string err;
    REQUIRE(p.prepare(sr, 512, 2, err));
    ImdOptions o;
    o.kind = kind;
    o.sampleRate = sr;
    o.levelDb = level;
    return measureImd(p, o);
}

}  // namespace

TEST_CASE("高調波: 素通しは THD がほぼ 0 で、基本波のレベルが入力どおり (3 つのサンプルレート)") {
    for (double sr : {44100.0, 48000.0, 96000.0}) {
        MatrixProcessor p(1, 0, 0, 1, 0);
        const auto r = harm(p, 1000.0, -6.0, sr);
        REQUIRE(r.ok);
        CHECK(std::abs(r.freqHz - 1000.0) < 1.0 + 0.5 * sr / r.fftSize);  // ビンにそろえた実際の周波数
        for (int c = 0; c < 2; ++c) {
            CHECK(r.ch[c].valid);
            CHECK(r.ch[c].fundDb == doctest::Approx(-6.0).epsilon(0.002));
            CHECK(r.ch[c].thdDb < -110.0);
            CHECK(r.ch[c].thdnDb < -100.0);  // float の丸めが床
        }
    }
}

TEST_CASE("高調波: 3 次の歪み (y = x + k・x³) は 3 次だけが理論どおりに立つ") {
    const double k = -0.2;
    PolyProcessor p(0.0, k, 0.0, 0.0);  // L だけ歪む
    const double a = std::pow(10.0, -6.0 / 20.0);
    const auto r = harm(p, 1000.0, -6.0);
    REQUIRE(r.ok);
    const double fund = a + 0.75 * k * a * a * a;
    const double h3 = std::abs(0.25 * k * a * a * a);
    CHECK(r.ch[0].fundDb == doctest::Approx(db(fund)).epsilon(0.002));
    CHECK(r.ch[0].harmDb[3] == doctest::Approx(db(h3 / fund)).epsilon(0.005));
    CHECK(r.ch[0].harmDb[2] < -110.0);
    CHECK(r.ch[0].harmDb[4] < -110.0);
    CHECK(r.ch[0].harmDb[5] < -110.0);
    CHECK(r.ch[0].thdPercent == doctest::Approx(100.0 * h3 / fund).epsilon(0.005));
    CHECK(r.ch[0].thdDb == doctest::Approx(db(h3 / fund)).epsilon(0.005));
    CHECK(r.ch[0].thdnPercent >= r.ch[0].thdPercent * 0.999);  // THD+N は THD 以上
    CHECK(r.ch[0].thdnPercent < r.ch[0].thdPercent * 1.01);
    // R は歪まない (L と R は別々に出る)
    CHECK(r.ch[1].thdDb < -110.0);
}

TEST_CASE("高調波: 2 次の歪み (y = x + k・x²) は 2 次だけが立つ。tanh は奇数次だけ") {
    {
        const double k = 0.1;
        PolyProcessor p(k, 0.0, k, 0.0);
        const auto r = harm(p, 440.0, -6.0);
        REQUIRE(r.ok);
        const double a = std::pow(10.0, -6.0 / 20.0);
        CHECK(r.ch[0].harmDb[2] == doctest::Approx(db(0.5 * k * a * a / a)).epsilon(0.005));
        CHECK(r.ch[0].harmDb[3] < -110.0);
        CHECK(r.ch[1].harmDb[2] == doctest::Approx(r.ch[0].harmDb[2]).epsilon(1e-6));
    }
    {
        // tanh の飽和: 偶数次はほぼ出ず、3 次が最大で、次数が上がるほど小さい
        class Tanh : public PolyProcessor {
        public:
            Tanh() : PolyProcessor(0, 0, 0, 0) {}
            bool process(const float* const* in, float* const* out, int frames, std::string&) override {
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < frames; ++i) out[c][i] = static_cast<float>(std::tanh(3.0 * in[c][i]));
                return true;
            }
        } p;
        const auto r = harm(p, 1000.0, -6.0);
        REQUIRE(r.ok);
        CHECK(r.ch[0].harmDb[2] < -100.0);
        CHECK(r.ch[0].harmDb[4] < -100.0);
        CHECK(r.ch[0].harmDb[3] > -40.0);
        CHECK(r.ch[0].harmDb[3] > r.ch[0].harmDb[5]);
        CHECK(r.ch[0].harmDb[5] > r.ch[0].harmDb[7]);
        CHECK(r.ch[0].thdPercent > 5.0);
    }
}

TEST_CASE("高調波: 配線、モノラル、ナイキストを超える倍音、基本波なし") {
    PolyProcessor p(0.0, -0.2, 0.0, 0.0);
    // L だけに入れると、R は基本波が無く valid=false
    const auto rl = harm(p, 1000.0, -6.0, 48000.0, Wiring::LeftOnly);
    REQUIRE(rl.ok);
    CHECK(rl.ch[0].valid);
    CHECK_FALSE(rl.ch[1].valid);
    // 高い周波数: 10 kHz の 3 次以上は 24 kHz を超えるので出せない (NaN)
    PolyProcessor q(0.0, -0.2, 0.0, -0.2);
    const auto rh = harm(q, 10000.0, -6.0);
    REQUIRE(rh.ok);
    CHECK(std::isfinite(rh.ch[0].harmDb[2]));
    CHECK(std::isnan(rh.ch[0].harmDb[3]));
    CHECK(std::isnan(rh.ch[0].harmDb[10]));
    // モノラル (1 入力 1 出力)
    PolyProcessor m(0.0, -0.2, 0.0, 0.0, 1);
    std::string err;
    REQUIRE(m.prepare(48000.0, 512, 1, err));
    HarmonicOptions o;
    const auto rm = measureHarmonic(m, o);
    REQUIRE(rm.ok);
    CHECK(rm.outCh == 1);
    CHECK(rm.ch[0].valid);
    CHECK_FALSE(rm.ch[1].valid);
    CHECK(rm.ch[0].thdPercent > 1.0);
    // 不正な周波数
    HarmonicOptions bad;
    bad.freqHz = 0.0;
    CHECK_FALSE(measureHarmonic(m, bad).ok);
}

TEST_CASE("IMD: 素通しはほぼ 0。2 次の歪みの SMPTE と CCIF が理論どおり出る") {
    {
        MatrixProcessor p(1, 0, 0, 1, 0);
        CHECK(imd(p, ImdKind::Smpte).ch[0].imdDb < -100.0);
        CHECK(imd(p, ImdKind::Ccif).ch[1].imdDb < -100.0);
    }
    const double k = 0.1;
    const double total = std::pow(10.0, -6.0 / 20.0);
    {
        // SMPTE: A1 = 0.8 total、A2 = 0.2 total。f2 ± f1 の成分が k・A1・A2、IMD = √2・k・A1 (f2 に対する比)
        PolyProcessor p(k, 0.0, 0.0, 0.0);
        const auto r = imd(p, ImdKind::Smpte);
        REQUIRE(r.ok);
        const double a1 = 0.8 * total;
        CHECK(r.ch[0].imdPercent == doctest::Approx(100.0 * std::numbers::sqrt2 * k * a1).epsilon(0.03));
        CHECK(r.ch[0].components.size() == 8);
        CHECK(r.ch[0].components[0].label == "f2-f1");
        CHECK(r.ch[0].components[0].db == doctest::Approx(db(k * a1 * 0.2 * total)).epsilon(0.01));
        CHECK(r.ch[1].imdDb < -100.0);  // R は歪まない
    }
    {
        // CCIF: 差の音 f2-f1 (1 kHz) が k・A1・A2、IMD = k・A1・A2 / √(A1² + A2²) (RMS の比)
        PolyProcessor p(k, 0.0, k, 0.0);
        const auto r = imd(p, ImdKind::Ccif);
        REQUIRE(r.ok);
        const double a = 0.5 * total;
        const double d2 = k * a * a;
        CHECK(r.ch[0].components[0].freqHz == doctest::Approx(1000.0).epsilon(0.01));
        CHECK(r.ch[0].components[0].db == doctest::Approx(db(d2)).epsilon(0.01));
        CHECK(r.ch[0].imdPercent == doctest::Approx(100.0 * d2 / std::sqrt(2.0 * a * a)).epsilon(0.03));
        CHECK(r.ch[0].imdPercent == doctest::Approx(r.ch[1].imdPercent).epsilon(1e-6));
    }
    {
        // 3 次の歪みでは 2f1-f2 (18 kHz) と 2f2-f1 (21 kHz) が立つ。44.1 kHz でも 21 kHz は出せる
        PolyProcessor p(0.0, -0.3, 0.0, -0.3);
        const auto r = imd(p, ImdKind::Ccif, -6.0, 44100.0);
        REQUIRE(r.ok);
        CHECK(r.ch[0].components[1].db > -70.0);
        CHECK(r.ch[0].components[2].valid);
        CHECK(r.ch[0].components[2].db > -70.0);
    }
}

TEST_CASE("オシロスコープ: 波形の形、位相、相関 (同じなら 1、反転なら -1、片方だけなら NaN)") {
    auto run = [](Processor& p, Waveform wv, Wiring w = Wiring::Both, int cycles = 4) {
        std::string err;
        REQUIRE(p.prepare(48000.0, 512, 2, err));
        ScopeOptions o;
        o.wave = wv;
        o.freqHz = 1000.0;
        o.levelDb = -6.0;
        o.cycles = cycles;
        o.wiring = w;
        return measureScope(p, o);
    };
    const double a = std::pow(10.0, -6.0 / 20.0);
    {
        MatrixProcessor p(1, 0, 0, 1, 0);
        const auto r = run(p, Waveform::Sine);
        REQUIRE(r.ok);
        CHECK(r.out[0].size() == 4 * 48 + 1);  // 4 周期 + 1 サンプル
        CHECK(r.correlation == doctest::Approx(1.0).epsilon(1e-6));
        CHECK(std::abs(r.out[0][0]) < 0.05 * a);              // 0 を上向きに横切るところから始まる
        CHECK(r.out[0][12] == doctest::Approx(a).epsilon(0.01));  // 1/4 周期でピーク
        double sideMax = 0.0;
        for (double v : r.side) sideMax = std::max(sideMax, std::abs(v));
        CHECK(sideMax < 1e-6);  // L = R なら Side は 0 (ゴニオメーターは縦線)
        CHECK(r.mid[12] == doctest::Approx(a * std::numbers::sqrt2).epsilon(0.01));
        const auto sq = run(p, Waveform::Square);
        CHECK(sq.out[0][5] == doctest::Approx(a).epsilon(1e-4));
        CHECK(sq.out[0][30] == doctest::Approx(-a).epsilon(1e-4));
        const auto sw = run(p, Waveform::Saw);
        CHECK(sw.out[0][1] < sw.out[0][10]);   // 0 から上がっていき、半周期で折り返す
        CHECK(sw.out[0][10] < sw.out[0][20]);
        CHECK(sw.out[0][30] < 0.0);
        const auto no = run(p, Waveform::Noise);
        CHECK(no.ok);
        CHECK(no.correlation == doctest::Approx(1.0).epsilon(1e-6));
    }
    {
        MatrixProcessor p(1, 0, 0, -1, 0);  // R を反転
        const auto r = run(p, Waveform::Sine);
        CHECK(r.correlation == doctest::Approx(-1.0).epsilon(1e-6));
        double midMax = 0.0;
        for (double v : r.mid) midMax = std::max(midMax, std::abs(v));
        CHECK(midMax < 1e-6);  // 逆相なら Mid は 0
    }
    {
        MatrixProcessor p(1, 0, 0, 1, 0);
        const auto r = run(p, Waveform::Sine, Wiring::LeftOnly);  // R は無音
        REQUIRE(r.ok);
        CHECK(std::isnan(r.correlation));
        CHECK(r.in[1][12] == doctest::Approx(0.0));
        const auto ms = run(p, Waveform::Sine, Wiring::SideOnly);  // 入力が L = -R
        CHECK(ms.correlation == doctest::Approx(-1.0).epsilon(1e-6));
    }
    {
        // モノラル: 出力 1 本。相関と Mid/Side は出さない
        PolyProcessor p(0.0, 0.0, 0.0, 0.0, 1);
        std::string err;
        REQUIRE(p.prepare(48000.0, 512, 1, err));
        ScopeOptions o;
        const auto r = measureScope(p, o);
        REQUIRE(r.ok);
        CHECK(r.outCh == 1);
        CHECK(std::isnan(r.correlation));
        CHECK(r.mid.empty());
    }
}

TEST_CASE("DLL: 見本 dsp-biquad のドライブ: 0 なら素通し、上げると高調波と IMD が出る。モノラル DLL も測れる") {
    DllProcessor p;
    std::string err;
    REQUIRE_MESSAGE(p.load(SAMPLE_BIQUAD_DLL, err), err);
    REQUIRE(p.prepare(48000.0, 512, 2, err));
    REQUIRE(p.params().size() == 6);
    REQUIRE(p.params()[5].id == "drive");
    HarmonicOptions o;
    o.freqHz = 200.0;  // フィルターの 1 kHz より十分低く、倍音もほぼ通る
    o.levelDb = -6.0;
    const auto r0 = measureHarmonic(p, o);
    REQUIRE(r0.ok);
    CHECK(r0.ch[0].thdDb < -110.0);
    REQUIRE(p.setParam(5, 5.0, err));
    const auto r1 = measureHarmonic(p, o);
    REQUIRE(r1.ok);
    CHECK(r1.ch[0].thdPercent > 3.0);
    CHECK(r1.ch[1].thdPercent > 3.0);
    CHECK(r1.ch[0].harmDb[3] > r1.ch[0].harmDb[2] + 20.0);  // tanh は奇数次
    ImdOptions io;
    const auto ri = measureImd(p, io);
    REQUIRE(ri.ok);
    CHECK(ri.ch[0].imdPercent > 0.1);
    p.unload();

    DllProcessor mono;
    REQUIRE_MESSAGE(mono.load(FIXTURE_ABI2_MONO_DLL, err), err);
    REQUIRE(mono.prepare(48000.0, 512, 1, err));
    const auto rm = measureHarmonic(mono, HarmonicOptions{});
    REQUIRE(rm.ok);
    CHECK(rm.outCh == 1);
    CHECK(rm.ch[0].fundDb == doctest::Approx(-12.0).epsilon(0.01));  // -6 dBFS の入力、ゲイン -6 dB
    CHECK(rm.ch[0].thdDb < -110.0);
}

// ---- Hammerstein ----

TEST_CASE("Hammerstein: 素通しは 1 次が 0 dB で平ら、2 次以上は十分小さい (モノラルと配線も)") {
    MatrixProcessor p(1, 0, 0, 1, 0);
    std::string err;
    REQUIRE(p.prepare(48000.0, 512, 2, err));
    HammersteinOptions o;
    o.levelDb = -6.0;
    o.maxOrder = 5;
    const auto r = measureHammerstein(p, o);
    REQUIRE(r.ok);
    CHECK(isPowerOfTwo(r.sweepLen));
    for (int c = 0; c < 2; ++c) {
        REQUIRE(r.ch[c].valid);
        CHECK(valueAtFreq(r.freqAxis, r.ch[c].orderDb[1], 1000.0) == doctest::Approx(0.0).epsilon(0.05));
        for (double f : {50.0, 200.0, 1000.0, 5000.0, 15000.0}) {
            CHECK(valueAtFreq(r.freqAxis, r.ch[c].orderDb[1], f) == doctest::Approx(0.0).epsilon(0.3));
            // 線形の系なので 2 次以上は出ないはず。出るのは隣の次数からの漏れ (窓を次数の間隔いっぱいに取って抑えた)
            const double floorDb = f < 100.0 ? -85.0 : -100.0;
            for (int k = 2; k <= 5; ++k) {
                if (k * f < 22000.0) CHECK(valueAtFreq(r.freqAxis, r.ch[c].orderDb[k], f) < floorDb);
            }
        }
    }

    // L だけに入れると R は無効
    o.wiring = Wiring::LeftOnly;
    const auto rl = measureHammerstein(p, o);
    REQUIRE(rl.ok);
    CHECK(rl.ch[0].valid);
    CHECK_FALSE(rl.ch[1].valid);

    // モノラル
    PolyProcessor mono(0.0, 0.0, 0.0, 0.0, 1);
    REQUIRE(mono.prepare(48000.0, 512, 1, err));
    o.wiring = Wiring::Both;
    const auto rm = measureHammerstein(mono, o);
    REQUIRE(rm.ok);
    CHECK(rm.outCh == 1);
    CHECK(rm.ch[0].valid);
    CHECK_FALSE(rm.ch[1].valid);
    CHECK(valueAtFreq(rm.freqAxis, rm.ch[0].orderDb[1], 1000.0) == doctest::Approx(0.0).epsilon(0.05));
}

TEST_CASE("Hammerstein: 長いスイープでは、低い周波数の漏れがさらに減り、1 次も 20 Hz まで平ら") {
    MatrixProcessor p(1, 0, 0, 1, 0);
    std::string err;
    REQUIRE(p.prepare(48000.0, 512, 2, err));
    HammersteinOptions o;
    o.levelDb = -6.0;
    o.maxOrder = 5;
    const auto quick = measureHammerstein(p, o);
    o.sweepLen = refinedHammersteinSweepLen(48000.0);
    CHECK(o.sweepLen == 4 * defaultHammersteinSweepLen(48000.0));
    CHECK(refinedHammersteinSweepLen(96000.0) == 524288);
    const auto fine = measureHammerstein(p, o);
    REQUIRE(quick.ok);
    REQUIRE(fine.ok);
    CHECK(valueAtFreq(fine.freqAxis, fine.ch[0].orderDb[1], 20.0) == doctest::Approx(0.0).epsilon(0.2));
    CHECK(valueAtFreq(quick.freqAxis, quick.ch[0].orderDb[1], 20.0) == doctest::Approx(0.0).epsilon(0.6));
    const double q2 = valueAtFreq(quick.freqAxis, quick.ch[0].orderDb[2], 20.0);
    const double f2 = valueAtFreq(fine.freqAxis, fine.ch[0].orderDb[2], 20.0);
    CHECK(f2 < -85.0);
    CHECK(f2 < q2 - 20.0);
}

TEST_CASE("Hammerstein: y = x + k・x³ の 3 次と y = x + k・x² の 2 次が理論値に近い") {
    const double levelDb = -6.0;
    const double a = std::pow(10.0, levelDb / 20.0);
    {
        const double k = -0.2;
        PolyProcessor p(0.0, k, 0.0, 0.0);  // L だけ 3 次
        std::string err;
        REQUIRE(p.prepare(48000.0, 512, 2, err));
        HammersteinOptions o;
        o.levelDb = levelDb;
        o.maxOrder = 5;
        const auto r = measureHammerstein(p, o);
        REQUIRE(r.ok);
        const double expect3 = db(0.25 * std::abs(k) * a * a);
        for (double f : {200.0, 500.0, 1000.0}) {
            CHECK(valueAtFreq(r.freqAxis, r.ch[0].orderDb[3], f) == doctest::Approx(expect3).epsilon(0.15));
            CHECK(valueAtFreq(r.freqAxis, r.ch[0].orderDb[2], f) < -70.0);
            CHECK(valueAtFreq(r.freqAxis, r.ch[0].orderDb[4], f) < -70.0);
        }
        CHECK(valueAtFreq(r.freqAxis, r.ch[1].orderDb[3], 1000.0) < -90.0);
    }
    {
        const double k = 0.15;
        PolyProcessor p(k, 0.0, k, 0.0);  // 2 次だけ
        std::string err;
        REQUIRE(p.prepare(48000.0, 512, 2, err));
        HammersteinOptions o;
        o.levelDb = levelDb;
        o.maxOrder = 5;
        const auto r = measureHammerstein(p, o);
        REQUIRE(r.ok);
        const double expect2 = db(0.5 * std::abs(k) * a);
        for (double f : {200.0, 1000.0}) {
            CHECK(valueAtFreq(r.freqAxis, r.ch[0].orderDb[2], f) == doctest::Approx(expect2).epsilon(0.15));
            CHECK(valueAtFreq(r.freqAxis, r.ch[0].orderDb[3], f) < -70.0);
        }
    }
}

// ---- ダイナミクス ----

TEST_CASE("ダイナミクス: 素通しは傾き 1、固定ゲインは平行移動") {
    {
        MatrixProcessor p(1, 0, 0, 1, 0);
        std::string err;
        REQUIRE(p.prepare(48000.0, 512, 2, err));
        const auto r = measureDynamics(p);
        REQUIRE(r.ok);
        REQUIRE(r.staticInDb.size() == 61);
        CHECK(r.ch[0].valid);
        CHECK(r.ch[0].slopeHigh == doctest::Approx(1.0).epsilon(0.01));
        CHECK(r.ch[0].staticOutDb.front() == doctest::Approx(-60.0).epsilon(0.05));
        CHECK(r.ch[0].staticOutDb.back() == doctest::Approx(0.0).epsilon(0.05));
        CHECK(std::isnan(r.ch[0].attackMs));
        CHECK(std::isnan(r.ch[0].releaseMs));
    }
    {
        const double g = std::pow(10.0, -6.0 / 20.0);
        MatrixProcessor p(g, 0, 0, g, 0);
        std::string err;
        REQUIRE(p.prepare(48000.0, 512, 2, err));
        const auto r = measureDynamics(p);
        REQUIRE(r.ok);
        CHECK(r.ch[0].slopeHigh == doctest::Approx(1.0).epsilon(0.01));
        CHECK(r.ch[0].staticOutDb.back() == doctest::Approx(-6.0).epsilon(0.05));
    }
}

TEST_CASE("ダイナミクス: コンプレッサー DLL で傾きが 1/比、アタックとリリースが設定に近い") {
    DllProcessor comp;
    std::string err;
    REQUIRE_MESSAGE(comp.load(FIXTURE_ABI2_COMP_DLL, err), err);
    REQUIRE(comp.prepare(48000.0, 512, 2, err));
    // threshold=-20 dB, ratio=4, attack=20 ms, release=100 ms
    const auto r = measureDynamics(comp);
    REQUIRE(r.ok);
    CHECK(r.ch[0].valid);
    CHECK(r.ch[0].slopeHigh == doctest::Approx(0.25).epsilon(0.03));
    CHECK(r.ch[0].attackMs == doctest::Approx(20.0).epsilon(0.25));
    CHECK(r.ch[0].releaseMs == doctest::Approx(100.0).epsilon(0.25));

    // レシオ 8、アタック 40 ms、リリース 200 ms に変えても追従する
    REQUIRE(comp.setParam(1, 8.0, err));
    REQUIRE(comp.setParam(2, 40.0, err));
    REQUIRE(comp.setParam(3, 200.0, err));
    const auto r2 = measureDynamics(comp);
    REQUIRE(r2.ok);
    CHECK(r2.ch[0].slopeHigh == doctest::Approx(0.125).epsilon(0.03));
    CHECK(r2.ch[0].attackMs == doctest::Approx(40.0).epsilon(0.25));
    CHECK(r2.ch[0].releaseMs == doctest::Approx(200.0).epsilon(0.25));
}

// ---- 起動チェック ----

namespace {
HealthStatus findHealth(const HealthResult& hr, const std::string& key) {
    for (const auto& it : hr.items) {
        if (it.key == key) return it.status;
    }
    FAIL("health item not found: " << key);
    return HealthStatus::Fail;
}
}  // namespace

TEST_CASE("起動チェック: 既存の正常なフィクスチャと見本 DLL で期待どおりの判定になる") {
    {
        DllProcessor p;
        std::string err;
        REQUIRE_MESSAGE(p.load(FIXTURE_ABI1_DLL, err), err);
        const auto hr = measureHealth(p);
        REQUIRE(hr.ok);
        REQUIRE(hr.items.size() == 9);
        CHECK(hr.failCount == 0);
        CHECK(findHealth(hr, "load") == HealthStatus::Pass);
        CHECK(findHealth(hr, "reset") == HealthStatus::Pass);
        CHECK(findHealth(hr, "latency") == HealthStatus::Pass);
        CHECK(findHealth(hr, "params") == HealthStatus::Skip);
    }
    {
        DllProcessor p;
        std::string err;
        REQUIRE_MESSAGE(p.load(FIXTURE_ABI2_MONO_DLL, err), err);
        const auto hr = measureHealth(p);
        REQUIRE(hr.ok);
        CHECK(hr.failCount == 0);
        CHECK(hr.warnCount == 0);
        CHECK(hr.passCount == 9);
    }
    {
        DllProcessor p;
        std::string err;
        REQUIRE_MESSAGE(p.load(FIXTURE_ABI2_STEREO_DLL, err), err);
        const auto hr = measureHealth(p);
        REQUIRE(hr.ok);
        CHECK(hr.failCount == 0);
        CHECK(findHealth(hr, "latency") == HealthStatus::Warn);  // 申告 3 に対し既定 delayR=0
        CHECK(findHealth(hr, "params") == HealthStatus::Pass);
    }
    {
        DllProcessor p;
        std::string err;
        REQUIRE_MESSAGE(p.load(FIXTURE_ABI2_COMP_DLL, err), err);
        const auto hr = measureHealth(p);
        REQUIRE(hr.ok);
        CHECK(hr.failCount == 0);
        CHECK(findHealth(hr, "reset") == HealthStatus::Pass);
        CHECK(findHealth(hr, "params") == HealthStatus::Pass);
    }
    {
        DllProcessor p;
        std::string err;
        REQUIRE_MESSAGE(p.load(SAMPLE_BIQUAD_DLL, err), err);
        const auto hr = measureHealth(p);
        REQUIRE(hr.ok);
        CHECK(hr.failCount == 0);
    }
}

TEST_CASE("起動チェック: 壊れた DLL で不合格と注意を検出する") {
    DllProcessor p;
    std::string err;
    REQUIRE_MESSAGE(p.load(FIXTURE_ABI2_BROKEN_DLL, err), err);
    const auto hr = measureHealth(p);
    REQUIRE(hr.ok);
    CHECK(findHealth(hr, "block") == HealthStatus::Warn);
    CHECK(findHealth(hr, "reset") == HealthStatus::Fail);
    CHECK(findHealth(hr, "latency") == HealthStatus::Warn);
    CHECK(findHealth(hr, "params") == HealthStatus::Fail);
    CHECK(hr.failCount >= 2);
}

TEST_CASE("起動チェック: 読み込み失敗時は load が不合格、残りが対象外になる") {
    DllProcessor p;
    const auto hr = measureHealth(p, "読み込みテスト用エラー");
    REQUIRE(hr.ok);
    REQUIRE(hr.items.size() == 9);
    CHECK(findHealth(hr, "load") == HealthStatus::Fail);
    CHECK(hr.failCount == 1);
    CHECK(hr.skipCount == 8);
}

// ---- VST3 ----

namespace {
LinearResult runVst3(Processor& p, std::string& err, double sr = 48000.0) {
    REQUIRE_MESSAGE(p.prepare(sr, 512, 2, err), err);
    MeasureOptions o;
    o.sampleRate = sr;
    return measureLinear(p, o);
}
}  // namespace

TEST_CASE("VST3: テスト用プラグインを読み、パラメーター、ゲイン、R の遅延、reset、遅延の申告が測れる") {
    vst3::Vst3Processor p;
    std::string err;
    REQUIRE_MESSAGE(p.load(FIXTURE_VST3_GAIN, err), err);
    REQUIRE(p.classNames().size() == 1);  // Audio Module Class だけ (コントローラーのクラスは数えない)
    CHECK(p.classNames()[0] == "Presto Test Gain");
    REQUIRE_MESSAGE(p.instantiate(0, err), err);
    CHECK(p.abiVersion() == 3);
    CHECK(p.inputChannels() == 2);
    CHECK(p.outputChannels() == 2);
    REQUIRE(p.params().size() == 2);
    CHECK(p.params()[0].name == "Gain");
    CHECK(p.params()[0].unit == "dB");
    CHECK(p.params()[1].name == "R Delay");
    CHECK(p.params()[0].minValue == 0.0);
    CHECK(p.params()[0].maxValue == 1.0);
    CHECK(p.params()[0].defaultValue == doctest::Approx(0.5));

    // ゲイン 0 dB (既定)
    const auto r0 = runVst3(p, err);
    REQUIRE_MESSAGE(r0.ok, r0.error);
    CHECK(p.latency() == 0);
    const auto v0 = makeView(r0, Wiring::Both);
    CHECK(at(v0, v0.h[0][0], 1000.0) == doctest::Approx(0.0).epsilon(0.01));
    CHECK(at(v0, v0.h[1][1], 1000.0) == doctest::Approx(0.0).epsilon(0.01));
    CHECK(valueAtFreq(v0.freqHz, v0.lrTimeDiffMs, 1000.0) == doctest::Approx(0.0).epsilon(1e-3));

    // ゲイン -6 dB (正規化値 0.375)。表示はプラグインの表記
    REQUIRE(p.setParam(0, 0.375, err));
    CHECK(p.getParam(0) == doctest::Approx(0.375));
    CHECK(p.paramDisplay(0, 0.375).find("-6") != std::string::npos);
    const auto r1 = measureLinear(p, MeasureOptions{});  // reset しながら測る。値は保たれる
    REQUIRE_MESSAGE(r1.ok, r1.error);
    CHECK(p.getParam(0) == doctest::Approx(0.375));
    const auto v1 = makeView(r1, Wiring::Both);
    CHECK(at(v1, v1.h[0][0], 1000.0) == doctest::Approx(-6.0).epsilon(0.005));
    CHECK(at(v1, v1.h[1][1], 1000.0) == doctest::Approx(-6.0).epsilon(0.005));

    // R を 1 サンプル遅らせる: L と R の時間差が 1/48 ms
    REQUIRE(p.setParam(1, 1.0, err));
    const auto r2 = measureLinear(p, MeasureOptions{});
    REQUIRE_MESSAGE(r2.ok, r2.error);
    const auto v2 = makeView(r2, Wiring::Both);
    CHECK(valueAtFreq(v2.freqHz, v2.lrTimeDiffMs, 1000.0) == doctest::Approx(1.0 / 48.0).epsilon(1e-3));
    CHECK(r2.h[1][1].ir[1] == doctest::Approx(std::pow(10.0, -6.0 / 20.0)).epsilon(1e-4));

    // 段階のあるパラメーターは段階に丸められる
    REQUIRE(p.setParam(1, 0.2, err));
    CHECK(p.getParam(1) == doctest::Approx(0.0));

    // reset: 状態を消す (パラメーターは保つ)
    REQUIRE(p.setParam(1, 1.0, err));
    REQUIRE(p.reset(err));
    CHECK(p.getParam(1) == doctest::Approx(1.0));
    CHECK(p.getParam(0) == doctest::Approx(0.375));
}

TEST_CASE("VST3: バンドル (フォルダー) とバンドルの中の DLL も読める。VST3 でないファイルは分かりやすく失敗する") {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / L"presto_dsp_vst3_test_bundle" / L"Bundle Gain.vst3";
    std::error_code ec;
    fs::remove_all(root.parent_path(), ec);
    const fs::path bin = root / L"Contents" / L"x86_64-win";
    fs::create_directories(bin, ec);
    fs::copy_file(FIXTURE_VST3_GAIN, bin / L"Bundle Gain.vst3", ec);
    REQUIRE_FALSE(ec);
    for (const fs::path& path : {root, bin / L"Bundle Gain.vst3"}) {
        vst3::Vst3Processor p;
        std::string err;
        REQUIRE_MESSAGE(p.load(path, err), err);
        REQUIRE_MESSAGE(p.instantiate(0, err), err);
        CHECK(p.params().size() == 2);
    }
    fs::remove_all(root.parent_path(), ec);

    vst3::Vst3Processor q;
    std::string err;
    CHECK_FALSE(q.load(FIXTURE_ABI1_DLL, err));
    CHECK(err.find("GetPluginFactory") != std::string::npos);
    CHECK_FALSE(q.load(L"C:\\no\\such\\file.vst3", err));
}

TEST_CASE("VST3: 起動チェックで不合格が 0。読み込みの項目は、ファクトリーとコンポーネントとコントローラーの確認になる") {
    vst3::Vst3Processor p;
    std::string err;
    REQUIRE_MESSAGE(p.load(FIXTURE_VST3_GAIN, err), err);
    REQUIRE_MESSAGE(p.instantiate(0, err), err);
    const auto hr = measureHealth(p);
    REQUIRE(hr.ok);
    CHECK(hr.failCount == 0);
    CHECK(findHealth(hr, "load") == HealthStatus::Pass);
    CHECK(findHealth(hr, "reset") == HealthStatus::Pass);
    CHECK(findHealth(hr, "latency") == HealthStatus::Pass);
    CHECK(findHealth(hr, "params") == HealthStatus::Pass);
    for (const auto& it : hr.items) {
        if (it.key == "load") {
            CHECK(it.detail.find("VST3") != std::string::npos);
            CHECK(it.detail.find("コントローラー") != std::string::npos);
        }
    }
}

TEST_CASE("線形: 入力レベルを下げても、線形な処理の結果は同じ") {
    MatrixProcessor p(0.5, 0.0, 0.0, 0.5, 0);
    MeasureOptions o;
    o.levelDb = -40.0;
    std::string err;
    REQUIRE(p.prepare(o.sampleRate, o.block, 2, err));
    const auto r = measureLinear(p, o);
    REQUIRE(r.ok);
    const auto v = makeView(r, Wiring::Both);
    CHECK(at(v, v.h[0][0], 1000.0) == doctest::Approx(-6.0206).epsilon(1e-4));
}

namespace {
// ツールを呼び、中身の JSON を返す (失敗なら、文をそのまま err に入れる)
presto::Json callMcp(scope::McpSession& s, const std::string& name, presto::Json args, std::string& err) {
    using presto::Json;
    err.clear();
    const std::string line = presto::dumpJson(Json::makeObject().set("jsonrpc", "2.0").set("id", 7).set("method", "tools/call").set(
        "params", Json::makeObject().set("name", name).set("arguments", std::move(args))));
    Json res;
    REQUIRE(presto::parseJson(s.handle(line), res));
    CHECK(res["id"].asNumber() == 7.0);
    const std::string text = res["result"]["content"].array.at(0)["text"].asString();
    Json out;
    if (res["result"]["isError"].asBool()) err = text;
    else REQUIRE(presto::parseJson(text, out));
    return out;
}

// テスト用のプラグインがあるフォルダー (ctest 以外から動かしても読み込めるように)
std::vector<std::wstring> fixtureFolders() {
    return {std::filesystem::path(FIXTURE_VST3_GAIN).parent_path().wstring()};
}

std::string u8(const std::filesystem::path& p) { return dsp_scope::detail::wideToUtf8(p.wstring()); }

bool makeJunction(const std::filesystem::path& link, const std::filesystem::path& target) {
    const std::wstring cmd = L"mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\" >nul";
    return _wsystem(cmd.c_str()) == 0;
}
}  // namespace

TEST_CASE("MCP: initialize、一覧、通知、知らないメソッド、壊れた JSON") {
    scope::McpSession s;
    presto::Json r;
    REQUIRE(presto::parseJson(s.handle(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26"}})"), r));
    CHECK(r["result"]["protocolVersion"].asString() == "2025-03-26");
    CHECK(s.handle(R"({"jsonrpc":"2.0","method":"notifications/initialized"})").empty());
    REQUIRE(presto::parseJson(s.handle(R"({"jsonrpc":"2.0","id":"a","method":"tools/list"})"), r));
    CHECK(r["id"].asString() == "a");
    CHECK(r["result"]["tools"].array.size() == 5);
    REQUIRE(presto::parseJson(s.handle(R"({"jsonrpc":"2.0","id":2,"method":"nope"})"), r));
    CHECK(r["error"]["code"].asNumber() == -32601.0);
    REQUIRE(presto::parseJson(s.handle("{"), r));
    CHECK(r["error"]["code"].asNumber() == -32700.0);
}

TEST_CASE("MCP: VST3 を読み、パラメーターを変えて測る。間違った引数はエラーになる") {
    using presto::Json;
    scope::McpSession s(fixtureFolders());
    std::string err;
    callMcp(s, "measure", Json::makeObject().set("kind", "response"), err);
    CHECK(err.find("load") != std::string::npos);

    const Json info = callMcp(s, "load", Json::makeObject().set("path", FIXTURE_VST3_GAIN), err);
    REQUIRE_MESSAGE(err.empty(), err);
    CHECK(info["paramCount"].asNumber() == 2.0);

    // 1 つでも間違っていれば、何も変えない
    callMcp(s, "set_param", Json::makeObject().set("values", Json::makeObject().set("Gain", 0.375).set("None", 0.0)), err);
    CHECK_FALSE(err.empty());
    callMcp(s, "set_param", Json::makeObject().set("values", Json::makeObject().set("Gain", 2.0)), err);
    CHECK_FALSE(err.empty());
    Json p = callMcp(s, "params", Json::makeObject().set("filter", "Gain"), err);
    REQUIRE(p["params"].array.size() == 1);
    CHECK(p["params"].array[0]["value"].asNumber() == doctest::Approx(0.5));

    callMcp(s, "set_param", Json::makeObject().set("values", Json::makeObject().set("Gain", 0.375)), err);
    REQUIRE_MESSAGE(err.empty(), err);
    const Json r = callMcp(s, "measure", Json::makeObject().set("kind", "response"), err);
    REQUIRE_MESSAGE(err.empty(), err);
    for (const Json& v : r["left"]["magDb"].array) CHECK(v.asNumber() == doctest::Approx(-6.0).epsilon(0.01));

    for (const char* kind : {"harmonic", "imd", "dynamics"}) {
        const Json m = callMcp(s, "measure", Json::makeObject().set("kind", kind), err);
        CHECK_MESSAGE(err.empty(), err);
        CHECK(m["left"].isObject());
        CHECK(m["badSamples"].asNumber() == 0.0);
        if (std::string(kind) == "dynamics") {
            const auto& in = m["inDb"].array;
            const auto& out = m["left"]["outDb"].array;
            REQUIRE(in.size() == out.size());
            CHECK(out.back().asNumber() - in.back().asNumber() == doctest::Approx(-6.0).epsilon(0.02));
        }
    }
    callMcp(s, "measure", Json::makeObject().set("kind", "nope"), err);
    CHECK_FALSE(err.empty());
}

TEST_CASE("音量: 997 Hz のサインで LUFS、サンプルの間のピーク、オクターブの音量") {
    for (const double sr : {44100.0, 48000.0, 96000.0}) {
        const auto x = makeSine(static_cast<int>(sr * 5), sr, 997.0, std::pow(10.0, -20.0 / 20.0));
        CHECK(measureLoudness({x, x}, sr).integratedLufs == doctest::Approx(-20.0).epsilon(0.003));
        const auto one = measureLoudness({x, std::vector<float>(x.size(), 0.0f)}, sr);
        CHECK(one.integratedLufs == doctest::Approx(-23.01).epsilon(0.003));
        CHECK(one.shortTermMaxLufs == doctest::Approx(-23.01).epsilon(0.003));
        const auto both = measureLoudness({x, x}, sr);
        REQUIRE(both.bandHz.size() > 5);
        CHECK(both.bandDb[5] == doctest::Approx(-23.01).epsilon(0.003));  // 1 kHz の帯域に全部入る
    }
    // fs/4 で位相 45 度: サンプルは ±0.707 だが、本当のピークは 1
    std::vector<float> y(48000);
    for (size_t i = 0; i < y.size(); ++i) y[i] = static_cast<float>(std::sin(kPi * 0.5 * static_cast<double>(i) + kPi * 0.25));
    const auto r = measureLoudness({y}, 48000.0);
    CHECK(r.samplePeakDb == doctest::Approx(-3.01).epsilon(0.01));
    CHECK(std::abs(r.truePeakDb) < 0.3);
}

TEST_CASE("音量: 静かな区間は、積分の LUFS に入らない") {
    auto x = makeSine(48000 * 10, 48000.0, 997.0, 0.1);
    std::fill(x.begin() + 48000 * 5, x.end(), 0.0f);
    CHECK(measureLoudness({x, x}, 48000.0).integratedLufs == doctest::Approx(-20.0).epsilon(0.01));
}

TEST_CASE("段差と連動: 固定ゲインでは動かない。全帯域のコンプは、離れた周波数の小さい音も下げる") {
    std::string err;
    MatrixProcessor m(0.5, 0.0, 0.0, 0.5, 0);
    REQUIRE(m.prepare(48000.0, 512, 2, err));
    CouplingOptions co;
    co.loudHz = 1000.0;
    const auto c0 = measureCoupling(m, co);
    REQUIRE_MESSAGE(c0.ok, c0.error);
    REQUIRE(c0.rows.size() >= 8);
    for (const auto& row : c0.rows) CHECK(std::abs(row.changeDb[0]) < 0.05);
    const auto s0 = measureStep(m, StepOptions{});
    REQUIRE_MESSAGE(s0.ok, s0.error);
    for (const double g : s0.ch[0].attackGainDb) CHECK(g == doctest::Approx(-6.0206).epsilon(0.002));
    CHECK(std::isnan(s0.ch[0].release90Ms));

    DllProcessor comp;
    REQUIRE_MESSAGE(comp.load(FIXTURE_ABI2_COMP_DLL, err), err);
    REQUIRE_MESSAGE(comp.prepare(48000.0, 512, 2, err), err);
    const auto c1 = measureCoupling(comp, co);
    REQUIRE_MESSAGE(c1.ok, c1.error);
    for (const auto& row : c1.rows) CHECK(row.changeDb[0] < -1.0);
    const auto s1 = measureStep(comp, StepOptions{});
    REQUIRE_MESSAGE(s1.ok, s1.error);
    CHECK(s1.ch[0].release63Ms <= s1.ch[0].release90Ms);
    CHECK(s1.ch[0].releaseGainDb.back() > s1.ch[0].attackGainDb.back() + 1.0);
}

TEST_CASE("MCP: WAV を通して音量を出し、書き出す。既にあるファイルには書かない。処理時間も測れる") {
    using presto::Json;
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / (L"presto_dsp_wav_test_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    scope::Wav w;
    w.sampleRate = 44100;
    w.ch.assign(2, makeSine(44100 * 4, 44100.0, 997.0, 0.1));
    std::string err;
    REQUIRE_MESSAGE(scope::writeWav(dir / L"in.wav", w, err), err);

    auto folders = fixtureFolders();
    folders.push_back(dir.wstring());  // WAV は許したフォルダーの中だけ
    scope::McpSession s(folders);
    callMcp(s, "load", Json::makeObject().set("path", FIXTURE_VST3_GAIN), err);
    REQUIRE_MESSAGE(err.empty(), err);
    callMcp(s, "set_param", Json::makeObject().set("values", Json::makeObject().set("Gain", 0.375)), err);
    const Json args = Json::makeObject().set("input", (dir / L"in.wav").string()).set("output", (dir / L"out.wav").string());
    const Json r = callMcp(s, "render_wav", args, err);
    REQUIRE_MESSAGE(err.empty(), err);
    CHECK(r["before"]["integratedLufs"].asNumber() == doctest::Approx(-20.0).epsilon(0.003));
    CHECK(r["after"]["integratedLufs"].asNumber() == doctest::Approx(-26.0).epsilon(0.003));
    scope::Wav o;
    REQUIRE_MESSAGE(scope::readWav(dir / L"out.wav", o, err), err);
    CHECK(o.sampleRate == 44100);
    REQUIRE(o.ch.size() == 2);
    CHECK(o.ch[0].size() == w.ch[0].size());
    callMcp(s, "render_wav", args, err);
    CHECK(err.find("exists") != std::string::npos);

    const Json c = callMcp(s, "measure", Json::makeObject().set("kind", "cost"), err);
    REQUIRE_MESSAGE(err.empty(), err);
    CHECK(c["rows"].array.size() == 10);
    for (const Json& row : c["rows"].array) CHECK(row["loadPercent"].asNumber() < 100.0);
    fs::remove_all(dir, ec);
}

TEST_CASE("MCP のパス: UNC、デバイス、代替データストリーム、制御文字は断る。相対パスはカレントディレクトリから") {
    const scope::guard::PathGuard g({}, L"C:\\work\\proj");
    std::wstring out;
    std::string err;
    for (const char* bad : {R"(\\server\share\a.dll)", "//server/share/a.dll", R"(\/server\share\a.dll)", R"(/\server/a.dll)",
                            R"(\\?\C:\a.dll)", R"(\\?\UNC\server\a.dll)", R"(\\.\pipe\a)", R"(\??\C:\a.dll)", "/??/C:/a.dll",
                            R"(C:\a\file.dll:stream)", "file.dll:stream", "C:a.dll", R"(1:\a.dll)", "a\nb.dll", "C:\\a\\NUL", "",
                            R"(file:\\server\a.dll)"}) {
        CAPTURE(bad);
        err.clear();
        CHECK_FALSE(g.file(bad, out, err));
        CHECK_FALSE(err.empty());
        CHECK_FALSE(g.plugin(bad, out, err));
    }
    CHECK_FALSE(g.file(std::string("C:\\a.dll\0.txt", 13), out, err));
    REQUIRE_MESSAGE(g.file("sub/../a.wav", out, err), err);
    CHECK(out == L"C:\\work\\proj\\a.wav");
    REQUIRE_MESSAGE(g.file(R"(\x\a.wav)", out, err), err);
    CHECK(out == L"C:\\x\\a.wav");

    // リンクの行き先がネットワークなら断る
    bool volume = false;
    for (const wchar_t* bad : {L"\\??\\UNC\\server\\share", L"\\Device\\Mup\\server\\share", L"\\\\server\\share"}) {
        CHECK_FALSE(scope::guard::linkTarget(bad, false, L"C:\\work", out, volume, err));
    }

    // 相対のシンボリックリンクは、親のフォルダーから
    REQUIRE(scope::guard::linkTarget(L"..\\b", true, L"C:\\work\\a", out, volume, err));
    CHECK(out == L"C:\\work\\b");
    // 本物のシンボリックリンク (Windows が最初から持っている All Users -> ProgramData)
    const scope::guard::PathGuard local;
    REQUIRE_MESSAGE(local.file("C:\\Users\\All Users\\a.wav", out, err), err);
    CHECK(scope::guard::isInside(out, L"C:\\ProgramData"));

    CHECK(scope::guard::isInside(L"C:\\Proj\\a.dll", L"c:\\proj"));
    CHECK(scope::guard::isInside(L"C:\\proj\\a.dll", L"C:\\proj\\"));
    CHECK_FALSE(scope::guard::isInside(L"C:\\proj2\\a.dll", L"C:\\proj"));

    const auto a = scope::guard::allowArgs(LR"(x.exe --mcp --allow "C:\a b" --allow D:\c --allow)");
    CHECK(a == std::vector<std::wstring>{L"C:\\a b", L"D:\\c"});
    const scope::guard::PathGuard net({L"\\\\server\\share", L"//server/share"}, L"C:\\");
    CHECK(net.rejected().size() == 2);
}

TEST_CASE("MCP のパス: ドライブの直下、Windows、exe のフォルダーは、カレントディレクトリでも許さない") {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    const std::wstring exeDir = std::filesystem::path(buf).parent_path().wstring();
    GetWindowsDirectoryW(buf, MAX_PATH);
    const std::wstring windows = buf;
    const size_t base = scope::guard::PathGuard({}, L"C:\\").folders().size();  // VST3 のフォルダーだけ
    CHECK(scope::guard::PathGuard({}, windows).folders().size() == base);
    CHECK(scope::guard::PathGuard({}, windows + L"\\System32").folders().size() == base);
    CHECK(scope::guard::PathGuard({}, exeDir).folders().size() == base);
    CHECK(scope::guard::PathGuard({}, std::filesystem::temp_directory_path().wstring()).folders().size() == base + 1);
}

TEST_CASE("MCP のパス: 許したフォルダーの中だけ読み込む。..、似た名前のフォルダー、ジャンクションで外へ出られない") {
    using presto::Json;
    namespace fs = std::filesystem;
    const fs::path base = fs::temp_directory_path() / (L"presto_dsp_guard_test_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(base, ec);
    const fs::path proj = base / L"proj", sibling = base / L"proj2";
    fs::create_directories(proj / L"sub", ec);
    fs::create_directories(sibling, ec);
    REQUIRE(fs::copy_file(FIXTURE_ABI1_DLL, proj / L"in.dll", ec));
    REQUIRE(fs::copy_file(FIXTURE_ABI1_DLL, sibling / L"out.dll", ec));
    REQUIRE(makeJunction(proj / L"escape", sibling));
    REQUIRE(makeJunction(base / L"enter", proj));

    scope::McpSession s({proj.wstring()});
    std::string err;
    for (const fs::path& ok : {proj / L"in.dll", proj / L"sub" / L".." / L"IN.DLL", base / L"enter" / L"in.dll"}) {
        CAPTURE(u8(ok));
        callMcp(s, "load", Json::makeObject().set("path", u8(ok)), err);
        CHECK_MESSAGE(err.empty(), err);
    }
    for (const fs::path& ng : {sibling / L"out.dll", proj / L".." / L"proj2" / L"out.dll", proj / L"escape" / L"out.dll",
                               sibling / L"none.dll"}) {
        CAPTURE(u8(ng));
        callMcp(s, "load", Json::makeObject().set("path", u8(ng)), err);
        CHECK(err.find("--allow") != std::string::npos);
        CHECK(err.find(u8(L"proj")) != std::string::npos);
    }
    callMcp(s, "load", Json::makeObject().set("path", R"(\\server\share\a.dll)"), err);
    CHECK(err == scope::guard::kNetworkError);
    callMcp(s, "load", Json::makeObject().set("path", u8(proj / L"in.dll")), err);
    for (const char* key : {"input", "output"}) {
        Json args = Json::makeObject().set("input", u8(proj / L"none.wav"));
        args.set(key, R"(\\server\share\a.wav)");
        callMcp(s, "render_wav", args, err);
        CHECK(err == scope::guard::kNetworkError);
    }
    // 許したフォルダーがジャンクションでも、行き先で比べる
    const scope::guard::PathGuard viaLink({(base / L"enter").wstring()});
    std::wstring out;
    CHECK_MESSAGE(viaLink.plugin(u8(proj / L"in.dll"), out, err), err);

    // バンドル: 中のジャンクションで外の DLL を読ませない
    const fs::path bundle = proj / L"Gain.vst3";
    fs::create_directories(bundle / L"Contents", ec);
    fs::create_directories(sibling / L"bin", ec);
    REQUIRE(fs::copy_file(FIXTURE_VST3_GAIN, sibling / L"bin" / L"Gain.vst3", ec));
    REQUIRE(makeJunction(bundle / L"Contents" / L"x86_64-win", sibling / L"bin"));
    callMcp(s, "load", Json::makeObject().set("path", u8(bundle)), err);
    CHECK(err.find("junction") != std::string::npos);
    REQUIRE(RemoveDirectoryW((bundle / L"Contents" / L"x86_64-win").c_str()));
    fs::create_directories(bundle / L"Contents" / L"x86_64-win", ec);
    REQUIRE(fs::copy_file(FIXTURE_VST3_GAIN, bundle / L"Contents" / L"x86_64-win" / L"Gain.vst3", ec));
    callMcp(s, "load", Json::makeObject().set("path", u8(bundle)), err);
    CHECK_MESSAGE(err.empty(), err);

    // シンボリックリンク (作れる PC だけ)。行き先の UNC には触らずに断る
    if (CreateSymbolicLinkW((proj / L"net.dll").c_str(), L"\\\\host.invalid\\share\\a.dll", SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        callMcp(s, "load", Json::makeObject().set("path", u8(proj / L"net.dll")), err);
        CHECK(err == scope::guard::kNetworkError);
    } else {
        MESSAGE("シンボリックリンクは作れないので、確かめていない");
    }

    RemoveDirectoryW((proj / L"escape").c_str());
    RemoveDirectoryW((base / L"enter").c_str());
    fs::remove_all(base, ec);
}

TEST_CASE("MCP の WAV: 許したフォルダーの中だけ。書くのは .wav の新しいファイルで、VST3 フォルダーとリンクは通さない") {
    using presto::Json;
    namespace fs = std::filesystem;
    const fs::path base = fs::temp_directory_path() / (L"presto_dsp_wavguard_test_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(base, ec);
    const fs::path proj = base / L"proj", outside = base / L"outside";
    fs::create_directories(proj / L"sub", ec);
    fs::create_directories(outside, ec);
    REQUIRE(makeJunction(proj / L"escape", outside));
    REQUIRE(makeJunction(proj / L"inner", proj / L"sub"));
    REQUIRE(makeJunction(base / L"enter", proj));
    scope::Wav w;
    w.sampleRate = 48000;
    w.ch.assign(1, makeSine(4800, 48000.0, 997.0, 0.1));
    std::string err;
    REQUIRE_MESSAGE(scope::writeWav(proj / L"in.wav", w, err), err);
    REQUIRE_MESSAGE(scope::writeWav(outside / L"out_in.wav", w, err), err);
    // 同じ名前があれば、調べを通った後でも上書きしない
    CHECK_FALSE(scope::writeWav(proj / L"in.wav", w, err));
    CHECK(err.find("exists") != std::string::npos);
    // 作った後の確認で断ったファイルは残さない
    CHECK_FALSE(scope::writeWav(proj / L"no.wav", w, err, [](HANDLE) { return false; }));
    CHECK_FALSE(fs::exists(proj / L"no.wav"));

    scope::McpSession s({proj.wstring(), fs::path(FIXTURE_VST3_GAIN).parent_path().wstring()});
    callMcp(s, "load", Json::makeObject().set("path", FIXTURE_VST3_GAIN), err);
    REQUIRE_MESSAGE(err.empty(), err);
    const auto render = [&](const fs::path& in, const fs::path& out) {
        callMcp(s, "render_wav", Json::makeObject().set("input", u8(in)).set("output", u8(out)), err);
        return err;
    };
    CHECK(render(outside / L"out_in.wav", proj / L"a.wav").find("--allow") != std::string::npos);
    CHECK(render(proj / L"escape" / L"out_in.wav", proj / L"a.wav").find("--allow") != std::string::npos);
    CHECK(render(proj / L"in.wav", outside / L"a.wav").find("--allow") != std::string::npos);
    CHECK(render(proj / L"in.wav", proj / L".." / L"outside" / L"a.wav").find("--allow") != std::string::npos);
    CHECK(render(proj / L"in.wav", proj / L"a.txt").find(".wav") != std::string::npos);
    CHECK(render(proj / L"in.wav", proj / L"a.wav.bat").find(".wav") != std::string::npos);
    CHECK(render(proj / L"in.wav", proj / L"escape" / L"a.wav").find("junction") != std::string::npos);
    CHECK(render(proj / L"in.wav", proj / L"inner" / L"a.wav").find("junction") != std::string::npos);
    CHECK(render(proj / L"in.wav", proj / L"none" / L"a.wav").find("does not exist") != std::string::npos);
    CHECK_FALSE(fs::exists(outside / L"a.wav"));
    CHECK_FALSE(fs::exists(proj / L"sub" / L"a.wav"));
    // 許したフォルダーへ向くリンクからは書ける
    CHECK(render(proj / L"in.wav", base / L"enter" / L"b.WAV").empty());
    CHECK(fs::exists(proj / L"b.WAV"));

    // 標準の VST3 フォルダーは、読めても書けない
    wchar_t common[MAX_PATH]{};
    REQUIRE(GetEnvironmentVariableW(L"CommonProgramFiles", common, MAX_PATH) > 0);
    const fs::path vst3 = fs::path(common) / L"VST3";
    if (fs::is_directory(vst3, ec)) {
        const scope::guard::PathGuard g({proj.wstring()}, proj.wstring());
        std::wstring out;
        CHECK(g.wavInput(u8(vst3 / L"a.wav"), out, err));
        CHECK_FALSE(g.wavOutput(u8(vst3 / L"presto_test_a.wav"), out, err));
        CHECK(err.find("written only") != std::string::npos);
    }

    for (const wchar_t* link : {L"proj\\escape", L"proj\\inner", L"enter"}) RemoveDirectoryW((base / link).c_str());
    fs::remove_all(base, ec);
}

TEST_CASE("作業フォルダー: 前からあるものやリンクは使い回さず、掃除はリンクの行き先を消さない") {
    namespace fs = std::filesystem;
    const fs::path base = fs::temp_directory_path() / (L"presto_dsp_workdir_test_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(base, ec);
    const fs::path keep = base / L"keep", temp = base / L"temp";
    fs::create_directories(keep, ec);
    fs::create_directories(temp / L"presto_dsp_scope_4000000001", ec);
    REQUIRE(fs::copy_file(FIXTURE_ABI1_DLL, keep / L"keep.dll", ec));
    REQUIRE(fs::copy_file(FIXTURE_ABI1_DLL, temp / L"presto_dsp_scope_4000000001" / L"planted.dll", ec));
    REQUIRE(makeJunction(temp / L"presto_dsp_scope_4000000002", keep));

    const fs::path a = detail::makeWorkDir(temp, 4000000001u);
    CHECK(a.filename() == L"presto_dsp_scope_4000000001");
    CHECK(fs::is_empty(a));
    const fs::path b = detail::makeWorkDir(temp, 4000000002u);
    CHECK_FALSE((GetFileAttributesW(b.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT));
    CHECK(fs::is_empty(b));
    CHECK(fs::exists(keep / L"keep.dll"));

    RemoveDirectoryW(b.c_str());
    REQUIRE(makeJunction(temp / L"presto_dsp_scope_4000000002", keep));
    REQUIRE(makeJunction(a / L"nested", keep));
    fs::create_directories(temp / L"presto_dsp_scope_9999999999-1", ec);
    detail::cleanupOrphanWorkDirs(temp);
    CHECK(fs::is_empty(temp));
    CHECK(fs::exists(keep / L"keep.dll"));
    fs::remove_all(base, ec);
}

TEST_CASE("DLL の値を信じない: UTF-8 でない名前、大きすぎる遅延、無限大の範囲") {
    DllProcessor p;
    std::string err;
    REQUIRE_MESSAGE(p.load(FIXTURE_ABI2_HOSTILE_DLL, err), err);
    REQUIRE_MESSAGE(p.prepare(48000.0, 512, 2, err), err);
    CHECK(p.latency() == 1 << 20);
    REQUIRE(p.params().size() == 1);
    CHECK(p.params()[0].name == "a\xEF\xBF\xBD");  // U+FFFD
    REQUIRE_MESSAGE(p.prepare(96000.0, 512, 2, err), err);
    CHECK(p.params().empty());
}

TEST_CASE("WAV の上限: 大きすぎるファイル、大きすぎる標本化周波数、途中で切れたチャンク") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / (L"presto_dsp_wavlimit_test_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    scope::Wav w, o;
    w.sampleRate = scope::kMaxWavRate + 1;
    w.ch.assign(1, std::vector<float>(16, 0.0f));
    std::string err;
    REQUIRE_MESSAGE(scope::writeWav(dir / L"rate.wav", w, err), err);
    CHECK_FALSE(scope::readWav(dir / L"rate.wav", o, err));
    w.sampleRate = 48000;
    REQUIRE_MESSAGE(scope::writeWav(dir / L"cut.wav", w, err), err);
    fs::resize_file(dir / L"cut.wav", 30, ec);  // fmt の途中まで
    CHECK_FALSE(scope::readWav(dir / L"cut.wav", o, err));
    REQUIRE_MESSAGE(scope::writeWav(dir / L"big.wav", w, err), err);
    fs::resize_file(dir / L"big.wav", scope::kMaxWavBytes + 1, ec);
    REQUIRE_FALSE(ec);
    CHECK_FALSE(scope::readWav(dir / L"big.wav", o, err));
    CHECK(err.find("too large") != std::string::npos);
    fs::remove_all(dir, ec);
}
