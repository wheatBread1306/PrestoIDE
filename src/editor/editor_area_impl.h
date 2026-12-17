// EditorArea の実装。SplitTree で複数の EditorGroup を並べ、文書・ツールタブ・帯を全体で管理する。
// editor_area.cpp: 文書の登録簿、通知の振り分け、タブの開閉、保存と復元
// editor_text.cpp: 今の文書に対する位置と編集の操作
// editor_chrome.cpp: 分割配置、しきいのドラッグ、ツールタブ、グループ操作、テスト用の状態
#pragma once
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "editor/document.h"
#include "editor/drop_target.h"
#include "editor/editor_ex.h"
#include "editor/editor_group.h"
#include "editor/split_tree.h"
#include "editor/worker.h"

namespace editor {

std::string nameOf(const std::filesystem::path& p);

class EditorAreaImpl final : public EditorAreaEx {
public:
    EditorAreaImpl(HWND parent, core::Post post);
    ~EditorAreaImpl() override;

    Document* open(const std::filesystem::path& file, int line, int col, bool focusEditor) override;
    Document* active() const override;
    std::vector<Document*> documents() const override;
    Document* find(const std::filesystem::path& file) const override;
    void activate(Document* d) override;
    bool save(Document* d) override;
    bool saveAll() override;
    bool close(Document* d) override;
    bool confirmCloseAll() override;
    void checkDisk(const std::vector<std::filesystem::path>& paths) override;
    json::Value saveSession() const override;
    void restoreSession(const json::Value& v) override;

    lsp::Pos caret() const override;
    lsp::Range selection() const override;
    void setCaret(lsp::Pos pos, bool center) override;
    lsp::Range wordAt(lsp::Pos pos) const override;
    int firstVisibleLine() const override;
    int visibleLines() const override;
    void scrollTo(int line, bool center) override;
    POINT screenPoint(lsp::Pos pos) const override;
    int lineHeightPx() const override;
    HWND sciHwnd() const override;
    void showNotice(Notice n) override;
    void clearNotice(const std::string& id) override;
    void setTabActions(std::vector<TabAction> actions) override;
    void showFind(bool replace) override;
    void setChanges(Document* d, std::vector<LineChange> list) override;
    bool hintsVisible() const override { return hintsVisible_; }
    void setHintsVisible(bool visible) override;
    void refreshLanguages() override;

    void run(EditCommand c) override;
    Document* activeFileTab() const override;
    bool saveAs(Document* d, const std::filesystem::path& dst) override;
    bool revert(Document* d) override;
    bool canUndo() const override;
    bool canRedo() const override;
    void focusText() override;
    bool findFocused() const override;
    int tabCount() const override;
    void moveTab(int delta) override;
    void lastTab() override;
    bool closeTab() override;
    bool canGo(int direction) const override { return !(direction < 0 ? back_ : forward_).empty(); }
    void go(int direction) override;
    std::vector<std::filesystem::path> recentFiles() const override { return recent_; }
    int zoom() const override { return zoom_; }
    void setZoom(int z) override;
    bool pressNotice(const std::string& id, size_t action) override;
    void fillTestState(json::Value& state) const override;

    void addToolTab(ToolTab tab) override;
    void removeToolTab(const std::string& id) override;
    void showToolTab(const std::string& id, bool focus) override;
    bool hasToolTab(const std::string& id) const override;
    bool isToolTabVisible(const std::string& id) const override;
    std::string activeToolTab() const override;
    void setToolTabTitle(const std::string& id, const std::string& title) override;
    bool toolTabFocused() const override;
    bool focusActiveToolTab() override;

    void splitEditor(SplitDirection dir) override;
    void moveTabToGroup(SplitDirection dir) override;
    void focusNextGroup() override;
    bool closeGroup() override;
    void evenGroups() override;
    int groupCount() const override { return static_cast<int>(groups_.size()); }
    bool moveTabTo(const std::string& tabKey, int targetGroupId, std::optional<int> index, const std::string& side, bool copy = false) override;
    bool draggingTab() const override { return tabDrag_.has_value(); }
    void cancelTabDrag() override;
    bool fileDragOver(POINT screen) override;
    void fileDragLeave() override;
    void fileDrop(const std::vector<std::filesystem::path>& files, POINT screen) override;
    DropResult previewFileDrop(float areaX, float areaY) const override;

protected:
    void paint(ui::Canvas& c) override;
    void layout() override;
    void mouse(const ui::MouseEvent& e) override;
    void onTimer(UINT_PTR id) override;
    HCURSOR cursor(float x, float y) override;
    bool message(UINT m, WPARAM w, LPARAM l, LRESULT& result) override;

private:
    struct Place {
        std::filesystem::path path;
        lsp::Pos pos;
    };
    struct Reread;
    struct DropOverlay {
        explicit DropOverlay(HWND owner);
        ~DropOverlay();
        void show(const RECT& screenPx, bool isLine);
        void hide();
        bool visible() const;

    private:
        static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l);
        HWND hwnd_ = nullptr;
        ui::Color color_ = ui::theme::dropOverlay;
    };
    struct TabDragState {
        int sourceGroupId = 0;
        std::string tabKey;
        bool isTool = false;
        bool copy = false;
        DropResult target;
        float lastAreaX = 0.0f, lastAreaY = 0.0f;
        int autoScrollGroupId = 0;
        float autoScrollDelta = 0.0f;
    };
    struct FileDragState {
        DropResult target;
        float lastAreaX = 0.0f, lastAreaY = 0.0f;
        int autoScrollGroupId = 0;
        float autoScrollDelta = 0.0f;
    };

