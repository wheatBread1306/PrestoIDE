// プラグインがエディタの行につける背景色。所有者 (プラグイン) とファイルごとに持ち、重なった行をまとめる。
// 文書への反映 (Document::setBackgrounds) はここではしない。画面のない部分だけなので、単体テストできる
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.h"

namespace app {

struct DecorationLine {
    int line = 0;  // 0 始まり
    uint32_t rgb = 0;
    bool operator==(const DecorationLine&) const = default;
};

// "#RRGGBB" か "RRGGBB"。それ以外は nullopt
std::optional<uint32_t> parseHexColor(std::string_view text);

// presto_setDecorations の lines ([{ "line": 1 始まり, "color": "#RRGGBB" }, ...]) を読む。
// 1 つでも不正なら nullopt にして、理由を error に入れる。maxLines を超えても不正
std::optional<std::vector<DecorationLine>> parseDecorationLines(const json::Value& lines, std::string* error, size_t maxLines = 200000);

class PluginDecorations {
public:
    // owner が file につける装飾を置き換える。空なら消す。同じ行が重なったときは、あとのものが勝つ
    void set(const std::string& owner, const std::filesystem::path& file, std::vector<DecorationLine> lines);

    // owner の装飾をすべて消す。消えたものがあったファイルを返す
    std::vector<std::filesystem::path> clearOwner(const std::string& owner);

    // file に付いている装飾。所有者が重なった行は、あとから set した所有者が勝つ。行の順
    std::vector<DecorationLine> merged(const std::filesystem::path& file) const;

private:
    struct Entry {
        std::string owner;
        std::filesystem::path file;
        std::vector<DecorationLine> lines;
        uint64_t seq = 0;
    };
    std::vector<Entry> entries_;
    uint64_t nextSeq_ = 1;
};

}  // namespace app
