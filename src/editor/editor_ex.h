// 骨組み (src/app/main_window) だけが使う、編集画面の追加の窓口。機能からは editor_area.h だけを使う
#pragma once
#include <optional>

#include "editor/drop_target.h"
#include "editor/editor_area.h"
#include "ui/file_kind.h"

namespace editor {

enum class EditCommand { Undo, Redo, Duplicate, DeleteLine, Comment, LineUp, LineDown, Expand, NextOccurrence, FindNext, FindPrev };
enum class SplitDirection { Left, Right, Up, Down };

struct ToolTab {
    std::string id;
    std::string title;
    ui::Icon icon = ui::Icon::None;
    ui::Widget* widget = nullptr;
    std::function<void()> onClose;
    bool inActiveGroup = false;  // true なら、右隣ではなく今のグループの前面のタブの次に足す (ファイルと同じ扱いの表示用)
};

class EditorAreaEx : public EditorArea {
public:
    virtual void run(EditCommand c) = 0;
    virtual Document* activeFileTab() const = 0;  // 前面のタブがファイルならその文書、ツールタブや空なら nullptr
    virtual bool saveAs(Document* d, const std::filesystem::path& dst) = 0;  // 別名で保存し、タブを新しいパスへ替える
    virtual bool revert(Document* d) = 0;  // 変更を捨ててディスクの内容で読み直す (未保存なら確認)
    virtual bool canUndo() const = 0;
    virtual bool canRedo() const = 0;
    virtual void focusText() = 0;
    virtual bool findFocused() const = 0;
    virtual int tabCount() const = 0;
    virtual void moveTab(int delta) = 0;  // 隣のタブ (端で一周)
    virtual void lastTab() = 0;           // 直前のタブ
    virtual bool closeTab() = 0;          // 前面のタブ
    virtual bool canGo(int direction) const = 0;  // 前 (-1) と次 (1) の位置
    virtual void go(int direction) = 0;
    virtual std::vector<std::filesystem::path> recentFiles() const = 0;  // 先頭が最新
    virtual int zoom() const = 0;
    virtual void setZoom(int z) = 0;
    virtual bool pressNotice(const std::string& id, size_t action) = 0;
    virtual void fillTestState(json::Value& state) const = 0;

    // ---- ツールタブとグループ分割 ----
    virtual void addToolTab(ToolTab tab) = 0;
    virtual void removeToolTab(const std::string& id) = 0;
    virtual void showToolTab(const std::string& id, bool focus) = 0;
    virtual bool hasToolTab(const std::string& id) const = 0;
    virtual bool isToolTabVisible(const std::string& id) const = 0;
    virtual std::string activeToolTab() const = 0;
    virtual void setToolTabTitle(const std::string& id, const std::string& title) = 0;
    virtual bool toolTabFocused() const = 0;
    virtual bool focusActiveToolTab() = 0;

    virtual void splitEditor(SplitDirection dir) = 0;
    virtual void moveTabToGroup(SplitDirection dir) = 0;
    virtual void focusNextGroup() = 0;
    virtual bool closeGroup() = 0;
    virtual void evenGroups() = 0;
    virtual int groupCount() const = 0;
    virtual bool moveTabTo(const std::string& tabKey, int targetGroupId, std::optional<int> index, const std::string& side, bool copy = false) = 0;
    virtual bool draggingTab() const = 0;
    virtual void cancelTabDrag() = 0;
    virtual bool fileDragOver(POINT screen) = 0;
    virtual void fileDragLeave() = 0;
    virtual void fileDrop(const std::vector<std::filesystem::path>& files, POINT screen) = 0;
    virtual DropResult previewFileDrop(float areaX, float areaY) const = 0;

    ui::Signal<> zoomChanged;
    ui::Signal<> titleChanged;         // 前面の文書、未保存、文字コードのどれかが変わった
    ui::Signal<> commandStateChanged;  // canUndo / canRedo / canGo のどれかが変わった
    ui::Signal<POINT> contextMenu;     // 編集の右クリック。画面座標
    ui::Signal<ui::FileKind, bool> fileColorMenu;  // タブの右クリックから色変更 (bool: true なら既定に戻す)

protected:
    using EditorArea::EditorArea;
};

}  // namespace editor
