#include "app/plugin_manifest.h"

#include <algorithm>
#include <cwctype>
#include <map>
#include <set>

#include "app/project_template.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/json.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;

namespace {

bool isValidId(std::string_view s) {
    if (s.empty() || s.size() > 64) return false;
    const auto isAlpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    const auto isAlnum = [&](char c) { return isAlpha(c) || (c >= '0' && c <= '9'); };
    if (!isAlpha(s.front()) && !(s.front() >= '0' && s.front() <= '9')) return false;
    return std::ranges::all_of(s, [&](char c) { return isAlnum(c) || c == '_' || c == '-'; });
}

bool isValidLanguageId(std::string_view s) {
    if (s.empty() || s.size() > 64) return false;
    return std::ranges::all_of(s, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; });
}

std::wstring lowerExtW(std::string_view ext) {
    std::wstring w = core::toWide(ext);
    for (auto& c : w) c = static_cast<wchar_t>(std::towlower(c));
    return w;
}

void setProblem(project::Problem* out, std::string title, std::string detail, std::string fix) {
    if (!out) return;
    out->title = std::move(title);
    out->detail = std::move(detail);
    out->fix = std::move(fix);
}

constexpr size_t kMaxPreviews = 16;
constexpr size_t kMaxPreviewList = 32;
constexpr size_t kMaxContains = 16;
constexpr size_t kMaxShortText = 200;

// base の中 (base そのものは含まない) か。リンクをたどった後のパスで比べる
bool isInside(const fs::path& base, const fs::path& full) {
    const fs::path rel = full.lexically_relative(base);
    if (rel.empty() || rel.is_absolute() || rel == L".") return false;
    return std::ranges::none_of(rel, [](const fs::path& part) { return part == L".."; });
}

// page の相対パスを調べて、実体の絶対パスを返す。使えなければ空
fs::path resolvePreviewPage(const fs::path& dir, const std::string& page) {
    if (page.empty() || page.size() > 260 || page.find(':') != std::string::npos || page.find('\0') != std::string::npos) return {};
    const fs::path rel = core::pathFromUtf8(page);
    if (rel.has_root_name() || rel.has_root_directory()) return {};
    if (std::ranges::any_of(rel, [](const fs::path& part) { return part == L".."; })) return {};
    const std::wstring ext = lowerExtW(core::toUtf8(rel.extension().wstring()));
    if (ext != L".html" && ext != L".htm") return {};
    std::error_code ec;
    const fs::path base = fs::canonical(dir, ec);
    if (ec) return {};
    const fs::path full = fs::canonical(dir / rel, ec);
    if (ec || !fs::is_regular_file(full, ec) || !isInside(base, full)) return {};
    return full;
}

// 文字列の配列を読む。無ければ true。空の要素、長すぎる要素、多すぎる要素は false
bool readStringList(const json::Value& item, std::string_view key, size_t maxCount, std::vector<std::string>& out) {
    const json::Value* v = item.find(key);
    if (!v) return true;
    if (!v->isArray() || v->array.size() > maxCount) return false;
    for (const auto& s : v->array) {
        if (!s.isString() || s.string.empty() || s.string.size() > kMaxShortText) return false;
        out.push_back(s.string);
    }
    return true;
}

// "previews" を読む。不正な項目は捨てて warnings に理由を足す (ほかの宣言は使えるままにする)
std::vector<PluginPreviewDef> readPreviews(const json::Value& root, const fs::path& dir, const std::string& pathStr,
                                           std::vector<project::Problem>& warnings) {
    std::vector<PluginPreviewDef> out;
    const json::Value* list = root.find("previews");
    if (!list) return out;
    const auto warn = [&](std::string reason) {
        warnings.push_back({core::trf("プラグイン定義の previews の項目を無視しました: {}", pathStr), std::move(reason),
                            core::tr("plugin.json の \"previews\" を直してください")});
    };
    if (!list->isArray()) {
        warn(core::tr("previews は配列にしてください"));
        return out;
    }
    std::set<std::string> seen;
    for (const auto& item : list->array) {
        if (out.size() >= kMaxPreviews) break;
        PluginPreviewDef def;
        def.id = item.isObject() ? item["id"].str() : std::string();
        def.title = item.isObject() ? item["title"].str() : std::string();
        def.titleEn = item.isObject() ? item["titleEn"].str() : std::string();
        if (!isValidId(def.id) || def.title.empty() || def.title.size() > kMaxShortText || def.titleEn.size() > kMaxShortText || seen.contains(def.id)) {
            warn(core::tr("項目はオブジェクトにし、id には英数字と _ - だけを、title には空でない文字列を指定してください (id は重複できません)"));
            continue;
        }
        std::vector<std::string> extensions;
        const bool lists = readStringList(item, "languages", kMaxPreviewList, def.languages) &&
                           readStringList(item, "extensions", kMaxPreviewList, extensions) &&
                           std::ranges::all_of(def.languages, isValidLanguageId) &&
                           std::ranges::all_of(extensions, [](const std::string& e) { return e.size() >= 2 && e[0] == '.'; });
        if (!lists || (def.languages.empty() && extensions.empty())) {
            warn(core::tr("languages は言語 ID の配列、extensions は \".ext\" の配列にし、少なくとも片方を指定してください"));
            continue;
        }
        for (const auto& e : extensions) def.extensions.push_back(lowerExtW(e));
        if (!readStringList(item, "contains", kMaxContains, def.contains)) {
            warn(core::tr("contains は短い空でない文字列の配列にしてください (16 個まで、200 バイトまで)"));
            continue;
        }
        def.page = resolvePreviewPage(dir, item["page"].str());
        if (def.page.empty()) {
            warn(core::tr("page にはプラグインのフォルダーの中にある .html ファイルを、相対パスで指定してください"));
            continue;
        }
        seen.insert(def.id);
        out.push_back(std::move(def));
    }
    return out;
}

