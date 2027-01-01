// java プラグインの橋渡し (java-bridge.exe)。JDT.LS と、その中で動くデバッガー (java-debug) を、IDE の LSP と DAP につなぐ。
//   java-bridge ls <フォルダー>           JDT.LS を起動して標準入出力を中継する。最初の initialize に java-debug の jar を足す
//   java-bridge dap <ポート> <フォルダー>  IDE の接続を待ち、java-debug に中継する。launch に main クラスとクラスパスを足す
// java-debug は JDT.LS の中でしか動かない。dap 側は名前付きパイプで、同じ IDE が起動した ls 側に頼む
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

#include "dir_watcher.h"
#include "java_find.h"
#include "presto_lsp.h"
#include "presto_plugin.h"
#include "presto_process.h"

namespace {

namespace fs = std::filesystem;
using presto::Json;
using namespace std::chrono_literals;

constexpr int kServerJava = 21;  // 同梱の JDT.LS が動く最低の版

Json object() { return Json::makeObject(); }

Json parse(std::string_view text) {
    Json out;
    if (!presto::parseJson(text, out)) throw std::runtime_error("JSON が壊れています");
    return out;
}

// %LOCALAPPDATA%\wheatBread1306\PrestoIDE (環境変数 CPP_EDITOR_DATA があればそちら。テスト用)
fs::path dataDir() {
    fs::path dir;
    std::error_code ec;
    if (const std::wstring set = java::env(L"CPP_EDITOR_DATA"); !set.empty()) dir = fs::absolute(set, ec);
    if (dir.empty()) {
        PWSTR local = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) dir = fs::path(local) / L"wheatBread1306" / L"PrestoIDE";
        CoTaskMemFree(local);
    }
    if (dir.empty()) dir = fs::temp_directory_path(ec) / L"PrestoIDE";
    return dir;
}

void say(const std::string& text) {
    std::fwrite((text + "\n").data(), 1, text.size() + 1, stderr);
    std::fflush(stderr);
}

fs::path pluginFolder() { return presto::exeFolder().parent_path(); }

DWORD parentPid() {
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    DWORD parent = 0;
    for (BOOL more = Process32FirstW(snap, &e); more; more = Process32NextW(snap, &e))
        if (e.th32ProcessID == GetCurrentProcessId()) parent = e.th32ParentProcessID;
    CloseHandle(snap);
    return parent;
}

// フォルダーごとの名前。FNV-1a (同じフォルダーなら毎回同じ)
std::wstring folderKey(const fs::path& folder) {
    uint64_t h = 14695981039346656037ull;
    for (const wchar_t c : presto::pathKey(folder)) h = (h ^ static_cast<uint64_t>(c)) * 1099511628211ull;
    return std::format(L"{:016x}", h);
}
std::wstring pipeName(const fs::path& folder) { return std::format(L"\\\\.\\pipe\\presto-java-{}-{}", parentPid(), folderKey(folder)); }

// ---- ls ----

class Server {
public:
    explicit Server(fs::path folder) : folder_(std::move(folder)) {}

