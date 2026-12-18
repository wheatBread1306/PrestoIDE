#include "app/tree_view.h"

#include <windows.h>

#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>

#include "app/file_drop.h"
#include "app/file_index.h"
#include "app/git_panel.h"
#include "app/tree_drop.h"
#include "core/i18n.h"
#include "core/text.h"
#include "editor/file_text.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;
using Microsoft::WRL::ComPtr;

namespace {

HWND rootWindow(HWND h) { return GetAncestor(h, GA_ROOT); }

struct ComScope {  // 裏のスレッドでシェルを使う間だけ
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~ComScope() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

bool recycle(const fs::path& p) {
    ComPtr<IFileOperation> op;
    ComPtr<IShellItem> item;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) return false;
    if (FAILED(SHCreateItemFromParsingName(p.c_str(), nullptr, IID_PPV_ARGS(&item)))) return false;
    // ごみ箱に入らないもの (ネットワークなど) を黙って消さないよう、その場合だけ Windows が確認を出す
    op->SetOperationFlags(FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_NOERRORUI | FOF_SILENT);
    BOOL aborted = FALSE;
    return SUCCEEDED(op->DeleteItem(item.Get(), nullptr)) && SUCCEEDED(op->PerformOperations()) &&
           SUCCEEDED(op->GetAnyOperationsAborted(&aborted)) && !aborted;
}

enum class TransferResult { Ok, Cancelled, Failed };

TransferResult transferFiles(HWND owner, const std::vector<fs::path>& paths, const fs::path& dir, bool move) {
    ComPtr<IFileOperation> op;
    ComPtr<IShellItem> dest;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) return TransferResult::Failed;
    if (FAILED(SHCreateItemFromParsingName(dir.c_str(), nullptr, IID_PPV_ARGS(&dest)))) return TransferResult::Failed;
    if (owner) op->SetOwnerWindow(owner);
    // 同名時の確認は Windows の「置換またはスキップ」のウィンドウに任せる
    op->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR);
    for (const fs::path& p : paths) {
        ComPtr<IShellItem> src;
        if (FAILED(SHCreateItemFromParsingName(p.c_str(), nullptr, IID_PPV_ARGS(&src)))) return TransferResult::Failed;
        const HRESULT addHr = move ? op->MoveItem(src.Get(), dest.Get(), nullptr, nullptr)
                                   : op->CopyItem(src.Get(), dest.Get(), nullptr, nullptr);
        if (FAILED(addHr)) return TransferResult::Failed;
    }
    const HRESULT hr = op->PerformOperations();
    BOOL aborted = FALSE;
    op->GetAnyOperationsAborted(&aborted);
    if (SUCCEEDED(hr) && !aborted) return TransferResult::Ok;
    // COPYENGINE_E_USER_CANCELLED (0x80270000) など利用者の取り消しはエラー表示にしない
    constexpr HRESULT kCopyEngineUserCancelled = static_cast<HRESULT>(0x80270000L);
    if (aborted || hr == HRESULT_FROM_WIN32(ERROR_CANCELLED) || hr == kCopyEngineUserCancelled) return TransferResult::Cancelled;
    return TransferResult::Failed;
}

bool validName(const std::string& s) {
    return !s.empty() && s != "." && s != ".." && s.find_first_of("\\/:*?\"<>|") == std::string::npos && s.back() != ' ' && s.back() != '.';
}

void copyText(HWND owner, const std::wstring& s) {
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    const size_t bytes = (s.size() + 1) * sizeof(wchar_t);
    if (const HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* p = GlobalLock(g)) {
            memcpy(p, s.c_str(), bytes);
            GlobalUnlock(g);
        }
        if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
    }
    CloseClipboard();
}

}  // namespace