std::string makeCMakeLists(std::string_view name) {
    return expandTemplate(
        "cmake_minimum_required(VERSION 3.25)\n"
        "project(plugin-{{name}} LANGUAGES CXX)\n"
        "\n"
        "set(CMAKE_CXX_STANDARD 20)\n"
        "set(CMAKE_CXX_STANDARD_REQUIRED ON)\n"
        "set(CMAKE_CXX_EXTENSIONS OFF)\n"
        "\n"
        "add_executable(plugin-{{name}} WIN32 main.cpp)\n"
        "target_include_directories(plugin-{{name}} PRIVATE \"${CMAKE_CURRENT_SOURCE_DIR}/sdk\")\n"
        "target_compile_definitions(plugin-{{name}} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)\n"
        "target_compile_options(plugin-{{name}} PRIVATE /utf-8 /W4 /WX /permissive-)\n"
        "target_link_libraries(plugin-{{name}} PRIVATE user32 gdi32)\n"
        "set_target_properties(plugin-{{name}} PROPERTIES\n"
        "  RUNTIME_OUTPUT_DIRECTORY \"${CMAKE_CURRENT_SOURCE_DIR}/bin\"\n"
        "  RUNTIME_OUTPUT_DIRECTORY_DEBUG \"${CMAKE_CURRENT_SOURCE_DIR}/bin\"\n"
        "  RUNTIME_OUTPUT_DIRECTORY_RELEASE \"${CMAKE_CURRENT_SOURCE_DIR}/bin\"\n"
        "  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO \"${CMAKE_CURRENT_SOURCE_DIR}/bin\"\n"
        ")\n",
        name);
}

std::string makePluginJson(std::string_view name) {
    return expandTemplate(
        "{\n"
        "  \"name\": \"{{name}}\",\n"
        "  \"title\": \"{{name}}\",\n"
        "  \"exe\": \"bin/plugin-{{name}}.exe\",\n"
        "  \"args\": [],\n"
        "  \"commands\": [\n"
        "    { \"id\": \"show\", \"title\": \"Show\" },\n"
        "    { \"id\": \"refresh\", \"title\": \"Refresh\" }\n"
        "  ]\n"
        "}\n",
        name);
}

std::string makeMainCpp(std::string_view name) {
    return expandTemplate(
        "#include <windows.h>\n"
        "\n"
        "#include <cstdio>\n"
        "#include <string>\n"
        "\n"
        "#include \"presto_plugin.h\"\n"
        "\n"
        "namespace {\n"
        "\n"
        "constexpr UINT kMsgRpc = WM_APP + 1;\n"
        "\n"
        "struct AppState {\n"
        "    HWND hwnd = nullptr;\n"
        "    presto::Plugin plugin;\n"
        "    std::string filePath = \"(not loaded)\";\n"
        "    std::string selectedText;\n"
        "    bool attached = false;\n"
        "};\n"
        "\n"
        "std::wstring toWide(const std::string& utf8) {\n"
        "    if (utf8.empty()) return {};\n"
        "    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);\n"
        "    std::wstring out(static_cast<size_t>(n), L'\\0');\n"
        "    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);\n"
        "    return out;\n"
        "}\n"
        "\n"
        "void refreshSelection(AppState& st) {\n"
        "    st.plugin.callTool(\"getCurrentSelection\", presto::Json::makeObject(), [&st](bool ok, const presto::Json& res) {\n"
        "        if (!ok) return;\n"
        "        const auto& content = res[\"content\"];\n"
        "        if (content.isArray() && !content.array.empty()) {\n"
        "            presto::Json parsed;\n"
        "            if (presto::parseJson(content.array[0][\"text\"].asString(), parsed)) {\n"
        "                const std::string fp = parsed[\"filePath\"].asString();\n"
        "                st.filePath = fp.empty() ? \"(no file)\" : fp;\n"
        "                st.selectedText = parsed[\"text\"].asString();\n"
        "                if (st.hwnd) InvalidateRect(st.hwnd, nullptr, TRUE);\n"
        "            }\n"
        "        }\n"
        "    });\n"
        "}\n"
        "\n"
        "LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {\n"
        "    auto* st = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));\n"
        "    if (msg == WM_NCCREATE) {\n"
        "        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);\n"
        "        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));\n"
        "        return TRUE;\n"
        "    }\n"
        "    if (!st) return DefWindowProcW(hwnd, msg, wp, lp);\n"
        "    if (msg == kMsgRpc) {\n"
        "        st->plugin.poll();\n"
        "        return 0;\n"
        "    }\n"
        "    if (msg == WM_PAINT) {\n"
        "        PAINTSTRUCT ps{};\n"
        "        HDC dc = BeginPaint(hwnd, &ps);\n"
        "        RECT rc{};\n"
        "        GetClientRect(hwnd, &rc);\n"
        "        HBRUSH bg = CreateSolidBrush(RGB(30, 32, 38));\n"
        "        FillRect(dc, &rc, bg);\n"
        "        DeleteObject(bg);\n"
        "        SetBkMode(dc, TRANSPARENT);\n"
        "        SetTextColor(dc, RGB(230, 235, 245));\n"
        "        RECT r = rc;\n"
        "        InflateRect(&r, -16, -16);\n"
        "        const std::wstring header = L\"{{name}} Plugin\\n\\nFile: \" + toWide(st->filePath) +\n"
        "                                    L\"\\nSelection: \" + toWide(st->selectedText);\n"
        "        DrawTextW(dc, header.c_str(), static_cast<int>(header.size()), &r, DT_LEFT | DT_WORDBREAK);\n"
        "        EndPaint(hwnd, &ps);\n"
        "        return 0;\n"
        "    }\n"
        "    if (msg == WM_DESTROY) {\n"
        "        PostQuitMessage(0);\n"
        "        return 0;\n"
        "    }\n"
        "    return DefWindowProcW(hwnd, msg, wp, lp);\n"
        "}\n"
        "\n"
        "}  // namespace\n"
        "\n"
        "int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {\n"
        "    WNDCLASSEXW wc{};\n"
        "    wc.cbSize = sizeof(wc);\n"
        "    wc.lpfnWndProc = wndProc;\n"
        "    wc.hInstance = hInst;\n"
        "    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);\n"
        "    wc.lpszClassName = L\"PrestoPluginWindow_{{name}}\";\n"
        "    RegisterClassExW(&wc);\n"
        "\n"
        "    AppState st;\n"
        "    st.hwnd = CreateWindowExW(0, wc.lpszClassName, L\"{{name}}\", WS_POPUP,\n"
        "                              0, 0, 640, 480, nullptr, nullptr, hInst, &st);\n"
        "\n"
        "    st.plugin.onCommand([&](const std::string& id) {\n"
        "        if (id == \"show\" || id == \"refresh\") {\n"
        "            if (!st.attached) {\n"
        "                st.attached = true;\n"
        "                st.plugin.attachWindow(st.hwnd, \"{{name}}\");\n"
        "            }\n"
        "            refreshSelection(st);\n"
        "        }\n"
        "    });\n"
        "    st.plugin.onShutdown([&] {\n"
        "        if (st.hwnd) PostMessageW(st.hwnd, WM_CLOSE, 0, 0);\n"
        "        else PostQuitMessage(0);\n"
        "    });\n"
        "\n"
        "    st.plugin.start(st.hwnd, kMsgRpc, \"{{name}}\", \"0.1.0\");\n"
        "\n"
        "    MSG msg{};\n"
        "    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {\n"
        "        TranslateMessage(&msg);\n"
        "        DispatchMessageW(&msg);\n"
        "    }\n"
        "    st.plugin.stop();\n"
        "    return 0;\n"
        "}\n",
        name);
}

}  // namespace

