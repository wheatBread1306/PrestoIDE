# plugins/go/bin に同梱する Go の起動役と、実行の対象を返す exe
add_executable(go_launch go_launch.cpp ${CMAKE_SOURCE_DIR}/sdk/launcher/launcher.cpp)
set_target_properties(go_launch PROPERTIES OUTPUT_NAME "go-launch")
target_include_directories(go_launch PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_compile_options(go_launch PRIVATE /utf-8 /W4 /WX /permissive-)

add_executable(go_targets targets.cpp)
set_target_properties(go_targets PROPERTIES OUTPUT_NAME "go-targets")
target_include_directories(go_targets PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_compile_options(go_targets PRIVATE /utf-8 /W4 /WX /permissive-)
