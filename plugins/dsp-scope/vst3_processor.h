// VST3 のホスト: Processor の実装 (Vst3Processor) と、プラグインの画面を開くウィンドウ (Vst3Editor)
//
// - 読み込みは DllProcessor と同じく、一時フォルダーへ写してから行う (ビルドの書き込みを妨げないため)
// - プラグインの呼び出しはすべて SEH で守る。落ちても dsp_scope.exe は落ちず、エラーとして画面に出す
// - Vst3Processor は裏スレッド (worker.h) で使う。Vst3Editor は UI スレッドだけで使い、
//   画面用に別のインスタンス (別のコピーの DLL) を持つ。測定用とは状態を共有しないので、順番の問題は起きない
#pragma once

#include <array>
#include <cstring>
#include <functional>
#include <memory>

#include "base/source/fobject.h"
#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/vstspeaker.h"
#include "pluginterfaces/vst/vsttypes.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "processor.h"

namespace dsp_scope {
namespace vst3 {

namespace S = Steinberg;
namespace V = Steinberg::Vst;
namespace fs = std::filesystem;

// SEH で守って呼ぶ。C++ のオブジェクトを持つ関数には __try を書けないので、ここだけに分ける
template <class F>
inline bool sehInvoke(F&& f, DWORD* code) noexcept {
    __try {
        f();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (code) *code = GetExceptionCode();
        return false;
    }
}

template <class F>
inline bool guarded(const char* what, std::string& err, F&& f) {
    DWORD code = 0;
    if (sehInvoke(f, &code)) return true;
    err = std::string(what) + " で例外が発生しました (" + detail::formatWin32Error(code) + ")";
    return false;
}

inline std::string utf16ToUtf8(const S::char16* s) {
    if (!s) return {};
    return detail::wideToUtf8(std::wstring(reinterpret_cast<const wchar_t*>(s)));
}

inline bool isDir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

inline bool hasVst3Ext(const fs::path& p) {
    std::wstring e = p.extension().wstring();
    for (auto& c : e) c = static_cast<wchar_t>(towlower(c));
    return e == L".vst3";
}

// バンドル (フォルダー) のルートを返す。単独のファイルなら空
inline fs::path bundleRootOf(const fs::path& src) {
    if (isDir(src) && hasVst3Ext(src)) return src;
    for (fs::path p = src.parent_path(); !p.empty() && p != p.parent_path(); p = p.parent_path()) {
        if (hasVst3Ext(p) && isDir(p)) return p;
    }
    return {};
}

// ---- ホストが渡すもの ----

// IHostApplication (名前だけ変える。IPlugInterfaceSupport は SDK のものがそのまま答える)
class Host final : public V::HostApplication {
public:
    S::tresult PLUGIN_API getName(V::String128 name) override {
        const wchar_t* t = L"PrestoIDE DSP スコープ";
        size_t i = 0;
        for (; t[i] && i < 127; ++i) name[i] = static_cast<S::char16>(t[i]);
        name[i] = 0;
        return S::kResultTrue;
    }
};

// IComponentHandler: 画面でつまみを動かしたときの通知を受ける (測定用のインスタンスでは何もしない)
class Handler final : public V::IComponentHandler {
public:
    using EditFn = std::function<void(V::ParamID, double)>;
    S::tresult PLUGIN_API queryInterface(const S::TUID iid_, void** obj) override {
        if (S::FUnknownPrivate::iidEqual(iid_, S::FUnknown::iid) || S::FUnknownPrivate::iidEqual(iid_, V::IComponentHandler::iid)) {
            *obj = static_cast<V::IComponentHandler*>(this);
            addRef();
            return S::kResultOk;
        }
        *obj = nullptr;
        return S::kNoInterface;
    }
    S::uint32 PLUGIN_API addRef() override { return ++ref_; }
    S::uint32 PLUGIN_API release() override {
        const S::uint32 r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    S::tresult PLUGIN_API beginEdit(V::ParamID) override { return S::kResultOk; }
    S::tresult PLUGIN_API performEdit(V::ParamID id, V::ParamValue value) override {
        if (onEdit) onEdit(id, value);
        return S::kResultOk;
    }
    S::tresult PLUGIN_API endEdit(V::ParamID) override { return S::kResultOk; }
    S::tresult PLUGIN_API restartComponent(S::int32) override { return S::kResultOk; }

    EditFn onEdit;

private:
    std::atomic<S::uint32> ref_{1};
};

// ---- モジュール (DLL とファクトリー) ----
class Module {
public:
    struct Cls {
        char cid[16]{};
        std::string name;
    };

    ~Module() { close(); }

