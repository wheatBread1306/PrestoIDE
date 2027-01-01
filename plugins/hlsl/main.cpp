// hlsl プラグインの検査役 (hlsl-check.exe)。診断だけを返す小さな言語サーバー。検査は自分を --compile で子にして行う (compile.h)。
// 読む役 (main) が文書の最新の中身を覚え、検査する役 (worker) が 1 つずつ DXC にかける。検査中に届いた変更は、最後の 1 つだけを検査する
#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include "compile.h"
#include "hlsl_check.h"
#include "presto_lsp.h"
#include "presto_process.h"

namespace {

namespace fs = std::filesystem;
using presto::Json;

std::mutex outMutex;
void send(Json message) {
    message.set("jsonrpc", "2.0");
    const std::string frame = presto::encodeFrame(presto::dumpJson(message));
    std::lock_guard lock(outMutex);
    std::fwrite(frame.data(), 1, frame.size(), stdout);
    std::fflush(stdout);
}

void publish(const std::string& uri, const std::vector<hlsl::Diag>& list) {
    auto params = Json::makeObject();
    params.set("uri", uri).set("diagnostics", hlsl::toLsp(list));
    send(Json::makeObject().set("method", "textDocument/publishDiagnostics").set("params", std::move(params)));
}

class Checker {
public:
    explicit Checker(fs::path dxc) : dxc_(std::move(dxc)) {
        temp_ = fs::temp_directory_path() / (L"presto-hlsl-" + std::to_wstring(GetCurrentProcessId()));
        std::error_code ec;
        fs::create_directories(temp_, ec);
        worker_ = std::thread([this] { loop(); });
    }
    ~Checker() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        worker_.join();
        std::error_code ec;
        fs::remove_all(temp_, ec);
    }
    void setRoot(fs::path root) {
        std::lock_guard lock(mutex_);
        root_ = std::move(root);
    }
    void update(const std::string& uri, std::string text) {
        if (!hlsl::isChecked(presto::uriToPath(uri))) return;
        std::lock_guard lock(mutex_);
        texts_[uri] = std::move(text);
        waiting_.insert(uri);
        wake_.notify_all();
    }
    // 取り込むファイルが保存されたかもしれないので、開いているものを全部やり直す
    void recheck() {
        std::lock_guard lock(mutex_);
        for (const auto& [uri, _] : texts_) waiting_.insert(uri);
        wake_.notify_all();
    }
    void close(const std::string& uri) {
        std::lock_guard lock(mutex_);
        texts_.erase(uri);
        waiting_.erase(uri);
    }

private:
    void loop() {
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return stop_ || !waiting_.empty(); });
            if (stop_) return;
            const std::string uri = *waiting_.begin();
            waiting_.erase(waiting_.begin());
            const std::string text = texts_[uri];
            const fs::path root = root_;
            lock.unlock();
            const auto list = check(presto::uriToPath(uri), text, root);
            lock.lock();
            if (texts_.contains(uri) && !waiting_.contains(uri)) publish(uri, list);  // 閉じたか、新しい中身を待っているなら捨てる
        }
    }

    std::vector<hlsl::Diag> check(const fs::path& file, const std::string& text, const fs::path& root) const {
        std::error_code ec;
        if (!fs::is_regular_file(dxc_, ec) || !fs::is_regular_file(dxc_.parent_path() / L"dxcompiler.dll", ec))
            return {{0, 0, 2, "DXC (dxc.exe) が見つからないので、HLSL を検査できません: " + presto::pathUtf8(dxc_)}};
        const fs::path source = temp_ / L"shader.hlsl";
        {
            std::ofstream f(source, std::ios::binary | std::ios::trunc);
            f << text;
            if (!f.flush()) return {{0, 0, 2, "HLSL を検査できません: 一時ファイルを書けません"}};
        }
        hlsl::Flags flags;
        fs::path cwd = file.parent_path();
        if (const fs::path p = hlsl::findFlagsFile(file, root); !p.empty()) {
            flags = hlsl::loadFlags(p);
            cwd = p.parent_path();  // 引数の中の相対パスは dxc_flags.txt の場所から
        }
        auto list = compile(flags.args, file, source, cwd);
        if (!flags.warning.empty()) list.insert(list.begin(), {0, 0, 2, flags.warning});
        return list;
    }

    std::vector<hlsl::Diag> compile(const std::vector<std::wstring>& flags, const fs::path& file, const fs::path& source, const fs::path& cwd) const {
        // 調べるファイルが共有フォルダーにあるときだけ、同じ共有からの取り込みを認める
        std::vector<std::wstring> args{L"--compile", hlsl::shareOf(file.wstring())};
        for (auto& a : hlsl::arguments(file, source, flags)) args.push_back(std::move(a));
        const auto r = presto::run({.exe = presto::exeFolder() / L"hlsl-check.exe", .args = std::move(args), .cwd = cwd}, 20000);
        if (!r.started) return {{0, 0, 2, "DXC を起動できません: " + r.err}};
        if (r.timedOut) return {{0, 0, 2, "DXC が 20 秒たっても終わりません"}};
        auto list = hlsl::parseOutput(r.err, source);
        // 場所のない失敗 (引数の誤りなど) も黙って捨てない
        if (list.empty() && r.exitCode != 0) list.push_back({0, 0, 1, "DXC: " + (r.err.empty() ? "exit code " + std::to_string(r.exitCode) : presto::ensureUtf8(r.err))});
        return list;
    }

    fs::path dxc_, temp_, root_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::map<std::string, std::string> texts_;
    std::set<std::string> waiting_;
    bool stop_ = false;
    std::thread worker_;
};

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc >= 4 && std::wstring_view(argv[1]) == L"--compile") return hlsl::compileOnce(argv[2], {argv + 3, argv + argc});
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    Checker checker(presto::exeFolder() / L"dxc.exe");
    presto::FrameDecoder decoder;
    char buf[65536];
    for (;;) {
        const int n = _read(_fileno(stdin), buf, sizeof buf);
        if (n <= 0) return 0;
        for (const auto& body : decoder.feed({buf, static_cast<size_t>(n)})) {
            Json m;
            if (!presto::parseJson(body, m)) continue;
            const std::string method = m["method"].asString();
            const Json& params = m["params"];
            const std::string uri = params["textDocument"]["uri"].asString();
            if (method == "exit") return 0;
            if (method == "initialize") {
                checker.setRoot(presto::uriToPath(params["rootUri"].asString()));
                auto sync = Json::makeObject();
                sync.set("openClose", true).set("change", 1).set("save", true);
                auto caps = Json::makeObject();
                caps.set("positionEncoding", "utf-8").set("textDocumentSync", std::move(sync));  // DXC の桁はバイト数
                send(Json::makeObject().set("id", m["id"]).set("result", Json::makeObject().set("capabilities", std::move(caps))));
            } else if (method == "textDocument/didOpen") {
                checker.update(uri, params["textDocument"]["text"].asString());
            } else if (method == "textDocument/didChange") {
                const auto& changes = params["contentChanges"].array;
                if (!changes.empty()) checker.update(uri, changes.back()["text"].asString());
            } else if (method == "textDocument/didSave") {
                checker.recheck();
            } else if (method == "textDocument/didClose") {
                checker.close(uri);
            } else if (const Json* id = m.find("id"); id && !method.empty()) {
                if (method == "shutdown") send(Json::makeObject().set("id", *id).set("result", Json()));
                else send(Json::makeObject().set("id", *id).set("error", Json::makeObject().set("code", -32601).set("message", "not supported")));
            }
        }
        if (decoder.broken()) return 1;
    }
}
