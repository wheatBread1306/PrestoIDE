# DXC で調べた誤りを診断として返す小さな言語サーバー。plugins/hlsl/bin に dxc.exe、dxcompiler.dll と並べて同梱する。
# dxcapi.h は Windows SDK のもの。dxcompiler.dll は実行時に読む
add_executable(hlsl_check main.cpp)
set_target_properties(hlsl_check PROPERTIES OUTPUT_NAME "hlsl-check")
target_include_directories(hlsl_check PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_compile_options(hlsl_check PRIVATE /utf-8 /W4 /WX /permissive-)
