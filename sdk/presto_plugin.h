// PrestoIDE プラグイン SDK (単一ヘッダ / C++20 / 依存なし)
//
// 使い方:
//   1. Win32 ウィンドウを作り、presto::Plugin の onCommand / onBuildFinished / onShutdown を登録する。
//   2. plugin.start(hwnd, WM_APP + 1, "my-plugin", "0.1.0") で標準入出力の JSON-RPC を始める。
//   3. WndProc で WM_APP + 1 を受けたら plugin.poll() を呼ぶ。
//   4. plugin.attachWindow(hwnd, "表示名") で PrestoIDE のタブへ埋め込み、
//      plugin.callTool("getCurrentSelection", presto::Json::makeObject(), cb) で IDE 連携ツールを呼ぶ。
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace presto {

// ---- 最小限の JSON 値・パーサ・シリアライザ ----

struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<Json> array;
    std::vector<std::pair<std::string, Json>> object;

    Json() = default;
    Json(std::nullptr_t) : type(Type::Null) {}
    Json(bool b) : type(Type::Bool), boolean(b) {}
    Json(int n) : type(Type::Number), number(static_cast<double>(n)) {}
    Json(int64_t n) : type(Type::Number), number(static_cast<double>(n)) {}
    Json(uint64_t n) : type(Type::Number), number(static_cast<double>(n)) {}
    Json(double n) : type(Type::Number), number(n) {}
    Json(const char* s) : type(Type::String), string(s ? s : "") {}
    Json(std::string s) : type(Type::String), string(std::move(s)) {}
    Json(std::string_view s) : type(Type::String), string(s) {}

    static Json makeObject() {
        Json v;
        v.type = Type::Object;
        return v;
    }
    static Json objectOf() { return makeObject(); }
    static Json makeArray() {
        Json v;
        v.type = Type::Array;
        return v;
    }

    bool isNull() const { return type == Type::Null; }
    bool isBool() const { return type == Type::Bool; }
    bool isNumber() const { return type == Type::Number; }
    bool isString() const { return type == Type::String; }
    bool isArray() const { return type == Type::Array; }
    bool isObject() const { return type == Type::Object; }

    bool asBool(bool def = false) const { return type == Type::Bool ? boolean : def; }
    double asNumber(double def = 0.0) const { return type == Type::Number ? number : def; }
    int64_t asInt64(int64_t def = 0) const { return type == Type::Number ? static_cast<int64_t>(number) : def; }
    const std::string& asString() const {
        static const std::string kEmpty;
        return type == Type::String ? string : kEmpty;
    }

    Json& set(std::string key, Json val) {
        if (type != Type::Object) {
            type = Type::Object;
            object.clear();
        }
        for (auto& kv : object) {
            if (kv.first == key) {
                kv.second = std::move(val);
                return *this;
            }
        }
        object.emplace_back(std::move(key), std::move(val));
        return *this;
    }

    Json& push(Json val) {
        if (type != Type::Array) {
            type = Type::Array;
            array.clear();
        }
        array.push_back(std::move(val));
        return *this;
    }

    const Json* find(std::string_view key) const {
        if (type != Type::Object) return nullptr;
        for (const auto& kv : object) {
            if (kv.first == key) return &kv.second;
        }
        return nullptr;
    }

    const Json& operator[](std::string_view key) const {
        static const Json kNull;
        const Json* p = find(key);
        return p ? *p : kNull;
    }
};

namespace detail {

inline void appendUtf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

class JsonParser {
public:
    explicit JsonParser(std::string_view s) : s_(s) {}

    bool parse(Json& out) {
        skipWs();
        if (!parseValue(out, 0)) return false;
        skipWs();
        return pos_ == s_.size();
    }

private:
    static constexpr int kMaxDepth = 128;