    EditorGroup* createGroup(int id);
    EditorGroup* findGroup(int id) const;
    EditorGroup* ensureGroup();
    EditorGroup* splitGroup(EditorGroup* target, Direction dir);
    void pruneEmptyGroup(EditorGroup* g);
    void setFocusedGroup(EditorGroup* g);
    void setCurrentGroup(EditorGroup* g, bool notifyActivated);
    void fallbackCurrentGroup(bool notifyActivated);
    void updateGroupFocusVisuals();
    void syncToolWidgets();

    HWND viewFor(DocumentImpl* d);
    HWND ownerOf(DocumentImpl* d) const;
    int tintMarker(ui::Color c);
    void onSciNotify(EditorGroup* g, const SCNotification& n);
    void onSciFocus(EditorGroup* g);
    void shiftDetachedTabs(DocumentImpl* d, long long at, long long length, bool insert);

    DocumentImpl* docOf(const std::filesystem::path& file) const;
    DocumentImpl* docOf(const Document* d) const;
    DocumentImpl* loadDoc(const std::filesystem::path& path);
    int countTabsFor(const DocumentImpl* d) const;
    GroupTab* findFileTab(const EditorGroup* g, const std::filesystem::path& path) const;
    GroupTab* findToolTab(const EditorGroup* g, const std::string& id) const;
    std::pair<EditorGroup*, GroupTab*> locateToolTab(const std::string& id) const;

    bool showTab(EditorGroup* g, GroupTab* t, bool focus);
    void attachGroupFileTab(EditorGroup* g, GroupTab* t, bool showSci);
    bool closeTabIn(EditorGroup* g, GroupTab* t);
    void removeTabIn(EditorGroup* g, GroupTab* t, bool pruneEmpty = true);
    void closeGroupTabs(EditorGroup* g, const std::function<bool(const GroupTab&, size_t)>& which);
    void tabMenu(EditorGroup* g, GroupTab* t, POINT screen);

    void rememberPlace();
    void updateCommandState();
    void toggleComment();
    void expandSelection();
    void applyReread(Reread& r);
    void acceptDisk(const std::filesystem::path& path, const FileText& text, uint64_t hash);
    bool fail(const std::filesystem::path& file, const std::string& why);

    std::vector<const Notice*> noticesFor(const EditorGroup* g) const;
    std::vector<TabAction> tabActionsFor(const EditorGroup* g) const;
    bool hasDuplicateName(const std::filesystem::path& path, const GroupTab* self) const;
    const ToolTab* findTool(const std::string& id) const;
    SplitRect treeBounds() const;
    std::optional<Sash> sashAt(float x, float y) const;
    void touchToolOrder(const std::string& id);
    std::vector<DropGroupInfo> buildDropGroupInfos() const;
    void updateDropOverlay(const DropResult& target);
    void onTabDragStart(EditorGroup* g, const std::string& tabKey, bool isTool);
    void onTabDragMove(EditorGroup* from, float gx, float gy, bool ctrl);
    void onTabDragEnd(EditorGroup* from, float gx, float gy, bool ctrl);
    void updateTabDrag(float areaX, float areaY, bool ctrl);
    bool updateFileDrag(float areaX, float areaY);
    int findTabIndex(const EditorGroup* g, const std::string& tabKey, bool isTool) const;

    core::Post post_;
    DocumentImpl::Host host_;
    HWND hidden_ = nullptr;
    void* emptyDoc_ = nullptr;
    DocumentImpl* hiddenDoc_ = nullptr;

    SplitTree splitTree_{1};
    int nextGroupId_ = 2;
    std::vector<std::unique_ptr<EditorGroup>> groups_;
    std::vector<EditorGroup*> groupOrder_;  // 先頭が最近使ったグループ
    EditorGroup* currentGroup_ = nullptr;   // active() / caret() / sciHwnd() の対象
    EditorGroup* focusedGroup_ = nullptr;   // closeTab() / moveTab() / 分割の対象

    std::vector<std::unique_ptr<DocumentImpl>> docs_;
    std::map<std::string, ToolTab> tools_;
    std::vector<std::string> toolOrder_;  // 先頭が最後に前に出たツール

    std::vector<std::filesystem::path> recent_;
    std::deque<Place> back_, forward_;
    std::vector<Notice> notices_;
    std::vector<TabAction> tabActions_;
    std::vector<ui::Color> tints_;

    bool lastCanUndo_ = false, lastCanRedo_ = false, lastCanBack_ = false, lastCanForward_ = false;
    bool hintsVisible_ = true;
    int zoom_ = 0;

    // しきいのドラッグ
    std::optional<Sash> draggingSash_;
    float dragLastPos_ = 0.0f;

    // タブ・外部ファイルのドラッグ
    static constexpr UINT_PTR kDragScrollTimer = 1;
    std::optional<TabDragState> tabDrag_;
    std::optional<FileDragState> fileDrag_;
    std::unique_ptr<DropOverlay> dropOverlay_;

    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::unique_ptr<Worker> worker_ = std::make_unique<Worker>();
};

}  // namespace editor
