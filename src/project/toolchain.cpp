// 道具の検出。PATH に何も無くても動くようにする
#include <algorithm>

#include "core/files.h"
#include "core/i18n.h"
#include "core/json.h"
#include "core/text.h"
#include "project/internal.h"

namespace project::detail {

namespace {

std::wstring get(const core::Environment& env, const wchar_t* name) {
    const auto it = env.find(name);
    return it == env.end() ? std::wstring() : it->second;
}

std::vector<std::wstring> splitPath(std::wstring_view s) {
    std::vector<std::wstring> v;
    while (!s.empty()) {
        const size_t at = std::min(s.find(L';'), s.size());
        if (at) v.emplace_back(s.substr(0, at));
        s.remove_prefix(std::min(at + 1, s.size()));
    }
    return v;
}

void appendPath(core::Environment& env, const fs::path& dir) {
    auto& path = env[L"PATH"];
    if (!path.empty() && !path.ends_with(L';')) path += L';';
    path += dir.native();
}

bool sameText(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
           CSTR_EQUAL;
}

fs::path cacheFile() { return core::dataDir() / L"toolchain-msvc.json"; }

std::string toolsVersion(const fs::path& vcvars) {
    return core::readFile(vcvars.parent_path() / L"Microsoft.VCToolsVersion.default.txt").value_or("");
}

bool usable(const MsvcTools& t) {
    std::error_code ec;
    const auto sdk = t.vars.find(L"WindowsSdkVerBinPath");
    return !t.cl.empty() && fs::exists(t.cl, ec) && sdk != t.vars.end() && fs::exists(sdk->second, ec);
}

std::optional<MsvcTools> loadCache() try {
    const auto text = core::readFile(cacheFile());
    if (!text) return {};
    const json::Value v = json::parse(*text);
    const fs::path vcvars = core::pathFromUtf8(v["vcvars"].str());
    const std::string stamp = fileStamp(vcvars);
    if (stamp.empty() || stamp != v["stamp"].str() || toolsVersion(vcvars) != v["version"].str()) return {};
    MsvcTools t;
    for (const auto& m : v["vars"].object) t.vars[core::toWide(m.key)] = core::toWide(m.value.str());
    for (const auto& p : v["front"].array) t.pathFront.push_back(core::toWide(p.str()));
    for (const auto& p : v["back"].array) t.pathBack.push_back(core::toWide(p.str()));
    t.cl = core::pathFromUtf8(v["cl"].str());
    t.vc = vcvars.parent_path().parent_path().parent_path();
    if (!usable(t)) return {};
    return t;
} catch (const std::exception&) {
    return {};
}

void saveCache(const MsvcTools& t, const fs::path& vcvars) {
    auto v = json::Value::makeObject();
    auto vars = json::Value::makeObject();
    for (const auto& [name, value] : t.vars) vars.set(core::toUtf8(name), core::toUtf8(value));
    const auto list = [](const std::vector<std::wstring>& items) {
        auto a = json::Value::makeArray();
        for (const auto& i : items) a.push(core::toUtf8(i));
        return a;
    };
    v.set("vcvars", core::pathUtf8(vcvars)).set("stamp", fileStamp(vcvars)).set("version", toolsVersion(vcvars));
    v.set("cl", core::pathUtf8(t.cl)).set("vars", std::move(vars));
    v.set("front", list(t.pathFront)).set("back", list(t.pathBack));
    core::writeFileAtomic(cacheFile(), json::dump(v));
}

Problem msvcMissing() {
    return {core::tr("C++ コンパイラ (MSVC) が見つかりません"),
            core::tr("vswhere で「C++ によるデスクトップ開発」の入った Visual Studio / Build Tools を探しましたが、ありませんでした"),
            core::tr("Visual Studio Installer で「C++ によるデスクトップ開発」を追加し、「やり直し」を押してください")};
}

// .emscripten に書かれた使用中の版 (node/<版>/...)。読めなければフォルダの中で名前が最後のもの
fs::path bundledTool(const fs::path& root, const std::string& settings, const std::string& kind, const wchar_t* exe) {
    std::error_code ec;
    for (size_t at = 0; (at = settings.find("/" + kind + "/", at)) != std::string::npos; ++at) {
        const size_t end = settings.find_first_of("'\"\r\n", at);
        const fs::path p = root / core::pathFromUtf8(settings.substr(at + 1, end == std::string::npos ? end : end - at - 1));
        if (fs::is_regular_file(p, ec)) return p.lexically_normal().make_preferred();
    }
    std::vector<fs::path> versions;
    for (fs::directory_iterator it(root / core::pathFromUtf8(kind), ec), end; !ec && it != end; it.increment(ec)) {
        versions.push_back(it->path());
    }
    std::sort(versions.rbegin(), versions.rend());
    for (const auto& v : versions) {
        for (const fs::path& p : {v / exe, v / L"bin" / exe}) {
            if (fs::is_regular_file(p, ec)) return p;
        }
    }
    return {};
}

}  // namespace

BaseTools findBaseTools() {
    BaseTools t;
    const auto env = core::currentEnvironment();
    t.cmake = core::findTool(L"cmake/bin/cmake.exe");
    if (t.cmake.empty()) t.cmake = core::findOnPath(env, L"cmake.exe");
    t.ninja = core::findTool(L"ninja/ninja.exe");
    if (t.ninja.empty()) t.ninja = core::findOnPath(env, L"ninja.exe");
    auto clangd = core::findTool(L"clangd/bin/clangd.exe");
    if (clangd.empty()) clangd = core::findOnPath(env, L"clangd.exe");
    t.clangdDir = clangd.parent_path();
    for (fs::path* p : {&t.cmake, &t.ninja, &t.clangdDir}) p->make_preferred();
    return t;
}

std::optional<MsvcTools> detectMsvc(const Canceled& canceled, Problem& problem) {
    if (auto cached = loadCache()) return cached;

    const auto current = core::currentEnvironment();
    std::wstring x86 = get(current, L"ProgramFiles(x86)");
    if (x86.empty()) x86 = L"C:\\Program Files (x86)";
    const fs::path vswhere = fs::path(x86) / L"Microsoft Visual Studio\\Installer\\vswhere.exe";
    std::error_code ec;
    problem = msvcMissing();
    if (!fs::exists(vswhere, ec)) return {};
    core::ProcessOptions o;
    o.exe = vswhere;
    o.args = {L"-latest", L"-products", L"*", L"-requires", L"Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
              L"-format", L"json", L"-utf8"};
    const ToolRun found = runTool(o, canceled);
    if (!found.ok()) return {};
    fs::path vs;
    try {
        const json::Value v = json::parse(found.out);
        if (!v.array.empty()) vs = core::pathFromUtf8(v.array[0]["installationPath"].str());
    } catch (const std::exception&) {
    }
    const fs::path vcvars = vs / L"VC\\Auxiliary\\Build\\vcvars64.bat";
    if (vs.empty() || !fs::exists(vcvars, ec)) return {};

    // 利用者の PATH などに左右されないよう、空に近い環境で動かして、足された分だけを取り出す
    core::Environment clean;
    for (const wchar_t* name :
         {L"SystemRoot", L"SystemDrive", L"windir", L"ComSpec", L"PATHEXT", L"OS", L"TEMP", L"TMP", L"USERPROFILE",
          L"USERNAME", L"APPDATA", L"LOCALAPPDATA", L"ProgramData", L"ALLUSERSPROFILE", L"PUBLIC", L"ProgramFiles",
          L"ProgramFiles(x86)", L"ProgramW6432", L"CommonProgramFiles", L"CommonProgramFiles(x86)",
          L"CommonProgramW6432", L"NUMBER_OF_PROCESSORS", L"PROCESSOR_ARCHITECTURE"}) {
        if (const std::wstring value = get(current, name); !value.empty()) clean[name] = value;
    }
    std::wstring windows = get(current, L"SystemRoot");
    if (windows.empty()) windows = L"C:\\Windows";
    const std::vector<std::wstring> basePath = {windows + L"\\System32", windows, windows + L"\\System32\\Wbem",
                                                windows + L"\\System32\\WindowsPowerShell\\v1.0",
                                                vswhere.parent_path().wstring()};
    for (const auto& p : basePath) appendPath(clean, p);
    clean[L"VSCMD_SKIP_SENDTELEMETRY"] = L"1";

    core::ProcessOptions run;
    run.exe = fs::path(windows) / L"System32\\cmd.exe";
    // vcvars の表示は標準エラーへ逃がし、標準出力は set だけにする
    run.rawArgs = L"/d /s /c \"\"" + vcvars.wstring() + L"\" 1>&2 && set\"";
    run.cwd = windows;
    run.env = &clean;
    const ToolRun set = runTool(run, canceled);
    if (set.canceled) return {};

    MsvcTools t;
    std::vector<std::wstring> path;
    for (size_t from = 0; from < set.out.size();) {
        const size_t nl = set.out.find('\n', from);  // 必ず改行で終わる
        const std::wstring line = core::toWide(std::string_view(set.out).substr(from, nl - from));
        from = nl + 1;
        const size_t eq = line.find(L'=', 1);
        if (eq == std::wstring::npos) continue;
        const std::wstring name = line.substr(0, eq), value = line.substr(eq + 1);
        if (sameText(name, L"PATH")) {
            path = splitPath(value);
        } else if (!sameText(name, L"PROMPT") && !name.starts_with(L"__") && get(clean, name.c_str()) != value) {
            t.vars[name] = value;
        }
    }
    const auto isPath = [](const std::wstring& p) { return [&p](const std::wstring& x) { return sameText(x, p); }; };
    const auto first = std::find_if(path.begin(), path.end(), isPath(basePath.front()));
    const auto last = std::find_if(path.rbegin(), path.rend(), isPath(basePath.back())).base();
    if (first != path.end() && last > first) {
        t.pathFront.assign(path.begin(), first);
        t.pathBack.assign(last, path.end());
        for (const auto& p : t.pathFront) {
            if (fs::exists(fs::path(p) / L"cl.exe", ec)) {
                t.cl = fs::path(p) / L"cl.exe";
                break;
            }
        }
    }
    t.vc = vs / L"VC";
    if (!usable(t)) {
        std::string detail = lastLines(set.err, 5);
        if (detail.empty()) detail = core::trf("vcvars64.bat の後に cl.exe か Windows SDK が見つかりません: {}", core::pathUtf8(vcvars));
        problem = {core::tr("MSVC の環境を準備できません"), detail, core::tr("Visual Studio Installer で「修復」を試してください")};
        return {};
    }
    saveCache(t, vcvars);
    return t;
}

std::optional<ClangClTools> detectClangCl(const MsvcTools* msvc) {
    const auto env = core::currentEnvironment();
    std::vector<fs::path> candidates;
    if (msvc && !msvc->vc.empty()) candidates.push_back(msvc->vc / L"Tools\\Llvm\\x64\\bin\\clang-cl.exe");
    std::wstring pf = get(env, L"ProgramFiles");
    if (pf.empty()) pf = L"C:\\Program Files";
    candidates.push_back(fs::path(pf) / L"LLVM\\bin\\clang-cl.exe");
    if (const auto onPath = core::findOnPath(env, L"clang-cl.exe"); !onPath.empty()) candidates.push_back(onPath);

    std::error_code ec;
    for (const fs::path& p : candidates) {
        if (!fs::is_regular_file(p, ec)) continue;
        ClangClTools t;
        t.exe = p.lexically_normal().make_preferred();
        t.stamp = fileStamp(t.exe);
        return t;
    }
    return {};
}

std::optional<EmscriptenTools> detectEmscripten(Problem& problem) {
    const auto env = core::currentEnvironment();
    std::vector<fs::path> places;
    if (const auto p = get(env, L"EMSDK"); !p.empty()) places.emplace_back(p);
    if (const auto p = get(env, L"USERPROFILE"); !p.empty()) places.push_back(fs::path(p) / L"emsdk");
    for (const wchar_t* name : {L"emcc.exe", L"emcc.bat"}) {
        // <emsdk>/upstream/emscripten/emcc
        if (const auto p = core::findOnPath(env, name); !p.empty()) {
            places.push_back(p.parent_path().parent_path().parent_path());
        }
    }
    places.emplace_back(L"C:\\emsdk");

    std::string searched;
    std::error_code ec;
    for (const fs::path& place : places) {
        const fs::path root = place.lexically_normal().make_preferred();
        const fs::path emscripten = root / L"upstream\\emscripten";
        if (fs::exists(emscripten / L"cmake\\Modules\\Platform\\Emscripten.cmake", ec)) {
            EmscriptenTools t;
            t.root = root;
            const std::string settings = core::readFile(root / L".emscripten").value_or("");
            t.node = bundledTool(root, settings, "node", L"node.exe");
            t.python = bundledTool(root, settings, "python", L"python.exe");
            t.version = core::readFile(emscripten / L"emscripten-version.txt").value_or("");
            return t;
        }
        if (!searched.empty()) searched += '\n';
        searched += core::pathUtf8(root);
    }
    problem = {core::tr("Emscripten (EMSDK) が見つかりません"), searched,
               core::tr("https://emscripten.org の手順で emsdk を入れるか、環境変数 EMSDK に場所を設定してください")};
    return {};
}

core::Environment makeEnvironment(const BaseTools& base, const MsvcTools* msvc, const EmscriptenTools* em,
                                  const ClangClTools* clangCl) {
    auto env = core::currentEnvironment();
    if (msvc) {
        for (const auto& [name, value] : msvc->vars) env[name] = value;
        for (auto it = msvc->pathFront.rbegin(); it != msvc->pathFront.rend(); ++it) core::prependPath(env, *it);
        for (const auto& p : msvc->pathBack) appendPath(env, p);
    }
    if (clangCl && !clangCl->exe.empty()) core::prependPath(env, clangCl->exe.parent_path());
    if (em) {
        const auto slashes = [](const fs::path& p) { return p.generic_wstring(); };
        env[L"EMSDK"] = slashes(em->root);
        if (!em->node.empty()) {
            env[L"EMSDK_NODE"] = slashes(em->node);
            appendPath(env, em->node.parent_path());  // 利用者の node を優先する
        }
        if (!em->python.empty()) env[L"EMSDK_PYTHON"] = slashes(em->python);
        core::prependPath(env, em->root / L"upstream\\emscripten");
    }
    if (!base.cmake.empty()) core::prependPath(env, base.cmake.parent_path());
    if (!base.ninja.empty()) core::prependPath(env, base.ninja.parent_path());
    if (!base.clangdDir.empty()) appendPath(env, base.clangdDir);
    return env;
}

}  // namespace project::detail
