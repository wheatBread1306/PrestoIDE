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

# ---- 攻撃への備え。ここより後の自作の exe と DLL、ライブラリすべてに効く (上の同梱ライブラリには効かない) ----
# Control Flow Guard、CET のシャドウ スタック、アドレスの無作為化 (64 ビット全体)
add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/guard:cf>)
add_link_options(/guard:cf /CETCOMPAT /DYNAMICBASE /HIGHENTROPYVA)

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
# GUI の確認が使うテスト用の窓口 (src/app/test_server.cpp)。配る exe は OFF で作る (scripts/package.ps1)
option(PRESTO_TEST_HOOKS "Build the WM_COPYDATA test channel used by tests/gui" ON)
if(PRESTO_TEST_HOOKS)
  target_compile_definitions(PrestoIDE PRIVATE PRESTO_TEST_HOOKS)
endif()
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

# ---- プラグイン。plugins/<名前>/CMakeLists.txt があれば足す。どのフォルダーを消しても、残りはビルドできる ----
# プラグインは自分のフォルダーと sdk/ だけを使う。exe はビルド先の直下に出す (package.ps1 とテストがそこを見る)
# (ビルド先の plugins/ は package.ps1 が同梱の形に作り直すので、CMake の作業用は別の名前にする)
file(GLOB PLUGIN_LISTS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/plugins/*/CMakeLists.txt)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
foreach(list ${PLUGIN_LISTS})
  get_filename_component(dir ${list} DIRECTORY)
  get_filename_component(name ${dir} NAME)
  add_subdirectory(${dir} ${CMAKE_BINARY_DIR}/_plugins/${name})
endforeach()
unset(CMAKE_RUNTIME_OUTPUT_DIRECTORY)

# ---- テスト。tests/<名前>_test.cpp が 1 つの exe になる ----
enable_testing()
file(GLOB TEST_SRC CONFIGURE_DEPENDS tests/*_test.cpp)
foreach(src ${TEST_SRC})
  get_filename_component(t ${src} NAME_WE)
  # プラグインのテストは、そのフォルダーがなければ作らない
  set(needs "")
  if(t MATCHES "^(.+)_plugin_test$")
    set(needs ${CMAKE_MATCH_1})
  endif()
  if(t STREQUAL "kotlin_plugin_test")  # Kotlin のビルドは java プラグインの対象を使う
    list(APPEND needs java)
  elseif(t STREQUAL "dsp_measure_test")
    set(needs dsp-scope)
  endif()
  set(skip FALSE)
  foreach(plugin ${needs})
    if(NOT EXISTS ${CMAKE_SOURCE_DIR}/plugins/${plugin}/plugin.json)
      set(skip TRUE)
    endif()
  endforeach()
  if(skip)
    continue()
  endif()
  add_executable(${t} ${src})
  target_include_directories(${t} PRIVATE third_party/doctest/doctest)
  target_compile_options(${t} PRIVATE /utf-8 /W4 /permissive-)
  target_include_directories(${t} PRIVATE sdk)  # プラグインの純粋な部分も試す
  target_compile_definitions(${t} PRIVATE TEST_DATA_DIR="${CMAKE_SOURCE_DIR}/tests/data")
  target_link_libraries(${t} PRIVATE asm lsp dap terminal mcp md4c)
  add_test(NAME ${t} COMMAND ${t})
  if(t STREQUAL "ui_widgets_test")  # 描画の時間を測るので、ほかと並べて動かさない
    set_tests_properties(${t} PROPERTIES RUN_SERIAL TRUE)
  endif()
  if(t STREQUAL "preview_js_test")  # プレビューのページの JavaScript は、WebView2 で走らせる
    target_include_directories(${t} PRIVATE src)
    target_include_directories(${t} SYSTEM PRIVATE "${WEBVIEW2_INCLUDE}")
    target_link_libraries(${t} PRIVATE "${WEBVIEW2_LIB}" ole32 oleaut32 user32 shlwapi version advapi32)
    set_tests_properties(${t} PROPERTIES SKIP_RETURN_CODE 77)
  endif()
  if(t STREQUAL "vtune_plugin_test")
    target_include_directories(${t} PRIVATE plugins/vtune)
  endif()
  if(t STREQUAL "hlsl_plugin_test" AND TARGET hlsl_check)  # 子 (--compile) を実物の DXC で試す
    add_dependencies(${t} hlsl_check)
    target_compile_definitions(${t} PRIVATE "HLSL_CHECK_EXE=\"$<TARGET_FILE:hlsl_check>\"" "TOOLS_DIR=\"${CMAKE_SOURCE_DIR}/tools\"")
  endif()
  if(t STREQUAL "ui_diff_view_test")
    target_link_libraries(${t} PRIVATE scintilla lexilla)
  endif()
  if(t STREQUAL "dsp_measure_test")
    target_include_directories(${t} PRIVATE plugins/dsp-scope)
    # 読み込みテスト用の DLL (ABI 1、ABI 2 のステレオとモノラル、見本)
    foreach(fx abi1_fixture abi2_stereo_fixture abi2_mono_fixture abi2_comp_fixture abi2_broken_fixture abi2_hostile_fixture)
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
      "FIXTURE_ABI2_HOSTILE_DLL=\"$<TARGET_FILE:dsp_abi2_hostile_fixture>\""
      "FIXTURE_VST3_GAIN=\"$<TARGET_FILE:vst3_gain_fixture>\""
      "SAMPLE_BIQUAD_DLL=\"$<TARGET_FILE:dsp_sample_biquad>\"")
  endif()
endforeach()

# テスト用の VST3 プラグイン (dsp-scope の下の VST3 SDK を使う)
if(TARGET vst3sdk_plugin)
  set(VST3 ${CMAKE_SOURCE_DIR}/third_party/vst3sdk)
  add_library(vst3_gain_fixture MODULE tests/dsp_fixtures/vst3_gain/gain_plugin.cpp ${VST3}/public.sdk/source/main/dllmain.cpp)
  set_target_properties(vst3_gain_fixture PROPERTIES PREFIX "" SUFFIX ".vst3" OUTPUT_NAME "gain_fixture")
  target_link_libraries(vst3_gain_fixture PRIVATE vst3sdk_plugin user32 gdi32)
  target_compile_options(vst3_gain_fixture PRIVATE /utf-8 /W4 /WX /permissive- /wd4100)
  set_source_files_properties(${VST3}/public.sdk/source/main/dllmain.cpp PROPERTIES COMPILE_OPTIONS "/w")
endif()

# 見本プラグイン (テスト用)
if(EXISTS ${CMAKE_SOURCE_DIR}/samples/plugin-hello/main.cpp)
  add_executable(plugin_hello WIN32 samples/plugin-hello/main.cpp)
  target_include_directories(plugin_hello PRIVATE sdk)
  target_compile_options(plugin_hello PRIVATE /utf-8 /W4 /WX /permissive-)
  target_link_libraries(plugin_hello PRIVATE user32 gdi32)
endif()

# ターミナル部品だけを手で触るためのウィンドウ
if(EXISTS ${CMAKE_SOURCE_DIR}/tests/manual/terminal_window.cpp)
  add_executable(terminal_window WIN32 tests/manual/terminal_window.cpp)
  target_compile_options(terminal_window PRIVATE /utf-8 /W4 /WX /permissive-)
  target_link_libraries(terminal_window PRIVATE terminal)
endif()
