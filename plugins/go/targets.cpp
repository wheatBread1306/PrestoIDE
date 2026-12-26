// go プラグインの実行の対象を返す (go-targets.exe)。中身は go_targets.h
#include "go_targets.h"

int wmain(int argc, wchar_t** argv) { return targets::serve(argc, argv, go_targets::list); }
