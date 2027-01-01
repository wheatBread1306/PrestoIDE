// glsl-check.exe の純粋な部分。本体や他のプラグインに頼らず、SDK だけを使う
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

// ネットワークやデバイスを指す #include (開くだけで利用者の資格情報が相手に送られる)。1 つでもあれば glslang に渡さない。
// 今の使い方の glslang は取り込みを開かないが、版や引数が変わっても漏れないように、渡す前に断る。
// glslang と同じく、行の継ぎ (\ と改行) とコメントをまたいで読む。マクロで書いた名前は glslang が受け付けない
inline std::vector<Message> remoteIncludes(std::string_view text) {
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    // 改行を '\n' に揃え、行の継ぎを外す。外した改行は次の改行の後に足して、行番号を保つ
    std::string joined;
    size_t owed = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const auto newline = [&](size_t at) -> size_t {
            if (at >= text.size() || (text[at] != '\n' && text[at] != '\r')) return 0;
            return text[at] == '\r' && at + 1 < text.size() && text[at + 1] == '\n' ? 2 : 1;
        };
        if (const size_t n = text[i] == '\\' ? newline(i + 1) : 0) {
            ++owed;
            i += n;
        } else if (const size_t end = newline(i)) {
            joined.append(1 + owed, '\n');
            owed = 0;
            i += end - 1;
        } else {
            joined += text[i];
        }
    }

    const auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\v' || c == '\f'; };
    // line の先頭が "# include" なら、その後ろ (名前の始まり)。違えば npos
    const auto afterInclude = [&](std::string_view line) {
        size_t i = 0;
        const auto skip = [&] {
            while (i < line.size() && isSpace(line[i])) ++i;
        };
        skip();
        if (i >= line.size() || line[i] != '#') return std::string_view::npos;
        ++i;
        skip();
        if (line.compare(i, 7, "include") != 0) return std::string_view::npos;
        i += 7;
        skip();
        return i;
    };

    std::vector<Message> out;
    std::string line;  // コメントを空白にした 1 行
    int number = 1;
    int hash = 0;  // この行の '#' より前にコメントがまたいだ行の数 (診断は '#' のある行に付ける)
    owed = 0;
    const auto finish = [&] {
        if (size_t i = afterInclude(line); i != std::string_view::npos && i < line.size() && (line[i] == '"' || line[i] == '<')) {
            const size_t close = line.find(line[i] == '<' ? '>' : '"', i + 1);
            std::string name = line.substr(i + 1, close == std::string::npos ? std::string::npos : close - i - 1);
            std::string_view s = name;
            while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
            const auto sep = [](char c) { return c == '\\' || c == '/'; };
            if ((s.size() >= 2 && sep(s[0]) && sep(s[1])) || (s.size() >= 3 && sep(s[0]) && s[1] == '?' && s[2] == '?'))
                out.push_back({number + hash, true, "ネットワークやデバイスのパスは取り込めません: " + name});
        }
        line.clear();
        number += 1 + static_cast<int>(owed);
        owed = 0;
        hash = 0;
    };
    for (size_t i = 0; i < joined.size();) {
        const char c = joined[i];
        if (joined.compare(i, 2, "//") == 0) {
            while (i < joined.size() && joined[i] != '\n') ++i;
        } else if (joined.compare(i, 2, "/*") == 0) {
            const size_t close = joined.find("*/", i + 2);
            const size_t end = close == std::string::npos ? joined.size() : close + 2;
            owed += static_cast<size_t>(std::count(joined.begin() + i, joined.begin() + end, '\n'));  // コメントは 1 つの空白
            line += ' ';
            i = end;
        } else if (c == '"' || (c == '<' && afterInclude(line) == line.size())) {
            // 名前の中の // はコメントではない
            const char close = c == '<' ? '>' : '"';
            line += c;
            for (++i; i < joined.size() && joined[i] != '\n'; ++i) {
                line += joined[i];
                if (joined[i] == close) {
                    ++i;
                    break;
                }
            }
        } else if (c == '#' && std::ranges::all_of(line, isSpace)) {
            hash = static_cast<int>(owed);
            line += c;
            ++i;
        } else if (c == '\n') {
            finish();
            ++i;
        } else {
            line += c;
            ++i;
        }
    }
    finish();
    return out;
}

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
