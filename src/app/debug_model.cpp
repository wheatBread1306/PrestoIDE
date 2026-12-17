#include "app/debug_model.h"

#include <algorithm>

#include "core/text.h"

namespace app {

namespace {
auto lowerLine(std::vector<dap::Breakpoint>& list, int line) { return std::ranges::lower_bound(list, line, {}, &dap::Breakpoint::line); }
}  // namespace

bool BreakpointModel::toggle(const std::filesystem::path& file, int line) {
    const std::wstring key = core::pathKey(file);
    File& f = files_[key];
    if (f.path.empty()) f.path = file;
    const auto it = lowerLine(f.list, line);
    if (it != f.list.end() && it->line == line) {
        f.list.erase(it);
        if (f.list.empty()) files_.erase(key);
        return false;
    }
    f.list.insert(it, {line, {}});
    return true;
}

void BreakpointModel::setCondition(const std::filesystem::path& file, int line, std::string condition) {
    File& f = files_[core::pathKey(file)];
    if (f.path.empty()) f.path = file;
    auto it = lowerLine(f.list, line);
    if (it == f.list.end() || it->line != line) it = f.list.insert(it, {line, {}});
    it->condition = std::move(condition);
}

void BreakpointModel::syncLines(const std::filesystem::path& file, std::vector<int> lines) {
    const std::wstring key = core::pathKey(file);
    std::ranges::sort(lines);
    lines.erase(std::ranges::unique(lines).begin(), lines.end());
    if (lines.empty()) {
        files_.erase(key);
        return;
    }
    File& f = files_[key];
    if (f.path.empty()) f.path = file;
    std::vector<dap::Breakpoint> next;
    for (size_t i = 0; i < lines.size(); ++i) {
        const int line = lines[i];
        std::string condition;
        if (lines.size() == f.list.size()) {
            condition = f.list[i].condition;
        } else if (const auto it = lowerLine(f.list, line); it != f.list.end() && it->line == line) {
            condition = it->condition;
        }
        next.push_back({line, std::move(condition)});
    }
    f.list = std::move(next);
}

std::vector<dap::Breakpoint> BreakpointModel::of(const std::filesystem::path& file) const {
    const auto it = files_.find(core::pathKey(file));
    return it == files_.end() ? std::vector<dap::Breakpoint>{} : it->second.list;
}

std::map<std::filesystem::path, std::vector<dap::Breakpoint>> BreakpointModel::all() const {
    std::map<std::filesystem::path, std::vector<dap::Breakpoint>> r;
    for (const auto& [key, f] : files_)
        if (!f.list.empty()) r[f.path] = f.list;
    return r;
}

json::Value BreakpointModel::toJson() const {
    auto r = json::Value::makeArray();
    for (const auto& [key, f] : files_) {
        for (const auto& b : f.list) {
            auto o = json::Value::makeObject();
            o.set("path", core::pathUtf8(f.path)).set("line", b.line);
            if (!b.condition.empty()) o.set("condition", b.condition);
            r.push(std::move(o));
        }
    }
    return r;
}

void BreakpointModel::fromJson(const json::Value& v) {
    files_.clear();
    for (const auto& b : v.array) {
        const std::string path = b["path"].str();
        const int line = b["line"].integer();
        if (!path.empty() && line > 0) setCondition(core::pathFromUtf8(path), line, b["condition"].str());
    }
}

}  // namespace app
