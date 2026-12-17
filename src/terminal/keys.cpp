// キーを win32-input-mode の列にする。ConPTY が起動時に ESC[?9001h で求めてくる形
#include "terminal/screen.h"

namespace terminal {

namespace {
// windows.h の定数と同じ値 (screen.h は windows.h を読まない)
constexpr unsigned kVkReturn = 0x0D;
constexpr unsigned kRightAlt = 0x0001;
constexpr unsigned kLeftAlt = 0x0002;
constexpr unsigned kRightCtrl = 0x0004;
constexpr unsigned kLeftCtrl = 0x0008;
constexpr unsigned kShift = 0x0010;
}  // namespace

std::string encodeKey(unsigned vk, unsigned scan, char16_t unicode, unsigned controlState) {
    const std::string head = "\x1b[" + std::to_string(vk) + ";" + std::to_string(scan) + ";" +
                             std::to_string(static_cast<unsigned>(unicode)) + ";";
    const std::string tail = ";" + std::to_string(controlState) + ";1_";
    return head + "1" + tail + head + "0" + tail;
}

std::string encodeTerminalKey(unsigned vk, unsigned scan, char16_t unicode, unsigned controlState, bool bracketedPaste) {
    constexpr unsigned kAltOrCtrl = kRightAlt | kLeftAlt | kRightCtrl | kLeftCtrl;
    if (bracketedPaste && vk == kVkReturn && (controlState & kShift) != 0 && (controlState & kAltOrCtrl) == 0)
        controlState = (controlState & ~kShift) | kLeftAlt;
    return encodeKey(vk, scan, unicode, controlState);
}

PasteAction choosePasteAction(ClipboardFormats formats, bool bracketedPaste) {
    if (formats.text) return PasteAction::Text;
    if (formats.image && bracketedPaste) return PasteAction::ImageKey;
    if (formats.files) return PasteAction::FilePaths;
    return PasteAction::None;
}

std::string formatDropPaths(const std::vector<std::string>& paths) {
    std::string out;
    for (const std::string& p : paths) {
        if (p.empty()) continue;
        if (!out.empty()) out += ' ';
        if (p.find_first_of(" \t") != std::string::npos) {
            out += '"';
            out += p;
            out += '"';
        } else {
            out += p;
        }
    }
    return out;
}

}  // namespace terminal
