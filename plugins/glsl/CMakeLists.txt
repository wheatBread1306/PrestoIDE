# glslang で調べた誤りを診断として返す言語サーバー。plugins/glsl/bin/glsl-check.exe として、glslang.exe の隣に同梱する
add_executable(glsl_check main.cpp)
set_target_properties(glsl_check PROPERTIES OUTPUT_NAME "glsl-check")
target_include_directories(glsl_check PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_compile_options(glsl_check PRIVATE /utf-8 /W4 /WX /permissive-)
