// テスト用の DLL (ABI 2)。画面や MCP が信じてはいけない値を返す: UTF-8 でない名前、大きすぎる遅延、
// 96 kHz で作ると無限大の範囲。音は素通し
#include <climits>
#include <limits>

#include "presto_dsp.h"

namespace {

bool g_infinite = false;

}  // namespace

extern "C" {
__declspec(dllexport) int presto_dsp_abi() { return 2; }
__declspec(dllexport) void* presto_dsp_create(double sampleRate, int, int) {
    g_infinite = sampleRate == 96000.0;
    return &g_infinite;
}
__declspec(dllexport) void presto_dsp_process(void*, const float* const* in, float* const* out, int frames) {
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < frames; ++i) out[c][i] = in[c][i];
}
__declspec(dllexport) void presto_dsp_destroy(void*) {}
__declspec(dllexport) int presto_dsp_param_count(void*) { return 1; }
__declspec(dllexport) int presto_dsp_param_info(void*, int, presto_dsp_param_t* out) {
    *out = {};
    out->id[0] = 'g';
    out->name[0] = 'a';
    out->name[1] = static_cast<char>(0x83);  // CP932 の文字の 1 バイト目
    out->min_value = 0.0;
    out->max_value = g_infinite ? std::numeric_limits<double>::infinity() : 1.0;
    return 1;
}
__declspec(dllexport) void presto_dsp_param_set(void*, int, double) {}
__declspec(dllexport) double presto_dsp_param_get(void*, int) { return 0.0; }
__declspec(dllexport) int presto_dsp_latency(void*) { return INT_MAX; }
}
