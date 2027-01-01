// PrestoIDE DSP スコープ プラグイン (Direct2D / DirectWrite / Win32)
// 画面は view.h、測定は worker.h と analysis/、状態は app_state.h。ここはウィンドウとイベントのつなぎ。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "mcp_stdio.h"
#include "view_modes.h"

namespace {

using namespace scope;

constexpr UINT kMsgRpc = WM_APP + 1;
constexpr UINT kMsgWorkerDone = WM_APP + 2;
constexpr UINT_PTR kSweepTimer = 1;
constexpr UINT kSweepIntervalMs = 160;

void logStderr(const std::string& line) {
    std::fprintf(stderr, "%s\n", line.c_str());
    std::fflush(stderr);
}

fs::path resolveSdkHeaderPath() {
    wchar_t buf[32768]{};
    const DWORD n = GetEnvironmentVariableW(L"PRESTOIDE_PLUGIN_DIR", buf, static_cast<DWORD>(std::size(buf)));
    if (n > 0 && n < std::size(buf)) return fs::path(buf) / L"sdk" / L"presto_dsp.h";
    const DWORD m = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (m > 0 && m < std::size(buf)) return fs::path(buf).parent_path().parent_path() / L"sdk" / L"presto_dsp.h";
    return fs::path(L"sdk") / L"presto_dsp.h";
}

// 測定は裏スレッドで行うので、UI 側は結果を受け取るだけ
MeasureWorker g_worker;
// プラグインの画面 (VST3)。UI スレッドだけで触る
dsp_scope::vst3::Vst3Editor g_editor;
uint64_t g_applied = 0;  // 最後に反映した仕事の番号 (古い結果は捨てる)

void invalidate(AppState& st) {
    if (st.hwnd) InvalidateRect(st.hwnd, nullptr, FALSE);
}

void rebuildViews(AppState& st) {
    st.view = st.linear ? dsp_scope::makeView(*st.linear, st.wiring) : dsp_scope::LinearView{};
    const auto& ref = st.held ? st.held : st.previous;
    st.refView = ref ? dsp_scope::makeView(*ref, st.wiring) : dsp_scope::LinearView{};
}

WorkerJob makeJob(AppState& st, WorkerJob::Kind kind, uint64_t gen) {
    WorkerJob job;
    job.kind = kind;
    job.generation = gen;
    job.preferredPath = st.selectedPath;
    job.preferredClass = st.selectedClass;
    job.sampleRate = kRates[st.rateIndex];
    job.params = st.paramValues;
    job.mode = st.mode;
    job.wiring = st.wiring;
    job.imdKind = st.imdKind;
    job.waveform = st.waveform;
    job.hammersteinOrder = st.hammersteinOrder;
    if (st.mode == Mode::Harmonic) {
        job.stimFreq = st.topValue[TsHarmFreq];
        job.stimLevelDb = st.topValue[TsHarmLevel];
    } else if (st.mode == Mode::Imd) {
        job.stimLevelDb = st.topValue[TsImdLevel];
    } else if (st.mode == Mode::Hammerstein) {
        job.stimLevelDb = st.topValue[TsHammLevel];
    } else if (st.mode == Mode::Scope) {
        job.stimFreq = st.topValue[TsScopeFreq];
        job.stimLevelDb = st.topValue[TsScopeLevel];
        job.cycles = static_cast<int>(std::lround(st.topValue[TsScopeCycles]));
    }
    return job;
}

void submitMeasure(AppState& st, const fs::path& dllPath, bool withLinear = true) {
    if (dllPath.empty()) return;
    st.selectedPath = dllPath;
    st.measuring = true;
    st.errorText.clear();
    WorkerJob job = makeJob(st, WorkerJob::Kind::MeasureSingle, ++st.generation);
    job.withLinear = withLinear;
    g_worker.submit(std::move(job));
    invalidate(st);
}

void submitHealthCheck(AppState& st) {
    if (st.selectedPath.empty()) return;
    st.healthRunning = true;
    st.healthDone = 0;
    st.healthTotal = 9;
    st.healthCurrentTitle.clear();
    st.healthScroll = 0.0f;
    st.errorText.clear();
    WorkerJob job = makeJob(st, WorkerJob::Kind::HealthCheck, ++st.generation);
    g_worker.submit(std::move(job));
    invalidate(st);
}

void requestTargetsAndMeasure(AppState& st) {
    st.measuring = true;
    st.errorText.clear();
    const uint64_t gen = ++st.generation;
    invalidate(st);

    st.plugin.callTool("presto_buildTargets", presto::Json::makeObject(), [&st, gen](bool ok, const presto::Json& res) {
        if (gen != st.generation) return;
        if (!ok) {
            st.measuring = false;
            st.errorText = "ビルド ターゲット一覧を取得できませんでした";
            if (st.testMode) logStderr("measure-error:" + st.errorText);
            invalidate(st);
            return;
        }
        std::vector<TargetCandidate> candidates;
        const auto& content = res["content"];
        if (content.isArray() && !content.array.empty()) {
            presto::Json parsed;
            if (presto::parseJson(content.array[0]["text"].asString(), parsed) && parsed.isObject()) {
                const auto& targets = parsed["targets"];
                if (targets.isArray()) {
                    for (const auto& t : targets.array) {
                        if (!t.isObject()) continue;
                        const std::string art = t["artifact"].asString();
                        if (art.empty()) continue;
                        // DLL のほか、成果物が .vst3 のもの (MODULE_LIBRARY など、型にかかわらず) も対象にする
                        if (t["type"].asString() != "SHARED_LIBRARY" && !isVst3Path(fs::path(utf8ToWide(art)))) continue;
                        TargetCandidate cand;
                        cand.targetName = t["name"].asString();
                        cand.dllPath = fs::path(utf8ToWide(art));
                        candidates.push_back(std::move(cand));
                    }
                }
            }
        }
        WorkerJob job = makeJob(st, WorkerJob::Kind::ScanAndMeasure, gen);
        job.candidates = std::move(candidates);
        g_worker.submit(std::move(job));
    });
}

std::string paramsLogText(const AppState& st) {
    std::string out;
    for (size_t i = 0; i < st.params.size(); ++i) {
        char buf[96]{};
        std::snprintf(buf, sizeof(buf), "%s%s:%.3f", out.empty() ? "" : ",", st.params[i].id.c_str(), paramShown(st, i));
        out += buf;
    }
    return out.empty() ? "-" : out;
}

void logMeasured(AppState& st) {
    const auto& v = st.view;
    const char* file = st.lastMeasuredFileName.c_str();
    char buf[768]{};
    // 従来の行 (check_u28 が使う): 1 kHz の L→L
    std::snprintf(buf, sizeof(buf), "measured:%s|1000Hz=%.2fdB|nan=%d", file,
                  dsp_scope::valueAtFreq(v.freqHz, v.h[0][0].magDb, 1000.0), st.linear->nanCount);
    logStderr(buf);
    // L と R 別の行
    const double l = dsp_scope::valueAtFreq(v.freqHz, v.out[0].magDb, 1000.0);
    const double r = v.outCh == 2 ? dsp_scope::valueAtFreq(v.freqHz, v.out[1].magDb, 1000.0) : l;
    const double ll = dsp_scope::valueAtFreq(v.freqHz, v.h[0][0].magDb, 1000.0);
    const double lr = v.outCh == 2 ? dsp_scope::valueAtFreq(v.freqHz, v.h[1][0].magDb, 1000.0) : -999.0;
    const double rl = (v.inCh == 2) ? dsp_scope::valueAtFreq(v.freqHz, v.h[0][1].magDb, 1000.0) : -999.0;
    const double rr = (v.inCh == 2 && v.outCh == 2) ? dsp_scope::valueAtFreq(v.freqHz, v.h[1][1].magDb, 1000.0) : -999.0;
    const double dph = v.outCh == 2 ? dsp_scope::phaseAtFreq(v.freqHz, v.lrPhaseDiffDeg, 1000.0) : 0.0;
    const double dt = v.outCh == 2 ? dsp_scope::valueAtFreq(v.freqHz, v.lrTimeDiffMs, 1000.0) : 0.0;
    std::snprintf(buf, sizeof(buf),
                  "measured-lr:%s|sr=%.0f|wiring=%s|abi=%d|in=%d|out=%d|latency=%d|1000Hz_L=%.2fdB|1000Hz_R=%.2fdB|"
                  "LtoL=%.2f|LtoR=%.2f|RtoL=%.2f|RtoR=%.2f|dphase=%.2fdeg|dtime=%.4fms|params=%s",
                  file, v.sampleRate, dsp_scope::wiringKey(st.wiring), st.abi, st.inCh, st.outCh, st.latency, l, r, ll,
                  lr, rl, rr, dph, dt, paramsLogText(st).c_str());
    logStderr(buf);
}

std::string numText(double v, const char* f) {
    if (!std::isfinite(v)) return "nan";
    char buf[48]{};
    std::snprintf(buf, sizeof(buf), f, v);
    return buf;
}

void logHarmonic(const AppState& st) {
    const auto& h = *st.harmonic;
    char buf[640]{};
    auto ch = [&](int c) -> const dsp_scope::HarmonicChannel& { return h.ch[std::min(c, 1)]; };
    const int rc = h.outCh >= 2 ? 1 : 0;  // モノラルのときは R も L と同じ値を出す
    std::snprintf(buf, sizeof(buf),
                  "harmonic:%s|sr=%.0f|wiring=%s|freq=%.2fHz|level=%.1fdBFS|thd_L=%s%%|thd_R=%s%%|thddb_L=%.2f|thddb_R=%.2f|"
                  "thdn_L=%s%%|thdn_R=%s%%|h2_L=%s|h3_L=%s|h2_R=%s|h3_R=%s",
                  st.lastMeasuredFileName.c_str(), h.sampleRate, dsp_scope::wiringKey(st.wiring), h.freqHz, h.levelDb,
                  numText(ch(0).thdPercent, "%.5f").c_str(), numText(ch(rc).thdPercent, "%.5f").c_str(), ch(0).thdDb, ch(rc).thdDb,
                  numText(ch(0).thdnPercent, "%.5f").c_str(), numText(ch(rc).thdnPercent, "%.5f").c_str(),
                  numText(ch(0).harmDb[2], "%.2f").c_str(), numText(ch(0).harmDb[3], "%.2f").c_str(),
                  numText(ch(rc).harmDb[2], "%.2f").c_str(), numText(ch(rc).harmDb[3], "%.2f").c_str());
    logStderr(buf);
}

void logImd(const AppState& st) {
    const auto& d = *st.imd;
    const int rc = d.outCh >= 2 ? 1 : 0;
    char buf[512]{};
    std::snprintf(buf, sizeof(buf), "imd:%s|kind=%s|sr=%.0f|level=%.1fdBFS|f1=%.1fHz|f2=%.1fHz|imd_L=%s%%|imd_R=%s%%|imddb_L=%.2f|imddb_R=%.2f",
                  st.lastMeasuredFileName.c_str(), dsp_scope::imdKindName(d.kind), d.sampleRate, d.levelDb, d.toneHz[0], d.toneHz[1],
                  numText(d.ch[0].imdPercent, "%.5f").c_str(), numText(d.ch[rc].imdPercent, "%.5f").c_str(), d.ch[0].imdDb,
                  d.ch[rc].imdDb);
    logStderr(buf);
}

void logScope(const AppState& st) {
    const auto& d = *st.scope;
    char buf[384]{};
    std::snprintf(buf, sizeof(buf), "scope:%s|wave=%s|sr=%.0f|freq=%.1fHz|level=%.1fdBFS|cycles=%d|samples=%zu|out=%d|corr=%s",
                  st.lastMeasuredFileName.c_str(), dsp_scope::waveformKey(d.wave), d.sampleRate, d.freqHz, d.levelDb, d.cycles,
                  d.out[0].size(), d.outCh, numText(d.correlation, "%.4f").c_str());
    logStderr(buf);
}

void logHammerstein(const AppState& st) {
    const auto& h = *st.hammerstein;
    const int rc = h.outCh >= 2 ? 1 : 0;
    std::string s;
    char buf[256]{};
    std::snprintf(buf, sizeof(buf), "hammerstein:%s|sr=%.0f|wiring=%s|level=%.1fdBFS|orders=%d|sweep=%d|pass=%s",
                  st.lastMeasuredFileName.c_str(), h.sampleRate, dsp_scope::wiringKey(st.wiring), h.levelDb, h.maxOrder,
                  h.sweepLen, h.refined ? "refined" : "quick");
    s = buf;
    for (int k = 1; k <= h.maxOrder; ++k) {
        const double dl = dsp_scope::valueAtFreq(h.freqAxis, h.ch[0].orderDb[k], 1000.0);
        const double dr = dsp_scope::valueAtFreq(h.freqAxis, h.ch[rc].orderDb[k], 1000.0);
        std::snprintf(buf, sizeof(buf), "|o%d_L=%s|o%d_R=%s", k, numText(dl, "%.2f").c_str(), k, numText(dr, "%.2f").c_str());
        s += buf;
    }
    logStderr(s);
}

void logDynamics(const AppState& st) {
    const auto& d = *st.dynamics;
    const int rc = d.outCh >= 2 ? 1 : 0;
    char buf[512]{};
    std::snprintf(buf, sizeof(buf),
                  "dynamics:%s|sr=%.0f|wiring=%s|slope_L=%s|slope_R=%s|atk_L=%sms|atk_R=%sms|rel_L=%sms|rel_R=%sms",
                  st.lastMeasuredFileName.c_str(), d.sampleRate, dsp_scope::wiringKey(st.wiring),
                  numText(d.ch[0].slopeHigh, "%.4f").c_str(), numText(d.ch[rc].slopeHigh, "%.4f").c_str(),
                  numText(d.ch[0].attackMs, "%.2f").c_str(), numText(d.ch[rc].attackMs, "%.2f").c_str(),
                  numText(d.ch[0].releaseMs, "%.2f").c_str(), numText(d.ch[rc].releaseMs, "%.2f").c_str());
    logStderr(buf);
}

void logHealth(const AppState& st) {
    const auto& h = *st.health;
    char buf[256]{};
    std::snprintf(buf, sizeof(buf), "health:%s|pass=%d|warn=%d|fail=%d|skip=%d", st.lastMeasuredFileName.c_str(),
                  h.passCount, h.warnCount, h.failCount, h.skipCount);
    std::string s = buf;
    for (const auto& item : h.items) {
        s += "|" + item.key + "=" + dsp_scope::healthStatusKey(item.status);
    }
    logStderr(s);
}

void handleWorkerResults(AppState& st) {
    auto results = g_worker.takeResults();
    for (auto& res : results) {
        if (res.isHealthProgress) {
            if (res.generation == st.generation) {
                st.healthDone = res.healthDone;
                st.healthTotal = res.healthTotal;
                st.healthCurrentTitle = res.healthCurrentTitle;
                invalidate(st);
            }
            continue;
        }
        if (res.isHammersteinPreview) {
            // 短いスイープの結果を先に出す。長いスイープの結果が同じ世代で後から届く
            if (res.generation == st.generation && res.hammerstein) {
                st.hammerstein = res.hammerstein;
                st.hammersteinRefining = true;
                if (st.testMode) logHammerstein(st);
                invalidate(st);
            }
            continue;
        }
        if (res.generation < g_applied) continue;  // もっと新しい結果を反映済み
        g_applied = res.generation;
        st.measuring = res.generation != st.generation;  // 新しい仕事が走っているあいだは測定中のまま
        if (res.generation == st.generation && res.health) st.healthRunning = false;

        if (res.updatedTargets) {
            st.targets = std::move(res.validTargets);
            if (st.testMode) {
                std::string line = "targets:" + std::to_string(st.targets.size());
                for (const auto& t : st.targets) line += std::string("|") + (t.installed ? "installed:" : "built:") + t.label;
                logStderr(line);
            }
            if (!res.measuredPath.empty()) {
                st.selectedPath = res.measuredPath;
                st.selectedClass = res.measuredClass;
            } else if (!st.targets.empty()) {
                st.selectedPath = st.targets.front().dllPath;
                st.selectedClass = st.targets.front().classIndex;
            } else {
                st.selectedPath.clear();
                st.selectedClass = -1;
            }
        }

        const bool measuredOk = res.hasMeasurement && res.error.empty();
        const bool linearOk = measuredOk && res.linear && res.linear->ok;
        if (linearOk) {
            // 前回と同じ DLL がビルドし直されていたら、前の結果を「前回のビルド」として薄く重ねる
            if (st.linear && st.lastMeasuredPath == res.measuredPath && st.lastMeasuredClass == res.measuredClass && res.measuredMtime != 0 &&
                res.measuredMtime != st.lastMeasuredMtime) {
                st.previous = st.linear;
                st.previousTimestamp = st.lastTimestamp;
            } else if (st.lastMeasuredPath != res.measuredPath || st.lastMeasuredClass != res.measuredClass) {
                st.previous.reset();
            }
        }
        if (!res.measuredPath.empty()) {
            st.lastMeasuredPath = res.measuredPath;
            st.lastMeasuredClass = res.measuredClass;
            st.lastMeasuredFileName = res.measuredFileName;
            st.lastMeasuredMtime = res.measuredMtime;
            st.lastTimestamp = res.timestampText;
        }
        st.errorText = res.error;

        if (res.harmonic) st.harmonic = res.harmonic;  // 失敗したときも置き換えて、画面にエラーを出す
        if (res.imd) st.imd = res.imd;
        if (res.hammerstein) st.hammerstein = res.hammerstein;
        st.hammersteinRefining = false;
        if (res.scope) st.scope = res.scope;
        if (res.dynamics) st.dynamics = res.dynamics;
        if (res.health) {
            st.health = res.health;
            st.healthRunning = false;
            if (st.testMode) logHealth(st);
        }
        if (measuredOk) {
            if (res.linear) st.linear = res.linear;
            st.params = std::move(res.params);
            st.paramActual = std::move(res.paramValues);
            st.paramDisplay = std::move(res.paramDisplay);
            st.abi = res.abi;
            st.inCh = res.inCh;
            st.outCh = res.outCh;
            st.latency = res.latency;
            ++st.measureCount;
            rebuildViews(st);
            if (st.testMode) {
                if (res.linear) logMeasured(st);
                if (res.harmonic) logHarmonic(st);
                if (res.imd) logImd(st);
                if (res.hammerstein) logHammerstein(st);
                if (res.scope) logScope(st);
                if (res.dynamics) logDynamics(st);
            }
        } else if (st.testMode && !st.errorText.empty()) {
            logStderr("measure-error:" + st.errorText);
        }
        invalidate(st);
    }
}

// ---- 範囲 (縦軸) の操作 ----
void zoomAxis(AxisState& ax, double factor) {
    if (ax.autoRange) {
        ax.lo = ax.curLo;
        ax.hi = ax.curHi;
        ax.autoRange = false;
    }
    const double c = (ax.lo + ax.hi) * 0.5;
    const double half = (ax.hi - ax.lo) * 0.5 * factor;
    ax.lo = c - half;
    ax.hi = c + half;
}

void panAxis(AxisState& ax, double fraction) {
    if (ax.autoRange) {
        ax.lo = ax.curLo;
        ax.hi = ax.curHi;
        ax.autoRange = false;
    }
    const double d = (ax.hi - ax.lo) * fraction;
    ax.lo += d;
    ax.hi += d;
}

const Hit* hitAt(const AppState& st, int x, int y) {
    for (size_t i = st.hits.size(); i-- > 0;)
        if (inRect(st.hits[i].rect, x, y)) return &st.hits[i];
    return nullptr;
}

void setParamFromX(AppState& st, int index, int x) {
    if (index < 0 || static_cast<size_t>(index) >= st.params.size()) return;
    for (const auto& h : st.hits) {
        if (h.id != HitId::Slider || h.a != index) continue;
        const double t = (static_cast<double>(x) - static_cast<double>(h.rect.left)) / static_cast<double>(h.rect.right - h.rect.left);
        const auto& p = st.params[static_cast<size_t>(index)];
        double v = tToParam(p, t);
        if (p.stepCount > 0) v = p.minValue + std::round((v - p.minValue) / (p.maxValue - p.minValue) * p.stepCount) / p.stepCount * (p.maxValue - p.minValue);
        const double before = paramShown(st, static_cast<size_t>(index));
        if (std::abs(v - before) < (p.maxValue - p.minValue) * 1e-6) return;
        st.paramValues[p.id] = v;
        if (g_editor.isOpen()) g_editor.setParam(p.id, v);  // 開いているプラグインの画面にも反映する
        submitMeasure(st, st.selectedPath);  // 動かすたびに、裏で測り直す
        return;
    }
}

bool isStimulusMode(Mode m) {
    return m == Mode::Harmonic || m == Mode::Imd || m == Mode::Hammerstein || m == Mode::Scope || m == Mode::Dynamics;
}

// 上部のスライダー: x の位置から値を決めて、測り直す
void setTopFromX(AppState& st, int idx, int x) {
    if (idx < 0 || idx >= kTopSliderCount) return;
    for (const auto& h : st.hits) {
        if (h.id != HitId::TopSlider || h.a != idx) continue;
        const double t = (static_cast<double>(x) - static_cast<double>(h.rect.left)) / static_cast<double>(h.rect.right - h.rect.left);
        const double v = tToTop(idx, t);
        if (std::abs(v - st.topValue[idx]) < 1e-9) return;
        st.topValue[idx] = v;
        submitMeasure(st, st.selectedPath, isStimulusMode(st.mode) ? false : true);
        return;
    }
}

// 「自動で掃引する」: 周波数を 20 Hz から 20 kHz へ少しずつ上げながら測り続ける
void sweepStep(AppState& st) {
    if (!st.sweeping || st.mode != Mode::Harmonic || st.measuring || st.selectedPath.empty()) return;
    double f = st.topValue[TsHarmFreq] * 1.12;
    if (f > topDef(TsHarmFreq).hi) f = topDef(TsHarmFreq).lo;
    st.topValue[TsHarmFreq] = f;
    submitMeasure(st, st.selectedPath, false);
}

void setSweeping(AppState& st, bool on) {
    st.sweeping = on;
    if (on) SetTimer(st.hwnd, kSweepTimer, kSweepIntervalMs, nullptr);
    else KillTimer(st.hwnd, kSweepTimer);
}

// ---- プラグインの画面 (VST3) ----
void closeEditor(AppState& st) {
    if (g_editor.isOpen()) {
        g_editor.close();
        st.editorOpen = false;
        if (st.testMode) logStderr("editor-closed");
    }
}

// 画面で動かしたつまみ: パラメーターの欄と測定に反映する
void onEditorEdit(AppState& st, const std::string& id, double value) {
    st.paramValues[id] = value;
    if (st.testMode) {
        char buf[96]{};
        std::snprintf(buf, sizeof(buf), "editor-edit:%s=%.4f", id.c_str(), value);
        logStderr(buf);
    }
    submitMeasure(st, st.selectedPath);
}

void openEditor(AppState& st) {
    if (st.selectedPath.empty() || !isVst3Path(st.selectedPath)) return;
    if (g_editor.isOpen()) {
        // 開いている画面を前に出す (人が押したとき)。テストでは前に出さない
        if (!st.testMode) SetWindowPos(g_editor.hwnd(), HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        return;
    }
    std::string err;
    // テストでは、ウィンドウを前面に出さず、いちばん後ろに置く
    if (!g_editor.open(
            st.hwnd, st.selectedPath, st.selectedClass < 0 ? 0 : st.selectedClass,
            [&st](const std::string& id, double v) { onEditorEdit(st, id, v); }, st.testMode, err)) {
        st.errorText = "プラグインの画面を開けません: " + err;
        if (st.testMode) logStderr("editor-error:" + err);
        return;
    }
    st.editorOpen = true;
    // 右の欄の今の値を、プラグインの画面にも渡す
    for (const auto& kv : st.paramValues) g_editor.setParam(kv.first, kv.second);
    if (st.testMode) {
        char buf[64]{};
        std::snprintf(buf, sizeof(buf), "editor-opened:hwnd=%llu", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_editor.hwnd())));
        logStderr(buf);
    }
}

