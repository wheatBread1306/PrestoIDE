#include "mcp/host.h"

#include <map>
#include <mutex>
#include <string>
#include <utility>

#include "mcp/ide_lock.h"
#include "mcp/pipe.h"
#include "mcp/websocket.h"

namespace mcp {

struct Host::Impl {
    Server server;
    WebSocketServer ws;
    PipeServer pipe;
    IdeLockFile lockFile;

    std::mutex mapMutex;
    std::map<uint64_t, ConnectionId> wsToServer;
    std::map<uint64_t, ConnectionId> pipeToServer;

    bool running = false;
    uint16_t port = 0;
    std::string authToken;
    std::string pipeName;

    Impl(core::Post post, std::string serverVersion) : server(std::move(post), std::move(serverVersion)) {}
};

Host::Host(core::Post post, std::string serverVersion)
    : impl_(std::make_unique<Impl>(std::move(post), std::move(serverVersion))) {}

Host::~Host() { stop(); }

Server& Host::server() { return impl_->server; }

Host::StartResult Host::start(const std::vector<std::filesystem::path>& folders) {
    stop();

    StartResult res;
    std::string token = generateAuthToken();

    WebSocketServer::Callbacks wsCb;
    wsCb.onOpen = [this](uint64_t wsId) {
        const ConnectionId sid = impl_->server.attach(
            TransportKind::WebSocket,
            [this, wsId](std::string_view msg) { return impl_->ws.sendText(wsId, msg); });
        std::lock_guard lock(impl_->mapMutex);
        impl_->wsToServer[wsId] = sid;
    };
    wsCb.onMessage = [this](uint64_t wsId, std::string_view text) {
        ConnectionId sid = 0;
        {
            std::lock_guard lock(impl_->mapMutex);
            auto it = impl_->wsToServer.find(wsId);
            if (it == impl_->wsToServer.end()) return;
            sid = it->second;
        }
        impl_->server.receive(sid, text);
    };
    wsCb.onClose = [this](uint64_t wsId) {
        ConnectionId sid = 0;
        {
            std::lock_guard lock(impl_->mapMutex);
            auto it = impl_->wsToServer.find(wsId);
            if (it == impl_->wsToServer.end()) return;
            sid = it->second;
            impl_->wsToServer.erase(it);
        }
        impl_->server.detach(sid);
    };

    if (!impl_->ws.start(token, std::move(wsCb), &res.error)) {
        return res;
    }

    std::string pipeName;
    if (!folders.empty()) {
        pipeName = pipeNameForFolder(folders.front());
        PipeServer::Callbacks pipeCb;
        pipeCb.onOpen = [this](uint64_t pid) {
            const ConnectionId sid = impl_->server.attach(
                TransportKind::NamedPipe,
                [this, pid](std::string_view msg) { return impl_->pipe.sendLine(pid, msg); });
            std::lock_guard lock(impl_->mapMutex);
            impl_->pipeToServer[pid] = sid;
        };
        pipeCb.onMessage = [this](uint64_t pid, std::string_view line) {
            ConnectionId sid = 0;
            {
                std::lock_guard lock(impl_->mapMutex);
                auto it = impl_->pipeToServer.find(pid);
                if (it == impl_->pipeToServer.end()) return;
                sid = it->second;
            }
            impl_->server.receive(sid, line);
        };
        pipeCb.onClose = [this](uint64_t pid) {
            ConnectionId sid = 0;
            {
                std::lock_guard lock(impl_->mapMutex);
                auto it = impl_->pipeToServer.find(pid);
                if (it == impl_->pipeToServer.end()) return;
                sid = it->second;
                impl_->pipeToServer.erase(it);
            }
            impl_->server.detach(sid);
        };
        if (!impl_->pipe.start(pipeName, pipeCb, &res.error)) {
            // 名前を先に取られていても、端末 (PRESTOIDE_MCP_PIPE) と WebSocket は使えるように、推測できない名前にする
            std::string random = generateAuthToken();
            std::erase(random, '-');
            pipeName += "-" + random;
            if (!impl_->pipe.start(pipeName, std::move(pipeCb), &res.error)) {
                impl_->ws.stop();
                return res;
            }
            res.error.clear();
        }
    }

    const uint16_t port = impl_->ws.port();
    if (!impl_->lockFile.create(port, folders, token, &res.error)) {
        impl_->pipe.stop();
        impl_->ws.stop();
        return res;
    }

    impl_->running = true;
    impl_->port = port;
    impl_->authToken = token;
    impl_->pipeName = pipeName;

    res.ok = true;
    res.port = port;
    res.authToken = std::move(token);
    res.pipeName = std::move(pipeName);
    return res;
}

bool Host::updateFolders(const std::vector<std::filesystem::path>& folders, std::string* error) {
    return impl_->lockFile.updateFolders(folders, error);
}

void Host::stop() {
    impl_->lockFile.remove();
    impl_->ws.stop();
    impl_->pipe.stop();

    std::vector<ConnectionId> remaining;
    {
        std::lock_guard lock(impl_->mapMutex);
        for (auto& [k, sid] : impl_->wsToServer) remaining.push_back(sid);
        for (auto& [k, sid] : impl_->pipeToServer) remaining.push_back(sid);
        impl_->wsToServer.clear();
        impl_->pipeToServer.clear();
    }
    for (ConnectionId sid : remaining) {
        impl_->server.detach(sid);
    }

    impl_->running = false;
    impl_->port = 0;
    impl_->authToken.clear();
    impl_->pipeName.clear();
}

bool Host::running() const { return impl_->running; }
uint16_t Host::port() const { return impl_->port; }
const std::string& Host::authToken() const { return impl_->authToken; }
const std::string& Host::pipeName() const { return impl_->pipeName; }
const std::filesystem::path& Host::lockFilePath() const { return impl_->lockFile.path(); }

std::vector<std::pair<std::string, std::string>> Host::terminalEnv() const {
    std::vector<std::pair<std::string, std::string>> env;
    if (!impl_->running) return env;
    env.emplace_back("CLAUDE_CODE_SSE_PORT", std::to_string(impl_->port));
    env.emplace_back("ENABLE_IDE_INTEGRATION", "true");
    if (!impl_->pipeName.empty()) {
        env.emplace_back("PRESTOIDE_MCP_PIPE", impl_->pipeName);
    }
    return env;
}

}  // namespace mcp
