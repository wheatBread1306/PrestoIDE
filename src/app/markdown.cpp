// Markdown 変換とプレビュー用 HTML/CSS の組み立て
#include "app/markdown.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "md4c-html.h"
#include "ui/theme.h"

namespace app {

namespace {

namespace theme = ui::theme;

std::string cssHex(ui::Color c) {
    char buf[8]{};
    std::snprintf(buf, sizeof buf, "#%06x", static_cast<unsigned>(c.rgb & 0xFFFFFFu));
    return buf;
}

std::string htmlAttrEscape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const char ch : s) {
        switch (ch) {
            case '&': out += "&amp;"; break;
            case '"': out += "&quot;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            default: out.push_back(ch); break;
        }
    }
    return out;
}

// ---- 元の Markdown から見出しの行番号を拾う (コードフェンスの中は無視) ----

struct SourceHeading {
    int level = 1;
    int line = 0;  // 0 始まり
};

struct SourceScan {
    std::vector<SourceHeading> headings;
    int lineCount = 0;
};

SourceScan scanSourceHeadings(std::string_view md) {
    SourceScan scan;
    if (md.size() >= 3 && static_cast<unsigned char>(md[0]) == 0xEF && static_cast<unsigned char>(md[1]) == 0xBB &&
        static_cast<unsigned char>(md[2]) == 0xBF) {
        md.remove_prefix(3);
    }

    bool inFence = false;
    char fenceChar = 0;
    size_t fenceLen = 0;
    int prevParaLine = -1;
    int lineNum = 0;

    size_t pos = 0;
    while (pos <= md.size()) {
        const size_t nl = md.find('\n', pos);
        std::string_view line = nl == std::string_view::npos ? md.substr(pos) : md.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);

        size_t lead = 0;
        while (lead < line.size() && line[lead] == ' ' && lead < 4) ++lead;
        const std::string_view rest = line.substr(lead);

        if (inFence) {
            if (lead <= 3 && !rest.empty() && rest[0] == fenceChar) {
                size_t run = 0;
                while (run < rest.size() && rest[run] == fenceChar) ++run;
                if (run >= fenceLen) {
                    const std::string_view tail = rest.substr(run);
                    const bool onlySpace = std::ranges::all_of(tail, [](char c) { return c == ' ' || c == '\t'; });
                    if (onlySpace) inFence = false;
                }
            }
        } else if (lead <= 3) {
            // コードフェンスの開始 (``` または ~~~)
            if (rest.size() >= 3 && (rest[0] == '`' || rest[0] == '~')) {
                const char fc = rest[0];
                size_t run = 0;
                while (run < rest.size() && rest[run] == fc) ++run;
                if (run >= 3 && (fc == '~' || rest.substr(run).find('`') == std::string_view::npos)) {
                    inFence = true;
                    fenceChar = fc;
                    fenceLen = run;
                    prevParaLine = -1;
                } else {
                    if (prevParaLine < 0) prevParaLine = lineNum;
                }
            } else if (!rest.empty() && rest[0] == '#') {
                // ATX 見出し (# 〜 ###### の後ろが空白か行末)
                size_t hashes = 0;
                while (hashes < rest.size() && rest[hashes] == '#') ++hashes;
                if (hashes >= 1 && hashes <= 6 && (hashes == rest.size() || rest[hashes] == ' ' || rest[hashes] == '\t')) {
                    scan.headings.push_back({static_cast<int>(hashes), lineNum});
                    prevParaLine = -1;
                } else {
                    if (prevParaLine < 0) prevParaLine = lineNum;
                }
            } else if (prevParaLine >= 0 && !rest.empty() && (rest[0] == '=' || rest[0] == '-')) {
                // Setext 見出しの下線 (=== または ---)
                const char ch = rest[0];
                size_t run = 0;
                while (run < rest.size() && rest[run] == ch) ++run;
                const std::string_view tail = rest.substr(run);
                const bool onlySpace = std::ranges::all_of(tail, [](char c) { return c == ' ' || c == '\t'; });
                if (run >= 1 && onlySpace) {
                    scan.headings.push_back({ch == '=' ? 1 : 2, prevParaLine});
                    prevParaLine = -1;
                } else {
                    prevParaLine = lineNum;
                }
            } else {
                const bool blank = std::ranges::all_of(rest, [](char c) { return c == ' ' || c == '\t'; });
                if (blank) {
                    prevParaLine = -1;
                } else {
                    const bool nonParaStart = rest[0] == '>' || rest[0] == '<' ||
                                              ((rest[0] == '-' || rest[0] == '*' || rest[0] == '+') && rest.size() > 1 &&
                                               (rest[1] == ' ' || rest[1] == '\t'));
                    if (nonParaStart) prevParaLine = -1;
                    else if (prevParaLine < 0) prevParaLine = lineNum;
                }
            }
        } else {
            prevParaLine = -1;
        }

        ++lineNum;
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }

    scan.lineCount = std::max(lineNum, 1);
    return scan;
}

