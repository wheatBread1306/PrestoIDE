// 標準入出力の MCP サーバー (dsp_scope.exe --mcp)。窓も IDE も要らない
//
// - 1 行に 1 つの JSON-RPC 2.0。McpSession は 1 行を受けて 1 行を返すだけで、入出力には触らない (テストできるように)
// - プラグインの読み込みと測定はメインスレッドで行い、待っている間はメッセージを回す (プラグインの非同期の処理が進むように)
// - 標準出力には応答だけを流す。プラグインが標準出力へ書いても混ざらないよう、読み込む前に差し替える
#pragma once

#include <objbase.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <deque>
#include <initializer_list>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "backend.h"
#include "measure.h"
#include "path_guard.h"
#include "presto_plugin.h"
#include "wav.h"

namespace scope {

class McpSession {
public:
    using Json = presto::Json;

    // allow は --allow で足した、プラグインを読み込んでよいフォルダー
    explicit McpSession(const std::vector<std::wstring>& allow = {}) : guard_(allow) {}

    // 使えなかった --allow (ネットワークのパスなど)
    const std::vector<std::wstring>& rejectedFolders() const { return guard_.rejected(); }

    // 1 つのメッセージを処理する。返すものがなければ (通知など) 空文字列
    std::string handle(std::string_view line) {
        Json msg;
        if (!presto::parseJson(line, msg)) return presto::dumpJson(errorReply(Json(nullptr), -32700, "Parse error"));
        if (!msg.isObject() || !msg["method"].isString()) {
            return presto::dumpJson(errorReply(msg["id"], -32600, "Invalid request"));
        }
        const Json* id = msg.find("id");
        if (!id) return {};  // 通知
        const std::string& method = msg["method"].asString();
        const Json& params = msg["params"];
        if (method == "initialize") return reply(*id, initialize(params));
        if (method == "ping") return reply(*id, Json::makeObject());
        if (method == "tools/list") return reply(*id, Json::makeObject().set("tools", toolList()));
        if (method == "tools/call") return reply(*id, callTool(params["name"].asString(), params["arguments"]));
        return presto::dumpJson(errorReply(*id, -32601, "Method not found: " + method));
    }

private:
    static constexpr int kMaxBlock = 8192;

    // ---- JSON-RPC ----
    static std::string reply(const Json& id, Json result) {
        return presto::dumpJson(Json::makeObject().set("jsonrpc", "2.0").set("id", id).set("result", std::move(result)));
    }
    static Json errorReply(const Json& id, int code, const std::string& message) {
        return Json::makeObject().set("jsonrpc", "2.0").set("id", id).set(
            "error", Json::makeObject().set("code", code).set("message", message));
    }
    static Json initialize(const Json& params) {
        std::string version = "2025-06-18";
        for (const char* v : {"2024-11-05", "2025-03-26"}) {
            if (params["protocolVersion"].asString() == v) version = v;
        }
        return Json::makeObject()
            .set("protocolVersion", version)
            .set("capabilities", Json::makeObject().set("tools", Json::makeObject()))
            .set("serverInfo", Json::makeObject().set("name", "dsp-scope").set("version", "0.3.0"));
    }

