// AI 連携 (MCP サーバー、選択通知、差分タブ、CLI ツールへの登録)
#include <windows.h>

#include <winver.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "Scintilla.h"
#include "app/ai_logic.h"
#include "app/ai_service.h"
#include "app/code_timer.h"
#include "app/features.h"
#include "app/lang_service.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/json.h"
#include "core/process.h"
#include "core/text.h"
#include "editor/diff_view.h"
#include "mcp/host.h"
#include "ui/controls.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr UINT kSelectionDebounceMs = 100;
constexpr uintmax_t kAsyncReadThresholdBytes = 512 * 1024;
constexpr const char* kFallbackVersion = "0.1.10";

fs::path currentExePath() {
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    buf.resize(n);
    return fs::path(buf);
}

std::string appVersionString() {
    const fs::path exe = currentExePath();
    if (exe.empty()) return kFallbackVersion;
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &handle);
    if (size == 0) return kFallbackVersion;
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(exe.c_str(), 0, size, data.data())) return kFallbackVersion;
    VS_FIXEDFILEINFO* info = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &len) || !info ||
        len < sizeof(VS_FIXEDFILEINFO)) {
        return kFallbackVersion;
    }
    return std::to_string(HIWORD(info->dwFileVersionMS)) + "." + std::to_string(LOWORD(info->dwFileVersionMS)) + "." +
           std::to_string(HIWORD(info->dwFileVersionLS));
}

json::Value emptyObjectSchema() {
    return json::Value::makeObject().set("type", "object").set("properties", json::Value::makeObject());
}

json::Value propString(const char* desc) {
    return json::Value::makeObject().set("type", "string").set("description", desc);
}

json::Value propBool(const char* desc) {
    return json::Value::makeObject().set("type", "boolean").set("description", desc);
}

json::Value propNumber(const char* desc) {
    return json::Value::makeObject().set("type", "number").set("description", desc);
}

json::Value makeArray(std::initializer_list<const char*> items) {
    auto arr = json::Value::makeArray();
    for (const char* s : items) arr.push(s);
    return arr;
}

std::string transportLabel(mcp::TransportKind k) {
    switch (k) {
        case mcp::TransportKind::WebSocket: return "WebSocket";
        case mcp::TransportKind::NamedPipe: return "NamedPipe";
        case mcp::TransportKind::Other: return "Other";
    }
    return "Other";
}

std::string trimOutput(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t start = 0;
    while (start < s.size() && (s[start] == '\r' || s[start] == '\n' || s[start] == ' ' || s[start] == '\t')) ++start;
    if (start > 0) s.erase(0, start);
    if (s.size() > 240) {
        s.resize(240);
        s += "...";
    }
    return s;
}

// ファイル内の指定行テキスト (0 始まり) を取得する (UTF-16 列変換用)
std::string lineFromText(std::string_view text, int targetLine) {
    if (targetLine < 0) return {};
    int line = 0;
    size_t pos = 0;
    while (pos <= text.size()) {
        const size_t nl = text.find('\n', pos);
        if (line == targetLine) {
            size_t end = (nl == std::string_view::npos) ? text.size() : nl;
            if (end > pos && text[end - 1] == '\r') --end;
            return std::string(text.substr(pos, end - pos));
        }
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
        ++line;
    }
    return {};
}

class AiFeature final : public Feature, public AiService {
public:
    explicit AiFeature(Shell& shell)
        : shell_(shell),
          alive_(std::make_shared<bool>(true)),
          selectionTimer_([this] { sendSelectionChanged(); }) {
        shell_.ai = this;
        addCommands();

        shell_.addTerminalEnv([this] {
            ensureHost();  // ターミナルが先に始まる場合 (前回パネルを開いたまま閉じたなど) は、ここで始める
            return host_ ? host_->terminalEnv() : std::vector<std::pair<std::string, std::string>>{};
        });

        auto& ed = shell_.editor();
        ed.caretMoved.connect([this] { onSelectionChanged(); });
        ed.activated.connect([this](editor::Document*) { onSelectionChanged(); });

        // 待ち受けの用意 (Winsock、パイプ、lock ファイル) は最初の描画の後に回す。起動を遅くしないため
        shell_.projectOpened.connect([this] { ensureHost(); });

        shell_.addTestState("ai", [this] { return testState(); });
        shell_.addTestOp("ai.pressDiff", [this](const json::Value& v) { return testPressDiff(v); });
    }

    ~AiFeature() override {
        if (shell_.ai == this) shell_.ai = nullptr;
        *alive_ = false;
        selectionTimer_.stop();
        rejectAllDiffs(false);
        if (host_) {
            host_->stop();
            host_.reset();
        }
    }

    // プラグインは利用者の権限で動くネイティブのプログラムなので、AI のようなパスの制限はしない
    void registerIdeTools(mcp::Server& server) override { registerTools(server, false); }

    void setExtraWorkspaceFolders(std::vector<fs::path> folders) override {
        extraWorkspaceFolders_ = std::move(folders);
        if (host_ && host_->running()) {
            host_->updateFolders(allWorkspaceFolders());
        }
    }

private:
    struct SelectionSnapshot {
        fs::path filePath;
        std::string text;
        int startLine = 0;
        int startChar = 0;
        int endLine = 0;
        int endChar = 0;
        bool isEmpty = true;
    };

    // 差分タブは開いた接続 (道具かプラグイン) のもの。ほかの接続は閉じたり置き換えたりできない。
    // 持ち主が切れた後は、つなぎ直した道具が片付けられるように、どの接続からも扱える。利用者はいつでも閉じられる
    struct DiffEntry {
        mcp::ConnectionId owner = 0;
        std::string tabName;
        std::string tabId;
        fs::path oldFilePath;
        std::unique_ptr<editor::DiffView> view;
        mcp::Respond respond;
        bool settled = false;
    };

