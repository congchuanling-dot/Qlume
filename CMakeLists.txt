cmake_minimum_required(VERSION 3.14)
project(qlume LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(qlume
    src/main.cpp
    src/config.cpp
)

target_include_directories(qlume PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(MSVC)
    # /utf-8：源码为 UTF-8 无 BOM，显式告知 MSVC，否则中文注释会触发 C4819 并导致解析错误
    target_compile_options(qlume PRIVATE /W4 /utf-8)
else()
    target_compile_options(qlume PRIVATE -Wall -Wextra -Wpedantic)
endif()
