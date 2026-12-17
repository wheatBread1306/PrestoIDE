// 本体ウィンドウの OLE ドラッグ＆ドロップ受け口 (IDropTarget + IDropTargetHelper)
#pragma once
#include <windows.h>

#include <ole2.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <vector>

namespace app {

// 自分のツリー発のドラッグを見分ける私用クリップボード形式 (中身は GetCurrentProcessId() の DWORD)
UINT treeDragFormat();

enum class DropZone { Tree, Editor, Terminal, Other };

class FileDropTarget final : public IDropTarget {
public:
    struct Host {
        HWND hwnd = nullptr;
        std::function<DropZone(POINT screen)> classify;
        std::function<DWORD(POINT screen, const std::vector<std::filesystem::path>& paths, bool fromTree, DWORD keyState, DWORD allowed)> dragOverTree;
        std::function<void()> dragLeaveTree;
        std::function<void(POINT screen, std::vector<std::filesystem::path> paths, bool fromTree, DWORD keyState)> dropTree;
        std::function<DWORD(POINT screen, const std::vector<std::filesystem::path>& paths, DWORD allowed)> dragOverEditor;
        std::function<void()> dragLeaveEditor;
        std::function<void(POINT screen, std::vector<std::filesystem::path> paths)> dropEditor;
        std::function<DWORD(const std::vector<std::filesystem::path>& paths, DWORD allowed)> dragOverTerminal;
        std::function<void(std::vector<std::filesystem::path> paths)> dropTerminal;
        std::function<void(std::vector<std::filesystem::path> paths)> dropOther;
    };

    explicit FileDropTarget(Host host);
    ~FileDropTarget();

    void detach();  // RevokeDragDrop 後に本体へのコールバックを切る

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDropTarget
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keyState, POINTL pt, DWORD* effect) override;
    HRESULT STDMETHODCALLTYPE DragOver(DWORD keyState, POINTL pt, DWORD* effect) override;
    HRESULT STDMETHODCALLTYPE DragLeave() override;
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keyState, POINTL pt, DWORD* effect) override;

private:
    DWORD evaluate(POINT screen, DWORD keyState, DWORD allowed);
    void leaveTree();
    void leaveEditor();
    void leaveAll();

    std::atomic<ULONG> ref_{1};
    Host host_;
    Microsoft::WRL::ComPtr<IDropTargetHelper> helper_;
    std::vector<std::filesystem::path> paths_;
    bool fromTree_ = false;
    bool overTree_ = false;
    bool overEditor_ = false;
};

}  // namespace app
