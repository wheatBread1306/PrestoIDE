// CMake File API の読み取り
#include <algorithm>

#include "core/files.h"
#include "core/i18n.h"
#include "core/json.h"
#include "core/text.h"
#include "project/internal.h"

namespace project::detail {

namespace {

constexpr std::string_view kQuery =
    R"({"requests":[{"kind":"codemodel","version":2},{"kind":"cmakeFiles","version":1}]})";

fs::path replyDir(const fs::path& buildDir) { return buildDir / L".cmake/api/v1/reply"; }

json::Value readJson(const fs::path& p) {
    const auto text = core::readFile(p);
    if (!text) throw std::runtime_error(core::trf("読めません: {}", core::pathUtf8(p)));
    return json::parse(*text);
}

bool isInside(const fs::path& p, const fs::path& dir) {
    std::wstring d = core::pathKey(dir);
    if (!d.ends_with(L'\\')) d += L'\\';
    return core::pathKey(p).starts_with(d);
}

// CMakeLists に書かれたものか (include(CTest) などが作るものを除く)
bool writtenInProject(const json::Value& t, const fs::path& source, const fs::path& buildDir) {
    if (t["isGeneratorProvided"].truthy() || !t["backtrace"].isNumber()) return false;
    const auto& graph = t["backtraceGraph"];
    const auto node = static_cast<size_t>(t["backtrace"].integer());
    if (node >= graph["nodes"].array.size()) return false;
    const auto file = static_cast<size_t>(graph["nodes"].array[node]["file"].integer(-1));
    if (file >= graph["files"].array.size()) return false;
    const fs::path p = core::pathFromUtf8(graph["files"].array[file].str());
    return p.is_relative() && !isInside(source / p, buildDir);
}

}  // namespace

bool writeQuery(const fs::path& buildDir) {
    const fs::path dir = buildDir / L".cmake/api/v1/query/client-cpp-editor";
    std::error_code ec;
    fs::create_directories(dir, ec);
    const fs::path file = dir / L"query.json";
    if (core::readFile(file) == kQuery) return true;
    return core::writeFileAtomic(file, kQuery);
}

std::string latestIndex(const fs::path& buildDir) {
    std::string best;
    std::error_code ec;
    for (fs::directory_iterator it(replyDir(buildDir), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = core::toUtf8(it->path().filename().native());
        if (name.starts_with("index-") && name.ends_with(".json")) best = std::max(best, name);
    }
    return best;
}

std::optional<Reply> loadReply(const fs::path& buildDir) try {
    Reply r;
    r.index = latestIndex(buildDir);
    if (r.index.empty()) return {};
    const fs::path dir = replyDir(buildDir);
    const json::Value index = readJson(dir / core::pathFromUtf8(r.index));
    json::Value model, files;
    for (const auto& x : index["reply"]["client-cpp-editor"]["query.json"]["responses"].array) {
        if (!x["jsonFile"].isString()) continue;
        if (x["kind"].str() == "codemodel") model = readJson(dir / core::pathFromUtf8(x["jsonFile"].str()));
        if (x["kind"].str() == "cmakeFiles") files = readJson(dir / core::pathFromUtf8(x["jsonFile"].str()));
    }
    if (!model.isObject() || !files.isObject() || model["configurations"].array.empty()) return {};
    const fs::path source = core::pathFromUtf8(model["paths"]["source"].str());

    const auto& listed = model["configurations"].array[0]["targets"].array;
    std::map<std::string, std::string> names;  // id → 名前
    for (const auto& t : listed) names[t["id"].str()] = t["name"].str();
    for (const auto& t : listed) {
        const json::Value v = readJson(dir / core::pathFromUtf8(t["jsonFile"].str()));
        TargetInfo info;
        info.target.name = v["name"].str();
        info.target.type = v["type"].str();
        const bool utility = info.target.type == "UTILITY";
        if (utility && !writtenInProject(v, source, buildDir)) continue;
        info.target.runnable = utility || info.target.type == "EXECUTABLE";
        const auto& artifacts = v["artifacts"].array;
        const json::Value* chosen = artifacts.empty() ? nullptr : &artifacts.front();
        for (const auto& a : artifacts) {
            if (core::pathFromUtf8(a["path"].str()).filename() == core::pathFromUtf8(v["nameOnDisk"].str())) {
                chosen = &a;
                break;
            }
        }
        if (chosen) {
            // 絶対パスなら / は右側をそのまま採る
            info.target.artifact =
                (buildDir / core::pathFromUtf8((*chosen)["path"].str())).lexically_normal().make_preferred();
        }
        for (const auto& d : v["dependencies"].array) {
            if (const auto it = names.find(d["id"].str()); it != names.end()) info.dependencies.push_back(it->second);
        }
        for (const auto& l : v["launchers"].array) {
            if (l["type"].str() != "emulator") continue;
            info.launcher = core::pathFromUtf8(l["command"].str());
            for (const auto& a : l["arguments"].array) info.launcherArgs.push_back(core::toWide(a.str()));
            break;
        }
        r.targets.push_back(std::move(info));
    }
    for (const auto& i : files["inputs"].array) {
        if (i["isCMake"].truthy() || i["isGenerated"].truthy()) continue;
        const fs::path p = (source / core::pathFromUtf8(i["path"].str())).lexically_normal().make_preferred();
        if (!isInside(p, buildDir)) r.inputs.push_back(p);
    }
    return r;
} catch (const std::exception&) {
    return {};  // 読めない結果は、無いのと同じ (構成し直す)
}

}  // namespace project::detail
