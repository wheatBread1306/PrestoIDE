// core の試験。自分自身を子プロセスとしても使う (--child <役>) ので、main は自前で書く
#define DOCTEST_CONFIG_IMPLEMENT
#include "doctest.h"

#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <crtdbg.h>
#include <fcntl.h>
#include <io.h>

#include <atomic>
#include <cstdio>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>
#include <thread>

#include "core/files.h"
#include "core/json.h"
#include "core/post.h"
#include "core/process.h"
#include "core/text.h"

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

fs::path selfExe() {
    wchar_t buf[4096];
    GetModuleFileNameW(nullptr, buf, 4096);
    return buf;
}

core::ProcessOptions child(std::vector<std::wstring> args) {
    core::ProcessOptions o;
    o.exe = selfExe();
    o.args = std::move(args);
    o.args.insert(o.args.begin(), L"--child");
    return o;
}

// 標準入出力を引き継がせて、自分を "sleep" 役で起動する
DWORD spawnSleeper() {
    std::wstring cmd = L"\"" + selfExe().wstring() + L"\" --child sleep";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return pi.dwProcessId;
}

int childMain(int argc, wchar_t** argv) {
    _setmode(0, _O_BINARY);
    _setmode(1, _O_BINARY);
    _setmode(2, _O_BINARY);
    const std::wstring role = argc > 2 ? argv[2] : L"";
    if (role == L"echo") {
        char buf[8192];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, stdin)) > 0) fwrite(buf, 1, n, stdout);
        return 0;
    }
    if (role == L"both") {
        fputs("OUT", stdout);
        fflush(stdout);
        fputs("ERR", stderr);
        return 7;
    }
    if (role == L"args") {
        for (int i = 3; i < argc; ++i) {
            const std::string s = core::toUtf8(argv[i]) + "\n";
            fwrite(s.data(), 1, s.size(), stdout);
        }
        return 0;
    }
    if (role == L"env") {
        wchar_t buf[256]{};
        GetEnvironmentVariableW(argv[3], buf, 256);
        const std::string s = core::toUtf8(buf) + "|" + core::pathUtf8(fs::current_path());
        fwrite(s.data(), 1, s.size(), stdout);
        return 0;
    }
    if (role == L"big") {
        const std::string block(1 << 20, 'x');
        for (int i = 0; i < 4; ++i) fwrite(block.data(), 1, block.size(), stdout);
        return 0;
    }
    if (role == L"sleep") {
        Sleep(60000);
        return 0;
    }
    if (role == L"orphan" || role == L"parent") {  // orphan は孫を残して先に終わる
        printf("%lu\n", spawnSleeper());
        fflush(stdout);
        if (role == L"parent") Sleep(60000);
        return 3;
    }
    if (role == L"host") {  // core::Process で子を持ったまま待つ
        auto p = core::Process::start(child({L"sleep"}), {}, {}, {});
        printf("%lu\n", p ? p->pid() : 0);
        fflush(stdout);
        Sleep(60000);
        return 0;
    }
    if (role == L"storm") {  // 子を作り続ける。作っている最中に止められる役
        std::vector<std::unique_ptr<core::Process>> all;
        for (;;) all.push_back(core::Process::start(child({L"sleep"}), {}, {}, {}));
    }
    return 99;
}

// parent が作って、まだ残っているプロセス
std::vector<DWORD> childrenOf(DWORD parent) {
    std::vector<DWORD> r;
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W e{sizeof e};
    for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
        if (e.th32ParentProcessID == parent && _wcsicmp(e.szExeFile, L"core_test.exe") == 0) r.push_back(e.th32ProcessID);
    CloseHandle(snap);
    return r;
}

// pid のプロセスが時間内に終わるか。既にいなければ true
bool waitGone(DWORD pid, DWORD ms) {
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return true;
    const bool gone = WaitForSingleObject(h, ms) == WAIT_OBJECT_0;
    CloseHandle(h);
    return gone;
}

void terminatePid(DWORD pid) {
    if (HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid)) {
        TerminateProcess(h, 1);
        WaitForSingleObject(h, 5000);
        CloseHandle(h);
    }
}

