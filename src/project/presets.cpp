// CMakePresets.json の読み取り。条件 (condition) の評価はせず、使えるものの一覧は cmake --list-presets に任せる
#include <algorithm>

#include "core/files.h"
#include "core/json.h"
#include "core/text.h"
#include "project/internal.h"

namespace project::detail {

namespace {

void replaceAll(std::string& s, std::string_view from, std::string_view to) {
    for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
}

// CMake の ${sourceDir} などは / 区切り
std::string generic(const fs::path& p) {
    std::string s = core::pathUtf8(p);
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

bool isEmscriptenFile(const std::string& toolchain) {
    return core::pathKey(core::pathFromUtf8(toolchain).filename()) == core::pathKey(L"Emscripten.cmake");
}

std::string cacheText(const json::Value& v) {
    if (v.isObject()) return cacheText(v["value"]);
    if (v.isBool()) return v.truthy() ? "TRUE" : "FALSE";
    return v.str();
}

constexpr int kMaxDepth = 32;  // 循環の歯止め

}  // namespace

Presets Presets::load(const fs::path& root) {
    Presets p;
    p.root_ = root;
    std::error_code ec;
    for (const wchar_t* name : {L"CMakePresets.json", L"CMakeUserPresets.json"}) {
        const fs::path file = root / name;
        p.files_.push_back(file);  // 後から作られたことにも気付けるよう、無くても覚える
        if (!fs::exists(file, ec)) continue;
        p.present_ = true;
        p.loadFile(file, 0);
    }
    return p;
}

void Presets::loadFile(const fs::path& file, int depth) {
    if (depth > kMaxDepth) return;
    if (std::none_of(files_.begin(), files_.end(), [&](const fs::path& f) { return core::samePath(f, file); })) {
        files_.push_back(file);
    }
    json::Value v;
    try {
        auto text = core::readFile(file);
        if (!text) return;
        if (text->starts_with("\xEF\xBB\xBF")) text->erase(0, 3);
        v = json::parse(*text);
    } catch (const std::exception&) {
        return;  // 読めないことは cmake --list-presets が詳しく教えてくれる
    }
    const std::string dir = generic(file.parent_path());
    for (const auto& i : v["include"].array) {
        std::string name = i.str();
        replaceAll(name, "${fileDir}", dir);
        name = expand(name, {}, core::currentEnvironment(), 0);
        loadFile((file.parent_path() / core::pathFromUtf8(name)).lexically_normal(), depth + 1);
    }
    for (const auto& c : v["configurePresets"].array) {
        Preset p;
        const auto text = [&](const char* key) -> std::optional<std::string> {
            const auto* x = c.find(key);
            if (!x || !x->isString()) return {};
            std::string s = x->string;
            replaceAll(s, "${fileDir}", dir);  // 書かれたファイルの場所なので、継承の前に決める
            return s;
        };
        p.name = c["name"].str();
        p.display = c["displayName"].str();
        p.hidden = c["hidden"].truthy();
        if (c["inherits"].isString()) p.inherits.push_back(c["inherits"].str());
        for (const auto& i : c["inherits"].array) p.inherits.push_back(i.str());
        p.generator = text("generator");
        p.binaryDir = text("binaryDir");
        p.toolchainFile = text("toolchainFile");
        const auto read = [&](const char* key, std::map<std::string, std::string>& to) {
            for (const auto& m : c[key].object) {
                if (m.value.isNull()) continue;
                std::string s = cacheText(m.value);
                replaceAll(s, "${fileDir}", dir);
                to[m.key] = std::move(s);
            }
        };
        read("cacheVariables", p.cache);
        read("environment", p.env);
        if (!p.name.empty()) all_[p.name] = std::move(p);
    }
}

Presets::Preset Presets::resolve(const std::string& name, int depth) const {
    const auto it = all_.find(name);
    if (it == all_.end() || depth > kMaxDepth) return {};
    Preset p = it->second;
    for (const auto& parentName : p.inherits) {  // 先に書いた方が優先
        const Preset parent = resolve(parentName, depth + 1);
        if (!p.generator) p.generator = parent.generator;
        if (!p.binaryDir) p.binaryDir = parent.binaryDir;
        if (!p.toolchainFile) p.toolchainFile = parent.toolchainFile;
        p.cache.insert(parent.cache.begin(), parent.cache.end());
        p.env.insert(parent.env.begin(), parent.env.end());
    }
    return p;
}

std::string Presets::expand(const std::string& text, const Preset& p, const core::Environment& env, int depth) const {
    if (depth > kMaxDepth) return {};
    std::string out;
    for (size_t i = 0; i < text.size();) {
        const size_t open = text[i] == '$' ? text.find('{', i) : std::string::npos;
        const size_t close = open == std::string::npos ? open : text.find('}', open);
        if (close == std::string::npos) {
            out += text[i++];
            continue;
        }
        const std::string kind = text.substr(i + 1, open - i - 1);
        const std::string name = text.substr(open + 1, close - open - 1);
        std::optional<std::string> value;
        if (kind == "env" || kind == "penv") {
            const auto own = p.env.find(name);
            if (kind == "env" && own != p.env.end()) {
                value = expand(own->second, p, env, depth + 1);
            } else {
                const auto it = env.find(core::toWide(name));
                value = it == env.end() ? std::string() : core::toUtf8(it->second);
            }
        } else if (kind.empty()) {
            if (name == "sourceDir") value = generic(root_);
            else if (name == "sourceParentDir") value = generic(root_.parent_path());
            else if (name == "sourceDirName") value = generic(root_.filename());
            else if (name == "presetName") value = p.name;
            else if (name == "generator") value = p.generator.value_or("");
            else if (name == "hostSystemName") value = "Windows";
            else if (name == "dollar") value = "$";
            else if (name == "pathListSep") value = ";";
        }
        if (!value) {  // 知らない書き方はそのまま残す
            out += text[i++];
            continue;
        }
        out += *value;
        i = close + 1;
    }
    return out;
}

ConfigInfo Presets::describe(const std::string& name, const core::Environment& env) const {
    const Preset p = resolve(name, 0);
    ConfigInfo info;
    info.presetName = name;
    info.config.id = name;
    info.config.name = p.display.empty() ? name : p.display;
    info.config.fromPreset = true;
    const auto cached = [&](const char* key) {
        const auto it = p.cache.find(key);
        return it == p.cache.end() ? std::string() : expand(it->second, p, env, 0);
    };
    const std::string type = cached("CMAKE_BUILD_TYPE");
    info.config.release = type == "Release" || type == "RelWithDebInfo" || type == "MinSizeRel";
    info.relWithDebInfo = type == "RelWithDebInfo";
    if (isEmscriptenFile(expand(p.toolchainFile.value_or(""), p, env, 0)) ||
        isEmscriptenFile(cached("CMAKE_TOOLCHAIN_FILE")) || isEmscriptenFile(cached("VCPKG_CHAINLOAD_TOOLCHAIN_FILE"))) {
        info.config.toolchain = Toolchain::Emscripten;
    }
    info.forceNinja = p.generator != "Ninja";
    const std::string dir = expand(p.binaryDir.value_or(""), p, env, 0);
    if (info.forceNinja || dir.empty()) {
        info.autoDir = true;
        info.config.buildDir = autoBuildDir(root_, name);
    } else {
        info.config.buildDir = (root_ / core::pathFromUtf8(dir)).lexically_normal().make_preferred();
        if (!info.config.buildDir.has_filename()) info.config.buildDir = info.config.buildDir.parent_path();
    }
    return info;
}

bool Presets::needsEmscripten(const core::Environment& env) const {
    return std::any_of(all_.begin(), all_.end(), [&](const auto& item) {
        return !item.second.hidden && describe(item.first, env).config.toolchain == Toolchain::Emscripten;
    });
}

std::vector<std::string> parsePresetList(std::string_view output) {
    std::vector<std::string> names;
    for (size_t from = 0; from < output.size();) {
        size_t nl = output.find('\n', from);
        if (nl == std::string_view::npos) nl = output.size();
        std::string_view line = output.substr(from, nl - from);
        from = nl + 1;
        while (line.starts_with(' ')) line.remove_prefix(1);
        if (!line.starts_with('"')) continue;
        const size_t end = line.find('"', 1);
        if (end != std::string_view::npos) names.emplace_back(line.substr(1, end - 1));
    }
    return names;
}

}  // namespace project::detail
