#include "lsp/convert.h"

#include <algorithm>

#include "core/text.h"

namespace lsp::detail {

namespace {

Pos toPos(const json::Value& v) { return {v["line"].integer(), v["character"].integer()}; }
Range toRange(const json::Value& v) { return {toPos(v["start"]), toPos(v["end"])}; }
TextEdit toEdit(const json::Value& v) { return {toRange(v["range"]), v["newText"].str()}; }

std::string codeText(const json::Value& v) { return v.isNumber() ? std::to_string(v.integer()) : v.str(); }

// 先頭の空白と • (ヘッダを足す候補の印) を除く
std::string cleanLabel(const std::string& s) {
    constexpr std::string_view bullet = "\xE2\x80\xA2";
    size_t at = 0;
    for (;;) {
        if (at < s.size() && s[at] == ' ')
            ++at;
        else if (s.compare(at, bullet.size(), bullet) == 0)
            at += bullet.size();
        else
            break;
    }
    return s.substr(at);
}

std::string markup(const json::Value& v) { return v.isString() ? v.string : v["value"].str(); }

struct Utf8Step {
    size_t bytes = 1;
    int utf16 = 1;
};

Utf8Step stepUtf8(std::string_view line, size_t pos) {
    const auto b0 = static_cast<unsigned char>(line[pos]);
    if (b0 < 0x80) return {1, 1};
    if ((b0 & 0xE0) == 0xC0 && pos + 1 < line.size()) return {2, 1};
    if ((b0 & 0xF0) == 0xE0 && pos + 2 < line.size()) return {3, 1};
    if ((b0 & 0xF8) == 0xF0 && pos + 3 < line.size()) return {4, 2};
    return {1, 1};
}

}  // namespace

int utf16ToByte(std::string_view line, int utf16Col) {
    if (utf16Col <= 0) return 0;
    int u16 = 0;
    size_t i = 0;
    while (i < line.size()) {
        const auto s = stepUtf8(line, i);
        if (u16 + s.utf16 > utf16Col) break;
        u16 += s.utf16;
        i += s.bytes;
    }
    return static_cast<int>(i);
}

int byteToUtf16(std::string_view line, int byteCol) {
    if (byteCol <= 0) return 0;
    const size_t limit = std::min(static_cast<size_t>(byteCol), line.size());
    int u16 = 0;
    size_t i = 0;
    while (i < limit) {
        const auto s = stepUtf8(line, i);
        if (i + s.bytes > limit) break;
        u16 += s.utf16;
        i += s.bytes;
    }
    return u16;
}

json::Value toJson(Pos p) { return json::Value::makeObject().set("line", p.line).set("character", p.col); }
json::Value toJson(Range r) { return json::Value::makeObject().set("start", toJson(r.start)).set("end", toJson(r.end)); }

std::vector<Diagnostic> parseDiagnostics(const json::Value& list) {
    std::vector<Diagnostic> out;
    out.reserve(list.array.size());
    for (const auto& v : list.array) {
        Diagnostic d;
        d.range = toRange(v["range"]);
        d.severity = static_cast<Severity>(std::clamp(v["severity"].integer(1), 1, 4));
        d.code = codeText(v["code"]);
        d.source = v["source"].str();
        d.message = v["message"].str();
        d.raw = json::dump(v);
        out.push_back(std::move(d));
    }
    return out;
}

CompletionList parseCompletion(const json::Value& v, Pos at) {
    CompletionList out;
    out.incomplete = v["isIncomplete"].truthy();
    std::vector<const json::Value*> items;
    for (const auto& i : (v.isArray() ? v : v["items"]).array) items.push_back(&i);
    // sortText が無ければ label で並べる (LSP の決まり)
    auto key = [](const json::Value& i) -> const std::string& {
        const json::Value& s = i["sortText"];
        return s.isString() ? s.string : i["label"].string;
    };
    std::stable_sort(items.begin(), items.end(), [&](const json::Value* a, const json::Value* b) { return key(*a) < key(*b); });
    out.items.reserve(items.size());
    for (const json::Value* p : items) {
        const json::Value& i = *p;
        CompletionItem c;
        c.label = cleanLabel(i["label"].str());
        c.detail = i["detail"].str();
        c.filterText = i["filterText"].str(c.label);
        c.kind = i["kind"].integer();
        if (i["textEdit"].isObject())
            c.edit = toEdit(i["textEdit"]);
        else
            c.edit = {{at, at}, i["insertText"].str(c.label)};
        c.additional = parseEdits(i["additionalTextEdits"]);
        out.items.push_back(std::move(c));
    }
    return out;
}

SignatureHelp parseSignature(const json::Value& v, bool utf16) {
    SignatureHelp out;
    const auto& list = v["signatures"].array;
    if (list.empty()) return out;
    const int which = v["activeSignature"].integer(0);
    const json::Value& s = list[which >= 0 && static_cast<size_t>(which) < list.size() ? static_cast<size_t>(which) : 0];
    out.label = s["label"].str();
    const int index = s["activeParameter"].integer(v["activeParameter"].integer(0));
    const auto& params = s["parameters"].array;
    if (index < 0 || static_cast<size_t>(index) >= params.size()) return out;
    const json::Value& label = params[static_cast<size_t>(index)]["label"];
    if (label.isArray() && label.array.size() == 2) {
        int start = label.array[0].integer(-1);
        int end = label.array[1].integer(-1);
        if (utf16 && start >= 0 && start <= end) {
            start = utf16ToByte(out.label, start);
            end = utf16ToByte(out.label, end);
        }
        if (start >= 0 && start <= end && end <= static_cast<int>(out.label.size())) {
            out.activeStart = start;
            out.activeEnd = end;
        }
    } else if (label.isString() && !label.string.empty()) {
        if (const size_t found = out.label.find(label.string); found != std::string::npos) {
            out.activeStart = static_cast<int>(found);
            out.activeEnd = static_cast<int>(found + label.string.size());
        }
    }
    return out;
}

std::string parseHover(const json::Value& v) {
    const json::Value& contents = v["contents"];
    if (!contents.isArray()) return markup(contents);
    std::string out;
    for (const auto& part : contents.array) {
        if (!out.empty()) out += '\n';
        out += markup(part);
    }
    return out;
}

std::vector<Location> parseLocations(const json::Value& v, const ToPath& toPath) {
    std::vector<Location> out;
    auto add = [&](const json::Value& l) {
        const bool link = l["targetUri"].isString();
        Location r{toPath(l[link ? "targetUri" : "uri"].str()), toRange(l[link ? "targetSelectionRange" : "range"])};
        if (!r.file.empty()) out.push_back(std::move(r));
    };
    if (v.isObject()) add(v);
    for (const auto& l : v.array) add(l);
    return out;
}

std::vector<TextEdit> parseEdits(const json::Value& list) {
    std::vector<TextEdit> out;
    out.reserve(list.array.size());
    for (const auto& e : list.array) out.push_back(toEdit(e));
    return out;
}

// clangd は、自動修正では documentChanges、名前の変更では changes を使う
std::vector<FileEdit> parseWorkspaceEdit(const json::Value& v, const ToPath& toPath) {
    std::vector<FileEdit> out;
    auto add = [&](const std::string& uri, const json::Value& edits) {
        FileEdit f{toPath(uri), parseEdits(edits)};
        if (f.file.empty() || f.edits.empty()) return;
        for (auto& have : out) {
            if (!core::samePath(have.file, f.file)) continue;
            have.edits.insert(have.edits.end(), f.edits.begin(), f.edits.end());
            return;
        }
        out.push_back(std::move(f));
    };
    if (const json::Value& changes = v["documentChanges"]; changes.isArray()) {
        for (const auto& c : changes.array) add(c["textDocument"]["uri"].str(), c["edits"]);
    } else {
        for (const auto& m : v["changes"].object) add(m.key, m.value);
    }
    return out;
}

std::vector<CodeAction> parseCodeActions(const json::Value& list, const ToPath& toPath) {
    std::vector<CodeAction> out;
    for (const auto& a : list.array) {
        CodeAction c{a["title"].str(), a["isPreferred"].truthy(), parseWorkspaceEdit(a["edit"], toPath)};
        if (!c.edits.empty()) out.push_back(std::move(c));
    }
    return out;
}

TokenLegend parseLegend(const json::Value& capabilities) {
    TokenLegend out;
    const json::Value& legend = capabilities["semanticTokensProvider"]["legend"];
    for (const auto& t : legend["tokenTypes"].array) out.types.push_back(t.str());
    for (const auto& m : legend["tokenModifiers"].array) out.modifiers.push_back(m.str());
    return out;
}

std::vector<SemanticToken> parseTokens(const json::Value& v, const TokenLegend& legend) {
    unsigned declaration = 0, readonly = 0;
    for (size_t i = 0; i < legend.modifiers.size() && i < 32; ++i) {
        if (legend.modifiers[i] == "declaration" || legend.modifiers[i] == "definition") declaration |= 1u << i;
        if (legend.modifiers[i] == "readonly") readonly |= 1u << i;
    }
    std::vector<SemanticToken> out;
    const auto& data = v["data"].array;
    out.reserve(data.size() / 5);
    int line = 0, col = 0;
    for (size_t i = 0; i + 5 <= data.size(); i += 5) {  // 前の語からの差で並んでいる
        const int down = data[i].integer(), right = data[i + 1].integer();
        line += down;
        col = down ? right : col + right;
        const int type = data[i + 3].integer(-1);
        const auto bits = static_cast<unsigned>(data[i + 4].num());
        out.push_back({line, col, data[i + 2].integer(),
                       type >= 0 && static_cast<size_t>(type) < legend.types.size() ? legend.types[static_cast<size_t>(type)] : std::string(),
                       (bits & declaration) != 0, (bits & readonly) != 0});
    }
    return out;
}

void tokensToByte(std::vector<SemanticToken>& tokens, std::string_view text) {
    size_t start = 0;  // line 行目の先頭。行の順に並んでいるので、先頭からは数え直さない
    int line = 0;
    for (auto& t : tokens) {
        for (; line < t.line && start < text.size(); ++line) start = std::min(text.find('\n', start), text.size() - 1) + 1;
        std::string_view s;
        if (line == t.line) s = text.substr(start, std::min(text.find('\n', start), text.size()) - start);
        if (s.ends_with('\r')) s.remove_suffix(1);
        const int end = utf16ToByte(s, t.col + t.length);
        t.col = utf16ToByte(s, t.col);
        t.length = end - t.col;
    }
}

std::vector<InlayHint> parseInlayHints(const json::Value& list) {
    std::vector<InlayHint> out;
    out.reserve(list.array.size());
    for (const auto& v : list.array) {
        if (v["kind"].integer() != 1) continue;  // Type だけ
        const Pos pos = toPos(v["position"]);
        if (pos.line < 0 || pos.col < 0) continue;
        std::string label;
        const json::Value& raw = v["label"];
        if (raw.isString()) {
            label = raw.string;
        } else if (raw.isArray()) {
            for (const auto& part : raw.array) label += part["value"].str();
        }
        if (label.empty()) continue;
        out.push_back({pos, std::move(label)});
    }
    return out;
}

}  // namespace lsp::detail
