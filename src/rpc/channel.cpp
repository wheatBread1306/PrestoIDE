#include "rpc/channel.h"

#include <algorithm>
#include <condition_variable>
#include <exception>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <utility>

#include "core/i18n.h"
#include "rpc/framing.h"

namespace rpc {

namespace {

using Clock = std::chrono::steady_clock;

// JSON の数は double なので、整数に直してから比べる
std::optional<int64_t> toId(const json::Value& v) {
    if (!v.isNumber() || !(v.number >= 0 && v.number < 9007199254740992.0)) return std::nullopt;
    const auto id = static_cast<int64_t>(v.number);
    if (static_cast<double>(id) != v.number) return std::nullopt;
    return id;
}

std::string quoted(std::string_view s) { return json::dump(json::Value(s)); }

Reply failure(std::string error) {
    Reply r;
    r.error = std::move(error);
    return r;
}

}  // namespace

// ロックは 2 つ。両方取るときは必ず writeMutex → mutex の順。コールバックはどちらも持たずに呼ぶ
struct Channel::Impl {
    struct Pending {
        OnReply cb;
        Clock::time_point deadline;
    };

    // 生きている間、~Channel を待たせる。コールバックを呼ぶ間は必ず持つ
    class Busy {
    public:
        explicit Busy(Impl& i) : impl_(i) {
            std::lock_guard lock(impl_.mutex);
            ++impl_.busy;
        }
        ~Busy() {
            std::lock_guard lock(impl_.mutex);
            // ロックの中で知らせる。外で知らせると、その前に ~Channel が進んで idle が消えることがある
            if (--impl_.busy == 0) impl_.idle.notify_all();
        }
        Busy(const Busy&) = delete;
        Busy& operator=(const Busy&) = delete;

    private:
        Impl& impl_;
    };

    const Dialect dialect;
    const Write write;
    const Handlers handlers;

    std::mutex writeMutex;  // 番号の採番と書き込みを 1 つにまとめ、番号の順に流す
    int64_t nextId = 1;     // writeMutex で守る

    std::mutex mutex;  // 以下を守る
    std::map<int64_t, Pending> pending;
    std::set<std::pair<Clock::time_point, int64_t>> deadlines;  // 期限の早い順
    bool closed = false;
    std::string closeReason;
    bool stopping = false;
    int busy = 0;
    std::condition_variable idle;
    std::condition_variable wake;  // 期限の見張りを起こす

    FrameDecoder decoder;  // receive のスレッドだけが触る
    std::thread timer;

    Impl(Dialect d, Write w, Handlers h) : dialect(d), write(std::move(w)), handlers(std::move(h)) {
        timer = std::thread([this] { watchDeadlines(); });
    }

    // コールバックの例外は、見張りや受信のスレッドを道連れにしないよう、ここで止める
    template <class F>
    static void guarded(F&& f) {
        try {
            f();
        } catch (...) {
        }
    }

    static void call(const OnReply& cb, Reply r) {
        if (cb) guarded([&] { cb(std::move(r)); });
    }

    // 終わらせる権利を取る。取れるのは 1 回だけなので、cb も 1 回だけになる。mutex を持って呼ぶ
    std::optional<OnReply> takeLocked(int64_t id) {
        const auto it = pending.find(id);
        if (it == pending.end()) return std::nullopt;
        OnReply cb = std::move(it->second.cb);
        deadlines.erase({it->second.deadline, id});
        pending.erase(it);
        return cb;
    }

    bool finish(int64_t id, Reply r) {
        std::optional<OnReply> cb;
        {
            std::lock_guard lock(mutex);
            cb = takeLocked(id);
        }
        if (!cb) return false;
        call(*cb, std::move(r));
        return true;
    }

    // writeMutex を持って呼ぶ
    bool writeLocked(std::string_view body) {
        try {
            return write && write(encodeFrame(body));
        } catch (...) {
            return false;
        }
    }

    bool isClosed() {
        std::lock_guard lock(mutex);
        return closed;
    }

    void send(std::string_view body) {
        std::lock_guard lock(writeMutex);
        if (!isClosed()) writeLocked(body);
    }

