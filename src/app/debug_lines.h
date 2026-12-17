// デバッグ中に編集した行と、動いているプログラムの行の対応。
// プログラムは始めたときの内容のままなので、途中で書き換えても、止まった行とブレークポイントがずれないようにする
#pragma once
#include <filesystem>
#include <map>
#include <string>

#include "app/asm_lines.h"
#include "editor/editor_area.h"

namespace app {

class DebugLines {
public:
    explicit DebugLines(editor::EditorArea& editor) : editor_(editor) {}
    void begin();                            // 今の内容で動き始めた
    void end() { files_.clear(); }
    void opened(const editor::Document& d);  // 始めた後に開いた
    void changed(const editor::Document& d);

    int program(const std::filesystem::path& file, int line);  // 今の行 → プログラムの行。どちらも 1 始まり
    int source(const std::filesystem::path& file, int line);   // プログラムの行 → 今の行。消えた行は 0

private:
    struct File {
        LineTrack track;
        bool behind = false;  // 編集をまだ取り込んでいない
    };
    LineTrack* track(const std::filesystem::path& file);

    editor::EditorArea& editor_;
    std::map<std::wstring, File> files_;  // キーは core::pathKey
};

}  // namespace app
