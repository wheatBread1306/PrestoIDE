// java プラグインの実行の対象を返す (java-targets.exe)。中身は java_targets.h
#include "java_targets.h"

int wmain(int argc, wchar_t** argv) { return targets::serve(argc, argv, java_targets::list); }