    void ensureHost() {
        if (!host_ && !shell_.root().empty()) startHost();
    }

    void startHost() {
        host_ = std::make_unique<mcp::Host>(shell_.post(), appVersionString());
        registerTools(host_->server(), true);
        host_->server().setOnClientsChanged([this] { updateStatus(); });

        const auto res = host_->start(allWorkspaceFolders());
        if (!res.ok) {
            startError_ = res.error;
            shell_.setProblems(
                "ai",
                {{core::tr("AI 連携 (MCP サーバー) を起動できませんでした"),
                  res.error,
                  core::tr("ポートまたは名前付きパイプが競合していないか確認し、ウィンドウを開き直してください")}});
            shell_.setStatus(StatusSlot::Ai, core::tr("AI 停止"), theme::warning, "ai.status");
            return;
        }
        startError_.clear();
        shell_.setProblems("ai", {});
        updateStatus();
    }

    void updateStatus() {
        if (!host_ || !host_->running()) {
            if (!startError_.empty()) {
                shell_.setStatus(StatusSlot::Ai, core::tr("AI 停止"), theme::warning, "ai.status");
            } else {
                shell_.setStatus(StatusSlot::Ai, "");
            }
            return;
        }
        const size_t count = host_->server().clients().size();
        if (count > 0) {
            shell_.setStatus(StatusSlot::Ai, "AI " + std::to_string(count), theme::text, "ai.status");
        } else {
            shell_.setStatus(StatusSlot::Ai, "AI", theme::textDim, "ai.status");
        }
    }

    static fs::path canonicalPath(const fs::path& p) {
        std::error_code ec;
        const fs::path norm = fs::weakly_canonical(p, ec);
        return ec ? p.lexically_normal() : norm;
    }

    // nullopt は AI には開かせないパス
    std::optional<fs::path> resolvePath(const std::string& raw, bool fromAi) const {
        std::vector<fs::path> folders;
        if (fromAi) {
            folders = allWorkspaceFolders();
            // 解決する前の書き方でも中とみなす (ネットワークドライブのフォルダーは、解決すると UNC になる)
            folders.push_back(shell_.root());
            folders.insert(folders.end(), extraWorkspaceFolders_.begin(), extraWorkspaceFolders_.end());
        }
        return resolveToolPath(raw, shell_.root(), folders, fromAi, canonicalPath);
    }

    static mcp::ToolResult refusedPathResult() {
        return mcp::ToolResult::errorText(
            "Network and device paths outside the workspace folders are not allowed, including links that lead to them");
    }

    std::optional<SelectionSnapshot> captureSelection() const {
        const editor::Document* doc = shell_.editor().active();
        if (!doc) return std::nullopt;
        const lsp::Range sel = shell_.editor().selection();
        const bool isEmpty = (sel.start.line == sel.end.line && sel.start.col == sel.end.col);
        const std::string startLineText = doc->lineText(sel.start.line);
        const std::string endLineText = (sel.end.line == sel.start.line) ? startLineText : doc->lineText(sel.end.line);

        SelectionSnapshot snap;
        snap.filePath = doc->path();
        snap.startLine = sel.start.line;
        snap.startChar = byteColToUtf16(startLineText, sel.start.col);
        snap.endLine = sel.end.line;
        snap.endChar = byteColToUtf16(endLineText, sel.end.col);
        snap.isEmpty = isEmpty;

        if (!isEmpty) {
            if (sel.start.line == sel.end.line) {
                const size_t s = std::min(static_cast<size_t>(std::max(sel.start.col, 0)), startLineText.size());
                const size_t e = std::min(static_cast<size_t>(std::max(sel.end.col, 0)), startLineText.size());
                if (e >= s) snap.text = startLineText.substr(s, e - s);
            } else {
                const size_t s = std::min(static_cast<size_t>(std::max(sel.start.col, 0)), startLineText.size());
                snap.text = startLineText.substr(s);
                for (int line = sel.start.line + 1; line < sel.end.line; ++line) {
                    snap.text.push_back('\n');
                    snap.text += doc->lineText(line);
                }
                snap.text.push_back('\n');
                const size_t e = std::min(static_cast<size_t>(std::max(sel.end.col, 0)), endLineText.size());
                snap.text += endLineText.substr(0, e);
            }
        }
        return snap;
    }

    static json::Value selectionResultJson(const std::optional<SelectionSnapshot>& snap) {
        if (!snap) {
            auto emptyPos = json::Value::makeObject().set("line", 0).set("character", 0);
            auto emptyEnd = json::Value::makeObject().set("line", 0).set("character", 0);
            return json::Value::makeObject()
                .set("success", false)
                .set("text", "")
                .set("filePath", "")
                .set("fileUrl", "")
                .set("selection",
                     json::Value::makeObject()
                         .set("start", std::move(emptyPos))
                         .set("end", std::move(emptyEnd))
                         .set("isEmpty", true));
        }
        auto obj = makeSelectionChangedParams(snap->filePath, snap->text, snap->startLine, snap->startChar,
                                              snap->endLine, snap->endChar, snap->isEmpty);
        obj.set("success", true);
        return obj;
    }

    void onSelectionChanged() {
        auto snap = captureSelection();
        if (snap) {
            latestSelection_ = *snap;
            if (host_ && host_->running()) {
                selectionTimer_.start(kSelectionDebounceMs);
            }
        }
    }

