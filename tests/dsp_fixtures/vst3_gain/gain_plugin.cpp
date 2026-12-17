// テスト用の VST3 プラグイン (DSP スコープの VST3 ホストの確認用)
// パラメーター: ゲイン (dB、-24〜+24)、R を 1 サンプル遅らせる (切り替え)。遅延の申告は 0。
// コンポーネントとコントローラーは別のクラス (別のクラスの接続も確かめるため)。
// 画面: 小さなウィンドウ。クリックすると、ゲインを -12 dB にする (つまみを動かしたときの通知 performEdit の確認用)。
#include <windows.h>

#include <cmath>

#include "base/source/fstreamer.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/vstspeaker.h"
#include "public.sdk/source/common/pluginview.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstaudioeffect.h"
#include "public.sdk/source/vst/vsteditcontroller.h"

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

enum : ParamID { kGain = 0, kDelayR = 1 };
constexpr double kGainMinDb = -24.0;
constexpr double kGainMaxDb = 24.0;

const FUID kProcessorUID(0x5A1B7E01, 0x9C4D4F10, 0xA3E2B7C8, 0x11D2F001);
const FUID kControllerUID(0x5A1B7E02, 0x9C4D4F10, 0xA3E2B7C8, 0x11D2F002);

// ---- 画面 ----
class GainView final : public CPluginView {
public:
    GainView(EditController* c, const ViewRect& r) : CPluginView(&r), ctrl_(c) {}

    void attachedToParent() override {
        static bool registered = false;
        if (!registered) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = &GainView::proc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
            wc.lpszClassName = L"PrestoTestGainView";
            RegisterClassExW(&wc);
            registered = true;
        }
        const ViewRect& r = getRect();
        child_ = CreateWindowExW(0, L"PrestoTestGainView", L"", WS_CHILD | WS_VISIBLE, 0, 0, r.getWidth(), r.getHeight(),
                                 static_cast<HWND>(systemWindow), nullptr, GetModuleHandleW(nullptr), this);
    }
    void removedFromParent() override {
        if (child_) DestroyWindow(child_);
        child_ = nullptr;
    }
    tresult PLUGIN_API onSize(ViewRect* r) override {
        CPluginView::onSize(r);
        if (child_ && r) SetWindowPos(child_, nullptr, 0, 0, r->getWidth(), r->getHeight(), SWP_NOZORDER | SWP_NOACTIVATE);
        return kResultTrue;
    }
    tresult PLUGIN_API canResize() override { return kResultTrue; }
    tresult PLUGIN_API isPlatformTypeSupported(FIDString type) override {
        return std::strcmp(type, kPlatformTypeHWND) == 0 ? kResultTrue : kResultFalse;
    }

private:
    static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
        if (m == WM_NCCREATE) SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
        auto* self = reinterpret_cast<GainView*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (m == WM_PAINT) {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT rc;
            GetClientRect(h, &rc);
            FillRect(dc, &rc, CreateSolidBrush(RGB(40, 90, 140)));
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            const wchar_t* t = L"Presto Test Gain (click = -12 dB)";
            DrawTextW(dc, t, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            EndPaint(h, &ps);
            return 0;
        }
        if (m == WM_LBUTTONDOWN && self && self->ctrl_) {
            const double v = (-12.0 - kGainMinDb) / (kGainMaxDb - kGainMinDb);
            self->ctrl_->beginEdit(kGain);
            self->ctrl_->setParamNormalized(kGain, v);
            self->ctrl_->performEdit(kGain, v);
            self->ctrl_->endEdit(kGain);
            return 0;
        }
        return DefWindowProcW(h, m, w, l);
    }

    EditController* ctrl_;
    HWND child_ = nullptr;
};

// ---- コントローラー ----
class GainController final : public EditController {
public:
    static FUnknown* create(void*) { return static_cast<IEditController*>(new GainController()); }

    tresult PLUGIN_API initialize(FUnknown* context) override {
        const tresult r = EditController::initialize(context);
        if (r != kResultOk) return r;
        auto* g = new RangeParameter(USTRING("Gain"), kGain, USTRING("dB"), kGainMinDb, kGainMaxDb, 0.0, 0,
                                     ParameterInfo::kCanAutomate);
        parameters.addParameter(g);
        parameters.addParameter(USTRING("R Delay"), nullptr, 1, 0.0, ParameterInfo::kCanAutomate, kDelayR);
        return kResultOk;
    }
    IPlugView* PLUGIN_API createView(FIDString name) override {
        if (name && std::strcmp(name, ViewType::kEditor) == 0) {
            ViewRect r(0, 0, 360, 160);
            return new GainView(this, r);
        }
        return nullptr;
    }
};

