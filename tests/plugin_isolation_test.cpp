// プラグインと SDK の独立の決まり: plugins/<名前> は自分のフォルダーと sdk/ だけを使い、sdk/ は sdk/ だけを使う。
// #include と、プラグインの CMakeLists.txt を調べる
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

const std::set<std::string> kExternal{"WebView2.h"};  // 引用符で書く、このリポジトリの外のヘッダー

bool inside(const fs::path& file, const fs::path& dir) {
    const fs::path rel = file.lexically_normal().lexically_relative(dir.lexically_normal());
    return !rel.empty() && *rel.begin() != L"..";
}

// own (plugins/<名前> か sdk) の中のソースを調べて、決まりを破る行を返す
void scan(const fs::path& root, const fs::path& own, std::vector<std::string>& bad) {
    static const std::regex include(R"(^\s*#\s*include\s*(["<])([^">]+)[">])");
    static const std::regex outside(R"(\.\./|CMAKE_SOURCE_DIR\}/(src|plugins)\b|\bPRIVATE\s+src\b)");
    static const std::regex core(R"(target_link_libraries\([^)]*\s(core|rpc|project|asm|lsp|dap|terminal|mcp)\b)");
    const fs::path sdk = root / L"sdk";
    for (const auto& entry : fs::recursive_directory_iterator(own)) {
        const fs::path& file = entry.path();
        const std::wstring ext = file.extension().wstring();
        const bool cmake = file.filename() == L"CMakeLists.txt";
        if (!entry.is_regular_file() || (!cmake && ext != L".h" && ext != L".hpp" && ext != L".cpp" && ext != L".c")) continue;
        std::ifstream in(file);
        std::string line;
        for (int number = 1; std::getline(in, line); ++number) {
            const auto report = [&] { bad.push_back(file.lexically_relative(root).generic_string() + ":" + std::to_string(number) + ": " + line); };
            std::smatch m;
            if (cmake) {
                if (std::regex_search(line, outside) || std::regex_search(line, core)) report();
                continue;
            }
            if (!std::regex_search(line, m, include)) continue;
            const fs::path name(m[2].str());
            if (m[1] == "<") {  // <...> でも、本体やプラグインのヘッダーは書けない
                if (fs::exists(root / L"src" / name) || fs::exists(root / L"plugins" / name)) report();
                continue;
            }
            const fs::path local = file.parent_path() / name, shared = sdk / name;
            const bool ok = fs::exists(local) ? inside(local, own) || inside(local, sdk)
                                              : fs::exists(shared) ? inside(shared, sdk)
                                              : kExternal.contains(m[2].str()) || fs::exists(root / L"third_party" / L"vst3sdk" / name);
            if (!ok) report();
        }
    }
}

std::vector<std::string> violations(const fs::path& root) {
    std::vector<std::string> bad;
    scan(root, root / L"sdk", bad);
    for (const auto& plugin : fs::directory_iterator(root / L"plugins"))
        if (plugin.is_directory()) scan(root, plugin.path(), bad);
    return bad;
}

}  // namespace

TEST_CASE("plugins/ と sdk/ は、自分と sdk/ だけを使う") {
    const auto bad = violations(fs::path(TEST_DATA_DIR).parent_path().parent_path());
    std::string all;
    for (const auto& b : bad) all += b + "\n";
    CHECK_MESSAGE(bad.empty(), all);
}

TEST_CASE("決まりを破る書き方は見つかる") {
    const fs::path t = fs::temp_directory_path() / (L"presto_isolation_" + std::to_wstring(GetCurrentProcessId()));
    const auto write = [&](const wchar_t* path, const char* text) {
        fs::create_directories((t / path).parent_path());
        std::ofstream(t / path) << text;
    };
    write(L"src/core/a.h", "");
    write(L"sdk/s.h", "#include \"../src/core/a.h\"\n");
    write(L"plugins/x/x.h", "");
    write(L"plugins/x/ok.cpp", "#include \"x.h\"\n#include \"s.h\"\n#include <vector>\n#include \"WebView2.h\"\n");
    write(L"plugins/y/bad.cpp", "#include \"core/a.h\"\n#include \"../x/x.h\"\n #  include <core/a.h>\n#include <x/x.h>\n");
    write(L"plugins/y/CMakeLists.txt", "target_include_directories(y PRIVATE ${CMAKE_SOURCE_DIR}/src)\ntarget_link_libraries(y PRIVATE rpc)\nadd_executable(y ../x/x.h)\n");
    CHECK(violations(t).size() == 8);
    std::error_code ec;
    fs::remove_all(t, ec);
}
