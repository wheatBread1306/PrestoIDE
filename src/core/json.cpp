#include "core/json.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <stdexcept>

#include "core/i18n.h"

namespace json {

const Value Value::kNull{};

const Value* Value::find(std::string_view key) const {
    for (const auto& m : object)
        if (m.key == key) return &m.value;
    return nullptr;
}

const Value& Value::operator[](std::string_view key) const {
    const Value* v = find(key);
    return v ? *v : kNull;
}

Value& Value::set(std::string_view key, Value v) {
    if (!isObject()) *this = makeObject();
    for (auto& m : object) {
        if (m.key == key) {
            m.value = std::move(v);
            return *this;
        }
    }
    object.push_back(Member{std::string(key), std::move(v)});
    return *this;
}

Value& Value::push(Value v) {
    if (!isArray()) *this = makeArray();
    array.push_back(std::move(v));
    return *this;
}

namespace {

constexpr int kMaxDepth = 512;
constexpr uint32_t kReplacement = 0xFFFD;

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

class Parser {
public:
    Parser(std::string_view s, size_t maxValues) : s_(s), maxValues_(maxValues) {}

    Value document() {
        Value v = value(0);
        skipWs();
        if (i_ != s_.size()) fail(core::tr("余分な文字があります"));
        return v;
    }

private:
    std::string_view s_;
    size_t i_ = 0;
    size_t maxValues_;
    size_t values_ = 0;

    [[noreturn]] void fail(const std::string& msg) const {
        throw std::runtime_error(core::trf("JSON: {} (位置 {})", msg, i_));
    }

    void skipWs() {
        while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) ++i_;
    }

    bool peek(char c) {
        skipWs();
        return i_ < s_.size() && s_[i_] == c;
    }

    void expect(char c) {
        if (!peek(c)) fail(core::trf("'{}' が必要です", c));
        ++i_;
    }

    bool literal(std::string_view w) {
        if (s_.substr(i_, w.size()) != w) return false;
        i_ += w.size();
        return true;
    }

    // depth は、この値を囲んでいる配列とオブジェクトの数
    Value value(int depth) {
        skipWs();
        if (i_ >= s_.size()) fail(core::tr("途中で終わっています"));
        const char c = s_[i_];
        if ((c == '{' || c == '[') && depth >= kMaxDepth) fail(core::tr("入れ子が深すぎます"));
        if (++values_ > maxValues_) fail(core::tr("値が多すぎます"));
        if (c == '{') {
            ++i_;
            Value v = Value::makeObject();
            if (peek('}')) { ++i_; return v; }
            for (;;) {
                if (!peek('"')) fail(core::tr("キー（文字列）が必要です"));
                std::string key = str();
                expect(':');
                v.object.push_back(Member{std::move(key), value(depth + 1)});
                if (peek(',')) { ++i_; continue; }
                expect('}');
                return v;
            }
        }
        if (c == '[') {
            ++i_;
            Value v = Value::makeArray();
            if (peek(']')) { ++i_; return v; }
            for (;;) {
                v.array.push_back(value(depth + 1));
                if (peek(',')) { ++i_; continue; }
                expect(']');
                return v;
            }
        }
        if (c == '"') return Value(str());
        if (literal("true")) return Value(true);
        if (literal("false")) return Value(false);
        if (literal("null")) return Value();
        if (c == '-' || (c >= '0' && c <= '9')) return Value(number());
        fail(core::tr("想定外の文字です"));
    }

    void digits() {
        const size_t start = i_;
        while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
        if (i_ == start) fail(core::tr("数値が不正です"));
    }

    double number() {
        const size_t start = i_;
        literal("-");
        if (!literal("0")) digits();  // 先頭の 0 の後に数字は続けられない
        if (literal(".")) digits();
        if (literal("e") || literal("E")) {
            if (!literal("+")) literal("-");
            digits();
        }
        double d = 0;
        const auto [p, ec] = std::from_chars(s_.data() + start, s_.data() + i_, d);
        if (ec != std::errc() || p != s_.data() + i_) fail(core::tr("数値が範囲外です"));
        return d;
    }