// ---- 見出しテキストから GitHub 規則の id を作る ----

std::string stripTagsAndDecode(std::string_view html) {
    std::string out;
    out.reserve(html.size());
    size_t i = 0;
    while (i < html.size()) {
        if (html[i] == '<') {
            const size_t close = html.find('>', i + 1);
            if (close == std::string_view::npos) break;
            i = close + 1;
            continue;
        }
        if (html[i] == '&') {
            const size_t semi = html.find(';', i + 1);
            if (semi != std::string_view::npos && semi - i <= 10) {
                const std::string_view ent = html.substr(i, semi - i + 1);
                if (ent == "&amp;") { out.push_back('&'); i = semi + 1; continue; }
                if (ent == "&lt;") { out.push_back('<'); i = semi + 1; continue; }
                if (ent == "&gt;") { out.push_back('>'); i = semi + 1; continue; }
                if (ent == "&quot;") { out.push_back('"'); i = semi + 1; continue; }
                if (ent == "&#x27;" || ent == "&#39;") { out.push_back('\''); i = semi + 1; continue; }
                if (ent == "&nbsp;") { out.push_back(' '); i = semi + 1; continue; }
            }
        }
        out.push_back(html[i++]);
    }
    return out;
}

bool isStrippedUnicodePunct(uint32_t cp) {
    if (cp >= 0x2000 && cp <= 0x206F) return true;  // 一般句読点
    if (cp >= 0x3001 && cp <= 0x303F) return true;  // CJK 記号と句読点 (、。「」など)
    if (cp >= 0xFF01 && cp <= 0xFF0F) return true;  // 全角記号
    if (cp >= 0xFF1A && cp <= 0xFF20) return true;
    if (cp >= 0xFF3B && cp <= 0xFF40) return true;
    if (cp >= 0xFF5B && cp <= 0xFF65) return true;
    return false;
}

std::string githubSlug(std::string_view plainText) {
    std::string out;
    out.reserve(plainText.size());
    size_t i = 0;
    while (i < plainText.size()) {
        const unsigned char b = static_cast<unsigned char>(plainText[i]);
        if (b < 0x80) {
            if (b >= 'A' && b <= 'Z') out.push_back(static_cast<char>(b - 'A' + 'a'));
            else if ((b >= 'a' && b <= 'z') || (b >= '0' && b <= '9') || b == '-' || b == '_') out.push_back(static_cast<char>(b));
            else if (b == ' ' || b == '\t') out.push_back('-');
            ++i;
            continue;
        }
        // UTF-8 デコード
        uint32_t cp = 0;
        size_t len = 0;
        if ((b & 0xE0) == 0xC0 && i + 1 < plainText.size()) {
            cp = (static_cast<uint32_t>(b & 0x1F) << 6) | static_cast<uint32_t>(static_cast<unsigned char>(plainText[i + 1]) & 0x3F);
            len = 2;
        } else if ((b & 0xF0) == 0xE0 && i + 2 < plainText.size()) {
            cp = (static_cast<uint32_t>(b & 0x0F) << 12) | (static_cast<uint32_t>(static_cast<unsigned char>(plainText[i + 1]) & 0x3F) << 6) |
                 static_cast<uint32_t>(static_cast<unsigned char>(plainText[i + 2]) & 0x3F);
            len = 3;
        } else if ((b & 0xF8) == 0xF0 && i + 3 < plainText.size()) {
            cp = (static_cast<uint32_t>(b & 0x07) << 18) | (static_cast<uint32_t>(static_cast<unsigned char>(plainText[i + 1]) & 0x3F) << 12) |
                 (static_cast<uint32_t>(static_cast<unsigned char>(plainText[i + 2]) & 0x3F) << 6) |
                 static_cast<uint32_t>(static_cast<unsigned char>(plainText[i + 3]) & 0x3F);
            len = 4;
        } else {
            ++i;
            continue;
        }
        if (cp == 0x3000) out.push_back('-');
        else if (!isStrippedUnicodePunct(cp)) out.append(plainText.substr(i, len));
        i += len;
    }
    if (out.empty()) return "section";
    return out;
}

