# Qlume — QQ + AI 聊天机器人

> 一个连接 SnowLuma（QQ 的 OneBot v11 网关）与大模型（DeepSeek 等 OpenAI 兼容接口）的
> 聊天机器人。**核心目标不是“做一个机器人”，而是借这个真实项目把现代 C++ 练扎实**：
> 边开发、边学 C++，每一阶段都标清楚「要学什么、怎么写、如何验证」。

---

## 0. 项目定位

| 维度 | 说明 |
|---|---|
| 业务目标 | 让 QQ 号能自动回复消息，背后接大模型，支持私聊 / 群聊 @ 触发、多轮对话、历史记忆 |
| 学习目标 | 掌握 C++17 的工程化开发：CMake、RAII、const 正确性、智能指针、多线程、网络编程、测试与调试 |
| 技术栈 | C++17 + CMake + nlohmann/json + Windows 原生 WinHTTP（免第三方网络库） |
| 运行环境 | Windows 10/11，VS 2022 Community（MSVC）或 MinGW g++ 10.3 |
| 数据流 | QQ 客户端 → SnowLuma(OneBot v11 WS :3001) → Qlume → OpenAI 兼容 API |

**你不需要碰 QQ 协议本身**。SnowLuma 已经帮我们把它转换成了标准的 OneBot v11 WebSocket
接口，Qlume 只做三件事：**收消息、想回复、发消息**。

---

## 1. 技术栈与选型理由

| 能力 | 选型 | 为什么 |
|---|---|---|
| 语言标准 | C++17 | 稳定、MSVC/MinGW 都支持好；够用，不追新语法 |
| 构建系统 | CMake（3.14+） | 现代 C++ 事实标准，target 化写法，便于扩展 |
| 网络 | Windows 原生 WinHTTP | WS 客户端 + 大模型 HTTPS 调用，免 vcpkg，内置自动重连/心跳 |
| JSON | nlohmann/json（单头文件） | 已在本机 `third_party` 中，语法简洁，学习成本低 |
| 配置 | JSON（复用 nlohmann） | MVP 少引一个 TOML 库；后续需要再换 toml++ |
| 测试 | `assert` 轻量测试 | 学习项目优先轻量，不引入重框架 |
---

## 2. 开发前准备

### 2.1 确认本机环境

在 PowerShell 里逐条检查（本机已确认可用）：

```powershell
# 编译器
g++ --version          # 应显示 g++ (Rev5...) 10.3.0
# VS 2022 自带工具链（vcpkg/cmake/ninja 在 VS 目录内，不在 PATH）
Test-Path "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\vcpkg\vcpkg.exe"   # True
Test-Path "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"  # True
```
### 2.2 把工具加进 PATH（每次新开 PowerShell 需执行）

把 VS 自带工具暴露出来，后续命令才找得到。可以存成一个脚本 `scripts/env.ps1`：

```powershell
$vs = "C:\Program Files\Microsoft Visual Studio\2022\Community"
$env:Path = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;" +
            "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;" +
            "$vs\VC\vcpkg;" +
            "$vs\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64;" +
            $env:Path
```

> 【代码实现】核心知识点：环境变量 PATH 配置、VS 工具链位置

### 2.3 前置知识自查（不熟就补）