    // ---- ツールの一覧 ----
    static Json prop(const char* type, const char* description) {
        return Json::makeObject().set("type", type).set("description", description);
    }
    static Json choice(std::initializer_list<const char*> values, const char* description) {
        Json e = Json::makeArray();
        for (const char* v : values) e.push(v);
        return prop("string", description).set("enum", std::move(e));
    }
    static Json tool(const char* name, const char* description, Json props, std::initializer_list<const char*> required) {
        Json req = Json::makeArray();
        for (const char* r : required) req.push(r);
        return Json::makeObject().set("name", name).set("description", description).set(
            "inputSchema",
            Json::makeObject().set("type", "object").set("properties", std::move(props)).set("required", std::move(req)));
    }
    static Json toolList() {
        Json tools = Json::makeArray();
        tools.push(tool("load", "Load a VST3 plugin or a presto_dsp DLL and get it ready to measure. Replaces the one loaded before. "
                        "Only files in these folders can be loaded: the folder the server was started in, the standard VST3 folders, "
                        "and folders given with --allow <folder>. Network paths are refused.",
                        Json::makeObject()
                            .set("path", prop("string", "Full path of the .vst3 or .dll"))
                            .set("classIndex", prop("integer", "Which audio class to use when the file has several. Default 0"))
                            .set("sampleRate", prop("number", "Hz. Default 48000"))
                            .set("block", prop("integer", "Samples per process call, 1 to 8192. Default 512")),
                        {"path"}));
        tools.push(tool("params", "List the parameters with their current values. VST3 values are 0 to 1; display is the plugin's own text.",
                        Json::makeObject().set("filter", prop("string", "Only names that contain this text")), {}));
        tools.push(tool("set_param",
                        "Set parameters by name or id. Values stay until the next load. Nothing is set if any name or value is wrong.",
                        Json::makeObject().set("values", prop("object", "For example {\"Low\": 0.5}. VST3 values are 0 to 1")),
                        {"values"}));
        tools.push(tool(
            "measure",
            "Measure the loaded plugin. The plugin is reset first. "
            "response: frequency response at levelDb. harmonic: THD and harmonics of a sine. imd: intermodulation. "
            "dynamics: steady output level for each input level, and attack and release of a level step. "
            "step: how the gain moves over seconds after the level jumps from stepLowDb to stepHighDb and back. "
            "coupling: how much a loud tone (freqHz, levelDb) changes the level of quiet tones at other frequencies. "
            "cost: processing time as a percentage of real time, for fixed and uneven block sizes. Do not run other work at the same time.",
            Json::makeObject()
                .set("kind", choice({"response", "harmonic", "imd", "dynamics", "step", "coupling", "cost"}, "What to measure"))
                .set("wiring", choice({"both", "left", "right", "mid", "side"}, "Where the test signal goes. Default both"))
                .set("levelDb", prop("number", "Peak level in dBFS. Default -40 for response, -6 for harmonic, imd and coupling"))
                .set("freqHz", prop("number", "Sine frequency for harmonic, dynamics, step and coupling. Default 1000"))
                .set("imdKind", choice({"smpte", "ccif"}, "Default smpte"))
                .set("minLevelDb", prop("number", "dynamics: lowest input level. Default -60"))
                .set("maxLevelDb", prop("number", "dynamics: highest input level. Default 0"))
                .set("stepDb", prop("number", "dynamics: 0.5 or more. Default 3"))
                .set("stepLowDb", prop("number", "dynamics, step: level before and after the step. Default -30"))
                .set("stepHighDb", prop("number", "dynamics, step: level during the step. Default 0"))
                .set("settleMs", prop("number", "dynamics: wait at each input level, 10 to 5000. Default 200"))
                .set("holdMs", prop("number", "step: length of the loud part and of the quiet part, 100 to 10000. Default 3000")),
            {"kind"}));
        tools.push(tool("render_wav",
                        "Run a WAV file through the loaded plugin. Returns LUFS, peaks and octave band levels before and after. "
                        "The plugin runs at the file's sample rate, and its latency is removed. "
                        "input must be in a folder that load reads from. output must be a new .wav file in the folder the server "
                        "was started in or in an --allow folder (not a standard VST3 folder), and its path must not go through a link.",
                        Json::makeObject()
                            .set("input", prop("string", "Full path of a mono or stereo WAV (16, 24, 32 bit or float), 512 MB at most"))
                            .set("output", prop("string", "Optional. Full path of the 32 bit float WAV to write. An existing file is never replaced")),
                        {"input"}));
        return tools;
    }

