#include "app/project_template.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <set>
#include <utility>

#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;

namespace {

constexpr const char* kGitIgnore =
    "cmake-build-*/\n"
    "build/\n"
    ".cache/\n"
    ".vs/\n"
    "out/\n";

constexpr const char* kConsoleCmake =
    "cmake_minimum_required(VERSION 3.20)\n"
    "project({{name}} LANGUAGES CXX)\n"
    "\n"
    "set(CMAKE_CXX_STANDARD 20)\n"
    "set(CMAKE_CXX_STANDARD_REQUIRED ON)\n"
    "set(CMAKE_CXX_EXTENSIONS OFF)\n"
    "set(CMAKE_EXPORT_COMPILE_COMMANDS ON)\n"
    "\n"
    "add_executable({{name}} src/main.cpp)\n"
    "if(MSVC)\n"
    "  target_compile_options({{name}} PRIVATE /utf-8 /W4)\n"
    "else()\n"
    "  target_compile_options({{name}} PRIVATE -Wall -Wextra)\n"
    "endif()\n";

constexpr const char* kConsoleMain =
    "#include <iostream>\n"
    "\n"
    "int main() {\n"
    "    std::cout << \"Hello, {{name}}!\\n\";\n"
    "    return 0;\n"
    "}\n";

constexpr const char* kWin32Cmake =
    "cmake_minimum_required(VERSION 3.20)\n"
    "project({{name}} LANGUAGES CXX)\n"
    "\n"
    "set(CMAKE_CXX_STANDARD 20)\n"
    "set(CMAKE_CXX_STANDARD_REQUIRED ON)\n"
    "set(CMAKE_CXX_EXTENSIONS OFF)\n"
    "set(CMAKE_EXPORT_COMPILE_COMMANDS ON)\n"
    "\n"
    "add_executable({{name}} WIN32 src/main.cpp)\n"
    "target_compile_definitions({{name}} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)\n"
    "if(MSVC)\n"
    "  target_compile_options({{name}} PRIVATE /utf-8 /W4)\n"
    "else()\n"
    "  target_compile_options({{name}} PRIVATE -Wall -Wextra)\n"
    "endif()\n"
    "target_link_libraries({{name}} PRIVATE user32 gdi32)\n";

constexpr const char* kWin32Main =
    "#include <windows.h>\n"
    "\n"
    "namespace {\n"
    "\n"
    "LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {\n"
    "    switch (msg) {\n"
    "        case WM_PAINT: {\n"
    "            PAINTSTRUCT ps{};\n"
    "            HDC dc = BeginPaint(hwnd, &ps);\n"
    "            RECT rc{};\n"
    "            GetClientRect(hwnd, &rc);\n"
    "            SetBkMode(dc, TRANSPARENT);\n"
    "            DrawTextW(dc, L\"Hello, {{name}}!\", -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);\n"
    "            EndPaint(hwnd, &ps);\n"
    "            return 0;\n"
    "        }\n"
    "        case WM_DESTROY:\n"
    "            PostQuitMessage(0);\n"
    "            return 0;\n"
    "        default:\n"
    "            return DefWindowProcW(hwnd, msg, wParam, lParam);\n"
    "    }\n"
    "}\n"
    "\n"
    "}  // namespace\n"
    "\n"
    "int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {\n"
    "    constexpr wchar_t kClassName[] = L\"{{name}}Window\";\n"
    "    WNDCLASSW wc{};\n"
    "    wc.lpfnWndProc = wndProc;\n"
    "    wc.hInstance = hInstance;\n"
    "    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);\n"
    "    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);\n"
    "    wc.lpszClassName = kClassName;\n"
    "    if (!RegisterClassW(&wc)) return 1;\n"
    "\n"
    "    HWND hwnd = CreateWindowExW(\n"
    "        0, kClassName, L\"{{name}}\", WS_OVERLAPPEDWINDOW,\n"
    "        CW_USEDEFAULT, CW_USEDEFAULT, 800, 600,\n"
    "        nullptr, nullptr, hInstance, nullptr);\n"
    "    if (!hwnd) return 1;\n"
    "\n"
    "    ShowWindow(hwnd, nCmdShow);\n"
    "    UpdateWindow(hwnd);\n"
    "\n"
    "    MSG msg{};\n"
    "    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {\n"
    "        TranslateMessage(&msg);\n"
    "        DispatchMessageW(&msg);\n"
    "    }\n"
    "    return static_cast<int>(msg.wParam);\n"
    "}\n";

constexpr const char* kWasmPresets =
    "{\n"
    "  \"version\": 6,\n"
    "  \"cmakeMinimumRequired\": { \"major\": 3, \"minor\": 25, \"patch\": 0 },\n"
    "  \"configurePresets\": [\n"
    "    {\n"
    "      \"name\": \"wasm-base\",\n"
    "      \"hidden\": true,\n"
    "      \"generator\": \"Ninja\",\n"
    "      \"binaryDir\": \"${sourceDir}/cmake-build-${presetName}\",\n"
    "      \"toolchainFile\": \"$env{EMSDK}/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake\",\n"
    "      \"cacheVariables\": {\n"
    "        \"CMAKE_EXPORT_COMPILE_COMMANDS\": \"ON\"\n"
    "      }\n"
    "    },\n"
    "    {\n"
    "      \"name\": \"wasm-debug\",\n"
    "      \"displayName\": \"WASM Debug\",\n"
    "      \"inherits\": \"wasm-base\",\n"
    "      \"cacheVariables\": { \"CMAKE_BUILD_TYPE\": \"Debug\" }\n"
    "    },\n"
    "    {\n"
    "      \"name\": \"wasm-release\",\n"
    "      \"displayName\": \"WASM Release\",\n"
    "      \"inherits\": \"wasm-base\",\n"
    "      \"cacheVariables\": { \"CMAKE_BUILD_TYPE\": \"Release\" }\n"
    "    }\n"
    "  ],\n"
    "  \"buildPresets\": [\n"
    "    { \"name\": \"wasm-debug\", \"configurePreset\": \"wasm-debug\" },\n"
    "    { \"name\": \"wasm-release\", \"configurePreset\": \"wasm-release\" }\n"
    "  ]\n"
    "}\n";

constexpr const char* kWasmCmake =
    "cmake_minimum_required(VERSION 3.20)\n"
    "project({{name}} LANGUAGES C CXX)\n"
    "\n"
    "if(NOT EMSCRIPTEN)\n"
    "  message(FATAL_ERROR\n"
    "    \"This project must be configured with the Emscripten toolchain.\\n\"\n"
    "    \"Use a CMake preset (e.g. `cmake --preset wasm-debug`).\")\n"
    "endif()\n"
    "\n"
    "set(CMAKE_CXX_STANDARD 20)\n"
    "set(CMAKE_CXX_STANDARD_REQUIRED ON)\n"
    "set(CMAKE_CXX_EXTENSIONS OFF)\n"
    "set(CMAKE_EXPORT_COMPILE_COMMANDS ON)\n"
    "\n"
    "add_executable({{name}} src/main.cpp)\n"
    "set_target_properties({{name}} PROPERTIES SUFFIX \".html\")\n"
    "target_compile_options({{name}} PRIVATE -Wall -Wextra)\n";

constexpr const char* kWasmMain =
    "#include <iostream>\n"
    "\n"
    "int main() {\n"
    "    std::cout << \"Hello, {{name}} (WebAssembly)!\\n\";\n"
    "    return 0;\n"
    "}\n";

bool isAsciiLetter(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
bool isAsciiDigit(char c) { return c >= '0' && c <= '9'; }
bool isAsciiNameChar(char c) { return isAsciiLetter(c) || isAsciiDigit(c) || c == '_' || c == '-'; }
bool isWordChar(char c) { return isAsciiLetter(c) || isAsciiDigit(c) || c == '_'; }

std::wstring toLowerAscii(std::wstring_view s) {
    std::wstring out(s);
    for (wchar_t& c : out) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return out;
}

std::string toLowerAsciiUtf8(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

bool isSafeRelativePath(const fs::path& rel) {
    if (rel.empty() || rel.is_absolute() || rel.has_root_name() || rel.has_root_directory()) return false;
    for (const auto& part : rel) {
        if (part == L".." || part == L".") return false;
    }
    return true;
}

bool isGitComponent(std::wstring_view name) { return toLowerAscii(name) == L".git"; }

bool isCmakeBuildComponent(std::wstring_view name) { return toLowerAscii(name).starts_with(L"cmake-build-"); }

bool isExcludedNonGitDir(std::wstring_view name) {
    const std::wstring lower = toLowerAscii(name);
    if (lower == L".git" || lower == L"build" || lower == L".cache" || lower == L".vs" || lower == L".idea") return true;
    return lower.starts_with(L"cmake-build-");
}

bool hasExcludedGitPathComponent(const fs::path& rel) {
    for (const auto& part : rel) {
        const std::wstring w = part.wstring();
        if (isGitComponent(w) || isCmakeBuildComponent(w)) return true;
    }
    return false;
}

std::string relPathUtf8Slash(const fs::path& rel) {
    std::string s = core::pathUtf8(rel);
    std::ranges::replace(s, '\\', '/');
    return s;
}

// ファイルの先頭 8KB だけを読んで文字ファイルか判定する
bool isTextFile(const fs::path& p, bool* readOk = nullptr) {
    std::ifstream f(p, std::ios::binary);
    if (!f) {
        if (readOk) *readOk = false;
        return false;
    }
    if (readOk) *readOk = true;
    std::array<char, kTextCheckBytes> buf{};
    f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    const auto n = static_cast<size_t>(f.gcount());
    return isTextBytes(std::string_view(buf.data(), n));
}

std::string_view trimWhitespace(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    return s;
}

bool isSetextUnderline(std::string_view trimmed) {
    if (trimmed.empty()) return false;
    const char ch = trimmed.front();
    if (ch != '=' && ch != '-') return false;
    return std::ranges::all_of(trimmed, [ch](char c) { return c == ch; });
}

bool isReservedWindowsName(std::string_view name) {
    const size_t dot = name.find('.');
    const std::string base = toLowerAsciiUtf8(dot == std::string_view::npos ? name : name.substr(0, dot));
    static constexpr std::array<std::string_view, 22> kReserved = {
        "con",  "prn",  "aux",  "nul",  "com1", "com2", "com3", "com4", "com5", "com6", "com7",
        "com8", "com9", "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9",
    };
    return std::ranges::find(kReserved, base) != kReserved.end();
}

// Git のリポジトリであれば `git ls-files -co --exclude-standard -z` で相対パス一覧を取る
std::optional<std::vector<fs::path>> listFilesWithGit(const fs::path& sourceDir, const core::Environment& gitSearchEnv) {
    const fs::path gitExe = core::findOnPath(gitSearchEnv, L"git.exe");
    if (gitExe.empty()) return std::nullopt;

    core::Environment env = core::currentEnvironment();
    for (const wchar_t* var : {L"GIT_DIR", L"GIT_WORK_TREE", L"GIT_INDEX_FILE", L"GIT_PREFIX"}) env.erase(var);
    env[L"GIT_TERMINAL_PROMPT"] = L"0";
    env[L"GIT_OPTIONAL_LOCKS"] = L"0";

    core::ProcessOptions opts;
    opts.exe = gitExe;
    opts.cwd = sourceDir;
    opts.env = &env;
    opts.args = {L"-c", L"core.quotepath=off", L"ls-files", L"-co", L"--exclude-standard", L"-z"};

    const core::RunResult r = core::run(opts, 60000);
    if (!r.started || r.timedOut || r.exitCode != 0) return std::nullopt;

    std::vector<fs::path> result;
    std::set<std::wstring> seen;
    size_t pos = 0;
    while (pos < r.out.size()) {
        const size_t nul = r.out.find('\0', pos);
        const std::string_view entry(r.out.data() + pos, (nul == std::string::npos ? r.out.size() : nul) - pos);
        pos = (nul == std::string::npos) ? r.out.size() : nul + 1;
        if (entry.empty()) continue;

        const fs::path rel = core::pathFromUtf8(entry).lexically_normal();
        if (!isSafeRelativePath(rel) || hasExcludedGitPathComponent(rel)) continue;
        const std::wstring key = toLowerAscii(rel.wstring());
        if (!seen.insert(key).second) continue;

        std::error_code ec;
        const fs::path full = sourceDir / rel;
        if (!fs::is_regular_file(full, ec)) continue;
        result.push_back(rel);
        if (result.size() > kMaxTemplateFiles) break;
    }
    return result;
}

}  // namespace

const std::vector<ProjectPreset>& builtinPresets() {
    static const std::vector<ProjectPreset> presets = {
        {
            "console",
            core::tr("コンソール アプリ"),
            core::tr("標準出力に文字を出す C++20 の実行ファイル"),
            {
                {"CMakeLists.txt", kConsoleCmake},
                {"src/main.cpp", kConsoleMain},
                {".gitignore", kGitIgnore},
            },
        },
        {
            "win32",
            core::tr("Win32 GUI アプリ"),
            core::tr("ウィンドウを 1 つ出す Win32 API アプリ (UNICODE)"),
            {
                {"CMakeLists.txt", kWin32Cmake},
                {"src/main.cpp", kWin32Main},
                {".gitignore", kGitIgnore},
            },
        },
        {
            "wasm",
            "WebAssembly (Emscripten)",
            core::tr("ブラウザーで動く WebAssembly アプリ (CMakePresets.json 付き)"),
            {
                {"CMakePresets.json", kWasmPresets},
                {"CMakeLists.txt", kWasmCmake},
                {"src/main.cpp", kWasmMain},
                {".gitignore", kGitIgnore},
            },
        },
    };
    return presets;
}

std::optional<std::string> validateProjectName(std::string_view name) {
    if (name.empty()) return core::tr("プロジェクト名を入力してください");
    if (!isAsciiLetter(name.front())) return core::tr("先頭は英字にしてください");
    for (const char c : name) {
        if (!isAsciiNameChar(c)) return core::tr("使えるのは英数字と _ - だけです");
    }
    return std::nullopt;
}

std::optional<std::string> validateTemplateName(std::string_view name) {
    if (name.empty() || trimWhitespace(name).empty()) return core::tr("テンプレート名を入力してください");
    if (name == "." || name == "..") return core::tr("この名前は使えません");
    if (name.front() == ' ' || name.back() == ' ' || name.back() == '.') return core::tr("先頭や末尾に空白や . は使えません");
    if (name.front() == '.') return core::tr("先頭に . は使えません");
    for (const unsigned char uc : name) {
        if (uc < 0x20 || uc == '<' || uc == '>' || uc == ':' || uc == '"' || uc == '/' || uc == '\\' || uc == '|' || uc == '?' || uc == '*') {
            return core::tr("ファイル名に使えない文字が含まれています");
        }
    }
    if (isReservedWindowsName(name)) return core::tr("この名前は Windows で使えません");
    return std::nullopt;
}

std::string expandTemplate(std::string_view text, std::string_view projectName) {
    constexpr std::string_view kToken = "{{name}}";
    std::string out;
    out.reserve(text.size());
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t hit = text.find(kToken, pos);
        if (hit == std::string_view::npos) {
            out.append(text.substr(pos));
            break;
        }
        out.append(text.substr(pos, hit - pos));
        out.append(projectName);
        pos = hit + kToken.size();
    }
    return out;
}

std::string templatizeWord(std::string_view text, std::string_view projectName, bool* replaced) {
    if (replaced) *replaced = false;
    if (projectName.empty() || text.empty()) return std::string(text);

    constexpr std::string_view kToken = "{{name}}";
    std::string out;
    out.reserve(text.size());
    size_t pos = 0;
    bool didReplace = false;
    while (pos < text.size()) {
        // 既に {{name}} になっている箇所はそのまま残す
        if (text.substr(pos).starts_with(kToken)) {
            out.append(kToken);
            pos += kToken.size();
            continue;
        }
        const size_t hit = text.find(projectName, pos);
        if (hit == std::string_view::npos) {
            out.append(text.substr(pos));
            break;
        }
        const size_t existingToken = text.find(kToken, pos);
        if (existingToken != std::string_view::npos && existingToken < hit) {
            out.append(text.substr(pos, existingToken - pos));
            out.append(kToken);
            pos = existingToken + kToken.size();
            continue;
        }
        const bool leftOk = (hit == 0) || !isWordChar(text[hit - 1]);
        const size_t end = hit + projectName.size();
        const bool rightOk = (end == text.size()) || !isWordChar(text[end]);
        out.append(text.substr(pos, hit - pos));
        if (leftOk && rightOk) {
            out.append(kToken);
            didReplace = true;
            pos = end;
        } else {
            out.push_back(text[hit]);
            pos = hit + 1;
        }
    }
    if (replaced) *replaced = didReplace;
    return out;
}

bool isTextBytes(std::string_view bytes) {
    const size_t n = std::min(bytes.size(), kTextCheckBytes);
    return bytes.substr(0, n).find('\0') == std::string_view::npos;
}

std::vector<ProjectFile> renderPreset(const ProjectPreset& preset, std::string_view projectName) {
    std::vector<ProjectFile> out;
    out.reserve(preset.files.size());
    for (const auto& f : preset.files) {
        out.push_back({expandTemplate(f.path, projectName), expandTemplate(f.content, projectName)});
    }
    return out;
}

bool writeProjectFiles(const fs::path& destDir, const std::vector<ProjectFile>& files, std::string* error) {
    std::error_code ec;
    fs::create_directories(destDir, ec);
    if (ec) {
        if (error) *error = core::trf("フォルダーを作成できません: {}", core::pathUtf8(destDir));
        return false;
    }
    for (const auto& f : files) {
        const fs::path rel = core::pathFromUtf8(f.path).lexically_normal();
        if (!isSafeRelativePath(rel)) {
            if (error) *error = core::trf("不正なファイルパスです: {}", f.path);
            return false;
        }
        const fs::path target = destDir / rel;
        fs::create_directories(target.parent_path(), ec);
        if (ec) {
            if (error) *error = core::trf("フォルダーを作成できません: {}", core::pathUtf8(target.parent_path()));
            return false;
        }
        std::string writeErr;
        if (!core::writeFileAtomic(target, f.content, &writeErr)) {
            if (error) *error = writeErr.empty() ? core::trf("ファイルを書けません: {}", f.path) : writeErr;
            return false;
        }
    }
    return true;
}

fs::path userTemplatesDir() { return core::dataDir() / L"templates"; }

std::string readTemplateDescription(const fs::path& templateDir) {
    const auto raw = core::readFile(templateDir / L"README.md");
    if (!raw || raw->empty()) return core::tr("自分のテンプレート");

    std::string_view sv = *raw;
    if (sv.starts_with("\xEF\xBB\xBF")) sv.remove_prefix(3);

    std::vector<std::string_view> lines;
    size_t pos = 0;
    while (pos <= sv.size()) {
        const size_t nl = sv.find('\n', pos);
        if (nl == std::string_view::npos) {
            lines.push_back(trimWhitespace(sv.substr(pos)));
            break;
        }
        lines.push_back(trimWhitespace(sv.substr(pos, nl - pos)));
        pos = nl + 1;
    }

    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string_view line = lines[i];
        if (line.empty()) continue;
        if (line.front() == '#') continue;
        if (i + 1 < lines.size() && isSetextUnderline(lines[i + 1])) {
            ++i;
            continue;
        }
        return core::ensureUtf8(line);
    }
    return core::tr("自分のテンプレート");
}

