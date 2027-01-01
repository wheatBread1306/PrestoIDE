#include "app/session_adapter.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <unordered_set>
#include <utility>

#include "core/files.h"
#include "core/i18n.h"
#include "core/json.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;

namespace {

std::wstring getEnvWide(const wchar_t* name) {
    const DWORD need = GetEnvironmentVariableW(name, nullptr, 0);
    if (need == 0) return {};
    std::wstring buf(need, L'\0');
    const DWORD got = GetEnvironmentVariableW(name, buf.data(), need);
    if (got == 0 || got >= need) return {};
    buf.resize(got);
    return buf;
}

bool equalsIgnoreCaseWide(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
           CSTR_EQUAL;
}

bool isAsciiAlnum(wchar_t ch) {
    return (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z') || (ch >= L'0' && ch <= L'9');
}

int64_t fileMtimeUnix(const fs::path& p) {
    std::error_code ec;
    const auto ft = fs::last_write_time(p, ec);
    if (ec) return 0;
    const auto sys = std::chrono::clock_cast<std::chrono::system_clock>(ft);
    return std::chrono::duration_cast<std::chrono::seconds>(sys.time_since_epoch()).count();
}

std::string formatLocalTime(int64_t unixSec) {
    if (unixSec <= 0) return {};
    const std::time_t tt = static_cast<std::time_t>(unixSec);
    std::tm localTm{};
    if (localtime_s(&localTm, &tt) != 0) return {};
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d",
                  localTm.tm_year + 1900, localTm.tm_mon + 1, localTm.tm_mday,
                  localTm.tm_hour, localTm.tm_min);
    return std::string(buf);
}

// 1 行の JSON オブジェクトから、利用者の発言本文を取り出す。
// content が tool_result のみの配列であれば空文字を返す。
std::string extractUserPromptText(const json::Value& obj) {
    if (obj["type"].str() != "user") return {};
    const json::Value& msg = obj["message"];
    if (!msg.isObject()) return {};
    const json::Value& content = msg["content"];
    if (content.isString()) {
        return content.string;
    }
    if (content.isArray()) {
        std::string combined;
        for (const auto& item : content.array) {
            if (!item.isObject()) continue;
            if (item["type"].str() != "text") continue;
            const std::string part = item["text"].str();
            if (part.empty()) continue;
            if (!combined.empty()) combined.push_back(' ');
            combined += part;
        }
        return combined;
    }
    return {};
}

bool hasNonSpace(std::string_view s) {
    for (const unsigned char ch : s) {
        if (ch > ' ') return true;
    }
    return false;
}

struct ParsedSession {
    std::vector<json::Value> objs;
    std::unordered_map<std::string, size_t> byUuid;
    std::string lastPromptLeafUuid;
    std::string lastPromptText;
    size_t latestUuidIdx = static_cast<size_t>(-1);
    std::string latestUuidTimestamp;
    bool fileOpened = false;
    bool tooLarge = false;  // 上限まで読んで打ち切った
};

// 別のプログラムが書くファイルなので、読む量を限る
constexpr size_t kMaxSessionLineBytes = 32u * 1024u * 1024u;
constexpr uint64_t kMaxSessionFileBytes = 256u * 1024u * 1024u;

// 1 行読む。長すぎる行は捨てて空にする。読んだ量は total に足し、上限を超えたら false
bool readSessionLine(std::istream& in, std::string& line, uint64_t& total) {
    line.clear();
    bool tooLong = false;
    char chunk[64 * 1024];
    for (;;) {
        in.getline(chunk, sizeof(chunk));
        const auto got = static_cast<size_t>(in.gcount());
        const bool partial = in.fail() && !in.eof() && got == sizeof(chunk) - 1;  // 行がまだ続く
        if (got == 0) return !line.empty() || tooLong;  // 終わりか、読み取りの失敗
        total += got;
        if (total > kMaxSessionFileBytes) return false;
        const size_t n = partial || in.eof() ? got : got - 1;  // 改行は gcount に入る
        if (line.size() + n > kMaxSessionLineBytes) {
            tooLong = true;
            line.clear();
        }
        if (!tooLong) line.append(chunk, n);
        if (!partial) return true;
        in.clear();
    }
}

ParsedSession parseJsonlFile(const fs::path& file) {
    ParsedSession out;
    std::ifstream in(file, std::ios::binary);
    if (!in) return out;
    out.fileOpened = true;

    std::string line;
    uint64_t total = 0;
    while (readSessionLine(in, line, total)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!hasNonSpace(line)) continue;
        json::Value obj;
        try {
            obj = json::parse(line);
        } catch (...) {
            // 壊れた JSON 行は読み飛ばして続行する
            continue;
        }
        if (!obj.isObject()) continue;

        const size_t idx = out.objs.size();
        const std::string type = obj["type"].str();
        if (type == "last-prompt") {
            const std::string leaf = obj["leafUuid"].str();
            if (!leaf.empty()) out.lastPromptLeafUuid = leaf;
            const std::string lp = obj["lastPrompt"].str();
            if (!lp.empty()) out.lastPromptText = lp;
        }

        const std::string uuid = obj["uuid"].str();
        if (!uuid.empty()) {
            out.byUuid[uuid] = idx;
            const std::string ts = obj["timestamp"].str();
            if (out.latestUuidIdx == static_cast<size_t>(-1) ||
                (!ts.empty() && ts >= out.latestUuidTimestamp) ||
                ts.empty()) {
                out.latestUuidIdx = idx;
                if (!ts.empty()) out.latestUuidTimestamp = ts;
            }
        }
        out.objs.push_back(std::move(obj));
    }
    out.tooLarge = total > kMaxSessionFileBytes;
    return out;
}