    void skipWs() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) ++pos_;
    }

    bool parseValue(Json& out, int depth) {
        if (depth > kMaxDepth || pos_ >= s_.size()) return false;
        const char c = s_[pos_];
        if (c == '"') {
            std::string str;
            if (!parseString(str)) return false;
            out = Json(std::move(str));
            return true;
        }
        if (c == '{') return parseObject(out, depth + 1);
        if (c == '[') return parseArray(out, depth + 1);
        if (c == 't' && s_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out = Json(true);
            return true;
        }
        if (c == 'f' && s_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out = Json(false);
            return true;
        }
        if (c == 'n' && s_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out = Json(nullptr);
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber(out);
        return false;
    }

    bool parseHex4(uint32_t& out) {
        if (pos_ + 4 > s_.size()) return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(10 + c - 'A');
            else return false;
        }
        out = v;
        return true;
    }

    bool parseString(std::string& out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= s_.size()) return false;
            const char e = s_[pos_++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!parseHex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                        pos_ += 2;
                        uint32_t lo = 0;
                        if (!parseHex4(lo) || lo < 0xDC00 || lo > 0xDFFF) return false;
                        cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }

    bool parseNumber(Json& out) {
        const size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) return false;
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        } else {
            return false;
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') return false;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') return false;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        const std::string token(s_.substr(start, pos_ - start));
        char* end = nullptr;
        const double v = std::strtod(token.c_str(), &end);
        if (!end || static_cast<size_t>(end - token.c_str()) != token.size() || !std::isfinite(v)) return false;
        out = Json(v);
        return true;
    }

    bool parseArray(Json& out, int depth) {
        ++pos_;  // '['
        out = Json::makeArray();
        skipWs();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return true;
        }
        for (;;) {
            skipWs();
            Json elem;
            if (!parseValue(elem, depth)) return false;
            out.array.push_back(std::move(elem));
            skipWs();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            if (s_[pos_] != ',') return false;
            ++pos_;
        }
    }

    bool parseObject(Json& out, int depth) {
        ++pos_;  // '{'
        out = Json::makeObject();
        skipWs();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        for (;;) {
            skipWs();
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (pos_ >= s_.size() || s_[pos_] != ':') return false;
            ++pos_;
            skipWs();
            Json val;
            if (!parseValue(val, depth)) return false;
            out.set(std::move(key), std::move(val));
            skipWs();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            if (s_[pos_] != ',') return false;
            ++pos_;
        }
    }

    std::string_view s_;
    size_t pos_ = 0;
};

// s[i] から始まる正しい UTF-8 の長さ。不正なら 0
inline size_t utf8Length(std::string_view s, size_t i) {
    const auto at = [&](size_t k) { return k < s.size() ? static_cast<unsigned char>(s[k]) : 0u; };
    const unsigned c = at(i);
    if (c < 0x80) return 1;
    size_t n = 0;
    unsigned lo = 0x80, hi = 0xBF;  // 2 バイト目の範囲
    if (c >= 0xC2 && c <= 0xDF) n = 2;
    else if (c >= 0xE0 && c <= 0xEF) n = 3;
    else if (c >= 0xF0 && c <= 0xF4) n = 4;
    else return 0;
    if (c == 0xE0) lo = 0xA0;
    if (c == 0xED) hi = 0x9F;
    if (c == 0xF0) lo = 0x90;
    if (c == 0xF4) hi = 0x8F;
    if (at(i + 1) < lo || at(i + 1) > hi) return 0;
    for (size_t k = 2; k < n; ++k)
        if ((at(i + k) & 0xC0) != 0x80) return 0;
    return n;
}

inline void dumpString(std::string& out, std::string_view s) {
    out.push_back('"');
    for (size_t i = 0; i < s.size();) {
        const size_t n = utf8Length(s, i);
        if (n != 1) {  // 相手が JSON 全体を拒否しないよう、壊れたバイトだけ U+FFFD にする
            if (n) out.append(s, i, n);
            else out += "\xEF\xBF\xBD";
            i += n ? n : 1;
            continue;
        }
        const unsigned char c = static_cast<unsigned char>(s[i++]);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

inline void dumpValue(std::string& out, const Json& v) {
    switch (v.type) {
        case Json::Type::Null: out += "null"; break;
        case Json::Type::Bool: out += v.boolean ? "true" : "false"; break;
        case Json::Type::Number: {
            if (!std::isfinite(v.number)) {
                out += "null";
            } else if (std::floor(v.number) == v.number && v.number >= -9007199254740992.0 &&
                       v.number <= 9007199254740992.0) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%.0f", v.number);
                out += buf;
            } else {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%.17g", v.number);
                out += buf;
            }
            break;
        }
        case Json::Type::String: dumpString(out, v.string); break;
        case Json::Type::Array: {
            out.push_back('[');
            for (size_t i = 0; i < v.array.size(); ++i) {
                if (i > 0) out.push_back(',');
                dumpValue(out, v.array[i]);
            }
            out.push_back(']');
            break;
        }
        case Json::Type::Object: {
            out.push_back('{');
            for (size_t i = 0; i < v.object.size(); ++i) {
                if (i > 0) out.push_back(',');
                dumpString(out, v.object[i].first);
                out.push_back(':');
                dumpValue(out, v.object[i].second);
            }
            out.push_back('}');
            break;
        }
    }
}

}  // namespace detail

inline bool parseJson(std::string_view text, Json& out) {
    detail::JsonParser p(text);
    return p.parse(out);
}