// ---- HTML に id と data-line を差し込む ----

struct BlockMark {
    size_t insertPos = 0;
    bool isHeading = false;
    int line = -1;
    std::string id;
};

bool matchTagStart(std::string_view html, size_t pos, std::string_view tagName) {
    if (pos + 1 + tagName.size() >= html.size()) return false;
    if (html[pos] != '<') return false;
    if (html.substr(pos + 1, tagName.size()) != tagName) return false;
    const char next = html[pos + 1 + tagName.size()];
    return next == '>' || next == ' ' || next == '\t' || next == '\n' || next == '/';
}

std::string annotateHtml(std::string_view html, const SourceScan& scan) {
    std::vector<BlockMark> marks;
    std::unordered_map<std::string, int> slugCounts;
    std::unordered_set<std::string> usedIds;
    size_t srcHeadingIdx = 0;
    int containerDepth = 0;

    auto allocateId = [&](const std::string& base) {
        int& count = slugCounts[base];
        if (count == 0 && !usedIds.contains(base)) {
            count = 1;
            usedIds.insert(base);
            return base;
        }
        while (true) {
            const std::string candidate = base + "-" + std::to_string(count++);
            if (!usedIds.contains(candidate)) {
                usedIds.insert(candidate);
                return candidate;
            }
        }
    };

    size_t i = 0;
    while (i < html.size()) {
        if (html[i] != '<') {
            ++i;
            continue;
        }

        // 閉じタグで入れ子深さを戻す
        if (i + 2 < html.size() && html[i + 1] == '/') {
            const size_t close = html.find('>', i + 2);
            if (close == std::string_view::npos) break;
            const std::string_view name = html.substr(i + 2, close - (i + 2));
            if (name == "blockquote" || name == "ul" || name == "ol" || name == "table" || name == "pre") {
                containerDepth = std::max(containerDepth - 1, 0);
            }
            i = close + 1;
            continue;
        }

        // 見出し <h1>〜<h6>
        if (i + 3 < html.size() && html[i + 1] == 'h' && html[i + 2] >= '1' && html[i + 2] <= '6' && html[i + 3] == '>') {
            const int level = html[i + 2] - '0';
            const std::string endTag = "</h" + std::string(1, html[i + 2]) + ">";
            const size_t endPos = html.find(endTag, i + 4);
            const std::string_view inner = endPos == std::string_view::npos ? std::string_view() : html.substr(i + 4, endPos - (i + 4));
            const std::string id = allocateId(githubSlug(stripTagsAndDecode(inner)));

            int line = -1;
            if (srcHeadingIdx < scan.headings.size()) {
                // 同じレベルの見出しを近くから探す
                size_t match = srcHeadingIdx;
                while (match < scan.headings.size() && match < srcHeadingIdx + 4 && scan.headings[match].level != level) ++match;
                if (match < scan.headings.size() && scan.headings[match].level == level) {
                    line = scan.headings[match].line;
                    srcHeadingIdx = match + 1;
                } else {
                    line = scan.headings[srcHeadingIdx].line;
                    ++srcHeadingIdx;
                }
            }
            marks.push_back({i + 3, true, line, id});
            i = endPos == std::string_view::npos ? i + 4 : endPos + endTag.size();
            continue;
        }

        // トップレベルのブロック要素
        static constexpr std::string_view kContainers[] = {"blockquote", "ul", "ol", "table", "pre"};
        bool matchedContainer = false;
        for (const std::string_view tag : kContainers) {
            if (matchTagStart(html, i, tag)) {
                if (containerDepth == 0) marks.push_back({i + 1 + tag.size(), false, -1, {}});
                ++containerDepth;
                matchedContainer = true;
                break;
            }
        }
        if (!matchedContainer && containerDepth == 0) {
            if (matchTagStart(html, i, "p")) marks.push_back({i + 2, false, -1, {}});
            else if (matchTagStart(html, i, "hr")) marks.push_back({i + 3, false, -1, {}});
        }

        const size_t close = html.find('>', i + 1);
        if (close == std::string_view::npos) break;
        i = close + 1;
    }

    // 見出しの行番号を基準に、間のブロックを割合で補間する
    const int lastLine = std::max(scan.lineCount - 1, 0);
    const size_t n = marks.size();
    size_t idx = 0;
    while (idx < n) {
        if (marks[idx].line >= 0) {
            ++idx;
            continue;
        }
        const size_t segStart = idx;
        while (idx < n && marks[idx].line < 0) ++idx;
        const size_t segEnd = idx;  // 排他

        const int startLine = segStart > 0 ? marks[segStart - 1].line : 0;
        const int endLine = segEnd < n ? marks[segEnd].line : lastLine;
        const size_t span = segEnd - segStart + 1;
        for (size_t k = segStart; k < segEnd; ++k) {
            const size_t step = k - segStart + 1;
            const int interp = startLine + static_cast<int>((static_cast<long long>(endLine - startLine) * static_cast<long long>(step)) /
                                                            static_cast<long long>(span));
            marks[k].line = std::clamp(interp, 0, lastLine);
        }
    }

    std::string out;
    out.reserve(html.size() + marks.size() * 32);
    size_t cursor = 0;
    for (const auto& m : marks) {
        out.append(html.substr(cursor, m.insertPos - cursor));
        if (m.isHeading && !m.id.empty()) {
            out += " id=\"";
            out += htmlAttrEscape(m.id);
            out += "\"";
        }
        if (m.line >= 0) {
            out += " data-line=\"";
            out += std::to_string(m.line);
            out += "\"";
        }
        cursor = m.insertPos;
    }
    out.append(html.substr(cursor));
    return out;
}

}  // namespace