    void sendSelectionChanged() {
        if (!host_ || !host_->running()) return;
        const auto snap = captureSelection();
        if (!snap) return;
        latestSelection_ = *snap;
        host_->server().notifyAll("selection_changed",
                                  makeSelectionChangedParams(snap->filePath, snap->text, snap->startLine,
                                                             snap->startChar, snap->endLine, snap->endChar,
                                                             snap->isEmpty));
    }

    std::vector<fs::path> allWorkspaceFolders() const {
        std::vector<fs::path> out;
        auto addUnique = [&](const fs::path& p) {
            if (p.empty()) return;
            const fs::path candidate = canonicalPath(p);
            const std::wstring key = candidate.wstring();
            for (const auto& existing : out) {
                if (_wcsicmp(existing.c_str(), key.c_str()) == 0) return;
            }
            out.push_back(candidate);
        };
        addUnique(shell_.root());
        for (const auto& f : extraWorkspaceFolders_) addUnique(f);
        return out;
    }

    // ---- MCP ツール登録 ----

    // fromAi: AI の道具からの呼び出し (パスを制限する)。false はプラグイン
    void registerTools(mcp::Server& server, bool fromAi) {
        // 1. getWorkspaceFolders
        server.registerTool({
            .name = "getWorkspaceFolders",
            .description = "Get the workspace folders currently open in PrestoIDE.",
            .inputSchema = emptyObjectSchema(),
            .call = [this](const json::Value&, mcp::Respond respond) {
                auto folders = json::Value::makeArray();
                const auto all = allWorkspaceFolders();
                std::string rootStr = shell_.root().empty() ? std::string() : core::pathUtf8(shell_.root());
                for (const auto& folder : all) {
                    const std::string pStr = core::pathUtf8(folder);
                    const std::string name = core::toUtf8(
                        folder.has_filename() ? folder.filename().wstring() : folder.wstring());
                    folders.push(json::Value::makeObject()
                                     .set("name", name)
                                     .set("uri", core::pathToUri(folder))
                                     .set("path", pStr));
                }
                auto res = json::Value::makeObject()
                               .set("success", true)
                               .set("folders", std::move(folders))
                               .set("rootPath", rootStr);
                respond(mcp::ToolResult::okText(json::dump(res)));
            },
        });

        // 2. getOpenEditors
        server.registerTool({
            .name = "getOpenEditors",
            .description = "List all open editor tabs in PrestoIDE.",
            .inputSchema = emptyObjectSchema(),
            .call = [this](const json::Value&, mcp::Respond respond) {
                const editor::Document* active = shell_.editor().active();
                auto tabs = json::Value::makeArray();
                for (const editor::Document* d : shell_.editor().documents()) {
                    if (!d) continue;
                    tabs.push(json::Value::makeObject()
                                  .set("uri", core::pathToUri(d->path()))
                                  .set("isActive", d == active)
                                  .set("label", core::toUtf8(d->path().filename().wstring()))
                                  .set("languageId", languageIdForPath(d->path()))
                                  .set("isDirty", d->dirty()));
                }
                respond(mcp::ToolResult::okText(
                    json::dump(json::Value::makeObject().set("tabs", std::move(tabs)))));
            },
        });

        // 3. getCurrentSelection
        server.registerTool({
            .name = "getCurrentSelection",
            .description = "Get the current text selection and cursor position in the active editor.",
            .inputSchema = emptyObjectSchema(),
            .call = [this](const json::Value&, mcp::Respond respond) {
                const auto snap = captureSelection();
                if (snap) latestSelection_ = *snap;
                respond(mcp::ToolResult::okText(json::dump(selectionResultJson(snap))));
            },
        });

        // 4. getLatestSelection
        server.registerTool({
            .name = "getLatestSelection",
            .description = "Get the most recent text selection from the editor, even if focus moved elsewhere.",
            .inputSchema = emptyObjectSchema(),
            .call = [this](const json::Value&, mcp::Respond respond) {
                const auto current = captureSelection();
                if (current) latestSelection_ = *current;
                respond(mcp::ToolResult::okText(json::dump(selectionResultJson(latestSelection_))));
            },
        });

        // 5. openFile
        server.registerTool({
            .name = "openFile",
            .description = "Open a file in PrestoIDE and optionally select a range matching startText and endText.",
            .inputSchema = json::Value::makeObject()
                               .set("type", "object")
                               .set("properties",
                                    json::Value::makeObject()
                                        .set("filePath", propString("Absolute or workspace-relative path to open"))
                                        .set("preview", propBool("Whether to open as a preview tab"))
                                        .set("line", propNumber("1-based line to put the caret on (ignored when startText is given)"))
                                        .set("startText", propString("Text fragment marking selection start"))
                                        .set("endText", propString("Text fragment marking selection end"))
                                        .set("selectToEndOfLine",
                                             propBool("Extend selection to the end of the matched endText line"))
                                        .set("makeFrontmost", propBool("Bring the opened editor tab to front")))
                               .set("required", makeArray({"filePath"})),
            .call = [this, fromAi](const json::Value& args, mcp::Respond respond) {
                handleOpenFile(args, std::move(respond), fromAi);
            },
        });

        // 6. getDiagnostics
        server.registerTool({
            .name = "getDiagnostics",
            .description = "Get current clangd and build diagnostics for a specific file URI or all files.",
            .inputSchema = json::Value::makeObject()
                               .set("type", "object")
                               .set("properties",
                                    json::Value::makeObject().set(
                                        "uri", propString("Optional file:// URI to filter diagnostics"))),
            .call = [this](const json::Value& args, mcp::Respond respond) {
                handleGetDiagnostics(args, std::move(respond));
            },
        });

        // 7. checkDocumentDirty
        server.registerTool({
            .name = "checkDocumentDirty",
            .description = "Check whether a document has unsaved changes in PrestoIDE.",
            .inputSchema = json::Value::makeObject()
                               .set("type", "object")
                               .set("properties",
                                    json::Value::makeObject().set("filePath", propString("Path to the file to check")))
                               .set("required", makeArray({"filePath"})),
            .call = [this, fromAi](const json::Value& args, mcp::Respond respond) {
                const auto resolved = resolvePath(args["filePath"].str(), fromAi);
                if (!resolved) {
                    respond(refusedPathResult());
                    return;
                }
                const fs::path& path = *resolved;
                if (path.empty()) {
                    respond(mcp::ToolResult::errorText("filePath is required"));
                    return;
                }
                const editor::Document* doc = shell_.editor().find(path);
                auto res = json::Value::makeObject()
                               .set("success", true)
                               .set("filePath", core::pathUtf8(path))
                               .set("isDirty", doc != nullptr && doc->dirty())
                               .set("isUntitled", false);
                respond(mcp::ToolResult::okText(json::dump(res)));
            },
        });

        // 8. saveDocument
        server.registerTool({
            .name = "saveDocument",
            .description = "Save an open document to disk in PrestoIDE.",
            .inputSchema = json::Value::makeObject()
                               .set("type", "object")
                               .set("properties",
                                    json::Value::makeObject().set("filePath", propString("Path to the file to save")))
                               .set("required", makeArray({"filePath"})),
            .call = [this, fromAi](const json::Value& args, mcp::Respond respond) {
                const auto resolved = resolvePath(args["filePath"].str(), fromAi);
                if (!resolved) {
                    respond(refusedPathResult());
                    return;
                }
                const fs::path& path = *resolved;
                if (path.empty()) {
                    respond(mcp::ToolResult::errorText("filePath is required"));
                    return;
                }
                // 制限モードでは、AI にファイルを書き換えさせない (保存は利用者が行う)
                if (fromAi && !shell_.root().empty() && !shell_.trusted()) {
                    respond(mcp::ToolResult::errorText(
                        "PrestoIDE is in restricted mode for this folder; only the user can save files"));
                    return;
                }
                editor::Document* doc = shell_.editor().find(path);
                if (!doc) {
                    auto res = json::Value::makeObject()
                                   .set("success", false)
                                   .set("filePath", core::pathUtf8(path))
                                   .set("saved", false)
                                   .set("message", "Document is not open");
                    respond(mcp::ToolResult::okText(json::dump(res)));
                    return;
                }
                const bool saved = shell_.editor().save(doc);
                auto res = json::Value::makeObject()
                               .set("success", saved)
                               .set("filePath", core::pathUtf8(path))
                               .set("saved", saved)
                               .set("message", saved ? "Document saved" : "Failed to save document");
                respond(mcp::ToolResult::okText(json::dump(res)));
            },
        });

        // 9. openDiff
        server.registerTool({
            .name = "openDiff",
            .description =
                "Open a side-by-side diff tab in PrestoIDE and wait until the user accepts or rejects the proposed changes.",
            .inputSchema =
                json::Value::makeObject()
                    .set("type", "object")
                    .set("properties",
                         json::Value::makeObject()
                             .set("old_file_path", propString("Path to the original file on disk"))
                             .set("new_file_path", propString("Path to the target file"))
                             .set("new_file_contents", propString("Proposed new full file contents"))
                             .set("tab_name", propString("Unique identifier and title for the diff tab")))
                    .set("required", makeArray({"old_file_path", "new_file_path", "new_file_contents", "tab_name"})),
            .callFrom = [this, fromAi](mcp::ConnectionId caller, const json::Value& args, mcp::Respond respond) {
                handleOpenDiff(args, std::move(respond), fromAi, caller);
            },
        });

        // 10. close_tab
        server.registerTool({
            .name = "close_tab",
            .description = "Close a diff tab by its tab_name, rejecting any pending openDiff request.",
            .inputSchema = json::Value::makeObject()
                               .set("type", "object")
                               .set("properties",
                                    json::Value::makeObject().set("tab_name", propString("Diff tab name to close")))
                               .set("required", makeArray({"tab_name"})),
            .callFrom = [this](mcp::ConnectionId caller, const json::Value& args, mcp::Respond respond) {
                const std::string tabName = args["tab_name"].str();
                if (tabName.empty()) {
                    respond(mcp::ToolResult::errorText("tab_name is required"));
                    return;
                }
                if (closeDiffs(caller, tabName) > 0) {
                    respond(mcp::ToolResult::okText("TAB_CLOSED"));
                } else if (std::ranges::any_of(diffTabs_, [&](const auto& d) { return d.second->tabName == tabName; })) {
                    respond(mcp::ToolResult::errorText(
                        "TAB_NOT_CLOSED: this diff tab was opened by another client; only that client or the user can close it"));
                } else {
                    respond(mcp::ToolResult::okText("TAB_NOT_FOUND"));
                }
            },
        });

        // 11. closeAllDiffTabs
        server.registerTool({
            .name = "closeAllDiffTabs",
            .description = "Close the diff tabs this client opened and reject their pending openDiff requests.",
            .inputSchema = emptyObjectSchema(),
            .callFrom = [this](mcp::ConnectionId caller, const json::Value&, mcp::Respond respond) {
                const size_t n = closeDiffs(caller);
                auto result = mcp::ToolResult::okText("CLOSED_" + std::to_string(n) + "_DIFF_TABS");
                if (!diffTabs_.empty()) {
                    result.content.push_back(mcp::ToolContent{
                        "text", std::to_string(diffTabs_.size()) + " diff tab(s) of other clients were left open"});
                }
                respond(std::move(result));
            },
        });
    }

