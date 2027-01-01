# ビルドした exe を Intel VTune Profiler で計測する。plugins/vtune/bin/presto-vtune.exe として同梱する
set(WEBVIEW2 ${CMAKE_SOURCE_DIR}/tools/webview2/build/native)
add_executable(presto_vtune WIN32 main.cpp)
set_target_properties(presto_vtune PROPERTIES OUTPUT_NAME "presto-vtune")
target_include_directories(presto_vtune PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_include_directories(presto_vtune SYSTEM PRIVATE ${WEBVIEW2}/include)
target_compile_options(presto_vtune PRIVATE /utf-8 /W4 /WX /permissive-)
target_link_libraries(presto_vtune PRIVATE ${WEBVIEW2}/x64/WebView2LoaderStatic.lib user32 shell32 ole32 oleaut32 advapi32 version shlwapi)