// 試験ごとの作業フォルダ。日本語と空白を含む
struct TempDir {
    fs::path path;
    TempDir() {
        static int n = 0;
        path = core::exeDir() / L"core_test 作業" / (std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++n));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

// 別スレッドから届く出力を溜める
struct Sink {
    std::mutex m;
    std::condition_variable cv;
    std::string out;
    int exits = 0;
    int code = -1;
    void add(std::string_view s) {
        std::lock_guard lock(m);
        out += s;
        cv.notify_all();
    }
    void exit(int c) {
        std::lock_guard lock(m);
        ++exits;
        code = c;
        cv.notify_all();
    }
    template <class P>
    bool wait(P pred, std::chrono::milliseconds t = 10s) {
        std::unique_lock lock(m);
        return cv.wait_for(lock, t, pred);
    }
    std::unique_ptr<core::Process> start(const core::ProcessOptions& o) {
        return core::Process::start(o, [this](std::string_view s) { add(s); }, {}, [this](int c) { exit(c); });
    }
    DWORD readPid() {
        REQUIRE(wait([&] { return out.find('\n') != std::string::npos; }));
        return std::stoul(out);
    }
};

double seconds(std::chrono::steady_clock::time_point since) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    // Debug でもダイアログで止まらないように、すべて標準エラーへ出す
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
    for (const int type : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
        _CrtSetReportMode(type, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(type, _CRTDBG_FILE_STDERR);
    }
#endif
    if (argc > 1 && std::wstring_view(argv[1]) == L"--child") return childMain(argc, argv);

    std::vector<std::string> utf8;
    for (int i = 0; i < argc; ++i) utf8.push_back(core::toUtf8(argv[i]));
    std::vector<const char*> args;
    for (const auto& s : utf8) args.push_back(s.c_str());
    doctest::Context context(argc, args.data());
    return context.run();
}

// ---- JSON ----

TEST_CASE("JSON の往復") {
    const std::string text = R"({"a":[1,-2.5,1e+300,true,false,null],"b":{"日本":"語\n\"\\\u0001"},"c":[],"d":{},"":0})";
    const json::Value v = json::parse(text);
    CHECK(json::dump(v) == text);
    CHECK(json::dump(json::parse(json::dump(v))) == text);
    CHECK(v["b"]["日本"].str() == "語\n\"\\\x01");
    CHECK(v["a"].array[1].num() == -2.5);
    CHECK(v["無い"]["さらに無い"].isNull());
    CHECK(v["a"]["配列にキー"].str("既定") == "既定");
    CHECK(json::parse("\xEF\xBB\xBF [ 1 , 2 ] ").array.size() == 2);
}

TEST_CASE("JSON の組み立て") {
    json::Value v;
    v.set("id", 1).set("id", 2).set("list", json::Value().push("x").push(true).push(nullptr == nullptr));
    CHECK(json::dump(v) == R"({"id":2,"list":["x",true,true]})");
    CHECK(json::dump(json::Value::makeObject()) == "{}");
    CHECK(json::dump(json::Value::makeArray()) == "[]");
    json::Value self;
    self.set("k", 1);
    self.set("me", self);
    CHECK(json::dump(self) == R"({"k":1,"me":{"k":1}})");
}

TEST_CASE("JSON の数値") {
    CHECK(json::dump(9007199254740991LL) == "9007199254740991");
    CHECK(json::dump(-9007199254740991LL) == "-9007199254740991");
    CHECK(json::dump(0) == "0");
    CHECK(json::dump(3.0) == "3");
    CHECK(json::dump(0.1) == "0.1");
    CHECK(json::dump(std::numeric_limits<double>::infinity()) == "null");
    CHECK(json::dump(std::numeric_limits<double>::quiet_NaN()) == "null");
    for (const double d : {1.0 / 3, 1e-300, 1.7976931348623157e308, 9007199254740992.0, 1e21})
        CHECK(json::parse(json::dump(d)).num() == d);
}

TEST_CASE("JSON のサロゲート") {
    const std::string bad = "\xEF\xBF\xBD";
    CHECK(json::parse(R"("\ud83d\ude00")").str() == "\xF0\x9F\x98\x80");
    CHECK(json::parse(R"("\uD83D")").str() == bad);
    CHECK(json::parse(R"("\ude00x")").str() == bad + "x");
    CHECK(json::parse(R"("\ud83dx")").str() == bad + "x");
    CHECK(json::parse(R"("\ud83d\n")").str() == bad + "\n");
    CHECK(json::parse(R"("\ud83d\u0041")").str() == bad + "A");
    CHECK(json::parse(R"("\ud83d\ud83d\ude00")").str() == bad + "\xF0\x9F\x98\x80");
    // 壊れた UTF-8 は書き出すときに直す
    CHECK(json::dump(std::string("a\xFF" "b\xE3\x81")) == "\"a" + bad + "b" + bad + bad + "\"");
}

TEST_CASE("JSON の異常系") {
    for (const char* s : {"", " ", "{", "[", "[1", "[1,", "[1,]", "{\"a\"}", "{\"a\":}", "{\"a\":1,}", "{a:1}", "\"abc", "\"\\",
                          "\"\\x\"", "\"\\u12\"", "\"\\u12g4\"", "\"\\ud83d\\u12", "01", "+1", "-", "1.", ".5", "1e", "1e999",
                          "tru", "nul", "1 2", "[]]", "{\"a\":1 \"b\":2}"}) {
        CAPTURE(s);
        CHECK_THROWS_AS(json::parse(s), std::runtime_error);
    }
}

