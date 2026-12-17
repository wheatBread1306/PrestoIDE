cmake_minimum_required(VERSION 3.20)
project(dsp_biquad LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/presto_dsp.h")
  set(_default_sdk_dir "${CMAKE_CURRENT_SOURCE_DIR}")
else()
  set(_default_sdk_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../sdk")
endif()
set(PRESTO_SDK_DIR "${_default_sdk_dir}" CACHE PATH "presto_dsp.h が置いてあるフォルダー")

add_library(dsp_biquad SHARED biquad.cpp)
target_include_directories(dsp_biquad PRIVATE "${PRESTO_SDK_DIR}")
if(MSVC)
  target_compile_options(dsp_biquad PRIVATE /utf-8 /W4 /WX /permissive-)
endif()
