#include "app/commands.h"

#include <algorithm>

namespace app {

void Commands::add(Command c) {
    const auto it = std::ranges::find(list_, c.id, &Command::id);
    if (it != list_.end()) *it = std::move(c);
    else list_.push_back(std::move(c));
}

void Commands::removeIf(const std::function<bool(const Command&)>& pred) {
    if (!pred) return;
    std::erase_if(list_, pred);
}

const Command* Commands::match(const ui::KeyChord& chord, Focus focus) const {
    const Command* general = nullptr;
    for (const auto& c : list_) {
        const bool specific = c.only == Focus::Editor || c.only == Focus::Side;
        if (specific && c.only != focus) continue;
        if (focus == Focus::Terminal && !c.inTerminal) continue;
        if (!specific && general) continue;
        const bool hit = std::ranges::any_of(c.keys, [&](const std::string& k) { return ui::parseChord(k) == chord; });
        if (!hit || (c.enabled && !c.enabled())) continue;
        if (specific) return &c;
        general = &c;
    }
    return general;
}

const Command* Commands::find(std::string_view id) const {
    const auto it = std::ranges::find(list_, id, &Command::id);
    return it == list_.end() ? nullptr : &*it;
}

bool Commands::run(std::string_view id) const {
    const Command* c = find(id);
    if (!c || !c->run || (c->enabled && !c->enabled())) return false;
    const auto f = c->run;  // 中で add されて list_ が動いてもよいように写す
    f();
    return true;
}

}  // namespace app