inline std::string dumpJson(const Json& v) {
    std::string out;
    detail::dumpValue(out, v);
    return out;
}

// 1 行 1 メッセージの JSON-RPC 文字列をバッファから切り出す
template <class Fn>
inline void splitJsonRpcLines(std::string& buffer, std::string_view chunk, Fn&& onLine) {
    buffer.append(chunk);
    size_t pos = 0;
    for (;;) {
        const size_t nl = buffer.find('\n', pos);
        if (nl == std::string::npos) break;
        std::string_view line(buffer.data() + pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (!line.empty()) onLine(line);
        pos = nl + 1;
    }
    if (pos > 0) buffer.erase(0, pos);
}

// ---- プラグイン クライアント ----

class Plugin {
public:
    using CommandCallback = std::function<void(const std::string& id)>;
    using BuildFinishedCallback = std::function<void(bool ok)>;
    using ShutdownCallback = std::function<void()>;
    using ToolCallback = std::function<void(bool ok, const Json& result)>;

    Plugin() = default;
    ~Plugin() { stop(); }

    Plugin(const Plugin&) = delete;
    Plugin& operator=(const Plugin&) = delete;

    void onCommand(CommandCallback cb) { onCommand_ = std::move(cb); }
    void onBuildFinished(BuildFinishedCallback cb) { onBuildFinished_ = std::move(cb); }
    void onShutdown(ShutdownCallback cb) { onShutdown_ = std::move(cb); }

    // 標準入出力の読み取りスレッドを始め、initialize を行う。
    // メッセージ到着時は PostMessageW(notifyHwnd, notifyMsg, 0, 0) で UI スレッドを起こす。
    void start(HWND notifyHwnd, UINT notifyMsg, std::string clientName, std::string clientVersion = "0.1.0") {
        if (started_.exchange(true)) return;
        notifyHwnd_ = notifyHwnd;
        notifyMsg_ = notifyMsg;
        stopRequested_.store(false);
        eofSignaled_.store(false);

        reader_ = std::thread([this] { readLoop(); });

        Json params = Json::makeObject()
                          .set("protocolVersion", "2024-11-05")
                          .set("capabilities", Json::makeObject())
                          .set("clientInfo",
                               Json::makeObject().set("name", std::move(clientName)).set("version", std::move(clientVersion)));
        sendRequest("initialize", std::move(params), [this](bool ok, const Json&) {
            if (ok) sendNotification("notifications/initialized", Json::makeObject());
        });
    }

    void stop() {
        stopRequested_.store(true);
        if (reader_.joinable()) {
            HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
            if (in && in != INVALID_HANDLE_VALUE) {
                CancelIoEx(in, nullptr);
            }
            reader_.detach();
        }
    }

    // UI スレッドで notifyMsg を受けたときに呼ぶ
    void poll() {
        std::deque<std::string> lines;
        bool eof = false;
        {
            std::lock_guard lk(inMu_);
            lines.swap(inQueue_);
            eof = eof_;
        }

        for (const auto& line : lines) {
            Json msg;
            if (!parseJson(line, msg) || !msg.isObject()) continue;
            dispatchMessage(msg);
        }

        if (eof && !eofSignaled_.exchange(true)) {
            if (onShutdown_) onShutdown_();
        }
    }

    void callTool(std::string name, Json args, ToolCallback cb = {}) {
        Json params = Json::makeObject().set("name", std::move(name)).set("arguments", std::move(args));
        sendRequest("tools/call", std::move(params), std::move(cb));
    }

    void attachWindow(HWND hwnd, std::string title = {}, ToolCallback cb = {}) {
        Json args = Json::makeObject().set("hwnd", static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd)));
        if (!title.empty()) args.set("title", std::move(title));
        callTool("presto_attachWindow", std::move(args), std::move(cb));
    }

    void detachWindow(ToolCallback cb = {}) { callTool("presto_detachWindow", Json::makeObject(), std::move(cb)); }

    // ファイルの行の背景に色を付ける。line は 1 始まり、rgb は 0xRRGGBB。このプラグインがそのファイルに付けた分を置き換える (空で消す)。
    // 1 つのファイルで同時に出せるのは 10 色まで。超えたら近い色にまとめられる
    void setDecorations(std::string file, const std::vector<std::pair<int, uint32_t>>& lines, ToolCallback cb = {}) {
        Json list = Json::makeArray();
        for (const auto& [line, rgb] : lines) {
            char color[8];
            std::snprintf(color, sizeof(color), "#%06X", static_cast<unsigned>(rgb & 0xFFFFFF));
            list.push(Json::makeObject().set("line", line).set("color", std::string(color)));
        }
        callTool("presto_setDecorations", Json::makeObject().set("file", std::move(file)).set("lines", std::move(list)), std::move(cb));
    }

    // このプラグインが付けた背景色を消す。file を空にすると、すべてのファイルの分
    void clearDecorations(std::string file = {}, ToolCallback cb = {}) {
        Json args = Json::makeObject();
        if (!file.empty()) args.set("file", std::move(file));
        callTool("presto_clearDecorations", std::move(args), std::move(cb));
    }

    void notify(std::string text, std::string level = "info", ToolCallback cb = {}) {
        Json args = Json::makeObject().set("text", std::move(text)).set("level", std::move(level));
        callTool("presto_notify", std::move(args), std::move(cb));
    }