TreeView::TreeView(HWND parent, fs::path root, Host host) : host_(std::move(host)), list_(parent) {
    root_.path = std::move(root);
    root_.dir = root_.open = true;
    list_.setEmptyText(core::tr("ファイルがありません"));
    list_.toggled.connect([this](int i, bool open) { toggle(*rows_[static_cast<size_t>(i)], open); });
    list_.activated.connect([this](int i) {
        Node& n = *rows_[static_cast<size_t>(i)];
        if (n.dir) toggle(n, !n.open);
        else host_.open(fs::path(n.path));
    });
    list_.contextMenu.connect([this](int i, POINT p) { menu(i, p); });
    list_.blankContextMenu.connect([this](POINT p) { menu(-1, p); });
    list_.dragStarted.connect([this](int i) { startDrag(i); });
    if (!root_.path.empty()) apply(root_.path, read(root_.path));  // 最初の描画に間に合わせるため、根の直下だけはここで読む
}

TreeView::~TreeView() {
    alive_.reset();
    worker_.reset();
}

std::vector<TreeView::Entry> TreeView::read(const fs::path& dir) {
    std::vector<Entry> r;
    WIN32_FIND_DATAW d;
    const HANDLE h = FindFirstFileExW((dir / L"*").c_str(), FindExInfoBasic, &d, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return r;
    do {
        const std::wstring_view name = d.cFileName;
        if (name == L"." || name == L".." || name == L".git") continue;
        r.push_back({std::wstring(name), (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0});
    } while (FindNextFileW(h, &d));
    FindClose(h);
    std::ranges::sort(r, [](const Entry& a, const Entry& b) {
        return a.dir != b.dir ? a.dir : StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0;
    });
    return r;
}

void TreeView::load(const Node& dir) {
    worker_->add([this, path = dir.path, post = host_.post, alive = std::weak_ptr<bool>(alive_)] {
        post([this, path, alive, entries = read(path)] {
            if (alive.lock()) apply(path, entries);
        });
    });
}

TreeView::Node* TreeView::nodeAt(const fs::path& p) {
    if (core::samePath(p, root_.path)) return &root_;
    const fs::path rel = p.lexically_normal().lexically_relative(root_.path);
    if (rel.empty() || *rel.begin() == L"..") return nullptr;
    Node* n = &root_;
    for (const auto& part : rel) {
        const auto it = std::ranges::find_if(n->children, [&](const auto& c) { return _wcsicmp(c->name.c_str(), part.c_str()) == 0; });
        if (it == n->children.end()) return nullptr;
        n = it->get();
    }
    return n;
}

void TreeView::apply(const fs::path& dir, std::vector<Entry> entries) {
    Node* parent = nodeAt(dir);
    if (!parent) return;
    const bool same = parent->loaded && std::ranges::equal(parent->children, entries, [](const auto& c, const Entry& e) {
                          return c->name == e.name && c->dir == e.dir;
                      });
    if (!same) {
        auto old = std::move(parent->children);
        parent->children.clear();
        for (auto& e : entries) {
            const auto it = std::ranges::find_if(old, [&](const auto& c) { return c && c->name == e.name && c->dir == e.dir; });
            if (it != old.end()) {  // 開いた状態を保つ
                parent->children.push_back(std::move(*it));
                continue;
            }
            auto n = std::make_unique<Node>();
            n->path = parent->path / e.name;
            n->parent = parent;
            n->dir = e.dir;
            n->depth = parent->depth + 1;
            n->ignored = parent->ignored || (e.dir && ignoredDir(e.name));
            n->name = std::move(e.name);
            parent->children.push_back(std::move(n));
        }
    }
    parent->loaded = true;
    if (!wantOpen_.empty())
        for (const auto& c : parent->children)
            if (c->dir && wantOpen_.erase(core::pathKey(c->path))) {
                c->open = true;
                load(*c);
            }
    if (!same) rebuild();
    if (!pending_.empty()) reveal(fs::path(pending_));
}

fs::path TreeView::selectedPath() const {
    const int i = list_.selected();
    return i >= 0 && static_cast<size_t>(i) < paths_.size() ? paths_[static_cast<size_t>(i)] : fs::path();
}

void TreeView::rebuild() {
    const fs::path keep = selectedPath();
    rows_.clear();
    const auto add = [this](auto& self, Node& n) -> void {
        for (const auto& c : n.children) {
            rows_.push_back(c.get());
            if (c->dir && c->open) self(self, *c);
        }
    };
    add(add, root_);
    paths_.clear();
    for (const Node* n : rows_) paths_.push_back(n->path);
    list_.setRows(static_cast<int>(rows_.size()), [this](int i) { return row(i); });
    if (keep.empty()) return;
    const auto it = std::ranges::find_if(rows_, [&](const Node* n) { return n->path == keep; });
    if (it != rows_.end()) list_.select(static_cast<int>(it - rows_.begin()), false);
}

ui::Row TreeView::row(int index) const {
    const Node& n = *rows_[static_cast<size_t>(index)];
    ui::Row r;
    r.depth = n.depth;
    r.text = core::toUtf8(n.name);
    if (n.dir) {
        r.expand = n.open ? ui::Row::Expand::Open : ui::Row::Expand::Closed;
        r.icon = n.open ? ui::Icon::FolderOpen : ui::Icon::Folder;
    } else {
        r.fileIcon = ui::fileKindOf(n.path);
        r.iconColor = ui::fileKindColor(r.fileIcon);
    }
    if (n.ignored) r.color = r.iconColor = theme::textDisabled;
    else if (const auto it = marks_.find(core::pathKey(n.path)); it != marks_.end()) {
        r.color = gitMarkColor(it->second);
        if (!n.dir) r.right = std::string(1, it->second);
    }
    return r;
}

void TreeView::setGitMarks(const fs::path& repoRoot, const std::vector<GitEntry>& entries) {
    std::map<std::wstring, char> marks;
    for (const GitEntry& e : entries) {
        std::string rel = e.path;
        if (rel.ends_with('/')) rel.pop_back();  // 未追跡のフォルダー (--untracked-files=normal のとき)
        const fs::path file = (repoRoot / core::pathFromUtf8(rel)).lexically_normal();
        const char mark = gitMark(e);
        marks[core::pathKey(file)] = mark;
        // 親のフォルダー: 衝突 > 変更 > 新規 の順で強いものを残す
        const auto rank = [](char m) { return m == 'U' ? 3 : m == '?' ? 1 : 2; };
        const char up = mark == 'U' ? 'U' : mark == '?' ? '?' : 'M';
        for (fs::path d = file.parent_path(); d != d.parent_path(); d = d.parent_path()) {
            const fs::path in = d.lexically_relative(root_.path);  // 開いたフォルダーの中だけ
            if (in.empty() || in == L"." || *in.begin() == L"..") break;
            char& m = marks[core::pathKey(d)];
            if (m != 0 && rank(m) >= rank(up)) break;
            m = up;
        }
    }
    if (marks == marks_) return;
    marks_ = std::move(marks);
    list_.setRows(static_cast<int>(rows_.size()), [this](int i) { return row(i); });
}

void TreeView::toggle(Node& n, bool open) {
    if (!n.dir) return;
    if (open == n.open) return;
    n.open = open;
    if (open) load(n);  // 開くたびに読み直す。前の中身は先に見せておく
    rebuild();
}

void TreeView::reveal(const fs::path& file) {
    pending_.clear();
    const fs::path rel = file.lexically_normal().lexically_relative(root_.path);
    if (root_.path.empty() || rel.empty() || *rel.begin() == L"..") return;
    Node* n = &root_;
    bool opened = false;
    for (const auto& part : rel) {
        if (!n->loaded) {
            pending_ = file;
            load(*n);
            break;
        }
        if (!n->open) n->open = opened = true;
        const auto it = std::ranges::find_if(n->children, [&](const auto& c) { return _wcsicmp(c->name.c_str(), part.c_str()) == 0; });
        if (it == n->children.end()) break;
        n = it->get();
    }
    if (opened) rebuild();
    if (!pending_.empty()) return;
    const auto it = std::ranges::find(rows_, n);
    if (it != rows_.end()) list_.select(static_cast<int>(it - rows_.begin()));
}

void TreeView::filesChanged(const std::vector<fs::path>& paths) {
    if (paths.empty()) {
        const auto all = [this](auto& self, const Node& n) -> void {
            if (!n.loaded) return;
            load(n);
            for (const auto& c : n.children)
                if (c->dir) self(self, *c);
        };
        all(all, root_);
        return;
    }
    std::set<fs::path> dirs;
    for (const auto& p : paths) dirs.insert(p.parent_path());
    for (const auto& d : dirs)
        if (const Node* n = nodeAt(d); n && n->loaded) load(*n);
}

// ---- ファイルの操作 ----

fs::path TreeView::selectedDir() const {
    const int i = list_.selected();
    if (i < 0 || static_cast<size_t>(i) >= rows_.size()) return root_.path;
    const Node& n = *rows_[static_cast<size_t>(i)];
    return n.dir ? n.path : n.path.parent_path();
}

void TreeView::newItem(bool folder, const fs::path& where) {
    const fs::path dir = where.empty() ? selectedDir() : where;
    if (dir.empty()) return;
    const std::string label = core::toUtf8(dir.filename().wstring());
    const auto name = ui::prompt(rootWindow(list_.hwnd()),
                                 folder ? core::trf("{} に新しいフォルダー", label) : core::trf("{} に新しいファイル", label), "");
    if (!name || name->empty()) return;
    if (!validName(*name)) return host_.fail(core::trf("「{}」は名前に使えません", *name));
    const fs::path path = dir / core::pathFromUtf8(*name);
    if (folder) {
        std::error_code ec;
        if (!fs::create_directory(path, ec)) return host_.fail(core::tr("フォルダーを作れません。同じ名前のものがないか確かめてください"));
    } else {
        const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return host_.fail(core::tr("ファイルを作れません。同じ名前のものがないか確かめてください"));
        CloseHandle(h);
    }
    if (const Node* n = nodeAt(dir)) load(*n);
    if (folder) pending_ = path;
    else host_.open(path);
}

void TreeView::rename(const fs::path& p) {
    const auto name = ui::prompt(rootWindow(list_.hwnd()), core::tr("名前の変更"), core::toUtf8(p.filename().wstring()));
    if (!name || name->empty() || *name == core::toUtf8(p.filename().wstring())) return;
    if (!validName(*name)) return host_.fail(core::trf("「{}」は名前に使えません", *name));
    const fs::path to = p.parent_path() / core::pathFromUtf8(*name);
    if (!host_.beforeMove(p)) return;
    if (!MoveFileExW(p.c_str(), to.c_str(), 0)) return host_.fail(core::tr("名前を変えられません。使用中か、同じ名前のものがあります"));
    if (const Node* n = nodeAt(p.parent_path())) load(*n);
    host_.moved(p, to);
}

void TreeView::remove(const fs::path& p, bool dir) {
    const std::string name = core::toUtf8(p.filename().wstring());
    if (ui::confirm(rootWindow(list_.hwnd()), core::trf("{} をごみ箱に移しますか?", name), dir ? core::tr("中のファイルもすべて移します。") : "",
                    {core::tr("ごみ箱に移動"), core::tr("キャンセル")}) != 0)
        return;
    worker_->add([this, p, name, post = host_.post, alive = std::weak_ptr<bool>(alive_)] {
        const ComScope com;
        const bool ok = recycle(p);
        post([this, p, name, ok, alive] {
            if (!alive.lock()) return;
            if (!ok) host_.fail(core::trf("{} を削除できません。使用中でないか確かめてください", name));
            if (const Node* n = nodeAt(p.parent_path())) load(*n);
        });
    });
}

void TreeView::showInExplorer(const fs::path& p) {
    worker_->add([p] {
        const ComScope com;
        if (PIDLIST_ABSOLUTE id = ILCreateFromPathW(p.c_str())) {
            SHOpenFolderAndSelectItems(id, 0, nullptr, 0);
            ILFree(id);
        }
    });
}

void TreeView::startDrag(int index) {
    if (index < 0 || static_cast<size_t>(index) >= rows_.size()) return;
    const fs::path path = rows_[static_cast<size_t>(index)]->path;
    PIDLIST_ABSOLUTE full = ILCreateFromPathW(path.c_str());
    if (!full) return;
    struct PidlGuard {
        PIDLIST_ABSOLUTE p = nullptr;
        ~PidlGuard() {
            if (p) ILFree(p);
        }
    } fullGuard{full};
    PIDLIST_ABSOLUTE parent = ILCloneFull(full);
    if (!parent) return;
    PidlGuard parentGuard{parent};
    ILRemoveLastID(parent);
    PCUITEMID_CHILD child = ILFindLastID(full);
    ComPtr<IDataObject> data;
    if (FAILED(SHCreateDataObject(parent, 1, &child, nullptr, IID_PPV_ARGS(&data)))) return;

    const auto setDword = [&](UINT format, DWORD value) {
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
        if (!g) return;
        if (auto* p = static_cast<DWORD*>(GlobalLock(g))) {
            *p = value;
            GlobalUnlock(g);
        }
        FORMATETC fe{static_cast<CLIPFORMAT>(format), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM sm{};
        sm.tymed = TYMED_HGLOBAL;
        sm.hGlobal = g;
        if (FAILED(data->SetData(&fe, &sm, TRUE))) GlobalFree(g);
    };
    // 外へ落としたときの既定はコピー (うっかり移動でプロジェクトから消えないように)
    static const UINT preferredEffect = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
    setDword(preferredEffect, DROPEFFECT_COPY);
    setDword(treeDragFormat(), GetCurrentProcessId());

    DWORD effect = DROPEFFECT_NONE;
    SHDoDragDrop(list_.hwnd(), data.Get(), nullptr, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &effect);
}

std::optional<fs::path> TreeView::dropDirForRow(int row) const {
    if (root_.path.empty()) return std::nullopt;
    if (row >= 0 && static_cast<size_t>(row) < rows_.size()) {
        const Node& n = *rows_[static_cast<size_t>(row)];
        return resolveTreeDropDir(root_.path, n.path, n.dir);
    }
    return resolveTreeDropDir(root_.path, {}, false);
}

std::optional<fs::path> TreeView::dropDirAt(POINT client) const {
    const float y = static_cast<float>(client.y) / list_.scale();
    return dropDirForRow(list_.indexAt(y));
}

void TreeView::setDropHighlightForDir(const fs::path& dir) {
    if (dir.empty() || core::samePath(dir, root_.path)) {
        list_.setDropHighlight(-1);
        return;
    }
    const auto it = std::ranges::find_if(rows_, [&](const Node* n) { return n->dir && core::samePath(n->path, dir); });
    list_.setDropHighlight(it != rows_.end() ? static_cast<int>(it - rows_.begin()) : -1);
}

void TreeView::updateDropHighlight(POINT client, bool accept) {
    const float y = static_cast<float>(client.y) / list_.scale();
    list_.dragAutoScroll(y);
    if (!accept) {
        list_.setDropHighlight(-1);
        return;
    }
    const auto dir = dropDirAt(client);
    setDropHighlightForDir(dir ? *dir : fs::path());
}

void TreeView::clearDropHighlight() { list_.setDropHighlight(-1); }

void TreeView::dropFiles(const std::vector<fs::path>& paths, const fs::path& dir, bool move) {
    if (paths.empty() || dir.empty()) return;
    if (move && host_.beforeMove) {
        for (const fs::path& p : paths)
            if (!host_.beforeMove(p)) return;
    }
    const HWND owner = rootWindow(list_.hwnd());
    worker_->add([this, owner, paths, dir, move, post = host_.post, alive = std::weak_ptr<bool>(alive_)] {
        const ComScope com;
        const TransferResult res = transferFiles(owner, paths, dir, move);
        post([this, paths, dir, move, res, alive] {
            if (!alive.lock()) return;
            if (res == TransferResult::Failed) {
                host_.fail(move ? core::tr("ファイルを移動できませんでした") : core::tr("ファイルをコピーできませんでした"));
            }
            if (move && host_.moved) {
                for (const fs::path& p : paths) {
                    const fs::path to = dir / p.filename();
                    std::error_code ec;
                    if (fs::exists(to, ec)) host_.moved(p, to);
                }
            }
            for (const fs::path& p : paths) {
                const fs::path to = dir / p.filename();
                std::error_code ec;
                if (fs::exists(to, ec)) {
                    pending_ = to;
                    break;
                }
            }
            std::set<std::wstring> seen;
            const auto reloadDir = [&](const fs::path& d) {
                if (d.empty() || !seen.insert(core::pathKey(d)).second) return;
                if (const Node* n = nodeAt(d)) load(*n);
            };
            reloadDir(dir);
            if (move) {
                for (const fs::path& p : paths) reloadDir(p.parent_path());
            }
        });
    });
}

void TreeView::menu(int index, POINT screen) {
    const bool on = index >= 0 && static_cast<size_t>(index) < rows_.size();
    const fs::path path = on ? rows_[static_cast<size_t>(index)]->path : root_.path;
    const bool dir = !on || rows_[static_cast<size_t>(index)]->dir;
    if (path.empty()) return;
    const HWND owner = rootWindow(list_.hwnd());
    std::vector<ui::MenuItem> items{
        // 何もない場所では、選択中の行に関係なくルートに作る
        {core::tr("新しいファイル..."), [this, blank = !on] { newItem(false, blank ? root_.path : fs::path{}); }},
        {core::tr("新しいフォルダー..."), [this, blank = !on] { newItem(true, blank ? root_.path : fs::path{}); }},
        {"", {}},
        {core::tr("名前の変更..."), [this, path] { rename(path); }, on},
        {core::tr("削除"), [this, path, dir] { remove(path, dir); }, on},
        {"", {}},
        {core::tr("エクスプローラーで表示する"), [this, path] { showInExplorer(path); }},
        {core::tr("パスのコピー"), [owner, path] { copyText(owner, path.wstring()); }},
    };
    if (on && !dir && host_.fileColorMenu) {
        const ui::FileKind kind = ui::fileKindOf(path);
        items.push_back({"", {}});
        items.push_back({core::tr("この種類の色を変える..."), [this, kind] { host_.fileColorMenu(kind, false); }});
        if (ui::hasCustomFileKindColor(kind))
            items.push_back({core::tr("既定の色に戻す"), [this, kind] { host_.fileColorMenu(kind, true); }});
    }
    ui::popupMenu(owner, screen, items);
}

// ---- 前回の状態 ----

json::Value TreeView::save() const {
    auto r = json::Value::makeArray();
    for (const Node* n : rows_)
        if (n->dir && n->open) r.push(core::pathUtf8(n->path.lexically_relative(root_.path)));
    return r;
}

void TreeView::restore(const json::Value& v) {
    for (const auto& e : v.array) wantOpen_.insert(core::pathKey(root_.path / core::pathFromUtf8(e.str())));
    for (const auto& c : root_.children)
        if (c->dir && wantOpen_.erase(core::pathKey(c->path))) {
            c->open = true;
            load(*c);
        }
    rebuild();
}

json::Value TreeView::testMarks() const {
    auto r = json::Value::makeObject();
    for (const Node* n : rows_)
        if (const auto it = marks_.find(core::pathKey(n->path)); it != marks_.end()) r.set(core::toUtf8(n->name), std::string(1, it->second));
    return r;
}

json::Value TreeView::testState() const {
    auto r = json::Value::makeArray();
    for (int i = 0; i < list_.count(); ++i) r.push(list_.rowAt(i).text);
    return r;
}

}  // namespace app