TEST_CASE("JSON の入れ子は 512 段まで") {
    const auto nested = [](int n) { return std::string(n, '[') + std::string(n, ']'); };
    CHECK(json::dump(json::parse(nested(512))) == nested(512));
    CHECK_THROWS_AS(json::parse(nested(513)), std::runtime_error);
    CHECK_THROWS_AS(json::parse(std::string(1000000, '[')), std::runtime_error);
}

// ---- 文字とパス ----

TEST_CASE("JSON の値の数の上限と、int に入らない数") {
    CHECK_NOTHROW(json::parse("[1,2,3]", 4));
    CHECK_THROWS(json::parse("[1,2,3]", 3));
    CHECK_THROWS(json::parse("{\"a\":{\"b\":[]}}", 2));
    CHECK(json::Value(1e20).integer(-7) == -7);
    CHECK(json::Value(-1e20).integer(-7) == -7);
    CHECK(json::Value(std::numeric_limits<double>::quiet_NaN()).integer(-7) == -7);
    CHECK(json::Value(2147483647.0).integer() == 2147483647);
    CHECK(json::Value(-2147483648.0).integer() == -2147483647 - 1);
}

TEST_CASE("run は出力が上限を超えたら止める") {
    const auto env = core::currentEnvironment();
    core::ProcessOptions o;
    o.exe = core::findOnPath(env, L"cmd.exe");
    o.rawArgs = L"/d /c for /l %i in (0,0,1) do @echo 0123456789";  // 終わらずに出し続ける
    const auto r = core::run(o, 60000, {}, 1000);
    CHECK(r.tooLarge);
    CHECK_FALSE(r.timedOut);
    CHECK(r.out.size() == 1000);
    o.rawArgs = L"/d /c echo ok";
    CHECK_FALSE(core::run(o, 60000).tooLarge);
}

TEST_CASE("readFile は上限より大きいファイルを読まない") {
    const fs::path p = fs::temp_directory_path() / (L"presto-read-limit-" + std::to_wstring(GetCurrentProcessId()));
    std::ofstream(p, std::ios::binary) << "12345";
    CHECK(core::readFile(p, 5) == "12345");
    CHECK_FALSE(core::readFile(p, 4));
    fs::remove(p);
}

TEST_CASE("文字コード") {
    CHECK(core::toWide("日本😀") == L"日本😀");
    CHECK(core::toUtf8(L"日本😀") == "日本😀");
    CHECK(core::toWide("").empty());
    CHECK(core::pathUtf8(L"S:/a b/日本.cpp") == "S:\\a b\\日本.cpp");
    CHECK(core::pathFromUtf8("S:\\日本") == fs::path(L"S:\\日本"));
    CHECK(core::ensureUtf8("日本") == "日本");
    CHECK(core::ensureUtf8("").empty());
    if (GetACP() == 932) CHECK(core::ensureUtf8("\x93\xFA\x96\x7B") == "日本");
}

TEST_CASE("パスと URI") {
    CHECK(core::pathToUri(L"s:\\a b.cpp") == "file:///S:/a%20b.cpp");
    CHECK(core::pathToUri(L"S:/日本/C#+%.cpp") == "file:///S:/%E6%97%A5%E6%9C%AC/C%23%2B%25.cpp");
    CHECK(core::pathToUri(L"\\\\server\\share\\a b") == "file://server/share/a%20b");
    CHECK(core::pathToUri(L"\\\\?\\C:\\a") == "file:///C:/a");
    CHECK(core::pathToUri(L"\\\\?\\UNC\\server\\share") == "file://server/share");

    CHECK(core::uriToPath("file:///s%3A/a%20b.cpp").wstring() == L"S:\\a b.cpp");
    CHECK(core::uriToPath("file:///S%3a/x").wstring() == L"S:\\x");
    CHECK(core::uriToPath("FILE://localhost/c:/x").wstring() == L"C:\\x");
    CHECK(core::uriToPath("file:/c:/x").wstring() == L"C:\\x");
    CHECK(core::uriToPath("file:///c:/x#L3").wstring() == L"C:\\x");
    CHECK(core::uriToPath("file:///c:/100%").wstring() == L"C:\\100%");
    CHECK(core::uriToPath("file://server/share/a%20b").wstring() == L"\\\\server\\share\\a b");
    CHECK(core::uriToPath("http://example.com/").empty());
    CHECK(core::uriToPath("untitled:1").empty());
    CHECK(core::uriToPath("file:///c:/a%00b").empty());
    CHECK(core::uriToPath("").empty());

    for (const wchar_t* p : {L"S:\\日本 語\\a%20b#?.cpp", L"C:\\", L"\\\\サーバ\\共有\\x.h", L"C:\\😀&'()[]{}.txt"})
        CHECK(core::uriToPath(core::pathToUri(p)).wstring() == p);
}