    void handleOpenFile(const json::Value& args, mcp::Respond respond, bool fromAi) {
        const auto resolved = resolvePath(args["filePath"].str(), fromAi);
        if (!resolved) {
            respond(refusedPathResult());
            return;
        }
        const fs::path& path = *resolved;
        if (path.empty()) {
            respond(mcp::ToolResult::errorText("filePath is required"));
            return;
        }
        if (fromAi && !isInsideFolders(path, allWorkspaceFolders()) && !shell_.editor().find(path)) {
            // 確認の中でもツールの呼び出しは届くので、ウィンドウを重ねない
            if (ui::activeDialog()) {
                respond(mcp::ToolResult::errorText("Another dialog is open in PrestoIDE; try again after it is closed"));
                return;
            }
            const auto alive = alive_;
            const int choice = ui::confirm(shell_.hwnd(), core::tr("AI がフォルダーの外のファイルを開こうとしています"),
                                           core::pathUtf8(path), {core::tr("開かない"), core::tr("開く")});
            if (!*alive || choice != 1) {  // 確認の間に閉じられたら、this には触らない
                respond(mcp::ToolResult::errorText("The user did not allow opening a file outside the workspace"));
                return;
            }
        }
        const bool makeFrontmost = args["makeFrontmost"].truthy(true);
        const json::Value* lineArg = args.find("line");
        const int line = lineArg && lineArg->isNumber() && lineArg->integer() >= 1 ? static_cast<int>(lineArg->integer()) - 1 : -1;
        editor::Document* doc = shell_.editor().open(path, line, 0, makeFrontmost);
        if (!doc) {
            respond(mcp::ToolResult::errorText("Failed to open file: " + core::pathUtf8(path)));
            return;
        }
        const std::string startText = args["startText"].str();
        const std::string endText = args["endText"].str();
        const bool selectToEol = args["selectToEndOfLine"].truthy(false);
        if (!startText.empty()) {
            const std::string full = doc->text();
            const size_t startOff = full.find(startText);
            if (startOff != std::string::npos) {
                size_t endOff = startOff + startText.size();
                if (!endText.empty()) {
                    const size_t e = full.find(endText, startOff);
                    if (e != std::string::npos) endOff = e + endText.size();
                }
                if (selectToEol) {
                    while (endOff < full.size() && full[endOff] != '\r' && full[endOff] != '\n') ++endOff;
                }
                if (HWND sci = shell_.editor().sciHwnd()) {
                    SendMessageW(sci, SCI_SETSEL, static_cast<WPARAM>(startOff), static_cast<LPARAM>(endOff));
                    SendMessageW(sci, SCI_SCROLLCARET, 0, 0);
                }
                onSelectionChanged();
            }
        }
        auto res = json::Value::makeObject().set("success", true).set("filePath", core::pathUtf8(path));
        respond(mcp::ToolResult::okText(json::dump(res)));
    }