    // ---- 呼び出し ----
    Json callTool(const std::string& name, const Json& args) {
        std::string err;
        Json out;
        if (name == "load") out = load(args, err);
        else if (name == "params" || name == "set_param" || name == "measure" || name == "render_wav") {
            if (!proc_.cur) err = "Nothing is loaded. Call load first.";
            else if (name == "params") out = listParams(args["filter"].asString());
            else if (name == "set_param") out = setParams(args["values"], err);
            else if (name == "render_wav") out = renderWav(args, err);
            else out = measure(args, err);
        } else {
            err = "Unknown tool: " + name;
        }
        const bool failed = !err.empty();
        Json content = Json::makeArray();
        content.push(Json::makeObject().set("type", "text").set("text", failed ? err : presto::dumpJson(out)));
        return Json::makeObject().set("content", std::move(content)).set("isError", failed);
    }

    // NaN と Inf は JSON に書けないので null にする
    static Json num(double v, double digits = 100.0) {
        if (!std::isfinite(v)) return Json(nullptr);
        return Json(std::round(v * digits) / digits);
    }

    Json load(const Json& args, std::string& err) {
        const double sr = args["sampleRate"].asNumber(48000.0);
        const double block = args["block"].asNumber(512.0);
        if (!(sr >= 8000.0 && sr <= 768000.0)) err = "sampleRate must be 8000 to 768000";
        else if (!(block >= 1.0 && block <= kMaxBlock)) err = "block must be 1 to 8192";
        else if (args["path"].asString().empty()) err = "path is required";
        if (!err.empty()) return {};
        std::wstring checked;
        if (!guard_.plugin(args["path"].asString(), checked, err)) return {};
        sampleRate_ = sr;
        block_ = static_cast<int>(block);
        const fs::path path(checked);
        if (!proc_.load(path, static_cast<int>(args["classIndex"].asNumber(0.0)), err)) {
            if (err.empty()) err = "Could not load the plugin";
            return {};
        }
        const int ch = std::max(proc_.cur->inputChannels(), proc_.cur->outputChannels());
        if (!proc_.cur->prepare(sampleRate_, block_, ch, err)) {
            if (err.empty()) err = "prepare failed";
            proc_.unload();
            return {};
        }
        return Json::makeObject()
            .set("name", proc_.cur->name())
            .set("inputs", proc_.cur->inputChannels())
            .set("outputs", proc_.cur->outputChannels())
            .set("latencySamples", proc_.cur->latency())
            .set("paramCount", static_cast<int>(proc_.cur->params().size()))
            .set("sampleRate", sampleRate_)
            .set("block", block_);
    }

    Json paramJson(size_t i) {
        const auto& p = proc_.cur->params()[i];
        const double v = proc_.cur->getParam(static_cast<int>(i));
        Json o = Json::makeObject().set("id", p.id).set("name", p.name).set("value", num(v, 1e6));
        const std::string text = proc_.cur->paramDisplay(static_cast<int>(i), v);
        if (!text.empty()) o.set("display", text);
        if (!p.unit.empty()) o.set("unit", p.unit);
        if (p.minValue != 0.0 || p.maxValue != 1.0) o.set("min", p.minValue).set("max", p.maxValue);
        o.set("default", num(p.defaultValue, 1e6));
        if (p.stepCount > 0) o.set("steps", p.stepCount);
        return o;
    }

    Json listParams(const std::string& filter) {
        Json list = Json::makeArray();
        for (size_t i = 0; i < proc_.cur->params().size(); ++i) {
            if (proc_.cur->params()[i].name.find(filter) != std::string::npos) list.push(paramJson(i));
        }
        return Json::makeObject().set("params", std::move(list));
    }

