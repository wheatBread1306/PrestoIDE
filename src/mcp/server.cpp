#include "mcp/server.h"

#include <atomic>
#include <exception>
#include <map>
#include <mutex>
#include <set>
#include <utility>

namespace mcp {

namespace {

constexpr int kErrParse = -32700;
constexpr int kErrInvalidRequest = -32600;
constexpr int kErrMethodNotFound = -32601;
constexpr int kErrInvalidParams = -32602;

json::Value makeResponse(const json::Value& id, json::Value result) {
    return json::Value::makeObject()
        .set("jsonrpc", "2.0")
        .set("id", id)
        .set("result", std::move(result));
}

json::Value makeError(const json::Value& id, int code, std::string_view message) {
    return json::Value::makeObject()
        .set("jsonrpc", "2.0")
        .set("id", id)
        .set("error", json::Value::makeObject().set("code", code).set("message", message));
}

std::string chooseProtocolVersion(std::string_view requested) {
    if (requested == "2024-11-05" || requested == "2025-03-26" || requested == "2025-06-18") {
        return std::string(requested);
    }
    return "2025-03-26";
}

json::Value serializeToolResult(const ToolResult& res) {
    json::Value contentArr = json::Value::makeArray();
    for (const auto& item : res.content) {
        contentArr.push(json::Value::makeObject()
                            .set("type", item.type.empty() ? std::string("text") : item.type)
                            .set("text", item.text));
    }
    return json::Value::makeObject()
        .set("content", std::move(contentArr))
        .set("isError", res.isError);
}

struct ConnState {
    ConnectionId id = 0;
    TransportKind transport = TransportKind::Other;
    Server::Send send;
    std::atomic<bool> alive{true};
    std::string clientName;
    std::string clientVersion;
};

// つながっている接続。ID はプラグインごとの Server も含めて一意にする
std::mutex gLiveMutex;
std::set<ConnectionId> gLive;
ConnectionId gNextId = 1;

ConnectionId addLive() {
    std::lock_guard lock(gLiveMutex);
    gLive.insert(gNextId);
    return gNextId++;
}

void removeLive(ConnectionId id) {
    std::lock_guard lock(gLiveMutex);
    gLive.erase(id);
}

}  // namespace

struct Server::Impl {
    core::Post post;
    std::string serverVersion;
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);

    mutable std::mutex mutex;
    std::map<ConnectionId, std::shared_ptr<ConnState>> conns;
    std::vector<Tool> tools;
    std::function<void()> onClientsChanged;

    void postClientsChanged() {
        std::function<void()> cb;
        {
            std::lock_guard lock(mutex);
            cb = onClientsChanged;
        }
        if (!cb || !post) return;
        auto flag = alive;
        post([flag = std::move(flag), cb = std::move(cb)] {
            if (flag->load()) cb();
        });
    }

    static void sendJson(const std::shared_ptr<ConnState>& conn, const json::Value& v) {
        if (!conn || !conn->alive.load() || !conn->send) return;
        const std::string payload = json::dump(v);
        conn->send(payload);
    }
};

Server::Server(core::Post post, std::string serverVersion) : impl_(std::make_unique<Impl>()) {
    impl_->post = std::move(post);
    impl_->serverVersion = std::move(serverVersion);
}

Server::~Server() {
    impl_->alive->store(false);
    std::lock_guard lock(impl_->mutex);
    for (auto& [id, conn] : impl_->conns) {
        conn->alive.store(false);
        removeLive(id);
    }
    impl_->conns.clear();
    impl_->onClientsChanged = nullptr;
}

void Server::registerTool(Tool tool) {
    std::lock_guard lock(impl_->mutex);
    for (auto& existing : impl_->tools) {
        if (existing.name == tool.name) {
            existing = std::move(tool);
            return;
        }
    }
    impl_->tools.push_back(std::move(tool));
}

