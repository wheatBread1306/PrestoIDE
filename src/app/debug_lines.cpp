#include "app/debug_lines.h"

#include "core/text.h"

namespace app {

void DebugLines::begin() {
    files_.clear();
    for (const auto* d : editor_.documents()) files_[core::pathKey(d->path())].track.reset(d->text());
}

void DebugLines::opened(const editor::Document& d) {
    const auto [it, made] = files_.try_emplace(core::pathKey(d.path()));
    if (made) it->second.track.reset(d.text());
    else it->second.behind = true;
}

void DebugLines::changed(const editor::Document& d) {
    if (const auto it = files_.find(core::pathKey(d.path())); it != files_.end()) it->second.behind = true;
}

LineTrack* DebugLines::track(const std::filesystem::path& file) {
    const auto it = files_.find(core::pathKey(file));
    if (it == files_.end()) return nullptr;
    if (it->second.behind) {
        if (const auto* d = editor_.find(file)) it->second.track.update(d->text());
        it->second.behind = false;
    }
    return &it->second.track;
}

int DebugLines::program(const std::filesystem::path& file, int line) {
    const LineTrack* t = track(file);
    return t ? t->nearest(line - 1) : line;
}

int DebugLines::source(const std::filesystem::path& file, int line) {
    const LineTrack* t = track(file);
    return t && line > 0 ? t->current(line) + 1 : line;
}

}  // namespace app
