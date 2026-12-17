#include "app/ai_logic.h"

#include <algorithm>
#include <cctype>
#include <cstdint>

#include "core/text.h"

namespace app {

namespace fs = std::filesystem;

namespace {

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

bool isBatchFile(const fs::path& p) {
    const std::string ext = toLowerAscii(core::toUtf8(p.extension().wstring()));
    return ext == ".cmd" || ext == ".bat";
}

fs::path defaultCmdExe() {
    wchar_t buf[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"ComSpec", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return fs::path(buf);
    wchar_t sys[MAX_PATH]{};
    const UINT sn = GetSystemDirectoryW(sys, MAX_PATH);
    if (sn > 0 && sn < MAX_PATH) return fs::path(sys) / L"cmd.exe";
    return fs::path(L"C:\\Windows\\System32\\cmd.exe");
}

std::string formatDisplayCommand(std::string_view toolName, const std::vector<std::wstring>& args) {
    std::string out(toolName);
    for (const auto& a : args) {
        out.push_back(' ');
        out += core::toUtf8(core::quoteArg(a));
    }
    return out;
}

}  // namespace

int byteColToUtf16(std::string_view line, int byteCol) {
    if (byteCol <= 0) return 0;
    const size_t limit = std::min(static_cast<size_t>(byteCol), line.size());
    int utf16 = 0;
    size_t i = 0;
    while (i < limit) {
        const auto b = static_cast<unsigned char>(line[i]);
        if (b < 0x80) {
            i += 1;
            utf16 += 1;
        } else if ((b & 0xE0) == 0xC0) {
            i += 2;
            utf16 += 1;
        } else if ((b & 0xF0) == 0xE0) {
            i += 3;
            utf16 += 1;
        } else if ((b & 0xF8) == 0xF0) {
            i += 4;
            utf16 += 2;  // サロゲートペア
        } else {
            // 不正バイトや途中バイトは 1 バイト進める
            i += 1;
            utf16 += 1;
        }
    }
    return utf16;
}

int utf16ColToByte(std::string_view line, int utf16Col) {
    if (utf16Col <= 0) return 0;
    int utf16 = 0;
    size_t i = 0;
    while (i < line.size() && utf16 < utf16Col) {
        const auto b = static_cast<unsigned char>(line[i]);
        size_t step = 1;
        int units = 1;
        if (b < 0x80) {
            step = 1;
            units = 1;
        } else if ((b & 0xE0) == 0xC0) {
            step = 2;
            units = 1;
        } else if ((b & 0xF0) == 0xE0) {
            step = 3;
            units = 1;
        } else if ((b & 0xF8) == 0xF0) {
            step = 4;
            units = 2;
        }
        if (utf16 + units > utf16Col) break;
        i = std::min(i + step, line.size());
        utf16 += units;
    }
    return static_cast<int>(i);
}

std::string languageIdForPath(const fs::path& path) {
    const std::string name = toLowerAscii(core::toUtf8(path.filename().wstring()));
    if (name == "cmakelists.txt") return "cmake";
    const std::string ext = toLowerAscii(core::toUtf8(path.extension().wstring()));
    if (ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".hpp" || ext == ".hh" || ext == ".hxx" ||
        ext == ".h" || ext == ".inl" || ext == ".ipp" || ext == ".ixx") {
        return "cpp";
    }
    if (ext == ".c") return "c";
    if (ext == ".cmake") return "cmake";
    if (ext == ".json" || ext == ".jsonc") return "json";
    if (ext == ".md" || ext == ".markdown") return "markdown";
    if (ext == ".py") return "python";
    if (ext == ".js" || ext == ".mjs" || ext == ".cjs") return "javascript";
    if (ext == ".ts" || ext == ".mts" || ext == ".cts") return "typescript";
    if (ext == ".html" || ext == ".htm") return "html";
    if (ext == ".css") return "css";
    if (ext == ".ps1") return "powershell";
    if (ext == ".sh" || ext == ".bash") return "shellscript";
    if (ext == ".bat" || ext == ".cmd") return "bat";
    if (ext == ".xml" || ext == ".svg") return "xml";
    if (ext == ".yml" || ext == ".yaml") return "yaml";
    if (ext == ".toml") return "toml";
    return "plaintext";
}

json::Value makeSelectionChangedParams(const fs::path& filePath, std::string_view text, int startLine, int startChar,
                                       int endLine, int endChar, bool isEmpty) {
    auto start = json::Value::makeObject().set("line", startLine).set("character", startChar);
    auto end = json::Value::makeObject().set("line", endLine).set("character", endChar);
    auto sel = json::Value::makeObject()
                   .set("start", std::move(start))
                   .set("end", std::move(end))
                   .set("isEmpty", isEmpty);
    return json::Value::makeObject()
        .set("text", std::string(text))
        .set("filePath", core::pathUtf8(filePath))
        .set("fileUrl", core::pathToUri(filePath))
        .set("selection", std::move(sel));
}

json::Value makeAtMentionedParams(const fs::path& filePath, std::optional<int> lineStart, std::optional<int> lineEnd) {
    auto obj = json::Value::makeObject().set("filePath", core::pathUtf8(filePath));
    if (lineStart && lineEnd) {
        obj.set("lineStart", *lineStart).set("lineEnd", *lineEnd);
    }
    return obj;
}

std::vector<DetectedAiTool> detectAiTools(const core::Environment& env) {
    struct Def {
        const char* id;
        const char* displayName;
        const wchar_t* exeName;
        const wchar_t* cmdName;
    };
    static constexpr Def kDefs[] = {
        {"claude", "Claude Code", L"claude.exe", L"claude.cmd"},
        {"codex", "Codex CLI", L"codex.exe", L"codex.cmd"},
        {"agy", "Antigravity CLI", L"agy.exe", L"agy.cmd"},
    };
    std::vector<DetectedAiTool> found;
    for (const auto& d : kDefs) {
        fs::path p = core::findOnPath(env, d.exeName);
        if (p.empty()) p = core::findOnPath(env, d.cmdName);
        if (!p.empty()) {
            found.push_back({d.id, d.displayName, std::move(p)});
        }
    }
    return found;
}

std::optional<AiRegisterCommand> buildAiRegisterCommand(std::string_view toolId, const fs::path& toolPath,
                                                        const fs::path& prestoExe, const fs::path& cmdExe) {
    AiRegisterCommand cmd;
    cmd.toolId = std::string(toolId);
    const std::wstring exeW = prestoExe.wstring();
    std::vector<std::wstring> innerArgs;

    if (toolId == "claude") {
        cmd.displayName = "Claude Code";
        innerArgs = {L"mcp", L"add", L"--scope", L"user", L"presto-ide", L"--", exeW, L"--mcp"};
    } else if (toolId == "codex") {
        cmd.displayName = "Codex CLI";
        innerArgs = {L"mcp", L"add", L"presto-ide", L"--", exeW, L"--mcp"};
    } else if (toolId == "agy") {
        cmd.displayName = "Antigravity CLI";
        innerArgs = {L"mcp", L"add", L"presto-ide", L"--", exeW, L"--mcp"};
    } else {
        return std::nullopt;
    }

    cmd.displayCommand = formatDisplayCommand(toolId, innerArgs);
    if (isBatchFile(toolPath)) {
        cmd.exe = cmdExe.empty() ? defaultCmdExe() : cmdExe;
        // cmd /c " "<tool.cmd>" args... " の形にしてパス中の空白も安全に扱う
        cmd.rawArgs = L"/c \"" + core::buildCommandLine(toolPath, innerArgs) + L"\"";
    } else {
        cmd.exe = toolPath;
        cmd.args = std::move(innerArgs);
    }
    return cmd;
}

bool isAlreadyRegisteredOutput(std::string_view output) {
    const std::string lower = toLowerAscii(output);
    return lower.find("already exists") != std::string::npos ||
           lower.find("already registered") != std::string::npos ||
           lower.find("already configured") != std::string::npos ||
           lower.find("duplicate") != std::string::npos;
}

}  // namespace app