// ---- プロセッサー ----
class GainProcessor final : public AudioEffect {
public:
    GainProcessor() { setControllerClass(kControllerUID); }
    static FUnknown* create(void*) { return static_cast<IAudioProcessor*>(new GainProcessor()); }

    tresult PLUGIN_API initialize(FUnknown* context) override {
        const tresult r = AudioEffect::initialize(context);
        if (r != kResultOk) return r;
        addAudioInput(USTRING("Stereo In"), SpeakerArr::kStereo);
        addAudioOutput(USTRING("Stereo Out"), SpeakerArr::kStereo);
        return kResultOk;
    }
    tresult PLUGIN_API setBusArrangements(SpeakerArrangement* inputs, int32 numIns, SpeakerArrangement* outputs, int32 numOuts) override {
        if (numIns == 1 && numOuts == 1 && inputs[0] == outputs[0] &&
            (inputs[0] == SpeakerArr::kStereo || inputs[0] == SpeakerArr::kMono))
            return AudioEffect::setBusArrangements(inputs, numIns, outputs, numOuts);
        return kResultFalse;
    }
    tresult PLUGIN_API canProcessSampleSize(int32 s) override { return s == kSample32 ? kResultTrue : kResultFalse; }
    tresult PLUGIN_API setActive(TBool state) override {
        lastR_ = 0.0f;  // 状態を消す
        return AudioEffect::setActive(state);
    }
    uint32 PLUGIN_API getLatencySamples() override { return 0; }

    tresult PLUGIN_API setState(IBStream* s) override {
        IBStreamer st(s, kLittleEndian);
        double g = 0.0;
        int32 d = 0;
        if (!st.readDouble(g) || !st.readInt32(d)) return kResultFalse;
        gainNorm_ = g;
        delayR_ = d != 0;
        return kResultOk;
    }
    tresult PLUGIN_API getState(IBStream* s) override {
        IBStreamer st(s, kLittleEndian);
        st.writeDouble(gainNorm_);
        st.writeInt32(delayR_ ? 1 : 0);
        return kResultOk;
    }

    tresult PLUGIN_API process(ProcessData& data) override {
        if (data.inputParameterChanges) {
            const int32 n = data.inputParameterChanges->getParameterCount();
            for (int32 i = 0; i < n; ++i) {
                IParamValueQueue* q = data.inputParameterChanges->getParameterData(i);
                if (!q) continue;
                const int32 pts = q->getPointCount();
                if (pts <= 0) continue;
                int32 off = 0;
                ParamValue v = 0.0;
                if (q->getPoint(pts - 1, off, v) != kResultTrue) continue;
                if (q->getParameterId() == kGain) gainNorm_ = v;
                else if (q->getParameterId() == kDelayR) delayR_ = v >= 0.5;
            }
        }
        if (data.numSamples <= 0 || data.numInputs < 1 || data.numOutputs < 1) return kResultOk;
        const int32 chIn = data.inputs[0].numChannels;
        const int32 chOut = data.outputs[0].numChannels;
        const float g = static_cast<float>(std::pow(10.0, (kGainMinDb + gainNorm_ * (kGainMaxDb - kGainMinDb)) / 20.0));
        for (int32 c = 0; c < chOut; ++c) {
            const float* in = c < chIn ? data.inputs[0].channelBuffers32[c] : nullptr;
            float* out = data.outputs[0].channelBuffers32[c];
            for (int32 i = 0; i < data.numSamples; ++i) {
                float x = in ? in[i] * g : 0.0f;
                if (c == 1 && delayR_) {
                    const float prev = lastR_;
                    lastR_ = x;
                    x = prev;
                }
                out[i] = x;
            }
        }
        return kResultOk;
    }

private:
    double gainNorm_ = (0.0 - kGainMinDb) / (kGainMaxDb - kGainMinDb);
    bool delayR_ = false;
    float lastR_ = 0.0f;
};

}  // namespace

bool InitModule() { return true; }
bool DeinitModule() { return true; }

BEGIN_FACTORY_DEF("PrestoIDE tests", "https://example.invalid", "mailto:none@example.invalid")
DEF_CLASS2(INLINE_UID_FROM_FUID(kProcessorUID), PClassInfo::kManyInstances, kVstAudioEffectClass, "Presto Test Gain",
           Vst::kDistributable, Vst::PlugType::kFx, "1.0.0", kVstVersionString, GainProcessor::create)
DEF_CLASS2(INLINE_UID_FROM_FUID(kControllerUID), PClassInfo::kManyInstances, kVstComponentControllerClass, "Presto Test Gain Controller",
           0, "", "1.0.0", kVstVersionString, GainController::create)
END_FACTORY
