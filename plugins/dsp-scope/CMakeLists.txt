# VST3 SDK (MIT。third_party/vst3sdk)。vst3sdk_plugin はテスト用の VST3 を作る側 (ルートの CMakeLists.txt)。警告はこのソースだけ /W4 /WX を外す (自作部分は /W4 /WX のまま)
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
  set_target_properties(${l} PROPERTIES COMPILE_OPTIONS "")  # third_party なので、本体の備えのオプションは付けない
  target_include_directories(${l} PUBLIC ${VST3})
  target_compile_definitions(${l} PUBLIC ${VST3_DEFS})
  target_compile_options(${l} PRIVATE /utf-8 /w)
endforeach()
# 自作のコードからは、SDK のヘッダーの警告を出さない
target_compile_options(vst3sdk_base INTERFACE /external:I${VST3} /external:W0)

# DSP スコープ プラグイン
add_executable(dsp_scope WIN32 main.cpp)
target_include_directories(dsp_scope PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_compile_options(dsp_scope PRIVATE /utf-8 /W4 /WX /permissive-)
target_link_libraries(dsp_scope PRIVATE d2d1 dwrite user32 gdi32 ole32 shell32 vst3sdk_host)
