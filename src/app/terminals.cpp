#include "app/terminals.h"

#include <algorithm>
#include <utility>

#include "app/browser_service.h"
#include "core/i18n.h"
#include "core/text.h"
#include "ui/controls.h"

namespace app {

namespace theme = ui::theme;

namespace {

constexpr float kListWidth = 180.0f;
constexpr float kRowH = 26.0f;
constexpr float kTopPad = 4.0f;
constexpr float kRowInsetX = 4.0f;
constexpr float kCloseBtnSize = 20.0f;

// シェルが付ける題は、実行ファイルやフォルダの長いパスのことが多い
std::string shortTitle(std::string title) {
    if (title.size() > 2 && title[1] == ':' && title.find('\\') != std::string::npos) {
        while (title.ends_with('\\')) title.pop_back();
        title.erase(0, title.find_last_of('\\') + 1);
        if (title.size() > 4 && _stricmp(title.c_str() + title.size() - 4, ".exe") == 0) title.resize(title.size() - 4);
    }
    constexpr size_t kMaxChars = 24;
    size_t chars = 0;
    for (size_t i = 0; i < title.size(); ++i) {
        if ((static_cast<unsigned char>(title[i]) & 0xC0) == 0x80 || chars++ < kMaxChars) continue;
        title.resize(i);
        title += "…";
        break;
    }
    return title;
}

}  // namespace

// ---- 右に出すターミナル一覧 ----

class Terminals::ListWidget final : public ui::Widget {
public:
    struct Row {
        std::string id;
        std::string title;
        bool failed = false;
    };

    explicit ListWidget(HWND parent) : Widget(parent, {.focusable = true, .vscroll = true}) {}

    std::function<void(const std::string& id, bool focusView)> onSelect;
    std::function<void(const std::string& id)> onClose;
    std::function<void()> onFocusActive;

    void setRows(std::vector<Row> rows, std::string activeId) {
        rows_ = std::move(rows);
        activeId_ = std::move(activeId);
        if (hoverRow_ >= static_cast<int>(rows_.size())) {
            hoverRow_ = -1;
            hoverClose_ = false;
        }
        if (downCloseRow_ >= static_cast<int>(rows_.size())) downCloseRow_ = -1;
        updateScroll();
        invalidate();
    }

    json::Value testRows() const {
        auto arr = json::Value::makeArray();
        const ui::Rect r = client();
        const float scroll = scrollPos();
        for (size_t i = 0; i < rows_.size(); ++i) {
            const float y = kTopPad + static_cast<float>(i) * kRowH - scroll;
            const ui::Rect close = closeRect(y, r.w);
            const float bodyCenterX = kRowInsetX + std::max(close.x - kRowInsetX, 20.0f) / 2.0f;
            const float centerY = y + kRowH / 2.0f;
            auto o = json::Value::makeObject();
            o.set("id", rows_[i].id)
                .set("title", rows_[i].title)
                .set("failed", rows_[i].failed)
                .set("x", px(bodyCenterX))
                .set("y", px(centerY))
                .set("closeX", px(close.x + close.w / 2.0f))
                .set("closeY", px(close.y + close.h / 2.0f));
            arr.push(std::move(o));
        }
        return arr;
    }

protected:
    void layout() override {
        updateScroll();
        invalidate();
    }

    void scrolled() override { invalidate(); }

    void paint(ui::Canvas& c) override {
        const ui::Rect r = client();
        c.fill(r, theme::panelBg);
        c.line(0.5f, 0.0f, 0.5f, r.h, theme::border);
        const float scroll = scrollPos();
        for (size_t i = 0; i < rows_.size(); ++i) {
            const float y = kTopPad + static_cast<float>(i) * kRowH - scroll;
            if (y + kRowH < 0.0f || y > r.h) continue;
            const Row& item = rows_[i];
            const bool active = item.id == activeId_;
            const bool over = hoverRow_ == static_cast<int>(i);
            const ui::Rect row{kRowInsetX + 1.0f, y, std::max(r.w - kRowInsetX * 2.0f - 1.0f, 0.0f), kRowH};
            if (active) c.fill(row, theme::selection, 4.0f);
            else if (over) c.fill(row, theme::hover, 4.0f);

            const ui::Color iconFg = active || over ? theme::text : theme::textDim;
            c.icon(ui::Icon::Terminal, {row.x + 6.0f, y, 16.0f, kRowH}, iconFg, 13.0f);

            float right = row.x + row.w - 4.0f;
            if (over) {
                const ui::Rect close = closeRect(y, r.w);
                if (hoverClose_) c.fill(close, active ? theme::selectionInactive : theme::border, 3.0f);
                c.icon(ui::Icon::Close, close, hoverClose_ ? theme::text : theme::textDim, 9.0f);
                right = close.x - 2.0f;
            }
            if (item.failed) {
                c.icon(ui::Icon::Warning, {right - 16.0f, y, 16.0f, kRowH}, theme::warning, 12.0f);
                right -= 18.0f;
            }

            const float textX = row.x + 26.0f;
            const float textW = std::max(right - textX - 2.0f, 0.0f);
            c.text(item.title, {textX, y, textW, kRowH}, active ? theme::text : theme::tabTextInactive);
        }
    }