    uint32_t hex4() {
        if (i_ + 4 > s_.size()) fail(core::tr("\\u の後に16進数4桁が必要です"));
        uint32_t v = 0;
        for (int k = 0; k < 4; ++k) {
            const char h = s_[i_++];
            v <<= 4;
            if (h >= '0' && h <= '9') v |= h - '0';
            else if (h >= 'a' && h <= 'f') v |= h - 'a' + 10;
            else if (h >= 'A' && h <= 'F') v |= h - 'A' + 10;
            else fail(core::tr("16進数が不正です"));
        }
        return v;
    }

    uint32_t unicodeEscape() {
        const uint32_t cp = hex4();
        if (cp < 0xD800 || cp > 0xDFFF) return cp;
        if (cp < 0xDC00) {
            const size_t next = i_;
            if (literal("\\u")) {
                const uint32_t lo = hex4();
                if (lo >= 0xDC00 && lo <= 0xDFFF) return 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i_ = next;  // 組ではなかった。次の \u は独立した文字として読み直す
            }
        }
        return kReplacement;
    }

    std::string str() {
        ++i_;  // 開きの "
        std::string out;
        for (;;) {
            if (i_ >= s_.size()) fail(core::tr("文字列が閉じていません"));
            const char c = s_[i_++];
            if (c == '"') return out;
            if (c != '\\') { out += c; continue; }
            if (i_ >= s_.size()) fail(core::tr("文字列が閉じていません"));
            switch (s_[i_++]) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': appendUtf8(out, unicodeEscape()); break;
                default: fail(core::tr("不正なエスケープです"));
            }
        }
    }
};

// s[i] から始まる正しい UTF-8 の長さ。不正なら 0
size_t sequenceLength(std::string_view s, size_t i) {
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

void dumpString(std::string& out, std::string_view s) {
    static constexpr char kHex[] = "0123456789abcdef";
    out += '"';
    for (size_t i = 0; i < s.size();) {
        const char c = s[i];
        const size_t n = sequenceLength(s, i);
        if (n == 0) {
            appendUtf8(out, kReplacement);  // 相手が JSON 全体を拒否しないよう、壊れたバイトだけ置き換える
            ++i;
            continue;
        }
        if (n > 1) {
            out.append(s, i, n);
            i += n;
            continue;
        }
        ++i;
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    out += "\\u00";
                    out += kHex[c >> 4];
                    out += kHex[c & 15];
                } else {
                    out += c;
                }
        }
    }
    out += '"';
}

void dumpNumber(std::string& out, double d) {
    if (!std::isfinite(d)) {
        out += "null";  // JSON では表せない
        return;
    }
    char buf[40];
    const bool isInt = std::abs(d) < 9007199254740992.0 && d == std::trunc(d);
    const auto r = isInt ? std::to_chars(buf, buf + sizeof buf, static_cast<long long>(d))
                         : std::to_chars(buf, buf + sizeof buf, d);
    out.append(buf, r.ptr);
}

void dumpTo(std::string& out, const Value& v) {
    switch (v.type) {
        case Value::Type::Null: out += "null"; break;
        case Value::Type::Bool: out += v.boolean ? "true" : "false"; break;
        case Value::Type::Number: dumpNumber(out, v.number); break;
        case Value::Type::String: dumpString(out, v.string); break;
        case Value::Type::Array: {
            out += '[';
            bool first = true;
            for (const auto& e : v.array) {
                if (!first) out += ',';
                first = false;
                dumpTo(out, e);
            }
            out += ']';
            break;
        }
        case Value::Type::Object: {
            out += '{';
            bool first = true;
            for (const auto& m : v.object) {
                if (!first) out += ',';
                first = false;
                dumpString(out, m.key);
                out += ':';
                dumpTo(out, m.value);
            }
            out += '}';
            break;
        }
    }
}

}  // namespace

Value parse(std::string_view text, size_t maxValues) {
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);  // UTF-8 BOM
    return Parser(text, maxValues).document();
}

std::string dump(const Value& v) {
    std::string out;
    dumpTo(out, v);
    return out;
}

}  // namespace json
