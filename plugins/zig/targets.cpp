// zig プラグインの実行の対象を返す (zig-targets.exe)。中身は zig_targets.h
#include "zig_targets.h"

int wmain(int argc, wchar_t** argv) { return targets::serve(argc, argv, zig_targets::list); }
