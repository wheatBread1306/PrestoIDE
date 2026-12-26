// csharp プラグインの実行の対象を返す。標準入力から JSON-RPC の要求 (presto/listTargets) を 1 つ読み、答えを書いて終わる。
// 返すもの: dotnet build、dotnet run、デバッグ (netcoredbg の launch の引数)。引数 1 は対象のフォルダー ({folder})
#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include "../runtime-launcher/targets.h"

namespace fs = std::filesystem;

namespace {

// MSBuild の診断の行: path(line,col): error CS1002: message [project.csproj]
constexpr const char* kProblems =
    R"([{"regex":"^(.+?)\\((\\d+),(\\d+)\\): (error|warning) (\\w+: .*?)(?: \\[.*\\])?$","file":1,"line":2,"col":3,"severity":4,"message":5}])";

using targets::array;
using targets::quote;
using targets::str;

std::vector<fs::path> filesWithExtension(const fs::path& folder, const std::wstring& ext) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(folder, ec)) {
        if (ec) break;
        if (e.is_regular_file(ec) && e.path().extension() == ext) out.push_back(e.path());
    }
    std::ranges::sort(out);
    return out;
}

// folder/bin 以下で一番新しい <プロジェクト名>.dll。なければ空
fs::path newestDll(const fs::path& folder, const fs::path& project) {
    const fs::path name = project.stem().wstring() + L".dll";
    fs::path best;
    fs::file_time_type bestTime{};
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder / L"bin", fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (it->path().filename() != name || !it->is_regular_file(ec)) continue;
        const auto t = it->last_write_time(ec);
        if (best.empty() || t > bestTime) best = it->path(), bestTime = t;
    }
    return best;
}

std::string list(const fs::path& folder) {
    auto projects = filesWithExtension(folder, L".sln");
    for (auto ext : {L".slnx", L".csproj"}) {
        auto more = filesWithExtension(folder, ext);
        projects.insert(projects.end(), more.begin(), more.end());
    }
    if (projects.empty()) return "[]";

    const std::string launch = "{plugin}/bin/csharp-launch.exe";
    const std::string cwd = quote(str(folder));
    std::string out = "[{\"name\":\"dotnet build\",\"kind\":\"build\",\"command\":" +
                      array({launch, "build", str(projects[0]), "-nologo", "-clp:NoSummary"}) + ",\"cwd\":" + cwd +
                      ",\"problems\":" + kProblems + "}";

    const auto csproj = filesWithExtension(folder, L".csproj");
    if (!csproj.empty()) {
        out += ",{\"name\":\"dotnet run\",\"kind\":\"run\",\"command\":" + array({launch, "run", "--project", str(csproj[0])}) +
               ",\"cwd\":" + cwd + ",\"problems\":" + kProblems;
        if (const fs::path dll = newestDll(folder, csproj[0]); !dll.empty())
            out += ",\"debug\":{\"type\":\"coreclr\",\"request\":\"launch\",\"program\":" + quote(str(dll)) + ",\"cwd\":" + cwd +
                   ",\"console\":\"internalConsole\"}";
        out += "}";
    }
    return out + "]";
}

}  // namespace

int wmain(int argc, wchar_t** argv) { return targets::serve(argc, argv, list); }