    bool open(const fs::path& src, std::string& err) {
        close();
        std::error_code ec;
        if (src.empty() || !fs::exists(src, ec)) {
            err = "VST3 ファイルが見つかりません";
            return false;
        }
        const auto& workDir = detail::tempWorkDir();
        if (workDir.empty()) {
            err = "一時フォルダーを作れませんでした";
            return false;
        }
        fs::create_directories(workDir, ec);
        copyDir_ = workDir / (L"vst3_" + std::to_wstring(detail::nextCopySeq()));
        fs::create_directories(copyDir_, ec);

        fs::path dll;
        const fs::path root = bundleRootOf(src);
        if (!root.empty()) {
            const fs::path dst = copyDir_ / root.filename();
            fs::copy(root, dst, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            if (ec) {
                err = "VST3 のバンドルを一時フォルダーへコピーできませんでした";
                cleanup();
                return false;
            }
            const fs::path bin = dst / L"Contents" / L"x86_64-win";
            for (const auto& e : fs::directory_iterator(bin, ec)) {
                if (!e.is_regular_file(ec)) continue;
                std::wstring x = e.path().extension().wstring();
                for (auto& c : x) c = static_cast<wchar_t>(towlower(c));
                if (x == L".vst3" || x == L".dll") {
                    if (dll.empty() || e.path().stem() == root.stem()) dll = e.path();
                }
            }
            if (dll.empty()) {
                err = "バンドルの Contents/x86_64-win に .vst3 が見つかりません";
                cleanup();
                return false;
            }
        } else {
            dll = copyDir_ / src.filename();
            if (!CopyFileW(src.c_str(), dll.c_str(), FALSE)) {
                err = "VST3 を一時フォルダーへコピーできませんでした (エラー " + detail::formatWin32Error(GetLastError()) + ")";
                cleanup();
                return false;
            }
        }
        // 見ている間はビルドで元のファイルを書き換えられるように、写しの方を読む。DLL の依存は写しの隣から探す
        mod_ = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!mod_) {
            err = "VST3 を読み込めませんでした (エラー " + detail::formatWin32Error(GetLastError()) + "。64 ビット用か確かめてください)";
            cleanup();
            return false;
        }
        using InitFn = bool(PLUGIN_API*)();
        using GetFactoryFn = S::IPluginFactory*(PLUGIN_API*)();
        auto initFn = reinterpret_cast<InitFn>(GetProcAddress(mod_, "InitDll"));
        exitFn_ = reinterpret_cast<InitFn>(GetProcAddress(mod_, "ExitDll"));
        auto getFactory = reinterpret_cast<GetFactoryFn>(GetProcAddress(mod_, "GetPluginFactory"));
        if (!getFactory) {
            err = "GetPluginFactory が見つかりません (VST3 ではないようです)";
            close();
            return false;
        }
        if (initFn) {
            bool ok = true;
            if (!guarded("InitDll", err, [&] { ok = initFn(); })) {
                mod_ = nullptr;  // 状態が分からないので解放しない
                cleanup();
                return false;
            }
            if (!ok) {
                err = "InitDll が失敗しました";
                exitFn_ = nullptr;
                close();
                return false;
            }
            inited_ = true;
        }
        if (!guarded("GetPluginFactory", err, [&] { factory_ = getFactory(); })) {
            factory_ = nullptr;
            return false;
        }
        if (!factory_) {
            err = "GetPluginFactory が nullptr を返しました";
            close();
            return false;
        }
        bool ok = true;
        if (!guarded("ファクトリーの読み取り", err, [&] { ok = readClasses(); })) return false;
        (void)ok;
        if (classes.empty()) {
            err = "Audio Module Class (kVstAudioEffectClass) が見つかりません";
            close();
            return false;
        }
        return true;
    }

    void close() {
        classes.clear();
        std::string ignore;
        if (factory_) {
            auto* f = factory_;
            factory_ = nullptr;
            guarded("ファクトリーの解放", ignore, [&] { f->release(); });
        }
        if (mod_) {
            if (inited_ && exitFn_) {
                auto fn = exitFn_;
                guarded("ExitDll", ignore, [&] { fn(); });
            }
            FreeLibrary(mod_);
            mod_ = nullptr;
        }
        inited_ = false;
        exitFn_ = nullptr;
        cleanup();
    }

    S::IPluginFactory* factory() const { return factory_; }
    bool loaded() const { return factory_ != nullptr; }

    std::vector<Cls> classes;  // Audio Module Class だけ

private:
    bool readClasses() {
        const S::int32 n = factory_->countClasses();
        for (S::int32 i = 0; i < n; ++i) {
            S::PClassInfo info;
            if (factory_->getClassInfo(i, &info) != S::kResultOk) continue;
            if (std::strcmp(info.category, kVstAudioEffectClass) != 0) continue;
            Cls c;
            std::memcpy(c.cid, info.cid, 16);
            info.name[sizeof(info.name) - 1] = '\0';
            c.name = detail::validUtf8(info.name);
            classes.push_back(std::move(c));
        }
        return true;
    }

    void cleanup() {
        if (!copyDir_.empty()) {
            std::error_code ec;
            fs::remove_all(copyDir_, ec);
            copyDir_.clear();
        }
    }