TEST_CASE("パスの比較") {
    CHECK(core::samePath(L"S:\\A\\b.CPP", L"s:/a/./x/../B.cpp"));
    CHECK(core::samePath(L"C:\\dir\\", L"c:\\DIR"));
    CHECK(core::samePath(L"C:\\", L"c:/"));
    CHECK(core::samePath(L"\\\\Server\\Share\\a", L"//server/share/A"));
    CHECK(core::samePath(L"\\\\?\\C:\\a", L"c:\\a"));
    CHECK(core::samePath(L"C:\\É", L"c:\\é"));
    CHECK_FALSE(core::samePath(L"C:\\a", L"C:\\b"));
    CHECK_FALSE(core::samePath(L"C:\\", L"C:"));
    CHECK(core::pathKey(L"").empty());
}

// ---- コマンドラインと環境変数 ----

TEST_CASE("quoteArg を CommandLineToArgvW で戻す") {
    const std::vector<std::wstring> args = {L"",          L"plain",  L"a b",      L"tab\there", L"\"",     L"a\"b",   L"\\",   L"a\\",
                                            L"a b\\",     L"a b\\\\", L"\\\"",    L"\\\\\"x\\", L"日本 語", L"-DX=\"y z\"", L"a\\\\b", L"C:\\Program Files\\",
                                            L"a&b|c^d%e%", L"line\nbreak"};
    {
        const wchar_t* exe = L"C:\\a b\\x.exe";
        int n = 0;
        wchar_t** back = CommandLineToArgvW(core::buildCommandLine(exe, args).c_str(), &n);
        REQUIRE(back);
        REQUIRE(n == static_cast<int>(args.size()) + 1);
        CHECK(std::wstring(back[0]) == exe);
        for (size_t i = 0; i < args.size(); ++i) CHECK(std::wstring(back[i + 1]) == args[i]);
        LocalFree(back);
    }
    CHECK(core::quoteArg(L"plain") == L"plain");

    // 実際の子 (MSVC の CRT) にも同じに届く
    auto options = child({L"args"});
    options.args.insert(options.args.end(), args.begin(), args.end());
    std::string expected;
    for (const auto& a : args) expected += core::toUtf8(a) + "\n";
    CHECK(core::run(options).out == expected);
}

TEST_CASE("環境変数") {
    core::Environment env = core::currentEnvironment();
    CHECK(env.count(L"path") == 1);
    env[L"CORE_TEST"] = L"値 1";
    const TempDir dir;
    auto o = child({L"env", L"core_test"});
    o.env = &env;
    o.cwd = dir.path;
    CHECK(core::run(o).out == "値 1|" + core::pathUtf8(dir.path));
    CHECK(core::environmentBlock({}) == std::wstring(2, L'\0'));
    CHECK(core::environmentBlock({{L"b", L"2"}, {L"A", L"1"}}) == std::wstring(L"A=1\0b=2\0\0", 9));

    std::ofstream(dir.path / L"tool.exe") << "x";
    std::ofstream(dir.path / L"script") << "x";
    core::Environment only;
    CHECK(core::findOnPath(only, L"tool.exe").empty());
    only[L"Path"] = L"relative;.;;C:\\無いフォルダ";
    core::prependPath(only, dir.path);
    CHECK(only.size() == 1);
    CHECK(core::samePath(core::findOnPath(only, L"tool.exe"), dir.path / L"tool.exe"));
    CHECK(core::samePath(core::findOnPath(only, L"tool"), dir.path / L"tool.exe"));
    CHECK(core::findOnPath(only, L"script").empty());
    CHECK(core::findOnPath(only, L"..\\tool.exe").empty());
    only[L"PATH"] = L"\"" + dir.path.wstring() + L"\"";
    CHECK_FALSE(core::findOnPath(only, L"tool.exe").empty());
    only[L"PATH"] = L".";  // 現在のフォルダは見ない
    CHECK(core::findOnPath(only, selfExe().filename().wstring()).empty());
}

// ---- 子プロセス ----

TEST_CASE("大きな標準入力がそのまま返る") {
    std::string input;
    while (input.size() < 3'000'000) input += "行 " + std::to_string(input.size()) + "\r\n";
    const auto r = core::run(child({L"echo"}), 30000, input);
    CHECK(r.started);
    CHECK(r.exitCode == 0);
    CHECK((r.out == input));
    CHECK(r.err.empty());
}

