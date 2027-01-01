#include "app/test_server.h"

#ifndef PRESTO_TEST_HOOKS

namespace app {

TestServer::~TestServer() = default;
bool TestServer::enabled() { return false; }
bool TestServer::receive(const COPYDATASTRUCT&) { return false; }

}  // namespace app

#else

#include <algorithm>
#include <array>
#include <thread>

#include "app/command_menu.h"
#include "app/media_view.h"
#include "app/tree_drop.h"
#include "core/i18n.h"
#include "core/text.h"
#include "editor/document.h"
#include "editor/sci_impl.h"

namespace app {

namespace {

json::Value problemError(const std::string& text) { return json::Value::makeObject().set("error", text); }

json::Value menuToJson(const std::vector<CommandMenuItem>& items) {
    auto arr = json::Value::makeArray();
    for (const auto& item : items) {
        auto o = json::Value::makeObject();
        o.set("id", item.id).set("text", item.text).set("enabled", item.enabled);
        if (!item.children.empty()) o.set("children", menuToJson(item.children));
        arr.push(std::move(o));
    }
    return arr;
}

std::array<BYTE, 256> keyboard() {
    std::array<BYTE, 256> s{};
    GetKeyboardState(s.data());
    return s;
}

std::optional<Side> parseSide(const std::string& s) {
    if (s == "asm") return Side::Asm;
    if (s == "debug") return Side::Debug;
    if (s == "markdown") return Side::Markdown;
    if (s == "browser") return Side::Browser;
    return std::nullopt;
}

}  // namespace

TestServer::~TestServer() { closeTestWeb(); }

void TestServer::closeTestWeb() {
    if (!testWeb_) return;
    w_.setSide(testWebSide_, nullptr);
    testWeb_.reset();
}

bool TestServer::enabled() { return GetEnvironmentVariableW(L"CPP_EDITOR_TEST", nullptr, 0) > 0; }

bool TestServer::receive(const COPYDATASTRUCT& data) {
    if (data.dwData != 0x43505045) return false;
    json::Value answer;
    keepFocus();
    try {
        answer = run(json::parse({static_cast<const char*>(data.lpData), data.cbData}));
    } catch (const std::exception& e) {
        answer = problemError(e.what());
    }
    noteFocus();
    return core::writeFileAtomic(core::dataDir() / L"test-reply.json", json::dump(answer));
}

void TestServer::reserve(std::function<void()> f) {
    ++pending_;
    w_.post()([this, f = std::move(f)] {
        --pending_;
        keepFocus();
        f();
        noteFocus();
    });
}

void TestServer::noteFocus() {
    if (const HWND f = GetFocus()) focus_ = f;
}

// テスト中に利用者がほかのアプリを使うと、このスレッドのフォーカスは無くなる (GetFocus が nullptr)。
// 前面には出ずに、スレッドの中だけで元の場所へ戻す。利用者が使っているアプリの前面とフォーカスは変わらない
void TestServer::keepFocus() {
    noteFocus();
    if (GetFocus()) return;
    if (const auto* d = ui::activeDialog()) {
        SetFocus(d->hwnd);
        return;
    }
    if (!focus_ || !IsWindow(focus_) || !IsWindowVisible(focus_)) focus_ = w_.welcome_ ? w_.welcome_->hwnd() : w_.editor_->sciHwnd();
    w_.lastFocus_ = focus_;  // ウィンドウが有効になるときの WM_SETFOCUS も、同じ場所を指すように
    SetFocus(focus_);
}

json::Value TestServer::run(const json::Value& r) {
    const std::string op = r["op"].str();
    const auto ok = json::Value::makeObject();
    if (op == "state") return state();
    if (op == "menu") {
        auto unclassified = json::Value::makeArray();
        for (const auto& c : w_.commands_.all())
            if (c.group == Group::None && !c.hidden) unclassified.push(c.id);
        return json::Value::makeObject().set("items", menuToJson(buildMenu(w_.commands_))).set("unclassified", std::move(unclassified));
    }
    if (op == "toolbar") {
        const std::string id = r["id"].str();
        const json::Value list = w_.toolbar_->testState();
        const auto it = std::ranges::find_if(list.array, [&](const json::Value& item) { return item["command"].str() == id; });
        if (it == list.array.end()) return problemError("ツールバーにない: " + id);
        if (!(*it)["enabled"].truthy()) return problemError("ツールバーのボタンが無効: " + id);
        reserve([this, id] { w_.toolbar_->pressCommand(id); });
        return ok;
    }
    if (op == "command") {
        const std::string id = r["id"].str();
        const Command* c = w_.commands_.find(id);
        if (!c) return problemError("コマンドがない: " + id);
        if (c->enabled && !c->enabled()) return problemError("コマンドが無効: " + id);
        reserve([this, id] { w_.commands_.run(id); });
        return ok;
    }
    if (op == "key") {
        const auto chord = ui::parseChord(r["chord"].str());
        if (!chord) return problemError("キーの書き方が違う: " + r["chord"].str());
        reserve([this, k = *chord] { key(k); });
        return ok;
    }
    if (op == "type") {
        type(r["text"].str());
        return ok;
    }
    if (op == "open") {
        const std::filesystem::path file = core::pathFromUtf8(r["path"].str());
        if (!w_.editor_->open(file, r["line"].integer(-1), r["col"].integer(), true) && !hasMediaViewer(mediaKindOf(file))) return problemError("開けない");
        return ok;
    }
    if (op == "text") {
        const editor::Document* d = w_.editor_->active();
        return d ? json::Value::makeObject().set("text", d->text()) : problemError("開いている文書がない");
    }
    if (op == "caret") {
        w_.editor_->setCaret({r["line"].integer(), r["col"].integer()});
        return ok;
    }
    if (op == "point") {
        const HWND h = w_.editor_->sciHwnd();
        const long long p = editor::posOf(h, {r["line"].integer(), r["col"].integer()});
        return json::Value::makeObject()
            .set("x", static_cast<int>(editor::sci(h, SCI_POINTXFROMPOSITION, 0, p)))
            .set("y", static_cast<int>(editor::sci(h, SCI_POINTYFROMPOSITION, 0, p)));
    }
    if (op == "posFromPoint") {
        const HWND h = w_.editor_->sciHwnd();
        const auto x = static_cast<WPARAM>(r["x"].integer());
        const LPARAM y = r["y"].integer();
        const lsp::Pos p = editor::posAt(h, editor::sci(h, SCI_POSITIONFROMPOINT, x, y));
        const LRESULT close = editor::sci(h, SCI_POSITIONFROMPOINTCLOSE, x, y);
        const lsp::Pos cp = close >= 0 ? editor::posAt(h, close) : lsp::Pos{-1, -1};
        return json::Value::makeObject()
            .set("line", p.line).set("col", p.col).set("closeLine", cp.line).set("closeCol", cp.col);
    }
    if (op == "flood") {
        std::thread([post = w_.post(), n = r["count"].integer()] {
            const auto sum = std::make_shared<long long>(0);
            for (int i = 0; i < n; ++i) post([sum, i] { *sum += i; });
        }).detach();
        return ok;
    }
    if (op == "scroll") {
        w_.editor_->scrollTo(r["line"].integer(), false);
        return ok;
    }
    if (op == "choose") {
        const Combo c = r["combo"].str() == "config" ? Combo::Config : Combo::Target;
        return w_.toolbar_->choose(c, r["id"].str()) ? ok : problemError("選べない: " + r["id"].str());
    }
    if (op == "bar") return w_.bar_->press(r["id"].str()) ? ok : problemError("アイコンがない: " + r["id"].str());
    if (op == "panelMenu") {
        const auto items = w_.panel_->moreMenuItems();
        const std::string target = r["run"].str();
        if (!target.empty()) {
            for (const auto& m : items) {
                if (m.text == target) {
                    if (!m.enabled) return problemError("メニュー項目が無効: " + target);
                    if (m.run) reserve(m.run);
                    return ok;
                }
            }
            return problemError("メニュー項目がない: " + target);
        }
        auto arr = json::Value::makeArray();
        for (const auto& m : items)
            if (!m.text.empty()) arr.push(json::Value::makeObject().set("text", m.text).set("enabled", m.enabled));
        return json::Value::makeObject().set("items", std::move(arr));
    }
    if (op == "notice")
        return w_.editor_->pressNotice(r["id"].str(), static_cast<size_t>(r["action"].integer())) ? ok : problemError("帯かボタンがない");
    if (op == "dialog") {
        if (!ui::activeDialog()) return problemError("確認のウィンドウが出ていない");
        reserve([n = r["button"].integer()] {
            if (const auto* d = ui::activeDialog()) PostMessageW(d->hwnd, n < 0 ? WM_CLOSE : WM_COMMAND, n < 0 ? 0 : static_cast<WPARAM>(n), 0);
        });
        return ok;
    }
    if (op == "nextFolderDialog") {
        const std::string p = r["path"].str();
        if (p.empty()) w_.nextTestFolder_.reset();
        else w_.nextTestFolder_ = core::pathFromUtf8(p);
        return ok;
    }
    if (op == "nextSaveDialog") {
        const std::string p = r["path"].str();
        if (p.empty()) w_.nextTestSaveFile_.reset();
        else w_.nextTestSaveFile_ = core::pathFromUtf8(p);
        return ok;
    }
    if (op == "side") {
        const auto s = parseSide(r["select"].str());
        if (!s) return problemError("知らない side: " + r["select"].str());
        if (!w_.editor_->hasToolTab(r["select"].str())) return problemError("登録されていない side: " + r["select"].str());
        w_.showSide(*s, r["focus"].truthy(false));
        return ok;
    }
    if (op == "splitEditor") {
        const std::string d = r["direction"].str("right");
        editor::SplitDirection dir = editor::SplitDirection::Right;
        if (d == "left") dir = editor::SplitDirection::Left;
        else if (d == "up") dir = editor::SplitDirection::Up;
        else if (d == "down") dir = editor::SplitDirection::Down;
        else if (d != "right") return problemError("知らない direction: " + d);
        w_.editor_->splitEditor(dir);
        return ok;
    }
    if (op == "moveTabTo") {
        const std::string tab = r["tab"].str();
        const int group = r["group"].integer(0);
        const std::optional<int> index = r.find("index") && r["index"].isNumber() ? std::optional<int>(r["index"].integer()) : std::nullopt;
        const std::string side = r["side"].str("center");
        const bool copy = r["copy"].truthy(false);
        if (!w_.editor_->moveTabTo(tab, group, index, side, copy)) return problemError("タブを移動できない: " + tab);
        return ok;
    }
    if (op == "dropFiles") {
        std::vector<std::filesystem::path> paths;
        if (const json::Value* arr = r.find("paths"); arr && arr->isArray()) {
            for (const auto& item : arr->array) {
                const std::string s = item.str();
                if (!s.empty()) paths.push_back(core::pathFromUtf8(s));
            }
        }
        const std::string target = r["target"].str("other");
        const bool ctrl = r["ctrl"].truthy(false);
        const bool fromTree = r["fromTree"].truthy(false);
        const bool preview = r["preview"].truthy(false);
        if (target == "tree") {
            const int row = r["row"].integer(-1);
            const auto dir = w_.tree_->dropDirForRow(row);
            const TreeDropKind kind = dir ? decideTreeDrop(paths, *dir, fromTree, ctrl) : TreeDropKind::None;
            if (preview) {
                if (kind == TreeDropKind::None || !dir) w_.tree_->clearDropHighlight();
                else w_.tree_->setDropHighlightForDir(*dir);
                return json::Value::makeObject()
                    .set("effect", kind == TreeDropKind::Move ? "move" : kind == TreeDropKind::Copy ? "copy" : "none")
                    .set("highlight", w_.tree_->dropHighlight());
            }
            if (kind == TreeDropKind::None || !dir) return json::Value::makeObject().set("effect", "none");
            const bool move = kind == TreeDropKind::Move;
            reserve([this, list = std::move(paths), targetDir = *dir, move] { w_.tree_->dropFiles(list, targetDir, move); });
            return json::Value::makeObject().set("effect", move ? "move" : "copy").set("dir", core::pathUtf8(*dir));
        }
        if (target == "editor") {
            std::vector<std::filesystem::path> files;
            std::error_code ec;
            for (const auto& p : paths) {
                if (!p.empty() && !std::filesystem::is_directory(p, ec)) files.push_back(p);
            }
            const float x = static_cast<float>(r["x"].num());
            const float y = static_cast<float>(r["y"].num());
            const editor::DropResult res = files.empty() ? editor::DropResult{} : w_.editor_->previewFileDrop(x, y);
            auto out = json::Value::makeObject()
                           .set("effect", res.valid() ? "copy" : "none")
                           .set("zone", editor::dropZoneName(res.zone))
                           .set("groupId", res.groupId)
                           .set("insertIndex", res.insertIndex);
            if (!preview && res.valid()) {
                POINT screen{w_.editor_->px(x), w_.editor_->px(y)};
                ClientToScreen(w_.editor_->hwnd(), &screen);
                reserve([this, list = std::move(files), screen] { w_.editor_->fileDrop(list, screen); });
            }
            return out;
        }
        if (target == "terminal") {
            if (paths.empty() || !w_.canDropTerminal()) return json::Value::makeObject().set("effect", "none");
            if (!preview) reserve([this, list = std::move(paths)] { w_.dropTerminal(list); });
            return json::Value::makeObject().set("effect", "link");
        }
        if (target == "other") {
            if (fromTree || paths.empty()) return json::Value::makeObject().set("effect", "none");
            if (!preview) reserve([this, list = std::move(paths)] { w_.dropOther(list); });
            return json::Value::makeObject().set("effect", "copy");
        }
        return problemError("知らない target: " + target);
    }
    if (op == "web") return runWeb(r);
    const auto it = w_.testOps_.find(op);
    return it == w_.testOps_.end() ? problemError("知らない op: " + op) : it->second(r);
}

json::Value TestServer::runWeb(const json::Value& r) {
    const std::string action = r["action"].str();
    const auto ok = json::Value::makeObject();
    if (action == "open") {
        closeTestWeb();
        testWebSide_ = parseSide(r["side"].str()).value_or(Side::Browser);
        WebViewOptions opts;
        opts.scriptEnabled = r["script"].truthy(true);
        opts.devToolsEnabled = r["devTools"].truthy(true);
        testWeb_ = std::make_unique<WebView>(w_.sideParent(), w_.post(), opts);
        testWeb_->onKey = [this](const ui::KeyChord& k) { return w_.handleKey(k); };
        webScriptSeq_ = 0;
        webScriptOk_ = false;
        webScriptResult_.clear();
        w_.setSide(testWebSide_, testWeb_.get(), [this] { closeTestWeb(); });
        if (r["html"].isString() && !r["html"].str().empty()) testWeb_->html(r["html"].str());
        else if (r["url"].isString() && !r["url"].str().empty()) testWeb_->navigate(r["url"].str());
        else testWeb_->start();
        return ok;
    }
    if (action == "close") {
        closeTestWeb();
        return ok;
    }
    if (!testWeb_) return problemError("テスト用の WebView が開いていない");
    if (action == "html") {
        testWeb_->html(r["html"].str());
        return ok;
    }
    if (action == "navigate") {
        testWeb_->navigate(r["url"].str());
        return ok;
    }
    if (action == "focus") {
        w_.showSide(testWebSide_, true);
        return ok;
    }
    if (action == "script") {
        const int nextSeq = webScriptSeq_ + 1;
        testWeb_->script(r["code"].str(), [this, nextSeq](bool succeeded, std::string res) {
            webScriptOk_ = succeeded;
            webScriptResult_ = std::move(res);
            webScriptSeq_ = nextSeq;
        });
        return json::Value::makeObject().set("seq", nextSeq);
    }
    if (action == "key") {
        const auto chord = ui::parseChord(r["chord"].str());
        if (!chord) return problemError("キーの書き方が違う: " + r["chord"].str());
        const bool handled = testWeb_->handleAccelerator(*chord);
        return json::Value::makeObject().set("handled", handled);
    }
    return problemError("知らない web action: " + action);
}

// 本物のキーと同じ経路を通す。利用者の実際のキーの状態には触らない (このスレッドの中の状態だけ)
void TestServer::key(const ui::KeyChord& k) {
    auto before = keyboard();
    auto now = before;
    const auto set = [&](int vk, bool down) { now[static_cast<size_t>(vk)] = down ? 0x80 : 0; };
    for (const int vk : {VK_CONTROL, VK_LCONTROL}) set(vk, k.ctrl);
    for (const int vk : {VK_SHIFT, VK_LSHIFT}) set(vk, k.shift);
    for (const int vk : {VK_MENU, VK_LMENU}) set(vk, k.alt);
    for (const int vk : {VK_RCONTROL, VK_RSHIFT, VK_RMENU}) set(vk, false);
    SetKeyboardState(now.data());
    MSG m{};
    m.hwnd = GetFocus();
    if (!m.hwnd) m.hwnd = w_.hwnd_;
    m.message = k.alt || k.vk == VK_F10 ? WM_SYSKEYDOWN : WM_KEYDOWN;
    m.wParam = k.vk;
    m.lParam = 1 | static_cast<LPARAM>(MapVirtualKeyW(k.vk, MAPVK_VK_TO_VSC)) << 16 | (k.alt ? 1 << 29 : 0);
    w_.consumed_ = false;
    const Command* c = w_.matchKey(m);
    if (!c && !w_.consumed_) {
        // WebView のページにフォーカスがあると、GetFocus はブラウザーのプロセスのウィンドウを返す。
        // それを DispatchMessage に渡すと落ちるので、相手のキューへ送る (本物のキーは、このスレッドのウィンドウにしか来ない)
        if (GetWindowThreadProcessId(m.hwnd, nullptr) != GetCurrentThreadId()) {
            PostMessageW(m.hwnd, m.message, m.wParam, m.lParam);
        } else {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    SetKeyboardState(before.data());
    if (c) w_.commands_.run(std::string(c->id));  // 確認のウィンドウを出すことがあるので、修飾キーを戻してから動かす
}

void TestServer::type(const std::string& text) {
    for (const wchar_t c : core::toWide(text)) {
        if (c != L'\n') {
            SendMessageW(GetFocus(), WM_CHAR, c, 1);
            continue;
        }
        key({VK_RETURN});
        MSG m;  // TranslateMessage が積んだ文字を、次の文字より先に届ける
        while (PeekMessageW(&m, GetFocus(), WM_CHAR, WM_CHAR, PM_REMOVE)) DispatchMessageW(&m);
    }
}

json::Value TestServer::state() {
    auto s = json::Value::makeObject();
    wchar_t title[512] = L"";
    GetWindowTextW(w_.hwnd_, title, 512);
    s.set("pending", pending_).set("startupMs", w_.startupMs_).set("root", core::pathUtf8(w_.target_.root));
    s.set("language", core::languageCode(core::language()));
    const DiscordSnapshot ds = w_.discord_ ? w_.discord_->snapshot() : DiscordSnapshot{w_.discordMode_, false, {}};
    s.set("discord", json::Value::makeObject().set("mode", discordModeName(ds.mode)).set("connected", ds.connected).set("sent", ds.sent));
    s.set("title", core::toUtf8(title)).set("focus", w_.focusName());
    w_.editor_->fillTestState(s);
    s.set("left", w_.activeLeft()).set("leftPanels", w_.left_->testState()).set("bar", w_.bar_->testState());
    const std::string activeSideId = w_.editor_->activeToolTab();
    auto sideTabs = json::Value::makeArray();
    for (const char* id : {"asm", "debug", "markdown", "browser"}) {
        if (w_.editor_->hasToolTab(id)) {
            auto o = json::Value::makeObject();
            o.set("id", id).set("visible", w_.editor_->isToolTabVisible(id));
            sideTabs.push(std::move(o));
        }
    }
    auto sideHost = json::Value::makeObject();
    const bool hasManySide = sideTabs.array.size() >= 2;
    sideHost.set("current", activeSideId).set("tabs", std::move(sideTabs)).set("tabBar", hasManySide);
    s.set("panel", w_.activePanel()).set("panels", w_.panel_->testState()).set("panelMaximized", w_.panelMaximized_)
        .set("side", activeSideId).set("sideHost", std::move(sideHost));
    auto web = json::Value::makeObject();
    web.set("open", testWeb_ != nullptr)
        .set("ready", testWeb_ ? testWeb_->ready() : false)
        .set("failed", testWeb_ ? testWeb_->failed() : false)
        .set("title", testWeb_ ? testWeb_->title() : std::string())
        .set("url", testWeb_ ? testWeb_->url() : std::string())
        .set("error", testWeb_ ? testWeb_->errorText() : std::string())
        .set("scriptSeq", webScriptSeq_)
        .set("scriptOk", webScriptOk_)
        .set("scriptResult", webScriptResult_);
    s.set("web", std::move(web));
    const auto rectOf = [&](const ui::Widget& x) {
        RECT r{};
        GetWindowRect(x.hwnd(), &r);
        MapWindowPoints(nullptr, w_.hwnd_, reinterpret_cast<LPPOINT>(&r), 2);
        return json::Value::makeObject().set("visible", x.visible()).set("hwnd", static_cast<long long>(reinterpret_cast<uintptr_t>(x.hwnd())))
            .set("x", static_cast<int>(r.left)).set("y", static_cast<int>(r.top))
            .set("w", static_cast<int>(r.right - r.left)).set("h", static_cast<int>(r.bottom - r.top));
    };
    const auto gripOf = [](const RECT& r) {
        return json::Value::makeObject().set("x", static_cast<int>(r.left)).set("y", static_cast<int>(r.top))
            .set("w", static_cast<int>(r.right - r.left)).set("h", static_cast<int>(r.bottom - r.top));
    };
    auto rects = json::Value::makeObject();
    rects.set("toolbar", rectOf(*w_.toolbar_)).set("bar", rectOf(*w_.bar_)).set("left", rectOf(*w_.left_))
        .set("editor", rectOf(*w_.editor_)).set("panel", rectOf(*w_.panel_)).set("status", rectOf(*w_.status_))
        .set("treeGrip", gripOf(w_.treeGrip_)).set("panelGrip", gripOf(w_.panelGrip_));
    s.set("rects", std::move(rects));
    const auto combo = [&](Combo c) {
        auto ids = json::Value::makeArray();
        for (const auto& i : w_.toolbar_->choices(c))
            if (i.selectable) ids.push(i.id);
        return json::Value::makeObject().set("items", std::move(ids)).set("selected", w_.toolbar_->selected(c));
    };
    s.set("config", combo(Combo::Config)).set("target", combo(Combo::Target)).set("status", w_.status_->testState());
    s.set("toolbar", w_.toolbar_->testState());
    auto busy = json::Value::makeArray();
    for (const auto& id : w_.toolbar_->busyCommands()) busy.push(id);
    s.set("busyCommands", std::move(busy));
    auto problems = json::Value::makeArray();
    for (const auto& p : w_.problems()) {
        auto o = json::Value::makeObject();
        o.set("title", p.title).set("detail", p.detail).set("fix", p.fix);
        problems.push(std::move(o));
    }
    s.set("problems", std::move(problems));
    json::Value dialog, pick;
    if (const auto* d = ui::activeDialog()) {
        auto buttons = json::Value::makeArray();
        for (const auto& b : d->buttons) buttons.push(b);
        dialog.set("title", d->title).set("detail", d->detail).set("buttons", std::move(buttons));
    }
    if (const auto p = ui::activePick()) {
        auto visible = json::Value::makeArray();
        for (const auto& v : p->visible) visible.push(v);
        pick.set("query", p->query).set("visible", std::move(visible)).set("selected", p->selected);
    }
    s.set("dialog", std::move(dialog)).set("pick", std::move(pick)).set("tip", ui::activeTip());
    s.set("tree", w_.tree_->testState())
        .set("treeMarks", w_.tree_->testMarks())
        .set("treeDropHighlight", w_.tree_->dropHighlight())
        .set("welcome", w_.welcome_ != nullptr);
    if (w_.welcome_) s.set("welcomeState", w_.welcome_->testState());
    for (const auto& [key, f] : w_.testStates_) s.set(key, f());
    return s;
}

}  // namespace app

#endif  // PRESTO_TEST_HOOKS