    Json setParams(const Json& values, std::string& err) {
        if (!values.isObject() || values.object.empty()) {
            err = "values must be an object such as {\"Low\": 0.5}";
            return {};
        }
        const auto& ps = proc_.cur->params();
        std::vector<std::pair<size_t, double>> todo;
        for (const auto& [key, val] : values.object) {
            // id が合えばそれを使う。名前は重なることがあるので、1 つに決まるときだけ使う
            std::vector<size_t> byName;
            size_t found = ps.size();
            for (size_t i = 0; i < ps.size(); ++i) {
                if (ps[i].id == key) found = i;
                if (ps[i].name == key) byName.push_back(i);
            }
            if (found == ps.size() && byName.size() == 1) found = byName[0];
            if (found == ps.size()) {
                err = byName.empty() ? "No such parameter: " + key : "Several parameters are named " + key + ". Use the id";
                return {};
            }
            const double v = val.asNumber(std::numeric_limits<double>::quiet_NaN());
            if (!(v >= ps[found].minValue && v <= ps[found].maxValue)) {
                err = "The value for " + key + " must be a number in the parameter's range";
                return {};
            }
            todo.emplace_back(found, v);
        }
        Json list = Json::makeArray();
        for (const auto& [i, v] : todo) {
            if (!proc_.cur->setParam(static_cast<int>(i), v, err)) {
                if (err.empty()) err = "Could not set " + ps[i].name;
                return {};
            }
        }
        for (const auto& t : todo) list.push(paramJson(t.first));
        return Json::makeObject().set("params", std::move(list));
    }

    // ---- 測定 ----
    static constexpr const char* kChName[2] = {"left", "right"};

    Json measure(const Json& args, std::string& err) {
        dsp_scope::Wiring wiring = dsp_scope::Wiring::Both;
        if (const Json* w = args.find("wiring")) {
            bool ok = false;
            for (auto c : {dsp_scope::Wiring::Both, dsp_scope::Wiring::LeftOnly, dsp_scope::Wiring::RightOnly,
                           dsp_scope::Wiring::MidOnly, dsp_scope::Wiring::SideOnly}) {
                if (w->asString() == dsp_scope::wiringKey(c)) {
                    wiring = c;
                    ok = true;
                }
            }
            if (!ok) err = "Unknown wiring";
        }
        const double freq = args["freqHz"].asNumber(1000.0);
        if (!(freq >= 10.0 && freq < sampleRate_ * 0.5)) err = "freqHz must be 10 or more and below half the sample rate";
        for (const char* key : {"levelDb", "minLevelDb", "maxLevelDb", "stepLowDb", "stepHighDb"}) {
            if (!(std::abs(args[key].asNumber(0.0)) <= 120.0)) err = std::string(key) + " must be -120 to 120";
        }
        if (!err.empty()) return {};
        const std::string& kind = args["kind"].asString();
        if (kind == "response") return response(args, wiring, err);
        if (kind == "harmonic") return harmonic(args, wiring, freq, err);
        if (kind == "imd") return imd(args, wiring, err);
        if (kind == "dynamics") return dynamics(args, wiring, freq, err);
        if (kind == "step") return step(args, freq, err);
        if (kind == "coupling") return coupling(args, freq, err);
        if (kind == "cost") return cost(err);
        err = "Unknown kind. Use response, harmonic, imd, dynamics, step, coupling or cost";
        return {};
    }

    static bool failed(bool ok, const std::string& error, std::string& err) {
        if (ok) return false;
        err = error.empty() ? "Measurement failed" : error;
        return true;
    }

    Json response(const Json& args, dsp_scope::Wiring wiring, std::string& err) {
        dsp_scope::MeasureOptions o;
        o.sampleRate = sampleRate_;
        o.block = block_;
        o.levelDb = args["levelDb"].asNumber(-40.0);
        const auto r = dsp_scope::measureLinear(*proc_.cur, o);
        if (failed(r.ok, r.error, err)) return {};
        const auto v = dsp_scope::makeView(r, wiring);
        // 1/3 オクターブごと
        Json freqs = Json::makeArray();
        Json mag[2] = {Json::makeArray(), Json::makeArray()};
        Json delay[2] = {Json::makeArray(), Json::makeArray()};
        for (int i = -17; i <= 13; ++i) {
            const double f = 1000.0 * std::pow(2.0, i / 3.0);
            if (f >= sampleRate_ * 0.5) break;
            freqs.push(num(f, 10.0));
            for (int c = 0; c < v.outCh; ++c) {
                mag[c].push(num(dsp_scope::valueAtFreq(v.freqHz, v.out[c].magDb, f)));
                delay[c].push(num(dsp_scope::valueAtFreq(v.freqHz, v.out[c].groupDelayMs, f), 1000.0));
            }
        }
        Json out = Json::makeObject().set("kind", "response").set("levelDb", o.levelDb).set("badSamples", r.nanCount).set("freqHz", std::move(freqs));
        for (int c = 0; c < v.outCh; ++c) {
            out.set(kChName[c], Json::makeObject().set("magDb", std::move(mag[c])).set("groupDelayMs", std::move(delay[c])));
        }
        return out;
    }