    int run() {
        const java::Jdk jdk = java::find(kServerJava);
        if (jdk.home.empty()) {
            say(std::format("JDK {} 以上が見つかりません。https://adoptium.net/ などから入れてください", kServerJava));
            return 9009;
        }
        std::string error;
        const auto options = prepare(jdk, error);
        if (!options) return say(error), 1;
        process_ = presto::Process::start(
            *options, [this](std::string_view b) { fromServer(b); }, [](std::string_view b) { std::fwrite(b.data(), 1, b.size(), stderr); },
            [](int code) { ExitProcess(static_cast<UINT>(code)); }, &error);
        if (!process_) return say("JDT.LS を起動できません: " + error), 1;
        std::thread([this] { servePipe(); }).detach();

        // 監視はこのプロセスが終わるまで続けるので、通知は監視のスレッドで直接扱ってよい
        const java::DirWatcher watcher(folder_, [this](std::vector<fs::path> paths) { filesChanged(paths); });

        presto::FrameDecoder decoder;
        char buf[65536];
        for (int n; (n = _read(_fileno(stdin), buf, sizeof buf)) > 0;)
            for (auto& body : decoder.feed({buf, static_cast<size_t>(n)})) process_->write(presto::encodeFrame(initialized_ ? body : withDebugger(body)));
        process_->closeStdin();
        Sleep(5000);  // 終われば onExit がこのプロセスごと終える
        ExitProcess(0);
    }

private:
    std::optional<presto::ProcessOptions> prepare(const java::Jdk& jdk, std::string& error) {
        const fs::path home = pluginFolder() / L"jdtls";
        fs::path launcher;
        std::error_code ec;
        for (fs::directory_iterator it(home / L"plugins", ec), end; !ec && it != end; it.increment(ec))
            if (it->path().filename().wstring().starts_with(L"org.eclipse.equinox.launcher_")) launcher = it->path();
        if (launcher.empty()) return error = "JDT.LS が見つかりません: " + presto::pathUtf8(home), std::nullopt;

        // 作業領域は 1 つの JDT.LS しか使えない。同じフォルダーを 2 つのウィンドウで開いたら、別の番号のものを使う
        const fs::path base = dataDir() / L"java";
        fs::path data;
        for (int slot = 0; slot < 16 && data.empty(); ++slot) {
            const std::wstring name = folderKey(folder_) + (slot ? L"-" + std::to_wstring(slot) : L"");
            const HANDLE m = CreateMutexW(nullptr, TRUE, (L"Local\\presto-java-" + name).c_str());
            if (m && GetLastError() != ERROR_ALREADY_EXISTS) data = base / name;  // m はこのプロセスが終わるまで持つ
            else if (m) CloseHandle(m);
        }
        if (data.empty()) return error = "このフォルダーを開いているウィンドウが多すぎます", std::nullopt;

        // JDT.LS は設定のフォルダーに書き込むので、作業領域ごとに写しを使う
        const fs::path config = data / L"config";
        fs::create_directories(config, ec);
        fs::copy_file(home / L"config_win" / L"config.ini", config / L"config.ini", fs::copy_options::overwrite_existing, ec);
        if (ec) return error = "JDT.LS の設定を書けません: " + presto::pathUtf8(config), std::nullopt;

        presto::ProcessOptions o;
        o.exe = jdk.home / L"bin" / L"java.exe";
        o.args = {L"-Declipse.application=org.eclipse.jdt.ls.core.id1", L"-Dosgi.bundles.defaultStartLevel=4",
                  L"-Declipse.product=org.eclipse.jdt.ls.core.product", L"-Dfile.encoding=UTF-8", L"-Xmx1G",
                  L"-Djava.import.generatesMetadataFilesAtProjectRoot=false",  // .project や .classpath を利用者のフォルダーに作らない
                  L"--add-modules=ALL-SYSTEM", L"--add-opens", L"java.base/java.util=ALL-UNNAMED", L"--add-opens", L"java.base/java.lang=ALL-UNNAMED",
                  L"-jar", launcher.wstring(), L"-configuration", config.wstring(), L"-data", (data / L"workspace").wstring()};
        o.cwd = folder_;
        return o;
    }

