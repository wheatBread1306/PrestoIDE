// ConPTY の正解テスト。cmd と pwsh を実際に動かす。自分が起動した PID だけを見る
#define DOCTEST_CONFIG_IMPLEMENT
#include <windows.h>

#include <tlhelp32.h>

#include <doctest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "core/process.h"
#include "terminal/pty.h"
#include "terminal/screen.h"
#include "terminal/terminal_view.h"

using namespace terminal;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {
project::LaunchSpec cmdSpec(std::vector<std::wstring> args) {
    project::LaunchSpec s;
    s.env = core::currentEnvironment();
    s.exe = std::filesystem::path(s.env[L"SystemRoot"]) / L"System32" / L"cmd.exe";
    s.args = std::move(args);
    s.cwd = std::filesystem::temp_directory_path();
    return s;
}

struct Session {
    std::shared_ptr<std::atomic<int>> wakes = std::make_shared<std::atomic<int>>(0);  // 破棄の後に呼ばれてもよいように
    std::unique_ptr<Pty> pty;
    std::string raw;
    Screen screen;
    bool ended = false;
    int exitCode = -1;

    explicit Session(const project::LaunchSpec& spec, int cols = 80, int rows = 25)
        : screen(rows, cols, {[this](std::string_view b) {
                                  if (pty) pty->write(b);
                              },
                              {}}) {
        std::string error;
        pty = Pty::start(spec, cols, rows, [w = wakes] { ++*w; }, &error);
        REQUIRE_MESSAGE(pty, error);
    }
    void pump() {
        const Pty::Chunk c = pty->take(65536);
        raw += c.bytes;
        screen.feed(c.bytes);
        if (c.ended) {
            ended = true;
            exitCode = c.exitCode;
        }
    }
    template <class P>
    bool until(P p, std::chrono::milliseconds limit = 15s) {
        const auto end = Clock::now() + limit;
        while (!p()) {
            if (Clock::now() > end) return false;
            pump();
            std::this_thread::sleep_for(5ms);
        }
        return true;
    }
    bool has(const std::string& s) const { return screen.text().find(s) != std::string::npos; }
};

std::vector<DWORD> descendants(DWORD root) {
    std::vector<DWORD> out{root};
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    std::vector<PROCESSENTRY32W> all;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) all.push_back(e);
    CloseHandle(snap);
    for (size_t i = 0; i < out.size(); ++i) {
        const DWORD parent = out[i];
        for (const auto& p : all)
            if (p.th32ParentProcessID == parent && p.th32ProcessID != parent) out.push_back(p.th32ProcessID);
    }
    return out;
}
}  // namespace

TEST_CASE("cmd: 出力、日本語、終了コード") {
    Session s(cmdSpec({L"/d", L"/c", L"echo hello 日本語& exit 7"}));
    CHECK(s.until([&] { return s.ended; }));
    CHECK(s.has("hello 日本語"));
    CHECK(s.exitCode == 7);
    CHECK(*s.wakes > 0);
    s.ended = false;
    s.pump();
    CHECK(s.ended);  // 以後もずっと終了のまま
}