    void mouse(const ui::MouseEvent& e) override {
        using Kind = ui::MouseEvent::Kind;
        using Button = ui::MouseEvent::Button;
        if (e.kind == Kind::Wheel) {
            setScroll(contentHeight(), client().h, scrollPos() - e.wheel * kRowH);
            invalidate();
            return;
        }
        const Hit h = e.kind == Kind::Leave ? Hit{} : hit(e.x, e.y);
        if (h.row != hoverRow_ || h.close != hoverClose_) {
            hoverRow_ = h.row;
            hoverClose_ = h.close;
            invalidate();
        }
        if (e.kind == Kind::Down && e.button == Button::Left) {
            if (h.row >= 0 && static_cast<size_t>(h.row) < rows_.size()) {
                if (h.close) {
                    downCloseRow_ = h.row;
                } else {
                    downCloseRow_ = -1;
                    const std::string id = rows_[static_cast<size_t>(h.row)].id;
                    if (onSelect) onSelect(id, true);
                }
            } else {
                downCloseRow_ = -1;
            }
        } else if (e.kind == Kind::Up && e.button == Button::Left) {
            const int downClose = std::exchange(downCloseRow_, -1);
            if (h.row >= 0 && static_cast<size_t>(h.row) < rows_.size() && h.close && (downClose == h.row || downClose == -1)) {
                const std::string id = rows_[static_cast<size_t>(h.row)].id;
                if (onClose) onClose(id);
            }
        } else if (e.kind == Kind::Up && e.button == Button::Middle) {
            if (h.row >= 0 && static_cast<size_t>(h.row) < rows_.size()) {
                const std::string id = rows_[static_cast<size_t>(h.row)].id;
                if (onClose) onClose(id);
            }
        } else if (e.kind == Kind::Up && e.button == Button::Right) {
            if (h.row >= 0 && static_cast<size_t>(h.row) < rows_.size()) {
                const std::string id = rows_[static_cast<size_t>(h.row)].id;
                POINT p{px(e.x), px(e.y)};
                ClientToScreen(hwnd(), &p);
                ui::popupMenu(GetAncestor(hwnd(), GA_ROOT), p, {{core::tr("ターミナルの強制終了"), [this, id] {
                    if (onClose) onClose(id);
                }, true}});
            }
        }
    }

    bool key(const ui::KeyChord& k) override {
        if (rows_.empty() || k.ctrl || k.shift || k.alt) return false;
        if (k.vk == VK_UP || k.vk == VK_DOWN) {
            const auto it = std::ranges::find_if(rows_, [&](const Row& r) { return r.id == activeId_; });
            const int n = static_cast<int>(rows_.size());
            const int cur = it == rows_.end() ? 0 : static_cast<int>(it - rows_.begin());
            const int next = (cur + (k.vk == VK_DOWN ? 1 : -1) + n) % n;
            const std::string id = rows_[static_cast<size_t>(next)].id;
            if (onSelect) onSelect(id, false);
            return true;
        }
        if (k.vk == VK_RETURN) {
            if (onFocusActive) onFocusActive();
            return true;
        }
        if (k.vk == VK_DELETE && !activeId_.empty()) {
            const std::string id = activeId_;
            if (onClose) onClose(id);
            return true;
        }
        return false;
    }

private:
    struct Hit {
        int row = -1;
        bool close = false;
    };

    static ui::Rect closeRect(float rowY, float width) {
        const float right = width - kRowInsetX - 4.0f;
        return {std::max(right - kCloseBtnSize, 0.0f), rowY + (kRowH - kCloseBtnSize) / 2.0f, kCloseBtnSize, kCloseBtnSize};
    }