// 主の流れ (最後の葉 -> 根) を時系列順 (根 -> 葉) で返す
std::vector<SessionPrompt> extractMainBranchPrompts(const ParsedSession& parsed) {
    std::string leaf;
    if (!parsed.lastPromptLeafUuid.empty() && parsed.byUuid.contains(parsed.lastPromptLeafUuid)) {
        leaf = parsed.lastPromptLeafUuid;
    } else if (parsed.latestUuidIdx != static_cast<size_t>(-1)) {
        leaf = parsed.objs[parsed.latestUuidIdx]["uuid"].str();
    }
    if (leaf.empty()) return {};

    std::unordered_set<std::string> visited;
    std::vector<size_t> chain;
    std::string cur = leaf;
    while (!cur.empty()) {
        if (!visited.insert(cur).second) break;
        const auto it = parsed.byUuid.find(cur);
        if (it == parsed.byUuid.end()) break;
        chain.push_back(it->second);
        cur = parsed.objs[it->second]["parentUuid"].str();
    }
    std::reverse(chain.begin(), chain.end());

    std::vector<SessionPrompt> prompts;
    for (const size_t idx : chain) {
        const json::Value& o = parsed.objs[idx];
        const std::string raw = extractUserPromptText(o);
        if (!hasNonSpace(raw)) continue;
        SessionPrompt sp;
        sp.uuid = o["uuid"].str();
        sp.text = truncateSessionText(raw, 200);
        sp.timestamp = truncateSessionText(o["timestamp"].str(), 40);
        prompts.push_back(std::move(sp));
    }
    return prompts;
}

}  // namespace

std::string claudeProjectFolderName(const fs::path& cwd) {
    if (cwd.empty()) return {};
    std::error_code ec;
    fs::path abs = cwd.is_absolute() ? cwd : fs::absolute(cwd, ec);
    if (ec || abs.empty()) abs = cwd;
    abs = abs.lexically_normal().make_preferred();

    std::wstring w = abs.wstring();
    while (w.size() > 1 && (w.back() == L'\\' || w.back() == L'/')) {
        if (w.size() == 3 && w[1] == L':') break;  // "C:\" はそのまま
        w.pop_back();
    }

    std::string out;
    out.reserve(w.size());
    for (const wchar_t ch : w) {
        if (isAsciiAlnum(ch)) {
            out.push_back(static_cast<char>(ch));
        } else {
            out.push_back('-');
        }
    }
    return out;
}

fs::path claudeProjectsDir() {
    const std::wstring cfg = getEnvWide(L"CLAUDE_CONFIG_DIR");
    if (!cfg.empty()) {
        return fs::path(cfg) / L"projects";
    }
    const std::wstring home = getEnvWide(L"USERPROFILE");
    if (!home.empty()) {
        return fs::path(home) / L".claude" / L"projects";
    }
    return {};
}