    HMODULE mod_ = nullptr;
    S::IPluginFactory* factory_ = nullptr;
    bool (PLUGIN_API* exitFn_)() = nullptr;
    bool inited_ = false;
    fs::path copyDir_;
};

// ---- Processor ----
class Vst3Processor final : public Processor {
public:
    Vst3Processor() : changes_(64), outChanges_(64) {}
    ~Vst3Processor() override { unload(); }
    Vst3Processor(const Vst3Processor&) = delete;
    Vst3Processor& operator=(const Vst3Processor&) = delete;

    // ファイルを写して読み込み、ファクトリーのクラス一覧を取る (プラグインのインスタンスはまだ作らない)
    bool load(const fs::path& path, std::string& err) {
        unload();
        if (!module_.open(path, err)) return false;
        name_ = detail::wideToUtf8(path.stem().wstring());
        return true;
    }

    // Audio Module Class の名前 (複数あれば選べる)
    std::vector<std::string> classNames() const {
        std::vector<std::string> out;
        for (const auto& c : module_.classes) out.push_back(c.name);
        return out;
    }

    // コンポーネントとコントローラーを作り、つなぐ。バスの構成とパラメーターの一覧がここで決まる
    bool instantiate(int classIndex, std::string& err) {
        destroyInstance();
        if (!module_.loaded()) {
            err = "VST3 が読み込まれていません";
            return false;
        }
        if (classIndex < 0 || static_cast<size_t>(classIndex) >= module_.classes.size()) classIndex = 0;
        const auto& cls = module_.classes[static_cast<size_t>(classIndex)];
        className_ = cls.name;

        host_ = new Host();
        handler_ = new Handler();
        bool ok = true;
        if (!guarded("コンポーネントの作成", err, [&] { ok = createInstance(cls, err); })) {
            destroyInstance();
            return false;
        }
        if (!ok) {
            destroyInstance();
            return false;
        }
        if (!guarded("バスとパラメーターの読み取り", err, [&] { ok = setupBuses(err); })) {
            destroyInstance();
            return false;
        }
        if (!ok) {
            destroyInstance();
            return false;
        }
        guarded("パラメーターの読み取り", err, [&] { queryParams(); });
        return true;
    }

    void unload() {
        destroyInstance();
        module_.close();
        params_.clear();
    }

    bool prepare(double sr, int maxFrames, int /*ch*/, std::string& err) override {
        if (!comp_ || !proc_) {
            err = "VST3 のインスタンスが作られていません";
            return false;
        }
        bool ok = true;
        if (!guarded("setupProcessing", err, [&] { ok = doPrepare(sr, maxFrames, err); })) {
            return false;
        }
        if (!ok) return false;
        requeueAll();
        return true;
    }

    bool process(const float* const* in, float* const* out, int frames, std::string& err) override {
        if (!proc_ || !processing_) {
            err = "VST3 の処理が始まっていません";
            return false;
        }
        int off = 0;
        while (off < frames) {
            const int n = std::min(frames - off, maxFrames_);
            for (int c = 0; c < inCh_; ++c) inPtr_[static_cast<size_t>(c)] = const_cast<float*>(in[c]) + off;
            for (int c = 0; c < outCh_; ++c) outPtr_[static_cast<size_t>(c)] = out[c] + off;
            for (auto& b : inBus_) {
                if (b.numChannels > 0) b.channelBuffers32 = inPtr_.data();
            }
            for (auto& b : outBus_) {
                if (b.numChannels > 0) b.channelBuffers32 = outPtr_.data();
            }
            V::ProcessData data{};
            data.processMode = V::kRealtime;
            data.symbolicSampleSize = V::kSample32;
            data.numSamples = n;
            data.numInputs = static_cast<S::int32>(inBus_.size());
            data.numOutputs = static_cast<S::int32>(outBus_.size());
            data.inputs = inBus_.data();
            data.outputs = outBus_.data();
            data.inputParameterChanges = &changes_;
            data.outputParameterChanges = &outChanges_;
            data.inputEvents = nullptr;
            data.outputEvents = nullptr;
            data.processContext = &ctx_;
            ctx_.projectTimeSamples = ctx_.continousTimeSamples;
            auto* p = proc_;
            if (!guarded("IAudioProcessor::process", err, [&] { p->process(data); })) return false;
            changes_.clearQueue();
            outChanges_.clearQueue();
            ctx_.continousTimeSamples += n;
            off += n;
        }
        return true;
    }

    std::string name() const override { return className_.empty() ? name_ : className_; }
    int abiVersion() const override { return 3; }
    int inputChannels() const override { return inCh_; }
    int outputChannels() const override { return outCh_; }
    const std::vector<ParamInfo>& params() const override { return params_; }