std::vector<UserTemplate> listUserTemplates(const fs::path& templatesRoot) {
    std::vector<UserTemplate> out;
    std::error_code ec;
    if (!fs::is_directory(templatesRoot, ec)) return out;

    for (const auto& entry : fs::directory_iterator(templatesRoot, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) break;
        std::error_code itemEc;
        if (!entry.is_directory(itemEc)) continue;
        const std::string name = core::pathUtf8(entry.path().filename());
        if (name.empty() || name.front() == '.') continue;
        out.push_back({name, readTemplateDescription(entry.path()), entry.path()});
    }
    std::ranges::sort(out, [](const UserTemplate& a, const UserTemplate& b) {
        const std::string la = toLowerAsciiUtf8(a.name);
        const std::string lb = toLowerAsciiUtf8(b.name);
        if (la != lb) return la < lb;
        return a.name < b.name;
    });
    return out;
}

std::vector<UserTemplate> listUserTemplates() { return listUserTemplates(userTemplatesDir()); }

bool instantiateUserTemplate(const fs::path& templateDir, const fs::path& destDir, std::string_view projectName, std::string* error) {
    std::error_code ec;
    if (!fs::is_directory(templateDir, ec)) {
        if (error) *error = core::trf("テンプレートが見つかりません: {}", core::pathUtf8(templateDir));
        return false;
    }
    fs::create_directories(destDir, ec);
    if (ec) {
        if (error) *error = core::trf("フォルダーを作成できません: {}", core::pathUtf8(destDir));
        return false;
    }

    fs::recursive_directory_iterator it(templateDir, fs::directory_options::skip_permission_denied, ec);
    if (ec) {
        if (error) *error = core::trf("テンプレートを読めません: {}", core::pathUtf8(templateDir));
        return false;
    }
    for (const fs::recursive_directory_iterator end; it != end; it.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        const fs::path src = it->path();
        const std::wstring fname = src.filename().wstring();
        std::error_code itemEc;
        const bool isDir = it->is_directory(itemEc);
        if (isGitComponent(fname)) {
            if (isDir) it.disable_recursion_pending();
            continue;
        }

        const fs::path rel = src.lexically_relative(templateDir);
        const std::string expandedUtf8 = expandTemplate(relPathUtf8Slash(rel), projectName);
        const fs::path expandedRel = core::pathFromUtf8(expandedUtf8).lexically_normal();
        if (!isSafeRelativePath(expandedRel)) {
            if (error) *error = core::trf("不正なファイルパスです: {}", expandedUtf8);
            return false;
        }
        const fs::path target = destDir / expandedRel;

        if (isDir) {
            fs::create_directories(target, ec);
            if (ec) {
                if (error) *error = core::trf("フォルダーを作成できません: {}", core::pathUtf8(target));
                return false;
            }
            continue;
        }
        if (!it->is_regular_file(itemEc)) continue;

        fs::create_directories(target.parent_path(), ec);
        if (ec) {
            if (error) *error = core::trf("フォルダーを作成できません: {}", core::pathUtf8(target.parent_path()));
            return false;
        }

        bool readOk = false;
        const bool text = isTextFile(src, &readOk);
        if (!readOk) {
            if (error) *error = core::trf("ファイルを読めません: {}", core::pathUtf8(src));
            return false;
        }
        if (text) {
            const auto bytes = core::readFile(src);
            if (!bytes) {
                if (error) *error = core::trf("ファイルを読めません: {}", core::pathUtf8(src));
                return false;
            }
            const std::string expanded = expandTemplate(*bytes, projectName);
            std::string writeErr;
            if (!core::writeFileAtomic(target, expanded, &writeErr)) {
                if (error) *error = writeErr.empty() ? core::trf("ファイルを書けません: {}", expandedUtf8) : writeErr;
                return false;
            }
        } else {
            fs::copy_file(src, target, fs::copy_options::overwrite_existing, ec);
            if (ec) {
                if (error) *error = core::trf("ファイルをコピーできません: {}", expandedUtf8);
                return false;
            }
        }
    }
    return true;
}