void Server::setOnClientsChanged(std::function<void()> cb) {
    std::lock_guard lock(impl_->mutex);
    impl_->onClientsChanged = std::move(cb);
}

ConnectionId Server::attach(TransportKind transport, Send send) {
    ConnectionId id = 0;
    {
        std::lock_guard lock(impl_->mutex);
        id = addLive();
        auto conn = std::make_shared<ConnState>();
        conn->id = id;
        conn->transport = transport;
        conn->send = std::move(send);
        impl_->conns.emplace(id, std::move(conn));
    }
    impl_->postClientsChanged();
    return id;
}

void Server::detach(ConnectionId id) {
    bool removed = false;
    {
        std::lock_guard lock(impl_->mutex);
        auto it = impl_->conns.find(id);
        if (it != impl_->conns.end()) {
            it->second->alive.store(false);
            impl_->conns.erase(it);
            removeLive(id);
            removed = true;
        }
    }
    if (removed) {
        impl_->postClientsChanged();
    }
}

bool Server::connected(ConnectionId id) {
    std::lock_guard lock(gLiveMutex);
    return gLive.contains(id);
}

std::vector<ClientInfo> Server::clients() const {
    std::lock_guard lock(impl_->mutex);
    std::vector<ClientInfo> out;
    out.reserve(impl_->conns.size());
    for (const auto& [id, conn] : impl_->conns) {
        out.push_back(ClientInfo{
            .id = id,
            .name = conn->clientName,
            .version = conn->clientVersion,
            .transport = conn->transport,
        });
    }
    return out;
}

void Server::notifyAll(std::string_view method, json::Value params) {
    json::Value msg = json::Value::makeObject()
                          .set("jsonrpc", "2.0")
                          .set("method", method);
    if (!params.isNull()) {
        msg.set("params", std::move(params));
    }
    const std::string payload = json::dump(msg);

    std::vector<std::shared_ptr<ConnState>> targets;
    {
        std::lock_guard lock(impl_->mutex);
        targets.reserve(impl_->conns.size());
        for (const auto& [id, conn] : impl_->conns) {
            targets.push_back(conn);
        }
    }
    for (const auto& conn : targets) {
        if (conn->alive.load() && conn->send) {
            conn->send(payload);
        }
    }
}

