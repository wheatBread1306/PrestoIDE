// テスト用の DLL (ABI 1 だけ。手で書いた 4 つのエクスポート)
// L はそのまま、R だけ 8 サンプル遅らせる。reset もパラメーターも持たない
#include <cstring>

#include "presto_dsp.h"

namespace {
constexpr int kDelay = 8;
struct State {
    float line[kDelay] = {};
    int pos = 0;
};
}  // namespace

extern "C" PRESTO_DSP_DLL_EXPORT int presto_dsp_abi(void) { return 1; }

extern "C" PRESTO_DSP_DLL_EXPORT void* presto_dsp_create(double, int, int) { return new State(); }

extern "C" PRESTO_DSP_DLL_EXPORT void presto_dsp_process(void* s, const float* const* in, float* const* out, int frames) {
    auto* st = static_cast<State*>(s);
    for (int i = 0; i < frames; ++i) {
        out[0][i] = in[0][i];
        const float x = in[1][i];
        out[1][i] = st->line[st->pos];
        st->line[st->pos] = x;
        st->pos = (st->pos + 1) % kDelay;
    }
}

extern "C" PRESTO_DSP_DLL_EXPORT void presto_dsp_destroy(void* s) { delete static_cast<State*>(s); }