    std::string withDebugger(const std::string& body) {
        Json m;
        if (!presto::parseJson(body, m) || m["method"].asString() != "initialize") return body;
        initialized_ = true;
        std::error_code ec;
        auto java = object();
        // ビルド ファイルのないフォルダーでは、src があればそこを根にする (なければ JDT.LS が決める)
        bool managed = false;
        for (const wchar_t* f : {L"pom.xml", L"build.gradle", L"build.gradle.kts", L"settings.gradle", L"settings.gradle.kts", L".project"})
            managed = managed || fs::exists(folder_ / f, ec);
        if (!managed && fs::is_directory(folder_ / L"src", ec)) java.set("project", object().set("sourcePaths", Json::makeArray().push("src")));
        auto options = object();
        options.set("bundles", Json::makeArray().push(presto::pathUtf8(pluginFolder() / L"java-debug" / L"com.microsoft.java.debug.plugin.jar")));
        options.set("settings", object().set("java", std::move(java)));
        Json params = m["params"];
        params.set("initializationOptions", std::move(options));
        m.set("params", std::move(params));
        return presto::dumpJson(m);
    }

    // git の切り替えやほかのエディターでの変更。IDE は知らせないので、ここで知らせる (開いていないファイルの古い内容でエラーを出し続けないように)
    void filesChanged(const std::vector<fs::path>& paths) {
        if (!ready_) return;
        auto changes = Json::makeArray();
        for (const auto& p : paths) {
            const std::wstring ext = p.extension().wstring(), name = p.filename().wstring();
            if (ext != L".java" && ext != L".gradle" && !name.ends_with(L".gradle.kts") && name != L"pom.xml") continue;
            std::error_code ec;
            changes.push(object().set("uri", presto::pathToUri(p)).set("type", fs::exists(p, ec) ? 2 : 3));
        }
        if (changes.array.empty()) return;
        auto m = object();
        m.set("jsonrpc", "2.0").set("method", "workspace/didChangeWatchedFiles").set("params", object().set("changes", std::move(changes)));
        process_->write(presto::encodeFrame(presto::dumpJson(m)));
    }

    void fromServer(std::string_view bytes) {
        for (const auto& body : decoder_.feed(bytes)) {
            if (body.find("\"presto-") != std::string::npos) {
                try {
                    Json m = parse(body);
                    if (const std::string id = m["id"].asString(); id.starts_with("presto-") && m["method"].isNull()) {
                        std::lock_guard lock(mutex_);
                        replies_[id] = std::move(m);
                        changed_.notify_all();
                        continue;
                    }
                } catch (const std::exception&) {
                }
            }
            if (!ready_ && body.find("\"language/status\"") != std::string::npos && body.find("\"ServiceReady\"") != std::string::npos) {
                std::lock_guard lock(mutex_);
                ready_ = true;
                changed_.notify_all();
            }
            const std::string frame = presto::encodeFrame(body);
            std::fwrite(frame.data(), 1, frame.size(), stdout);
            std::fflush(stdout);
        }
    }

    // JDT.LS のコマンドを動かして答えを待つ。失敗は例外
    Json execute(const char* command, Json arguments, std::chrono::steady_clock::time_point deadline) {
        const std::string id = "presto-" + std::to_string(++lastId_);
        auto params = object();
        params.set("command", command).set("arguments", std::move(arguments));
        auto m = object();
        m.set("jsonrpc", "2.0").set("id", id).set("method", "workspace/executeCommand").set("params", std::move(params));
        process_->write(presto::encodeFrame(presto::dumpJson(m)));
        std::unique_lock lock(mutex_);
        if (!changed_.wait_until(lock, deadline, [&] { return replies_.contains(id); })) throw std::runtime_error("Java の言語サーバーの答えが間に合いません。少し待ってからやり直してください");
        Json reply = std::move(replies_[id]);
        replies_.erase(id);
        if (const Json* e = reply.find("error"); e && !e->isNull()) throw std::runtime_error((*e)["message"].isString() ? (*e)["message"].asString() : "Java の言語サーバーのエラー");
        return reply["result"];
    }