TEST_CASE("標準出力と標準エラーの分離、終了コード") {
    auto o = child({L"both"});
    auto r = core::run(o);
    CHECK(r.out == "OUT");
    CHECK(r.err == "ERR");
    CHECK(r.exitCode == 7);
    o.mergeStderr = true;
    r = core::run(o);
    CHECK(r.out == "OUTERR");
    CHECK(r.err.empty());
}

TEST_CASE("終了直前の大量の出力も落とさない") {
    for (int i = 0; i < 5; ++i) CHECK(core::run(child({L"big"})).out.size() == 4u << 20);
}

TEST_CASE("rawArgs とバッチ") {
    core::ProcessOptions o;
    o.exe = fs::path(core::currentEnvironment()[L"SystemRoot"]) / L"System32\\cmd.exe";
    o.rawArgs = L"/d /c echo a\"b c\"&exit 5";
    auto r = core::run(o);
    CHECK(r.out == "a\"b c\"\r\n");
    CHECK(r.exitCode == 5);

    const TempDir dir;
    const fs::path bat = dir.path / L"t.bat";
    std::ofstream(bat) << "@echo [%1][%2]\r\n";
    core::ProcessOptions b;
    b.exe = bat;
    b.args = {L"x&echo y", L"-sA=1"};
    const auto br = core::run(b, 5000);
    CHECK(br.err == "");
    CHECK_FALSE(br.timedOut);
    CHECK(br.out == "[\"x&echo y\"][\"-sA=1\"]\r\n");
    b.args = {L"a b", L"c"};
    CHECK(core::run(b, 5000).out == "[\"a b\"][c]\r\n");
    b.args.clear();
    CHECK(core::run(b, 5000).out == "[][]\r\n");
    b.exe = dir.path / L"無い.bat";
    CHECK_FALSE(core::run(b, 5000).started);
}

namespace {

// cmd が解釈すると壊れやすい引数
const std::vector<std::wstring> kNasty = {
    L"a\"&echo INJECTED&\"", L"\"&echo INJECTED", L"a\\\"&echo INJECTED&", L"x&echo INJECTED", L"|echo INJECTED",
    L"%PATH%", L"100%", L"%", L"%%", L"%cd:~,%", L"%1", L"%~f0", L"a^b", L"a^^b", L"a!b!", L"!PATH!", L"<a>b",
    L"(x)", L"a,b;c=d", L"a b", L"tab\there", L"\\", L"a\\", L"a b\\\\", L"a\\\"b", L"\"", L"", L"日本 語",
    L"-DX=\"y z\"", L"'`+~[]{}@", L"plain"};

std::string lines(const std::vector<std::wstring>& args) {
    std::string out;
    for (const auto& a : args) out += core::toUtf8(a) + "\n";
    return out;
}

// 引数をそのまま子に渡すバッチ。名前に cmd の特殊文字を含むフォルダに置く
fs::path forwardingBatch(const fs::path& base) {
    const fs::path dir = base / L"a&b c%PATH% (d)^!";
    fs::create_directories(dir);
    std::ofstream(dir / L"f.bat") << "@\"" << selfExe().string() << "\" --child args %*\r\n";
    return dir / L"f.bat";
}

// withUtf8Console と同じ形で、環境変数に入れた行を cmd に実行させる
core::RunResult runExpanded(const fs::path& exe, const std::vector<std::wstring>& args) {
    const auto line = core::cmdExpandedLine(exe, args);
    REQUIRE(line);
    core::Environment env = core::currentEnvironment();
    env[L"CPP_EDITOR_RUN"] = *line;
    env[L"CPP_EDITOR_HEADING"] = core::cmdEscape(L"H&echo INJECTED \"|<>^()!");
    core::ProcessOptions o;
    o.exe = fs::path(env[L"SystemRoot"]) / L"System32\\cmd.exe";
    o.args = {L"/e:ON", L"/v:OFF", L"/d", L"/s", L"/c", L"echo %CPP_EDITOR_HEADING%& %CPP_EDITOR_RUN%"};
    o.env = &env;
    return core::run(o, 30000);
}

}  // namespace

TEST_CASE("バッチの引数は変わらず届き、コマンドにならない") {
    const TempDir dir;
    core::ProcessOptions o;
    o.exe = forwardingBatch(dir.path);
    o.args = kNasty;
    const auto r = core::run(o, 30000);
    CHECK(r.err == "");
    CHECK(r.out == lines(kNasty));
    CHECK(r.exitCode == 0);

    for (const wchar_t* bad : {L"a\nb", L"a\r&echo INJECTED"}) {
        o.args = {bad};
        const auto refused = core::run(o);
        CHECK_FALSE(refused.started);
        CHECK_FALSE(refused.err.empty());
    }
    o.args = {std::wstring(L"a\0b", 3)};
    CHECK_FALSE(core::run(o).started);

    std::ofstream(dir.path / L"e.cmd") << "@exit /b 6\r\n";
    o.exe = dir.path / L"e.cmd";
    o.args = {L"a b"};
    CHECK(core::run(o).exitCode == 6);
}

