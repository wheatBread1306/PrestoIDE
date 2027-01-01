# plugins/java/bin に同梱する JDK の起動役、実行の対象を返す exe、JDT.LS と java-debug をつなぐ橋渡し
add_executable(java_launch java_launch.cpp ${CMAKE_SOURCE_DIR}/sdk/launcher/launcher.cpp)
set_target_properties(java_launch PROPERTIES OUTPUT_NAME "java-launch")
target_include_directories(java_launch PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_compile_options(java_launch PRIVATE /utf-8 /W4 /WX /permissive-)

add_executable(java_targets targets.cpp)
set_target_properties(java_targets PROPERTIES OUTPUT_NAME "java-targets")
target_include_directories(java_targets PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_compile_options(java_targets PRIVATE /utf-8 /W4 /WX /permissive-)

add_executable(java_bridge bridge.cpp)
set_target_properties(java_bridge PROPERTIES OUTPUT_NAME "java-bridge")
target_include_directories(java_bridge PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_compile_options(java_bridge PRIVATE /utf-8 /W4 /WX /permissive-)
target_link_libraries(java_bridge PRIVATE ws2_32 shell32 ole32)
