// 測る対象の読み込み口 (DLL と VST3)。画面 (worker.h) と MCP (mcp_stdio.h) の両方で使う。UI には依存しない
#pragma once

#include <filesystem>
#include <string>

#include "processor.h"
#include "vst3_processor.h"

namespace scope {

namespace fs = std::filesystem;

// .vst3 か (ファイル、またはバンドルの中の DLL)
inline bool isVst3Path(const fs::path& p) { return !dsp_scope::vst3::bundleRootOf(p).empty() || dsp_scope::vst3::hasVst3Ext(p); }

// DLL と VST3 を同じように扱うための入れ物。測るときは cur を使う
struct Backend {
    dsp_scope::DllProcessor dll;
    dsp_scope::vst3::Vst3Processor vst;
    dsp_scope::Processor* cur = nullptr;

    bool load(const fs::path& path, int classIndex, std::string& err) {
        unload();
        if (isVst3Path(path)) {
            if (!vst.load(path, err)) return false;
            if (!vst.instantiate(classIndex, err)) {
                vst.unload();
                return false;
            }
            cur = &vst;
            return true;
        }
        if (!dll.load(path, err)) return false;
        cur = &dll;
        return true;
    }
    void unload() {
        dll.unload();
        vst.unload();
        cur = nullptr;
    }
};

}  // namespace scope
