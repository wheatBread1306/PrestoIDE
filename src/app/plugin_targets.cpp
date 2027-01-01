#include "app/plugin_targets.h"

#include <algorithm>
#include <charconv>
#include <cwctype>
#include <regex>

#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"
#include "rpc/framing.h"

namespace app {

namespace fs = std::filesystem;

namespace {

std::wstring preferredPathW(const fs::path& p) {
    if (p.empty()) return {};
    fs::path copy = p;
    copy.make_preferred();
    return copy.wstring();
}

std::string lowerAscii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char ch : s) {
        if (ch >= 'A' && ch <= 'Z') out.push_back(static_cast<char>(ch - 'A' + 'a'));
        else out.push_back(static_cast<char>(ch));
    }
    return out;
}

int parseIntOrZero(std::string_view s) {
    if (s.empty()) return 0;
    int value = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (ec != std::errc{} || ptr != s.data() + s.size() || value < 0) return 0;
    return value;
}

void pushError(std::vector<std::string>* errors, std::string msg) {
    if (errors) errors->push_back(std::move(msg));
}

}  // namespace

namespace {
bool hasWildcard(std::string_view s) { return s.find_first_of("*?") != std::string_view::npos; }

// * は 0 文字以上、? は 1 文字。大文字小文字は区別しない
bool wildcardMatch(std::wstring_view pat, std::wstring_view text) {
    size_t p = 0, t = 0, star = std::wstring_view::npos, mark = 0;
    while (t < text.size()) {
        if (p < pat.size() && (pat[p] == L'?' || std::towlower(pat[p]) == std::towlower(text[t]))) {
            ++p, ++t;
        } else if (p < pat.size() && pat[p] == L'*') {
            star = p++, mark = t;
        } else if (star != std::wstring_view::npos) {
            p = star + 1, t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pat.size() && pat[p] == L'*') ++p;
    return p == pat.size();
}
}  // namespace

bool whenExists(const fs::path& folder, std::string_view pattern) {
    const fs::path rel = core::pathFromUtf8(pattern);
    std::error_code ec;
    if (!hasWildcard(pattern)) return fs::exists(folder / rel, ec);
    const std::wstring name = rel.filename().wstring();
    for (const auto& entry : fs::directory_iterator(folder / rel.parent_path(), ec)) {
        if (ec) break;
        if (entry.is_regular_file(ec) && wildcardMatch(name, entry.path().filename().wstring())) return true;
    }
    return false;
}

bool whenMatches(const fs::path& folder, std::string_view pattern, const fs::path& changed) {
    const fs::path rel = core::pathFromUtf8(pattern);
    if (!hasWildcard(pattern)) return core::samePath(changed, folder / rel);
    return core::samePath(changed.parent_path(), folder / rel.parent_path()) &&
           wildcardMatch(rel.filename().wstring(), changed.filename().wstring());
}

std::wstring expandArg(std::string_view arg, const Expand& e) {
    std::wstring out = core::toWide(arg);
    const std::pair<std::wstring_view, std::wstring> replacements[] = {
        {L"{plugin}", preferredPathW(e.plugin)},
        {L"{folder}", preferredPathW(e.folder)},
        {L"{file}", preferredPathW(e.file)},
        {L"{port}", std::to_wstring(e.port)},
    };
    for (const auto& [token, value] : replacements) {
        size_t pos = 0;
        while ((pos = out.find(token, pos)) != std::wstring::npos) {
            out.replace(pos, token.size(), value);
            pos += value.size();
        }
    }
    return out;
}

json::Value expandJson(const json::Value& v, const Expand& e) {
    switch (v.type) {
        case json::Value::Type::String:
            return json::Value(core::toUtf8(expandArg(v.string, e)));
        case json::Value::Type::Array: {
            json::Value out = json::Value::makeArray();
            out.array.reserve(v.array.size());
            for (const auto& item : v.array) out.push(expandJson(item, e));
            return out;
        }
        case json::Value::Type::Object: {
            json::Value out = json::Value::makeObject();
            out.object.reserve(v.object.size());
            for (const auto& m : v.object) out.set(m.key, expandJson(m.value, e));
            return out;
        }
        default:
            return v;
    }
}

fs::path resolveProgram(const std::wstring& name, const core::Environment& env) {
    if (name.empty()) return {};
    const fs::path p(name);
    std::error_code ec;
    if (p.is_absolute()) {
        return fs::is_regular_file(p, ec) ? p : fs::path{};
    }
    if (p.has_extension()) {
        return core::findOnPath(env, name);
    }
    for (const std::wstring_view ext : {L".exe", L".cmd", L".bat"}) {
        if (const fs::path found = core::findOnPath(env, name + std::wstring(ext)); !found.empty()) return found;
    }
    return {};
}

std::vector<PluginTarget> parseTargets(const json::Value& result, const std::string& plugin, const Expand& e,
                                       std::vector<std::string>* errors) {
    std::vector<PluginTarget> out;
    if (!result.isArray()) {
        pushError(errors, core::tr("presto/listTargets の結果が配列ではありません"));
        return out;
    }

    for (size_t i = 0; i < result.array.size(); ++i) {
        const auto& item = result.array[i];
        if (!item.isObject()) {
            pushError(errors, core::trf("{} 番目の対象がオブジェクトではありません", i));
            continue;
        }
        const std::string name = item["name"].str();
        if (name.empty()) {
            pushError(errors, core::trf("{} 番目の対象に name がありません", i));
            continue;
        }

        const json::Value* cmdVal = item.find("command");
        if (!cmdVal || !cmdVal->isArray() || cmdVal->array.empty()) {
            pushError(errors, core::trf("対象 '{}' の command が不正です", name));
            continue;
        }
        std::vector<std::wstring> cmd;
        bool badCmd = false;
        for (const auto& arg : cmdVal->array) {
            if (!arg.isString()) {
                badCmd = true;
                break;
            }
            cmd.push_back(expandArg(arg.string, e));
        }
        if (badCmd || cmd.front().empty()) {
            pushError(errors, core::trf("対象 '{}' の command に文字列でない要素があります", name));
            continue;
        }

        std::string kind = item["kind"].str();
        if (kind != "build" && kind != "run" && kind != "serve") kind = "run";

        fs::path cwd = e.folder;
        if (const json::Value* cwdVal = item.find("cwd"); cwdVal && cwdVal->isString() && !cwdVal->string.empty()) {
            fs::path p(expandArg(cwdVal->string, e));
            if (p.is_relative() && !e.folder.empty()) p = e.folder / p;
            cwd = p.lexically_normal();
        }

        std::vector<ProblemPattern> problems;
        if (const json::Value* probsVal = item.find("problems")) {
            if (!probsVal->isArray()) {
                pushError(errors, core::trf("対象 '{}' の problems が配列ではありません", name));
            } else {
                for (const auto& p : probsVal->array) {
                    if (!p.isObject()) {
                        pushError(errors, core::trf("対象 '{}' の problems の要素がオブジェクトではありません", name));
                        continue;
                    }
                    const std::string regex = p["regex"].str();
                    if (regex.empty()) {
                        pushError(errors, core::trf("対象 '{}' の problems に regex がありません", name));
                        continue;
                    }
                    try {
                        std::regex compiled(regex, std::regex_constants::ECMAScript);
                        (void)compiled;
                    } catch (const std::regex_error& err) {
                        pushError(errors, core::trf("対象 '{}' の problems の正規表現が不正です: {}", name, err.what()));
                        continue;
                    }
                    ProblemPattern pat;
                    pat.regex = regex;
                    pat.file = static_cast<int>(p["file"].integer(0));
                    pat.line = static_cast<int>(p["line"].integer(0));
                    pat.col = static_cast<int>(p["col"].integer(0));
                    pat.severity = static_cast<int>(p["severity"].integer(0));
                    pat.message = static_cast<int>(p["message"].integer(0));
                    pat.messageBefore = std::clamp(static_cast<int>(p["messageBefore"].integer(0)), 0, 20);
                    pat.messageSkip = p["messageSkip"].str();
                    if (!pat.messageSkip.empty()) {
                        try {
                            std::regex compiled(pat.messageSkip, std::regex_constants::ECMAScript);
                            (void)compiled;
                        } catch (const std::regex_error& err) {
                            pushError(errors, core::trf("対象 '{}' の problems の正規表現が不正です: {}", name, err.what()));
                            continue;
                        }
                    }
                    problems.push_back(std::move(pat));
                }
            }
        }

        std::string url = item["url"].str();
        if (!url.empty()) {
            try {
                std::regex compiled(url, std::regex_constants::ECMAScript);
                (void)compiled;
            } catch (const std::regex_error& err) {
                pushError(errors, core::trf("対象 '{}' の url の正規表現が不正です: {}", name, err.what()));
                url.clear();
            }
        }

        PluginTarget t;
        t.plugin = plugin;
        t.name = name;
        t.kind = std::move(kind);
        t.command = std::move(cmd);
        t.cwd = std::move(cwd);
        t.problems = std::move(problems);
        t.url = std::move(url);
        if (const json::Value* dbg = item.find("debug")) t.debug = *dbg;
        out.push_back(std::move(t));
    }
    return out;
}

namespace {
std::string trimmedCopy(std::string_view s) {
    const size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string_view::npos ? std::string() : std::string(s.substr(a, b - a + 1));
}
}  // namespace

std::optional<project::Diagnostic> matchProblem(const std::string& line, const std::vector<ProblemPattern>& patterns,
                                                const fs::path& folder, const std::function<std::optional<std::string>(int)>& before) {
    for (const auto& pat : patterns) {
        if (pat.regex.empty()) continue;
        std::smatch m;
        try {
            const std::regex re(pat.regex, std::regex_constants::ECMAScript);
            if (!std::regex_search(line, m, re)) continue;
        } catch (const std::regex_error&) {
            continue;
        }

        const auto group = [&](int idx) -> std::string {
            if (idx <= 0 || idx >= static_cast<int>(m.size()) || !m[static_cast<size_t>(idx)].matched) return {};
            return m[static_cast<size_t>(idx)].str();
        };

        project::Diagnostic d;
        const std::string fileStr = group(pat.file);
        if (!fileStr.empty()) {
            fs::path fp = core::pathFromUtf8(fileStr);
            if (fp.is_relative() && !folder.empty()) fp = folder / fp;
            d.file = fp.lexically_normal();
        }
        d.line = parseIntOrZero(group(pat.line));
        d.col = parseIntOrZero(group(pat.col));

        const std::string sev = lowerAscii(group(pat.severity));
        if (sev == "warning") d.severity = project::Severity::Warning;
        else if (sev == "note" || sev == "info") d.severity = project::Severity::Note;
        else d.severity = project::Severity::Error;

        if (pat.message) {
            d.message = group(pat.message);
        } else if (pat.messageBefore > 0) {
            // 場所だけの行。内容は前の行にある (どの行を飛ばすかはプラグインが決める)
            std::optional<std::regex> skip;
            try {
                if (!pat.messageSkip.empty()) skip.emplace(pat.messageSkip, std::regex_constants::ECMAScript);
            } catch (const std::regex_error&) {
            }
            for (int back = 1; back <= pat.messageBefore && before; ++back) {
                const auto prev = before(back);
                if (!prev) break;
                const std::string t = trimmedCopy(*prev);
                if (t.empty() || (skip && std::regex_search(t, *skip))) continue;
                d.message = t;
                break;
            }
            if (d.message.empty()) d.message = core::tr("エラー");
        }
        if (d.message.empty()) d.message = line;
        return d;
    }
    return std::nullopt;
}

std::optional<std::string> matchUrl(const std::string& line, const std::string& urlRegex) {
    if (urlRegex.empty()) return std::nullopt;
    try {
        const std::regex re(urlRegex, std::regex_constants::ECMAScript);
        std::smatch m;
        if (std::regex_search(line, m, re) && m.size() >= 2 && m[1].matched) {
            // URL は ASCII。空白や制御文字、\\、枠の罫線 (┃ など) の手前で切る
            std::string url = m[1].str();
            const auto end = std::ranges::find_if(url, [](char ch) {
                const auto u = static_cast<unsigned char>(ch);
                return u <= 0x20 || u >= 0x7F || ch == '\\';  // \\ は JSON の中の改行 (\\n) など
            });
            url.erase(end, url.end());
            if (url.empty()) return std::nullopt;
            return url;
        }
    } catch (const std::regex_error&) {
        return std::nullopt;
    }
    return std::nullopt;
}

ListResult listTargets(const fs::path& exe, const std::vector<std::wstring>& args, const fs::path& cwd,
                       const core::Environment& env) {
    ListResult res;
    if (exe.empty()) {
        res.error = core::tr("プログラムが見つかりません");
        return res;
    }

    auto params = json::Value::makeObject().set("folder", core::pathUtf8(cwd));
    auto req = json::Value::makeObject()
                   .set("jsonrpc", "2.0")
                   .set("id", 1)
                   .set("method", "presto/listTargets")
                   .set("params", std::move(params));
    const std::string frame = rpc::encodeFrame(json::dump(req));

    const core::RunResult rr = core::run({.exe = exe, .args = args, .cwd = cwd, .env = &env}, 10000, frame);
    if (!rr.started) {
        res.error = rr.err.empty() ? std::string(core::tr("起動できませんでした")) : rr.err;
        return res;
    }
    if (rr.tooLarge) {
        res.error = core::tr("出力が大きすぎます");
        return res;
    }
    if (rr.timedOut) {
        res.error = core::tr("10 秒待っても答えがありませんでした");
        return res;
    }

    rpc::FrameDecoder decoder;
    const auto frames = decoder.feed(rr.out);
    if (decoder.broken()) {
        res.error = core::tr("応答の枠 (Content-Length) が壊れています");
        return res;
    }

    for (const auto& body : frames) {
        json::Value msg;
        try {
            msg = json::parse(body);
        } catch (const std::exception& e) {
            res.error = core::trf("応答の JSON が壊れています: {}", e.what());
            return res;
        }
        if (!msg.isObject()) continue;
        const json::Value* idVal = msg.find("id");
        if (!idVal || !idVal->isNumber() || idVal->integer() != 1) continue;
        if (const json::Value* err = msg.find("error"); err && !err->isNull()) {
            const std::string errMsg = err->isObject() ? (*err)["message"].str() : json::dump(*err);
            res.error = errMsg.empty() ? std::string(core::tr("エラーが返りました")) : errMsg;
            return res;
        }
        if (const json::Value* result = msg.find("result")) {
            res.ok = true;
            res.result = *result;
            return res;
        }
        res.error = core::tr("応答に result がありません");
        return res;
    }

    res.error = rr.err.empty() ? std::string(core::tr("応答がありませんでした")) : rr.err;
    return res;
}

}  // namespace app