    Json harmonic(const Json& args, dsp_scope::Wiring wiring, double freq, std::string& err) {
        dsp_scope::HarmonicOptions o;
        o.sampleRate = sampleRate_;
        o.block = block_;
        o.freqHz = freq;
        o.levelDb = args["levelDb"].asNumber(-6.0);
        o.wiring = wiring;
        const auto r = dsp_scope::measureHarmonic(*proc_.cur, o);
        if (failed(r.ok, r.error, err)) return {};
        Json out = Json::makeObject().set("kind", "harmonic").set("freqHz", num(r.freqHz)).set("levelDb", o.levelDb).set("badSamples", r.nanCount);
        for (int c = 0; c < r.outCh; ++c) {
            if (!r.ch[c].valid) continue;
            Json h = Json::makeObject();
            for (int n = 2; n <= dsp_scope::kMaxHarmonic; ++n) h.set(std::to_string(n), num(r.ch[c].harmDb[n]));
            out.set(kChName[c], Json::makeObject()
                                    .set("fundamentalDb", num(r.ch[c].fundDb))
                                    .set("thdPercent", num(r.ch[c].thdPercent, 1e5))
                                    .set("thdnPercent", num(r.ch[c].thdnPercent, 1e5))
                                    .set("harmonicsDb", std::move(h)));
        }
        return out;
    }

    Json imd(const Json& args, dsp_scope::Wiring wiring, std::string& err) {
        dsp_scope::ImdOptions o;
        const std::string& k = args["imdKind"].asString();
        if (k == "ccif") o.kind = dsp_scope::ImdKind::Ccif;
        else if (!k.empty() && k != "smpte") {
            err = "Unknown imdKind";
            return {};
        }
        o.sampleRate = sampleRate_;
        o.block = block_;
        o.levelDb = args["levelDb"].asNumber(-6.0);
        o.wiring = wiring;
        const auto r = dsp_scope::measureImd(*proc_.cur, o);
        if (failed(r.ok, r.error, err)) return {};
        Json out = Json::makeObject()
                       .set("kind", "imd")
                       .set("imdKind", o.kind == dsp_scope::ImdKind::Ccif ? "ccif" : "smpte")
                       .set("levelDb", o.levelDb)
                       .set("badSamples", r.nanCount);
        for (int c = 0; c < r.outCh; ++c) {
            if (!r.ch[c].valid) continue;
            Json parts = Json::makeArray();
            for (const auto& p : r.ch[c].components) {
                if (p.valid) parts.push(Json::makeObject().set("freqHz", num(p.freqHz)).set("db", num(p.db)));
            }
            out.set(kChName[c], Json::makeObject()
                                    .set("imdPercent", num(r.ch[c].imdPercent, 1e5))
                                    .set("toneDb", Json::makeArray().push(num(r.ch[c].toneDb[0])).push(num(r.ch[c].toneDb[1])))
                                    .set("components", std::move(parts)));
        }
        return out;
    }