bool isMarkdownPath(const std::filesystem::path& path) {
    const std::wstring ext = path.extension().wstring();
    std::string lower;
    lower.reserve(ext.size());
    for (const wchar_t ch : ext) {
        if (ch >= L'A' && ch <= L'Z') lower.push_back(static_cast<char>(ch - L'A' + L'a'));
        else if (ch < 0x80) lower.push_back(static_cast<char>(ch));
        else return false;
    }
    return lower == ".md" || lower == ".markdown";
}

// 文書の中の HTML のうち、スクリプトなしでも勝手に移動したり、リンク先を変えたりできるタグを、ただの文字にする
// (コードの中の < は &lt; になっているので、ここで見つかるのは本物のタグだけ)
static void neutralizeTags(std::string& html) {
    for (size_t at = html.find('<'); at != std::string::npos; at = html.find('<', at + 1)) {
        for (const std::string_view tag : {"meta", "base", "link"}) {
            size_t i = 0;
            while (i < tag.size() && at + 1 + i < html.size() && (html[at + 1 + i] | 0x20) == tag[i]) ++i;
            if (i != tag.size()) continue;
            html.replace(at, 1, "&lt;");
            break;
        }
    }
}

std::string markdownToHtml(std::string_view markdown) {
    if (markdown.empty()) return {};
    const MD_SIZE inputSize =
        markdown.size() > std::numeric_limits<MD_SIZE>::max() ? std::numeric_limits<MD_SIZE>::max() : static_cast<MD_SIZE>(markdown.size());

    std::string rawHtml;
    rawHtml.reserve(markdown.size() + markdown.size() / 4 + 64);
    const auto sink = [](const MD_CHAR* text, MD_SIZE size, void* userdata) {
        static_cast<std::string*>(userdata)->append(text, size);
    };

    const unsigned parserFlags = MD_DIALECT_GITHUB;
    const unsigned rendererFlags = MD_HTML_FLAG_SKIP_UTF8_BOM;
    if (md_html(markdown.data(), inputSize, sink, &rawHtml, parserFlags, rendererFlags) != 0) return {};

    neutralizeTags(rawHtml);
    const SourceScan scan = scanSourceHeadings(markdown);
    return annotateHtml(rawHtml, scan);
}

std::string markdownCsp(bool remoteImages) {
    return std::string("default-src 'none'; script-src 'none'; img-src ") +
           (remoteImages ? "https: http: data:" : "https://markdown.local data:") +
           "; style-src 'unsafe-inline'; font-src data:; frame-src 'none'; child-src 'none'; object-src 'none'; form-action 'none'";
}

namespace {

bool isHtmlSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; }

