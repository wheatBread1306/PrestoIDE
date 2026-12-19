#include "app/plugin_decorations.h"

#include <algorithm>
#include <map>

#include "core/i18n.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;

std::optional<uint32_t> parseHexColor(std::string_view text) {
    if (!text.empty() && text.front() == '#') text.remove_prefix(1);
    if (text.size() != 6) return std::nullopt;
    uint32_t v = 0;
    for (const char c : text) {
        v <<= 4;
        if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(10 + c - 'A');
        else return std::nullopt;
    }
    return v;
}

std::optional<std::vector<DecorationLine>> parseDecorationLines(const json::Value& lines, std::string* error, size_t maxLines) {
    const auto fail = [&](std::string msg) -> std::optional<std::vector<DecorationLine>> {
        if (error) *error = std::move(msg);
        return std::nullopt;
    };
    if (!lines.isArray()) return fail("lines must be an array");
    if (lines.array.size() > maxLines) return fail("too many lines (the limit is " + std::to_string(maxLines) + ")");
    std::vector<DecorationLine> out;
    out.reserve(lines.array.size());
    for (size_t i = 0; i < lines.array.size(); ++i) {
        const auto& item = lines.array[i];
        const std::string at = "lines[" + std::to_string(i) + "]: ";
        if (!item.isObject()) return fail(at + "must be an object");
        const json::Value* line = item.find("line");
        if (!line || !line->isNumber() || line->number < 1 || line->number > 100000000) return fail(at + "line must be a number from 1");
        const auto rgb = parseHexColor(item["color"].str());
        if (!rgb) return fail(at + "color must be \"#RRGGBB\"");
        out.push_back({static_cast<int>(line->number) - 1, *rgb});
    }
    return out;
}

void PluginDecorations::set(const std::string& owner, const fs::path& file, std::vector<DecorationLine> lines) {
    std::erase_if(entries_, [&](const Entry& e) { return e.owner == owner && core::samePath(e.file, file); });
    if (lines.empty()) return;
    entries_.push_back({owner, file, std::move(lines), nextSeq_++});
}

std::vector<fs::path> PluginDecorations::clearOwner(const std::string& owner) {
    std::vector<fs::path> files;
    for (const auto& e : entries_)
        if (e.owner == owner) files.push_back(e.file);
    std::erase_if(entries_, [&](const Entry& e) { return e.owner == owner; });
    return files;
}

std::vector<DecorationLine> PluginDecorations::merged(const fs::path& file) const {
    std::vector<const Entry*> mine;
    for (const auto& e : entries_)
        if (core::samePath(e.file, file)) mine.push_back(&e);
    std::ranges::sort(mine, {}, &Entry::seq);  // あとのものが上書きする
    std::map<int, uint32_t> byLine;
    for (const Entry* e : mine)
        for (const auto& l : e->lines) byLine[l.line] = l.rgb;
    std::vector<DecorationLine> out;
    out.reserve(byLine.size());
    for (const auto& [line, rgb] : byLine) out.push_back({line, rgb});
    return out;
}

}  // namespace app