    Json dynamics(const Json& args, dsp_scope::Wiring wiring, double freq, std::string& err) {
        dsp_scope::DynamicsOptions o;
        o.sampleRate = sampleRate_;
        o.block = block_;
        o.freqHz = freq;
        o.wiring = wiring;
        o.minLevelDb = args["minLevelDb"].asNumber(-60.0);
        o.maxLevelDb = args["maxLevelDb"].asNumber(0.0);
        o.stepDb = args["stepDb"].asNumber(3.0);
        o.lowLevelDb = args["stepLowDb"].asNumber(-30.0);
        o.highLevelDb = args["stepHighDb"].asNumber(0.0);
        o.settleMs = args["settleMs"].asNumber(200.0);
        if (!(o.settleMs >= 10.0 && o.settleMs <= 5000.0)) {
            err = "settleMs must be 10 to 5000";
            return {};
        }
        if (!(o.stepDb >= 0.5) || o.maxLevelDb < o.minLevelDb) {
            err = "stepDb must be 0.5 or more, and maxLevelDb must not be below minLevelDb";
            return {};
        }
        const auto r = dsp_scope::measureDynamics(*proc_.cur, o);
        if (failed(r.ok, r.error, err)) return {};
        Json in = Json::makeArray();
        for (double v : r.staticInDb) in.push(num(v));
        Json out = Json::makeObject().set("kind", "dynamics").set("freqHz", freq).set("badSamples", r.nanCount).set("inDb", std::move(in));
        for (int c = 0; c < r.outCh; ++c) {
            if (!r.ch[c].valid) continue;
            Json od = Json::makeArray();
            for (double v : r.ch[c].staticOutDb) od.push(num(v));
            out.set(kChName[c], Json::makeObject()
                                    .set("outDb", std::move(od))
                                    .set("attackMs", num(r.ch[c].attackMs))
                                    .set("releaseMs", num(r.ch[c].releaseMs)));
        }
        return out;
    }

    static Json numList(const std::vector<double>& v) {
        Json a = Json::makeArray();
        for (const double x : v) a.push(num(x));
        return a;
    }

    Json step(const Json& args, double freq, std::string& err) {
        dsp_scope::StepOptions o;
        o.sampleRate = sampleRate_;
        o.block = block_;
        o.freqHz = freq;
        o.lowDb = args["stepLowDb"].asNumber(-30.0);
        o.highDb = args["stepHighDb"].asNumber(0.0);
        const double hold = args["holdMs"].asNumber(3000.0);
        if (!(hold >= 100.0 && hold <= 10000.0)) {
            err = "holdMs must be 100 to 10000";
            return {};
        }
        o.highMs = o.lowMs = hold;
        const auto r = dsp_scope::measureStep(*proc_.cur, o);
        if (failed(r.ok, r.error, err)) return {};
        Json out = Json::makeObject().set("kind", "step").set("freqHz", freq).set("windowMs", num(r.windowMs)).set("timesMs", numList(r.timesMs));
        for (int c = 0; c < r.outCh; ++c) {
            out.set(kChName[c], Json::makeObject()
                                    .set("gainAfterUpDb", numList(r.ch[c].attackGainDb))
                                    .set("gainAfterDownDb", numList(r.ch[c].releaseGainDb))
                                    .set("release63Ms", num(r.ch[c].release63Ms))
                                    .set("release90Ms", num(r.ch[c].release90Ms)));
        }
        return out;
    }

    Json coupling(const Json& args, double freq, std::string& err) {
        dsp_scope::CouplingOptions o;
        o.sampleRate = sampleRate_;
        o.block = block_;
        o.loudHz = freq;
        o.loudDb = args["levelDb"].asNumber(-6.0);
        const auto r = dsp_scope::measureCoupling(*proc_.cur, o);
        if (failed(r.ok, r.error, err)) return {};
        std::vector<double> hz, change[2];
        for (const auto& row : r.rows) {
            hz.push_back(row.probeHz);
            for (int c = 0; c < r.outCh; ++c) change[c].push_back(row.changeDb[c]);
        }
        Json out = Json::makeObject().set("kind", "coupling").set("loudHz", num(r.loudHz)).set("loudDb", o.loudDb).set("probeHz", numList(hz));
        for (int c = 0; c < r.outCh; ++c) out.set(kChName[c], Json::makeObject().set("changeDb", numList(change[c])));
        return out;
    }

