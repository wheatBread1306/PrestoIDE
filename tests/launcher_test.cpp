// プラグインの起動用 exe がバッチを動かすとき、引数が変わらず、コマンドにならないこと。
// 自分自身を「launcher になる子」と「引数を出す子」にして、実際の cmd を通す
#define DOCTEST_CONFIG_IMPLEMENT
#include "../plugins/runtime-launcher/launcher.cpp"

#include <doctest.h>

#include <filesystem>
#include <fstream>

#include "core/process.h"
#include "core/text.h"

namespace fs = std::filesystem;

namespace {

fs::path selfExe() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return path;
}

std::wstring findCmd() {
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    return std::wstring(system) + L"\\cmd.exe";
}

// launcher --run <program> <args...> を子で動かす
core::RunResult launch(const std::wstring& program, const std::vector<std::wstring>& args) {
    core::ProcessOptions o;
    o.exe = selfExe();
    o.args = {L"--launcher", L"--run", program};
    o.args.insert(o.args.end(), args.begin(), args.end());
    return core::run(o, 30000);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    const std::wstring_view role = argc > 1 ? argv[1] : L"";
    if (role == L"--args") {
        for (int i = 2; i < argc; ++i) {
            const std::string s = core::toUtf8(argv[i]) + "\n";
            DWORD written = 0;
            WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s.data(), static_cast<DWORD>(s.size()), &written, nullptr);
        }
        return 0;
    }
    if (role == L"--launcher") {
        argv[1] = argv[0];
        return launcher::run({findCmd, "cmd がありません"}, argc - 1, argv + 1);
    }
    return doctest::Context().run();
}

TEST_CASE("バッチの引数は変わらず届き、コマンドにならない") {
    const std::vector<std::wstring> args = {L"a\"&echo INJECTED&\"", L"x&echo INJECTED", L"%PATH%", L"100%",
                                            L"a^b", L"a!b!", L"a\\", L"a b\\\\", L"", L"日本 語", L"plain"};
    const fs::path dir = selfExe().parent_path() / L"launcher_test 作業" / L"a&b c%PATH%";
    fs::create_directories(dir);
    const fs::path bat = dir / L"f.bat";
    std::ofstream(bat) << "@\"" << selfExe().string() << "\" --args %*\r\n@exit /b 5\r\n";

    std::string expected;
    for (const auto& a : args) expected += core::toUtf8(a) + "\n";
    std::wstring slashed = bat.wstring();
    std::replace(slashed.begin(), slashed.end(), L'\\', L'/');
    for (const auto& program : {bat.wstring(), slashed}) {
        const auto r = launch(program, args);
        CHECK(r.err == "");
        CHECK(r.out == expected);
        CHECK(r.exitCode == 5);
    }

    const auto refused = launch(bat.wstring(), {L"a\n&echo INJECTED"});
    CHECK(refused.exitCode == 1);
    CHECK(refused.out == "");
    CHECK_FALSE(refused.err.empty());
    CHECK(launch((dir / L"missing.bat").wstring(), {}).exitCode == 1);

    fs::remove_all(dir.parent_path());
}