// 属性の値 (小文字にしたもの) が、仮のホストでない外の場所を指すか
bool isRemoteUrl(std::string_view url) {
    while (!url.empty() && (isHtmlSpace(url.front()) || url.front() == '"' || url.front() == '\'')) url.remove_prefix(1);
    if (url.starts_with("https://markdown.local/")) return false;
    if (url.starts_with("http:") || url.starts_with("https:")) return true;
    // "//server" と、ブラウザーが同じに読む "\\server"
    return url.size() >= 2 && (url[0] == '/' || url[0] == '\\') && (url[1] == '/' || url[1] == '\\');
}

}  // namespace

bool hasRemoteImages(std::string_view bodyHtml) {
    std::string html(bodyHtml);
    for (char& c : html)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    const std::string_view s = html;
    for (size_t at = s.find('<'); at != std::string_view::npos; at = s.find('<', at + 1)) {
        size_t i = at + 1;
        while (i < s.size() && !isHtmlSpace(s[i]) && s[i] != '>' && s[i] != '/') ++i;
        const std::string_view tag = s.substr(at + 1, i - at - 1);
        const bool link = tag == "a" || tag == "area";  // href は押すまで読まない
        while (i < s.size() && s[i] != '>') {
            if (isHtmlSpace(s[i]) || s[i] == '/') {
                ++i;
                continue;
            }
            const size_t nameAt = i;
            while (i < s.size() && !isHtmlSpace(s[i]) && s[i] != '=' && s[i] != '>' && s[i] != '/') ++i;
            const std::string_view name = s.substr(nameAt, i - nameAt);
            while (i < s.size() && isHtmlSpace(s[i])) ++i;
            if (i >= s.size() || s[i] != '=') {
                if (name.empty()) ++i;
                continue;
            }
            ++i;
            while (i < s.size() && isHtmlSpace(s[i])) ++i;
            std::string_view value;
            if (i < s.size() && (s[i] == '"' || s[i] == '\'')) {
                const size_t end = std::min(s.find(s[i], i + 1), s.size());
                value = s.substr(i + 1, end - i - 1);
                i = std::min(end + 1, s.size());
            } else {
                const size_t valueAt = i;
                while (i < s.size() && !isHtmlSpace(s[i]) && s[i] != '>') ++i;
                value = s.substr(valueAt, i - valueAt);
            }
            if (name == "src" || name == "poster" || name == "background" || ((name == "href" || name == "xlink:href") && !link)) {
                if (isRemoteUrl(value)) return true;
            } else if (name == "srcset") {
                for (size_t from = 0; from < value.size(); from = std::min(value.find(',', from), value.size()) + 1)
                    if (isRemoteUrl(value.substr(from))) return true;
            } else if (name == "style") {
                for (size_t u = value.find("url("); u != std::string_view::npos; u = value.find("url(", u + 4)) {
                    std::string_view inner = value.substr(u + 4);
                    while (inner.starts_with("&quot;")) inner.remove_prefix(6);
                    if (isRemoteUrl(inner)) return true;
                }
            }
        }
        if (i >= s.size()) break;
    }
    return false;
}

