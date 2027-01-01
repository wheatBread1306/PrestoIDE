#include "app/debug_text.h"

#include <cctype>
#include <cstring>
#include <string_view>
#include <utility>

#include "core/text.h"

namespace app {

std::string expressionAt(const std::string& line, int from, int to) {
    const auto at = [&](int i) { return static_cast<unsigned char>(line[static_cast<size_t>(i)]); };
    const auto word = [&](int i) { return std::isalnum(at(i)) || at(i) == '_' || at(i) >= 0x80; };
    if (from < 0 || from >= to || to > static_cast<int>(line.size()) || !word(from) || std::isdigit(at(from))) return {};
    int start = from;
    for (;;) {
        int i = start;
        if (i >= 1 && at(i - 1) == '.') i -= 1;
        else if (i >= 2 && ((at(i - 2) == '-' && at(i - 1) == '>') || (at(i - 2) == ':' && at(i - 1) == ':'))) i -= 2;
        else break;
        int w = i;
        while (w > 0 && word(w - 1)) --w;
        if (w == i) return {};  // f(x).y や a[i].b の途中。左を切り捨てると、別の変数を指してしまう
        start = w;
    }
    return line.substr(static_cast<size_t>(start), static_cast<size_t>(to - start));
}

std::string shortName(const std::string& function) {
    if (function.find("operator") != std::string::npos) return function;  // 名前の中に () や空白や < がある
    // 引数は、< > と ( ) の外で最後に開く括弧から。`anonymous namespace' や <lambda_1> は崩さない
    size_t end = function.size(), start = 0;
    int angle = 0, round = 0;
    for (size_t i = 0; i < function.size(); ++i) {
        const char c = function[i];
        if (c == '<') ++angle;
        else if (c == '>' && angle > 0) --angle;
        else if (angle > 0) continue;
        else if (c == '`') {
            const size_t close = function.find('\'', i);
            if (close == std::string::npos) return function;
            i = close;
        } else if (c == '(') {
            if (round++ == 0) {
                if (function.compare(i, 21, "(anonymous namespace)") == 0) {
                    --round;
                    i += 20;
                } else {
                    end = i;
                }
            }
        } else if (c == ')' && round > 0) --round;
        else if (c == ' ' && round == 0 && i < end) start = i + 1;
    }
    if (angle != 0 || round != 0 || end <= start) return function;
    return function.substr(start, end - start);
}

std::string shorten(const std::string& s, size_t bytes) {
    if (s.size() <= bytes) return s;
    while (bytes > 0 && (static_cast<unsigned char>(s[bytes]) & 0xC0) == 0x80) --bytes;
    return s.substr(0, bytes) + "…";
}

std::string oneLine(const std::string& s, size_t bytes) {
    std::string r = shorten(s, bytes);
    for (char& c : r)
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    return r;
}

std::string evaluationError(const std::string& error) {
    const size_t mark = error.find("error: ");  // 前に「既定の言語で…」などの前置きが付くことがある
    const size_t from = mark == std::string::npos ? 0 : mark + 7;
    std::string s = error.substr(from, error.find('\n', from) - from);
    if (s.starts_with("<user expression"))
        if (const size_t at = s.find(": "); at != std::string::npos) s.erase(0, at + 2);
    return s;
}

std::string AdapterNoise::feed(const std::string& text) {
    constexpr size_t kMaxHeld = 64 * 1024;
    static constexpr std::string_view head = "Traceback (most recent call last):";
    held_ += text;
    std::string out;
    for (;;) {
        const size_t at = held_.find(head);
        if (at == std::string::npos) return out + flush();
        out += held_.substr(0, at);
        held_.erase(0, at);
        // 字下げのない最初の行 (エラーの名前) までが 1 件
        size_t line = held_.find('\n');
        while (line != std::string::npos && line + 1 < held_.size() && (held_[line + 1] == ' ' || held_[line + 1] == '\r' || held_[line + 1] == '\n'))
            line = held_.find('\n', line + 1);
        const size_t end = line == std::string::npos || line + 1 >= held_.size() ? std::string::npos : held_.find('\n', line + 1);
        if (end == std::string::npos) {
            if (held_.size() > kMaxHeld) return out + flush();  // 終わりが来ない。溜め続けない
            return out;  // 続きを待つ
        }
        const std::string trace = held_.substr(0, end + 1);
        held_.erase(0, end + 1);
        if (trace.find("codelldb") == std::string::npos || trace.find("Signal 2 ignored") == std::string::npos) out += trace;
    }
}

std::string AdapterNoise::flush() { return std::exchange(held_, {}); }

void copyText(HWND owner, const std::string& utf8) {
    const std::wstring w = core::toWide(utf8);
    const size_t bytes = (w.size() + 1) * sizeof(wchar_t);
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    const HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes);
    void* p = g ? GlobalLock(g) : nullptr;
    if (p) {
        memcpy(p, w.c_str(), bytes);
        GlobalUnlock(g);
    }
    if (g && (!p || !SetClipboardData(CF_UNICODETEXT, g))) GlobalFree(g);
    CloseClipboard();
}

}  // namespace app