fs::path pluginsDir() { return core::dataDir() / L"plugins"; }

fs::path bundledPluginsDir() { return core::exeDir() / L"plugins"; }

std::string pluginCommandId(std::string_view pluginName, std::string_view commandId) {
    return "plugin." + std::string(pluginName) + "." + std::string(commandId);
}

std::string pluginCommandTitle(std::string_view pluginTitle, std::string_view commandTitle) {
    return std::string(pluginTitle) + ": " + std::string(commandTitle);
}

bool previewApplies(const PluginPreviewDef& def, const fs::path& path, std::string_view languageId, const std::function<std::string()>& text) {
    if (!def.languages.empty() && std::ranges::find(def.languages, languageId) == def.languages.end()) return false;
    if (!def.extensions.empty() &&
        std::ranges::find(def.extensions, lowerExtW(core::toUtf8(path.extension().wstring()))) == def.extensions.end())
        return false;
    if (def.contains.empty()) return true;
    const std::string body = text();
    return std::ranges::any_of(def.contains, [&](const std::string& s) { return body.find(s) != std::string::npos; });
}

std::optional<PluginManifest> loadPluginManifest(const fs::path& manifestPath, project::Problem* problem) {
    const std::string pathStr = core::pathUtf8(manifestPath);
    const auto text = core::readFile(manifestPath);
    if (!text) {
        setProblem(problem, core::trf("プラグイン定義を読めません: {}", pathStr), core::tr("ファイルを開けませんでした"),
                   core::tr("plugin.json の場所とアクセス権を確認してください"));
        return std::nullopt;
    }

    json::Value root;
    try {
        root = json::parse(*text);
    } catch (const std::exception& e) {
        setProblem(problem, core::trf("プラグイン定義の JSON が壊れています: {}", pathStr), e.what(),
                   core::tr("plugin.json の JSON 構文を修正して「プラグインを再読み込み」を実行してください"));
        return std::nullopt;
    }

    if (!root.isObject()) {
        setProblem(problem, core::trf("プラグイン定義の形式が不正です: {}", pathStr),
                   core::tr("最上位は JSON オブジェクトである必要があります"),
                   core::tr("plugin.json を { \"name\": ..., \"title\": ..., \"exe\": ..., \"commands\": [...] } の形に直してください"));
        return std::nullopt;
    }

    const std::string name = root["name"].str();
    if (name.empty() || !isValidId(name)) {
        setProblem(problem, core::trf("プラグイン定義の name が不正です: {}", pathStr),
                   name.empty() ? core::tr("name がありません") : core::trf("使用できない文字が含まれています: {}", name),
                   core::tr("name には英数字と _ - だけを指定してください"));
        return std::nullopt;
    }

    const std::string title = root["title"].str();
    if (title.empty()) {
        setProblem(problem, core::trf("プラグイン定義の title がありません: {}", pathStr),
                   core::trf("プラグイン '{}' に title が指定されていません", name),
                   core::tr("plugin.json に空でない \"title\" を足してください"));
        return std::nullopt;
    }

    const fs::path dir = manifestPath.parent_path();

    std::vector<PluginCommandDef> commands;
    if (const json::Value* cmdsVal = root.find("commands")) {
        if (!cmdsVal->isArray()) {
            setProblem(problem, core::trf("プラグイン定義の commands が配列ではありません: {}", pathStr),
                       core::tr("commands にはオブジェクトの配列を指定してください"),
                       core::tr("plugin.json の \"commands\" を [{\"id\": \"...\", \"title\": \"...\"}] の形に直してください"));
            return std::nullopt;
        }
        std::set<std::string> seenIds;
        for (const auto& item : cmdsVal->array) {
            if (!item.isObject()) {
                setProblem(problem, core::trf("プラグイン定義のコマンド項目が不正です: {}", pathStr),
                           core::tr("commands の各要素はオブジェクトである必要があります"),
                           core::tr("各コマンドを {\"id\": \"...\", \"title\": \"...\"} の形に直してください"));
                return std::nullopt;
            }
            const std::string cid = item["id"].str();
            const std::string ctitle = item["title"].str();
            if (cid.empty() || !isValidId(cid) || ctitle.empty()) {
                setProblem(problem, core::trf("プラグイン定義のコマンド id または title が不正です: {}", pathStr),
                           core::trf("プラグイン '{}' のコマンドに無効な id ('{}') または空の title があります", name, cid),
                           core::tr("各コマンドに英数字と _ - の id と、空でない title を指定してください"));
                return std::nullopt;
            }
            if (!seenIds.insert(cid).second) {
                setProblem(problem, core::trf("プラグイン定義のコマンド id が重複しています: {}", cid),
                           core::trf("{} のプラグイン '{}' に同じコマンド id '{}' が複数あります", pathStr, name, cid),
                           core::tr("plugin.json の commands 内で id が重複しないように直してください"));
                return std::nullopt;
            }
            commands.push_back({cid, ctitle});
        }
    }

    std::vector<editor::LanguageSpec> languages;
    if (const json::Value* langsVal = root.find("languages")) {
        if (!langsVal->isArray()) {
            setProblem(problem, core::trf("プラグイン定義の languages が配列ではありません: {}", pathStr),
                       core::tr("languages には言語定義オブジェクトの配列を指定してください"),
                       core::tr("plugin.json の \"languages\" を配列に直してください"));
            return std::nullopt;
        }
        for (const auto& item : langsVal->array) {
            if (!item.isObject()) {
                setProblem(problem, core::trf("プラグイン定義の言語項目が不正です: {}", pathStr),
                           core::tr("languages の各要素はオブジェクトである必要があります"),
                           core::tr("各言語項目を {\"id\": \"...\", \"extensions\": [\".ext\"], \"lexer\": \"...\"} の形に直してください"));
                return std::nullopt;
            }
            editor::LanguageSpec spec;
            spec.id = item["id"].str();
            if (!isValidLanguageId(spec.id)) {
                setProblem(problem, core::trf("プラグイン定義の言語 id が不正です: {}", pathStr),
                           spec.id.empty() ? core::tr("言語 id がありません")
                                           : core::trf("使用できない文字が含まれています: {}", spec.id),
                           core::tr("言語 id には英小文字・数字・- だけを指定してください"));
                return std::nullopt;
            }
            const json::Value* extsVal = item.find("extensions");
            if (!extsVal || !extsVal->isArray() || extsVal->array.empty()) {
                setProblem(problem, core::trf("プラグイン定義の言語 extensions が不正です: {}", spec.id),
                           core::tr("extensions には '.' で始まる拡張子を 1 つ以上指定してください"),
                           core::tr("plugin.json の \"extensions\" を [\".ext\"] の形に直してください"));
                return std::nullopt;
            }
            for (const auto& extItem : extsVal->array) {
                if (!extItem.isString() || extItem.string.size() < 2 || extItem.string[0] != '.') {
                    setProblem(problem, core::trf("プラグイン定義の拡張子が不正です: {}", spec.id),
                               core::trf("拡張子は '.' で始まる 2 文字以上の文字列である必要があります: {}", extItem.str()),
                               core::tr("plugin.json の \"extensions\" に \".ext\" の形で指定してください"));
                    return std::nullopt;
                }
                spec.extensions.push_back(lowerExtW(extItem.string));
            }
            const std::string lexerName = item["lexer"].str();
            const auto kind = editor::languageKindFromLexerName(lexerName);
            if (!kind) {
                setProblem(problem, core::trf("プラグイン定義の lexer が不明です: {}", lexerName),
                           core::trf("言語 '{}' で指定された lexer '{}' は使えません", spec.id, lexerName),
                           core::tr("lexer には cpp, cmake, json, markdown, python, asm, html, css, props のいずれかを指定してください"));
                return std::nullopt;
            }
            spec.kind = *kind;

            if (const json::Value* kwVal = item.find("keywords")) {
                if (!kwVal->isArray()) {
                    setProblem(problem, core::trf("プラグイン定義の keywords が配列ではありません: {}", spec.id),
                               core::tr("keywords には文字列の配列を指定してください"),
                               core::tr("plugin.json の \"keywords\" を文字列の配列に直してください"));
                    return std::nullopt;
                }
                for (const auto& kw : kwVal->array) {
                    if (!kw.isString()) {
                        setProblem(problem, core::trf("プラグイン定義の keywords に文字列以外が含まれています: {}", spec.id),
                                   core::tr("keywords の要素はすべて文字列である必要があります"),
                                   core::tr("plugin.json の \"keywords\" の要素を文字列に直してください"));
                        return std::nullopt;
                    }
                    spec.keywords.push_back(kw.string);
                }
            }

            if (const json::Value* propVal = item.find("properties")) {
                if (!propVal->isObject()) {
                    setProblem(problem, core::trf("プラグイン定義の properties がオブジェクトではありません: {}", spec.id),
                               core::tr("properties には文字列から文字列へのオブジェクトを指定してください"),
                               core::tr("plugin.json の \"properties\" を {\"key\": \"value\"} の形に直してください"));
                    return std::nullopt;
                }
                for (const auto& member : propVal->object) {
                    if (!member.value.isString()) {
                        setProblem(problem, core::trf("プラグイン定義の properties の値が文字列ではありません: {}", spec.id),
                                   core::trf("キー '{}' の値は文字列である必要があります", member.key),
                                   core::tr("plugin.json の \"properties\" の値を文字列に直してください"));
                        return std::nullopt;
                    }
                    spec.properties.emplace_back(member.key, member.value.string);
                }
            }

            languages.push_back(std::move(spec));
        }
    }

    std::optional<PluginTargetsDef> targets;
    if (const json::Value* targetsVal = root.find("targets")) {
        if (!targetsVal->isObject()) {
            setProblem(problem, core::trf("プラグイン定義の targets がオブジェクトではありません: {}", pathStr),
                       core::tr("targets には {\"when\": [...], \"command\": [...]} のオブジェクトを指定してください"),
                       core::tr("plugin.json の \"targets\" をオブジェクトに直してください"));
            return std::nullopt;
        }
        PluginTargetsDef td;
        const json::Value* whenVal = targetsVal->find("when");
        if (!whenVal || !whenVal->isArray() || whenVal->array.empty()) {
            setProblem(problem, core::trf("プラグイン定義の targets.when が不正です: {}", pathStr),
                       core::tr("targets.when には 1 つ以上のファイル名 (文字列の配列) を指定してください"),
                       core::tr("plugin.json の \"targets\".\"when\" を [\"package.json\"] の形に直してください"));
            return std::nullopt;
        }
        for (const auto& item : whenVal->array) {
            if (!item.isString() || item.string.empty()) {
                setProblem(problem, core::trf("プラグイン定義の targets.when に空または文字列以外が含まれています: {}", pathStr),
                           core::tr("targets.when の要素はすべて空でない文字列である必要があります"),
                           core::tr("plugin.json の \"targets\".\"when\" の要素を文字列に直してください"));
                return std::nullopt;
            }
            td.when.push_back(item.string);
        }
        const json::Value* cmdVal = targetsVal->find("command");
        if (!cmdVal || !cmdVal->isArray() || cmdVal->array.empty()) {
            setProblem(problem, core::trf("プラグイン定義の targets.command が不正です: {}", pathStr),
                       core::tr("targets.command には 1 つ以上の文字列の配列を指定してください"),
                       core::tr("plugin.json の \"targets\".\"command\" を [\"...\"] の形に直してください"));
            return std::nullopt;
        }
        for (const auto& item : cmdVal->array) {
            if (!item.isString()) {
                setProblem(problem, core::trf("プラグイン定義の targets.command に文字列以外が含まれています: {}", pathStr),
                           core::tr("targets.command の要素はすべて文字列である必要があります"),
                           core::tr("plugin.json の \"targets\".\"command\" の要素を文字列に直してください"));
                return std::nullopt;
            }
            td.command.push_back(item.string);
        }
        if (td.command.front().empty()) {
            setProblem(problem, core::trf("プラグイン定義の targets.command[0] が空です: {}", pathStr),
                       core::tr("targets.command の先頭には実行するプログラムを指定してください"),
                       core::tr("plugin.json の \"targets\".\"command\" の先頭を空でない文字列に直してください"));
            return std::nullopt;
        }
        targets = std::move(td);
    }

    std::vector<PluginLspDef> languageServers;
    if (const json::Value* lspsVal = root.find("languageServers")) {
        if (!lspsVal->isArray()) {
            setProblem(problem, core::trf("プラグイン定義の languageServers が配列ではありません: {}", pathStr),
                       core::tr("languageServers にはオブジェクトの配列を指定してください"),
                       core::tr("plugin.json の \"languageServers\" を配列に直してください"));
            return std::nullopt;
        }
        for (const auto& item : lspsVal->array) {
            if (!item.isObject()) {
                setProblem(problem, core::trf("プラグイン定義の languageServers 項目が不正です: {}", pathStr),
                           core::tr("languageServers の各要素はオブジェクトである必要があります"),
                           core::tr("各項目を {\"languages\": [...], \"command\": [...]} の形に直してください"));
                return std::nullopt;
            }
            PluginLspDef def;
            const json::Value* langsVal = item.find("languages");
            if (!langsVal || !langsVal->isArray() || langsVal->array.empty()) {
                setProblem(problem, core::trf("プラグイン定義の languageServers.languages が不正です: {}", pathStr),
                           core::tr("languages には 1 つ以上の言語 ID (文字列の配列) を指定してください"),
                           core::tr("plugin.json の \"languageServers\" の \"languages\" を [\"...\"] の形に直してください"));
                return std::nullopt;
            }
            for (const auto& lang : langsVal->array) {
                if (!lang.isString() || lang.string.empty()) {
                    setProblem(problem, core::trf("プラグイン定義の languageServers.languages に空または文字列以外が含まれています: {}", pathStr),
                               core::tr("languages の要素はすべて空でない文字列である必要があります"),
                               core::tr("plugin.json の \"languageServers\" の \"languages\" の要素を文字列に直してください"));
                    return std::nullopt;
                }
                def.languages.push_back(lang.string);
            }
            const json::Value* cmdVal = item.find("command");
            if (!cmdVal || !cmdVal->isArray() || cmdVal->array.empty()) {
                setProblem(problem, core::trf("プラグイン定義の languageServers.command が不正です: {}", pathStr),
                           core::tr("command には 1 つ以上の文字列の配列を指定してください"),
                           core::tr("plugin.json の \"languageServers\" の \"command\" を [\"...\"] の形に直してください"));
                return std::nullopt;
            }
            for (const auto& arg : cmdVal->array) {
                if (!arg.isString()) {
                    setProblem(problem, core::trf("プラグイン定義の languageServers.command に文字列以外が含まれています: {}", pathStr),
                               core::tr("command の要素はすべて文字列である必要があります"),
                               core::tr("plugin.json の \"languageServers\" の \"command\" の要素を文字列に直してください"));
                    return std::nullopt;
                }
                def.command.push_back(arg.string);
            }
            if (def.command.front().empty()) {
                setProblem(problem, core::trf("プラグイン定義の languageServers.command[0] が空です: {}", pathStr),
                           core::tr("command の先頭には実行するプログラムを指定してください"),
                           core::tr("plugin.json の \"languageServers\" の \"command\" の先頭を空でない文字列に直してください"));
                return std::nullopt;
            }
            if (const json::Value* initVal = item.find("initializationOptions")) {
                def.initializationOptions = *initVal;
            }
            languageServers.push_back(std::move(def));
        }
    }

    std::vector<PluginDebuggerDef> debuggers;
    if (const json::Value* dbgsVal = root.find("debuggers")) {
        if (!dbgsVal->isArray()) {
            setProblem(problem, core::trf("プラグイン定義の debuggers が配列ではありません: {}", pathStr),
                       core::tr("debuggers にはオブジェクトの配列を指定してください"),
                       core::tr("plugin.json の \"debuggers\" を配列に直してください"));
            return std::nullopt;
        }
        for (const auto& item : dbgsVal->array) {
            if (!item.isObject()) {
                setProblem(problem, core::trf("プラグイン定義の debuggers 項目が不正です: {}", pathStr),
                           core::tr("debuggers の各要素はオブジェクトである必要があります"),
                           core::tr("各項目を type, languages, command, launch を持つオブジェクトに直してください"));
                return std::nullopt;
            }
            PluginDebuggerDef def;
            def.type = item["type"].str();
            if (def.type.empty()) {
                setProblem(problem, core::trf("プラグイン定義の debuggers.type が不正です: {}", pathStr),
                           core::tr("type には空でない文字列を指定してください"),
                           core::tr("plugin.json の \"debuggers\" の \"type\" を空でない文字列に直してください"));
                return std::nullopt;
            }
            const json::Value* langsVal = item.find("languages");
            if (!langsVal || !langsVal->isArray() || langsVal->array.empty()) {
                setProblem(problem, core::trf("プラグイン定義の debuggers.languages が不正です: {}", pathStr),
                           core::tr("languages には 1 つ以上の言語 ID (文字列の配列) を指定してください"),
                           core::tr("plugin.json の \"debuggers\" の \"languages\" を [\"...\"] の形に直してください"));
                return std::nullopt;
            }
            for (const auto& lang : langsVal->array) {
                if (!lang.isString() || lang.string.empty()) {
                    setProblem(problem, core::trf("プラグイン定義の debuggers.languages に空または文字列以外が含まれています: {}", pathStr),
                               core::tr("languages の要素はすべて空でない文字列である必要があります"),
                               core::tr("plugin.json の \"debuggers\" の \"languages\" の要素を文字列に直してください"));
                    return std::nullopt;
                }
                def.languages.push_back(lang.string);
            }
            if (const json::Value* trVal = item.find("transport")) {
                if (!trVal->isString() || (trVal->string != "stdio" && trVal->string != "tcp")) {
                    setProblem(problem, core::trf("プラグイン定義の debuggers.transport が不正です: {}", pathStr),
                               core::tr("transport には \"stdio\" または \"tcp\" を指定してください"),
                               core::tr("plugin.json の \"debuggers\" の \"transport\" を \"stdio\" または \"tcp\" に直してください"));
                    return std::nullopt;
                }
                def.tcp = trVal->string == "tcp";
            }
            const json::Value* cmdVal = item.find("command");
            if (!cmdVal || !cmdVal->isArray() || cmdVal->array.empty()) {
                setProblem(problem, core::trf("プラグイン定義の debuggers.command が不正です: {}", pathStr),
                           core::tr("command には 1 つ以上の文字列の配列を指定してください"),
                           core::tr("plugin.json の \"debuggers\" の \"command\" を [\"...\"] の形に直してください"));
                return std::nullopt;
            }
            for (const auto& arg : cmdVal->array) {
                if (!arg.isString()) {
                    setProblem(problem, core::trf("プラグイン定義の debuggers.command に文字列以外が含まれています: {}", pathStr),
                               core::tr("command の要素はすべて文字列である必要があります"),
                               core::tr("plugin.json の \"debuggers\" の \"command\" の要素を文字列に直してください"));
                    return std::nullopt;
                }
                def.command.push_back(arg.string);
            }
            if (def.command.front().empty()) {
                setProblem(problem, core::trf("プラグイン定義の debuggers.command[0] が空です: {}", pathStr),
                           core::tr("command の先頭には実行するプログラムを指定してください"),
                           core::tr("plugin.json の \"debuggers\" の \"command\" の先頭を空でない文字列に直してください"));
                return std::nullopt;
            }
            const json::Value* launchVal = item.find("launch");
            if (!launchVal || !launchVal->isObject()) {
                setProblem(problem, core::trf("プラグイン定義の debuggers.launch が不正です: {}", pathStr),
                           core::tr("launch には JSON オブジェクトを指定してください"),
                           core::tr("plugin.json の \"debuggers\" の \"launch\" をオブジェクトに直してください"));
                return std::nullopt;
            }
            def.launch = *launchVal;
            debuggers.push_back(std::move(def));
        }
    }

    std::vector<project::Problem> warnings;
    std::vector<PluginPreviewDef> previews = readPreviews(root, dir, pathStr, warnings);

    if (commands.empty() && languages.empty() && !targets && languageServers.empty() && debuggers.empty() && previews.empty()) {
        if (!warnings.empty()) {
            if (problem) *problem = std::move(warnings.front());
            return std::nullopt;
        }
        setProblem(problem, core::trf("プラグインが何も宣言していません: {}", pathStr),
                   core::trf("プラグイン '{}' に commands も languages も targets も languageServers も debuggers もありません", name),
                   core::tr("plugin.json に \"commands\"、\"languages\"、\"targets\"、\"languageServers\"、または \"debuggers\" を足してください"));
        return std::nullopt;
    }

    fs::path exePath;
    std::vector<std::wstring> args;
    if (!commands.empty()) {
        const std::string exeRaw = root["exe"].str();
        if (exeRaw.empty()) {
            setProblem(problem, core::trf("プラグイン定義の exe がありません: {}", pathStr),
                       core::trf("プラグイン '{}' に実行ファイル (exe) が指定されていません", name),
                       core::tr("plugin.json に \"exe\" (相対パスまたは絶対パス) を足してください"));
            return std::nullopt;
        }

        exePath = core::pathFromUtf8(exeRaw);
        if (exePath.is_relative()) exePath = dir / exePath;
        std::error_code ec;
        const fs::path canonicalExe = fs::weakly_canonical(exePath, ec);
        if (!ec) exePath = canonicalExe;
        else exePath = exePath.lexically_normal();

        if (!fs::is_regular_file(exePath, ec)) {
            setProblem(problem, core::trf("プラグインの実行ファイルが見つかりません: {}", name),
                       core::trf("{} ({})", core::pathUtf8(exePath), pathStr),
                       core::tr("プラグインをビルドするか、plugin.json の \"exe\" のパスを直してください"));
            return std::nullopt;
        }

        if (const json::Value* argsVal = root.find("args")) {
            if (!argsVal->isArray()) {
                setProblem(problem, core::trf("プラグイン定義の args が配列ではありません: {}", pathStr),
                           core::tr("args には文字列の配列を指定してください"),
                           core::tr("plugin.json の \"args\" を [] または文字列の配列に直してください"));
                return std::nullopt;
            }
            for (const auto& item : argsVal->array) {
                if (!item.isString()) {
                    setProblem(problem, core::trf("プラグイン定義の args に文字列以外が含まれています: {}", pathStr),
                               core::tr("args の要素はすべて文字列である必要があります"),
                               core::tr("plugin.json の \"args\" の要素を文字列に直してください"));
                    return std::nullopt;
                }
                args.push_back(core::toWide(item.string));
            }
        }
    }

    PluginManifest m;
    m.name = name;
    m.title = title;
    m.dir = dir;
    m.manifest = manifestPath;
    m.exe = std::move(exePath);
    m.args = std::move(args);
    m.commands = std::move(commands);
    m.languages = std::move(languages);
    m.targets = std::move(targets);
    m.languageServers = std::move(languageServers);
    m.debuggers = std::move(debuggers);
    m.previews = std::move(previews);
    m.warnings = std::move(warnings);
    return m;
}

