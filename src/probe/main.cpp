// probe: 画面なしで engine と protocol を動かすコマンド。人と AI エージェントが同じものを使う
#include <windows.h>

#include <fcntl.h>
#include <io.h>

#include <atomic>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "core/i18n.h"
#include "core/text.h"

// engine_commands.cpp。知らないコマンドなら nullopt
// (動かしたプログラムの終了コードをそのまま返すので、-1 を「知らない」の印には使えない)
std::optional<int> engineMain(const std::string& cmd, const std::vector<std::wstring>& args);
int engineSummary(const std::filesystem::path& path);

// コンソールの出力のコードページを起動時のものに戻す。2 回目からは何もしない (engine_commands.cpp も使う)
void restoreConsoleCodePage();

// protocol_commands.cpp。知らないコマンドなら -1
int protocolMain(const std::string& cmd, std::vector<std::wstring> args);

namespace {

// 0 なら変えていない (か、もう戻した)。Ctrl+C の処理は別スレッドで走る
std::atomic<UINT> g_oldCodePage = 0;

BOOL WINAPI restoreOnCtrl(DWORD) {
    restoreConsoleCodePage();
    return FALSE;  // 既定の動き (終了) に任せる。子は Job ごと止まる
}

bool isConsole(DWORD id) {
    DWORD mode = 0;
    return GetConsoleMode(GetStdHandle(id), &mode) != 0;
}

// 出力先がコンソールの間だけ UTF-8 にする
struct ConsoleUtf8 {
    ConsoleUtf8() {
        if (!isConsole(STD_OUTPUT_HANDLE) && !isConsole(STD_ERROR_HANDLE)) return;
        const UINT old = GetConsoleOutputCP();
        if (old == CP_UTF8 || !SetConsoleOutputCP(CP_UTF8)) return;
        g_oldCodePage = old;
        SetConsoleCtrlHandler(restoreOnCtrl, TRUE);
    }
    ~ConsoleUtf8() {
        std::fflush(stdout);
        restoreConsoleCodePage();
    }
    ConsoleUtf8(const ConsoleUtf8&) = delete;
    ConsoleUtf8& operator=(const ConsoleUtf8&) = delete;
};

int usage() {
    std::fputs(
        core::tr("使い方:\n"
                 "  probe <パス>                          構成してビルドし、要約を出す\n"
                 "  probe errors <パス>                   ビルドして、エラーと警告だけを出す\n"
                 "  probe build <パス> [ターゲット]       ビルドの出力をそのまま流す\n"
                 "  probe run <パス> <ターゲット>         ビルドして動かす\n"
                 "  probe asm <パス> <ソース>             Release のアセンブリを、ソースの行番号付きで出す\n"
                 "  probe lsp <パス> <ソース>             エラー、補完、定義ジャンプの確認\n"
                 "  probe debug <パス> <ターゲット> <ソース:行>  デバッガの確認\n"
                 "オプション:\n"
                 "  --lang ja|en                          表示言語を指定する\n"
                 "<パス> は CMake のフォルダか、単独の .cpp / .c\n"
                 "終了コード: 0 成功、1 ビルドやコンパイルのエラー、2 使い方の間違い・開けない\n"),
        stderr);
    return 2;
}

int dispatch(int argc, wchar_t** argv) {
    std::vector<std::wstring> positional;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view a(argv[i]);
        if (a == L"--lang") {
            if (i + 1 >= argc) return usage();
            const auto lang = core::parseLanguage(core::toUtf8(argv[++i]));
            if (!lang) return usage();
            core::setLanguage(*lang);
            continue;
        }
        if (a.starts_with(L"--lang=")) {
            const auto lang = core::parseLanguage(core::toUtf8(a.substr(7)));
            if (!lang) return usage();
            core::setLanguage(*lang);
            continue;
        }
        positional.emplace_back(a);
    }
    if (positional.empty()) return usage();
    const std::filesystem::path first = positional[0];
    const auto u8 = first.u8string();
    const std::string cmd(u8.begin(), u8.end());
    const std::vector<std::wstring> args(positional.begin() + 1, positional.end());

    if (const auto code = engineMain(cmd, args)) return *code;
    if (const int code = protocolMain(cmd, args); code != -1) return code;
    std::error_code ec;
    if (args.empty() && std::filesystem::exists(first, ec)) return engineSummary(first);
    return usage();
}

}  // namespace

void restoreConsoleCodePage() {
    if (const UINT old = g_oldCodePage.exchange(0)) SetConsoleOutputCP(old);
}

int wmain(int argc, wchar_t** argv) {
    // 改行を \r\n に変えず、UTF-8 のバイト列をそのまま出す
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    const ConsoleUtf8 console;
    core::setLanguage(core::detectLanguageFromDataDir());
    try {
        return dispatch(argc, argv);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", core::trf("予期しないエラー: {}", e.what()).c_str());
    } catch (...) {
        std::fprintf(stderr, "%s\n", core::tr("予期しないエラー"));
    }
    return 2;
}