    void handleGetDiagnostics(const json::Value& args, mcp::Respond respond) {
        const std::string filterUri = args["uri"].str();
        fs::path filterPath;
        if (!filterUri.empty()) {
            filterPath = core::uriToPath(filterUri);
        }

        struct FileBucket {
            fs::path path;
            json::Value list = json::Value::makeArray();
        };
        std::map<std::wstring, FileBucket> byFile;
        std::map<std::wstring, std::optional<std::string>> diskTextCache;

        const auto lineTextFor = [&](const fs::path& file, int line) -> std::string {
            if (const editor::Document* d = shell_.editor().find(file)) {
                return d->lineText(line);
            }
            const std::wstring key = core::pathKey(file);
            auto [it, inserted] = diskTextCache.try_emplace(key, std::nullopt);
            if (inserted) it->second = core::readFile(file);
            if (!it->second) return {};
            return lineFromText(*it->second, line);
        };

        const auto matchesFilter = [&](const fs::path& file) {
            if (filterUri.empty()) return true;
            if (!filterPath.empty()) return core::samePath(file, filterPath);
            return core::pathToUri(file) == filterUri;
        };

        if (shell_.lang) {
            for (const auto& [file, diags] : shell_.lang->allDiagnostics()) {
                if (file.empty() || !matchesFilter(file)) continue;
                auto& bucket = byFile[core::pathKey(file)];
                if (bucket.path.empty()) bucket.path = file;
                for (const auto& d : diags) {
                    const std::string sLine = lineTextFor(file, d.range.start.line);
                    const std::string eLine =
                        (d.range.end.line == d.range.start.line) ? sLine : lineTextFor(file, d.range.end.line);
                    const int sChar = byteColToUtf16(sLine, d.range.start.col);
                    const int eChar = byteColToUtf16(eLine, d.range.end.col);
                    auto item = json::Value::makeObject()
                                    .set("range",
                                         json::Value::makeObject()
                                             .set("start",
                                                  json::Value::makeObject()
                                                      .set("line", d.range.start.line)
                                                      .set("character", sChar))
                                             .set("end",
                                                  json::Value::makeObject()
                                                      .set("line", d.range.end.line)
                                                      .set("character", eChar)))
                                    .set("severity", static_cast<int>(d.severity))
                                    .set("message", d.message)
                                    .set("source", d.source.empty() ? "clangd" : d.source);
                    if (!d.code.empty()) item.set("code", d.code);
                    bucket.list.push(std::move(item));
                }
            }

            for (const auto& d : shell_.lang->buildDiagnostics()) {
                if (d.file.empty() || !matchesFilter(d.file)) continue;
                auto& bucket = byFile[core::pathKey(d.file)];
                if (bucket.path.empty()) bucket.path = d.file;
                const int line0 = std::max(d.line - 1, 0);
                const int col0 = std::max(d.col - 1, 0);
                const int sev = d.severity == project::Severity::Error     ? 1
                                : d.severity == project::Severity::Warning ? 2
                                                                           : 3;
                auto item = json::Value::makeObject()
                                .set("range",
                                     json::Value::makeObject()
                                         .set("start",
                                              json::Value::makeObject().set("line", line0).set("character", col0))
                                         .set("end",
                                              json::Value::makeObject().set("line", line0).set("character", col0)))
                                .set("severity", sev)
                                .set("message", d.message)
                                .set("source", "build");
                if (!d.code.empty()) item.set("code", d.code);
                bucket.list.push(std::move(item));
            }
        }

        auto out = json::Value::makeArray();
        for (auto& [key, bucket] : byFile) {
            if (bucket.list.array.empty()) continue;
            out.push(json::Value::makeObject()
                         .set("uri", core::pathToUri(bucket.path))
                         .set("diagnostics", std::move(bucket.list)));
        }
        respond(mcp::ToolResult::okText(json::dump(out)));
    }