    bool prepareAgain(std::string& err) {
        const int ch = std::max(proc_.cur->inputChannels(), proc_.cur->outputChannels());
        return proc_.cur->prepare(sampleRate_, block_, ch, err);
    }

    Json cost(std::string& err) {
        dsp_scope::CostOptions o;
        o.sampleRate = sampleRate_;
        const auto r = dsp_scope::measureCost(
            *proc_.cur, o, {{16, false}, {64, false}, {128, false}, {256, false}, {512, false}, {1024, false}, {2048, false}, {64, true}, {512, true}, {2048, true}});
        std::string again;
        const bool back = prepareAgain(again);
        if (failed(r.ok, r.error, err) || failed(back, again, err)) return {};
        Json rows = Json::makeArray();
        for (const auto& row : r.rows) {
            rows.push(Json::makeObject()
                          .set("block", row.maxBlock)
                          .set("uneven", row.variable)
                          .set("loadPercent", num(row.loadPercent, 1000.0))
                          .set("p99Percent", num(row.p99Percent, 1000.0))
                          .set("usPerCall", num(row.usPerCall)));
        }
        return Json::makeObject().set("kind", "cost").set("sampleRate", sampleRate_).set("rows", std::move(rows));
    }

    static Json loudnessJson(const Wav& w) {
        const auto r = dsp_scope::measureLoudness(w.ch, w.sampleRate);
        return Json::makeObject()
            .set("integratedLufs", num(r.integratedLufs))
            .set("shortTermMaxLufs", num(r.shortTermMaxLufs))
            .set("samplePeakDb", num(r.samplePeakDb))
            .set("truePeakDb", num(r.truePeakDb))
            .set("octaveHz", numList(r.bandHz))
            .set("octaveDb", numList(r.bandDb));
    }

    Json renderWav(const Json& args, std::string& err) {
        Wav in;
        std::wstring inChecked, outChecked;
        if (!guard_.wavInput(args["input"].asString(), inChecked, err)) return {};
        if (!args["output"].asString().empty() && !guard_.wavOutput(args["output"].asString(), outChecked, err)) return {};
        const fs::path outPath(outChecked);
        std::error_code ec;
        if (!outPath.empty() && fs::exists(outPath, ec)) {  // 早く知らせるためだけ。上書きは writeWav が防ぐ
            err = "The output file already exists";
            return {};
        }
        if (!readWav(fs::path(inChecked), in, err)) return {};
        auto& p = *proc_.cur;
        const int inCh = p.inputChannels(), outCh = p.outputChannels();
        std::string again;
        Wav out;
        out.sampleRate = in.sampleRate;
        const bool ok = p.prepare(in.sampleRate, block_, std::max(inCh, outCh), err) && p.reset(err) && runWav(p, in, out, err);
        const bool back = prepareAgain(again);
        if (failed(ok, err, err) || failed(back, again, err)) return {};
        if (!outPath.empty() && !writeWav(outPath, out, err, [this](HANDLE h) { return guard_.writtenInside(h); })) return {};
        return Json::makeObject()
            .set("sampleRate", in.sampleRate)
            .set("seconds", num(static_cast<double>(in.ch[0].size()) / in.sampleRate))
            .set("before", loudnessJson(in))
            .set("after", loudnessJson(out));
    }