    void watchDeadlines() {
        std::unique_lock lock(mutex);
        while (!stopping) {
            if (deadlines.empty()) {
                wake.wait(lock);
                continue;
            }
            const auto [when, id] = *deadlines.begin();
            if (Clock::now() < when) {
                wake.wait_until(lock, when);
                continue;
            }
            const auto cb = takeLocked(id);
            lock.unlock();
            if (cb) {
                Reply r = failure(core::tr("時間内に応答がありませんでした"));
                r.timedOut = true;
                call(*cb, std::move(r));
            }
            lock.lock();
        }
    }

    void close(std::string reason) {
        std::map<int64_t, Pending> rest;
        {
            std::lock_guard lock(mutex);
            if (closed) return;
            closed = true;
            closeReason = reason;
            rest.swap(pending);
            deadlines.clear();
        }
        for (auto& [id, p] : rest) call(p.cb, failure(reason));
    }

    void breakDown(const std::string& reason) {
        if (handlers.onBroken) guarded([&] { handlers.onBroken(reason); });
        close(reason);
    }

    void dispatch(const json::Value& m) {
        if (dialect == Dialect::JsonRpc) {
            const json::Value* id = m.find("id");
            if (const json::Value* method = m.find("method"); method && method->isString()) {
                if (id && !id->isNull())
                    answer(*id, method->string, m["params"]);
                else
                    event(method->string, m["params"]);
                return;
            }
            const auto number = id ? toId(*id) : std::nullopt;
            if (!number) return;
            Reply r;
            if (const json::Value* error = m.find("error"); error && !error->isNull()) {
                r.error = (*error)["message"].str(core::tr("理由の無い失敗"));
                r.errorCode = (*error)["code"].integer();
            } else {
                r.ok = true;
                r.result = m["result"];
            }
            finish(*number, std::move(r));
            return;
        }
        const std::string type = m["type"].str();
        if (type == "event") {
            event(m["event"].str(), m["body"]);
        } else if (type == "request") {
            answer(m["seq"], m["command"].str(), m["arguments"]);
        } else if (type == "response") {
            // CodeLLDB は失敗のとき command が空なので、番号だけで対応付ける
            const auto number = toId(m["request_seq"]);
            if (!number) return;
            Reply r;
            r.ok = m["success"].truthy();
            r.result = m["body"];
            if (!r.ok) {
                r.error = m["body"]["error"]["format"].str();
                if (r.error.empty()) r.error = m["message"].str();
                if (r.error.empty()) r.error = core::tr("理由の無い失敗");
            }
            finish(*number, std::move(r));
        }
    }

    void event(const std::string& name, const json::Value& body) {
        if (handlers.onEvent) guarded([&] { handlers.onEvent(name, body); });
    }

