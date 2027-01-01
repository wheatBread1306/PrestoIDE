cmake_minimum_required(VERSION 3.25)
project(PrestoIDE LANGUAGES C CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# C ランタイムを静的リンクして、exe 1 つで動くようにする
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)

# ---- 同梱ライブラリ (警告は出さない) ----
file(GLOB SCI_SRC CONFIGURE_DEPENDS third_party/scintilla/src/*.cxx)
add_library(scintilla STATIC ${SCI_SRC}
  third_party/scintilla/win32/HanjaDic.cxx third_party/scintilla/win32/ListBox.cxx
  third_party/scintilla/win32/PlatWin.cxx third_party/scintilla/win32/ScintillaWin.cxx
  third_party/scintilla/win32/SurfaceD2D.cxx third_party/scintilla/win32/SurfaceGDI.cxx)
target_include_directories(scintilla PUBLIC third_party/scintilla/include PRIVATE third_party/scintilla/src third_party/scintilla/win32)
target_compile_definitions(scintilla PRIVATE STATIC_BUILD)
target_link_libraries(scintilla PUBLIC user32 gdi32 imm32 ole32 oleaut32 advapi32)

# Lexilla.cxx は 140 個すべての lexer を参照するので使わない。必要な lexer だけを src/editor/lexers.cpp から直接参照する
file(GLOB LEX_SRC CONFIGURE_DEPENDS third_party/lexilla/lexers/*.cxx third_party/lexilla/lexlib/*.cxx)
add_library(lexilla STATIC ${LEX_SRC})
target_include_directories(lexilla PUBLIC third_party/lexilla/include third_party/lexilla/lexlib third_party/scintilla/include)

file(GLOB VT_SRC CONFIGURE_DEPENDS third_party/libvterm/src/*.c)
add_library(vterm STATIC ${VT_SRC})
target_include_directories(vterm PUBLIC third_party/libvterm/include PRIVATE third_party/libvterm/src)

file(GLOB MD4C_SRC CONFIGURE_DEPENDS third_party/md4c/*.c)
add_library(md4c STATIC ${MD4C_SRC})
target_include_directories(md4c PUBLIC third_party/md4c)

foreach(t scintilla lexilla vterm md4c)
  target_compile_options(${t} PRIVATE /W0 /utf-8)
endforeach()

# ---- 自作部分。フォルダにファイルを足せば自動で入る ----
function(editor_module name)
  file(GLOB srcs CONFIGURE_DEPENDS src/${name}/*.cpp src/${name}/*.h)
  add_library(${name} STATIC ${srcs})
  target_include_directories(${name} PUBLIC src)
  target_compile_options(${name} PRIVATE /utf-8 /W4 /WX /permissive-)
  set_target_properties(${name} PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(${name} PUBLIC ${ARGN})
endfunction()

editor_module(core shell32 ole32)
editor_module(rpc core)
editor_module(project core)
editor_module(asm project dbghelp)
editor_module(lsp rpc)
editor_module(dap rpc project ws2_32)
editor_module(terminal project vterm d2d1 dwrite user32 gdi32 imm32)
editor_module(mcp core ws2_32 bcrypt)

file(GLOB PROBE_SRC CONFIGURE_DEPENDS src/probe/*.cpp)
if(PROBE_SRC)
add_executable(probe ${PROBE_SRC})
target_compile_options(probe PRIVATE /utf-8 /W4 /WX /permissive-)
target_link_libraries(probe PRIVATE asm lsp dap)
endif()

set(WEBVIEW2_INCLUDE "${CMAKE_SOURCE_DIR}/tools/webview2/build/native/include")
set(WEBVIEW2_LIB "${CMAKE_SOURCE_DIR}/tools/webview2/build/native/x64/WebView2LoaderStatic.lib")
if(NOT EXISTS "${WEBVIEW2_INCLUDE}/WebView2.h" OR NOT EXISTS "${WEBVIEW2_LIB}")
  message(FATAL_ERROR "WebView2 SDK が tools/webview2 にありません。pwsh -File scripts/fetch-tools.ps1 を実行してください")
endif()

file(GLOB APP_SRC CONFIGURE_DEPENDS src/app/*.cpp src/ui/*.cpp src/editor/*.cpp src/app/*.h src/ui/*.h src/editor/*.h res/*.rc res/*.manifest)
if(APP_SRC)
add_executable(PrestoIDE WIN32 ${APP_SRC})
target_include_directories(PrestoIDE PRIVATE src res)
target_include_directories(PrestoIDE SYSTEM PRIVATE "${WEBVIEW2_INCLUDE}")
target_compile_options(PrestoIDE PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/utf-8 /W4 /WX /permissive->)
target_link_libraries(PrestoIDE PRIVATE asm lsp dap terminal mcp scintilla lexilla md4c "${WEBVIEW2_LIB}" d2d1 dwrite comctl32 comdlg32 dwmapi uxtheme shell32 shlwapi version ole32 oleaut32 advapi32)
endif()

# MCP の待ち受け (Winsock) は最初の描画の後に始めるので、DLL も使うときに読む (起動を遅くしない)
if(TARGET PrestoIDE)
  target_link_options(PrestoIDE PRIVATE /DELAYLOAD:ws2_32.dll)
  target_link_libraries(PrestoIDE PRIVATE delayimp)
endif()

foreach(t probe PrestoIDE)
  if(TARGET ${t})
    target_link_options(${t} PRIVATE /DEBUG /INCREMENTAL:NO $<$<CONFIG:Release>:/OPT:REF /OPT:ICF>)
  endif()
endforeach()

# ---- テスト。tests/<名前>_test.cpp が 1 つの exe になる ----
enable_testing()
file(GLOB TEST_SRC CONFIGURE_DEPENDS tests/*_test.cpp)
foreach(src ${TEST_SRC})
  get_filename_component(t ${src} NAME_WE)
  add_executable(${t} ${src})
  target_include_directories(${t} PRIVATE third_party/doctest/doctest)
  target_compile_options(${t} PRIVATE /utf-8 /W4 /permissive-)
  if(t STREQUAL "glsl_plugin_test")  # プラグインの純粋な部分も試す
    target_include_directories(${t} PRIVATE sdk)
  endif()
  target_compile_definitions(${t} PRIVATE TEST_DATA_DIR="${CMAKE_SOURCE_DIR}/tests/data")
  target_link_libraries(${t} PRIVATE asm lsp dap terminal mcp md4c)
  add_test(NAME ${t} COMMAND ${t})
  if(t STREQUAL "ui_widgets_test")  # 描画の時間を測るので、ほかと並べて動かさない
    set_tests_properties(${t} PROPERTIES RUN_SERIAL TRUE)
  endif()
  if(t STREQUAL "vtune_plugin_test")
    target_include_directories(${t} PRIVATE sdk plugins/vtune)
  endif()
  if(t STREQUAL "ui_diff_view_test")
    target_link_libraries(${t} PRIVATE scintilla lexilla)
  endif()
  if(t STREQUAL "dsp_measure_test")
    target_include_directories(${t} PRIVATE sdk plugins/dsp-scope)
    # 読み込みテスト用の DLL (ABI 1、ABI 2 のステレオとモノラル、見本)
    foreach(fx abi1_fixture abi2_stereo_fixture abi2_mono_fixture abi2_comp_fixture abi2_broken_fixture)
      add_library(dsp_${fx} SHARED tests/dsp_fixtures/${fx}.cpp)
      target_include_directories(dsp_${fx} PRIVATE sdk)
      target_compile_options(dsp_${fx} PRIVATE /utf-8 /W4 /WX /permissive-)
      add_dependencies(${t} dsp_${fx})
    endforeach()
    add_library(dsp_sample_biquad SHARED samples/dsp-biquad/biquad.cpp)
    target_include_directories(dsp_sample_biquad PRIVATE sdk)
    target_compile_options(dsp_sample_biquad PRIVATE /utf-8 /W4 /WX /permissive-)
    add_dependencies(${t} dsp_sample_biquad vst3_gain_fixture)
    target_link_libraries(${t} PRIVATE vst3sdk_host shell32 ole32)
    target_compile_definitions(${t} PRIVATE
      "FIXTURE_ABI1_DLL=\"$<TARGET_FILE:dsp_abi1_fixture>\""
      "FIXTURE_ABI2_STEREO_DLL=\"$<TARGET_FILE:dsp_abi2_stereo_fixture>\""
      "FIXTURE_ABI2_MONO_DLL=\"$<TARGET_FILE:dsp_abi2_mono_fixture>\""
      "FIXTURE_ABI2_COMP_DLL=\"$<TARGET_FILE:dsp_abi2_comp_fixture>\""
      "FIXTURE_ABI2_BROKEN_DLL=\"$<TARGET_FILE:dsp_abi2_broken_fixture>\""
      "FIXTURE_VST3_GAIN=\"$<TARGET_FILE:vst3_gain_fixture>\""
      "SAMPLE_BIQUAD_DLL=\"$<TARGET_FILE:dsp_sample_biquad>\"")
  endif()
endforeach()

# 見本プラグイン (テスト用)
if(EXISTS ${CMAKE_SOURCE_DIR}/samples/plugin-hello/main.cpp)
  add_executable(plugin_hello WIN32 samples/plugin-hello/main.cpp)
  target_include_directories(plugin_hello PRIVATE sdk)
  target_compile_options(plugin_hello PRIVATE /utf-8 /W4 /WX /permissive-)
  target_link_libraries(plugin_hello PRIVATE user32 gdi32)
endif()

# VST3 SDK (MIT。third_party/vst3sdk)。警告はこのソースだけ /W4 /WX を外す (自作部分は /W4 /WX のまま)
set(VST3 ${CMAKE_SOURCE_DIR}/third_party/vst3sdk)
set(VST3_DEFS "$<IF:$<CONFIG:Debug>,DEVELOPMENT=1,RELEASE=1>")
# ホストにもプラグインにも要る部分 (インターフェースの定義、基底クラス)
add_library(vst3sdk_base STATIC
  ${VST3}/pluginterfaces/base/conststringtable.cpp ${VST3}/pluginterfaces/base/coreiids.cpp
  ${VST3}/pluginterfaces/base/funknown.cpp ${VST3}/pluginterfaces/base/ustring.cpp
  ${VST3}/base/source/baseiids.cpp ${VST3}/base/source/fbuffer.cpp ${VST3}/base/source/fdebug.cpp
  ${VST3}/base/source/fobject.cpp ${VST3}/base/source/fstreamer.cpp ${VST3}/base/source/fstring.cpp ${VST3}/base/source/updatehandler.cpp
  ${VST3}/base/thread/source/fcondition.cpp ${VST3}/base/thread/source/flock.cpp
  ${VST3}/public.sdk/source/vst/vstinitiids.cpp ${VST3}/public.sdk/source/common/commoniids.cpp
  ${VST3}/public.sdk/source/common/memorystream.cpp)
# ホスト側 (dsp_scope に入る)
add_library(vst3sdk_host STATIC
  ${VST3}/public.sdk/source/vst/hosting/hostclasses.cpp ${VST3}/public.sdk/source/vst/hosting/parameterchanges.cpp
  ${VST3}/public.sdk/source/vst/hosting/pluginterfacesupport.cpp ${VST3}/public.sdk/source/vst/utility/stringconvert.cpp ${VST3}/public.sdk/source/common/commonstringconvert.cpp
  ${VST3}/public.sdk/source/common/threadchecker_win32.cpp)
target_link_libraries(vst3sdk_host PUBLIC vst3sdk_base)
# テスト用の VST3 プラグインを作る側
add_library(vst3sdk_plugin STATIC
  ${VST3}/public.sdk/source/vst/vstaudioeffect.cpp ${VST3}/public.sdk/source/vst/vstbus.cpp
  ${VST3}/public.sdk/source/vst/vstcomponent.cpp ${VST3}/public.sdk/source/vst/vstcomponentbase.cpp
  ${VST3}/public.sdk/source/vst/vsteditcontroller.cpp ${VST3}/public.sdk/source/vst/vstparameters.cpp
  ${VST3}/public.sdk/source/common/pluginview.cpp ${VST3}/public.sdk/source/main/pluginfactory.cpp
  ${VST3}/public.sdk/source/main/moduleinit.cpp)
target_link_libraries(vst3sdk_plugin PUBLIC vst3sdk_base)
foreach(l vst3sdk_base vst3sdk_host vst3sdk_plugin)
  target_include_directories(${l} PUBLIC ${VST3})
  target_compile_definitions(${l} PUBLIC ${VST3_DEFS})
  target_compile_options(${l} PRIVATE /utf-8 /w)
endforeach()
# 自作のコードからは、SDK のヘッダーの警告を出さない
target_compile_options(vst3sdk_base INTERFACE /external:I${VST3} /external:W0)

# テスト用の VST3 プラグイン (ゲインと R の遅延)。SDK の CMake は使わず、.vst3 の名前の DLL として出す
add_library(vst3_gain_fixture MODULE tests/dsp_fixtures/vst3_gain/gain_plugin.cpp ${VST3}/public.sdk/source/main/dllmain.cpp)
set_target_properties(vst3_gain_fixture PROPERTIES PREFIX "" SUFFIX ".vst3" OUTPUT_NAME "gain_fixture")
target_link_libraries(vst3_gain_fixture PRIVATE vst3sdk_plugin user32 gdi32)
target_compile_options(vst3_gain_fixture PRIVATE /utf-8 /W4 /WX /permissive- /wd4100)
set_source_files_properties(${VST3}/public.sdk/source/main/dllmain.cpp PROPERTIES COMPILE_OPTIONS "/w")

# DSP スコープ プラグイン
if(EXISTS ${CMAKE_SOURCE_DIR}/plugins/dsp-scope/main.cpp)
  add_executable(dsp_scope WIN32 plugins/dsp-scope/main.cpp)
  target_include_directories(dsp_scope PRIVATE sdk plugins/dsp-scope)
  target_compile_options(dsp_scope PRIVATE /utf-8 /W4 /WX /permissive-)
  target_link_libraries(dsp_scope PRIVATE d2d1 dwrite user32 gdi32 ole32 shell32 vst3sdk_host)
endif()

# 言語の実行環境の起動役。web プラグインが plugins/web/bin/node-launch.exe として同梱する。
# 探し方は言語ごとにプラグイン側が持つ（本体は知らない）。python 用は同じ launcher.cpp に find を足して作る
add_executable(node_launch plugins/runtime-launcher/node_launch.cpp plugins/runtime-launcher/launcher.cpp)
set_target_properties(node_launch PROPERTIES OUTPUT_NAME "node-launch")
target_compile_options(node_launch PRIVATE /utf-8 /W4 /WX /permissive-)

# python プラグインが plugins/python/bin/python-launch.exe として同梱する Python の起動役
add_executable(python_launch plugins/runtime-launcher/python_launch.cpp plugins/runtime-launcher/launcher.cpp)
set_target_properties(python_launch PROPERTIES OUTPUT_NAME "python-launch")
target_compile_options(python_launch PRIVATE /utf-8 /W4 /WX /permissive-)

# csharp プラグインが plugins/csharp/bin/csharp-launch.exe として同梱する .NET の起動役と、実行の対象を返す csharp-targets.exe
add_executable(csharp_launch plugins/runtime-launcher/csharp_launch.cpp plugins/runtime-launcher/launcher.cpp)
set_target_properties(csharp_launch PROPERTIES OUTPUT_NAME "csharp-launch")
target_compile_options(csharp_launch PRIVATE /utf-8 /W4 /WX /permissive-)
add_executable(csharp_targets plugins/csharp/targets.cpp)
set_target_properties(csharp_targets PROPERTIES OUTPUT_NAME "csharp-targets")
target_compile_options(csharp_targets PRIVATE /utf-8 /W4 /WX /permissive-)

# go プラグインが plugins/go/bin/go-launch.exe として同梱する Go の起動役と、実行の対象を返す go-targets.exe
add_executable(go_launch plugins/runtime-launcher/go_launch.cpp plugins/runtime-launcher/launcher.cpp)
set_target_properties(go_launch PROPERTIES OUTPUT_NAME "go-launch")
target_compile_options(go_launch PRIVATE /utf-8 /W4 /WX /permissive-)
add_executable(go_targets plugins/go/targets.cpp)
set_target_properties(go_targets PROPERTIES OUTPUT_NAME "go-targets")
target_compile_options(go_targets PRIVATE /utf-8 /W4 /WX /permissive-)

# zig プラグインが plugins/zig/bin/zig-launch.exe として同梱する Zig の起動役と、実行の対象を返す zig-targets.exe
add_executable(zig_launch plugins/runtime-launcher/zig_launch.cpp plugins/runtime-launcher/launcher.cpp)
set_target_properties(zig_launch PROPERTIES OUTPUT_NAME "zig-launch")
target_compile_options(zig_launch PRIVATE /utf-8 /W4 /WX /permissive-)
add_executable(zig_targets plugins/zig/targets.cpp)
set_target_properties(zig_targets PROPERTIES OUTPUT_NAME "zig-targets")
target_compile_options(zig_targets PRIVATE /utf-8 /W4 /WX /permissive-)

# hlsl プラグイン: DXC で調べた誤りを診断として返す小さな言語サーバー。plugins/hlsl/bin/hlsl-check.exe として、dxc.exe の隣に同梱する
add_executable(hlsl_check plugins/hlsl/main.cpp)
set_target_properties(hlsl_check PROPERTIES OUTPUT_NAME "hlsl-check")
target_compile_options(hlsl_check PRIVATE /utf-8 /W4 /WX /permissive-)
target_link_libraries(hlsl_check PRIVATE rpc)

# glsl プラグイン: glslang で調べた誤りを診断として返す言語サーバー。plugins/glsl/bin/glsl-check.exe として、glslang.exe の隣に同梱する
if(EXISTS ${CMAKE_SOURCE_DIR}/plugins/glsl/main.cpp)
  add_executable(glsl_check plugins/glsl/main.cpp)
  set_target_properties(glsl_check PROPERTIES OUTPUT_NAME "glsl-check")
  target_include_directories(glsl_check PRIVATE sdk)
  target_compile_options(glsl_check PRIVATE /utf-8 /W4 /WX /permissive-)
endif()

# java プラグイン: JDK の起動役 java-launch.exe、対象を返す java-targets.exe、JDT.LS と java-debug をつなぐ java-bridge.exe。plugins/java/bin に同梱する
add_executable(java_launch plugins/runtime-launcher/java_launch.cpp plugins/runtime-launcher/launcher.cpp)
set_target_properties(java_launch PROPERTIES OUTPUT_NAME "java-launch")
add_executable(java_targets plugins/java/targets.cpp)
set_target_properties(java_targets PROPERTIES OUTPUT_NAME "java-targets")
add_executable(java_bridge plugins/java/bridge.cpp)
set_target_properties(java_bridge PROPERTIES OUTPUT_NAME "java-bridge")
target_link_libraries(java_bridge PRIVATE rpc ws2_32)
foreach(t java_launch java_targets java_bridge)
  target_compile_options(${t} PRIVATE /utf-8 /W4 /WX /permissive-)
endforeach()

# vtune プラグイン: ビルドした exe を Intel VTune Profiler で計測する。plugins/vtune/bin/presto-vtune.exe として同梱する
add_executable(presto_vtune WIN32 plugins/vtune/main.cpp)
set_target_properties(presto_vtune PROPERTIES OUTPUT_NAME "presto-vtune")
target_include_directories(presto_vtune PRIVATE sdk plugins/vtune)
target_include_directories(presto_vtune SYSTEM PRIVATE "${WEBVIEW2_INCLUDE}")
target_compile_options(presto_vtune PRIVATE /utf-8 /W4 /WX /permissive-)
target_link_libraries(presto_vtune PRIVATE "${WEBVIEW2_LIB}" user32 shell32 ole32 oleaut32 advapi32 version shlwapi)

# ターミナル部品だけを手で触るためのウィンドウ
if(EXISTS ${CMAKE_SOURCE_DIR}/tests/manual/terminal_window.cpp)
  add_executable(terminal_window WIN32 tests/manual/terminal_window.cpp)
  target_compile_options(terminal_window PRIVATE /utf-8 /W4 /WX /permissive-)
  target_link_libraries(terminal_window PRIVATE terminal)
endif()