TEST_CASE("バッチは cmd を挟み、引数がコマンドにならない") {
    const auto dir = std::filesystem::temp_directory_path() /
                     (L"pty a&b " + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::create_directories(dir);
    std::ofstream(dir / L"t.bat") << "@echo [%1][%2]\r\n@exit /b 4\r\n";
    auto spec = cmdSpec({L"a\"&echo INJECTED&\"", L"%OS%"});
    spec.exe = dir / L"t.bat";
    {
        Session s(spec);
        CHECK(s.until([&] { return s.ended; }));
        CHECK(s.has("[\"a\"\"&echo INJECTED&\"\"\"][\"%OS%\"]"));
        CHECK(s.exitCode == 4);
    }
    std::string error;
    spec.args = {L"a\nb"};
    CHECK_FALSE(Pty::start(spec, 80, 25, [] {}, &error));
    CHECK_FALSE(error.empty());
    spec.args.clear();
    spec.exe = dir / L"missing.bat";
    CHECK_FALSE(Pty::start(spec, 80, 25, [] {}, &error));
    std::filesystem::remove_all(dir);
}

TEST_CASE("終了の直前の出力を失わない") {
    Session s(cmdSpec({L"/d", L"/c", L"for /l %i in (1,1,3000) do @echo L%i#"}));
    CHECK(s.until([&] { return s.ended; }, 30s));
    for (int i : {1, 2, 1500, 2999, 3000}) CHECK_MESSAGE(s.has("L" + std::to_string(i) + "#"), i);
}

TEST_CASE("起動できないときは理由を返す") {
    auto spec = cmdSpec({});
    spec.exe = L"C:\\存在しない\\x.exe";
    std::string error;
    CHECK_FALSE(Pty::start(spec, 80, 25, [] {}, &error));
    CHECK(error.find("x.exe") != std::string::npos);
    spec = cmdSpec({});
    spec.cwd = L"C:\\存在しないフォルダ";
    error.clear();
    CHECK_FALSE(Pty::start(spec, 80, 25, [] {}, &error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("標準の Shell で日本語の入出力と Ctrl+C") {
    const auto shell = defaultShell(core::currentEnvironment(), std::filesystem::temp_directory_path());
    REQUIRE(std::filesystem::exists(shell.exe));
    CHECK(shell.cwd == std::filesystem::temp_directory_path());
    Session s(shell);
    REQUIRE(s.until([&] { return s.has(">"); }, 20s));
    s.pty->write("'<' + '日本語' + '>'\r");
    CHECK(s.until([&] { return s.has("<日本語>"); }));
    s.pty->write("ping -n 60 127.0.0.1\r");
    CHECK(s.until([&] { return s.has("TTL="); }));
    s.pty->write(encodeKey('C', 46, 3, 0x8));
    s.until([] { return false; }, 1s);
    s.pty->write("'AF' + 'TER'\r");
    CHECK(s.until([&] { return s.has("AFTER"); }, 8s));  // ping が止まらなければ 60 秒かかる
}

TEST_CASE("大量の出力") {
    Session s(cmdSpec({L"/d", L"/c", L"for /l %i in (1,1,20000) do @echo line%i 0123456789012345678901234567890"}));
    // 毎回 text() を作ると重いので ended だけを見る
    CHECK(s.until([&] { return s.ended; }, 60s));
    CHECK(s.has("line20000 "));
    CHECK(s.screen.historyLines() == Screen::kMaxHistory);
}

TEST_CASE("受け取らなくても kill と破棄はすぐ終わる") {
    Session s(cmdSpec({L"/d", L"/c", L"for /l %i in (1,0,2) do @echo aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}));
    REQUIRE(s.until([&] { return s.raw.size() > 100000; }));
    std::this_thread::sleep_for(2s);  // 受け渡しの上限まで溜まる
    HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, s.pty->pid());
    REQUIRE(p);
    const auto t = Clock::now();
    s.pty.reset();
    CHECK(Clock::now() - t < 200ms);
    CHECK(WaitForSingleObject(p, 3000) == WAIT_OBJECT_0);
    CloseHandle(p);
}

TEST_CASE("リサイズが伝わり、行が消えない") {
    Session s(cmdSpec({L"/d", L"/q", L"/k", L"for /l %i in (1,1,40) do @echo ^<%i^>"}));
    REQUIRE(s.until([&] { return s.has("<40>"); }));
    s.until([] { return false; }, 300ms);
    for (auto [rows, cols] : {std::pair{12, 80}, {30, 80}, {30, 50}, {10, 100}}) {
        s.pty->resize(cols, rows);
        s.screen.resize(rows, cols);
        s.until([] { return false; }, 600ms);
        const std::string t = s.screen.text();
        for (int i = 1; i <= 40; ++i) {
            const std::string w = "<" + std::to_string(i) + ">";
            CHECK_MESSAGE((t.find(w) != std::string::npos && t.find(w) == t.rfind(w)), rows, "x", cols, " ", w);
        }
    }
    s.pty->write("mode con\r");
    CHECK(s.until([&] { return s.has(" 100"); }));
}

TEST_CASE("kill で子孫が残らない") {
    Session s(cmdSpec({L"/d", L"/c", L"cmd /d /c ping -n 100 127.0.0.1"}));
    REQUIRE(s.until([&] { return s.has("TTL="); }));
    const auto pids = descendants(s.pty->pid());
    REQUIRE(pids.size() >= 3);
    std::vector<HANDLE> hs;
    for (DWORD p : pids)
        if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, p)) hs.push_back(h);
    s.pty->kill();
    CHECK(s.until([&] { return s.ended; }, 5s));
    for (HANDLE h : hs) {
        CHECK(WaitForSingleObject(h, 3000) == WAIT_OBJECT_0);
        CloseHandle(h);
    }
}

TEST_CASE("起動と破棄を繰り返してもハンドルが漏れない") {
    auto once = [] {
        Session s(cmdSpec({L"/d", L"/c", L"echo x"}));
        CHECK(s.until([&] { return s.ended; }));
    };
    once();
    std::this_thread::sleep_for(300ms);
    DWORD before = 0, after = 0;
    GetProcessHandleCount(GetCurrentProcess(), &before);
    for (int i = 0; i < 10; ++i) once();
    std::this_thread::sleep_for(500ms);
    GetProcessHandleCount(GetCurrentProcess(), &after);
    CHECK(after <= before + 5);
}

namespace {
// ConPTY の中で動き、ENABLE_VIRTUAL_TERMINAL_INPUT で読んだバイトを 16 進で返す子プロセス
int runVtProbe() {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD outMode = 0;
    GetConsoleMode(out, &outMode);
    SetConsoleMode(out, outMode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    SetConsoleMode(in, ENABLE_VIRTUAL_TERMINAL_INPUT);

    auto writeOut = [out](std::string_view s) {
        DWORD written = 0;
        WriteFile(out, s.data(), static_cast<DWORD>(s.size()), &written, nullptr);
    };
    writeOut("\x1b[?2004hREADY\r\n");

    unsigned char buf[64];
    DWORD n = 0;
    int marker = 0;
    constexpr char kHex[] = "0123456789abcdef";
    while (ReadFile(in, buf, static_cast<DWORD>(sizeof buf), &n, nullptr) && n > 0) {
        std::string chunk;
        bool quit = false;
        for (DWORD i = 0; i < n; ++i) {
            if (buf[i] == 'q') {
                quit = true;
                break;
            }
            if (buf[i] == '!') {
                if (!chunk.empty()) {
                    writeOut("H:" + chunk + "\r\n");
                    chunk.clear();
                }
                writeOut("M:" + std::to_string(++marker) + "\r\n");
                continue;
            }
            chunk += kHex[buf[i] >> 4];
            chunk += kHex[buf[i] & 0xF];
        }
        if (!chunk.empty()) writeOut("H:" + chunk + "\r\n");
        if (quit) {
            writeOut("\x1b[?2004lBYE\r\n");
            break;
        }
    }
    return 0;
}

project::LaunchSpec selfProbeSpec() {
    project::LaunchSpec s;
    s.env = core::currentEnvironment();
    wchar_t path[4096] = {};
    const DWORD len = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    s.exe = std::wstring(path, len);
    s.args = {L"--vt-probe"};
    s.cwd = std::filesystem::temp_directory_path();
    return s;
}

std::string collectHexBetween(const std::string& text, const std::string& startTag, const std::string& endTag) {
    const size_t from = text.find(startTag);
    if (from == std::string::npos) return {};
    const size_t to = text.find(endTag, from + startTag.size());
    if (to == std::string::npos) return {};
    std::string hex;
    size_t pos = from + startTag.size();
    while (pos < to) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos || eol > to) eol = to;
        const std::string_view line(text.data() + pos, eol - pos);
        if (line.rfind("H:", 0) == 0) hex.append(line.substr(2));
        pos = eol + 1;
    }
    return hex;
}
}  // namespace

TEST_CASE("ConPTY の VT 入力と bracketed paste の実測") {
    Session s(selfProbeSpec());
    REQUIRE(s.until([&] { return s.has("READY"); }, 10s));
    MESSAGE("raw has ?2004h: ", s.raw.find("\x1b[?2004h") != std::string::npos);
    CHECK(s.screen.bracketedPaste());

    int mark = 0;
    std::string prevTag = "READY";
    auto probe = [&](std::string_view seq) {
        ++mark;
        const std::string endTag = "M:" + std::to_string(mark);
        s.pty->write(seq);
        s.pty->write("!");
        REQUIRE(s.until([&] { return s.has(endTag); }, 5s));
        const std::string hex = collectHexBetween(s.screen.text(), prevTag, endTag);
        prevTag = endTag;
        return hex;
    };

    const std::string enterHex = probe(encodeKey(VK_RETURN, 28, u'\r', 0));
    const std::string rawShiftEnterHex = probe(encodeKey(VK_RETURN, 28, u'\r', SHIFT_PRESSED));
    const std::string fixedShiftEnterHex = probe(encodeTerminalKey(VK_RETURN, 28, u'\r', SHIFT_PRESSED, true));
    const std::string altEnterHex = probe(encodeKey(VK_RETURN, 28, u'\r', LEFT_ALT_PRESSED));
    const std::string ctrlJHex = probe(encodeKey('J', 36, 0x0A, LEFT_CTRL_PRESSED));

    MESSAGE("Enter -> ", enterHex);
    MESSAGE("Shift+Enter (raw) -> ", rawShiftEnterHex);
    MESSAGE("Shift+Enter (fixed) -> ", fixedShiftEnterHex);
    MESSAGE("Alt+Enter -> ", altEnterHex);
    MESSAGE("Ctrl+J -> ", ctrlJHex);

    CHECK(enterHex == "0d");
    CHECK(fixedShiftEnterHex == "1b0d");
    CHECK(altEnterHex == "1b0d");
    CHECK(ctrlJHex == "0a");

    s.pty->write("q");
    CHECK(s.until([&] { return s.ended; }, 5s));
    CHECK_FALSE(s.screen.bracketedPaste());
}

int main(int argc, char** argv) {
    if (argc >= 2 && std::string_view(argv[1]) == "--vt-probe") return runVtProbe();
    doctest::Context context;
    context.applyCommandLine(argc, argv);
    return context.run();
}
