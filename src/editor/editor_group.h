// エディターグループ 1 つ分: タブ列 + 自分の Scintilla 1 枚 + FindBar + OverviewStrip + 帯
#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "editor/document.h"
#include "editor/editor_ex.h"
#include "editor/find_bar.h"
#include "editor/overview_strip.h"

namespace editor {

struct GroupTab {
    enum class Kind { File, Tool };
    Kind kind = Kind::File;

    // ファイルタブ用
    std::filesystem::path path;
    DocumentImpl* doc = nullptr;  // まだ読んでいなければ nullptr (所有は EditorAreaImpl)
    lsp::Pos pendingCaret{};      // 読む前だけ使う
    int pendingFirstLine = 0;
    long long caret = 0, anchor = 0;  // 同じグループの裏にいる間の位置
    int firstLine = 0, xOffset = 0;
    bool hasSavedView = false;

    // ツールタブ用
    std::string toolId;
};

class EditorGroup final : public ui::Widget {
public:
    struct Host {
        void* emptyDoc = nullptr;
        std::function<const ToolTab*(const std::string&)> findTool;
        std::function<std::vector<const Notice*>(const EditorGroup*)> notices;
        std::function<std::vector<TabAction>(const EditorGroup*)> tabActions;
        std::function<bool(const std::filesystem::path&, const GroupTab*)> hasDuplicateName;
        std::function<void(EditorGroup*, const SCNotification&)> onSciNotify;
        std::function<void(EditorGroup*)> onSciFocus;
        std::function<void(EditorGroup*)> onFindHighlight;
        std::function<void(EditorGroup*)> onOccurrencesHighlight;
        std::function<void(EditorGroup*, lsp::Pos)> onCtrlClick;
        std::function<void(EditorGroup*, POINT)> onContextMenu;
        std::function<void(EditorGroup*, int, POINT)> onMarginRightClick;
        std::function<void(EditorGroup*, GroupTab*)> onTabSelect;
        std::function<void(EditorGroup*, GroupTab*)> onTabClose;
        std::function<void(EditorGroup*, GroupTab*, POINT)> onTabMenu;
        std::function<void(EditorGroup*, SplitDirection)> onSplitButton;
        std::function<void(EditorGroup*, const std::string&, bool)> onTabDragStart;
        std::function<void(EditorGroup*, float, float, bool)> onTabDragMove;
        std::function<void(EditorGroup*, float, float, bool)> onTabDragEnd;
        std::function<void()> onTabDragCancel;
        std::function<bool()> isTabDragging;
        std::function<bool()> isTabDragValid;
        std::function<void(const std::string&)> onNoticeClose;
        std::function<void(const std::string&, size_t)> onNoticeAction;
        std::function<void(EditorGroup*)> onLayout;
    };

    EditorGroup(HWND parent, int id, Host host);
    ~EditorGroup() override;

    int id() const { return id_; }
    HWND sciHwnd() const { return sci_; }
    FindBar& findBar() { return *findBar_; }
    const FindBar& findBar() const { return *findBar_; }
    OverviewStrip& overview() { return *overview_; }
    const OverviewStrip& overview() const { return *overview_; }

    std::vector<std::unique_ptr<GroupTab>>& tabs() { return tabs_; }
    const std::vector<std::unique_ptr<GroupTab>>& tabs() const { return tabs_; }
    GroupTab* activeTab() const { return active_; }
    GroupTab* fileTab() const { return fileTab_; }
    DocumentImpl* attachedDoc() const { return fileTab_ ? fileTab_->doc : nullptr; }

    bool isFocusedGroup() const { return focusedGroup_; }
    void setFocusedGroup(bool on);
    void setSwitching(bool s) { switching_ = s; }
    bool switching() const { return switching_; }

    void setUpView(const std::vector<ui::Color>& tints, int zoom);
    void defineTintMarker(int markerNum, ui::Color c);
    void setZoom(int z);