std::string markdownCss() {
    const std::string bg = cssHex(theme::editorBg);
    const std::string panel = cssHex(theme::panelBg);
    const std::string subtle = cssHex(theme::caretLine);
    const std::string border = cssHex(theme::border);
    const std::string text = cssHex(theme::text);
    const std::string dim = cssHex(theme::textDim);
    const std::string link = cssHex(theme::link);
    const std::string code = cssHex(theme::code);
    const std::string accent = cssHex(theme::accent);
    const std::string sel = cssHex(theme::selection);

    std::string css;
    css.reserve(2400);
    css += ":root{color-scheme:dark;}\n";
    css += "html,body{margin:0;padding:0;background:" + bg + ";color:" + text + ";";
    css += "font-family:\"Segoe UI\",\"Yu Gothic UI\",sans-serif;font-size:14px;line-height:1.68;word-wrap:break-word;}\n";
    css += "::selection{background:" + sel + ";}\n";
    css += "#md-body{max-width:820px;margin:0 auto;padding:20px 28px 64px;box-sizing:border-box;}\n";
    css += "h1,h2,h3,h4,h5,h6{margin:1.35em 0 0.55em;font-weight:600;line-height:1.3;color:" + text + ";}\n";
    css += "h1{font-size:1.85em;padding-bottom:0.3em;border-bottom:1px solid " + border + ";}\n";
    css += "h2{font-size:1.45em;padding-bottom:0.25em;border-bottom:1px solid " + border + ";}\n";
    css += "h3{font-size:1.2em;}\n";
    css += "h1:first-child,h2:first-child,h3:first-child{margin-top:0;}\n";
    css += "p{margin:0.75em 0;}\n";
    css += "a{color:" + link + ";text-decoration:none;}\n";
    css += "a:hover{text-decoration:underline;}\n";
    css += "hr{border:0;border-top:1px solid " + border + ";margin:1.5em 0;}\n";
    css += "blockquote{margin:0.9em 0;padding:4px 16px;border-left:3px solid " + border + ";color:" + dim + ";background:" + subtle +
           ";border-radius:0 4px 4px 0;}\n";
    css += "blockquote>:first-child{margin-top:0;}blockquote>:last-child{margin-bottom:0;}\n";
    css += "code,pre{font-family:\"Cascadia Mono\",Consolas,monospace;color:" + code + ";}\n";
    css += "code{background:" + panel + ";padding:2px 5px;border-radius:4px;font-size:0.92em;}\n";
    css += "pre{background:" + panel + ";border:1px solid " + border + ";border-radius:6px;padding:12px 14px;overflow-x:auto;line-height:1.5;}\n";
    css += "pre code{background:transparent;padding:0;border-radius:0;font-size:0.92em;}\n";
    css += "table{border-collapse:collapse;width:100%;margin:1em 0;display:block;overflow-x:auto;}\n";
    css += "th,td{border:1px solid " + border + ";padding:6px 12px;}\n";
    css += "th{background:" + panel + ";font-weight:600;}\n";
    css += "tr:nth-child(even) td{background:" + subtle + ";}\n";
    css += "ul,ol{padding-left:1.7em;margin:0.6em 0;}\n";
    css += "li{margin:0.25em 0;}\n";
    css += "li.task-list-item{list-style:none;margin-left:-1.35em;}\n";
    css += "input.task-list-item-checkbox{margin-right:0.5em;accent-color:" + accent + ";vertical-align:middle;}\n";
    css += "img{max-width:100%;height:auto;border-radius:4px;}\n";
    css += "del{color:" + dim + ";}\n";
    css += "details{border:1px solid " + border + ";border-radius:6px;padding:8px 12px;margin:0.8em 0;background:" + subtle + ";}\n";
    css += "summary{cursor:pointer;font-weight:600;}\n";
    css += ".md-empty{color:" + dim + ";text-align:center;margin-top:32vh;font-size:14px;}\n";
    return css;
}

std::string markdownDocument(std::string_view bodyHtml, std::string_view baseUrl, bool remoteImages) {
    std::string doc;
    doc.reserve(bodyHtml.size() + 3000);
    doc += "<!doctype html>\n<html>\n<head>\n<meta charset=\"utf-8\">\n";
    doc += "<meta http-equiv=\"Content-Security-Policy\" content=\"" + htmlAttrEscape(markdownCsp(remoteImages)) + "\">\n";
    if (!baseUrl.empty()) {
        doc += "<base href=\"" + htmlAttrEscape(baseUrl) + "\">\n";
    }
    doc += "<style>\n";
    doc += markdownCss();
    // data-remote は、中身だけを差し替えるときに、許可の違う文書へ入れないための印
    doc += "</style>\n</head>\n<body>\n";
    doc += remoteImages ? "<main id=\"md-body\" data-remote>" : "<main id=\"md-body\">";
    doc += bodyHtml;
    doc += "</main>\n</body>\n</html>\n";
    return doc;
}

std::string jsonEscapeForScript(std::string_view text) {
    std::string out;
    out.reserve(text.size() + text.size() / 8 + 2);
    out.push_back('"');
    for (size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '/':
                if (i > 0 && text[i - 1] == '<') out += "\\/";
                else out.push_back('/');
                break;
            default:
                if (c < 0x20) {
                    char buf[8]{};
                    std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else if (c == 0xE2 && i + 2 < text.size() && static_cast<unsigned char>(text[i + 1]) == 0x80 &&
                           (static_cast<unsigned char>(text[i + 2]) == 0xA8 || static_cast<unsigned char>(text[i + 2]) == 0xA9)) {
                    // U+2028 / U+2029 は JS 文字列リテラル内で安全のため退避する
                    out += static_cast<unsigned char>(text[i + 2]) == 0xA8 ? "\\u2028" : "\\u2029";
                    i += 2;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

}  // namespace app
