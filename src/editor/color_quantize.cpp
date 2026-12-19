#include "editor/color_quantize.h"

#include <algorithm>
#include <array>
#include <map>

namespace editor {

namespace {

struct Entry {
    uint32_t rgb = 0;
    int count = 0;
};

int channel(uint32_t rgb, int c) { return static_cast<int>(rgb >> (16 - 8 * c) & 255); }  // 0 = R, 1 = G, 2 = B

struct Box {
    std::vector<Entry> items;

    // 一番幅の広い色の成分と、その幅
    std::pair<int, int> widest() const {
        std::pair<int, int> best{0, -1};
        for (int c = 0; c < 3; ++c) {
            int lo = 255, hi = 0;
            for (const auto& e : items) lo = std::min(lo, channel(e.rgb, c)), hi = std::max(hi, channel(e.rgb, c));
            if (hi - lo > best.second) best = {c, hi - lo};
        }
        return best;
    }

    uint32_t mean() const {
        std::array<long long, 3> sum{};
        long long total = 0;
        for (const auto& e : items) {
            for (int c = 0; c < 3; ++c) sum[static_cast<size_t>(c)] += static_cast<long long>(channel(e.rgb, c)) * e.count;
            total += e.count;
        }
        uint32_t out = 0;
        for (int c = 0; c < 3; ++c) out = out << 8 | static_cast<uint32_t>((sum[static_cast<size_t>(c)] + total / 2) / total);
        return out;
    }
};

}  // namespace

Quantized quantizeColors(const std::vector<uint32_t>& colors, int maxColors) {
    maxColors = std::max(maxColors, 1);
    std::map<uint32_t, int> counts;  // 色 → 使われた数。色の順に並ぶので、結果は入力の順に依らない
    for (const uint32_t c : colors) ++counts[c];

    Quantized out;
    std::map<uint32_t, int> paletteOf;
    if (counts.size() <= static_cast<size_t>(maxColors)) {
        for (const auto& [rgb, _] : counts) {
            paletteOf[rgb] = static_cast<int>(out.palette.size());
            out.palette.push_back(rgb);
        }
    } else {
        std::vector<Box> boxes(1);
        for (const auto& [rgb, n] : counts) boxes[0].items.push_back({rgb, n});
        while (boxes.size() < static_cast<size_t>(maxColors)) {
            // 一番幅の広い箱を、その成分の中央 (使われた数の半分) で割る
            size_t pick = boxes.size();
            int pickWidth = 0;
            for (size_t i = 0; i < boxes.size(); ++i) {
                if (boxes[i].items.size() < 2) continue;
                if (const int w = boxes[i].widest().second; w > pickWidth) pick = i, pickWidth = w;
            }
            if (pick == boxes.size()) break;  // これ以上割れない
            Box& b = boxes[pick];
            const int c = b.widest().first;
            std::ranges::sort(b.items, [c](const Entry& a, const Entry& d) {
                return channel(a.rgb, c) != channel(d.rgb, c) ? channel(a.rgb, c) < channel(d.rgb, c) : a.rgb < d.rgb;
            });
            long long total = 0;
            for (const auto& e : b.items) total += e.count;
            long long run = 0;
            size_t cut = 1;
            for (size_t i = 0; i + 1 < b.items.size(); ++i) {
                run += b.items[i].count;
                cut = i + 1;
                if (run * 2 >= total) break;
            }
            Box right;
            right.items.assign(b.items.begin() + static_cast<long>(cut), b.items.end());
            b.items.resize(cut);
            boxes.push_back(std::move(right));
        }
        for (const auto& b : boxes) {
            const int n = static_cast<int>(out.palette.size());
            out.palette.push_back(b.mean());
            for (const auto& e : b.items) paletteOf[e.rgb] = n;
        }
    }
    out.index.reserve(colors.size());
    for (const uint32_t c : colors) out.index.push_back(paletteOf[c]);
    return out;
}

}  // namespace editor