开始前你至少应知道：`int`/`double`/`char`、`if`/`for`/`while`、函数、`struct`、
`std::vector`、`std::string`、指针与引用、`new`/`delete`（后面会教你用智能指针替代）。
如果这些还不熟，先把 [learncpp.com](https://www.learncpp.com/) 前 12 章过一遍。

---

## 3. 学习路线总览

共 8 个阶段，从「零网络依赖的纯 C++」逐步进化到「完整可上线机器人」。**每阶段都能编译、
能运行、能测试**，不要跳阶段。

| 阶段 | 主题 | 产出 | 核心 C++ 知识点 |
|---|---|---|---|
| 0 | 工具链跑通 | 一个 `main.cpp` 编译运行 | 编译、链接、编译选项 |
| 1 | 项目骨架 + 配置加载 | CMake 工程 + `--check` 校验配置 | CMake、类、RAII、const、头文件 |
| 2 | OneBot 数据模型 + 消息解析 | 可单测的纯函数解析器 | `enum class`、`std::optional`、`string_view`、结构体 |
| 3 | WebSocket 客户端 | 连接 SnowLuma、收发消息 | 回调、生命周期、智能指针、线程 |
| 4 | AI 客户端 | 调大模型 API | HTTP、错误处理、超时 |
| 5 | 消息路由 + 防抖合并 | 触发判定、多轮对话串行 | 多线程、锁、条件变量、定时器 |
| 6 | 会话历史持久化 | 重启后记忆不丢 | 文件 IO、序列化、原子写 |
| 7 | 稳定性 | 自动重连、心跳、优雅退出 | 异常安全、信号/看门狗、RAII 收尾 |
| 8 | 进阶（可选） | 流式输出、多模态、SQLite | 按需深入 |

---

## 4. 架构设计

### 4.1 数据流

```text
QQ 客户端
   │ Hook
   ▼
SnowLuma  (OneBot v11 WS 服务端, ws://127.0.0.1:3001/)
   │ 事件(JSON)  /  动作(JSON + echo)
   ▼
┌────────────────────── Qlume.exe ──────────────────────┐
│  OneBotClient    WS 线程：收事件、发动作、心跳看门狗、自动重连   │
│        │                                               │
│  BotEngine       路由：白名单 / @触发 / 防循环 / 防抖合并       │
│        │                                               │
│  等待调度器       会话级防抖定时器(静默 2s 或累计 7s 到期)       │
│        │                                               │
│  Worker 池(2~4)  每会话串行队列，执行网络调用                    │
│        ├─ AiClient    libcurl → OpenAI 兼容 API(超时/重试)    │
│        ├─ Store       历史读写 + 滑动窗口裁剪                 │
│        └─ ReplySplitter 长文分片 → 调 OneBotClient 发送        │
└────────────────────────────────────────────────────────┘
```

### 4.2 线程模型

| 线程 | 职责 | 注意 |
|---|---|---|
| WS 回调线程 | 收事件、解析、触发判定、写防抖缓冲 | **绝不阻塞**（不做网络调用） |
| 调度线程 | 用最小堆 + `condition_variable::wait_until` 管理各会话防抖到期 | 到期投递给 Worker |
| Worker 池 | 执行 libcurl 阻塞调用；同一会话同时只跑一轮 AI | 后续消息进该会话队列 |
| 发送 | 任意线程调 IXWebSocket 的线程安全 `send()` | 用 `echo` 关联响应 |

### 4.3 模块划分（精简，不拆碎文件）

```text
Qlume/
├─ CMakeLists.txt            # 构建定义（MSVC + Ninja）
├─ CMakePresets.json         # windows-x64（Ninja）
├─ .gitignore                # build/ config/config.json data/ *.log *.exe *.obj
├─ config/
│  ├─ config.example.json    # 配置模板（不含真实密钥）
│  ├─ persona.md             # 机器人 system prompt（可热加载）
│  └─ config.json            # 本地配置（含密钥，不入库）
├─ third_party/              # nlohmann/json.hpp
├─ include/qlume/
│  ├─ config.hpp             # 配置结构 + 校验声明
│  ├─ core/
│  │  ├─ onebot.hpp          # 消息模型（含消息段）+ 解析声明
│  │  ├─ bot.hpp             # 触发/防抖/Worker 池/分片
│  │  └─ memory.hpp          # 短期滑窗 + 长期结构化记忆
│  └─ net/
│     ├─ ai.hpp              # OpenAI 兼容客户端
│     ├─ onebot_client.hpp   # WS 客户端（WinHTTP）
│     └─ winhttp_util.hpp    # WinHTTP RAII 句柄 + UTF-8 转换
├─ src/
│  ├─ main.cpp               # 入口、--check、记忆/分片编排、优雅退出
│  ├─ config.cpp
│  ├─ core/{onebot,bot,memory}.cpp
│  └─ net/{ai,onebot_client}.cpp
└─ tests/                    # test_onebot / test_bot / test_memory，用 assert
```

> 原则：**一个头文件配一个实现文件，文件名一致**。头文件在 `include/qlume` 下，实现按 core/net 分目录，避免碎文件。

---

## 5. 分阶段教程

> 每个阶段统一结构：**目标 → 知识点 → 动手步骤 → 示例 → 验收标准 → 易错点**。
> 示例代码都标注了它锻炼的核心知识点（只列名称，不展开）。

---

### 阶段 0 · 工具链跑通

**目标**：确认编译、链接、运行这一条链路是通的。

**动手步骤**：

1. 新建 `src/main.cpp`：

```cpp
#include <iostream>
#include <string>

int main() {
    std::cout << "Qlume booting...\n";
    std::string name;
    std::cout << "input: ";
    std::cin >> name;
    std::cout << "hello, " << name << '\n';
    return 0;
}
```

> 【代码实现】核心知识点：程序入口 `main`、标准输入输出流、`std::string`

2. 用 MinGW 快速编译运行（免配置，仅此阶段用）：

```powershell
g++ -std=c++17 -Wall -Wextra -Wpedantic -O2 src\main.cpp -o qlume.exe
.\qlume.exe
```

3. 用 MSVC 正式编译（进入 Qlume 目录，先 `scripts\env.ps1` 注入 PATH）：

```powershell
cl /EHsc /std:c++17 /W4 src\main.cpp /Fe:qlume.exe
.\qlume.exe
```

**验收标准**：两个编译器都能编出可运行的 `qlume.exe`，输入名字后正确回显。

**易错点**：
- 源码必须 UTF-8 无 BOM 保存；MSVC 默认按代码页 936（GBK）读源码，遇到 UTF-8 中文注释会
  报 `C4819` 并可能**把后面的代码当成注释吞掉、导致编译失败**。解决办法是给 MSVC 加 `/utf-8`
  编译选项（见阶段 1 的 CMakeLists.txt），或命令行加 `/utf-8`。
- `-Wall -Wextra -Wpedantic`（g++）与 `/W4`（MSVC）是警告开关，**出现任何警告都要修**，不要用 `-w` 压掉。

> 【代码实现】核心知识点：编译警告选项、两种编译器对照
> 【服务部署】核心知识点：本机编译运行、`.exe` 产物

---

### 阶段 1 · 项目骨架 + 配置加载

**目标**：把单文件升级成 CMake 工程，能加载 JSON 配置并校验，跑 `--check`。

**知识点**：CMake target 写法、`namespace`、类封装、RAII、const 正确性、头文件自包含。

**动手步骤**：

1. 复制 JSON 头文件到项目内（保持 Qlume 独立）：

```powershell
mkdir third_party
Copy-Item "g:\beliveOnly\qqBot\third_party\nlohmann\json.hpp" "third_party\nlohmann\json.hpp"
```

2. 写 `CMakeLists.txt`：

```cmake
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
    target_compile_options(qlume PRIVATE /W4 /utf-8)   # /utf-8 必须加：源码含中文注释
else()
    target_compile_options(qlume PRIVATE -Wall -Wextra -Wpedantic)
endif()
```

> 【代码实现】核心知识点：CMake target 化、`target_include_directories`、编译选项按编译器区分

3. 写 `config/config.example.json`（模板，不含真实密钥）：

```json
{
  "onebot": {
    "ws_url": "ws://127.0.0.1:3001/",
    "access_token": "请填入 SnowLuma 的 ws accessToken"
  },
  "ai": {
    "api_base": "https://api.deepseek.com/v1",
    "api_key_env": "DEEPSEEK_API_KEY",
    "model": "deepseek-chat"
  },
  "owner_qq": 0,
  "debounce_ms": 2000,
  "debounce_max_ms": 7000,
  "split_chars": 1800
}
```

4. 写 `src/config.hpp`：

```cpp
#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace qlume {

struct OnebotConfig {
    std::string ws_url;
    std::string access_token;
};

struct AiConfig {
    std::string api_base;
    std::string api_key_env;
    std::string model;
};

// 全部成员默认构造即“空”，加载失败时用 std::optional 表达“无配置”
struct AppConfig {
    OnebotConfig onebot;
    AiConfig ai;
    std::int64_t owner_qq = 0;
    int debounce_ms = 2000;
    int debounce_max_ms = 7000;
    int split_chars = 1800;
};

// 从 JSON 文件加载配置；文件不存在/字段缺失/类型错误时返回 nullopt
std::optional<AppConfig> load_config(const std::string& path);

// 校验必填项，返回错误描述；合法时返回空字符串
std::string validate_config(const AppConfig& cfg);

}  // namespace qlume
```

> 【代码实现】核心知识点：`#pragma once`、`namespace`、`struct` 聚合、`std::optional`、`const&` 参数、`cstdint` 定宽整数

5. 写 `src/config.cpp`（示例，注意 RAII 与 const）：

```cpp
#include "config.hpp"

#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

namespace qlume {

namespace {

// 读整个文件；失败返回 nullopt（文件不存在/读不了）
std::optional<std::string> read_file(const std::string& path) {
    std::ifstream in(path);
    if (!in.is_open()) {
        return std::nullopt;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

}  // namespace

std::optional<AppConfig> load_config(const std::string& path) {
    const auto text = read_file(path);
    if (!text) {
        return std::nullopt;
    }
    try {
        const auto j = nlohmann::json::parse(*text);
        AppConfig cfg;
        cfg.onebot.ws_url = j.at("onebot").at("ws_url").get<std::string>();
        cfg.onebot.access_token = j.at("onebot").at("access_token").get<std::string>();
        cfg.ai.api_base = j.at("ai").at("api_base").get<std::string>();
        cfg.ai.api_key_env = j.at("ai").at("api_key_env").get<std::string>();
        cfg.ai.model = j.at("ai").at("model").get<std::string>();
        cfg.owner_qq = j.value("owner_qq", std::int64_t{0});
        cfg.debounce_ms = j.value("debounce_ms", 2000);
        cfg.debounce_max_ms = j.value("debounce_max_ms", 7000);
        cfg.split_chars = j.value("split_chars", 1800);
        return cfg;
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

std::string validate_config(const AppConfig& cfg) {
    if (cfg.onebot.ws_url.empty()) return "onebot.ws_url 不能为空";
    if (cfg.onebot.access_token.empty()) return "onebot.access_token 不能为空";
    if (cfg.ai.api_base.empty()) return "ai.api_base 不能为空";
    if (cfg.ai.model.empty()) return "ai.model 不能为空";
    return "";
}

}  // namespace qlume
```

> 【代码实现】核心知识点：匿名命名空间（内部链接）、`std::ifstream` RAII、`try/catch`、`json.at()` vs `json.value()`、`std::nullopt`

6. 写 `src/main.cpp` 支持 `--check`：

```cpp
#include <iostream>

#include "config.hpp"

int main(int argc, char* argv[]) {
    const bool check_only = argc > 1 && std::string{argv[1]} == "--check";

    const auto cfg = qlume::load_config("config/config.json");
    if (!cfg) {
        std::cerr << "无法加载配置 config/config.json（先复制 example 并填写）\n";
        return 1;
    }
    const auto err = qlume::validate_config(*cfg);
    if (!err.empty()) {
        std::cerr << "配置错误: " << err << '\n';
        return 1;
    }

    if (check_only) {
        std::cout << "config check OK\n";
        return 0;
    }

    std::cout << "Qlume 配置加载成功，模型=" << cfg->ai.model << '\n';
    return 0;
}
```

> 【代码实现】核心知识点：`argc/argv`、`std::optional` 解引用 `*cfg`、早期返回（early return）

7. 准备本地配置并编译：

```powershell
Copy-Item config\config.example.json config\config.json   # 填入真实值
# 构建（用 MSVC + Ninja，见阶段 3 的 preset；此阶段可先用 g++ 验证）
g++ -std=c++17 -Wall -Wextra -Wpedantic -O2 -Isrc -Ithird_party src\main.cpp src\config.cpp -o qlume.exe
.\qlume.exe --check
```

**验收标准**：`--check` 输出 `config check OK`；把 `ws_url` 删掉后应输出「配置错误: onebot.ws_url 不能为空」。

**易错点**：
- 头文件里**不要写 `using namespace std;`**，实现文件里也尽量用 `std::` 前缀。
- `json.at(key)` 在 key 不存在时抛异常（适合必填字段）；`json.value(key, 默认)` 不抛（适合可选字段）。
- 成员变量还没到要用 `_` 后缀的阶段（见阶段 5 类内部），普通聚合结构体成员不加后缀。

---

### 阶段 2 · OneBot 数据模型 + 消息解析

**目标**：把 OneBot v11 的 JSON 事件解析成 C++ 结构体，用纯函数 + `assert` 测试，**不依赖网络**。

**知识点**：`enum class`、`std::optional`、`std::string_view`、纯函数、边界测试。

**背景**：SnowLuma 的 `messageFormat` 是 `array`，一条消息的 `message` 是「段数组」，例如：

```json
{
  "post_type": "message",
  "message_type": "group",
  "group_id": 123456,
  "user_id": 987654,
  "self_id": 3414206421,
  "message": [
    { "type": "at", "data": { "qq": "3414206421" } },
    { "type": "text", "data": { "text": " 你好" } }
  ]
}
```

**动手步骤**：

1. 写 `src/onebot.hpp`（数据模型与解析声明）：

```cpp
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace qlume {

enum class MessageType { kPrivate, kGroup, kUnknown };

// 一条收到的消息的“内部表示”（已和 OneBot 原始 JSON 解耦）
struct IncomingMessage {
    MessageType type = MessageType::kUnknown;
    std::int64_t peer_id = 0;      // 私聊=对方 QQ，群聊=群号
    std::int64_t sender_id = 0;    // 发送者 QQ
    std::int64_t self_id = 0;      // 机器人自己的 QQ
    std::string text;              // 拼接后的纯文本
    bool mentioned = false;        // 是否 @ 了机器人
    bool reply_to_bot = false;     // 是否回复了机器人的消息
};

// 从 OneBot v11 的 message 事件 JSON 解析；不是 message 事件返回 nullopt
std::optional<IncomingMessage> parse_message_event(std::string_view json_text);

}  // namespace qlume
```

> 【代码实现】核心知识点：`enum class`、`std::string_view`（只读不拷贝）、`std::optional` 表达“可能无值”

2. 写 `src/onebot.cpp`（解析实现，纯函数、无副作用）：

```cpp
#include "onebot.hpp"

#include <nlohmann/json.hpp>

namespace qlume {

namespace {

bool is_at_me(const nlohmann::json& seg, std::int64_t self_id) {
    return seg.value("type", "") == "at" &&
           seg.at("data").value("qq", "") == std::to_string(self_id);
}

}  // namespace

std::optional<IncomingMessage> parse_message_event(std::string_view json_text) {
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(json_text);
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;  // 非法 JSON：调用方决定如何处理
    }

    if (j.value("post_type", "") != "message") {
        return std::nullopt;  // 不是消息事件
    }

    IncomingMessage msg;
    const auto msg_type = j.value("message_type", "");
    if (msg_type == "private") {
        msg.type = MessageType::kPrivate;
    } else if (msg_type == "group") {
        msg.type = MessageType::kGroup;
    } else {
        msg.type = MessageType::kUnknown;
    }

    msg.peer_id = j.value("group_id", j.value("user_id", std::int64_t{0}));
    msg.sender_id = j.value("user_id", std::int64_t{0});
    msg.self_id = j.value("self_id", std::int64_t{0});

    // 遍历段数组：拼接文本 + 判定 @ / 回复
    for (const auto& seg : j.value("message", nlohmann::json::array())) {
        const auto type = seg.value("type", "");
        if (type == "text") {
            msg.text += seg.at("data").value("text", "");
        } else if (type == "at") {
            if (is_at_me(seg, msg.self_id)) {
                msg.mentioned = true;
            }
        } else if (type == "reply") {
            // OneBot v11 的 reply 段里通常带被回复者的 user_id
            const auto target = seg.at("data").value("user_id", std::int64_t{0});
            if (target == msg.self_id) {
                msg.reply_to_bot = true;
            }
        }
    }
    return msg;
}

}  // namespace qlume
```

> 【代码实现】核心知识点：`json::parse(string_view)`、`value()` 默认值技巧、range-for 遍历 JSON 数组、字段默认值兜底

3. 写 `tests/test_onebot.cpp`（用 `assert` 做轻量测试）：

```cpp
#include <cassert>
#include <string>

#include "onebot.hpp"

int main() {
    using qlume::IncomingMessage;
    using qlume::MessageType;

    // 群聊 @ 机器人
    {
        const std::string json = R"({
            "post_type":"message","message_type":"group",
            "group_id":123456,"user_id":987654,"self_id":3414206421,
            "message":[
                {"type":"at","data":{"qq":"3414206421"}},
                {"type":"text","data":{"text":" 你好"}}
            ]
        })";
        const auto m = qlume::parse_message_event(json);
        assert(m.has_value());
        assert(m->type == MessageType::kGroup);
        assert(m->peer_id == 123456);
        assert(m->mentioned == true);
        assert(m->text == " 你好");
    }

    // 私聊（无 at、无回复）
    {
        const std::string json = R"({
            "post_type":"message","message_type":"private",
            "user_id":987654,"self_id":3414206421,
            "message":[{"type":"text","data":{"text":"hi"}}]
        })";
        const auto m = qlume::parse_message_event(json);
        assert(m.has_value());
        assert(m->type == MessageType::kPrivate);
        assert(m->mentioned == false);
        assert(m->reply_to_bot == false);
    }

    // 非 message 事件（如 heartbeat）→ 应返回 nullopt
    {
        const std::string json = R"({"post_type":"meta_event"})";
        assert(!qlume::parse_message_event(json).has_value());
    }

    // 非法 JSON → nullopt
    {
        const std::string json = "not a json";
        assert(!qlume::parse_message_event(json).has_value());
    }

    return 0;
}
```

> 【代码实现】核心知识点：原始字符串字面量 `R"(...)"`、`assert` 边界测试、块作用域隔离用例

4. 编译测试（把测试做成独立可执行文件，**不塞进主程序**）：

```powershell
g++ -std=c++17 -Wall -Wextra -Wpedantic -Isrc -Ithird_party src\onebot.cpp tests\test_onebot.cpp -o test_onebot.exe
.\test_onebot.exe   # 无输出即通过；有断言失败会报错并中止
```

**验收标准**：测试程序静默通过（或打印 `all tests passed`）。手工把 `"at"` 改成别的再跑，应看到断言失败。

**易错点**：
- 测试要覆盖：正常值、边界值（空消息、未知类型）、错误输入（非法 JSON、非 message 事件）。
- `parse_message_event` 是纯函数（相同输入→相同输出，无全局状态），这让你能脱离网络直接测，是良好设计。
- 先写解析器再写网络，能大幅降低后续联调难度。

---

### 阶段 3 · WebSocket 客户端

**目标**：连上 SnowLuma 的 WS，收到事件打印日志，能主动发消息。

**知识点**：第三方库集成（vcpkg）、回调、RAII 管理连接生命周期、`std::unique_ptr`、线程。

**背景**：SnowLuma 的 OneBot v11 配置里 WS 服务端是 `ws://127.0.0.1:3001/`，`role: Universal`
（API 与事件都走这一个 WS）。连接握手需要带鉴权头：

```
Authorization: Bearer <accessToken>
```

> ⚠️ `accessToken` 在 SnowLuma 的 `config/onebot_<你的QQ>.json` 的 `wsServers[0].accessToken` 里。
> 两个 QQ 号端口都是 3001，但 token 不同，**只连当前登录的那个号**。

**动手步骤**：

1. 写 `vcpkg.json`：

```json
{
  "name": "qlume",
  "version": "0.1.0",
  "dependencies": [
    "ixwebsocket",
    "curl"
  ]
}
```

2. 写 `CMakePresets.json`（让 vcpkg 和 Ninja 一起工作）：

```json
{
  "version": 3,
  "configurePresets": [
    {
      "name": "win64",
      "generator": "Ninja",
      "binaryDir": "${sourceDir}/build/win64",
      "toolchainFile": "C:/Program Files/Microsoft Visual Studio/2022/Community/VC/vcpkg/scripts/buildsystems/vcpkg.cmake"
    }
  ],
  "buildPresets": [
    { "name": "win64", "configurePreset": "win64" }
  ]
}
```

> 【代码实现】核心知识点：CMakePresets、vcpkg manifest 模式、toolchain 指定

3. 在 `CMakeLists.txt` 里 `find_package` 并链接（追加到阶段 1 的构建文件）：

```cmake
find_package(ixwebsocket CONFIG REQUIRED)
find_package(CURL REQUIRED)

target_link_libraries(qlume PRIVATE
    ixwebsocket
    CURL::libcurl
)
```

4. 写 `src/onebot.hpp` 新增连接类声明（示例，展示了 RAII 与所有权）：

```cpp
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "onebot_types.hpp"  // 阶段 2 的结构体，可拆到独立头

namespace qlume {

class OnebotClient {
public:
    // 事件回调：参数为解析后的消息（可能为 nullopt 表示非消息事件）
    using MessageCallback = std::function<void(std::optional<IncomingMessage>)>;

    OnebotClient(std::string ws_url, std::string access_token);
    ~OnebotClient();                       // RAII：析构时断开连接

    OnebotClient(const OnebotClient&) = delete;            // 不可拷贝
    OnebotClient& operator=(const OnebotClient&) = delete;

    void set_message_callback(MessageCallback cb);

    void run();                            // 阻塞：连接 + 收事件循环
    void stop();                           // 请求退出

    // 发送私聊/群聊消息；echo 用于匹配响应
    void send_private_msg(std::int64_t user_id, const std::string& text);
    void send_group_msg(std::int64_t group_id, const std::string& text);
    std::string get_login_info() const;    // 用于校验登录态

private:
    struct Impl;                           // pimpl：隐藏 IXWebSocket 细节
    std::unique_ptr<Impl> impl_;
};

}  // namespace qlume
```

> 【代码实现】核心知识点：pimpl 惯用法、`std::function` 回调、删除拷贝构造（不可拷贝语义）、`std::unique_ptr` 独占所有权、析构自动清理

5. 实现 `src/onebot.cpp` 里的连接逻辑（核心骨架，IXWebSocket 回调式）：

```cpp
// IXWebSocket 用法骨架（真实代码需按库头文件微调）
#include <ixwebsocket/IXWebSocket.h>

// 在 Impl 里：
void Impl::connect() {
    web_socket_.setUrl(url_);
    // 设置鉴权头
    web_socket_.addHeader("Authorization", "Bearer " + token_);

    web_socket_.setOnMessageCallback(
        [this](const ix::WebSocketMessagePtr& msg) {
            if (msg->type == ix::WebSocketMessageType::Message) {
                auto parsed = parse_message_event(msg->str);
                if (callback_) callback_(std::move(parsed));
            } else if (msg->type == ix::WebSocketMessageType::Close ||
                       msg->type == ix::WebSocketMessageType::Error) {
                reconnect();   // 交给看门狗处理（阶段 7）
            }
        });

    web_socket_.start();   // 内部起线程跑收发
}
```

> 【代码实现】核心知识点：回调函数对象、lambda 捕获 `this`、消息类型枚举分发、`std::move` 转移所有权

6. `main.cpp` 里启动连接，收事件后打印：

```cpp
qlume::OnebotClient client(cfg->onebot.ws_url, cfg->onebot.access_token);
client.set_message_callback([](auto msg) {
    if (!msg) return;                 // 非消息事件，忽略
    std::cout << "[" << static_cast<int>(msg->type) << "] "
              << msg->sender_id << " -> " << msg->text << '\n';
});
client.run();
```

> 【代码实现】核心知识点：泛型 lambda（`auto` 参数）、`static_cast` 转 int 打印 enum

**验收标准**：
- `cmake --preset win64 && cmake --build --preset win64` 编译成功。
- 运行后，用另一个 QQ 号给机器人号发私聊，控制台打印出 `[0] xxx -> 你好`。
- 在代码里调用 `send_private_msg`，对方能收到固定回复。

**易错点**：
- **先停掉 madoka**：madoka 的 `kovi.conf.toml` 连的正是这个号的 WS:3001，两边同时连会抢事件。
- IXWebSocket 的 `send()` 是线程安全的，可在回调外调用；但**不要在回调里做耗时操作**。
- 头文件 `onebot.hpp` 暴露了 `Impl` 前向声明，实现放 `.cpp`，避免把第三方库类型泄漏到头文件（降低编译依赖）。

---

### 阶段 4 · AI 客户端

**目标**：用 libcurl 调 OpenAI 兼容的 Chat Completions 接口，实现“发一句话、收一句回复”。

**知识点**：HTTP 请求、TLS、错误处理、超时、环境变量读取、JSON 组装与解析。

**动手步骤**：

1. 写 `src/ai.hpp`：

```cpp
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace qlume {

struct ChatMessage {
    std::string role;     // "system" / "user" / "assistant"
    std::string content;
};

class AiClient {
public:
    explicit AiClient(std::string api_base, std::string api_key, std::string model);

    // 返回助手回复；失败返回 nullopt
    std::optional<std::string> chat(const std::vector<ChatMessage>& messages) const;

private:
    std::string api_base_;
    std::string api_key_;
    std::string model_;
};

}  // namespace qlume
```

> 【代码实现】核心知识点：`explicit` 单参构造、`const` 成员函数、`std::vector` 传 `const&`

2. 写 `src/ai.cpp`（libcurl 骨架）：

```cpp
#include "ai.hpp"

#include <cstdlib>
#include <curl/curl.h>
#include <nlohmann/json.hpp>

namespace qlume {

namespace {

// libcurl 写回调：把响应写入 std::string
std::size_t write_callback(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

}  // namespace

std::optional<std::string> AiClient::chat(const std::vector<ChatMessage>& messages) const {
    nlohmann::json body;
    body["model"] = model_;
    for (const auto& m : messages) {
        body["messages"].push_back({{"role", m.role}, {"content", m.content}});
    }

    std::string response;
    CURL* curl = curl_easy_init();   // 阶段 7 会改为 RAII 包装
    if (!curl) return std::nullopt;

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    const std::string auth = "Authorization: Bearer " + api_key_;
    headers = curl_slist_append(headers, auth.c_str());

    curl_easy_setopt(curl, CURLOPT_URL, (api_base_ + "/chat/completions").c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.dump().c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);

    const CURLcode res = curl_easy_perform(curl);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) return std::nullopt;

    try {
        const auto j = nlohmann::json::parse(response);
        return j.at("choices").at(0).at("message").at("content").get<std::string>();
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

}  // namespace qlume
```

> 【代码实现】核心知识点：C 库回调函数指针、`curl_easy_*` 生命周期、`std::string::c_str()` 生命周期陷阱、HTTP 状态码检查、JSON 嵌套取值

3. 读取 API Key 用环境变量（**不要写进代码/仓库**）：

```cpp
const char* env = std::getenv("DEEPSEEK_API_KEY");
if (!env) { /* 报错：未设置环境变量 */ }
```

**验收标准**：写一个临时 `main` 调 `chat()`，返回一句真实回复；把 key 写错应返回 `nullopt` 而不是崩溃。

**易错点**：
- `body.dump().c_str()` 返回的指针只在 `dump()` 临时对象存活期间有效；应把 `dump()` 结果存到局部 `std::string` 再取 `c_str()`。
- libcurl 的写回调里不要抛异常，跨 C 边界异常会 UB。
- 先跑通「非流式」，流式 SSE 放阶段 8。
- 务必检查 HTTP 状态码（`curl_easy_getinfo(CURLINFO_RESPONSE_CODE, ...)`），200 不代表业务成功，DeepSeek 的报错也返回 200 + 错误体。

---

### 阶段 5 · 消息路由 + 防抖合并 + 串行队列

**目标**：把「收消息 → 触发判定 → 防抖 → 调 AI → 分片回」串成完整业务，同时管理多线程。

**知识点**：多线程、`std::mutex`、`std::condition_variable`、`std::jthread`（C++20）/`std::thread`、定时调度、状态机、成员变量 `_` 后缀。

**核心逻辑**：

```text
收消息 ──触发判定──> 命中则写进会话的防抖缓冲
                          │
                          ▼
       调度线程：静默 2s 或累计 7s 到期，把缓冲合并成一条，投递 Worker
                          │
                          ▼
       Worker：取历史 + persona.md ──> 调 AiClient ──> 分片 ──> 逐条发送
```

**动手步骤**：

1. 定义会话 key 与防抖缓冲（`src/bot.hpp`）：

```cpp
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

namespace qlume {

// 用 (type, peer_id) 作为会话唯一键，保证“同一会话串行、不同会话并行”
struct SessionKey {
    int type;             // 0 私聊 / 1 群聊
    std::int64_t peer_id;
    bool operator==(const SessionKey&) const = default;   // C++20；C++17 需手写
};

struct SessionKeyHash {
    std::size_t operator()(const SessionKey& k) const {
        return std::hash<std::int64_t>{}(k.peer_id) ^ (std::hash<int>{}(k.type) << 1);
    }
};

class BotEngine {
public:
    // 收到一条消息后调用：内部做触发判定与防抖
    void on_message(const IncomingMessage& msg);

private:
    bool should_reply(const IncomingMessage& msg) const;   // 触发判定

    std::mutex mutex_;
    std::unordered_map<SessionKey, std::string, SessionKeyHash> pending_;  // 防抖缓冲
    std::int64_t self_id_ = 0;
};

}  // namespace qlume
```

> 【代码实现】核心知识点：自定义哈希、`operator==` 默认生成、`std::mutex`、`std::unordered_map`、成员变量 `_` 后缀

2. 触发判定（纯逻辑，可单测）：

```cpp
bool BotEngine::should_reply(const IncomingMessage& msg) const {
    if (msg.sender_id == self_id_) return false;   // 忽略自己发的，防循环
    if (msg.type == MessageType::kPrivate) return true;
    if (msg.type == MessageType::kGroup) {
        return msg.mentioned || msg.reply_to_bot;   // 群聊仅 @ 或回复机器人
    }
    return false;
}
```

> 【代码实现】核心知识点：早返回、布尔表达式短路、业务规则与 IO 解耦

3. 防抖 + 调度（用 `condition_variable` + 最小堆到期时间）：

```cpp
// 伪代码：调度线程维护 <到期时间, SessionKey> 最小堆
std::unique_lock lock{mutex_};
// 写入缓冲后：
cv_.wait_until(lock, next_deadline, [&]{ return !queue_.empty() || stopping_; });
// 到期取出会话，合并文本，投递 Worker 池
```

> 【代码实现】核心知识点：`std::condition_variable::wait_until`、谓词式等待（防虚假唤醒）、最小堆到期调度

4. 分片回复（`src/bot.cpp`）：

```cpp
// 按标点把长文切成不超过 split_chars 的多段，避免单条消息超限
std::vector<std::string> split_reply(const std::string& text, int limit);
```

> 【代码实现】核心知识点：按 UTF-8 边界切分（不能按 `char` 硬切中文）、标点优先断句

**验收标准**：
- 连续快速发 3 条消息，机器人应**合并成一次**回复（而不是回 3 次）。
- 发一条超长问题，机器人回复被切成多段发送，中文不断裂。
- 群聊里不 @ 机器人就不回复，@ 了才回。

**易错点**：
- `std::string` 是按字节的，中文是 3 字节/字，**绝不能**在任意 `char` 下标处截断，要沿 UTF-8 码点边界切。
- 防抖缓冲用 `mutex` 保护，回调线程写、调度线程读，**同一个锁**。
- 同一会话要串行（避免两个 Worker 同时写同一会话历史），用「会话 key → 队列」隔离。

---

### 阶段 6 · 会话历史持久化

**目标**：把每轮对话存到 `data/sessions.json`，重启后还能接着聊。

**知识点**：文件 IO、JSON 序列化、原子写入、目录创建。

**动手步骤**：

```cpp
// 保存时：先写临时文件，再 rename 覆盖，避免写一半崩溃留下坏文件
void save_sessions(const std::string& path, const nlohmann::json& data) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp);
        out << data.dump(2);            // 缩进 2 空格，便于人工查看
    }
    std::rename(tmp.c_str(), path.c_str());   // 原子替换（同盘内）
}
```

> 【代码实现】核心知识点：RAII 写文件（`ofstream` 析构关闭）、临时文件 + `rename` 原子写、`dump(2)` 格式化

**滑动窗口裁剪**：每会话只保留最近 N 轮（如 20 条），超出时把最旧的对话压缩成一条摘要，
或直接丢弃最旧条目，控制 token 与内存。

**验收标准**：聊几轮后重启程序，再问「我们刚才聊了什么」，机器人能引用历史；`data/sessions.json` 结构可读。

**易错点**：
- `data/`、`config.local.json` 要加进 `.gitignore`，历史里可能有隐私，不能进仓库。
- 原子写只在**同一文件系统**内可靠，`tmp` 文件和目标文件放同一目录。
- 读写会话数据要加锁，避免两个 Worker 并发写同一文件。

---

### 阶段 7 · 稳定性：重连 / 心跳 / 优雅退出

**目标**：SnowLuma 重启、网络抖动时能自动恢复；Ctrl+C 能干净退出。

**知识点**：异常安全、看门狗、资源释放顺序、信号处理。

**动手步骤**：

1. **心跳看门狗**：记录最后一次 `meta_event.heartbeat` 时间，超过 45s 没收到就主动断开重连。

2. **自动重连**：连接断开后指数退避重试（1s → 2s → 4s → … 上限 30s），重连后调 `get_login_info` 校验登录态。

3. **优雅退出**：收到退出信号后，先停收新消息，等待在途回复完成，再关闭 WS、保存会话、退出。

4. **RAII 收尾**：把 libcurl 的 `CURL*` 包成类（析构里 `curl_easy_cleanup`），把 WS 连接包成类（析构里 `stop`），确保任何异常路径都释放。

```cpp
class CurlHandle {
public:
    CurlHandle() : handle_(curl_easy_init()) {}
    ~CurlHandle() { if (handle_) curl_easy_cleanup(handle_); }
    CurlHandle(const CurlHandle&) = delete;
    CurlHandle& operator=(const CurlHandle&) = delete;
    CURL* get() const { return handle_; }
private:
    CURL* handle_ = nullptr;
};
```

> 【代码实现】核心知识点：RAII 包装 C 资源、删除拷贝、析构自动释放、异常安全

**验收标准**：运行中重启 SnowLuma，Qlume 能自动重连并恢复收发；Ctrl+C 后无崩溃、历史已保存。

**易错点**：
- 不要用 `volatile` 做线程间同步，用 `std::atomic`。
- 退出标志用 `std::atomic<bool>`，回调线程轮询它。
- 释放顺序：先停线程，再释放其使用的对象，否则悬空引用崩溃。

---

### 阶段 8 · 进阶（可选）

按需迭代，不急着做：

| 方向 | 内容 | 涉及知识点 |
|---|---|---|
| 流式输出 | SSE 增量回显 | 分块传输、增量拼接、定时刷新 |
| Function Calling | 工具调用（查天气等） | 结构化输出、工具分发、安全校验 |
| 图片多模态 | 把 OneBot `image` 段转成多模态输入 | 文件下载、base64、多模态 API |
| 表情包/合并转发 | 发送 `[sticker]` / 合并转发 | OneBot 高级动作 |
| SQLite 记忆 | 换掉 JSON 文件 | SQL、连接池、迁移 |
| RAG | 长期知识库 | 向量检索、嵌入 |

> 已完成：表情包（`build_reply` 解析 `[face:id]` + 段数组发送）、图片多模态（`get_image` 下载
> + base64 + `ChatMessage.image_urls`）、流式输出（`AiClient::chat_stream` SSE 接收）、
> 联网搜索（`web_search_options`）、群聊引用回复（`reply` 段）、`[[noreply]]` 静默、
> `[[split]]` 多气泡、群上下文注入（每群消息环形缓冲 + @ 时注入）、SQLite 群消息全量持久化
> （`third_party/sqlite`，含 QQ/昵称/身份/时间与提问者前后发言上下文）。
> 剩余：Function Calling、敏感词、RAG、语音。

---

## 6. C++ 编码规范（本项目强制）

摘自本机 `cpp-project-guidelines` 技能（`~/.trae-cn/skills/cpp-project-guidelines`），开发时对照自查。

### 命名与格式

| 对象 | 风格 | 示例 |
|---|---|---|
| 类 / 结构体 / 枚举 | `PascalCase` | `GpuBuffer`、`MessageType` |
| 函数 / 变量 / 命名空间 | `snake_case` | `load_model`、`max_seq_len` |
| 编译期常量 | `kPascalCase` | `kMaxRetries` |
| 成员变量 | 尾下划线 | `size_`、`data_` |
| 文件名 | 小写 + 下划线 | `kv_cache.cpp` |

- 缩进 4 空格，行宽 100，左花括号不换行。
- 用 `nullptr`、`enum class`、`constexpr`、`using`；**不用** `NULL`、裸 `enum`、`#define` 常量、`typedef`。
- 头文件统一 `#pragma once`。

### 核心规则速查

1. **RAII**：资源生命周期绑定对象生命周期；业务代码里不要手动 `new`/`delete`，用 `std::unique_ptr` / `std::vector`。
2. **零法则/五法则**：能不写析构/拷贝/移动就不写；一旦手写任意一个，处理全部五个；移动加 `noexcept`；多态基类用 `virtual ~Base() = default;`。
3. **const 正确性**：不修改的成员函数加 `const`；大对象参数用 `const T&`；只读字符串用 `std::string_view`。
4. **函数设计**：一个函数只做一件事；输出优先返回值，少用输出参数；失败用 `std::optional` 或异常（选一，写清）。
5. **初始化**：所有变量用 `{}` 初始化；避免窄化转换；用 `static_cast` 不用 C 强转。
6. **头文件**：只放声明/模板/inline；普通函数定义放 `.cpp`；头文件自包含。
7. **CMake**：target 化写法，`target_include_directories(... PUBLIC include)`；警告默认打开。

### 不要做

- 不要在头文件定义普通函数或全局变量。
- 不要 `using namespace std;`（尤其头文件）。
- 不要返回局部变量的引用/指针。
- 不要用 `malloc`/`free` 管理 C++ 对象。
- 不要用 `volatile` 做线程同步。
- 不要为了“看起来高级”上模板元编程。
- 不要把完整答案直接抄进骨架，**先自己实现再对照**。

---

## 7. 测试与调试

### 测试

学习项目用轻量断言即可，不引入 GoogleTest：

- 每个模块一个 `tests/test_xxx.cpp`，`main` 里写 `assert`。
- 覆盖：正常值、边界值、错误输入。
- 测试独立运行，不依赖上一条的状态。

### 调试（MinGW + gdb）

```powershell
g++ -std=c++17 -g -O0 src\*.cpp -Iinclude -Ithird_party -o qlume_debug.exe
gdb .\qlume_debug.exe
```

gdb 常用命令：

```text
run                      # 运行
bt                       # 打印调用栈（崩溃后第一件事）
frame N                  # 切到第 N 层栈帧
list                     # 看当前行附近代码
print x                  # 打印变量 x
break file.cpp:42        # 在 file.cpp 第 42 行下断点
next / step / continue   # 单步跳过 / 单步进入 / 继续
```

排查顺序：

1. 读**第一条**编译错误，不要从最后一行读。
2. 缩小到最小可复现例子。
3. 开 `-g -O0` 复现。
4. 崩溃先 `bt` 看调用栈。
5. 修完重编译、重跑测试。

> MSVC 下可用 VS 的图形调试器，或命令行 `devenv` 调试；核心思路一样。

---

## 8. 常见问题（FAQ）

**Q1：为什么收到消息没反应？**
检查：① 是否与 madoka 同时连了 3001（会抢事件）；② `access_token` 是否和当前登录 QQ 号的 onebot 配置一致；③ 群聊是否 @ 了机器人或回复了机器人。

**Q2：中文乱码？**
源码、控制台、日志统一 UTF-8。Windows 控制台可加 `SetConsoleOutputCP(CP_UTF8)`。

**Q3：编译报一堆链接错误（unresolved external）？**
多半是 `target_link_libraries` 没链上 vcpkg 的库，或 `find_package` 前没设 `toolchainFile`。确认 CMakePresets 的 `toolchainFile` 指向 vcpkg.cmake。

**Q4：`curl` 返回了内容但解析失败？**
DeepSeek 出错时也返回 HTTP 200 + 错误 JSON 体，先打印完整响应体看 `error` 字段，不要只看状态码。

**Q5：切分回复时中文变成乱码/半个字？**
`std::string` 按字节切，中文 3 字节，必须在 UTF-8 码点边界切，不能随便按 `char` 截断。

---

## 9. 附录 A · OneBot v11 协议速查（SnowLuma 实际暴露）

| 项 | 值 |
|---|---|
| 连接 | `ws://127.0.0.1:3001/`（role=Universal，API+事件同走） |
| 鉴权 | 握手头 `Authorization: Bearer <accessToken>` |
| 消息格式 | `messageFormat: "array"`（`message` 是段数组） |
| 事件 | `message`（private/group）、`meta_event`（lifecycle/heartbeat）、`notice`、`request` |
| 动作 | `send_private_msg`、`send_group_msg`、`get_login_info` |
| 响应 | 带 `echo` 的 `{"status":"ok","retcode":0,"echo":"..."}` |

消息段常见类型：`text`、`at`（data.qq）、`image`、`reply`（data.id/user_id）、`face`。

---

## 10. 附录 B · 关键术语表

| 术语 | 含义 |
|---|---|
| OneBot v11 | 一套把各 IM 平台统一成标准 HTTP/WS 接口的协议 |
| SnowLuma | QQ NT 的 Hook + OneBot v11 服务端（本项目把它当“QQ 网关”） |
| OpenAI 兼容 API | 采用 `POST /v1/chat/completions` 协议的一类大模型接口（DeepSeek 等） |
| RAII | “资源获取即初始化”，资源生命周期绑定对象生命周期 |
| pimpl | “指向实现的指针”，把实现细节藏进 `.cpp`，减少头文件依赖 |
| 防抖（debounce） | 连续消息静默一段时间后才触发，避免打字中被截断 |
| 滑动窗口 | 只保留最近 N 条历史，控制上下文长度 |

---

## 11. 当前状态

阶段 0~7 已完成并可用；阶段 8（进阶）部分完成，剩余为可选项。

| 阶段 | 状态 |
|---|---|
| 0~2 工具链 / 配置 / 消息解析 | 完成 |
| 3~4 WS 客户端 / AI 客户端 | 完成（WinHTTP 实现） |
| 5 触发 / 防抖 / Worker 池 / 分片 | 完成（含标点优先分片、每会话串行） |
| 6 会话历史持久化 | 完成（短期滑窗 + LLM 滚动总结；长期结构化记忆 + LLM 巩固 + 检索） |
| 7 稳定性 | 完成（自动重连、心跳看门狗、Ctrl+C 优雅退出） |
| 8 进阶 | 部分完成：表情包、图片多模态、流式输出、联网搜索、群聊引用回复、SQLite 群消息持久化已落地；敏感词、Function Calling、RAG、语音仍未做 |

原 `main.cpp` 的 TODO 已落地：role 枚举、persona 人格、上下文记忆、分片改进、表情包、多模态、流式。
阶段 8 剩余（敏感词、Function Calling、SQLite、RAG、语音）为可选项，按需推进。
