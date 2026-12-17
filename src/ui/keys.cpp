#include "ui/keys.h"

namespace ui {
namespace {

struct KeyName {
    const char* name;
    UINT vk;
};
constexpr KeyName keyNames[] = {
    {"Enter", VK_RETURN}, {"Esc", VK_ESCAPE}, {"Space", VK_SPACE}, {"Tab", VK_TAB},
    {"Up", VK_UP}, {"Down", VK_DOWN}, {"Left", VK_LEFT}, {"Right", VK_RIGHT},
    {"Home", VK_HOME}, {"End", VK_END}, {"PageUp", VK_PRIOR}, {"PageDown", VK_NEXT},
    {"Insert", VK_INSERT}, {"Delete", VK_DELETE}, {"Backspace", VK_BACK}, {"Menu", VK_APPS},
    {"Slash", VK_OEM_2}, {"Backslash", VK_OEM_5}, {"\\", VK_OEM_5}, {"BracketLeft", VK_OEM_4}, {"BracketRight", VK_OEM_6},
    {"Minus", VK_OEM_MINUS}, {"Equal", VK_OEM_PLUS},
};

char upperKey(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }

bool sameKeyName(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (upperKey(a[i]) != upperKey(b[i])) return false;
    }
    return true;
}

UINT parseKey(std::string_view s) {
    if (s.size() == 1) {
        const char c = upperKey(s[0]);
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return static_cast<UINT>(c);
    }
    if ((s.size() == 2 || s.size() == 3) && upperKey(s[0]) == 'F' && s[1] != '0') {
        UINT n = 0;
        bool digits = true;
        for (const char c : s.substr(1)) {
            digits = digits && c >= '0' && c <= '9';
            n = n * 10 + static_cast<UINT>(c - '0');
        }
        if (digits) return n <= 24 ? VK_F1 + n - 1 : 0;
    }
    for (const auto& k : keyNames) {
        if (sameKeyName(s, k.name)) return k.vk;
    }
    return 0;
}

}  // namespace

std::optional<KeyChord> parseChord(std::string_view s) {
    KeyChord c;
    for (size_t plus; (plus = s.find('+')) != std::string_view::npos; s.remove_prefix(plus + 1)) {
        const auto name = s.substr(0, plus);
        if (sameKeyName(name, "Ctrl")) {
            c.ctrl = true;
        } else if (sameKeyName(name, "Shift")) {
            c.shift = true;
        } else if (sameKeyName(name, "Alt")) {
            c.alt = true;
        } else {
            return std::nullopt;
        }
    }
    c.vk = parseKey(s);
    if (!c.vk) return std::nullopt;
    return c;
}

std::string chordText(const KeyChord& c) {
    std::string name;
    if ((c.vk >= 'A' && c.vk <= 'Z') || (c.vk >= '0' && c.vk <= '9')) {
        name = static_cast<char>(c.vk);
    } else if (c.vk >= VK_F1 && c.vk <= VK_F24) {
        name = "F" + std::to_string(c.vk - VK_F1 + 1);
    } else {
        for (const auto& k : keyNames) {
            if (k.vk == c.vk) name = k.name;
        }
    }
    if (name.empty()) return {};  // 表に無いキー
    return (c.ctrl ? std::string("Ctrl+") : std::string()) + (c.alt ? "Alt+" : "") + (c.shift ? "Shift+" : "") + name;
}

}  // namespace ui