std::string truncateSessionText(std::string_view utf8, size_t maxChars) {
    // 改行・タブを空白に潰し、連続空白を 1 つにする
    std::string clean;
    clean.reserve(utf8.size());
    bool prevSpace = true;
    for (size_t k = 0; k < utf8.size(); ++k) {
        const auto ch = static_cast<unsigned char>(utf8[k]);
        const auto at = [&](size_t n) { return k + n < utf8.size() ? static_cast<unsigned char>(utf8[k + n]) : 0; };
        // 表示を崩す文字は捨てる: C1 制御文字と、文字の向きを変える U+202A..202E、U+2066..2069
        if (ch == 0xC2 && at(1) >= 0x80 && at(1) <= 0x9F) {
            k += 1;
            continue;
        }
        if (ch == 0xE2 && ((at(1) == 0x80 && at(2) >= 0xAA && at(2) <= 0xAE) ||
                           (at(1) == 0x81 && at(2) >= 0xA6 && at(2) <= 0xA9))) {
            k += 2;
            continue;
        }
        if (ch == '\r' || ch == '\n' || ch == '\t' || ch == ' ') {
            if (!prevSpace) {
                clean.push_back(' ');
                prevSpace = true;
            }
        } else if (ch >= 0x20 && ch != 0x7F) {
            clean.push_back(static_cast<char>(ch));
            prevSpace = false;
        }
    }
    if (!clean.empty() && clean.back() == ' ') clean.pop_back();
    if (maxChars == 0) return {};

    size_t i = 0;
    size_t chars = 0;
    while (i < clean.size() && chars < maxChars) {
        const unsigned char b = static_cast<unsigned char>(clean[i]);
        size_t step = 1;
        if ((b & 0x80) == 0) step = 1;
        else if ((b & 0xE0) == 0xC0) step = 2;
        else if ((b & 0xF0) == 0xE0) step = 3;
        else if ((b & 0xF8) == 0xF0) step = 4;
        if (i + step > clean.size()) break;
        i += step;
        ++chars;
    }
    if (i < clean.size()) {
        clean.resize(i);
        clean += "…";
    }
    return clean;
}