    bool setParam(int index, double value, std::string& err) override {
        if (!ctrl_ || index < 0 || static_cast<size_t>(index) >= params_.size()) {
            err = "パラメーターを設定できません";
            return false;
        }
        const size_t i = static_cast<size_t>(index);
        value = std::clamp(value, 0.0, 1.0);
        if (steps_[i] > 0) value = std::round(value * steps_[i]) / steps_[i];
        const V::ParamID id = ids_[i];
        auto* c = ctrl_;
        if (!guarded("setParamNormalized", err, [&] { c->setParamNormalized(id, value); })) return false;
        queue(id, value);
        cache_[i] = value;
        return true;
    }

    double getParam(int index) const override {
        if (!ctrl_ || index < 0 || static_cast<size_t>(index) >= params_.size()) return 0.0;
        double v = 0.0;
        const V::ParamID id = ids_[static_cast<size_t>(index)];
        auto* c = ctrl_;
        std::string ignore;
        if (!guarded("getParamNormalized", ignore, [&] { v = c->getParamNormalized(id); })) return 0.0;
        return v;
    }

    std::string paramDisplay(int index, double value) override {
        if (!ctrl_ || index < 0 || static_cast<size_t>(index) >= params_.size()) return {};
        V::String128 buf{};
        const V::ParamID id = ids_[static_cast<size_t>(index)];
        auto* c = ctrl_;
        std::string ignore;
        bool ok = false;
        if (!guarded("getParamStringByValue", ignore, [&] { ok = c->getParamStringByValue(id, value, buf) == S::kResultOk; }) || !ok)
            return {};
        buf[127] = 0;  // 終わりの 0 がなくても、配列の外を読まない
        return utf16ToUtf8(buf);
    }

    bool reset(std::string& err) override {
        if (!comp_ || !proc_) {
            err = "VST3 のインスタンスが作られていません";
            return false;
        }
        bool ok = true;
        if (!guarded("リセット (setActive)", err, [&] { ok = doReset(err); })) return false;
        if (!ok) return false;
        requeueAll();
        return true;
    }

    int latency() const override { return latency_; }
    int optionalExportCount() const override { return -1; }
    bool hasResetExport() const override { return true; }

    std::string loadSummary() const override {
        return "VST3（ファクトリーを読み、クラス「" + className_ + "」のコンポーネントとコントローラーを作成。" +
               (singleComponent_ ? "コンポーネントとコントローラーは同じクラス" : "コンポーネントとコントローラーは別のクラス") + "）";
    }

    // ---- 画面 (Vst3Editor) 用 ----
    V::IEditController* controller() const { return ctrl_; }
    Handler* handler() const { return handler_; }
    bool hasController() const { return ctrl_ != nullptr; }
    // ParamInfo の番号から、プラグインの ParamID を引く
    V::ParamID paramIdAt(size_t i) const { return ids_[i]; }

    // 画面を開くための準備だけをする (測定はしない)。コンポーネントを有効にしておく
    bool activateForEditor(std::string& err) {
        if (!comp_) return false;
        if (!guarded("setActive", err, [&] { comp_->setActive(true); })) return false;
        active_ = true;
        return true;
    }

private:
    void queue(V::ParamID id, double value) {
        S::int32 idx = 0;
        if (auto* q = changes_.addParameterData(id, idx)) {
            S::int32 pt = 0;
            q->addPoint(0, value, pt);
        }
    }

    // reset や prepare のあとにも、今のパラメーターの値をプラグインへ渡し直す
    void requeueAll() {
        for (size_t i = 0; i < params_.size(); ++i) queue(ids_[i], cache_[i]);
    }