    // ファイルタブを Scintilla に差す。showSci が true なら表示する
    void attachFileTab(GroupTab* t, bool showSci, bool hintsVisible);
    void detachSci();
    void clearTabs();
    void setActiveTab(GroupTab* t);
    void storeFileView();
    void removeFromUsed(GroupTab* t);
    GroupTab* mostRecentTab() const { return used_.empty() ? nullptr : used_.front(); }
    GroupTab* nextUsedTab() const;
    void clearHover() { hover_ = {}; }

    void updateMargins();
    void resetMarginDigits() { marginDigits_ = 0; }
    void updateCaretLine();
    void updateBraces();
    void updateOverview();
    void updateGitMarks();  // doc->changes をガターの変更マーカーに反映する
    void applyHints(bool visible);
    void clearOccurrences();
    void clearOccurrenceStateOnly();
    void scheduleOccurrences();
    void updateOccurrences();
    void charAdded(int ch);

    RECT bodyRectPx() const;
    ui::Rect tabRectDip(size_t index) const;
    float tabBarRightLimitDip() const;
    bool scrollTabsBy(float deltaDip);
    void clearDragCandidate() { dragCand_ = {}; }
    void revealActiveTab();
    void refreshLayout() { layout(); }
    void focusText();
    bool findFocused() const { return findBar_ && findBar_->visible() && findBar_->focused(); }
    int occurrenceCount() const { return occurrenceCount_; }
    int firstVisibleLine() const;
    int visibleLines() const;
    void scrollTo(int line, bool center);

protected:
    void paint(ui::Canvas& c) override;
    void layout() override;
    void mouse(const ui::MouseEvent& e) override;
    HCURSOR cursor(float x, float y) override;
    void onTimer(UINT_PTR id) override;
    bool message(UINT m, WPARAM w, LPARAM l, LRESULT& result) override;

private:
    enum class Part { None, Tab, TabClose, TabAction, SplitBtn, NoticeAction, NoticeClose };
    struct Hit {
        Part part = Part::None;
        size_t index = 0, action = 0;
        bool operator==(const Hit&) const = default;
    };

    static LRESULT CALLBACK sciProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR self);
    std::optional<LRESULT> sciMessage(UINT m, WPARAM w, LPARAM l);

    std::string tabTitle(const GroupTab& t, std::string* folder) const;
    float tabWidth(const GroupTab& t) const;
    float rightButtonsWidth(const std::vector<TabAction>& actions) const;
    ui::Rect splitButtonRect() const;
    ui::Rect tabActionRect(const std::vector<TabAction>& actions, size_t index) const;
    float noticeTop() const { return tabs_.empty() ? 0.0f : ui::theme::tabHeight; }
    ui::Rect noticeButton(size_t index, const Notice& n, size_t action) const;
    Hit hit(float x, float y) const;

    static constexpr UINT_PTR kOccurrenceTimer = 1;
    static constexpr UINT_PTR kTipTimer = 2;

    int id_ = 0;
    Host host_;
    HWND sci_ = nullptr;
    std::unique_ptr<FindBar> findBar_;
    std::unique_ptr<OverviewStrip> overview_;
    std::vector<std::unique_ptr<GroupTab>> tabs_;
    GroupTab* active_ = nullptr;
    GroupTab* fileTab_ = nullptr;
    std::vector<GroupTab*> used_;
    std::vector<int> occurrenceLines_;
    int occurrenceCount_ = 0;
    int marginDigits_ = 0;
    float tabScroll_ = 0.0f;
    Hit hover_;
    struct DragCandidate {
        bool active = false;
        bool started = false;
        std::string tabKey;
        bool isTool = false;
        float startX = 0.0f, startY = 0.0f;
    };
    DragCandidate dragCand_;
    bool switching_ = false;
    bool focusedGroup_ = false;
};

}  // namespace editor
