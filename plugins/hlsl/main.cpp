// hlsl プラグインの検査役 (hlsl-check.exe)。診断だけを返す小さな言語サーバーで、中では隣の dxc.exe を動かす。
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

#include "core/process.h"
#include "hlsl_check.h"
#include "rpc/framing.h"

namespace {

namespace fs = std::filesystem;
using json::Value;

std::mutex outMutex;
void send(Value message) {
    message.set("jsonrpc", "2.0");
    const std::string frame = rpc::encodeFrame(json::dump(message));
    std::lock_guard lock(outMutex);
    std::fwrite(frame.data(), 1, frame.size(), stdout);
    std::fflush(stdout);
}

void publish(const std::string& uri, const std::vector<hlsl::Diag>& list) {
    auto params = Value::makeObject();
    params.set("uri", uri).set("diagnostics", hlsl::toLsp(list));
    send(Value::makeObject().set("method", "textDocument/publishDiagnostics").set("params", std::move(params)));
}

fs::path exeFolder() {
    std::wstring buf(32768, L'\0');
    buf.resize(GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size())));
    return fs::path(buf).parent_path();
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
        if (!hlsl::isChecked(core::uriToPath(uri))) return;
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
            const auto list = check(core::uriToPath(uri), text, root);
            lock.lock();
            if (texts_.contains(uri) && !waiting_.contains(uri)) publish(uri, list);  // 閉じたか、新しい中身を待っているなら捨てる
        }
    }

    std::vector<hlsl::Diag> check(const fs::path& file, const std::string& text, const fs::path& root) const {
        std::error_code ec;
        if (!fs::is_regular_file(dxc_, ec)) return {{0, 0, 2, "DXC (dxc.exe) が見つからないので、HLSL を検査できません: " + core::pathUtf8(dxc_)}};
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
        const auto r = core::run({.exe = dxc_, .args = hlsl::arguments(file, source, flags), .cwd = cwd}, 20000);
        if (!r.started) return {{0, 0, 2, "DXC を起動できません: " + r.err}};
        if (r.timedOut) return {{0, 0, 2, "DXC が 20 秒たっても終わりません"}};
        auto list = hlsl::parseOutput(r.err, source);
        // 場所のない失敗 (引数の誤りなど) も黙って捨てない
        if (list.empty() && r.exitCode != 0) list.push_back({0, 0, 1, "DXC: " + (r.err.empty() ? "exit code " + std::to_string(r.exitCode) : core::ensureUtf8(r.err))});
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

int wmain() {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    Checker checker(exeFolder() / L"dxc.exe");
    rpc::FrameDecoder decoder;
    char buf[65536];
    for (;;) {
        const int n = _read(_fileno(stdin), buf, sizeof buf);
        if (n <= 0) return 0;
        for (const auto& body : decoder.feed({buf, static_cast<size_t>(n)})) {
            Value m;
            try {
                m = json::parse(body);
            } catch (const std::exception&) {
                continue;
            }
            const std::string method = m["method"].str();
            const Value& params = m["params"];
            const std::string uri = params["textDocument"]["uri"].str();
            if (method == "exit") return 0;
            if (method == "initialize") {
                checker.setRoot(core::uriToPath(params["rootUri"].str()));
                auto sync = Value::makeObject();
                sync.set("openClose", true).set("change", 1).set("save", true);
                auto caps = Value::makeObject();
                caps.set("positionEncoding", "utf-8").set("textDocumentSync", std::move(sync));  // DXC の桁はバイト数
                send(Value::makeObject().set("id", m["id"]).set("result", Value::makeObject().set("capabilities", std::move(caps))));
            } else if (method == "textDocument/didOpen") {
                checker.update(uri, params["textDocument"]["text"].str());
            } else if (method == "textDocument/didChange") {
                const auto& changes = params["contentChanges"].array;
                if (!changes.empty()) checker.update(uri, changes.back()["text"].str());
            } else if (method == "textDocument/didSave") {
                checker.recheck();
            } else if (method == "textDocument/didClose") {
                checker.close(uri);
            } else if (const Value* id = m.find("id"); id && !method.empty()) {
                if (method == "shutdown") send(Value::makeObject().set("id", *id).set("result", Value()));
                else send(Value::makeObject().set("id", *id).set("error", Value::makeObject().set("code", -32601).set("message", "not supported")));
            }
        }
        if (decoder.broken()) return 1;
    }
}
