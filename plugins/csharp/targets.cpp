// csharp プラグインの実行の対象を返す。標準入力から JSON-RPC の要求 (presto/listTargets) を 1 つ読み、答えを書いて終わる。
// 返すもの: dotnet build、dotnet run、デバッグ (netcoredbg の launch の引数)。引数 1 は対象のフォルダー ({folder})
#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

// MSBuild の診断の行: path(line,col): error CS1002: message [project.csproj]
constexpr const char* kProblems =
    R"([{"regex":"^(.+?)\\((\\d+),(\\d+)\\): (error|warning) (\\w+: .*?)(?: \\[.*\\])?$","file":1,"line":2,"col":3,"severity":4,"message":5}])";

std::string quote(const std::string& s) {
    std::string out = "\"";
    for (const unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out + "\"";
}

std::string str(const fs::path& p) {
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

std::string array(const std::vector<std::string>& items) {
    std::string out = "[";
    for (size_t i = 0; i < items.size(); ++i) out += (i ? "," : "") + quote(items[i]);
    return out + "]";
}

// 要求の id (数値) を取り出す。なければ "0"
std::string requestId(const std::string& body) {
    const size_t k = body.find("\"id\"");
    if (k == std::string::npos) return "0";
    size_t i = body.find(':', k);
    if (i == std::string::npos) return "0";
    ++i;
    while (i < body.size() && body[i] == ' ') ++i;
    size_t j = i;
    while (j < body.size() && body[j] >= '0' && body[j] <= '9') ++j;
    return j > i ? body.substr(i, j - i) : "0";
}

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

std::string targets(const fs::path& folder) {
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

int wmain(int argc, wchar_t** argv) {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    const std::string input((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
    const size_t head = input.find("\r\n\r\n");
    if (head == std::string::npos) return 0;
    const std::string body = input.substr(head + 4);
    if (body.find("presto/listTargets") == std::string::npos) return 0;

    const fs::path folder = argc > 1 ? fs::path(argv[1]) : fs::current_path();
    const std::string reply = "{\"jsonrpc\":\"2.0\",\"id\":" + requestId(body) + ",\"result\":" + targets(folder) + "}";
    std::printf("Content-Length: %zu\r\n\r\n%s", reply.size(), reply.c_str());
    std::fflush(stdout);
    return 0;
}