    // 相手からの要求に答える。id は文字列のこともあるので、そのまま返す
    void answer(const json::Value& id, const std::string& name, const json::Value& body) {
        std::optional<json::Value> result;
        std::string error;
        if (handlers.onRequest) {
            try {
                result = handlers.onRequest(name, body);
            } catch (const std::exception& e) {
                error = e.what();
            } catch (...) {
                error = core::tr("処理に失敗しました");
            }
        }
        if (dialect == Dialect::JsonRpc) {
            json::Value r = json::Value::makeObject();
            r.set("jsonrpc", "2.0").set("id", id);
            if (!handlers.onRequest || result)
                r.set("result", result ? std::move(*result) : json::Value());
            else
                r.set("error", json::Value::makeObject().set("code", -32603).set("message", error));
            send(json::dump(r));
            return;
        }
        json::Value r = json::Value::makeObject();
        r.set("type", "response").set("request_seq", id).set("command", name).set("success", result.has_value());
        if (!result) r.set("message", handlers.onRequest ? error : core::tr("対応していない要求です"));
        if (result && !result->isNull()) r.set("body", std::move(*result));
        std::lock_guard lock(writeMutex);
        if (isClosed()) return;
        r.set("seq", nextId++);
        writeLocked(json::dump(r));
    }
};

Channel::Channel(Dialect d, Write write, Handlers h) : impl_(std::make_unique<Impl>(d, std::move(write), std::move(h))) {}

Channel::~Channel() {
    Impl& i = *impl_;
    i.close(core::tr("接続を閉じました"));
    {
        std::unique_lock lock(i.mutex);
        i.stopping = true;
        i.wake.notify_all();
        i.idle.wait(lock, [&] { return i.busy == 0; });
    }
    i.timer.join();  // 時間切れのコールバックが走っていれば、終わるまで待つ
}

int64_t Channel::request(std::string_view method, json::Value params, std::chrono::milliseconds timeout, OnReply cb) {
    Impl& i = *impl_;
    const Impl::Busy busy(i);
    // 大きな本文の組み立てで、ほかのスレッドの書き込みを待たせない
    const std::string name = quoted(method);
    const std::string args = params.isNull() ? std::string() : json::dump(params);
    // 極端に長い期限は、時刻の計算があふれないように丸める
    const auto wait = std::clamp<std::chrono::milliseconds>(timeout, std::chrono::milliseconds(0), std::chrono::hours(24 * 365));

    int64_t id = 0;
    bool closed = false, written = false;
    std::string reason;
    {
        std::lock_guard writing(i.writeMutex);
        id = i.nextId++;
        {
            std::lock_guard lock(i.mutex);
            closed = i.closed;
            if (closed) {
                reason = i.closeReason;
            } else {
                // 書き込みが戻る前に応答が届くこともあるので、先に登録する
                const auto deadline = Clock::now() + wait;
                i.pending.emplace(id, Impl::Pending{std::move(cb), deadline});
                if (i.deadlines.emplace(deadline, id).first == i.deadlines.begin()) i.wake.notify_all();
            }
        }
        if (!closed) {
            const std::string number = std::to_string(id);
            std::string body;
            if (i.dialect == Dialect::JsonRpc) {
                body = "{\"jsonrpc\":\"2.0\",\"id\":" + number + ",\"method\":" + name;
                if (!args.empty()) body += ",\"params\":" + args;
            } else {
                body = "{\"seq\":" + number + ",\"type\":\"request\",\"command\":" + name;
                if (!args.empty()) body += ",\"arguments\":" + args;
            }
            body += '}';
            written = i.writeLocked(body);
        }
    }
    if (closed)
        Impl::call(cb, failure(std::move(reason)));
    else if (!written)
        i.finish(id, failure(core::tr("要求を送れませんでした")));
    return id;
}

void Channel::notify(std::string_view method, json::Value params) {
    if (impl_->dialect != Dialect::JsonRpc) return;
    std::string body = "{\"jsonrpc\":\"2.0\",\"method\":" + quoted(method);
    if (!params.isNull()) body += ",\"params\":" + json::dump(params);
    body += '}';
    impl_->send(body);
}

void Channel::cancel(int64_t id) {
    Impl& i = *impl_;
    const Impl::Busy busy(i);
    std::optional<OnReply> cb;
    {
        std::lock_guard lock(i.mutex);
        cb = i.takeLocked(id);
    }
    if (!cb) return;
    notify("$/cancelRequest", json::Value::makeObject().set("id", id));
    Impl::call(*cb, failure(core::tr("取り消しました")));
}

void Channel::receive(std::string_view bytes) {
    Impl& i = *impl_;
    const Impl::Busy busy(i);
    if (i.isClosed()) return;
    for (const std::string& body : i.decoder.feed(bytes)) {
        if (i.isClosed()) return;
        json::Value message;
        try {
            message = json::parse(body);
        } catch (const std::exception& e) {
            i.breakDown(core::trf("届いた JSON を読めません: {}", e.what()));
            return;
        }
        i.dispatch(message);
    }
    if (i.decoder.broken() && !i.isClosed())
        i.breakDown(i.decoder.tooLarge() ? core::trf("届いたメッセージが大きすぎます (上限 {} MB)", FrameDecoder::kMaxBody >> 20)
                                         : std::string(core::tr("届いたデータの区切りが壊れています")));
}

void Channel::close(std::string reason) {
    const Impl::Busy busy(*impl_);
    impl_->close(std::move(reason));
}

}  // namespace rpc