    bool createInstance(const Module::Cls& cls, std::string& err) {
        auto* factory = module_.factory();
        S::IPluginFactory3* f3 = nullptr;
        if (factory->queryInterface(S::IPluginFactory3::iid, reinterpret_cast<void**>(&f3)) == S::kResultOk && f3) {
            f3->setHostContext(host_);
            f3->release();
        }
        void* obj = nullptr;
        if (factory->createInstance(cls.cid, V::IComponent::iid, &obj) != S::kResultOk || !obj) {
            err = "コンポーネントを作成できませんでした";
            return false;
        }
        comp_ = static_cast<V::IComponent*>(obj);
        if (comp_->initialize(host_) != S::kResultOk) {
            err = "コンポーネントの initialize が失敗しました";
            return false;
        }
        initializedComp_ = true;

        // コントローラー: 同じクラスなら queryInterface、別のクラスなら ID を聞いて作る
        void* c = nullptr;
        if (comp_->queryInterface(V::IEditController::iid, &c) == S::kResultOk && c) {
            ctrl_ = static_cast<V::IEditController*>(c);
            singleComponent_ = true;
        } else {
            S::TUID cid{};
            if (comp_->getControllerClassId(cid) == S::kResultOk) {
                void* o2 = nullptr;
                if (factory->createInstance(cid, V::IEditController::iid, &o2) == S::kResultOk && o2) {
                    ctrl_ = static_cast<V::IEditController*>(o2);
                    if (ctrl_->initialize(host_) != S::kResultOk) {
                        err = "コントローラーの initialize が失敗しました";
                        return false;
                    }
                    initializedCtrl_ = true;
                }
            }
            singleComponent_ = false;
        }
        if (!ctrl_) {
            err = "コントローラー (IEditController) を作成できませんでした";
            return false;
        }

        // 接続 (IConnectionPoint)
        V::IConnectionPoint* cpComp = nullptr;
        V::IConnectionPoint* cpCtrl = nullptr;
        comp_->queryInterface(V::IConnectionPoint::iid, reinterpret_cast<void**>(&cpComp));
        ctrl_->queryInterface(V::IConnectionPoint::iid, reinterpret_cast<void**>(&cpCtrl));
        if (cpComp && cpCtrl && cpComp != cpCtrl) {
            cpComp->connect(cpCtrl);
            cpCtrl->connect(cpComp);
            cpComp_ = cpComp;
            cpCtrl_ = cpCtrl;
        } else {
            if (cpComp) cpComp->release();
            if (cpCtrl) cpCtrl->release();
        }

        if (!singleComponent_) {
            // コンポーネントの状態をコントローラーへ渡す (初期値をそろえる。失敗してもよい)
            S::IPtr<S::MemoryStream> stream = S::owned(new S::MemoryStream());
            if (comp_->getState(stream) == S::kResultOk) {
                S::int64 pos = 0;
                stream->seek(0, S::IBStream::kIBSeekSet, &pos);
                ctrl_->setComponentState(stream);
            }
        }
        ctrl_->setComponentHandler(handler_);

        if (comp_->queryInterface(V::IAudioProcessor::iid, &obj) != S::kResultOk || !obj) {
            err = "IAudioProcessor を取得できませんでした";
            return false;
        }
        proc_ = static_cast<V::IAudioProcessor*>(obj);
        if (proc_->canProcessSampleSize(V::kSample32) != S::kResultTrue) {
            err = "32 ビット float の処理に対応していません";
            return false;
        }
        return true;
    }

    static int channelsOf(V::SpeakerArrangement a) { return V::SpeakerArr::getChannelCount(a); }

    // メインの入出力バス (0 番) を有効にし、サイドチェインなどは無効にする。1ch か 2ch にそろえる
    bool setupBuses(std::string& err) {
        const S::int32 nIn = comp_->getBusCount(V::kAudio, V::kInput);
        const S::int32 nOut = comp_->getBusCount(V::kAudio, V::kOutput);
        if (nOut < 1) {
            err = "オーディオの出力バスがありません";
            return false;
        }
        std::vector<V::SpeakerArrangement> ins(static_cast<size_t>(std::max(nIn, 0))), outs(static_cast<size_t>(nOut));
        for (S::int32 i = 0; i < nIn; ++i) proc_->getBusArrangement(V::kInput, i, ins[static_cast<size_t>(i)]);
        for (S::int32 i = 0; i < nOut; ++i) proc_->getBusArrangement(V::kOutput, i, outs[static_cast<size_t>(i)]);
        auto okCh = [](V::SpeakerArrangement a) {
            const int c = V::SpeakerArr::getChannelCount(a);
            return c == 1 || c == 2;
        };
        if ((nIn > 0 && !okCh(ins[0])) || !okCh(outs[0])) {
            if (nIn > 0) ins[0] = V::SpeakerArr::kStereo;
            outs[0] = V::SpeakerArr::kStereo;
            proc_->setBusArrangements(ins.empty() ? nullptr : ins.data(), nIn, outs.data(), nOut);
            for (S::int32 i = 0; i < nIn; ++i) proc_->getBusArrangement(V::kInput, i, ins[static_cast<size_t>(i)]);
            for (S::int32 i = 0; i < nOut; ++i) proc_->getBusArrangement(V::kOutput, i, outs[static_cast<size_t>(i)]);
            if ((nIn > 0 && !okCh(ins[0])) || !okCh(outs[0])) {
                err = "メインの入出力を 1ch か 2ch にできませんでした";
                return false;
            }
        }
        for (S::int32 i = 0; i < nIn; ++i) comp_->activateBus(V::kAudio, V::kInput, i, i == 0);
        for (S::int32 i = 0; i < nOut; ++i) comp_->activateBus(V::kAudio, V::kOutput, i, i == 0);
        inCh_ = nIn > 0 ? channelsOf(ins[0]) : 0;
        outCh_ = channelsOf(outs[0]);
        // 入力のないプラグイン (シンセなど) は、入力 1ch として無音を入れる
        const int nInBuses = nIn;
        inBus_.assign(static_cast<size_t>(nInBuses), V::AudioBusBuffers{});
        outBus_.assign(static_cast<size_t>(nOut), V::AudioBusBuffers{});
        if (nInBuses > 0) inBus_[0].numChannels = inCh_;
        outBus_[0].numChannels = outCh_;
        inPtr_.assign(2, nullptr);
        outPtr_.assign(2, nullptr);
        if (inCh_ < 1) {
            err = "オーディオの入力がないプラグインは測れません";
            return false;
        }
        return true;
    }