    void handleOpenDiff(const json::Value& args, mcp::Respond respond, bool fromAi, mcp::ConnectionId owner) {
        const std::string oldRaw = args["old_file_path"].str();
        const std::string newContents = args["new_file_contents"].str();
        const std::string tabName = args["tab_name"].str();
        if (tabName.empty()) {
            respond(mcp::ToolResult::errorText("tab_name is required"));
            return;
        }
        // フォルダーの外でも確認はしない (利用者が差分を見て決め、元の内容は返さない)
        const auto resolved = resolvePath(oldRaw, fromAi);
        if (!resolved) {
            respond(refusedPathResult());
            return;
        }
        const fs::path& oldPath = *resolved;

        // 同じ tab_name が既に開いていれば、前のものを拒否で終わらせてから開き直す
        closeDiffs(owner, tabName);

        std::error_code ec;
        const bool exists = !oldPath.empty() && fs::is_regular_file(oldPath, ec);
        const uintmax_t fsize = exists ? fs::file_size(oldPath, ec) : 0;
        if (exists && !ec && fsize > kAsyncReadThresholdBytes) {
            // 大きいファイルは裏スレッドで読んでから UI スレッドで開く
            auto alive = alive_;
            auto post = shell_.post();
            auto sharedResp = std::make_shared<mcp::Respond>(std::move(respond));
            std::thread([this, alive, post, oldPath, newContents, tabName, owner, sharedResp] {
                std::string leftText = core::readFile(oldPath).value_or(std::string());
                post([this, alive, oldPath, leftText = std::move(leftText), newContents, tabName, owner,
                      sharedResp]() mutable {
                    if (!*alive) {
                        (*sharedResp)(makeDiffRejectedResult(tabName));
                        return;
                    }
                    openDiffReady(oldPath, std::move(leftText), newContents, tabName, owner, std::move(*sharedResp));
                });
            }).detach();
            return;
        }

        std::string leftText = exists ? core::readFile(oldPath).value_or(std::string()) : std::string();
        openDiffReady(oldPath, std::move(leftText), newContents, tabName, owner, std::move(respond));
    }

    void openDiffReady(const fs::path& oldPath, std::string leftText, const std::string& newContents,
                       const std::string& tabName, mcp::ConnectionId owner, mcp::Respond respond) {
        closeDiffs(owner, tabName);

        editor::DiffOptions opt;
        opt.leftTitle =
            oldPath.empty() ? std::string() : core::toUtf8(oldPath.filename().wstring());
        opt.rightTitle = tabName;
        opt.leftText = std::move(leftText);
        opt.rightText = newContents;
        opt.editableRight = true;
        opt.showDecisionButtons = true;
        opt.filePath = oldPath;

        auto view = editor::DiffView::create(shell_.sideParent(), shell_.post(), std::move(opt));
        if (!view) {
            respond(mcp::ToolResult::errorText("Failed to create diff view"));
            return;
        }

        const uint64_t key = ++lastDiff_;
        // ほかの接続が同じ名前で開いていれば、タブの ID と題を分ける
        const auto sameName = std::ranges::count_if(diffTabs_, [&](const auto& d) { return d.second->tabName == tabName; });
        const std::string title = sameName ? tabName + " (" + std::to_string(sameName + 1) + ")" : tabName;

        auto entry = std::make_unique<DiffEntry>();
        entry->owner = owner;
        entry->tabName = tabName;
        entry->tabId = "ai.diff:" + tabName + (sameName ? "#" + std::to_string(key) : std::string());
        entry->oldFilePath = oldPath;
        entry->view = std::move(view);
        entry->respond = std::move(respond);

        entry->view->onDecision = [this, key](bool accepted) { settleDiff(key, accepted, true); };

        ui::Widget* rawWidget = entry->view.get();
        const std::string tabId = entry->tabId;
        diffTabs_[key] = std::move(entry);

        shell_.addTab(tabId, title, ui::Icon::Git, rawWidget, [this, key] { settleDiff(key, false, true); });
        shell_.showTab(tabId, true);
    }

    static mcp::ToolResult makeDiffAcceptedResult(std::string finalText) {
        return mcp::ToolResult{
            .content = {mcp::ToolContent{"text", "FILE_SAVED"}, mcp::ToolContent{"text", std::move(finalText)}},
            .isError = false,
        };
    }

    static mcp::ToolResult makeDiffRejectedResult(std::string tabName) {
        return mcp::ToolResult{
            .content = {mcp::ToolContent{"text", "DIFF_REJECTED"}, mcp::ToolContent{"text", std::move(tabName)}},
            .isError = false,
        };
    }