    bool runWav(dsp_scope::Processor& p, const Wav& in, Wav& out, std::string& err) const {
        const size_t ch = static_cast<size_t>(std::max({p.inputChannels(), p.outputChannels(), 1}));
        const size_t frames = in.ch[0].size();
        const size_t lat = static_cast<size_t>(std::max(0, p.latency()));
        const size_t blk = static_cast<size_t>(block_);
        out.ch.assign(static_cast<size_t>(p.outputChannels()), std::vector<float>(frames, 0.0f));
        std::vector<std::vector<float>> a(ch, std::vector<float>(blk)), b(ch, std::vector<float>(blk));
        std::vector<const float*> ap(ch);
        std::vector<float*> bp(ch);
        for (size_t c = 0; c < ch; ++c) {
            ap[c] = a[c].data();
            bp[c] = b[c].data();
        }
        for (size_t at = 0; at < frames + lat; at += blk) {
            const size_t n = std::min(blk, frames + lat - at);
            for (size_t c = 0; c < ch; ++c) {
                const auto& src = in.ch[std::min(c, in.ch.size() - 1)];
                for (size_t i = 0; i < n; ++i) a[c][i] = at + i < frames ? src[at + i] : 0.0f;
            }
            if (!p.process(ap.data(), bp.data(), static_cast<int>(n), err)) return false;
            for (size_t c = 0; c < out.ch.size(); ++c) {
                for (size_t i = 0; i < n; ++i) {
                    if (at + i >= lat) out.ch[c][at + i - lat] = b[c][i];
                }
            }
        }
        return true;
    }

    guard::PathGuard guard_;
    Backend proc_;
    double sampleRate_ = 48000.0;
    int block_ = 512;
};

// 標準入力が閉じるまで動く。戻り値はプロセスの終了コード
inline int runMcpStdio() {
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!in || in == INVALID_HANDLE_VALUE || !out || out == INVALID_HANDLE_VALUE) return 1;
    SetStdHandle(STD_OUTPUT_HANDLE, GetStdHandle(STD_ERROR_HANDLE));
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    dsp_scope::detail::cleanupOrphanWorkDirs();

    std::mutex mu;
    std::deque<std::string> lines;
    std::atomic<bool> closed{false};
    const HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!wake) return 1;
    std::thread reader([&] {
        std::string buf;
        std::array<char, 4096> chunk{};
        DWORD n = 0;
        while (ReadFile(in, chunk.data(), static_cast<DWORD>(chunk.size()), &n, nullptr) && n > 0) {
            buf.append(chunk.data(), n);
            size_t nl = 0;
            while ((nl = buf.find('\n')) != std::string::npos) {
                std::string line = buf.substr(0, nl);
                buf.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) continue;
                {
                    std::lock_guard lk(mu);
                    lines.push_back(std::move(line));
                }
                SetEvent(wake);
            }
        }
        closed = true;
        SetEvent(wake);
    });

    {
        McpSession session(guard::allowArgs(GetCommandLineW()));
        bool writable = true;
        for (const auto& f : session.rejectedFolders()) {  // 標準出力は応答だけなので、標準エラーへ
            const std::string text = "--allow ignored (not a local folder): " + dsp_scope::detail::wideToUtf8(f) + "\n";
            DWORD w = 0;
            WriteFile(GetStdHandle(STD_ERROR_HANDLE), text.data(), static_cast<DWORD>(text.size()), &w, nullptr);
        }
        for (;;) {
            const bool last = closed;  // 先に見る。閉じる前に届いた行は、下ですべて処理する
            for (;;) {
                std::string line;
                {
                    std::lock_guard lk(mu);
                    if (lines.empty()) break;
                    line = std::move(lines.front());
                    lines.pop_front();
                }
                std::string res = session.handle(line);
                if (res.empty() || !writable) continue;
                res.push_back('\n');
                size_t done = 0;
                while (done < res.size()) {
                    DWORD w = 0;
                    if (!WriteFile(out, res.data() + done, static_cast<DWORD>(res.size() - done), &w, nullptr) || w == 0) {
                        writable = false;
                        break;
                    }
                    done += w;
                }
            }
            if (last) break;
            MsgWaitForMultipleObjects(1, &wake, FALSE, INFINITE, QS_ALLINPUT);
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    }
    reader.join();
    CloseHandle(wake);
    dsp_scope::DllProcessor::cleanupWorkDir();
    if (SUCCEEDED(coHr)) CoUninitialize();
    return 0;
}

}  // namespace scope
