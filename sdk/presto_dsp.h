// PrestoIDE DSP スコープ ABI ヘッダ (単一ヘッダ / C ABI)
//
// 使い方:
//   1. CMakeLists.txt に add_library(名前 SHARED ソース.cpp) を書く。
//   2. ソースで #include "presto_dsp.h" を読み込み、
//      - コンストラクタ: MyDsp(double sampleRate, int maxFrames, int channels)
//      - 処理関数:       void process(const float* const* in, float* const* out, int frames)
//      を持つクラスを定義して、末尾に PRESTO_DSP_EXPORT(MyDsp) を書く。
//   3. ビルドして DLL を作ると、PrestoIDE の「DSP スコープ」から周波数特性と位相を確認できる。
//
// ABI 2 (任意の追加。クラスにあればそのまま拾い、無ければ既定の動きにする):
//   - パラメーター:  static constexpr presto::dsp::Param kParams[] = {{"freq", "周波数", "Hz", 20, 20000, 1000}, ...};
//                    void setParam(int index, double value);
//                    double getParam(int index) const;
//   - リセット:      void reset();            無ければ、読み込む側が作り直す
//   - 遅延:          int latency() const;     サンプル数。無ければ 0
//   - チャンネル数:  static constexpr int kInChannels = 1; static constexpr int kOutChannels = 1;
//                    無ければ 2 入力 2 出力。1 のときは in[0] / out[0] だけを使う
// ABI 1 だけのクラスも、そのままビルドでき、そのまま読める。
#pragma once

#define PRESTO_DSP_ABI 2

#ifdef __cplusplus
extern "C" {
#endif

// パラメーター 1 つの説明 (C の POD。文字列は UTF-8、終端付き)
typedef struct presto_dsp_param_t {
    char id[32];     // 保存や照合に使う名前 (英数字)
    char name[64];   // 画面に出す名前
    char unit[16];   // 単位 ("Hz"、"dB"、"%" など。無ければ空)
    double min_value;
    double max_value;
    double default_value;
} presto_dsp_param_t;

// 読み込む側 (DSP スコープなど) が GetProcAddress で取得するための関数ポインタ型
// --- ABI 1 (必須) ---
typedef int (*presto_dsp_abi_fn)(void);
typedef void* (*presto_dsp_create_fn)(double sampleRate, int maxFrames, int channels);
typedef void (*presto_dsp_process_fn)(void* s, const float* const* in, float* const* out, int frames);
typedef void (*presto_dsp_destroy_fn)(void* s);
// --- ABI 2 (任意。無ければ ABI 1 として扱う) ---
typedef int (*presto_dsp_param_count_fn)(void* s);
typedef int (*presto_dsp_param_info_fn)(void* s, int index, presto_dsp_param_t* out);  // 成功で 1
typedef void (*presto_dsp_param_set_fn)(void* s, int index, double value);
typedef double (*presto_dsp_param_get_fn)(void* s, int index);
typedef int (*presto_dsp_reset_fn)(void* s);  // 処理した (リセットできた) なら 1、非対応なら 0
typedef int (*presto_dsp_latency_fn)(void* s);
typedef void (*presto_dsp_channels_fn)(int* inputs, int* outputs);

#ifdef __cplusplus
}  // extern "C"
#endif

#if defined(_WIN32)
#define PRESTO_DSP_DLL_EXPORT __declspec(dllexport)
#else
#define PRESTO_DSP_DLL_EXPORT __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <new>

namespace presto::dsp {

// クラスの static constexpr 表に並べるパラメーター 1 つ分
struct Param {
    const char* id;
    const char* name;
    const char* unit;
    double minValue;
    double maxValue;
    double defaultValue;
};

namespace detail {

template <class T>
concept HasParams = requires(T& t, const T& c) {
    std::size(T::kParams);
    { T::kParams[0].id } -> std::convertible_to<const char*>;
    t.setParam(0, 0.0);
    { c.getParam(0) } -> std::convertible_to<double>;
};
template <class T>
concept HasReset = requires(T& t) { t.reset(); };
template <class T>
concept HasLatency = requires(const T& t) {
    { t.latency() } -> std::convertible_to<int>;
};

inline void copyText(char* dst, std::size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    std::size_t n = src ? std::strlen(src) : 0;
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && (static_cast<unsigned char>(src[n]) & 0xC0) == 0x80) --n;  // UTF-8 の途中で切らない
    }
    if (n) std::memcpy(dst, src, n);
    dst[n] = '\0';
}

template <class T>
int paramCount() {
    if constexpr (HasParams<T>)
        return static_cast<int>(std::size(T::kParams));
    else
        return 0;
}

