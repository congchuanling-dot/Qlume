cmake_minimum_required(VERSION 3.14)
project(qlume LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 生成 compile_commands.json，供 clangd 等语言服务做符号跳转
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 网络使用 Windows 原生 WinHTTP（winhttp.lib），无需第三方网络库
add_executable(qlume
    src/main.cpp
    src/config.cpp
    src/persona.cpp
    src/core/onebot.cpp
    src/core/bot.cpp
    src/core/memory.cpp
    src/net/onebot_client.cpp
    src/net/ai.cpp
)

add_executable(test_onebot
    tests/test_onebot.cpp
    src/core/onebot.cpp
)

add_executable(test_bot
    tests/test_bot.cpp
    src/core/bot.cpp
    src/core/onebot.cpp
)

add_executable(test_memory
    tests/test_memory.cpp
    src/core/memory.cpp
    src/net/ai.cpp
)

foreach(target qlume test_onebot test_bot test_memory)
    target_include_directories(${target} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
endforeach()

target_link_libraries(qlume PRIVATE winhttp)
target_link_libraries(test_memory PRIVATE winhttp)

# 语言服务默认从源文件目录向上找 compile_commands.json，复制一份到项目根目录
add_custom_target(compile_commands ALL
    ${CMAKE_COMMAND} -E copy_if_different
    ${CMAKE_BINARY_DIR}/compile_commands.json
    ${CMAKE_SOURCE_DIR}/compile_commands.json
    VERBATIM
)

if(MSVC)
    # /utf-8：源码为 UTF-8 无 BOM，显式告知 MSVC，否则中文注释会触发 C4819 并导致解析错误
    foreach(target qlume test_onebot test_bot test_memory)
        target_compile_options(${target} PRIVATE /W4 /utf-8 /D_CRT_SECURE_NO_WARNINGS)
    endforeach()
else()
    foreach(target qlume test_onebot test_bot test_memory)
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endforeach()
endif()
