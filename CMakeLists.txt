cmake_minimum_required(VERSION 3.14)
if(POLICY CMP0092)
    cmake_policy(SET CMP0092 NEW)
endif()
project(qlume LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 生成 compile_commands.json，供 clangd 等语言服务做符号跳转
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# SQLite amalgamation（third_party/sqlite/sqlite3.c），编译为静态库避免重复编译
add_library(qlume_sqlite STATIC third_party/sqlite/sqlite3.c)
target_include_directories(qlume_sqlite PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/sqlite)
target_compile_definitions(qlume_sqlite PRIVATE
    SQLITE_THREADSAFE=1
    SQLITE_OMIT_LOAD_EXTENSION
    SQLITE_ENABLE_FTS5
)
if(MSVC)
    # 第三方 C 源码关闭警告，业务代码的 /W4 不受影响
    target_compile_options(qlume_sqlite PRIVATE /w)
else()
    target_compile_options(qlume_sqlite PRIVATE -w)
endif()

# 通用工具包：字符串/编码、JSON、时间、文件、HTTP/URL、文本校验
add_library(qlume_util STATIC
    src/util/string_utils.cpp
    src/util/json_utils.cpp
    src/util/time_utils.cpp
    src/util/file_utils.cpp
    src/util/http_utils.cpp
    src/util/process_utils.cpp
    src/util/validation_utils.cpp
    src/core/policy.cpp
    src/core/backfill.cpp
    src/core/loop_guard.cpp
    src/core/media.cpp
    src/core/extractor.cpp
)
target_include_directories(qlume_util PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(qlume_util PUBLIC winhttp)

# Agent 工具包：具体工具实现与统一注册入口（依赖 core 领域模型与 util）
add_library(qlume_tools STATIC
    src/tools/builtin_tools.cpp
    src/tools/fetch_url_tool.cpp
    src/tools/web_search_tool.cpp
    src/tools/search_sources.cpp
    src/tools/search_planner.cpp
    src/tools/biliscope_tool.cpp
    src/tools/repo_tool.cpp
    src/tools/group_history_tool.cpp
)
target_include_directories(qlume_tools PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(qlume_tools PUBLIC qlume_util qlume_sqlite ws2_32)

# 网络使用 Windows 原生 WinHTTP（winhttp.lib），无需第三方网络库
add_executable(qlume
    src/main.cpp
    src/conversation.cpp
    src/config.cpp
    src/persona.cpp
    src/core/onebot.cpp
    src/core/bot.cpp
    src/core/agent.cpp
    src/core/group_store.cpp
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

add_executable(test_group_store
    tests/test_group_store.cpp
    src/core/group_store.cpp
    src/core/onebot.cpp
)

add_executable(test_util
    tests/test_util.cpp
)

add_executable(test_agent
    tests/test_agent.cpp
    src/core/agent.cpp
)

add_executable(test_tools
    tests/test_tools.cpp
    src/core/agent.cpp
    src/core/onebot.cpp
    src/core/group_store.cpp
    src/config.cpp
)

foreach(target qlume test_onebot test_bot test_memory test_group_store test_util test_agent test_tools)
    target_include_directories(${target} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
endforeach()

target_link_libraries(qlume PRIVATE qlume_tools winhttp ws2_32 qlume_sqlite qlume_util)
target_link_libraries(test_onebot PRIVATE qlume_util)
target_link_libraries(test_bot PRIVATE qlume_util)
target_link_libraries(test_memory PRIVATE winhttp qlume_sqlite qlume_util)
target_link_libraries(test_group_store PRIVATE qlume_sqlite qlume_util)
target_link_libraries(test_util PRIVATE qlume_util winhttp)
target_link_libraries(test_agent PRIVATE qlume_util)
target_link_libraries(test_tools PRIVATE qlume_tools)

# 语言服务默认从源文件目录向上找 compile_commands.json，复制一份到项目根目录
add_custom_target(compile_commands ALL
    ${CMAKE_COMMAND} -E copy_if_different
    ${CMAKE_BINARY_DIR}/compile_commands.json
    ${CMAKE_SOURCE_DIR}/compile_commands.json
    VERBATIM
)

if(MSVC)
    # 已配置过的构建目录可能仍缓存旧版 CMake 加入的默认警告级别。
    string(REGEX REPLACE "/W3( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    # /utf-8：源码为 UTF-8 无 BOM，显式告知 MSVC，否则中文注释会触发 C4819 并导致解析错误
    foreach(target qlume qlume_util qlume_tools test_onebot test_bot test_memory test_group_store test_util test_agent test_tools)
        target_compile_options(${target} PRIVATE /W4 /utf-8 /D_CRT_SECURE_NO_WARNINGS)
    endforeach()
else()
    foreach(target qlume qlume_util qlume_tools test_onebot test_bot test_memory test_group_store test_util test_agent test_tools)
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endforeach()
endif()

enable_testing()
foreach(test_name onebot bot memory group_store util agent tools)
    add_test(NAME ${test_name} COMMAND test_${test_name})
    set_tests_properties(${test_name} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
endforeach()