SaveTemplatePlan planSaveTemplate(const fs::path& sourceDir, const std::string& sourceName, const core::Environment& gitSearchEnv) {
    SaveTemplatePlan plan;
    plan.sourceDir = sourceDir;
    plan.sourceName = sourceName;

    std::error_code ec;
    if (!fs::is_directory(sourceDir, ec)) {
        plan.error = core::trf("フォルダーが見つかりません: {}", core::pathUtf8(sourceDir));
        return plan;
    }

    std::vector<fs::path> relPaths;
    if (auto gitFiles = listFilesWithGit(sourceDir, gitSearchEnv)) {
        relPaths = std::move(*gitFiles);
    } else {
        fs::recursive_directory_iterator it(sourceDir, fs::directory_options::skip_permission_denied, ec);
        if (ec) {
            plan.error = core::trf("フォルダーを読めません: {}", core::pathUtf8(sourceDir));
            return plan;
        }
        for (const fs::recursive_directory_iterator end; it != end; it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            const fs::path p = it->path();
            const std::wstring fname = p.filename().wstring();
            std::error_code itemEc;
            if (it->is_directory(itemEc)) {
                if (isExcludedNonGitDir(fname)) it.disable_recursion_pending();
                continue;
            }
            if (isGitComponent(fname)) continue;
            if (!it->is_regular_file(itemEc)) continue;

            const fs::path rel = p.lexically_relative(sourceDir).lexically_normal();
            if (!isSafeRelativePath(rel)) continue;
            relPaths.push_back(rel);
            if (relPaths.size() > kMaxTemplateFiles) break;
        }
    }

    if (relPaths.size() > kMaxTemplateFiles) {
        plan.error = core::tr("ファイル数が多すぎます (上限 20,000 個)");
        return plan;
    }
    if (relPaths.empty()) {
        plan.error = core::tr("保存するファイルがありません");
        return plan;
    }

    plan.files.reserve(relPaths.size());
    for (const auto& rel : relPaths) {
        const fs::path full = sourceDir / rel;
        const uint64_t sz = fs::file_size(full, ec);
        if (ec) {
            plan.error = core::trf("ファイルサイズを取得できません: {}", relPathUtf8Slash(rel));
            return plan;
        }
        plan.totalBytes += sz;
        if (plan.totalBytes > kMaxTemplateBytes) {
            plan.error = core::tr("フォルダーが大きすぎます (上限 200MB)");
            return plan;
        }

        SaveTemplateEntry entry;
        entry.sourcePath = full;
        entry.templateRelPath = templatizeWord(relPathUtf8Slash(rel), sourceName, &entry.pathReplaced);

        bool readOk = false;
        entry.isText = isTextFile(full, &readOk);
        if (!readOk) {
            plan.error = core::trf("ファイルを読めません: {}", relPathUtf8Slash(rel));
            return plan;
        }
        if (entry.isText && !sourceName.empty()) {
            const auto bytes = core::readFile(full);
            if (!bytes) {
                plan.error = core::trf("ファイルを読めません: {}", relPathUtf8Slash(rel));
                return plan;
            }
            (void)templatizeWord(*bytes, sourceName, &entry.contentReplaced);
        }
        if (entry.pathReplaced || entry.contentReplaced) {
            ++plan.replaceFileCount;
        }
        plan.files.push_back(std::move(entry));
    }

    plan.ok = true;
    return plan;
}

