// キーの組み合わせ。"Ctrl+Shift+F9" の形と相互に変換する
#pragma once
#include <windows.h>

#include <optional>
#include <string>
#include <string_view>

namespace ui {

struct KeyChord {
    UINT vk = 0;
    bool ctrl = false, shift = false, alt = false;
    bool operator==(const KeyChord&) const = default;
};
// 修飾は Ctrl / Shift / Alt (順不同、大文字小文字は問わない)。
// キーの名前: A-Z、0-9、F1-F24、Enter、Esc、Space、Tab、Up、Down、Left、Right、Home、End、PageUp、PageDown、
// Insert、Delete、Backspace、Menu (アプリケーションキー)、Slash、BracketLeft、BracketRight、Minus、Equal。不正なら nullopt
std::optional<KeyChord> parseChord(std::string_view s);
std::string chordText(const KeyChord& c);  // 必ず Ctrl+Alt+Shift+キー の順。名前は上の表のまま

}  // namespace ui
