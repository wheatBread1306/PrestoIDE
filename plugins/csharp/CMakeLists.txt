# plugins/csharp/bin に同梱する .NET の起動役と、実行の対象を返す exe
add_executable(csharp_launch csharp_launch.cpp ${CMAKE_SOURCE_DIR}/sdk/launcher/launcher.cpp)
set_target_properties(csharp_launch PROPERTIES OUTPUT_NAME "csharp-launch")
target_include_directories(csharp_launch PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_compile_options(csharp_launch PRIVATE /utf-8 /W4 /WX /permissive-)

add_executable(csharp_targets targets.cpp)
set_target_properties(csharp_targets PROPERTIES OUTPUT_NAME "csharp-targets")
target_include_directories(csharp_targets PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_compile_options(csharp_targets PRIVATE /utf-8 /W4 /WX /permissive-)
