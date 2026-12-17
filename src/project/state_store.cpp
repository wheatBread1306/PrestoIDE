// dataDir()/state/ に残すもの: 構成の結果の覚え書き、選んだ構成、残っている警告
#include <algorithm>

#include "core/files.h"
#include "core/json.h"
#include "core/text.h"
#include "project/internal.h"

namespace project::detail {

namespace {

fs::path stateFile(const std::wstring& name) {
    const fs::path dir = core::dataDir() / L"state";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir / (name + L".json");
}

// 壊れていれば Null (無いのと同じに扱う)
json::Value readJson(const fs::path& p) {
    try {
        if (const auto text = core::readFile(p)) return json::parse(*text);
    } catch (const std::exception&) {
    }
    return {};
}

}  // namespace

std::wstring hash8(const fs::path& p) {
    uint32_t h = 2166136261u;
    for (const wchar_t c : core::pathKey(p)) h = (h ^ static_cast<uint32_t>(c)) * 16777619u;
    wchar_t text[16];
    swprintf_s(text, L"%08x", h);
    return text;
}

std::wstring nameWithHash(const fs::path& p) {
    std::wstring name = p.filename().wstring();
    if (name.empty()) name = L"root";  // ドライブの直下
    return name + L"-" + hash8(p);
}

fs::path autoBuildDir(const fs::path& root, const std::string& id) {
    return root / (std::wstring(core::kBuildDirPrefix) + core::pathFromUtf8(id).wstring());
}

std::string fileStamp(const fs::path& p) {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) return {};
    const auto join = [](DWORD high, DWORD low) { return (static_cast<uint64_t>(high) << 32) | low; };
    return std::to_string(join(d.ftLastWriteTime.dwHighDateTime, d.ftLastWriteTime.dwLowDateTime)) + ":" +
           std::to_string(join(d.nFileSizeHigh, d.nFileSizeLow));
}

std::optional<SavedConfigure> loadConfigure(const fs::path& buildDir) {
    const json::Value v = readJson(stateFile(L"configure-" + hash8(buildDir)));
    if (!v.isObject() || v["dir"].str() != core::pathUtf8(buildDir)) return {};
    SavedConfigure s;
    for (const auto& a : v["args"].array) s.args.push_back(a.str());
    s.tool = v["tool"].str();
    s.clean = v["clean"].truthy();
    for (const auto& m : v["inputs"].object) s.inputs[m.key] = m.value.str();
    return s;
}

void saveConfigure(const fs::path& buildDir, const SavedConfigure& s) {
    auto v = json::Value::makeObject();
    auto args = json::Value::makeArray();
    for (const auto& a : s.args) args.push(a);
    auto inputs = json::Value::makeObject();
    for (const auto& [path, stamp] : s.inputs) inputs.object.push_back({path, stamp});
    v.set("dir", core::pathUtf8(buildDir));
    v.set("args", std::move(args)).set("tool", s.tool).set("clean", s.clean).set("inputs", std::move(inputs));
    core::writeFileAtomic(stateFile(L"configure-" + hash8(buildDir)), json::dump(v));
}

void removeConfigureState(const fs::path& buildDir) {
    std::error_code ec;
    fs::remove(core::dataDir() / L"state" / (L"configure-" + hash8(buildDir) + L".json"), ec);
}

std::string loadActiveConfig(const fs::path& project) {
    return readJson(stateFile(L"project-" + hash8(project)))["config"].str();
}

void saveActiveConfig(const fs::path& project, const std::string& id) {
    auto v = json::Value::makeObject();
    v.set("path", core::pathUtf8(project)).set("config", id);
    core::writeFileAtomic(stateFile(L"project-" + hash8(project)), json::dump(v));
}

DiagnosticStore loadDiagnostics(const fs::path& buildDir) {
    DiagnosticStore all;
    const json::Value v = readJson(stateFile(L"diagnostics-" + hash8(buildDir)));
    if (v["dir"].str() != core::pathUtf8(buildDir)) return all;
    for (const auto& m : v["items"].object) {
        auto& list = all[m.key];
        for (const auto& d : m.value.array) {
            Diagnostic x;
            x.file = core::pathFromUtf8(d["file"].str());
            x.line = d["line"].integer();
            x.col = d["col"].integer();
            x.severity = d["note"].truthy() ? Severity::Note : Severity::Warning;
            x.code = d["code"].str();
            x.message = d["message"].str();
            list.push_back(std::move(x));
        }
    }
    return all;
}

void saveDiagnostics(const fs::path& buildDir, const DiagnosticStore& all) {
    auto items = json::Value::makeObject();
    for (const auto& [key, list] : all) {
        auto array = json::Value::makeArray();
        for (const auto& d : list) {
            if (d.severity == Severity::Error) continue;
            auto x = json::Value::makeObject();
            x.set("file", core::pathUtf8(d.file)).set("line", d.line).set("col", d.col);
            x.set("note", d.severity == Severity::Note).set("code", d.code).set("message", d.message);
            array.push(std::move(x));
        }
        if (!array.array.empty()) items.object.push_back({key, std::move(array)});
    }
    auto v = json::Value::makeObject();
    v.set("dir", core::pathUtf8(buildDir)).set("items", std::move(items));
    core::writeFileAtomic(stateFile(L"diagnostics-" + hash8(buildDir)), json::dump(v));
}

void removeDiagnosticsState(const fs::path& buildDir) {
    std::error_code ec;
    fs::remove(core::dataDir() / L"state" / (L"diagnostics-" + hash8(buildDir) + L".json"), ec);
}

void pruneDiagnostics(const fs::path& buildDir, DiagnosticStore& all) {
    if (all.empty()) return;
    auto ninja = core::readFile(buildDir / L"build.ninja");
    if (!ninja) return;
    std::replace(ninja->begin(), ninja->end(), '\\', '/');  // 区切りはどちらもありうる
    std::erase_if(all, [&](const auto& item) {
        // "Building CXX object CMakeFiles\a.dir\a.cpp.obj" の最後の語。空白を含むパスは見分けられないので残す
        constexpr std::string_view mark = " object ";
        const size_t at = item.first.find(mark);
        if (!item.first.starts_with("Building ") || at == std::string::npos) return false;
        std::string object = item.first.substr(at + mark.size());
        if (object.empty() || object.find_first_of(" $:") != std::string::npos) return false;
        std::replace(object.begin(), object.end(), '\\', '/');
        return ninja->find("build " + object) == std::string::npos;
    });
}

}  // namespace project::detail
