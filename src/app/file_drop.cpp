#include "app/file_drop.h"

#include <shellapi.h>
#include <shlobj.h>

#include <utility>

namespace app {

namespace fs = std::filesystem;

namespace {

std::vector<fs::path> readDropPaths(IDataObject* data) {
    std::vector<fs::path> out;
    if (!data) return out;
    FORMATETC fe{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM sm{};
    if (FAILED(data->GetData(&fe, &sm))) return out;
    if (sm.tymed == TYMED_HGLOBAL && sm.hGlobal) {
        const auto drop = reinterpret_cast<HDROP>(sm.hGlobal);
        const UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        out.reserve(n);
        for (UINT i = 0; i < n; ++i) {
            const UINT len = DragQueryFileW(drop, i, nullptr, 0);
            std::wstring s(len, L'\0');
            if (len > 0) DragQueryFileW(drop, i, s.data(), len + 1);
            if (!s.empty()) out.emplace_back(std::move(s));
        }
    }
    ReleaseStgMedium(&sm);
    return out;
}

bool isOwnTreeDrag(IDataObject* data) {
    if (!data) return false;
    FORMATETC fe{static_cast<CLIPFORMAT>(treeDragFormat()), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM sm{};
    if (FAILED(data->GetData(&fe, &sm))) return false;
    bool own = false;
    if (sm.tymed == TYMED_HGLOBAL && sm.hGlobal) {
        if (const auto* pid = static_cast<const DWORD*>(GlobalLock(sm.hGlobal))) {
            if (GlobalSize(sm.hGlobal) >= sizeof(DWORD)) own = (*pid == GetCurrentProcessId());
            GlobalUnlock(sm.hGlobal);
        }
    }
    ReleaseStgMedium(&sm);
    return own;
}

}  // namespace

UINT treeDragFormat() {
    static const UINT fmt = RegisterClipboardFormatW(L"PrestoIDE.TreeDrag");
    return fmt;
}

FileDropTarget::FileDropTarget(Host host) : host_(std::move(host)) {
    CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper_));
}

FileDropTarget::~FileDropTarget() = default;

void FileDropTarget::detach() {
    leaveAll();
    host_ = {};
    paths_.clear();
    fromTree_ = false;
}

HRESULT STDMETHODCALLTYPE FileDropTarget::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDropTarget) {
        *ppv = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE FileDropTarget::AddRef() { return ++ref_; }

ULONG STDMETHODCALLTYPE FileDropTarget::Release() {
    const ULONG n = --ref_;
    if (n == 0) delete this;
    return n;
}

void FileDropTarget::leaveTree() {
    if (!overTree_) return;
    overTree_ = false;
    if (host_.dragLeaveTree) host_.dragLeaveTree();
}

void FileDropTarget::leaveEditor() {
    if (!overEditor_) return;
    overEditor_ = false;
    if (host_.dragLeaveEditor) host_.dragLeaveEditor();
}

void FileDropTarget::leaveAll() {
    leaveTree();
    leaveEditor();
}

DWORD FileDropTarget::evaluate(POINT screen, DWORD keyState, DWORD allowed) {
    if (paths_.empty() || !host_.classify) {
        leaveAll();
        return DROPEFFECT_NONE;
    }
    switch (host_.classify(screen)) {
        case DropZone::Tree:
            leaveEditor();
            overTree_ = true;
            return host_.dragOverTree ? host_.dragOverTree(screen, paths_, fromTree_, keyState, allowed) : DROPEFFECT_NONE;
        case DropZone::Editor:
            leaveTree();
            overEditor_ = true;
            return host_.dragOverEditor ? host_.dragOverEditor(screen, paths_, allowed) : DROPEFFECT_NONE;
        case DropZone::Terminal:
            leaveAll();
            return host_.dragOverTerminal ? host_.dragOverTerminal(paths_, allowed) : DROPEFFECT_NONE;
        case DropZone::Other:
            leaveAll();
            if (fromTree_) return DROPEFFECT_NONE;
            if ((allowed & DROPEFFECT_COPY) != 0) return DROPEFFECT_COPY;
            if ((allowed & DROPEFFECT_LINK) != 0) return DROPEFFECT_LINK;
            if ((allowed & DROPEFFECT_MOVE) != 0) return DROPEFFECT_MOVE;
            return DROPEFFECT_NONE;
    }
    return DROPEFFECT_NONE;
}

HRESULT STDMETHODCALLTYPE FileDropTarget::DragEnter(IDataObject* data, DWORD keyState, POINTL pt, DWORD* effect) {
    if (!effect) return E_INVALIDARG;
    paths_ = readDropPaths(data);
    fromTree_ = isOwnTreeDrag(data);
    POINT p{pt.x, pt.y};
    *effect = evaluate(p, keyState, *effect);
    if (helper_ && host_.hwnd) helper_->DragEnter(host_.hwnd, data, &p, *effect);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE FileDropTarget::DragOver(DWORD keyState, POINTL pt, DWORD* effect) {
    if (!effect) return E_INVALIDARG;
    POINT p{pt.x, pt.y};
    *effect = evaluate(p, keyState, *effect);
    if (helper_) helper_->DragOver(&p, *effect);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE FileDropTarget::DragLeave() {
    leaveAll();
    paths_.clear();
    fromTree_ = false;
    if (helper_) helper_->DragLeave();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE FileDropTarget::Drop(IDataObject* data, DWORD keyState, POINTL pt, DWORD* effect) {
    if (!effect) return E_INVALIDARG;
    auto dropped = readDropPaths(data);
    if (dropped.empty()) dropped = std::move(paths_);
    const bool fromTree = data ? isOwnTreeDrag(data) : fromTree_;
    paths_ = dropped;
    fromTree_ = fromTree;
    POINT p{pt.x, pt.y};
    const DWORD result = evaluate(p, keyState, *effect);
    *effect = result;
    if (helper_) helper_->Drop(data, &p, *effect);
    leaveAll();
    paths_.clear();
    fromTree_ = false;

    if (result != DROPEFFECT_NONE && !dropped.empty() && host_.classify) {
        switch (host_.classify(p)) {
            case DropZone::Tree:
                if (host_.dropTree) host_.dropTree(p, std::move(dropped), fromTree, keyState);
                break;
            case DropZone::Editor:
                if (host_.dropEditor) host_.dropEditor(p, std::move(dropped));
                break;
            case DropZone::Terminal:
                if (host_.dropTerminal) host_.dropTerminal(std::move(dropped));
                break;
            case DropZone::Other:
                if (!fromTree && host_.dropOther) host_.dropOther(std::move(dropped));
                break;
        }
    }
    return S_OK;
}

}  // namespace app