std::string generateUuidV4() {
    GUID g{};
    if (FAILED(CoCreateGuid(&g))) {
        // 念のためのフォールバック
        const ULONGLONG t = GetTickCount64();
        g.Data1 = static_cast<unsigned long>(t);
        g.Data2 = static_cast<unsigned short>(GetCurrentProcessId());
        g.Data3 = static_cast<unsigned short>(GetCurrentThreadId());
    }
    // RFC 4122 version 4 / variant 10xx に揃える
    g.Data3 = static_cast<unsigned short>((g.Data3 & 0x0FFF) | 0x4000);
    g.Data4[0] = static_cast<unsigned char>((g.Data4[0] & 0x3F) | 0x80);

    char buf[40]{};
    std::snprintf(buf, sizeof(buf),
                  "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  g.Data1, g.Data2, g.Data3,
                  g.Data4[0], g.Data4[1],
                  g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    return std::string(buf);
}

ClaudeSessionAdapter::ClaudeSessionAdapter(fs::path projectsDirOverride)
    : projectsDirOverride_(std::move(projectsDirOverride)) {}

fs::path ClaudeSessionAdapter::resolveProjectsDir() const {
    if (!projectsDirOverride_.empty()) return projectsDirOverride_;
    return claudeProjectsDir();
}

fs::path ClaudeSessionAdapter::findProjectDir(const fs::path& projectsRoot, const fs::path& cwd) const {
    const std::string expected = claudeProjectFolderName(cwd);
    if (expected.empty() || projectsRoot.empty()) return {};

    const std::wstring expectedW = core::toWide(expected);
    const fs::path exact = projectsRoot / expectedW;
    std::error_code ec;
    if (fs::is_directory(exact, ec)) return exact;

    if (!fs::is_directory(projectsRoot, ec)) return {};
    for (const auto& entry : fs::directory_iterator(projectsRoot, ec)) {
        if (ec) break;
        if (!entry.is_directory(ec)) continue;
        if (equalsIgnoreCaseWide(entry.path().filename().wstring(), expectedW)) {
            return entry.path();
        }
    }
    return {};
}

fs::path ClaudeSessionAdapter::locateSessionFile(const std::string& sessionId) {
    if (!isSafeSessionId(sessionId)) return {};  // "..\\" などでフォルダーの外を指させない
    {
        std::lock_guard lock(cacheMutex_);
        if (auto it = sessionFileCache_.find(sessionId); it != sessionFileCache_.end()) {
            std::error_code ec;
            if (fs::is_regular_file(it->second, ec)) return it->second;
        }
    }

    const fs::path projectsRoot = resolveProjectsDir();
    std::error_code ec;
    if (projectsRoot.empty() || !fs::is_directory(projectsRoot, ec)) return {};

    const std::wstring wantFile = core::toWide(sessionId) + L".jsonl";
    for (const auto& dir : fs::directory_iterator(projectsRoot, ec)) {
        if (ec) break;
        if (!dir.is_directory(ec)) continue;
        const fs::path candidate = dir.path() / wantFile;
        if (fs::is_regular_file(candidate, ec)) {
            std::lock_guard lock(cacheMutex_);
            sessionFileCache_[sessionId] = candidate;
            return candidate;
        }
    }
    return {};
}

SessionListResult ClaudeSessionAdapter::listSessions(const fs::path& cwd) {
    SessionListResult res;
    const fs::path projectsRoot = resolveProjectsDir();
    if (projectsRoot.empty()) {
        res.error = core::tr("会話ファイルのフォルダーを特定できませんでした");
        return res;
    }
    const fs::path projDir = findProjectDir(projectsRoot, cwd);
    res.ok = true;
    if (projDir.empty()) return res;

    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(projDir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        const fs::path p = entry.path();
        if (!equalsIgnoreCaseWide(p.extension().wstring(), L".jsonl")) continue;

        const std::string id = core::toUtf8(p.stem().wstring());
        if (!isSafeSessionId(id)) continue;

        {
            std::lock_guard lock(cacheMutex_);
            sessionFileCache_[id] = p;
        }

        const ParsedSession parsed = parseJsonlFile(p);
        if (!parsed.fileOpened) continue;

        const auto prompts = extractMainBranchPrompts(parsed);
        SessionSummary sum;
        sum.id = id;
        sum.promptCount = static_cast<int>(prompts.size());
        sum.updatedAt = fileMtimeUnix(p);
        sum.updatedText = formatLocalTime(sum.updatedAt);
        if (!prompts.empty()) {
            sum.title = truncateSessionText(prompts.front().text, 80);
        } else if (!parsed.lastPromptText.empty()) {
            sum.title = truncateSessionText(parsed.lastPromptText, 80);
        } else {
            sum.title = id;
        }
        res.sessions.push_back(std::move(sum));
    }

    std::ranges::sort(res.sessions, [](const SessionSummary& a, const SessionSummary& b) {
        if (a.updatedAt != b.updatedAt) return a.updatedAt > b.updatedAt;
        return a.id < b.id;
    });
    return res;
}

SessionPromptsResult ClaudeSessionAdapter::prompts(const std::string& sessionId) {
    SessionPromptsResult res;
    const fs::path file = locateSessionFile(sessionId);
    if (file.empty()) {
        res.error = core::tr("会話ファイルが見つかりませんでした");
        return res;
    }
    const ParsedSession parsed = parseJsonlFile(file);
    if (!parsed.fileOpened) {
        res.error = core::tr("会話ファイルを開けませんでした");
        return res;
    }
    if (parsed.tooLarge) {
        res.error = core::tr("会話ファイルが大きすぎます");
        return res;
    }
    res.prompts = extractMainBranchPrompts(parsed);
    res.ok = true;
    return res;
}

SessionForkResult ClaudeSessionAdapter::fork(const std::string& sessionId,
                                             const std::string& beforePromptUuid,
                                             const fs::path& newCwd) {
    SessionForkResult res;
    if (beforePromptUuid.empty()) {
        res.error = core::tr("分岐する発言が指定されていません");
        return res;
    }
    const fs::path srcFile = locateSessionFile(sessionId);
    if (srcFile.empty()) {
        res.error = core::tr("元の会話ファイルが見つかりませんでした");
        return res;
    }
    const ParsedSession parsed = parseJsonlFile(srcFile);
    if (!parsed.fileOpened) {
        res.error = core::tr("元の会話ファイルを開けませんでした");
        return res;
    }
    if (parsed.tooLarge) {
        res.error = core::tr("会話ファイルが大きすぎます");
        return res;
    }

    const auto targetIt = parsed.byUuid.find(beforePromptUuid);
    if (targetIt == parsed.byUuid.end()) {
        res.error = core::tr("選んだ発言が会話ファイル内に見つかりませんでした");
        return res;
    }
    const json::Value& targetObj = parsed.objs[targetIt->second];
    if (targetObj["type"].str() != "user") {
        res.error = core::tr("この版の会話の形式には対応していません");
        return res;
    }

    // 選んだ発言の親から parentUuid を根までたどる
    const json::Value* targetParentVal = targetObj.find("parentUuid");
    if (targetParentVal && !targetParentVal->isNull() && !targetParentVal->isString()) {
        res.error = core::tr("この版の会話の形式には対応していません");
        return res;
    }

    std::unordered_set<std::string> keep;
    std::string cur = targetObj["parentUuid"].str();
    while (!cur.empty()) {
        if (!keep.insert(cur).second) {
            res.error = core::tr("この版の会話の形式には対応していません");
            return res;
        }
        const auto it = parsed.byUuid.find(cur);
        if (it == parsed.byUuid.end()) {
            res.error = core::tr("この版の会話の形式には対応していません");
            return res;
        }
        const json::Value& node = parsed.objs[it->second];
        const json::Value* pVal = node.find("parentUuid");
        if (pVal && !pVal->isNull() && !pVal->isString()) {
            res.error = core::tr("この版の会話の形式には対応していません");
            return res;
        }
        cur = node["parentUuid"].str();
    }

    const fs::path projectsRoot = resolveProjectsDir();
    if (projectsRoot.empty()) {
        res.error = core::tr("会話ファイルの保存先を特定できませんでした");
        return res;
    }

    fs::path dstDir = findProjectDir(projectsRoot, newCwd);
    if (dstDir.empty()) {
        const std::string folderName = claudeProjectFolderName(newCwd);
        if (folderName.empty()) {
            res.error = core::tr("分岐先のフォルダー名を決められませんでした");
            return res;
        }
        dstDir = projectsRoot / core::toWide(folderName);
    }

    const std::string newId = generateUuidV4();
    std::error_code ec;
    fs::path absNewCwd = newCwd.is_absolute() ? newCwd : fs::absolute(newCwd, ec);
    if (ec || absNewCwd.empty()) absNewCwd = newCwd;
    absNewCwd = absNewCwd.lexically_normal().make_preferred();
    const std::string newCwdUtf8 = core::pathUtf8(absNewCwd);

    std::string outBytes;
    outBytes.reserve(4096);
    for (const json::Value& orig : parsed.objs) {
        const std::string type = orig["type"].str();
        if (type == "last-prompt") continue;

        if (const json::Value* uuidVal = orig.find("uuid")) {
            if (!uuidVal->isString() || !keep.contains(uuidVal->string)) continue;
        }

        if (type == "file-history-snapshot") {
            const json::Value* msgIdVal = orig.find("messageId");
            if (!msgIdVal || !msgIdVal->isString() || !keep.contains(msgIdVal->string)) continue;
        }

        json::Value copy = orig;
        if (copy.find("sessionId") != nullptr) copy.set("sessionId", newId);
        if (copy.find("session_id") != nullptr) copy.set("session_id", newId);
        if (copy.find("cwd") != nullptr && !newCwdUtf8.empty()) copy.set("cwd", newCwdUtf8);
        outBytes += json::dump(copy);
        outBytes.push_back('\n');
    }

    fs::create_directories(dstDir, ec);
    const fs::path dstFile = dstDir / core::toWide(newId + ".jsonl");
    std::string writeErr;
    if (!core::writeFileAtomic(dstFile, outBytes, &writeErr)) {
        res.error = writeErr.empty() ? core::tr("分岐した会話ファイルの書き込みに失敗しました") : writeErr;
        return res;
    }

    {
        std::lock_guard lock(cacheMutex_);
        sessionFileCache_[newId] = dstFile;
    }

    res.ok = true;
    res.newSessionId = newId;
    res.newFilePath = dstFile;
    return res;
}

std::string ClaudeSessionAdapter::resumeCommand(const std::string& sessionId) const {
    return isSafeSessionId(sessionId) ? "claude --resume " + sessionId : std::string();
}

std::unique_ptr<SessionAdapter> createSessionAdapter(std::string_view toolId) {
    if (toolId == "claude") return std::make_unique<ClaudeSessionAdapter>();
    return nullptr;
}

bool hasSessionAdapter(std::string_view toolId) { return toolId == "claude"; }

}  // namespace app
