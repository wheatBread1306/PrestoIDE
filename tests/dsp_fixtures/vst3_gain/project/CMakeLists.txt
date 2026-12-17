# 画面テスト (tests/gui/check_u36.py) 用のプロジェクト。VST3 のテスト用プラグインを、SDK の CMake を使わずに .vst3 の DLL として作る。
# gain_plugin.cpp と vst3sdk/ (third_party/vst3sdk の写し) は、テストが同じフォルダーへ写す
cmake_minimum_required(VERSION 3.20)
project(vst3_gain LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(V ${CMAKE_CURRENT_SOURCE_DIR}/vst3sdk)
add_library(gain MODULE
  gain_plugin.cpp
  ${V}/pluginterfaces/base/conststringtable.cpp ${V}/pluginterfaces/base/coreiids.cpp
  ${V}/pluginterfaces/base/funknown.cpp ${V}/pluginterfaces/base/ustring.cpp
  ${V}/base/source/baseiids.cpp ${V}/base/source/fbuffer.cpp ${V}/base/source/fdebug.cpp
  ${V}/base/source/fobject.cpp ${V}/base/source/fstreamer.cpp ${V}/base/source/fstring.cpp
  ${V}/base/source/updatehandler.cpp ${V}/base/thread/source/fcondition.cpp ${V}/base/thread/source/flock.cpp
  ${V}/public.sdk/source/vst/vstinitiids.cpp ${V}/public.sdk/source/common/commoniids.cpp
  ${V}/public.sdk/source/vst/vstaudioeffect.cpp ${V}/public.sdk/source/vst/vstbus.cpp
  ${V}/public.sdk/source/vst/vstcomponent.cpp ${V}/public.sdk/source/vst/vstcomponentbase.cpp
  ${V}/public.sdk/source/vst/vsteditcontroller.cpp ${V}/public.sdk/source/vst/vstparameters.cpp
  ${V}/public.sdk/source/common/pluginview.cpp ${V}/public.sdk/source/main/pluginfactory.cpp
  ${V}/public.sdk/source/main/dllmain.cpp)
set_target_properties(gain PROPERTIES PREFIX "" SUFFIX ".vst3")
target_include_directories(gain PRIVATE ${V})
target_compile_definitions(gain PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN "$<IF:$<CONFIG:Debug>,DEVELOPMENT=1,RELEASE=1>")
target_link_libraries(gain PRIVATE user32 gdi32)
if(MSVC)
  target_compile_options(gain PRIVATE /utf-8 /permissive-)
endif()