    Json answer(const Json& ask) {
        const auto deadline = std::chrono::steady_clock::now() + 25s;  // IDE は 30 秒で待つのをやめる。その前に理由を返す
        {
            std::unique_lock lock(mutex_);
            if (!changed_.wait_until(lock, deadline, [this] { return ready_.load(); })) throw std::runtime_error("Java の言語サーバーがまだ準備中です。少し待ってからやり直してください");
        }
        if (ask["op"].asString() == "start") return object().set("port", execute("vscode.java.startDebugSession", Json::makeArray(), deadline));

        const Json mains = execute("vscode.java.resolveMainClass", Json::makeArray().push(presto::pathToUri(folder_)), deadline);
        const fs::path file = presto::pathFromUtf8(ask["file"].asString());
        const Json* chosen = nullptr;
        for (const auto& m : mains.array)
            if (file.empty() || presto::samePath(presto::pathFromUtf8(m["filePath"].asString()), file)) {
                chosen = &m;
                break;
            }
        if (!chosen) throw std::runtime_error(file.empty() ? "main メソッドのあるクラスが見つかりません" : "このファイルに main メソッドがありません: " + presto::pathUtf8(file.filename()));

        auto build = object();
        build.set("mainClass", (*chosen)["mainClass"]).set("projectName", (*chosen)["projectName"]).set("filePath", (*chosen)["filePath"]).set("isFullBuild", false);
        const auto result = execute("vscode.java.buildWorkspace", Json::makeArray().push(presto::dumpJson(build)), deadline).asInt64(0);
        if (result != 1)  // 0 失敗、1 成功、2 エラーあり、3 取り消し
            throw std::runtime_error("コンパイル エラーがあるので、デバッグを始められません。「問題」を見てください");
        const Json paths = execute("vscode.java.resolveClasspath", Json::makeArray().push((*chosen)["mainClass"]).push((*chosen)["projectName"]), deadline);
        auto out = object();
        out.set("mainClass", (*chosen)["mainClass"]).set("projectName", (*chosen)["projectName"]);
        out.set("modulePaths", paths.array.size() > 0 ? paths.array[0] : Json::makeArray()).set("classPaths", paths.array.size() > 1 ? paths.array[1] : Json::makeArray());
        return out;
    }

    // 1 回の接続で 1 行の JSON を受け取り、1 行で返す
    void servePipe() {
        const std::wstring name = pipeName(folder_);
        for (;;) {
            const HANDLE pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, nullptr);
            if (pipe == INVALID_HANDLE_VALUE) return;
            if (!ConnectNamedPipe(pipe, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) {
                CloseHandle(pipe);
                continue;
            }
            std::string line;
            char c = 0;
            for (DWORD n = 0; ReadFile(pipe, &c, 1, &n, nullptr) && n == 1 && c != '\n';) line += c;
            Json reply;
            try {
                reply = answer(parse(line));
            } catch (const std::exception& e) {
                reply = object().set("error", e.what());
            }
            const std::string text = presto::dumpJson(reply) + "\n";
            DWORD n = 0;
            WriteFile(pipe, text.data(), static_cast<DWORD>(text.size()), &n, nullptr);
            FlushFileBuffers(pipe);
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
        }
    }

    fs::path folder_;
    std::unique_ptr<presto::Process> process_;
    presto::FrameDecoder decoder_;
    bool initialized_ = false;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::atomic<bool> ready_ = false;
    std::map<std::string, Json> replies_;
    int lastId_ = 0;
};

// ---- dap ----

Json askServer(const fs::path& folder, const Json& ask) {
    const std::wstring name = pipeName(folder);
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 30 && pipe == INVALID_HANDLE_VALUE; ++i) {
        pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) Sleep(100);
    }
    if (pipe == INVALID_HANDLE_VALUE) return object().set("error", "Java の言語サーバーが動いていません。.java のファイルを開いてから始めてください");
    const std::string text = presto::dumpJson(ask) + "\n";
    DWORD n = 0;
    WriteFile(pipe, text.data(), static_cast<DWORD>(text.size()), &n, nullptr);
    std::string line;
    char buf[4096];
    while (ReadFile(pipe, buf, sizeof buf, &n, nullptr) && n > 0) line.append(buf, n);
    CloseHandle(pipe);
    Json out;
    if (presto::parseJson(line, out)) return out;
    return object().set("error", "Java の言語サーバーから答えがありません");
}