    // caller が扱える差分 (自分のものと、持ち主が切れたもの) を拒否で閉じる。tabName が空ならすべて
    size_t closeDiffs(mcp::ConnectionId caller, const std::string& tabName = {}) {
        std::vector<uint64_t> keys;
        for (const auto& [key, d] : diffTabs_) {
            if (!tabName.empty() && d->tabName != tabName) continue;
            if (d->owner == caller || !mcp::Server::connected(d->owner)) keys.push_back(key);
        }
        for (const uint64_t key : keys) settleDiff(key, false, true);
        return keys.size();
    }

    void settleDiff(uint64_t key, bool accepted, bool removeTabUi) {
        auto it = diffTabs_.find(key);
        if (it == diffTabs_.end()) return;
        std::unique_ptr<DiffEntry> entry = std::move(it->second);
        diffTabs_.erase(it);
        if (!entry || entry->settled) return;
        entry->settled = true;

        std::string finalText = (accepted && entry->view) ? entry->view->rightText() : std::string();
        mcp::Respond resp = std::move(entry->respond);
        const std::string tabId = entry->tabId;
        const std::string tabName = entry->tabName;

        if (removeTabUi) {
            shell_.removeTab(tabId);
        }

        // DiffView のクリックハンドラ内から呼ばれた場合でも安全に破棄するため、次フレームで解放する
        if (entry->view) {
            auto viewToDrop = std::shared_ptr<editor::DiffView>(std::move(entry->view));
            shell_.post()([viewToDrop = std::move(viewToDrop)]() mutable { viewToDrop.reset(); });
        }

        if (resp) {
            if (accepted) resp(makeDiffAcceptedResult(std::move(finalText)));
            else resp(makeDiffRejectedResult(tabName));
        }
    }

    void rejectAllDiffs(bool removeTabUi) {
        while (!diffTabs_.empty()) settleDiff(diffTabs_.begin()->first, false, removeTabUi);
    }

    // ---- コマンド ----

    void addCommands() {
        auto& cmds = shell_.commands();

        cmds.add({
            "ai.mention",
            core::tr("選択範囲を AI に送る"),
            {},
            [this] { sendAtMention(); },
            [this] { return host_ && host_->running() && shell_.editor().active() != nullptr; },
            false,
            Focus::Other,
            Group::Ai,
        });

        cmds.add({
            "ai.status",
            core::tr("AI の接続を表示"),
            {},
            [this] { showStatus(); },
            {},
            false,
            Focus::Other,
            Group::Ai,
        });

        cmds.add({
            "ai.register",
            core::tr("MCP を道具に登録…"),
            {},
            [this] { registerWithTool(); },
            {},
            false,
            Focus::Other,
            Group::Ai,
        });
    }

    void sendAtMention() {
        if (!host_ || !host_->running()) return;
        const editor::Document* doc = shell_.editor().active();
        if (!doc) return;
        const lsp::Range sel = shell_.editor().selection();
        const bool isEmpty = (sel.start.line == sel.end.line && sel.start.col == sel.end.col);
        std::optional<int> startLine;
        std::optional<int> endLine;
        if (!isEmpty) {
            startLine = sel.start.line;
            endLine = sel.end.line;
        }
        host_->server().notifyAll("at_mentioned", makeAtMentionedParams(doc->path(), startLine, endLine));
    }

    void showStatus() {
        std::vector<ui::PickItem> items;
        if (!host_ || !host_->running()) {
            const std::string detail = !startError_.empty()
                                           ? startError_
                                           : core::tr("フォルダーを開くと MCP サーバーが起動します");
            items.push_back({core::tr("AI 連携は動いていません"), detail, "", ui::Icon::Info});
        } else {
            items.push_back(
                {"WebSocket", "127.0.0.1:" + std::to_string(host_->port()), "", ui::Icon::Globe});
            if (!host_->pipeName().empty()) {
                items.push_back({core::tr("名前付きパイプ"), host_->pipeName(), "", ui::Icon::Terminal});
            }
            const auto clients = host_->server().clients();
            if (clients.empty()) {
                items.push_back({core::tr("つながっている道具はありません"), "", "", ui::Icon::Info});
            } else {
                for (const auto& c : clients) {
                    const std::string name = c.name.empty() ? core::tr("接続中のクライアント") : c.name;
                    const std::string detail = c.version.empty() ? transportLabel(c.transport)
                                                                 : c.version + " (" + transportLabel(c.transport) + ")";
                    items.push_back({name, detail, "", ui::Icon::Check});
                }
            }
        }
        ui::pick(shell_.hwnd(), std::move(items), {.placeholder = core::tr("AI の接続状態")}, [](int) {});
    }

    void registerWithTool() {
        const auto env = core::currentEnvironment();
        const auto found = detectAiTools(env);
        if (found.empty()) {
            shell_.editor().showNotice(
                {"ai.register",
                 core::tr("登録できる AI の道具 (claude / codex / agy) が PATH に見つかりませんでした"),
                 theme::warning,
                 {},
                 nullptr});
            return;
        }

        std::vector<ui::PickItem> items;
        items.reserve(found.size());
        for (const auto& t : found) {
            items.push_back({t.displayName, core::pathUtf8(t.path), t.id, ui::Icon::Terminal});
        }

        ui::pick(
            shell_.hwnd(), std::move(items), {.placeholder = core::tr("MCP を登録する道具を選択")},
            [this, found](int index) {
                if (index < 0 || static_cast<size_t>(index) >= found.size()) return;
                const auto& tool = found[static_cast<size_t>(index)];
                const auto spec = buildAiRegisterCommand(tool.id, tool.path, currentExePath());
                if (!spec) return;

                const std::string detail =
                    core::tr("次のコマンドを実行して PrestoIDE を MCP サーバーとして登録します。") + std::string("\n\n") +
                    spec->displayCommand;
                const int ans = ui::confirm(shell_.hwnd(), core::trf("{} に MCP を登録", spec->displayName), detail,
                                            {core::tr("登録"), core::tr("キャンセル")});
                if (ans != 0) return;

                runRegisterCommand(*spec);
            });
    }

