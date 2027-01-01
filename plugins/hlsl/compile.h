// hlsl-check.exe --compile <共有> <DXC の引数...>: 隣の dxcompiler.dll で 1 回だけ調べる子。
// dxc.exe は #include を自分で開くので使わず、取り込みを自分の IDxcIncludeHandler に通して、
// ネットワークやデバイスのパスは開かない (include_guard.h)。誤りは dxc.exe と同じ形で標準エラーに書く
#pragma once
#include <windows.h>
#include <objidl.h>
#include <dxcapi.h>

#include <cstdio>
#include <string>
#include <vector>

#include "hlsl_check.h"

namespace hlsl {

class IncludeHandler final : public IDxcIncludeHandler {
public:
    IncludeHandler(IDxcUtils* utils, IDxcIncludeHandler* files, std::wstring share, std::wstring own)
        : utils_(utils), files_(files), share_(std::move(share)), own_(std::move(own)) {}

    HRESULT STDMETHODCALLTYPE LoadSource(LPCWSTR name, IDxcBlob** out) override {
        if (!name || !out) return E_INVALIDARG;
        if (safeToOpen(name, share_) || (!own_.empty() && safeToOpen(name, own_))) return files_->LoadSource(name, out);
        // 開かずに、誤りになる中身を返す。取り込んだ行に診断が付く
        const std::string text = "#error " + std::string(kRefusedInclude) + "\n";
        IDxcBlobEncoding* blob = nullptr;
        const HRESULT hr = utils_->CreateBlob(text.data(), static_cast<UINT32>(text.size()), DXC_CP_UTF8, &blob);
        *out = blob;
        return hr;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (id != __uuidof(IUnknown) && id != __uuidof(IDxcIncludeHandler)) return *out = nullptr, E_NOINTERFACE;
        *out = static_cast<IDxcIncludeHandler*>(this);
        return S_OK;
    }
    // スタックに置くので、数えない
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

private:
    IDxcUtils* utils_;
    IDxcIncludeHandler* files_;
    std::wstring share_, own_;  // 開いてよい共有: 調べるファイルと、その写し (TEMP) のもの
};

// args の最後は、調べる中身を書いたファイル。終了コードは dxc.exe と同じ (成功 0、失敗 1)
inline int compileOnce(const std::wstring& share, const std::vector<std::wstring>& args) {
    const auto fail = [](const std::string& why) {
        std::fwrite(why.data(), 1, why.size(), stderr);
        return 1;
    };
    // 現在のフォルダー (調べているプロジェクト) の DLL は読まない
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    const HMODULE dll = LoadLibraryExW((presto::exeFolder() / L"dxcompiler.dll").c_str(), nullptr,
                                       LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    const auto create = dll ? reinterpret_cast<DxcCreateInstanceProc>(reinterpret_cast<void*>(GetProcAddress(dll, "DxcCreateInstance"))) : nullptr;
    if (!create) return fail("dxcompiler.dll を読み込めません");
    // このプロセスはすぐ終わるので、COM のものは解放しない
    IDxcUtils* utils = nullptr;
    IDxcCompiler3* compiler = nullptr;
    IDxcIncludeHandler* files = nullptr;
    if (FAILED(create(CLSID_DxcUtils, IID_PPV_ARGS(&utils))) || FAILED(create(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler))) ||
        FAILED(utils->CreateDefaultIncludeHandler(&files)))
        return fail("DXC を始められません");
    const auto source = presto::readFile(args.back());
    if (!source) return fail("一時ファイルを読めません");

    std::vector<LPCWSTR> argv;
    for (size_t i = 0; i < args.size(); ++i) {
        // dxc.exe だけのもの。コンパイラは知らない (arguments が足す -nologo と -Fo NUL)
        if (args[i] == L"-nologo") continue;
        if (args[i] == L"-Fo") {
            ++i;
            continue;
        }
        argv.push_back(args[i].c_str());
    }
    IncludeHandler includes(utils, files, share, shareOf(args.back()));
    const DxcBuffer buffer{source->data(), source->size(), DXC_CP_UTF8};
    IDxcResult* result = nullptr;
    HRESULT hr = compiler->Compile(&buffer, argv.data(), static_cast<UINT32>(argv.size()), &includes, IID_PPV_ARGS(&result));
    HRESULT status = E_FAIL;
    if (FAILED(hr) || FAILED(result->GetStatus(&status))) return fail("DXC が失敗しました");
    IDxcBlobUtf8* errors = nullptr;
    if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr)) && errors)
        std::fwrite(errors->GetStringPointer(), 1, errors->GetStringLength(), stderr);
    std::fflush(stderr);
    return SUCCEEDED(status) ? 0 : 1;
}

}  // namespace hlsl
