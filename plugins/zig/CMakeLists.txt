# plugins/zig/bin に同梱する Zig の起動役と、実行の対象を返す exe
add_executable(zig_launch zig_launch.cpp ${CMAKE_SOURCE_DIR}/sdk/launcher/launcher.cpp)
set_target_properties(zig_launch PROPERTIES OUTPUT_NAME "zig-launch")
target_include_directories(zig_launch PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_compile_options(zig_launch PRIVATE /utf-8 /W4 /WX /permissive-)

add_executable(zig_targets targets.cpp)
set_target_properties(zig_targets PROPERTIES OUTPUT_NAME "zig-targets")
target_include_directories(zig_targets PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_compile_options(zig_targets PRIVATE /utf-8 /W4 /WX /permissive-)