    void runRegisterCommand(const AiRegisterCommand& spec) {
        shell_.editor().showNotice(
            {"ai.register", core::trf("{} に MCP を登録しています…", spec.displayName), theme::info, {}, nullptr});

        auto alive = alive_;
        auto post = shell_.post();
        std::thread([this, alive, post, spec] {
            core::ProcessOptions opt;
            opt.exe = spec.exe;
            opt.args = spec.args;
            opt.rawArgs = spec.rawArgs;
            opt.mergeStderr = true;
            // .cmd の道具は node などをまずカレントディレクトリから探すので、開いているフォルダーで動かさない
            opt.cwd = spec.toolDir;
            const core::RunResult r = core::run(opt, 30000);
            post([this, alive, spec, r]() {
                if (!*alive) return;
                const std::string out = trimOutput(r.out.empty() ? r.err : r.out);
                if (!r.started) {
                    shell_.editor().showNotice(
                        {"ai.register",
                         core::trf("{} の登録コマンドを起動できませんでした: {}", spec.displayName, out),
                         theme::error,
                         {},
                         nullptr});
                    return;
                }
                if (r.timedOut) {
                    shell_.editor().showNotice(
                        {"ai.register", core::trf("{} への登録が時間切れになりました", spec.displayName),
                         theme::warning, {}, nullptr});
                    return;
                }
                if (r.exitCode == 0) {
                    const std::string msg =
                        out.empty() ? core::trf("{} に MCP を登録しました", spec.displayName)
                                    : core::trf("{} に MCP を登録しました ({})", spec.displayName, out);
                    shell_.editor().showNotice({"ai.register", msg, theme::ok, {}, nullptr});
                    return;
                }
                if (isAlreadyRegisteredOutput(out)) {
                    shell_.editor().showNotice(
                        {"ai.register",
                         core::trf("{} には既に presto-ide が登録されています (上書きしませんでした)",
                                   spec.displayName),
                         theme::warning,
                         {},
                         nullptr});
                    return;
                }
                shell_.editor().showNotice(
                    {"ai.register",
                     core::trf("{} への登録に失敗しました (終了コード {}): {}", spec.displayName, r.exitCode, out),
                     theme::error,
                     {},
                     nullptr});
            });
        }).detach();
    }

    // ---- テストの口 ----

    json::Value testState() const {
        auto o = json::Value::makeObject();
        const bool running = host_ && host_->running();
        o.set("running", running)
            .set("port", running ? static_cast<int>(host_->port()) : 0)
            .set("hasToken", running && !host_->authToken().empty())
            .set("pipeName", running ? host_->pipeName() : std::string())
            .set("lockFile", running ? core::pathUtf8(host_->lockFilePath()) : std::string())
            .set("error", startError_);

        auto clientsArr = json::Value::makeArray();
        if (host_) {
            for (const auto& c : host_->server().clients()) {
                clientsArr.push(json::Value::makeObject()
                                    .set("id", static_cast<long long>(c.id))
                                    .set("name", c.name)
                                    .set("version", c.version)
                                    .set("transport", transportLabel(c.transport)));
            }
        }
        o.set("clients", std::move(clientsArr));

        auto diffsArr = json::Value::makeArray();
        for (const auto& [key, entry] : diffTabs_) {
            if (!entry || !entry->view) continue;
            diffsArr.push(json::Value::makeObject()
                              .set("tabName", entry->tabName)
                              .set("owner", static_cast<long long>(entry->owner))
                              .set("tabId", entry->tabId)
                              .set("state", entry->view->testState()));
        }
        auto wsFoldersArr = json::Value::makeArray();
        for (const auto& f : allWorkspaceFolders()) {
            wsFoldersArr.push(core::pathUtf8(f));
        }
        o.set("workspaceFolders", std::move(wsFoldersArr));
        o.set("diffTabs", std::move(diffsArr));
        return o;
    }

    json::Value testPressDiff(const json::Value& v) {
        const std::string tab = v["tab"].str();
        const std::string id = v["id"].str();
        const std::string tabId = v["tabId"].str();
        const auto it = std::ranges::find_if(diffTabs_, [&](const auto& d) {
            return tabId.empty() ? d.second->tabName == tab : d.second->tabId == tabId;
        });
        if (it == diffTabs_.end() || !it->second->view) {
            return json::Value::makeObject().set("error", "diff tab not found: " + tab);
        }
        it->second->view->press(id);
        return json::Value::makeObject().set("ok", true);
    }

    Shell& shell_;
    std::shared_ptr<bool> alive_;
    std::unique_ptr<mcp::Host> host_;
    std::string startError_;
    std::optional<SelectionSnapshot> latestSelection_;
    Timer selectionTimer_;
    std::vector<fs::path> extraWorkspaceFolders_;
    std::map<uint64_t, std::unique_ptr<DiffEntry>> diffTabs_;  // キーは開いた順の番号
    uint64_t lastDiff_ = 0;
};

}  // namespace

std::unique_ptr<Feature> makeAiFeature(Shell& shell) { return std::make_unique<AiFeature>(shell); }

}  // namespace app