TEST_CASE("環境変数に入れた行を cmd が実行しても変わらない") {
    const TempDir dir;
    const std::string heading = "H&echo INJECTED \"|<>^()!\r\n";
    for (const fs::path& exe : {selfExe(), forwardingBatch(dir.path)}) {
        CAPTURE(core::pathUtf8(exe));
        std::vector<std::wstring> args = kNasty;
        if (exe == selfExe()) args.insert(args.begin(), {L"--child", L"args"});
        const auto r = runExpanded(exe, args);
        CHECK(r.err == "");
        CHECK(r.out == heading + lines(kNasty));
    }
    CHECK_FALSE(core::cmdExpandedLine(selfExe(), {L"a\nb"}));
}

TEST_CASE("kill は孫まで止める") {
    Sink sink;
    auto p = sink.start(child({L"parent"}));
    REQUIRE(p);
    const DWORD grandchild = sink.readPid();
    REQUIRE(grandchild);
    CHECK(p->running());
    CHECK_FALSE(waitGone(grandchild, 0));
    // 別の子は巻き込まれない
    Sink otherSink;
    auto other = otherSink.start(child({L"echo"}));
    REQUIRE(other);
    p->kill();
    CHECK(waitGone(grandchild, 5000));
    REQUIRE(sink.wait([&] { return sink.exits > 0; }));
    CHECK_FALSE(p->running());
    CHECK_FALSE(p->write("x"));
    CHECK(other->running());
    CHECK(other->write("まだ動く"));
    other->closeStdin();
    CHECK_FALSE(other->write("閉じた後"));
    REQUIRE(otherSink.wait([&] { return otherSink.exits > 0; }));
    CHECK(otherSink.out == "まだ動く");
    CHECK(otherSink.code == 0);
}

TEST_CASE("破棄でも孫まで止まり、onExit は 1 回だけ") {
    Sink sink;
    auto p = sink.start(child({L"parent"}));
    REQUIRE(p);
    const DWORD grandchild = sink.readPid();
    const auto t = std::chrono::steady_clock::now();
    p.reset();
    CHECK(seconds(t) < 3);
    CHECK(sink.exits == 1);
    CHECK(waitGone(grandchild, 5000));
}

TEST_CASE("孫がパイプを握っていても終わる") {
    const auto t = std::chrono::steady_clock::now();
    const auto r = core::run(child({L"orphan"}), 20000);
    CHECK(seconds(t) < 5);
    CHECK_FALSE(r.timedOut);
    CHECK(r.exitCode == 3);
    const DWORD grandchild = std::stoul(r.out);
    CHECK_FALSE(waitGone(grandchild, 0));  // 本体が自然に終わったときは残す
    terminatePid(grandchild);
}

TEST_CASE("自分が強制終了されても子は残らない") {
    Sink sink;
    auto host = sink.start(child({L"host"}));
    REQUIRE(host);
    const DWORD inner = sink.readPid();
    REQUIRE(inner);
    CHECK_FALSE(waitGone(inner, 0));
    terminatePid(host->pid());  // kill() と違い、host だけを止める
    CHECK(waitGone(inner, 5000));
}

TEST_CASE("子を作っている最中に終わっても、止まったままの子を残さない") {
    size_t left = 0;
    for (int i = 0; i < 40; ++i) {
        Sink sink;
        auto host = sink.start(child({L"storm"}));
        REQUIRE(host);
        const DWORD pid = host->pid();
        Sleep(60 + i * 3);
        terminatePid(pid);
        host.reset();
        for (int wait = 0; wait < 40 && !childrenOf(pid).empty(); ++wait) Sleep(50);
        for (const DWORD c : childrenOf(pid)) {
            ++left;
            terminatePid(c);
        }
    }
    CHECK(left == 0);
}

TEST_CASE("時間切れ") {
    const auto t = std::chrono::steady_clock::now();
    const auto r = core::run(child({L"parent"}), 500);
    CHECK(r.started);
    CHECK(r.timedOut);
    CHECK(r.exitCode == -1);
    CHECK(seconds(t) < 5);
    CHECK(waitGone(std::stoul(r.out), 5000));
}