bool executeSaveTemplate(const SaveTemplatePlan& plan, const fs::path& destTemplateDir, std::string* error) {
    if (!plan.ok) {
        if (error) *error = plan.error.empty() ? core::tr("保存計画が不正です") : plan.error;
        return false;
    }

    const fs::path parent = destTemplateDir.parent_path();
    std::error_code ec;
    fs::create_directories(parent, ec);
    if (ec) {
        if (error) *error = core::trf("テンプレートの親フォルダーを作成できません: {}", core::pathUtf8(parent));
        return false;
    }

    const fs::path staging =
        parent / (L".staging-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    fs::remove_all(staging, ec);
    ec.clear();
    fs::create_directories(staging, ec);
    if (ec) {
        if (error) *error = core::trf("一時フォルダーを作成できません: {}", core::pathUtf8(staging));
        return false;
    }

    const auto cleanupStaging = [&] {
        std::error_code rmEc;
        fs::remove_all(staging, rmEc);
    };

    for (const auto& entry : plan.files) {
        const fs::path rel = core::pathFromUtf8(entry.templateRelPath).lexically_normal();
        if (!isSafeRelativePath(rel)) {
            cleanupStaging();
            if (error) *error = core::trf("不正なファイルパスです: {}", entry.templateRelPath);
            return false;
        }
        const fs::path target = staging / rel;
        fs::create_directories(target.parent_path(), ec);
        if (ec) {
            cleanupStaging();
            if (error) *error = core::trf("フォルダーを作成できません: {}", core::pathUtf8(target.parent_path()));
            return false;
        }
        if (entry.isText && entry.contentReplaced) {
            const auto bytes = core::readFile(entry.sourcePath);
            if (!bytes) {
                cleanupStaging();
                if (error) *error = core::trf("ファイルを読めません: {}", core::pathUtf8(entry.sourcePath));
                return false;
            }
            const std::string out = templatizeWord(*bytes, plan.sourceName);
            std::string writeErr;
            if (!core::writeFileAtomic(target, out, &writeErr)) {
                cleanupStaging();
                if (error) *error = writeErr.empty() ? core::trf("ファイルを書けません: {}", entry.templateRelPath) : writeErr;
                return false;
            }
        } else {
            fs::copy_file(entry.sourcePath, target, fs::copy_options::overwrite_existing, ec);
            if (ec) {
                cleanupStaging();
                if (error) *error = core::trf("ファイルをコピーできません: {}", entry.templateRelPath);
                return false;
            }
        }
    }

    if (fs::exists(destTemplateDir, ec)) {
        fs::remove_all(destTemplateDir, ec);
        if (ec) {
            cleanupStaging();
            if (error) *error = core::trf("既存のテンプレートを削除できません: {}", core::pathUtf8(destTemplateDir));
            return false;
        }
    }
    fs::rename(staging, destTemplateDir, ec);
    if (ec) {
        cleanupStaging();
        if (error) *error = core::trf("テンプレートを配置できません: {}", core::pathUtf8(destTemplateDir));
        return false;
    }
    return true;
}

}  // namespace app