    void queryParams() {
        params_.clear();
        ids_.clear();
        steps_.clear();
        cache_.clear();
        if (!ctrl_) return;
        const S::int32 n = ctrl_->getParameterCount();
        for (S::int32 i = 0; i < n && params_.size() < 512; ++i) {
            V::ParameterInfo pi{};
            if (ctrl_->getParameterInfo(i, pi) != S::kResultOk) continue;
            if (pi.flags & (V::ParameterInfo::kIsReadOnly | V::ParameterInfo::kIsHidden | V::ParameterInfo::kIsProgramChange |
                            V::ParameterInfo::kIsBypass))
                continue;
            pi.title[127] = 0;
            pi.units[127] = 0;
            ParamInfo info;
            info.id = std::to_string(pi.id);
            info.name = utf16ToUtf8(pi.title);
            info.unit = utf16ToUtf8(pi.units);
            info.minValue = 0.0;
            info.maxValue = 1.0;
            info.defaultValue = pi.defaultNormalizedValue;
            info.stepCount = pi.stepCount;
            params_.push_back(std::move(info));
            ids_.push_back(pi.id);
            steps_.push_back(pi.stepCount);
            cache_.push_back(ctrl_->getParamNormalized(pi.id));
        }
    }

    bool doPrepare(double sr, int maxFrames, std::string& err) {
        if (processing_) {
            proc_->setProcessing(false);
            processing_ = false;
        }
        if (active_) {
            comp_->setActive(false);
            active_ = false;
        }
        maxFrames_ = std::max(1, maxFrames);
        V::ProcessSetup setup{};
        setup.processMode = V::kRealtime;
        setup.symbolicSampleSize = V::kSample32;
        setup.maxSamplesPerBlock = maxFrames_;
        setup.sampleRate = sr;
        if (proc_->setupProcessing(setup) != S::kResultOk) {
            err = "setupProcessing が失敗しました (" + std::to_string(static_cast<int>(sr)) + " Hz、最大 " + std::to_string(maxFrames_) + " サンプル)";
            return false;
        }
        if (comp_->setActive(true) != S::kResultOk) {
            err = "setActive(true) が失敗しました";
            return false;
        }
        active_ = true;
        proc_->setProcessing(true);  // 未対応 (kNotImplemented) でもよい
        processing_ = true;
        latency_ = static_cast<int>(std::min<S::uint32>(proc_->getLatencySamples(), 1u << 20));
        ctx_ = V::ProcessContext{};
        ctx_.state = V::ProcessContext::kPlaying | V::ProcessContext::kTempoValid | V::ProcessContext::kTimeSigValid;
        ctx_.sampleRate = sr;
        ctx_.tempo = 120.0;
        ctx_.timeSigNumerator = 4;
        ctx_.timeSigDenominator = 4;
        return true;
    }

    bool doReset(std::string& err) {
        if (processing_) proc_->setProcessing(false);
        if (active_) comp_->setActive(false);
        active_ = false;
        processing_ = false;
        if (comp_->setActive(true) != S::kResultOk) {
            err = "setActive(true) が失敗しました";
            return false;
        }
        active_ = true;
        proc_->setProcessing(true);
        processing_ = true;
        ctx_.continousTimeSamples = 0;
        return true;
    }

    void teardown() {
        if (processing_ && proc_) proc_->setProcessing(false);
        processing_ = false;
        if (active_ && comp_) comp_->setActive(false);
        active_ = false;
        if (cpComp_ && cpCtrl_) {
            cpComp_->disconnect(cpCtrl_);
            cpCtrl_->disconnect(cpComp_);
        }
        if (ctrl_) ctrl_->setComponentHandler(nullptr);
        if (proc_) proc_->release();
        proc_ = nullptr;
        if (cpComp_) cpComp_->release();
        if (cpCtrl_) cpCtrl_->release();
        cpComp_ = cpCtrl_ = nullptr;
        if (ctrl_) {
            if (initializedCtrl_) ctrl_->terminate();
            ctrl_->release();
        }
        ctrl_ = nullptr;
        initializedCtrl_ = false;
        if (comp_) {
            if (initializedComp_) comp_->terminate();
            comp_->release();
        }
        comp_ = nullptr;
        initializedComp_ = false;
    }

    void destroyInstance() {
        if (handler_) handler_->onEdit = nullptr;
        std::string ignore;
        guarded("終了処理", ignore, [&] { teardown(); });
        // 状態が分からなくなっていても、ホスト側のオブジェクトは手放す
        comp_ = nullptr;
        ctrl_ = nullptr;
        proc_ = nullptr;
        if (handler_) {
            handler_->release();
            handler_ = nullptr;
        }
        if (host_) {
            host_->release();
            host_ = nullptr;
        }
        inBus_.clear();
        outBus_.clear();
        latency_ = 0;
        inCh_ = outCh_ = 2;
    }

