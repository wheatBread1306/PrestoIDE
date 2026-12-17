#include "app/debug_tree.h"

#include <algorithm>
#include <array>

#include "app/debug_text.h"
#include "core/i18n.h"

namespace app {

namespace theme = ui::theme;
using Kind = DebugNode::Kind;

namespace {

constexpr const char* kWatches = "Watches";
constexpr const char* kRegisters = "Registers";
constexpr const char* kGeneral = "Registers\x1fGeneral Purpose Registers";
constexpr size_t kValueBytes = 240;

const char* titleOf(const std::string& scope) {
    if (scope == "Locals") return core::tr("ローカル変数");
    if (scope == "Registers") return core::tr("レジスタ");
    if (scope == "Statics") return core::tr("静的変数");
    if (scope == "Globals") return core::tr("グローバル変数");
    if (scope == "Watches") return core::tr("ウォッチ式");
    return nullptr;
}
int orderOf(const std::string& scope) {
    static constexpr std::array order{"Locals", "Watches", "Registers", "Statics", "Globals"};
    return static_cast<int>(std::ranges::find(order, scope) - order.begin());
}

}  // namespace

DebugTree::DebugTree() : open_{"Locals", kWatches} { buildWatches(); }

// ---- 読み込み ----

void DebugTree::show(dap::Debugger& session, int frameId, std::string frameKey) {
    session_ = &session;
    frame_ = frameId;
    frameKey_ = std::move(frameKey);
    paused_ = false;
    reload();
}

void DebugTree::nextStop() {
    for (auto& [key, value] : now_) last_.insert_or_assign(key, std::move(value));
    now_.clear();
}

void DebugTree::refresh() {
    if (session_ && !paused_) reload();
}

void DebugTree::running() {
    ++epoch_;
    paused_ = true;
}

void DebugTree::end() {
    ++epoch_;
    paused_ = true;
    session_ = nullptr;
    roots_.clear();
    last_.clear();
    now_.clear();
    buildWatches();
    rebuild();
}

void DebugTree::reload() {
    const unsigned epoch = ++epoch_;
    session_->scopes(frame_, [this, epoch](const std::vector<dap::Scope>& list) {
        if (epoch == epoch_) scopes(list);
    });
}

void DebugTree::scopes(const std::vector<dap::Scope>& list) {
    std::vector<std::unique_ptr<DebugNode>> next;
    const auto take = [&](const std::string& path, const std::string& name) {
        const auto it = std::ranges::find_if(roots_, [&](const auto& n) { return n && n->path == path; });
        if (it != roots_.end()) return std::move(*it);
        auto made = std::make_unique<DebugNode>();
        made->kind = Kind::Scope;
        made->name = name;
        made->path = path;
        return made;
    };
    std::map<std::string, int> seen;
    for (const auto& s : list) {
        std::string path = s.name;
        if (const int n = ++seen[s.name]; n > 1) path += "\x1e" + std::to_string(n);
        auto node = take(path, s.name);
        node->reference = s.reference;
        node->epoch = epoch_;
        next.push_back(std::move(node));
    }
    if (open_.contains("Locals")) {
        for (size_t i = 0; i < list.size(); ++i) {
            const auto& s = list[i];
            if (s.expensive || s.name == kRegisters || s.name == "Statics" || s.name == "Globals") continue;
            if (autoOpened_.insert(next[i]->path).second) open_.insert(next[i]->path);
        }
    }
    if (auto w = take(kWatches, kWatches); w->kind == Kind::Watches) next.push_back(std::move(w));
    std::ranges::stable_sort(next, {}, [](const auto& n) { return orderOf(n->name); });
    roots_ = std::move(next);
    for (const auto& n : roots_) {
        if (n->kind == Kind::Watches) {
            for (const auto& w : n->children) evaluate(*w);
        } else if (open_.contains(n->path)) {
            load(*n);
        } else {
            n->children.clear();
        }
    }
    rebuild();
}

void DebugTree::load(DebugNode& n) {
    if (!live(n) || n.reference == 0 || n.asked == epoch_) return;
    n.asked = epoch_;
    session_->variables(n.reference, [this, epoch = epoch_, path = n.path](std::vector<dap::Variable> list) {
        if (epoch != epoch_) return;
        DebugNode* target = find(path);
        if (!target) return;
        assign(*target, std::move(list));
        rebuild();
    });
}

void DebugTree::assign(DebugNode& parent, std::vector<dap::Variable> list) {
    std::map<std::string, std::unique_ptr<DebugNode>> old;
    for (auto& c : parent.children) old[c->path] = std::move(c);
    parent.children.clear();
    std::map<std::string, int> seen;  // 内側の { } で同じ名前が隠れていることがある
    for (auto& v : list) {
        if (v.name.starts_with("<") && v.name.find(">$L") != std::string::npos) continue;  // 範囲 for のためにコンパイラが作ったもの
        std::string path = parent.path + '\x1f' + v.name;
        if (const int n = ++seen[v.name]; n > 1) path += "\x1e" + std::to_string(n);
        auto node = std::move(old[path]);
        if (!node) {
            node = std::make_unique<DebugNode>();
            node->path = std::move(path);
            node->name = v.name;
        }
        node->owner = parent.reference;
        store(*node, std::move(v));
        parent.children.push_back(std::move(node));
    }
    for (const auto& c : parent.children) {
        if (c->reference && open_.contains(c->path)) load(*c);
        else c->children.clear();
    }
}

void DebugTree::store(DebugNode& n, dap::Variable v) {
    n.value = std::move(v.value);
    n.type = std::move(v.type);
    n.reference = v.reference;
    n.epoch = epoch_;
    n.error.clear();
    const std::string key = frameKey_ + '\x1d' + n.path;
    const auto before = last_.find(key);
    n.changed = before != last_.end() && before->second != n.value;
    now_[key] = n.value;
}

// ---- ウォッチ ----

void DebugTree::buildWatches() {
    DebugNode* r = root(kWatches);
    if (!r) {
        auto made = std::make_unique<DebugNode>();
        made->kind = Kind::Watches;
        made->name = made->path = kWatches;
        roots_.push_back(std::move(made));
        std::ranges::stable_sort(roots_, {}, [](const auto& n) { return orderOf(n->name); });
        r = root(kWatches);
    }
    auto old = std::move(r->children);
    r->children.clear();
    for (const auto& w : watches_) {
        const auto it = std::ranges::find_if(old, [&](const auto& n) { return n && n->name == w; });
        if (it != old.end()) {
            r->children.push_back(std::move(*it));
            continue;
        }
        auto n = std::make_unique<DebugNode>();
        n->kind = Kind::Watch;
        n->name = w;
        n->path = std::string(kWatches) + '\x1f' + w;
        r->children.push_back(std::move(n));
    }
}

void DebugTree::setWatches(std::vector<std::string> list) {
    watches_ = std::move(list);
    buildWatches();
    if (session_ && !paused_)
        for (const auto& w : root(kWatches)->children)
            if (w->epoch != epoch_) evaluate(*w);
    rebuild();
}

void DebugTree::evaluate(DebugNode& n) {
    session_->evaluate(n.name, frame_, [this, epoch = epoch_, path = n.path](dap::Variable v, const std::string& error) {
        if (epoch != epoch_) return;
        DebugNode* w = find(path);
        if (!w) return;
        store(*w, std::move(v));
        w->error = evaluationError(error);
        if (!error.empty()) w->changed = false;
        if (w->reference && open_.contains(path)) load(*w);
        else w->children.clear();
        rebuild();
    });
}

int DebugTree::watchIndex(const DebugNode& n) const {
    if (n.kind != Kind::Watch) return -1;
    const auto it = std::ranges::find(watches_, n.name);
    return it == watches_.end() ? -1 : static_cast<int>(it - watches_.begin());
}

// ---- 行 ----

DebugNode* DebugTree::root(const std::string& name) const {
    for (const auto& n : roots_)
        if (n->name == name) return n.get();
    return nullptr;
}

DebugNode* DebugTree::find(const std::string& path) const {
    const std::vector<std::unique_ptr<DebugNode>>* list = &roots_;
    for (;;) {
        const auto it = std::ranges::find_if(*list, [&](const auto& n) {
            return path == n->path || (path.starts_with(n->path) && path[n->path.size()] == '\x1f');
        });
        if (it == list->end()) return nullptr;
        if ((*it)->path == path) return it->get();
        list = &(*it)->children;
    }
}

void DebugTree::rebuild() {
    rows_.clear();
    const auto add = [&](const auto& self, DebugNode& n, int depth) -> void {
        if (n.kind == Kind::Watches && n.children.empty()) return;
        if (n.path == kGeneral) {  // 汎用のレジスタは「レジスタ」のすぐ下に並べる
            for (const auto& c : n.children) self(self, *c, depth);
            return;
        }
        rows_.push_back({&n, depth});
        if (!open_.contains(n.path)) return;
        for (const auto& c : n.children) self(self, *c, depth + 1);
    };
    for (const auto& n : roots_) add(add, *n, 0);
    if (changed) changed();
}

const DebugNode* DebugTree::node(int index) const {
    return index >= 0 && index < count() ? rows_[static_cast<size_t>(index)].node : nullptr;
}

int DebugTree::indexOf(const std::string& path) const {
    const auto it = std::ranges::find_if(rows_, [&](const Flat& f) { return f.node->path == path; });
    return it == rows_.end() ? -1 : static_cast<int>(it - rows_.begin());
}

ui::Row DebugTree::row(int index) const {
    ui::Row r;
    const DebugNode* n = node(index);
    if (!n) return r;
    r.depth = rows_[static_cast<size_t>(index)].depth;
    const bool group = n->kind == Kind::Scope || n->kind == Kind::Watches;
    if (group || n->reference) r.expand = open_.contains(n->path) ? ui::Row::Expand::Open : ui::Row::Expand::Closed;
    if (group) {
        const char* title = titleOf(n->name);
        r.text = title ? title : n->name;
        r.bold = true;
        r.color = paused_ ? theme::textDisabled : theme::textDim;
        return r;
    }
    r.code = true;
    r.text = n->name;
    r.color = paused_ ? theme::textDim : n->changed ? theme::warning : theme::text;
    if (!n->error.empty()) {
        r.color = theme::textDim;
        r.detail = oneLine(n->error, kValueBytes);
        return r;
    }
    const bool floating = n->path.starts_with(kRegisters) && r.depth == 1 && n->reference;  // 値は中身の羅列
    if (!n->value.empty() && !floating) r.text += " = " + oneLine(n->value, kValueBytes);
    if (!n->path.starts_with(kRegisters)) r.detail = oneLine(n->type, 120);  // レジスタの型は見るまでもない
    return r;
}

std::string DebugTree::fullText(int index) const {
    const DebugNode* n = node(index);
    if (!n || n->kind == Kind::Scope || n->kind == Kind::Watches) return {};
    if (!n->error.empty()) return n->name + "\n" + n->error;
    const std::string s = shorten(n->name + (n->value.empty() ? "" : " = " + n->value), 4000);
    return n->type.empty() ? s : s + "\n" + n->type;
}

void DebugTree::toggle(int index, bool open) {
    if (index < 0 || index >= count()) return;
    DebugNode& n = *rows_[static_cast<size_t>(index)].node;
    if (open) {
        open_.insert(n.path);
        // 見たいのは汎用のレジスタなので、一緒に開く
        if (n.path == kRegisters) open_.insert(kGeneral);
        load(n);
    } else {
        open_.erase(n.path);
    }
    rebuild();
}

bool DebugTree::expand(const std::string& name) {
    for (int i = 0; i < count(); ++i) {
        const DebugNode& n = *rows_[static_cast<size_t>(i)].node;
        if (n.name != name && row(i).text != name) continue;
        toggle(i, true);
        return true;
    }
    return false;
}

void DebugTree::openRegisters(bool open) {
    if (!open) return;
    open_.insert(kRegisters);
    open_.insert(kGeneral);
}

// ---- テスト ----

json::Value DebugTree::variablesState() const {
    auto r = json::Value::makeArray();
    bool watch = false;
    for (const auto& f : rows_) {
        if (f.depth == 0) watch = f.node->kind == Kind::Watches;
        else if (!watch) r.push(f.node->name + " = " + f.node->value);
    }
    return r;
}

json::Value DebugTree::watchesState() const {
    auto r = json::Value::makeArray();
    if (const DebugNode* w = root(kWatches))
        for (const auto& n : w->children) r.push(n->name + " = " + (n->error.empty() ? n->value : n->error));
    return r;
}

}  // namespace app