void applyCombo(AppState& st, int combo, int index) {
    switch (static_cast<ComboId>(combo)) {
        case ComboId::Target:
            if (index >= 0 && static_cast<size_t>(index) < st.targets.size()) {
                st.health.reset();
                st.healthRunning = false;
                closeEditor(st);
                st.selectedClass = st.targets[static_cast<size_t>(index)].classIndex;
                submitMeasure(st, st.targets[static_cast<size_t>(index)].dllPath);
            }
            break;
        case ComboId::Rate:
            if (index >= 0 && index < 3) {
                st.rateIndex = index;
                if (!st.selectedPath.empty()) submitMeasure(st, st.selectedPath);
            }
            break;
        case ComboId::Wiring:
            st.wiring = static_cast<dsp_scope::Wiring>(std::clamp(index, 0, 4));
            rebuildViews(st);
            if (isStimulusMode(st.mode) && !st.selectedPath.empty()) submitMeasure(st, st.selectedPath);
            break;
        case ComboId::Display:
            st.display = static_cast<Display>(std::clamp(index, 0, 2));
            break;
    }
}

void onLButtonDown(AppState& st, int x, int y) {
    const Hit* hit = hitAt(st, x, y);
    if (!hit) {
        st.openCombo = -1;
        invalidate(st);
        return;
    }
    const Hit h = *hit;  // 下の処理で hits が変わっても大丈夫なように写す
    switch (h.id) {
        case HitId::Dismiss: st.openCombo = -1; break;
        case HitId::ComboItem:
            st.openCombo = -1;
            applyCombo(st, h.a, h.b);
            break;
        case HitId::Combo: st.openCombo = (st.openCombo == h.a) ? -1 : h.a; break;
        default: st.openCombo = -1; break;
    }
    switch (h.id) {
        case HitId::Tab: {
            const Mode before = st.mode;
            st.mode = static_cast<Mode>(std::clamp(h.a, 0, kModeCount - 1));
            if (st.mode != before) {
                if (st.mode != Mode::Harmonic && st.sweeping) setSweeping(st, false);
                // 信号を入れて測るモードは、開いたときに今の設定で測り直す
                if (isStimulusMode(st.mode) && !st.selectedPath.empty()) submitMeasure(st, st.selectedPath);
            }
            break;
        }
        case HitId::Graph: st.graphSet = static_cast<GraphSet>(std::clamp(h.a, 0, kGraphSetCount - 1)); break;
        case HitId::Measure: requestTargetsAndMeasure(st); break;
        case HitId::Hold:
            if (st.linear) {
                st.held = st.linear;
                rebuildViews(st);
            }
            break;
        case HitId::ClearHold:
            st.held.reset();
            rebuildViews(st);
            break;
        case HitId::Overlay: st.overlay = !st.overlay; break;
        case HitId::Sweep: setSweeping(st, !st.sweeping); break;
        case HitId::ImdKind:
            st.imdKind = h.a == 1 ? dsp_scope::ImdKind::Ccif : dsp_scope::ImdKind::Smpte;
            if (!st.selectedPath.empty()) submitMeasure(st, st.selectedPath, false);
            break;
        case HitId::HammOrder:
            st.hammersteinOrder = std::clamp(h.a, 2, dsp_scope::kMaxHammersteinOrder);
            if (!st.selectedPath.empty()) submitMeasure(st, st.selectedPath, false);
            break;
        case HitId::HammCh: st.hammersteinCh = std::clamp(h.a, 0, 1); break;
        case HitId::Wave:
            st.waveform = static_cast<dsp_scope::Waveform>(std::clamp(h.a, 0, 3));
            if (!st.selectedPath.empty()) submitMeasure(st, st.selectedPath, false);
            break;
        case HitId::HealthStart: submitHealthCheck(st); break;
        case HitId::OpenEditor: openEditor(st); break;
        case HitId::TopSlider:
            st.dragTop = h.a;
            SetCapture(st.hwnd);
            setTopFromX(st, h.a, x);
            break;
        case HitId::PaneAuto: st.axes[h.a].autoRange = true; break;
        case HitId::PaneZoomIn: zoomAxis(st.axes[h.a], 0.8); break;
        case HitId::PaneZoomOut: zoomAxis(st.axes[h.a], 1.25); break;
        case HitId::PaneUp: panAxis(st.axes[h.a], 0.2); break;
        case HitId::PaneDown: panAxis(st.axes[h.a], -0.2); break;
        case HitId::Slider:
            st.dragParam = h.a;
            SetCapture(st.hwnd);
            setParamFromX(st, h.a, x);
            break;
        case HitId::ParamsDefault:
            // 動かした値を全部捨てる。ただし、その時点の DLL の既定値に合わせて測る
            for (const auto& p : st.params) {
                st.paramValues[p.id] = p.defaultValue;
                if (g_editor.isOpen()) g_editor.setParam(p.id, p.defaultValue);
            }
            submitMeasure(st, st.selectedPath);
            break;
        default: break;
    }
    invalidate(st);
}