bool sendAll(SOCKET s, std::string_view b) {
    while (!b.empty()) {
        const int n = send(s, b.data(), static_cast<int>(b.size()), 0);
        if (n <= 0) return false;
        b.remove_prefix(static_cast<size_t>(n));
    }
    return true;
}

sockaddr_in loopback(int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(static_cast<u_short>(port));
    return a;
}

void refuse(SOCKET ide, const Json& request, const std::string& why) {
    auto r = object();
    r.set("seq", 1).set("type", "response").set("request_seq", request["seq"]).set("success", false).set("command", request["command"]).set("message", why);
    sendAll(ide, presto::encodeFrame(presto::dumpJson(r)));
}

int debugAdapter(int port, const fs::path& folder) {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    const sockaddr_in address = loopback(port);
    if (bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0 || listen(listener, 1) != 0) return say("待ち受けできません"), 1;
    const SOCKET ide = accept(listener, nullptr, nullptr);
    closesocket(listener);
    if (ide == INVALID_SOCKET) return 1;

    SOCKET java = INVALID_SOCKET;
    std::thread back;
    presto::FrameDecoder decoder;
    char buf[65536];
    for (int n; (n = recv(ide, buf, sizeof buf, 0)) > 0;) {
        for (const auto& body : decoder.feed({buf, static_cast<size_t>(n)})) {
            Json m;
            if (!presto::parseJson(body, m)) continue;
            if (java == INVALID_SOCKET) {  // 最初の要求 (initialize)
                const Json r = askServer(folder, object().set("op", "start"));
                std::string why = r["error"].asString();
                if (why.empty()) {
                    java = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                    const sockaddr_in to = loopback(static_cast<int>(r["port"].asInt64()));
                    if (connect(java, reinterpret_cast<const sockaddr*>(&to), sizeof to) != 0) {
                        closesocket(java);
                        java = INVALID_SOCKET;
                        why = "Java のデバッガーに接続できません";
                    }
                }
                if (!why.empty()) {
                    refuse(ide, m, why);
                    continue;
                }
                back = std::thread([java, ide] {
                    char b[65536];
                    for (int k; (k = recv(java, b, sizeof b, 0)) > 0;)
                        if (!sendAll(ide, {b, static_cast<size_t>(k)})) break;
                    shutdown(ide, SD_BOTH);
                });
            }
            if (m["command"].asString() == "launch") {
                Json args = m["arguments"];
                const Json r = askServer(folder, object().set("op", "resolve").set("file", args["file"].asString()));
                if (const std::string why = r["error"].asString(); !why.empty()) {
                    refuse(ide, m, why);
                    continue;
                }
                for (const char* key : {"mainClass", "projectName", "classPaths", "modulePaths"}) args.set(key, r[key]);
                // 出力はパイプに届く。日本語が化けないように、書く側と読む側を UTF-8 に揃える
                args.set("encoding", "UTF-8").set("vmArgs", "-Dstdout.encoding=UTF-8 -Dstderr.encoding=UTF-8");
                m.set("arguments", std::move(args));
                sendAll(java, presto::encodeFrame(presto::dumpJson(m)));
                continue;
            }
            sendAll(java, presto::encodeFrame(body));
        }
    }
    if (java != INVALID_SOCKET) shutdown(java, SD_BOTH);
    if (back.joinable()) back.join();
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    const std::wstring mode = argc > 1 ? argv[1] : L"";
    if (mode == L"ls" && argc == 3) return Server(argv[2]).run();
    if (mode == L"dap" && argc == 4) return debugAdapter(_wtoi(argv[2]), argv[3]);
    say("使い方: java-bridge ls <フォルダー> | java-bridge dap <ポート> <フォルダー>");
    return 2;
}