TEST_CASE("起動の失敗") {
    core::ProcessOptions o;
    o.exe = L"C:\\無い フォルダ\\無い.exe";
    auto r = core::run(o);
    CHECK_FALSE(r.started);
    CHECK(r.err.find("無い.exe") != std::string::npos);
    CHECK(core::toUtf8(core::toWide(r.err)) == r.err);
    MESSAGE(r.err);
    o.exe = L"cmd.exe";
    CHECK_FALSE(core::run(o).started);
    auto c = child({L"echo"});
    c.cwd = L"C:\\無い フォルダ";
    CHECK_FALSE(core::run(c).started);
}

TEST_CASE("コールバックの例外は外へ漏れない") {
    Sink sink;
    auto p = core::Process::start(
        child({L"both"}), [](std::string_view) { throw std::runtime_error("x"); }, {}, [&](int c) { sink.exit(c); });
    REQUIRE(p);
    CHECK(sink.wait([&] { return sink.exits == 1; }));
    CHECK(sink.code == 7);
}

TEST_CASE("並行して 20 個起動しても混ざらない") {
    // 寿命の長い子を同時に作る。パイプが他の子へ漏れていれば、入力が閉じず echo が終わらない
    std::vector<std::unique_ptr<core::Process>> sleepers(20);
    std::vector<core::RunResult> results(20);
    const auto t = std::chrono::steady_clock::now();
    {
        std::vector<std::jthread> threads;
        for (int i = 0; i < 20; ++i) {
            threads.emplace_back([&, i] { sleepers[i] = core::Process::start(child({L"sleep"}), {}, {}, {}); });
            threads.emplace_back([&, i] {
                results[i] = core::run(child({L"echo"}), 30000, std::string(200000, static_cast<char>('a' + i)));
            });
        }
    }
    CHECK(seconds(t) < 20);
    for (int i = 0; i < 20; ++i) {
        CAPTURE(i);
        CHECK(sleepers[i]);
        CHECK_FALSE(results[i].timedOut);
        CHECK(results[i].exitCode == 0);
        CHECK((results[i].out == std::string(200000, static_cast<char>('a' + i))));
    }
}

// ---- ファイル ----

TEST_CASE("writeFileAtomic と readFile") {
    const TempDir dir;
    const fs::path p = dir.path / L"日本 語.txt";
    CHECK_FALSE(core::readFile(p));
    CHECK_FALSE(core::readFile(dir.path));
    std::string error;
    REQUIRE(core::writeFileAtomic(p, "最初", &error));
    CHECK(core::readFile(p) == "最初");

    SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_HIDDEN);
    const std::string big = std::string(3'000'000, 'z') + std::string(1, '\0') + "\r\n";
    REQUIRE(core::writeFileAtomic(p, big, &error));
    CHECK((core::readFile(p) == big));
    CHECK((GetFileAttributesW(p.c_str()) & FILE_ATTRIBUTE_HIDDEN) != 0);
    REQUIRE(core::writeFileAtomic(p, ""));
    CHECK(core::readFile(p) == "");

    // 失敗しても元の内容は残る
    SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
    REQUIRE(core::writeFileAtomic(p, "元の内容"));
    SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_READONLY);
    CHECK_FALSE(core::writeFileAtomic(p, "x", &error));
    CHECK(error.find("読み取り専用") != std::string::npos);
    SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
    HANDLE lock = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(lock != INVALID_HANDLE_VALUE);
    CHECK_FALSE(core::writeFileAtomic(p, "x", &error));
    CloseHandle(lock);
    CHECK(core::readFile(p) == "元の内容");
    CHECK_FALSE(core::writeFileAtomic(dir.path / L"無い" / L"x.txt", "x", &error));
    CHECK_FALSE(core::writeFileAtomic(dir.path, "x", &error));

    // 一時ファイルを残していない
    CHECK(std::distance(fs::directory_iterator(dir.path), fs::directory_iterator()) == 1);
}

TEST_CASE("dataDir と findTool") {
    const TempDir dir;
    wchar_t old[4096]{};
    GetEnvironmentVariableW(L"CPP_EDITOR_DATA", old, 4096);
    const fs::path data = dir.path / L"新しい" / L"データ";
    SetEnvironmentVariableW(L"CPP_EDITOR_DATA", data.c_str());
    CHECK(core::samePath(core::dataDir(), data));
    CHECK(fs::is_directory(data));
    SetEnvironmentVariableW(L"CPP_EDITOR_DATA", *old ? old : nullptr);

    CHECK(core::findTool(L"無い/無い.exe").empty());
    CHECK(fs::exists(core::findTool(L"ninja/ninja.exe")));
}