    float contentHeight() const { return kTopPad * 2.0f + static_cast<float>(rows_.size()) * kRowH; }

    void updateScroll() { setScroll(contentHeight(), client().h, scrollPos()); }

    Hit hit(float x, float y) const {
        if (x < 1.0f || y < kTopPad) return {};
        const int idx = static_cast<int>((y + scrollPos() - kTopPad) / kRowH);
        if (idx < 0 || static_cast<size_t>(idx) >= rows_.size()) return {};
        const float rowY = kTopPad + static_cast<float>(idx) * kRowH - scrollPos();
        const ui::Rect close = closeRect(rowY, client().w);
        return {idx, close.contains(x, y)};
    }

    std::vector<Row> rows_;
    std::string activeId_;
    int hoverRow_ = -1;
    bool hoverClose_ = false;
    int downCloseRow_ = -1;
};

// ---- ターミナル本体と右の一覧をまとめる入れ物 ----

class Terminals::Container final : public ui::Widget {
public:
    Container(HWND parent, Terminals& owner) : Widget(parent), owner_(owner), list_(hwnd()) {
        list_.show(false);
        list_.onSelect = [&owner](const std::string& id, bool focusView) { owner.activate(id, focusView); };
        list_.onClose = [&owner](const std::string& id) { owner.close(id); };
        list_.onFocusActive = [&owner] {
            if (const Tab* t = owner.active()) SetFocus(t->view->hwnd());
        };
    }

    ListWidget& list() { return list_; }
    const ListWidget& list() const { return list_; }

    void syncLayout() { layout(); }

protected:
    void paint(ui::Canvas& c) override { c.fill(client(), theme::editorBg); }

