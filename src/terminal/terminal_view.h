// ターミナル (ConPTY + libvterm + DirectWrite)。親に貼る子ウィンドウ 1 枚。UI スレッドで使う
#pragma once
#include <windows.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "core/post.h"
#include "project/project.h"

namespace terminal {

struct Theme {
    std::wstring font = L"Cascadia Mono";  // 無ければ Consolas。日本語は DirectWrite の代替フォントに任せる
    float fontPt = 11.0f;
    COLORREF fg = RGB(0xD4, 0xD4, 0xD4), bg = RGB(0x1E, 0x1F, 0x22);
    COLORREF selection = RGB(0x2F, 0x4B, 0x73), cursor = RGB(0xE0, 0xE0, 0xE0);
    COLORREF ansi[16] = {RGB(0x1E, 0x1F, 0x22), RGB(0xE0, 0x6C, 0x75), RGB(0x98, 0xC3, 0x79), RGB(0xE5, 0xC0, 0x7B),
                         RGB(0x61, 0xAF, 0xEF), RGB(0xC6, 0x78, 0xDD), RGB(0x56, 0xB6, 0xC2), RGB(0xD4, 0xD4, 0xD4),
                         RGB(0x6B, 0x6F, 0x78), RGB(0xF0, 0x7C, 0x85), RGB(0xA8, 0xD3, 0x89), RGB(0xF5, 0xD0, 0x8B),
                         RGB(0x71, 0xBF, 0xFF), RGB(0xD6, 0x88, 0xED), RGB(0x66, 0xC6, 0xD2), RGB(0xFF, 0xFF, 0xFF)};
};

struct Events {
    std::function<void(std::string title)> onTitle;
    std::function<void(int exitCode)> onExit;
    std::function<void()> onOutput;
    // ターミナルに渡さず親が処理するキー (Ctrl+Tab や F5 など) なら true を返す。WM_KEYDOWN / WM_SYSKEYDOWN の vk
    std::function<bool(UINT vk, bool ctrl, bool shift, bool alt)> filterKey;
    // Ctrl+クリックされた "path:line:col"。相対パスは起動時のフォルダ基準で絶対にしてある
    std::function<void(std::filesystem::path file, int line, int col)> onOpenFile;
    // Ctrl+クリックされた http(s) URL (0.0.0.0 は localhost に置換済み)
    std::function<void(std::string url)> onOpenUrl;
};

// pwsh → Windows PowerShell の順に探す。project の環境と root を渡せば、そのフォルダで cmake や cl が使える状態になる
project::LaunchSpec defaultShell(const core::Environment& env, const std::filesystem::path& cwd);

class View {
public:
    static std::unique_ptr<View> create(HWND parent, const Theme& theme, core::Post post, Events events);
    virtual ~View() = default;  // 動いているものは子孫ごと終了

    virtual HWND hwnd() const = 0;  // 大きさは親が SetWindowPos で決める。DPI の変化は WM_DPICHANGED_AFTERPARENT で自分で追う
    // 動いているものがあれば終わらせてから、画面を残したまま新しく始める
    virtual bool start(const project::LaunchSpec& spec, std::string* error = nullptr) = 0;
    virtual bool running() const = 0;
    virtual void kill() = 0;
    virtual void sendText(std::string_view utf8) = 0;   // キー入力と同じ扱いでプログラムへ
    virtual void pasteText(std::string_view utf8) = 0;  // 貼り付けとして送る (bracketed paste 対応)
    virtual void print(std::string_view utf8) = 0;      // プログラムを通さず画面に出す (「終了コード 0」など)
    virtual void clear() = 0;
    virtual std::string text() const = 0;  // スクロールバックを含む全文 (テスト用)
    virtual bool mouseReporting() const = 0;  // 中のプログラムがマウスの報告を求めているか (テスト用)
};

}  // namespace terminal
