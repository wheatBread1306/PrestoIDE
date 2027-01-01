# plugins/web/bin/node-launch.exe として同梱する Node.js の起動役
add_executable(node_launch node_launch.cpp ${CMAKE_SOURCE_DIR}/sdk/launcher/launcher.cpp)
set_target_properties(node_launch PROPERTIES OUTPUT_NAME "node-launch")
target_include_directories(node_launch PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_compile_options(node_launch PRIVATE /utf-8 /W4 /WX /permissive-)