template <class T>
int paramInfo(int index, presto_dsp_param_t* out) {
    if constexpr (HasParams<T>) {
        if (!out || index < 0 || index >= paramCount<T>()) return 0;
        const Param& p = T::kParams[index];
        copyText(out->id, sizeof(out->id), p.id);
        copyText(out->name, sizeof(out->name), p.name);
        copyText(out->unit, sizeof(out->unit), p.unit);
        out->min_value = p.minValue;
        out->max_value = p.maxValue;
        out->default_value = p.defaultValue;
        return 1;
    } else {
        (void)index;
        (void)out;
        return 0;
    }
}

template <class T>
void paramSet(T* s, int index, double value) {
    if constexpr (HasParams<T>) {
        if (!s || index < 0 || index >= paramCount<T>()) return;
        const Param& p = T::kParams[index];
        s->setParam(index, std::clamp(value, p.minValue, p.maxValue));
    } else {
        (void)s;
        (void)index;
        (void)value;
    }
}

template <class T>
double paramGet(const T* s, int index) {
    if constexpr (HasParams<T>) {
        if (!s || index < 0 || index >= paramCount<T>()) return 0.0;
        return s->getParam(index);
    } else {
        (void)s;
        (void)index;
        return 0.0;
    }
}

template <class T>
int resetState(T* s) {
    if constexpr (HasReset<T>) {
        if (!s) return 0;
        s->reset();
        return 1;
    } else {
        (void)s;
        return 0;
    }
}

template <class T>
int latencySamples(const T* s) {
    if constexpr (HasLatency<T>) {
        return s ? static_cast<int>(s->latency()) : 0;
    } else {
        (void)s;
        return 0;
    }
}

template <class T>
void channelCounts(int* inputs, int* outputs) {
    int in = 2;
    int out = 2;
    if constexpr (requires { T::kInChannels; }) in = static_cast<int>(T::kInChannels);
    if constexpr (requires { T::kOutChannels; }) out = static_cast<int>(T::kOutChannels);
    if (inputs) *inputs = std::clamp(in, 1, 2);
    if (outputs) *outputs = std::clamp(out, 1, 2);
}

}  // namespace detail
}  // namespace presto::dsp

// Class(double sampleRate, int maxFrames, int channels) と
// void process(const float* const* in, float* const* out, int frames)
// を持つ C++ クラスから、ABI 1 の 4 つと ABI 2 の任意の 7 つのエクスポート関数を生成する。
#define PRESTO_DSP_EXPORT(Class)                                                                                  \
    extern "C" PRESTO_DSP_DLL_EXPORT int presto_dsp_abi(void) { return PRESTO_DSP_ABI; }                          \
    extern "C" PRESTO_DSP_DLL_EXPORT void* presto_dsp_create(double sampleRate, int maxFrames, int channels) {    \
        return new (std::nothrow) Class(sampleRate, maxFrames, channels);                                         \
    }                                                                                                             \
    extern "C" PRESTO_DSP_DLL_EXPORT void presto_dsp_process(void* s, const float* const* in,                     \
                                                             float* const* out, int frames) {                     \
        if (s) static_cast<Class*>(s)->process(in, out, frames);                                                  \
    }                                                                                                             \
    extern "C" PRESTO_DSP_DLL_EXPORT void presto_dsp_destroy(void* s) { delete static_cast<Class*>(s); }          \
    extern "C" PRESTO_DSP_DLL_EXPORT int presto_dsp_param_count(void*) {                                          \
        return presto::dsp::detail::paramCount<Class>();                                                          \
    }                                                                                                             \
    extern "C" PRESTO_DSP_DLL_EXPORT int presto_dsp_param_info(void*, int index, presto_dsp_param_t* out) {    \
        return presto::dsp::detail::paramInfo<Class>(index, out);                                                 \
    }                                                                                                             \
    extern "C" PRESTO_DSP_DLL_EXPORT void presto_dsp_param_set(void* s, int index, double value) {                \
        presto::dsp::detail::paramSet<Class>(static_cast<Class*>(s), index, value);                               \
    }                                                                                                             \
    extern "C" PRESTO_DSP_DLL_EXPORT double presto_dsp_param_get(void* s, int index) {                            \
        return presto::dsp::detail::paramGet<Class>(static_cast<const Class*>(s), index);                         \
    }                                                                                                             \
    extern "C" PRESTO_DSP_DLL_EXPORT int presto_dsp_reset(void* s) {                                              \
        return presto::dsp::detail::resetState<Class>(static_cast<Class*>(s));                                    \
    }                                                                                                             \
    extern "C" PRESTO_DSP_DLL_EXPORT int presto_dsp_latency(void* s) {                                            \
        return presto::dsp::detail::latencySamples<Class>(static_cast<const Class*>(s));                          \
    }                                                                                                             \
    extern "C" PRESTO_DSP_DLL_EXPORT void presto_dsp_channels(int* inputs, int* outputs) {                        \
        presto::dsp::detail::channelCounts<Class>(inputs, outputs);                                               \
    }
#endif
