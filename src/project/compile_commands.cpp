// compile_commands.json から 1 件を探し、引数に分解する
#include <windows.h>

#include <shellapi.h>

#include <algorithm>
#include <array>
#include <exception>
#include <string_view>

#include "core/files.h"
#include "core/json.h"
#include "core/text.h"
#include "project/project.h"

namespace fs = std::filesystem;

namespace project {
namespace {

using Args = std::vector<std::wstring>;

Args splitCommandLine(const std::wstring& commandLine) {
    Args args;
    // 空文字列を渡すと自分の exe のパスが返ってくる
    if (commandLine.find_first_not_of(L" \t") == std::wstring::npos) return args;
    int count = 0;
    wchar_t** list = CommandLineToArgvW(commandLine.c_str(), &count);
    if (!list) return args;
    args.assign(list, list + count);
    LocalFree(list);
    return args;
}

std::wstring decodeResponseFile(std::string_view bytes) {
    if (bytes.starts_with("\xFF\xFE")) {  // MSVC 系の道具は UTF-16 でも書く
        bytes.remove_prefix(2);
        std::wstring w(bytes.size() / 2, L'\0');
        std::copy_n(bytes.data(), w.size() * 2, reinterpret_cast<char*>(w.data()));
        return w;
    }
    if (bytes.starts_with("\xEF\xBB\xBF")) bytes.remove_prefix(3);
    return core::toWide(core::ensureUtf8(bytes));
}

void appendExpanded(Args& out, const Args& in, size_t first, const fs::path& directory, int depth) {
    for (size_t i = first; i < in.size(); ++i) {
        const std::wstring& arg = in[i];
        if (depth < 8 && arg.size() > 1 && arg[0] == L'@') {
            if (const auto bytes = core::readFile(directory / arg.substr(1))) {
                std::wstring text = decodeResponseFile(*bytes);
                std::replace_if(text.begin(), text.end(), [](wchar_t c) { return c == L'\r' || c == L'\n'; }, L' ');
                // 先頭の要素だけは分解の規則が違うので、仮の名前を置いて飛ばす
                appendExpanded(out, splitCommandLine(L"x " + text), 1, directory, depth + 1);
                continue;
            }
        }
        out.push_back(arg);
    }
}

// pathKey の結果を扱う小物。区切りはどちらでもよい
constexpr std::wstring_view kSeparators = L"\\/";

std::wstring_view folderOf(std::wstring_view key) {
    const size_t p = key.find_last_of(kSeparators);
    return p == std::wstring_view::npos ? std::wstring_view{} : key.substr(0, p);
}

std::wstring_view nameOf(std::wstring_view key) {
    const size_t p = key.find_last_of(kSeparators);
    return p == std::wstring_view::npos ? key : key.substr(p + 1);
}

std::wstring_view stemOf(std::wstring_view key) {
    const std::wstring_view name = nameOf(key);
    const size_t dot = name.rfind(L'.');
    return dot == std::wstring_view::npos || dot == 0 ? name : name.substr(0, dot);
}

// 2 つのフォルダの間を移動するのに何階層たどるか
size_t folderDistance(std::wstring_view a, std::wstring_view b) {
    const auto next = [](std::wstring_view& s) {
        const size_t p = s.find_first_of(kSeparators);
        const std::wstring_view part = s.substr(0, p);
        s.remove_prefix(p == std::wstring_view::npos ? s.size() : p + 1);
        return part;
    };
    size_t distance = 0;
    bool common = true;
    while (!a.empty() || !b.empty()) {
        const bool hasA = !a.empty(), hasB = !b.empty();
        const std::wstring_view x = next(a), y = next(b);
        if (common && hasA && hasB && x == y) continue;
        common = false;
        distance += static_cast<size_t>(hasA) + static_cast<size_t>(hasB);
    }
    return distance;
}

// ヘッダの代わりに借りてよい項目か。.rc や、CMake が作るプリコンパイル済みヘッダ用のものは引数が違う
bool canBorrow(std::wstring_view key) {
    const std::wstring_view name = nameOf(key);
    const size_t dot = name.rfind(L'.');
    if (dot == std::wstring_view::npos) return false;
    if (core::samePath(name.substr(0, dot), L"cmake_pch")) return false;
    static constexpr std::array kExtensions{L"c", L"cc", L"cpp", L"cxx", L"c++", L"cppm", L"ixx"};
    const fs::path ext(name.substr(dot + 1));
    return std::any_of(kExtensions.begin(), kExtensions.end(), [&](const wchar_t* e) { return core::samePath(ext, e); });
}

fs::path tidy(const fs::path& p) { return p.lexically_normal().make_preferred(); }

std::optional<CompileCommand> find(const fs::path& compileCommandsDir, const fs::path& source) {
    const auto bytes = core::readFile(compileCommandsDir / L"compile_commands.json");
    if (!bytes) return std::nullopt;
    const json::Value root = json::parse(*bytes);

    const std::wstring wanted = core::pathKey(source);
    const std::wstring_view wantedStem = stemOf(wanted), wantedFolder = folderOf(wanted);
    const json::Value* exact = nullptr;
    const json::Value* sameStem = nullptr;
    const json::Value* sameFolder = nullptr;
    size_t best = 0;
    for (const auto& entry : root.array) {
        const std::string file = entry["file"].str();
        if (file.empty()) continue;
        const std::wstring key = core::pathKey(core::pathFromUtf8(entry["directory"].str()) / core::pathFromUtf8(file));
        if (key == wanted) {
            exact = &entry;
            break;
        }
        if (!canBorrow(key)) continue;
        if (stemOf(key) == wantedStem) {
            const size_t distance = folderDistance(folderOf(key), wantedFolder);
            if (!sameStem || distance < best) {
                sameStem = &entry;
                best = distance;
            }
        }
        if (!sameFolder && folderOf(key) == wantedFolder) sameFolder = &entry;
    }
    const json::Value* entry = exact ? exact : sameStem ? sameStem : sameFolder;
    if (!entry) return std::nullopt;

    CompileCommand result;
    result.directory = tidy(core::pathFromUtf8((*entry)["directory"].str()));
    result.file = tidy(result.directory / core::pathFromUtf8((*entry)["file"].str()));
    Args args;
    if (const json::Value& list = (*entry)["arguments"]; list.isArray()) {
        for (const auto& a : list.array) args.push_back(core::toWide(a.str()));
    } else {
        args = splitCommandLine(core::toWide((*entry)["command"].str()));
    }
    if (args.empty()) return std::nullopt;
    result.args.push_back(args[0]);
    appendExpanded(result.args, args, 1, result.directory, 0);
    return result;
}

}  // namespace

std::optional<CompileCommand> findCompileCommand(const fs::path& compileCommandsDir, const fs::path& source) {
    try {
        return find(compileCommandsDir, source);
    } catch (const std::exception&) {
        return std::nullopt;  // 書きかけや壊れた json。次に構成が終われば読める
    }
}

}  // namespace project