namespace {

void loadPluginsFromDir(const fs::path& pluginsRoot, PluginLoadResult& result, std::set<std::string>& seenNames,
                        const std::set<std::string>* ignoredNames) {
    std::error_code ec;
    std::vector<fs::path> subdirs;
    for (const auto& entry : fs::directory_iterator(pluginsRoot, ec)) {
        if (ec) break;
        if (entry.is_directory(ec)) subdirs.push_back(entry.path());
    }
    std::ranges::sort(subdirs, [](const fs::path& a, const fs::path& b) { return core::pathKey(a) < core::pathKey(b); });

    for (const auto& dir : subdirs) {
        const fs::path manifestPath = dir / L"plugin.json";
        if (!fs::exists(manifestPath, ec)) continue;
        project::Problem prob;
        auto m = loadPluginManifest(manifestPath, &prob);
        if (!m) {
            result.problems.push_back(std::move(prob));
            continue;
        }
        if (ignoredNames && ignoredNames->contains(m->name)) continue;
        if (!seenNames.insert(m->name).second) {
            result.problems.push_back(
                {core::trf("プラグイン名が重複しています: {}", m->name),
                 core::trf("{} は既に別のフォルダーで登録されている名前 '{}' を使っています", core::pathUtf8(manifestPath), m->name),
                 core::tr("plugin.json の \"name\" を別の名前に変えるか、重複したフォルダーを消してください")});
            continue;
        }
        result.problems.insert(result.problems.end(), m->warnings.begin(), m->warnings.end());
        result.plugins.push_back(std::move(*m));
    }
}

void resolveLanguageOverlaps(PluginLoadResult& result) {
    std::ranges::sort(result.plugins, [](const PluginManifest& a, const PluginManifest& b) { return a.name < b.name; });
    std::map<std::wstring, std::string> claimedExts;
    std::map<std::string, std::string> claimedLspLangs;
    std::map<std::string, std::string> claimedDbgLangs;
    for (auto& plugin : result.plugins) {
        for (auto& spec : plugin.languages) {
            std::vector<std::wstring> kept;
            kept.reserve(spec.extensions.size());
            for (const auto& ext : spec.extensions) {
                const std::string extUtf8 = core::toUtf8(ext);
                if (editor::isCppFile(fs::path(L"file" + ext))) {
                    result.problems.push_back(
                        {core::trf("C/C++ の拡張子は上書きできません: {}", extUtf8),
                         core::trf("プラグイン '{}' が宣言した拡張子 '{}' は本体の C/C++ 用です", plugin.name, extUtf8),
                         core::tr("plugin.json の languages から C/C++ の拡張子を外してください")});
                    continue;
                }
                if (const auto it = claimedExts.find(ext); it != claimedExts.end()) {
                    result.problems.push_back(
                        {core::trf("拡張子 '{}' は '{}' が使っています", extUtf8, it->second),
                         core::trf("プラグイン '{}' の拡張子 '{}' は競合のため無効になりました", plugin.name, extUtf8),
                         core::tr("重複する拡張子をどちらかの plugin.json から外してください")});
                    continue;
                }
                claimedExts.emplace(ext, plugin.name);
                kept.push_back(ext);
            }
            spec.extensions = std::move(kept);
        }
        for (auto& lsp : plugin.languageServers) {
            std::vector<std::string> kept;
            kept.reserve(lsp.languages.size());
            for (const auto& lang : lsp.languages) {
                if (lang == "c" || lang == "cpp") {
                    result.problems.push_back(
                        {core::trf("C/C++ の言語サーバーは上書きできません: {}", lang),
                         core::trf("プラグイン '{}' が宣言した言語 '{}' は本体の C/C++ 用です", plugin.name, lang),
                         core::tr("plugin.json の languageServers から C/C++ を外してください")});
                    continue;
                }
                if (const auto it = claimedLspLangs.find(lang); it != claimedLspLangs.end()) {
                    result.problems.push_back(
                        {core::trf("言語 '{}' の言語サーバーは '{}' が使っています", lang, it->second),
                         core::trf("プラグイン '{}' の言語サーバー定義 '{}' は競合のため無効になりました", plugin.name, lang),
                         core::tr("重複する言語 ID をどちらかの plugin.json から外してください")});
                    continue;
                }
                claimedLspLangs.emplace(lang, plugin.name);
                kept.push_back(lang);
            }
            lsp.languages = std::move(kept);
        }
        for (auto& dbg : plugin.debuggers) {
            std::vector<std::string> kept;
            kept.reserve(dbg.languages.size());
            for (const auto& lang : dbg.languages) {
                if (lang == "c" || lang == "cpp") {
                    result.problems.push_back(
                        {core::trf("C/C++ のデバッガーは上書きできません: {}", lang),
                         core::trf("プラグイン '{}' が宣言した言語 '{}' は本体の C/C++ 用です", plugin.name, lang),
                         core::tr("plugin.json の debuggers から C/C++ を外してください")});
                    continue;
                }
                if (const auto it = claimedDbgLangs.find(lang); it != claimedDbgLangs.end()) {
                    result.problems.push_back(
                        {core::trf("言語 '{}' のデバッガーは '{}' が使っています", lang, it->second),
                         core::trf("プラグイン '{}' のデバッガー定義 '{}' は競合のため無効になりました", plugin.name, lang),
                         core::tr("重複する言語 ID をどちらかの plugin.json から外してください")});
                    continue;
                }
                claimedDbgLangs.emplace(lang, plugin.name);
                kept.push_back(lang);
            }
            dbg.languages = std::move(kept);
        }
    }
}

}  // namespace

