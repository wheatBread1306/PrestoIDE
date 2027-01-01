// java プラグインが同梱する Java の起動役。gradlew.bat や mvn.cmd は JAVA_HOME を見るので、正しい場所を指していなければ直して渡す。
//   java-launch --main <X.java> <引数...>   そのファイルと、そこから使うファイルをコンパイルして動かす。
// java X.java は、ほかのファイルを使えるのが Java 22 からなので、自分で javac を呼ぶ
#include <fstream>
#include <iterator>
#include <regex>

#include "java_find.h"
#include "launcher/launcher.h"

namespace {

namespace fs = std::filesystem;

std::wstring findJava() {
    const java::Jdk j = java::find();
    if (j.home.empty()) return {};
    if (java::inspect(java::env(L"JAVA_HOME")).home.empty()) SetEnvironmentVariableW(L"JAVA_HOME", j.home.c_str());
    return (j.home / L"bin" / L"java.exe").wstring();
}

const launcher::Runtime kJava{findJava, "Java が見つかりません。JDK 21 以上を https://adoptium.net/ などから入れてください"};

int run(std::vector<std::wstring> args) {
    std::vector<wchar_t*> argv;
    for (auto& a : args) argv.push_back(a.data());
    return launcher::run(kJava, static_cast<int>(argv.size()), argv.data());
}

int runMain(const fs::path& file, const std::vector<std::wstring>& rest) {
    const std::wstring java = findJava();
    if (java.empty()) return run({L"java-launch"});  // 見つからないことを知らせる
    std::ifstream f(file, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    std::smatch m;
    std::wstring main = file.stem().wstring();
    if (std::regex_search(text, m, std::regex(R"((?:^|\n)\s*package\s+([\w.]+)\s*;)"))) {
        const std::string package = m[1].str();
        main = std::wstring(package.begin(), package.end()) + L"." + main;
    }
    const fs::path out = fs::temp_directory_path() / (L"presto-java-run-" + std::to_wstring(GetCurrentProcessId()));
    int code = run({L"java-launch", L"--run", (fs::path(java).parent_path() / L"javac.exe").wstring(), L"-encoding", L"UTF-8", L"-g", L"-d", out.wstring(),
                    L"-sourcepath", file.has_parent_path() ? file.parent_path().wstring() : L".", file.wstring()});
    if (code == 0) {
        std::vector<std::wstring> args{L"java-launch", L"-cp", out.wstring(), main};
        args.insert(args.end(), rest.begin(), rest.end());
        code = run(std::move(args));
    }
    std::error_code ec;
    fs::remove_all(out, ec);
    return code;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc >= 3 && std::wstring_view(argv[1]) == L"--main") return runMain(argv[2], {argv + 3, argv + argc});
    return launcher::run(kJava, argc, argv);
}