    Module module_;
    Host* host_ = nullptr;
    Handler* handler_ = nullptr;
    V::IComponent* comp_ = nullptr;
    V::IEditController* ctrl_ = nullptr;
    V::IAudioProcessor* proc_ = nullptr;
    V::IConnectionPoint* cpComp_ = nullptr;
    V::IConnectionPoint* cpCtrl_ = nullptr;
    bool singleComponent_ = false;
    bool initializedComp_ = false;
    bool initializedCtrl_ = false;
    bool active_ = false;
    bool processing_ = false;
    std::string name_;
    std::string className_;
    int inCh_ = 2;
    int outCh_ = 2;
    int latency_ = 0;
    int maxFrames_ = 512;
    std::vector<V::AudioBusBuffers> inBus_, outBus_;
    std::vector<float*> inPtr_, outPtr_;
    V::ParameterChanges changes_, outChanges_;
    V::ProcessContext ctx_{};
    std::vector<ParamInfo> params_;
    std::vector<V::ParamID> ids_;
    std::vector<int> steps_;
    std::vector<double> cache_;
};

// ---- プラグインの画面 ----
// DSP スコープのウィンドウが持ち主の、別の最上位ウィンドウにプラグインの IPlugView を載せる。UI スレッドだけで使う
class Vst3Editor final : public S::IPlugFrame {
public:
    using EditFn = std::function<void(const std::string& id, double value)>;
    // ウィンドウの × が押されたとき、持ち主のウィンドウへ post する (UI スレッドで close() を呼んでもらう)
    static constexpr UINT kMsgClosed = WM_APP + 77;

    Vst3Editor() = default;
    ~Vst3Editor() { close(); }
    Vst3Editor(const Vst3Editor&) = delete;
    Vst3Editor& operator=(const Vst3Editor&) = delete;

    bool isOpen() const { return hwnd_ != nullptr; }
    HWND hwnd() const { return hwnd_; }
    const fs::path& path() const { return path_; }

    // background が true なら、ウィンドウを前面に出さず最背面に置く (画面テスト用)
    bool open(HWND owner, const fs::path& path, int classIndex, EditFn onEdit, bool background, std::string& err) {
        close();
        owner_ = owner;
        if (!proc_.load(path, err)) return false;
        if (!proc_.instantiate(classIndex, err)) {
            proc_.unload();
            return false;
        }
        proc_.activateForEditor(err);
        err.clear();
        auto* ctrl = proc_.controller();
        if (!ctrl) {
            err = "コントローラーがないため、画面を開けません";
            proc_.unload();
            return false;
        }
        onEdit_ = std::move(onEdit);
        if (auto* h = proc_.handler()) {
            h->onEdit = [this](V::ParamID id, double v) {
                if (onEdit_) onEdit_(std::to_string(id), v);
            };
        }
        bool ok = true;
        if (!guarded("createView", err, [&] { ok = createView(ctrl, owner, background, err); })) {
            destroyView();
            proc_.unload();
            return false;
        }
        if (!ok) {
            destroyView();
            proc_.unload();
            return false;
        }
        path_ = path;
        return true;
    }

    void close() {
        if (!hwnd_ && !view_) {
            if (proc_.hasController()) proc_.unload();
            return;
        }
        std::string ignore;
        guarded("画面の終了", ignore, [&] { destroyViewImpl(); });
        proc_.unload();
        path_.clear();
    }

    // 右の欄でつまみを動かしたときに、プラグインの画面にも反映する
    void setParam(const std::string& id, double normalized) {
        if (!view_ || !proc_.controller()) return;
        const V::ParamID pid = static_cast<V::ParamID>(std::strtoul(id.c_str(), nullptr, 10));
        auto* c = proc_.controller();
        std::string ignore;
        guarded("setParamNormalized", ignore, [&] { c->setParamNormalized(pid, normalized); });
    }

