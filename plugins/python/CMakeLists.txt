# plugins/python/bin/python-launch.exe として同梱する Python の起動役
add_executable(python_launch python_launch.cpp ${CMAKE_SOURCE_DIR}/sdk/launcher/launcher.cpp)
set_target_properties(python_launch PROPERTIES OUTPUT_NAME "python-launch")
target_include_directories(python_launch PRIVATE ${CMAKE_SOURCE_DIR}/sdk)
target_compile_options(python_launch PRIVATE /utf-8 /W4 /WX /permissive-)