    void layout() override {
        RECT rc{};
        GetClientRect(hwnd(), &rc);
        const bool showList = owner_.tabs_.size() >= 2;
        const int listW = showList ? std::min(px(kListWidth), std::max(static_cast<int>(rc.right) / 2, 0)) : 0;
        const int termW = std::max(static_cast<int>(rc.right) - listW, 0);
        const int h = std::max(static_cast<int>(rc.bottom), 0);

        for (const auto& t : owner_.tabs_) {
            const bool isActive = t->id == owner_.activeId_;
            if (isActive) {
                if (termW > 0 && h > 0) SetWindowPos(t->view->hwnd(), nullptr, 0, 0, termW, h, SWP_NOZORDER | SWP_NOACTIVATE);
                ShowWindow(t->view->hwnd(), SW_SHOWNA);
            } else {
                ShowWindow(t->view->hwnd(), SW_HIDE);
            }
        }
        if (showList) {
            list_.setBounds({termW, 0, rc.right, rc.bottom});
            if (!list_.visible()) list_.show(true);
        } else {
            if (list_.visible()) list_.show(false);
        }
    }

private:
    Terminals& owner_;
    ListWidget list_;
};

// ---- 共通コールバック ----

std::function<bool(UINT, bool, bool, bool)> terminalKeyFilter(Shell& shell) {
    return [&shell](UINT vk, bool ctrl, bool shift, bool alt) {
        const Command* c = shell.commands().match({vk, ctrl, shift, alt}, Focus::Terminal);
        return c && shell.commands().run(std::string(c->id));
    };
}

std::function<void(std::filesystem::path, int, int)> terminalOpenFile(Shell& shell) {
    return [&shell](std::filesystem::path file, int line, int col) { shell.editor().open(file, std::max(line - 1, 0), std::max(col - 1, 0)); };
}

std::function<void(std::string)> terminalOpenUrl(Shell& shell) {
    return [&shell](std::string url) {
        if (shell.browser) shell.browser->navigate(url);
    };
}

// ---- Terminals ----

Terminals::Terminals(Shell& shell) : shell_(shell), container_(std::make_unique<Container>(shell.panelParent(), *this)) {
    Panel p;
    p.id = "terminal";
    p.title = core::tr("ターミナル");
    p.order = 40;
    p.hwnd = container_->hwnd();
    p.focus = [this] {
        if (Tab* t = ensureFirst()) {
            if (activeId_.empty()) activeId_ = t->id;
            syncUi();
            if (const Tab* a = active()) SetFocus(a->view->hwnd());
        }
    };
    p.menu = [this] {
        std::vector<ui::MenuItem> items;
        if (const Tab* a = active()) {
            const std::string id = a->id;
            items.push_back({core::tr("ターミナルの強制終了"), [this, id] { close(id); }, true});
        }
        return items;
    };
    shell_.addPanel(std::move(p));
    shell_.terminal = this;
    shell_.panelShown.connect([this](std::string id) { onPanelShown(id); });
}

Terminals::~Terminals() {
    if (shell_.terminal == this) shell_.terminal = nullptr;
    tabs_.clear();
    container_.reset();
}

Terminals::Tab* Terminals::ensureFirst() {
    autoStarted_ = true;
    if (!tabs_.empty()) return active() ? active() : tabs_.front().get();
    return startTab("terminal:1", false);
}

void Terminals::onPanelShown(const std::string& id) {
    if (shell_.root().empty()) return;
    if (!autoStarted_) {
        autoStarted_ = true;
        if (tabs_.empty()) ensureFirst();
        return;
    }
    if (id == "terminal" && tabs_.empty()) ensureFirst();
}

void Terminals::addCommands() {
    const auto add = [this](const char* id, const char* title, const char* key, std::function<void()> run, std::function<bool()> enabled = {}) {
        shell_.commands().add({id, title, {key}, std::move(run), std::move(enabled), true, Focus::Other, Group::View});
    };
    add("terminal.focus", core::tr("ターミナル"), "Alt+F12", [this] { toggle(); });
    add("terminal.new", core::tr("新しいターミナル"), "Ctrl+Shift+T", [this] { createDefault(); });
    add("terminal.close", core::tr("ターミナルの強制終了"), "Ctrl+F4", [this] {
        if (const Tab* t = focused()) close(std::string(t->id));
    }, [this] { return focused() != nullptr; });
}

Terminals::Tab* Terminals::find(const std::string& id) {
    const auto it = std::ranges::find_if(tabs_, [&](const auto& t) { return t->id == id; });
    return it == tabs_.end() ? nullptr : it->get();
}

const Terminals::Tab* Terminals::find(const std::string& id) const {
    const auto it = std::ranges::find_if(tabs_, [&](const auto& t) { return t->id == id; });
    return it == tabs_.end() ? nullptr : it->get();
}

Terminals::Tab* Terminals::active() { return find(activeId_); }
const Terminals::Tab* Terminals::active() const { return find(activeId_); }

Terminals::Tab* Terminals::focused() {
    const HWND f = GetFocus();
    if (!f) return nullptr;
    for (const auto& t : tabs_)
        if (t->view->hwnd() == f) return t.get();
    if (container_ && container_->focused()) return active();
    return nullptr;
}

Terminals::Tab* Terminals::startTab(const std::string& id,
                                    bool showAndFocus,
                                    std::string title,
                                    const std::filesystem::path& cwd,
                                    std::string command,
                                    std::vector<std::pair<std::string, std::string>> extraEnv) {
    auto tab = std::make_unique<Tab>();
    tab->id = id;
    tab->titleLocked = !title.empty();
    tab->title = title.empty() ? core::tr("ターミナル") : std::move(title);
    tab->pendingCommand = std::move(command);
    terminal::Events e;
    e.onTitle = [this, id](std::string newTitle) {
        Tab* t = find(id);
        if (!t || t->titleLocked) return;
        newTitle = shortTitle(std::move(newTitle));
        if (newTitle.empty()) return;
        t->title = newTitle;
        syncUi();
    };
    e.onOutput = [this, id] {
        Tab* t = find(id);
        if (!t) return;
        t->lastOutputAt = GetTickCount64();
        if (!t->pendingCommand.empty() && t->commandTimer) {
            t->commandTimer->start(300);  // 出力が落ち着くまで延ばす
        }
        output(id);
    };
    e.onExit = [this, id](int code) { exited(id, code); };
    e.filterKey = terminalKeyFilter(shell_);
    e.onOpenFile = terminalOpenFile(shell_);
    e.onOpenUrl = terminalOpenUrl(shell_);
    tab->view = terminal::View::create(container_->hwnd(), {}, shell_.post(), std::move(e));
    if (!tab->view) {
        shell_.editor().showNotice({"terminal", core::tr("ターミナルの画面を作れません。ほかのウィンドウを閉じてから、もう一度試してください"), ui::theme::error, {}, nullptr});
        return nullptr;
    }
    if (!tab->pendingCommand.empty()) {
        tab->commandTimer = std::make_unique<Timer>([this, id] { flushPendingCommand(id); });
    }
    Tab& t = *tabs_.emplace_back(std::move(tab));
    if (showAndFocus || activeId_.empty()) activeId_ = id;
    if (showAndFocus) shell_.showPanel("terminal", false);  // 大きさが決まってから始める
    syncUi();

    const project::Project* project = shell_.project();
    core::Environment env = project ? project->environment() : core::currentEnvironment();
    for (const auto& [k, v] : shell_.extraTerminalEnv()) {
        env[core::toWide(k)] = core::toWide(v);
    }
    for (const auto& [k, v] : extraEnv) {
        env[core::toWide(k)] = core::toWide(v);
    }
    const std::filesystem::path targetCwd = cwd.empty() ? shell_.root() : cwd;
    std::string error;
    t.startedAt = GetTickCount64();
    t.lastOutputAt = t.startedAt;
    if (!t.view->start(terminal::defaultShell(env, targetCwd), &error)) {
        t.failed = true;
        t.pendingCommand.clear();
        t.commandTimer.reset();
        t.view->print("\x1b[91m" + core::trf("シェルを始められません: {}", error) + "\x1b[0m\r\n" +
                      std::string(core::tr("PowerShell が入っているか確かめてください。")) + "\r\n");
        syncUi();
    } else if (t.commandTimer) {
        t.commandTimer->start(1200);  // 最初の出力が来ない場合の保険
    }
    if (showAndFocus) SetFocus(t.view->hwnd());
    return &t;
}

void Terminals::flushPendingCommand(const std::string& id) {
    // タイマーの呼び出しの中なので、commandTimer は消さない (呼び出し中の関数を壊す)
    Tab* t = find(id);
    if (!t || t->pendingCommand.empty() || !t->view) return;
    // シェルの入力の準備 (PowerShell の PSReadLine) が終わる前に送ると、文字が捨てられる。
    // 最後の行がプロンプト (> $ #) で終わるまで待つ。15 秒待っても出なければ、そのまま送る
    const ULONGLONG now = GetTickCount64();
    const bool timedOut = now - t->startedAt > 15000;
    if (!timedOut) {
        std::string tail = tailText(id, 3);
        while (!tail.empty() && (tail.back() == ' ' || tail.back() == '\n' || tail.back() == '\r')) tail.pop_back();
        const bool prompt = !tail.empty() && (tail.back() == '>' || tail.back() == '$' || tail.back() == '#');
        if (!t->view->running() || !prompt || now - t->lastOutputAt < 300) {
            if (t->commandTimer) t->commandTimer->start(300);
            return;
        }
    }
    const std::string cmd = std::exchange(t->pendingCommand, {});
    send(id, cmd, true);
}

std::string Terminals::create(std::string title,
                              const std::filesystem::path& cwd,
                              std::string command,
                              std::vector<std::pair<std::string, std::string>> extraEnv,
                              bool showAndFocus) {
    autoStarted_ = true;
    const std::string id = tabs_.empty() ? std::string("terminal:1") : ("terminal:" + std::to_string(++number_));
    Tab* t = startTab(id, showAndFocus, std::move(title), cwd, std::move(command), std::move(extraEnv));
    return t ? t->id : std::string();
}

void Terminals::createDefault() {
    if (tabs_.empty()) {
        autoStarted_ = true;
        startTab("terminal:1", true);
        return;
    }
    startTab("terminal:" + std::to_string(++number_), true);
}

void Terminals::toggle() {
    if (focused()) {
        shell_.commands().run("view.editor");
        return;
    }
    shell_.showPanel("terminal", true);
}

void Terminals::activate(const std::string& id, bool focusView) {
    Tab* t = find(id);
    if (!t) return;
    activeId_ = id;
    if (shell_.activePanel() != "terminal") shell_.showPanel("terminal", false);
    syncUi();
    if (focusView) SetFocus(t->view->hwnd());
}

void Terminals::close(const std::string& id) {
    const auto it = std::ranges::find_if(tabs_, [&](const auto& t) { return t->id == id; });
    if (it == tabs_.end()) return;
    const size_t index = static_cast<size_t>(it - tabs_.begin());
    const bool wasActive = activeId_ == id;
    const bool wasPanelActive = shell_.activePanel() == "terminal";
    const bool hadFocus = container_->focused();
    const auto tab = std::move(*it);  // 外してから片付ける。途中で呼び戻されても二重にならない
    tabs_.erase(it);
    const bool notifyClosed = !std::exchange(tab->closedNotified, true);
    if (tabs_.empty()) {
        activeId_.clear();
        number_ = 1;
        syncUi();
        if (wasPanelActive) shell_.hidePanel();
    } else {
        if (wasActive) activeId_ = tabs_[std::min(index, tabs_.size() - 1)]->id;
        syncUi();
        if (wasActive && hadFocus) {
            if (const Tab* next = active()) SetFocus(next->view->hwnd());
        }
    }
    if (notifyClosed) closed(id);
}

bool Terminals::send(const std::string& id, std::string_view text, bool pressEnter) {
    Tab* t = find(id);
    if (!t || !t->view || !t->view->running()) return false;
    if (!text.empty()) t->view->pasteText(text);
    if (pressEnter) t->view->sendText("\r");
    return true;
}

bool Terminals::activeRunning() const {
    const Tab* t = active();
    return t && t->view && t->view->running();
}

bool Terminals::pasteActive(std::string_view text) {
    Tab* t = active();
    if (!t || !t->view || !t->view->running()) return false;
    if (!text.empty()) t->view->pasteText(text);
    return true;
}

bool Terminals::alive(const std::string& id) const {
    const Tab* t = find(id);
    return t && t->view && t->view->running();
}

uint64_t Terminals::lastOutputMs(const std::string& id) const {
    const Tab* t = find(id);
    return t ? t->lastOutputAt : 0;
}

std::string Terminals::tailText(const std::string& id, int maxLines) const {
    const Tab* t = find(id);
    if (!t || !t->view || maxLines <= 0) return {};
    const std::string all = t->view->text();
    if (all.empty()) return {};
    std::vector<std::string_view> lines;
    size_t pos = 0;
    while (pos <= all.size()) {
        const size_t nl = all.find('\n', pos);
        if (nl == std::string::npos) {
            lines.push_back(std::string_view(all).substr(pos));
            break;
        }
        lines.push_back(std::string_view(all).substr(pos, nl - pos));
        pos = nl + 1;
    }
    while (!lines.empty() && lines.back().empty()) lines.pop_back();
    const size_t start = lines.size() > static_cast<size_t>(maxLines) ? lines.size() - static_cast<size_t>(maxLines) : 0;
    std::string out;
    for (size_t i = start; i < lines.size(); ++i) {
        if (i > start) out += '\n';
        out += lines[i];
    }
    return out;
}

void Terminals::exited(const std::string& id, int code) {
    Tab* t = find(id);
    if (!t) return;
    // 始まってすぐの失敗は、理由が読めるように残す
    if (code != 0 && GetTickCount64() - t->startedAt < 3000) {
        t->failed = true;
        t->pendingCommand.clear();
        t->commandTimer.reset();
        t->view->print("\r\n\x1b[91m" + core::trf("シェルは終了コード {} で終了しました", code) + "\x1b[0m\r\n");
        syncUi();
        if (!std::exchange(t->closedNotified, true)) closed(id);
    } else {
        close(id);
    }
}

void Terminals::syncUi() {
    const std::string badge = tabs_.size() >= 2 ? std::to_string(tabs_.size()) : std::string();
    shell_.setPanelTitle("terminal", core::tr("ターミナル"), badge);
    std::vector<ListWidget::Row> rows;
    rows.reserve(tabs_.size());
    for (const auto& t : tabs_) rows.push_back({t->id, t->title, t->failed});
    container_->list().setRows(std::move(rows), activeId_);
    container_->syncLayout();
}

json::Value Terminals::testState() const {
    auto list = json::Value::makeArray();
    for (const auto& t : tabs_)
        list.push(json::Value::makeObject().set("id", t->id).set("title", t->title).set("running", t->view->running()).set("mouse", t->view->mouseReporting()).set("text", t->view->text()));
    return list;
}

json::Value Terminals::testUiState() const {
    auto o = json::Value::makeObject();
    const ListWidget& list = container_->list();
    o.set("active", activeId_)
        .set("listVisible", list.visible())
        .set("hwnd", static_cast<long long>(reinterpret_cast<uintptr_t>(list.hwnd())))
        .set("rows", list.testRows());
    return o;
}

}  // namespace app