private:
    void sendRequest(std::string method, Json params, ToolCallback cb) {
        const int64_t id = nextId_.fetch_add(1);
        if (cb) {
            std::lock_guard lk(pendingMu_);
            pending_[id] = std::move(cb);
        }
        Json req = Json::makeObject()
                       .set("jsonrpc", "2.0")
                       .set("id", id)
                       .set("method", std::move(method))
                       .set("params", std::move(params));
        writeLine(dumpJson(req));
    }

    void sendNotification(std::string method, Json params) {
        Json req = Json::makeObject()
                       .set("jsonrpc", "2.0")
                       .set("method", std::move(method))
                       .set("params", std::move(params));
        writeLine(dumpJson(req));
    }

    void writeLine(const std::string& jsonText) {
        std::string payload;
        payload.reserve(jsonText.size() + 1);
        payload.append(jsonText);
        payload.push_back('\n');

        std::lock_guard lk(outMu_);
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (!out || out == INVALID_HANDLE_VALUE) return;
        const char* p = payload.data();
        size_t rem = payload.size();
        while (rem > 0) {
            DWORD written = 0;
            if (!WriteFile(out, p, static_cast<DWORD>(rem), &written, nullptr) || written == 0) break;
            p += written;
            rem -= written;
        }
    }

    void readLoop() {
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        std::string buf;
        char chunk[4096];
        while (!stopRequested_.load() && in && in != INVALID_HANDLE_VALUE) {
            DWORD got = 0;
            if (!ReadFile(in, chunk, sizeof(chunk), &got, nullptr) || got == 0) break;
            bool pushed = false;
            splitJsonRpcLines(buf, std::string_view(chunk, got), [&](std::string_view line) {
                std::lock_guard lk(inMu_);
                inQueue_.emplace_back(line);
                pushed = true;
            });
            if (pushed && notifyHwnd_) {
                PostMessageW(notifyHwnd_, notifyMsg_, 0, 0);
            }
        }
        {
            std::lock_guard lk(inMu_);
            eof_ = true;
        }
        if (notifyHwnd_) {
            PostMessageW(notifyHwnd_, notifyMsg_, 0, 0);
        }
    }

    void dispatchMessage(const Json& msg) {
        if (const Json* idVal = msg.find("id"); idVal && idVal->isNumber()) {
            const int64_t id = idVal->asInt64();
            ToolCallback cb;
            {
                std::lock_guard lk(pendingMu_);
                const auto it = pending_.find(id);
                if (it != pending_.end()) {
                    cb = std::move(it->second);
                    pending_.erase(it);
                }
            }
            if (!cb) return;
            if (const Json* err = msg.find("error"); err && !err->isNull()) {
                cb(false, *err);
                return;
            }
            const Json& res = msg["result"];
            const bool isErr = res["isError"].asBool(false);
            cb(!isErr, res);
            return;
        }

        const std::string& method = msg["method"].asString();
        if (method == "presto/command") {
            if (onCommand_) onCommand_(msg["params"]["id"].asString());
        } else if (method == "presto/buildFinished") {
            if (onBuildFinished_) onBuildFinished_(msg["params"]["ok"].asBool(false));
        } else if (method == "presto/shutdown") {
            if (!eofSignaled_.exchange(true) && onShutdown_) onShutdown_();
        }
    }

    std::atomic<bool> started_{false};
    std::atomic<bool> stopRequested_{false};
    std::atomic<bool> eofSignaled_{false};
    std::atomic<int64_t> nextId_{1};

    HWND notifyHwnd_ = nullptr;
    UINT notifyMsg_ = 0;

    std::thread reader_;
    std::mutex inMu_;
    std::deque<std::string> inQueue_;
    bool eof_ = false;

    std::mutex outMu_;
    std::mutex pendingMu_;
    std::map<int64_t, ToolCallback> pending_;

    CommandCallback onCommand_;
    BuildFinishedCallback onBuildFinished_;
    ShutdownCallback onShutdown_;
};

}  // namespace presto
