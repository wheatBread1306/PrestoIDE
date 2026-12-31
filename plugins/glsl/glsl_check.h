// glsl-check.exe の純粋な部分。本体や他のプラグインに頼らず、SDK の JSON だけを使う
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "presto_plugin.h"

namespace glsl {

constexpr size_t kMaxCheckBytes = 1024 * 1024;
constexpr size_t kMaxFrame = 16 * 1024 * 1024;  // 壊れた長さで際限なく溜めない

// Content-Length の区切り。壊れたら broken() が真になり、以後は何も返さない
class FrameDecoder {
public:
    std::vector<std::string> feed(std::string_view chunk) {
        std::vector<std::string> out;
        if (broken_) return out;
        buf_.append(chunk);
        for (;;) {
            const size_t head = buf_.find("\r\n\r\n");
            if (head == std::string::npos) {
                if (buf_.size() > 8192) broken_ = true;
                return out;
            }
            const size_t key = buf_.find("Content-Length:");
            const size_t len = key < head ? std::strtoull(buf_.c_str() + key + 15, nullptr, 10) : 0;
            if (head > 8192 || len == 0 || len > kMaxFrame) {
                broken_ = true;
                return out;
            }
            if (buf_.size() < head + 4 + len) return out;
            out.push_back(buf_.substr(head + 4, len));
            buf_.erase(0, head + 4 + len);
        }
    }
    bool broken() const { return broken_; }

private:
    std::string buf_;
    bool broken_ = false;
};

inline std::string encodeFrame(const std::string& body) { return "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body; }

// file URI のパス部分をパーセント復号した UTF-8 (区切りは \)。file でなければ空
inline std::string uriToUtf8Path(std::string_view uri) {
    if (!uri.starts_with("file://")) return {};
    uri.remove_prefix(7);
    std::string s;
    for (size_t i = 0; i < uri.size(); ++i) {
        const auto hex = [&](size_t k) { return std::isxdigit(static_cast<unsigned char>(uri[k])) != 0; };
        if (uri[i] == '%' && i + 2 < uri.size() && hex(i + 1) && hex(i + 2)) {
            s += static_cast<char>(std::strtol(std::string(uri.substr(i + 1, 2)).c_str(), nullptr, 16));
            i += 2;
        } else {
            s += uri[i];
        }
    }
    if (s.size() >= 3 && s[0] == '/' && s[2] == ':') s.erase(0, 1);  // /C:/x
    else if (!s.empty() && s[0] != '/') s = "//" + s;                // file://server/share
    std::replace(s.begin(), s.end(), '/', '\\');
    return s;
}

// コメントを空白にする (改行は残す)
inline std::string stripComments(std::string_view s) {
    std::string out(s);
    for (size_t i = 0; i < out.size();) {
        if (out.compare(i, 2, "//") == 0) {
            while (i < out.size() && out[i] != '\n') out[i++] = ' ';
        } else if (out.compare(i, 2, "/*") == 0) {
            const size_t close = out.find("*/", i + 2);
            const size_t end = close == std::string::npos ? out.size() : close + 2;
            for (; i < end; ++i)
                if (out[i] != '\n') out[i] = ' ';
        } else {
            ++i;
        }
    }
    return out;
}

inline std::string lowerExt(const std::filesystem::path& p) {
    std::string out;
    const std::filesystem::path ext = p.extension();
    for (const wchar_t ch : ext.native()) {
        if (ch >= 0x80) return {};
        out.push_back(static_cast<char>(std::tolower(static_cast<int>(ch))));
    }
    return out;
}

// 拡張子、a.frag.glsl の形、#pragma shader_stage の順。GLSL でなければ空
inline std::string stageOf(const std::filesystem::path& path, std::string_view text) {
    static const std::set<std::string> stages{".vert", ".frag", ".geom", ".comp", ".tesc", ".tese"};
    const std::string ext = lowerExt(path);
    if (stages.contains(ext)) return ext.substr(1);
    if (ext != ".glsl") return {};
    if (const std::string inner = lowerExt(path.stem()); stages.contains(inner)) return inner.substr(1);
    static const std::regex pragma(R"(#\s*pragma\s+shader_stage\s*\(\s*(\w+)\s*\))");
    const std::string code = stripComments(text);
    std::smatch m;
    if (std::regex_search(code, m, pragma)) {
        const std::string name = m[1].str();
        if (name == "vertex") return "vert";
        if (name == "compute") return "comp";
        if (name == "geometry") return "geom";
        if (name == "tesscontrol") return "tesc";
        if (name == "tesseval") return "tese";
    }
    return "frag";
}

inline bool hasMain(const std::string& code) {
    static const std::regex re(R"(\bvoid\s+main\s*\()");
    return std::regex_search(code, re);
}

inline bool hasMainImage(const std::string& code) {
    static const std::regex re(R"(\bmainImage\s*\()");
    return std::regex_search(code, re);
}

// main も mainImage も無いファイルは、他から読まれる部品なので検査しない
inline bool isCheckable(std::string_view text) {
    const std::string code = stripComments(text);
    return hasMain(code) || hasMainImage(code);
}

// glslang に渡す全文。mainImage だけの Shadertoy 形式は、本体のプレビューと同じ形に補う (行番号は変えない)
inline std::string checkSource(std::string_view user) {
    const std::string code = stripComments(user);
    if (hasMain(code) || !hasMainImage(code)) return std::string(user);
    std::string body(user);
    // 先頭の #version は空行にする (補う側が #version を書くため)
    if (const size_t at = code.find_first_not_of(" \t\r\n"); at != std::string::npos && code.compare(at, 8, "#version") == 0) {
        size_t end = body.find('\n', at);
        if (end == std::string::npos) end = body.size();
        body.erase(at, end - at);
    }
    std::string out =
        "#version 300 es\n"
        "precision highp float;\n"
        "precision highp int;\n"
        "uniform vec3 iResolution;\n"
        "uniform float iTime;\n"
        "uniform float iTimeDelta;\n"
        "uniform int iFrame;\n"
        "uniform vec4 iMouse;\n"
        "out vec4 prestoFragColor;\n"
        "#line 1\n" +
        body;
    if (out.back() != '\n') out += '\n';
    out +=
        "void main() {\n"
        "  vec4 prestoColor = vec4(0.0, 0.0, 0.0, 1.0);\n"
        "  mainImage(prestoColor, gl_FragCoord.xy);\n"
        "  prestoFragColor = prestoColor;\n"
        "}\n";
    return out;
}

struct Message {
    int line = 1;
    bool error = true;
    std::string text;
};

// "ERROR: <ファイル>:<行>: <文>" を読む。要約の行と重複は捨てる。
// 長い識別子を引用した行で std::regex が例外を投げるので、手で読む
inline std::vector<Message> parseLog(std::string_view log) {
    constexpr std::string_view kSpace = " \t";
    const auto skipSpace = [&](std::string_view& s) { s.remove_prefix(std::min(s.find_first_not_of(kSpace), s.size())); };
    std::vector<Message> out;
    std::set<std::string> seen;
    for (size_t at = 0; at < log.size();) {
        size_t eol = log.find('\n', at);
        if (eol == std::string_view::npos) eol = log.size();
        std::string_view line = log.substr(at, eol - at);
        at = eol + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
        Message msg;
        if (line.starts_with("ERROR:")) line.remove_prefix(6);
        else if (line.starts_with("WARNING:")) msg.error = false, line.remove_prefix(8);
        else continue;
        skipSpace(line);
        // <ファイル>:<行>: の形なら行番号を取る。ファイル名に空白とコロンは無い
        bool located = false;
        if (const size_t colon = line.find_first_of(": \t"); colon != 0 && colon != std::string_view::npos && line[colon] == ':') {
            size_t i = colon + 1;
            int number = 0;
            for (; i < line.size() && line[i] >= '0' && line[i] <= '9'; ++i) number = std::min(number * 10 + (line[i] - '0'), 100000000);
            if (i > colon + 1 && i < line.size() && line[i] == ':') {
                located = true;
                msg.line = std::max(1, number);
                line.remove_prefix(i + 1);
                skipSpace(line);
            }
        }
        msg.text = std::string(line);
        if (located) {
            if (msg.text == "'' : compilation terminated") continue;  // 直前のエラーの繰り返し
        } else if (msg.text.empty() || msg.text.find("compilation error") != std::string::npos ||
                   msg.text.find("No code generated") != std::string::npos || msg.text.find("SPIR-V") != std::string::npos) {
            continue;
        }
        if (seen.insert(std::to_string(msg.line) + (msg.error ? "E" : "W") + msg.text).second) out.push_back(std::move(msg));
    }
    return out;
}

// 行全体に下線を引く診断の配列
inline presto::Json toLsp(const std::vector<Message>& list, std::string_view text) {
    std::vector<size_t> lengths;
    for (size_t at = 0;;) {
        const size_t eol = text.find('\n', at);
        size_t len = (eol == std::string_view::npos ? text.size() : eol) - at;
        if (len && text[at + len - 1] == '\r') --len;
        lengths.push_back(len);
        if (eol == std::string_view::npos) break;
        at = eol + 1;
    }
    presto::Json out = presto::Json::makeArray();
    for (const auto& m : list) {
        const int line = std::clamp(m.line - 1, 0, static_cast<int>(lengths.size()) - 1);
        const auto pos = [&](size_t col) {
            return presto::Json::makeObject().set("line", line).set("character", static_cast<int>(col));
        };
        auto range = presto::Json::makeObject();
        range.set("start", pos(0)).set("end", pos(lengths[static_cast<size_t>(line)]));
        auto item = presto::Json::makeObject();
        item.set("range", std::move(range)).set("severity", m.error ? 1 : 2).set("source", "glslang").set("message", m.text);
        out.push(std::move(item));
    }
    return out;
}

}  // namespace glsl
