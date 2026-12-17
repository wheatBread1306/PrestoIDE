cmake_minimum_required(VERSION 3.25)
project(plugin-hello LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(plugin-hello WIN32 main.cpp)
target_include_directories(plugin-hello PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../sdk")
target_compile_definitions(plugin-hello PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(plugin-hello PRIVATE /utf-8 /W4 /WX /permissive-)
target_link_libraries(plugin-hello PRIVATE user32 gdi32)
set_target_properties(plugin-hello PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_CURRENT_SOURCE_DIR}/bin"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_SOURCE_DIR}/bin"
  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_CURRENT_SOURCE_DIR}/bin"
)