void onMouseWheel(AppState& st, int delta, int x, int y) {
    for (const auto& p : st.panes) {
        if (inRect(p.plot, x, y)) {
            zoomAxis(st.axes[static_cast<int>(p.kind)], delta > 0 ? 0.8 : 1.25);
            invalidate(st);
            return;
        }
    }
    for (const auto& h : st.hits) {
        if (h.id == HitId::ParamArea && inRect(h.rect, x, y)) {
            st.paramScroll -= F(delta) / 120.0f * 40.0f * st.render.scale;
            invalidate(st);
            return;
        }
        if (h.id == HitId::HealthArea && inRect(h.rect, x, y)) {
            st.healthScroll -= F(delta) / 120.0f * 40.0f * st.render.scale;
            invalidate(st);
            return;
        }
    }
}

void logLayout(AppState& st, int w, int h) {
    std::string s = "ui-layout:scale=" + std::to_string(st.render.scale).substr(0, 4) + ";client=" + std::to_string(w) + "x" +
                    std::to_string(h);
    auto add = [&](const char* name, int idx, const D2D1_RECT_F& r) {
        char buf[96]{};
        std::snprintf(buf, sizeof(buf), ";%s%d=%d,%d,%d,%d", name, idx, static_cast<int>(r.left), static_cast<int>(r.top),
                      static_cast<int>(r.right - r.left), static_cast<int>(r.bottom - r.top));
        s += buf;
    };
    for (const auto& hit : st.hits) {
        switch (hit.id) {
            case HitId::Slider: add("slider", hit.a, hit.rect); break;
            case HitId::Tab: add("tab", hit.a, hit.rect); break;
            case HitId::Graph: add("graph", hit.a, hit.rect); break;
            case HitId::Combo: add("combo", hit.a, hit.rect); break;
            case HitId::TopSlider: add("tslider", hit.a, hit.rect); break;
            case HitId::Sweep: add("sweep", 0, hit.rect); break;
            case HitId::ImdKind: add("imdkind", hit.a, hit.rect); break;
            case HitId::HammOrder: add("hammorder", hit.a, hit.rect); break;
            case HitId::HammCh: add("hammch", hit.a, hit.rect); break;
            case HitId::Wave: add("wave", hit.a, hit.rect); break;
            case HitId::HealthStart: add("healthstart", 0, hit.rect); break;
            case HitId::HealthArea: add("healthlist", 0, hit.rect); break;
            case HitId::Hold: add("hold", 0, hit.rect); break;
            case HitId::Measure: add("measure", 0, hit.rect); break;
            case HitId::ParamsDefault: add("defaults", 0, hit.rect); break;
            case HitId::OpenEditor: add("editor", 0, hit.rect); break;
            default: break;
        }
    }
    for (size_t i = 0; i < st.panes.size(); ++i) add("pane", static_cast<int>(i), st.panes[i].plot);
    if (st.gonioRect.right > st.gonioRect.left) add("gonio", 0, st.gonioRect);
    if (st.corrRect.right > st.corrRect.left) add("corr", 0, st.corrRect);
    if (s != st.lastLayoutLog) {
        st.lastLayoutLog = s;
        logStderr(s);
    }
}