PluginLoadResult loadPlugins(const fs::path& pluginsRoot) {
    PluginLoadResult result;
    std::error_code ec;
    if (pluginsRoot.empty() || !fs::is_directory(pluginsRoot, ec)) return result;
    std::set<std::string> seenNames;
    loadPluginsFromDir(pluginsRoot, result, seenNames, nullptr);
    resolveLanguageOverlaps(result);
    return result;
}

PluginLoadResult loadPlugins(const fs::path& userRoot, const fs::path& bundledRoot) {
    PluginLoadResult result;
    std::set<std::string> seenNames;
    std::error_code ec;
    if (!userRoot.empty() && fs::is_directory(userRoot, ec)) {
        loadPluginsFromDir(userRoot, result, seenNames, nullptr);
    }
    if (!bundledRoot.empty() && fs::is_directory(bundledRoot, ec)) {
        if (userRoot.empty() || !core::samePath(userRoot, bundledRoot)) {
            const std::set<std::string> userNames = seenNames;
            loadPluginsFromDir(bundledRoot, result, seenNames, &userNames);
        }
    }
    resolveLanguageOverlaps(result);
    return result;
}

bool createPluginScaffold(const fs::path& destDir, std::string_view pluginName, std::string_view sdkHeaderContent, std::string* error) {
    std::vector<ProjectFile> files;
    files.push_back({"CMakeLists.txt", makeCMakeLists(pluginName)});
    files.push_back({"plugin.json", makePluginJson(pluginName)});
    files.push_back({"main.cpp", makeMainCpp(pluginName)});
    files.push_back({"sdk/presto_plugin.h", std::string(sdkHeaderContent)});
    files.push_back({".gitignore", "build/\ncmake-build-*/\nbin/\n"});
    return writeProjectFiles(destDir, files, error);
}

}  // namespace app
