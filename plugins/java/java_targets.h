// java プラグインの対象の一覧。Gradle、Maven、どちらもなければ Main.java
#pragma once
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "../runtime-launcher/targets.h"

namespace java_targets {

namespace fs = std::filesystem;

// javac (Gradle と java-launch --main): C:\p\Main.java:5: error: message。日本語の Windows では「エラー」。Maven: [ERROR] /C:/p/Main.java:[5,20] message
// Kotlin (Gradle): e: file:///C:/p/Main.kt:6:50 message。警告 (w:) は、本体が warning という語でしか見分けず、エラーになってしまうので拾わない
inline constexpr const char* kProblems =
    R"([{"regex":"^(\\S.*?\\.java):(\\d+): (?:error|エラー): (.*)$","file":1,"line":2,"message":3},)"
    R"({"regex":"^(\\S.*?\\.java):(\\d+): (warning): (.*)$","file":1,"line":2,"severity":3,"message":4},)"
    R"({"regex":"^\\[(ERROR|WARNING)\\] /?(\\S.*?\\.java):\\[(\\d+),(\\d+)\\] (.*)$","severity":1,"file":2,"line":3,"col":4,"message":5},)"
    R"({"regex":"^e: file:///(.*?\\.kts?):(\\d+):(\\d+):? (.*)$","file":1,"line":2,"col":3,"message":4}])";

inline std::string readAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// gradle run が使えるか (application プラグイン)。根と、すぐ下のフォルダーのビルド ファイルを見る
inline bool hasApplication(const fs::path& folder) {
    const auto check = [](const fs::path& dir) {
        for (const wchar_t* name : {L"build.gradle", L"build.gradle.kts"}) {
            const std::string s = readAll(dir / name);
            for (const char* mark : {"id 'application'", "id \"application\"", "id(\"application\")", "id('application')", "\n    application", "\n\tapplication", "plugin: 'application'"})
                if (s.find(mark) != std::string::npos) return true;
        }
        return false;
    };
    if (check(folder)) return true;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e;
        if (it->is_directory(e) && check(it->path())) return true;
    }
    return false;
}

inline std::string list(const fs::path& folder) {
    using targets::array;
    using targets::quote;
    using targets::str;
    std::error_code ec;
    const auto has = [&](const wchar_t* name) { return fs::exists(folder / name, ec); };
    const std::string launch = "{plugin}/bin/java-launch.exe";
    const std::string cwd = quote(str(folder));
    std::string out = "[";
    const auto add = [&](const std::string& name, const char* kind, std::vector<std::string> command, bool debug = false) {
        command.insert(command.begin(), launch);
        if (out.size() > 1) out += ",";
        out += "{\"name\":" + quote(name) + ",\"kind\":\"" + kind + "\",\"command\":" + array(command) + ",\"cwd\":" + cwd + ",\"problems\":" + kProblems;
        // main クラスとクラスパスは、java-bridge.exe が言語サーバーに聞いて足す
        if (debug) out += ",\"debug\":{\"type\":\"java\",\"request\":\"launch\",\"cwd\":" + cwd + ",\"console\":\"internalConsole\"}";
        out += "}";
    };

    if (has(L"build.gradle") || has(L"build.gradle.kts") || has(L"settings.gradle") || has(L"settings.gradle.kts")) {
        const std::string tool = has(L"gradlew.bat") ? str(folder / L"gradlew.bat") : "gradle";
        // plain: 進捗が画面の行を書き直すと、エラーの行を拾えない
        add("gradle build", "build", {"--run", tool, "build", "--console=plain"});
        if (hasApplication(folder)) add("gradle run", "run", {"--run", tool, "-I", "{plugin}/presto.gradle", "run", "--console=plain"}, true);
        add("gradle test", "run", {"--run", tool, "test", "--console=plain"});
    } else if (has(L"pom.xml")) {
        const std::string tool = has(L"mvnw.cmd") ? str(folder / L"mvnw.cmd") : "mvn";
        add("mvn compile", "build", {"--run", tool, "-B", "-ntp", "compile"}, true);
        add("mvn test", "run", {"--run", tool, "-B", "-ntp", "test"});
        add("mvn package", "build", {"--run", tool, "-B", "-ntp", "package"});
    } else {
        for (const wchar_t* name : {L"Main.java", L"src/Main.java"})
            if (has(name)) {
                const std::string file = str(fs::path(name));
                add("java " + file, "run", {"--main", file}, true);
                break;
            }
    }
    return out + "]";
}

}  // namespace java_targets