void paintWindow(HWND hwnd, AppState& st) {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) {
        EndPaint(hwnd, &ps);
        return;
    }
    const UINT dpi = GetDpiForWindow(hwnd);
    const float scale = static_cast<float>(dpi > 0 ? dpi : 96) / 96.0f;

    HDC memDc = st.backBuffer.prepare(w, h);
    if (!memDc || !st.render.ensure(scale)) {
        HBRUSH bg = CreateSolidBrush(RGB(28, 34, 46));
        FillRect(dc, &rc, bg);
        DeleteObject(bg);
        EndPaint(hwnd, &ps);
        return;
    }
    RECT bindRc{0, 0, w, h};
    if (SUCCEEDED(st.render.rt->BindDC(memDc, &bindRc))) {
        st.render.rt->BeginDraw();
        paintContent(st, static_cast<float>(w), static_cast<float>(h));
        const HRESULT hr = st.render.rt->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) st.render.resetTarget();
        BitBlt(dc, 0, 0, w, h, memDc, 0, 0, SRCCOPY);
        if (st.testMode) logLayout(st, w, h);
    }
    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    if (!st) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
        case WM_SIZE: invalidate(*st); return 0;
        case WM_DPICHANGED: invalidate(*st); return 0;
        case WM_LBUTTONDOWN:
            st->mouseX = GET_X_LPARAM(lp);
            st->mouseY = GET_Y_LPARAM(lp);
            onLButtonDown(*st, st->mouseX, st->mouseY);
            return 0;
        case WM_LBUTTONUP:
            if (st->dragParam >= 0 || st->dragTop >= 0) {
                st->dragParam = -1;
                st->dragTop = -1;
                if (GetCapture() == hwnd) ReleaseCapture();
                invalidate(*st);
            }
            return 0;
        case WM_CAPTURECHANGED:
            if (st->dragParam >= 0 || st->dragTop >= 0) {
                st->dragParam = -1;
                st->dragTop = -1;
                invalidate(*st);
            }
            return 0;
        case WM_TIMER:
            if (wp == kSweepTimer) sweepStep(*st);
            return 0;
        case WM_MOUSEMOVE: {
            st->mouseX = GET_X_LPARAM(lp);
            st->mouseY = GET_Y_LPARAM(lp);
            if (!st->mouseTracking && !st->testMode) {  // 画面テストでは本物のカーソルがウィンドウの外にあり、すぐ WM_MOUSELEAVE が来るため
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                st->mouseTracking = true;
            }
            if (st->dragParam >= 0) setParamFromX(*st, st->dragParam, st->mouseX);
            if (st->dragTop >= 0) setTopFromX(*st, st->dragTop, st->mouseX);
            invalidate(*st);
            return 0;
        }
        case WM_MOUSELEAVE:
            st->mouseTracking = false;
            st->mouseX = st->mouseY = -10000;
            invalidate(*st);
            return 0;
        case WM_MOUSEWHEEL: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            onMouseWheel(*st, GET_WHEEL_DELTA_WPARAM(wp), pt.x, pt.y);
            return 0;
        }
        case kMsgRpc: st->plugin.poll(); return 0;
        case kMsgWorkerDone: handleWorkerResults(*st); return 0;
        case dsp_scope::vst3::Vst3Editor::kMsgClosed:  // プラグインの画面の × が押された
            closeEditor(*st);
            invalidate(*st);
            return 0;
        case WM_PAINT: paintWindow(hwnd, *st); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_DESTROY:
            KillTimer(hwnd, kSweepTimer);
            g_editor.close();
            g_worker.stop();
            st->render.resetTarget();
            dsp_scope::DllProcessor::cleanupWorkDir();
            PostQuitMessage(0);
            return 0;
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR cmdLine, int) {
    // 読み込む DLL の依存を、カレントディレクトリ (--mcp ではプロジェクトのフォルダー) から探させない
    SetDllDirectoryW(L"");
    // --mcp: 窓も IDE も使わず、標準入出力の MCP サーバーとして動く
    if (cmdLine && std::wstring_view(cmdLine).find(L"--mcp") != std::wstring_view::npos) return scope::runMcpStdio();

    // IDE 本体と同じ、モニターごとの DPI に合わせる (描画は GetDpiForWindow の拡大率をかける)
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    // 前の起動が残した作業フォルダーを裏で片付ける (大きいことがあるので、ウィンドウの作成を待たせない)
    std::thread([] { dsp_scope::detail::cleanupOrphanWorkDirs(); }).detach();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"PrestoPluginDspScopeWindow";
    RegisterClassExW(&wc);

    int exitCode = 0;
    {
        AppState st;
        wchar_t envBuf[16]{};
        st.testMode = GetEnvironmentVariableW(L"PRESTOIDE_PLUGIN_TEST", envBuf, 16) > 0 && std::wstring(envBuf) == L"1";
        st.sdkHeaderPath = resolveSdkHeaderPath();

        st.hwnd = CreateWindowExW(0, wc.lpszClassName, L"DSP スコープ", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 980, 620,
                                  nullptr, nullptr, hInst, &st);
        if (!st.hwnd) {
            exitCode = 1;
        } else {
            g_worker.start(st.hwnd, kMsgWorkerDone);

            st.plugin.onCommand([&](const std::string& id) {
                if (id == "show" || id == "measure") {
                    if (!st.attached) {
                        st.attached = true;
                        st.plugin.attachWindow(st.hwnd, "DSP スコープ");
                    }
                    requestTargetsAndMeasure(st);
                }
            });

            st.plugin.onBuildFinished([&](bool ok) {
                if (!ok) return;
                if (!st.selectedPath.empty()) {
                    const uint64_t mtime = getFileWriteTime64(st.selectedPath);
                    if (mtime != 0 && mtime != st.lastMeasuredMtime) submitMeasure(st, st.selectedPath);
                } else if (st.attached) {
                    requestTargetsAndMeasure(st);
                }
            });

            st.plugin.onShutdown([&] {
                if (st.hwnd) PostMessageW(st.hwnd, WM_CLOSE, 0, 0);
                else PostQuitMessage(0);
            });

            st.plugin.start(st.hwnd, kMsgRpc, "plugin-dsp-scope", "0.2.0");

            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }

            st.plugin.stop();
            g_worker.stop();
            dsp_scope::DllProcessor::cleanupWorkDir();
        }
    }
    if (SUCCEEDED(coHr)) CoUninitialize();
    return exitCode;
}