TEST_CASE("DirWatcher の通知") {
    const TempDir dir;
    fs::create_directories(dir.path / L"下の階層");
    core::EventQueue queue;
    std::set<std::wstring> seen;
    int calls = 0;
    const DWORD owner = GetCurrentThreadId();
    core::DirWatcher watcher(dir.path, queue.poster(), [&](std::vector<fs::path> paths) {
        CHECK(GetCurrentThreadId() == owner);
        ++calls;
        for (const auto& p : paths) {
            CHECK(p.is_absolute());
            CHECK(p.wstring().find(L"~cpp-editor-") == std::wstring::npos);
            seen.insert(core::pathKey(p));
        }
    });
    const fs::path deep = dir.path / L"下の階層" / L"a b.txt", top = dir.path / L"top.txt";
    std::ofstream(deep) << "1";
    for (int i = 0; i < 20; ++i) std::ofstream(top) << i;
    CHECK(queue.runUntil([&] { return seen.count(core::pathKey(deep)) && seen.count(core::pathKey(top)); }, 5s));
    CHECK(calls <= 3);  // まとめて届く

    queue.runUntil([] { return false; }, 400ms);
    seen.clear();
    CHECK(core::writeFileAtomic(top, "上書き"));
    CHECK(queue.runUntil([&] { return seen.count(core::pathKey(top)) > 0; }, 5s));
    queue.runUntil([] { return false; }, 400ms);
    seen.clear();
    fs::remove(deep);
    CHECK(queue.runUntil([&] { return seen.count(core::pathKey(deep)) > 0; }, 5s));

    // 自動のビルド先は、フォルダができたことだけを知らせる
    queue.runUntil([] { return false; }, 400ms);
    seen.clear();
    const fs::path build = dir.path / L"cmake-build-presto-debug";
    fs::create_directories(build / L"CMakeFiles");
    std::ofstream(build / L"CMakeFiles" / L"a.obj") << "1";
    std::ofstream(top) << "end";
    CHECK(queue.runUntil([&] { return seen.count(core::pathKey(top)) > 0; }, 5s));
    queue.runUntil([] { return false; }, 400ms);
    CHECK(seen.count(core::pathKey(build)) > 0);
    CHECK(seen.count(core::pathKey(build / L"CMakeFiles")) == 0);
    CHECK(seen.count(core::pathKey(build / L"CMakeFiles" / L"a.obj")) == 0);
}

TEST_CASE("DirWatcher は取りこぼしたら空で知らせる") {
    const TempDir dir;
    core::EventQueue queue;
    bool all = false;
    core::DirWatcher watcher(dir.path, queue.poster(), [&](std::vector<fs::path> paths) { all = all || paths.empty(); });
    for (int i = 0; i < 4200; ++i) CloseHandle(CreateFileW((dir.path / std::to_wstring(i)).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr));
    // 150ms ごとに区切られて上限に届かないこともあるので、監視対象を消した場合も確かめる
    fs::remove_all(dir.path);
    CHECK(queue.runUntil([&] { return all; }, 5s));
}

TEST_CASE("DirWatcher の即時破棄") {
    const TempDir dir;
    core::EventQueue queue;
    int calls = 0;
    double destroying = 0;  // ファイルを書く時間は混ぜない
    for (int i = 0; i < 50; ++i) {
        auto w = std::make_unique<core::DirWatcher>(dir.path, queue.poster(), [&](std::vector<fs::path>) { ++calls; });
        std::ofstream(dir.path / L"x.txt") << i;
        const auto t = std::chrono::steady_clock::now();
        w.reset();
        destroying += seconds(t);
    }
    MESSAGE("破棄 50 回の合計 (秒): " << destroying);
    CHECK(destroying < 1);
    // 通知が post された後、処理される前に破棄しても呼ばれない
    {
        core::DirWatcher w(dir.path, queue.poster(), [&](std::vector<fs::path>) { ++calls; });
        std::ofstream(dir.path / L"x.txt") << "y";
        Sleep(500);
    }
    queue.runUntil([] { return false; }, 300ms);
    CHECK(calls == 0);
    // 無いフォルダでも落ちない
    core::DirWatcher none(dir.path / L"無い", queue.poster(), [&](std::vector<fs::path>) { ++calls; });
}

TEST_CASE("DirWatcher は、作ったスレッドが終わっても動く") {
    const TempDir dir;
    core::EventQueue queue;
    int calls = 0;
    std::unique_ptr<core::DirWatcher> w;
    std::thread([&] {
        w = std::make_unique<core::DirWatcher>(dir.path, queue.poster(), [&](std::vector<fs::path>) { ++calls; });
    }).join();
    queue.runUntil([] { return false; }, 400ms);
    calls = 0;
    std::ofstream(dir.path / L"x.txt") << "y";
    CHECK(queue.runUntil([&] { return calls > 0; }, 5s));
}