    // ---- IPlugFrame ----
    S::tresult PLUGIN_API queryInterface(const S::TUID iid_, void** obj) override {
        if (S::FUnknownPrivate::iidEqual(iid_, S::FUnknown::iid) || S::FUnknownPrivate::iidEqual(iid_, S::IPlugFrame::iid)) {
            *obj = static_cast<S::IPlugFrame*>(this);
            return S::kResultOk;
        }
        *obj = nullptr;
        return S::kNoInterface;
    }
    S::uint32 PLUGIN_API addRef() override { return 1000; }  // 寿命はこのクラスが持つ
    S::uint32 PLUGIN_API release() override { return 1000; }
    S::tresult PLUGIN_API resizeView(S::IPlugView* view, S::ViewRect* r) override {
        if (!hwnd_ || !r) return S::kResultFalse;
        resizing_ = true;
        const SIZE sz = outerSize(r->getWidth(), r->getHeight());
        SetWindowPos(hwnd_, nullptr, 0, 0, sz.cx, sz.cy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        resizing_ = false;
        if (view) {
            S::ViewRect cr = *r;
            view->onSize(&cr);
        }
        return S::kResultOk;
    }

private:
    static constexpr const wchar_t* kClass = L"PrestoDspVst3Editor";

    SIZE outerSize(int w, int h) const {
        RECT rc{0, 0, w, h};
        AdjustWindowRectEx(&rc, static_cast<DWORD>(GetWindowLongW(hwnd_, GWL_STYLE)), FALSE, 0);
        return SIZE{rc.right - rc.left, rc.bottom - rc.top};
    }

    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<Vst3Editor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        switch (msg) {
            case WM_NCCREATE: {
                auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
                break;
            }
            case WM_SIZE:
                if (self && self->view_ && !self->resizing_ && wp != SIZE_MINIMIZED) {
                    RECT rc{};
                    GetClientRect(hwnd, &rc);
                    S::ViewRect vr(0, 0, rc.right, rc.bottom);
                    std::string ignore;
                    auto* v = self->view_;
                    guarded("onSize", ignore, [&] { v->onSize(&vr); });
                }
                return 0;
            case WM_CLOSE:
                // ウィンドウの × で閉じる。プラグインの後始末は、ウィンドウの持ち主 (main) が kMsgClosed を受けて close() で行う
                ShowWindow(hwnd, SW_HIDE);
                if (self && self->owner_) PostMessageW(self->owner_, kMsgClosed, 0, 0);
                return 0;
            default: break;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    static void registerClass() {
        static bool done = false;
        if (done) return;
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = wndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
        done = true;
    }

    bool createView(V::IEditController* ctrl, HWND owner, bool background, std::string& err) {
        view_ = ctrl->createView(V::ViewType::kEditor);
        if (!view_) {
            err = "このプラグインは画面 (IPlugView) を持っていません";
            return false;
        }
        if (view_->isPlatformTypeSupported(S::kPlatformTypeHWND) != S::kResultTrue) {
            err = "このプラグインの画面は HWND に対応していません";
            return false;
        }
        view_->setFrame(this);
        S::ViewRect r;
        if (view_->getSize(&r) != S::kResultOk || r.getWidth() <= 0 || r.getHeight() <= 0) r = S::ViewRect(0, 0, 640, 480);
        const bool canResize = view_->canResize() == S::kResultTrue;
        DWORD style = WS_OVERLAPPEDWINDOW;
        if (!canResize) style &= ~static_cast<DWORD>(WS_THICKFRAME | WS_MAXIMIZEBOX);
        RECT rc{0, 0, r.getWidth(), r.getHeight()};
        AdjustWindowRectEx(&rc, style, FALSE, 0);
        registerClass();
        hwnd_ = CreateWindowExW(0, kClass, L"プラグインの画面", style, CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top, owner,
                                nullptr, GetModuleHandleW(nullptr), this);
        if (!hwnd_) {
            err = "プラグインの画面のウィンドウを作れませんでした";
            return false;
        }
        if (view_->attached(hwnd_, S::kPlatformTypeHWND) != S::kResultOk) {
            err = "プラグインの画面をウィンドウに取り付けられませんでした";
            return false;
        }
        {
            // ウィンドウの題: プラグインの名前
            const std::string n = proc_.name();
            const int len = MultiByteToWideChar(CP_UTF8, 0, n.c_str(), -1, nullptr, 0);
            if (len > 1) {
                std::wstring t(static_cast<size_t>(len), L'\0');
                MultiByteToWideChar(CP_UTF8, 0, n.c_str(), -1, t.data(), len);
                t.resize(static_cast<size_t>(len) - 1);
                SetWindowTextW(hwnd_, (t + L" - プラグインの画面").c_str());
            }
        }
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        if (background) SetWindowPos(hwnd_, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return true;
    }

    void destroyViewImpl() {
        if (view_) {
            view_->removed();
            view_->setFrame(nullptr);
            view_->release();
            view_ = nullptr;
        }
        if (hwnd_) {
            HWND h = hwnd_;
            hwnd_ = nullptr;
            SetWindowLongPtrW(h, GWLP_USERDATA, 0);
            DestroyWindow(h);
        }
    }

    void destroyView() {
        std::string ignore;
        guarded("画面の終了", ignore, [&] { destroyViewImpl(); });
        view_ = nullptr;
        if (hwnd_) {
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
    }

    Vst3Processor proc_;
    S::IPlugView* view_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND owner_ = nullptr;
    bool resizing_ = false;
    EditFn onEdit_;
    fs::path path_;
};

}  // namespace vst3
}  // namespace dsp_scope