void Server::receive(ConnectionId id, std::string_view jsonText) {
    std::shared_ptr<ConnState> conn;
    {
        std::lock_guard lock(impl_->mutex);
        auto it = impl_->conns.find(id);
        if (it == impl_->conns.end()) return;
        conn = it->second;
    }
    if (!conn->alive.load()) return;

    json::Value msg;
    try {
        msg = json::parse(jsonText);
    } catch (const std::exception&) {
        Impl::sendJson(conn, makeError(json::Value{}, kErrParse, "Parse error"));
        return;
    }

    if (!msg.isObject()) {
        Impl::sendJson(conn, makeError(json::Value{}, kErrInvalidRequest, "Invalid Request"));
        return;
    }

    const json::Value* idVal = msg.find("id");
    const bool hasId = (idVal != nullptr);
    const json::Value reqId = hasId ? *idVal : json::Value{};

    const json::Value* methodVal = msg.find("method");
    if (!methodVal || !methodVal->isString()) {
        if (hasId) {
            Impl::sendJson(conn, makeError(reqId, kErrInvalidRequest, "Invalid Request"));
        }
        return;
    }

    const std::string& method = methodVal->string;
    const json::Value& params = msg["params"];

    if (method == "initialize") {
        const std::string proto = chooseProtocolVersion(params["protocolVersion"].str());
        const json::Value* ciVal = params.find("clientInfo");
        bool changed = false;
        if (ciVal && ciVal->isObject()) {
            const std::string clientName = (*ciVal)["name"].str();
            const std::string clientVer = (*ciVal)["version"].str();
            std::lock_guard lock(impl_->mutex);
            if (conn->clientName != clientName || conn->clientVersion != clientVer) {
                conn->clientName = clientName;
                conn->clientVersion = clientVer;
                changed = true;
            }
        }
        if (changed) {
            impl_->postClientsChanged();
        }
        if (hasId) {
            json::Value result =
                json::Value::makeObject()
                    .set("protocolVersion", proto)
                    .set("capabilities",
                         json::Value::makeObject().set(
                             "tools", json::Value::makeObject().set("listChanged", false)))
                    .set("serverInfo", json::Value::makeObject()
                                           .set("name", "PrestoIDE")
                                           .set("version", impl_->serverVersion));
            Impl::sendJson(conn, makeResponse(reqId, std::move(result)));
        }
        return;
    }

    if (method == "notifications/initialized") {
        if (hasId) {
            Impl::sendJson(conn, makeResponse(reqId, json::Value::makeObject()));
        }
        return;
    }

    if (method == "ping") {
        if (hasId) {
            Impl::sendJson(conn, makeResponse(reqId, json::Value::makeObject()));
        }
        return;
    }

    if (method == "tools/list") {
        if (!hasId) return;
        json::Value toolsArr = json::Value::makeArray();
        {
            std::lock_guard lock(impl_->mutex);
            for (const auto& t : impl_->tools) {
                json::Value schema = t.inputSchema.isObject()
                                         ? t.inputSchema
                                         : json::Value::makeObject().set("type", "object");
                toolsArr.push(json::Value::makeObject()
                                  .set("name", t.name)
                                  .set("description", t.description)
                                  .set("inputSchema", std::move(schema)));
            }
        }
        Impl::sendJson(conn, makeResponse(reqId, json::Value::makeObject().set("tools", std::move(toolsArr))));
        return;
    }

    if (method == "tools/call") {
        const json::Value* nameVal = params.find("name");
        if (!nameVal || !nameVal->isString()) {
            if (hasId) {
                Impl::sendJson(conn, makeError(reqId, kErrInvalidParams, "Missing tool name"));
            }
            return;
        }
        const std::string& toolName = nameVal->string;

        std::function<void(const json::Value&, Respond)> callFn;
        std::function<void(ConnectionId, const json::Value&, Respond)> callFromFn;
        {
            std::lock_guard lock(impl_->mutex);
            for (const auto& t : impl_->tools) {
                if (t.name == toolName) {
                    callFn = t.call;
                    callFromFn = t.callFrom;
                    break;
                }
            }
        }
        if (!callFn && !callFromFn) {
            if (hasId) {
                Impl::sendJson(conn, makeError(reqId, kErrInvalidParams, "Unknown tool: " + toolName));
            }
            return;
        }

        json::Value args = params["arguments"];
        if (args.isNull()) {
            args = json::Value::makeObject();
        }

        auto responded = std::make_shared<std::atomic<bool>>(false);
        std::weak_ptr<ConnState> weakConn = conn;
        Respond respond = [hasId, reqId, weakConn = std::move(weakConn),
                           responded = std::move(responded)](ToolResult res) {
            if (responded->exchange(true)) return;
            if (!hasId) return;
            auto c = weakConn.lock();
            if (!c || !c->alive.load()) return;
            Impl::sendJson(c, makeResponse(reqId, serializeToolResult(res)));
        };

        auto serverAlive = impl_->alive;
        auto invoke = [serverAlive = std::move(serverAlive), conn, callFn = std::move(callFn),
                       callFromFn = std::move(callFromFn), id, args = std::move(args), respond = std::move(respond)]() mutable {
            if (!serverAlive->load() || !conn->alive.load()) return;
            if (callFromFn) callFromFn(id, args, std::move(respond));
            else callFn(args, std::move(respond));
        };

        if (impl_->post) {
            impl_->post(std::move(invoke));
        } else {
            invoke();
        }
        return;
    }

    // 未知のメソッド
    if (hasId) {
        Impl::sendJson(conn, makeError(reqId, kErrMethodNotFound, "Method not found: " + method));
    }
}

}  // namespace mcp
