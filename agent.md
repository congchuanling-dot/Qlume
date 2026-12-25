# Qlume · AI Agent 开发规范

> 本文档是 AI Agent 在本仓库进行代码生成、修改与维护时的唯一权威参考。
> 任何与本文档冲突的临时判断，以本文档为准；确需偏离时，先与用户确认并更新本文档。

---

## 0. 文档用途

- 统一后续所有改动（新功能、重构、修 bug、写测试）的行为边界。
- 确保 Agent 产出与项目既有结构、技术选型、编码风格一致。
- 让 Agent 无需重读全部源码即可安全、可验证地工作。

---

## 1. 项目技术架构

### 1.1 项目定位与数据流

Qlume 是一个 QQ + 大模型的聊天机器人：接入 SnowLuma（QQ 的 OneBot v11 网关），
调 OpenAI 兼容接口（DeepSeek 等）生成回复。

数据流（单向理解即可，勿改协议边界）：

```text
QQ 客户端
   │ Hook
   ▼
SnowLuma（OneBot v11 WS 服务端，ws://127.0.0.1:3001/，role=Universal）
   │ 事件 JSON（post_type=message / meta_event 等）
   ▼
OnebotClient（WS 收事件，WinHTTP）
   │ 回执就地处理，其他 JSON 进入有界队列，单独事件线程按顺序消费
   ▼
parse_message_event → IncomingMessage（含消息段）
   │
   ├─ ActivityStore 去重 → 群消息 → GroupStore.append（SQLite data/qlume.db 全量持久化）
   ▼
BotEngine（触发判定 → 自适应续接等待 → 投递 Worker 池）
   ▼
Worker 线程：GroupStore 查询上下文 + 下载引用图片 + MemoryManager.build_prompt + AiClient.chat_stream
   ▼
BotEngine::split_reply 分片 → OnebotClient.send_*_msg 发回
```

### 1.2 模块划分与依赖

| 模块 | 路径 | 职责 | 依赖 |
|---|---|---|---|
| config | `config.hpp/.cpp` | JSON 配置加载 + 校验 | nlohmann/json |
| persona | `persona.hpp/.cpp` | 人格 system prompt 热加载 | 无 |
| onebot | `core/onebot.hpp/.cpp` | 消息/群消息模型 + 事件解析 + 摘要格式化（纯函数） | nlohmann/json |
| agent | `core/agent.hpp/.cpp` | Agent 工具注册表 + ToolContext + tool_calls 调用循环 | ai |
| bot | `core/bot.hpp/.cpp` | 触发/防抖/自适应续接等待/Worker 池/分片 | onebot |
| group_store | `core/group_store.hpp/.cpp` | 群消息 SQLite 仓库（全量持久化、历史回填、按人前后查询、关键词搜索） | onebot, sqlite3 |
| tools | `tools/*.hpp/.cpp` | Agent 工具包：统一注册入口 + 具体工具实现 | agent, group_store, util |
| memory | `core/memory.hpp/.cpp` | 短期滑窗 + 长期记忆 + LLM 编排 | bot, ai |
| ai | `net/ai.hpp/.cpp` | OpenAI 兼容客户端（WinHTTP HTTPS，含 Tool Calling） | util |
| onebot_client | `net/onebot_client.hpp/.cpp` | WS 客户端（WinHTTP，重连+心跳+echo 回执串行发送） | util |
| tools | `tools/*.hpp/.cpp` | Agent 工具包：`register_builtin_tools` + search_group_history / fetch_url / web_search / reposcope / biliscope | core, util, config |
| runtime | `runtime.hpp/.cpp` | 应用层装配、会话流程、模型选择、提醒投递 | core, net, tools |
| intent | `core/intent.hpp/.cpp` | 追问、打断、意图规则、稀疏向量 | util |
| intent_plan | `core/intent_plan.hpp/.cpp` | 固定 JSON 契约、字段范围和本轮原文校验 | util |
| intent_policy | `core/intent_policy.hpp/.cpp` | 只收紧工具权限、处理追问与语音、约束搜索 | intent, agent |
| intent_router | `net/intent_router.hpp/.cpp` | 读取意图提示、请求有时限的分类与取消 | intent_plan, util |
| voice_reply | `core/voice_reply.hpp/.cpp` | 模型选择语音回复的工具定义、提示词与本轮原话校验 | net/ai 类型, util |
| reminders | `core/reminders.hpp/.cpp` | LLM 提醒工具、原文和时间校验、改期及投递文案 | activity, agent |
| 本机向量 | `scripts/local_embedding.py` | 由 net/extensions 传入 JSON，按批在本机运行中文 ONNX 模型 | 可选 Python、NumPy、ONNX Runtime、tokenizers |
| 意图评测 | `tests/eval_intent.py` 和 `tests/intent_cases.json` | 合成用例，只有显式 --live 发起模型请求 | test_intent_router |
| activity | `core/activity.hpp/.cpp` | SQLite 性能和用量、去重、关系、定时任务及暂停项 | SQLite |
| extensions | `net/extensions.hpp/.cpp` | WinHTTP 语音、图片、向量和 MCP 协议适配 | agent, util |
| 管理台 | `scripts/admin.py`、`web/` | 回环端口鉴权、查看状态和受限管理 | Python 标准库、SQLite |
| 豆包语音 | `scripts/volc_voice.py` | 通过匿名管道接收音频或文本，处理 ASR 和 TTS 协议 | Python、websockets、FFmpeg |
| util | `util/*.hpp/.cpp` | 通用工具包：字符串/编码、JSON（含字段名常量）、时间、文件、HTTP/URL/WinHandle、进程、文本校验 | nlohmann/json, WinHTTP |

依赖规则：**core 不依赖 net 的具体实现细节**；`memory` 通过 `AiClient` 声明使用网络，
网络实现集中在 `net/`。新增模块必须明确其所属层（core / net / 顶层）并在此登记。

新增模块：顶层 `conversation.hpp/.cpp` 负责组装上下文、媒体和发送回执，`tools/search_sources.hpp/.cpp` 负责搜索源请求。后台记忆以 SQLite 中窗口外的记录作为待处理队列。运行说明见 README，离线链路测试使用 `python tests/test_pipeline.py`。

### 1.3 线程模型（不可破坏）

| 线程 | 职责 | 硬性约束 |
|---|---|---|
| WS 接收线程 | 收回执并投递有界事件队列 | 禁止等待模型或 SQLite |
| 事件消费线程 | 解析、按会话去重、写群历史、调用 BotEngine | 维持到达顺序，不发网络请求 |
| 调度线程 | 按到期时间/自适应等待判断触发条目，投递 Worker | 持锁时**禁止调用外部代码** |
| Worker 池（默认 2 线程） | 执行阻塞网络调用（AI/历史回填/成员查询/图片下载）+ 上下文拼装 + 记忆处理 | 同一会话串行（群内按群号和发送者区分）（`busy_` 集合保证） |
| 对话控制线程 | 仅在旧回答尚未完成时判断停止、改问或补充 | 推理期间释放调度锁，按取消标记和消息版本复核。写工具开始后禁止重跑原请求 |
| 定时线程 | 写健康状态，领取到期提醒并等待回执 | 独立连接，领取完成后再投递，关闭 OneBot 前退出 |
| 工具并发 | 每轮等待读取结果后按请求顺序装配 | 只并行无副作用的只读工具，MCP 串行，提醒工具独占会话当轮 |
| 发送 | Worker 线程调 `send_*_msg`（带 echo 等待回执） | 分片串行确认发送；`send_raw` 内部加锁 |

---

阶段十四至十九沿用现有模块。activity 管理事件、计量、关系和任务，reminders 解析日历，runtime 负责对话偏好、可选群参与及后台投递。慢速日报和天气查询共用一个异步槽位。管理台修改事实时须递增 memory_revision，机器人在读取事实及提交巩固前核对版本。详见 docs/operations.md。

## 2. 代码开发规范与约束

### 2.1 编码风格（强制，摘自 docs/learning.md 第 6 节）

| 对象 | 风格 | 示例 |
|---|---|---|
| 类 / 结构体 / 枚举 | `PascalCase` | `BotEngine`、`MessageType` |
| 函数 / 变量 / 命名空间 | `snake_case` | `load_config`、`max_history` |
| 编译期常量 | `kPascalCase` | `kMaxRetries` |
| 成员变量 | 尾下划线 | `data_`、`mutex_` |
| 文件名 | 小写 + 下划线 | `onebot_client.cpp` |

- 缩进 4 空格，行宽 ≤ 100，左花括号不换行。
- 用 `nullptr`、`enum class`、`constexpr`、`using`；**不用** `NULL`、裸 `enum`、`#define` 常量、`typedef`。
- 头文件统一 `#pragma once`；普通函数定义放 `.cpp`，头文件只放声明/模板/inline。
- 代码与注释统一中文（用户要求），源码 UTF-8 无 BOM。
- **JSON 字段名统一使用 `util/json_keys.hpp` 中的常量**（`onebot_keys` / `ai_keys` / `memory_keys` / `config_keys`），禁止在业务代码中手写 JSON key 字符串；字段值（如 `"group"`、`"text"`）保留字面量。
- **通用工具函数统一放入 `util` 工具包**，不要散落在业务模块的匿名命名空间里重复实现。

核心规则：**RAII**（不手写 `new`/`delete`）、**const 正确性**（不修改的成员函数加 `const`，
大对象传 `const&`，只读字符串用 `string_view`）、**失败用 `std::optional`**（不用异常做控制流）。

### 2.2 目录结构要求

```text
Qlume/
├─ CMakeLists.txt            # 构建定义（新源文件必须在此登记）
├─ CMakePresets.json         # win64 预设（勿改，除非换工具链）
├─ agent.md                  # 本文档
├─ config/
│  ├─ config.example.json    # 配置模板（新增配置项必须同步这里）
│  ├─ persona.md             # 人格提示词（可热加载）
│  ├─ intent_prompt.md          # 前置意图分类提示，随程序分发
│  ├─ intent.local.json         # 仅本机覆盖开关和超时，不提交
│  ├─ media.local.json          # 仅本机覆盖访客语音开关，不提交
│  └─ config.json            # 本地配置，含密钥，【禁止提交/修改】
├─ include/qlume/            # 头文件，按 core / net / tools / util / 顶层分层
├─ src/                      # 实现，与头文件一一对应（tools/ 为 Agent 工具包，util/ 为通用工具）
├─ tests/                    # test_*.cpp，一个模块一个（含 test_group_store.cpp / test_util.cpp）
├─ third_party/              # nlohmann/json.hpp + sqlite/sqlite3.c/.h（勿改动）
└─ build/ data/              # 构建产物 / 运行时数据（勿提交，群消息库 data/qlume.db）
```

- **一个头文件配一个实现文件，文件名一致**；禁止零散小文件，同类功能合并到同一文件。
- 新增 `.cpp` 必须同时：① 加入 `CMakeLists.txt` 对应 target；② 若被测试模块间接依赖，补链接关系。
- `data/`、`config/config.json`、`*.exe/obj/pdb/ilk`、`build/` 已在 `.gitignore`，不得解除。

通用工具包 `util/` 按功能分类（编译为 `qlume_util` 静态库，业务与测试统一链接它）：

| 分类文件 | 职责 |
|---|---|
| `util/string_utils.hpp/.cpp` | 字符串裁剪/大小写/前后缀/子串计数、按 UTF-8 边界分片、UTF-8↔宽字符、base64 |
| `util/json_keys.hpp` | 协议/配置 JSON 字段名常量（`onebot_keys` / `ai_keys` / `memory_keys` / `config_keys`） |
| `util/json_utils.hpp/.cpp` | JSON 安全取整/取字符串、从文本提取 JSON 对象 |
| `util/time_utils.hpp/.cpp` | Unix 秒、单调毫秒、本地时间格式化 |
| `util/file_utils.hpp/.cpp` | 目录创建、原子写文件、整文件读取 |
| `util/process_utils.hpp/.cpp` | 外部只读 CLI 进程执行（CreateProcess + 管道捕获 + 超时/输出上限） |
| `util/http_utils.hpp/.cpp` | URL 解析（ws/http/https）、WinHTTP GET/POST JSON、通用 HTTP 请求、URL 编码、WinHandle RAII |
| `util/validation_utils.hpp/.cpp` | 文本完整度校验（是否没说完） |

### 2.3 构建与测试（唯一可执行方式）

MSVC 必须经 VS 开发环境加载标准库头文件，**不能**直接裸 `cl`（会报 `cstdint` 找不到）：

```powershell
cd g:\beliveOnly\qqBot\Qlume
Import-Module "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath "C:\Program Files\Microsoft Visual Studio\2022\Community" -SkipAutomaticLocation -DevCmdArguments "-arch=x64 -host_arch=x64"

cmake --preset win64
cmake --build --preset win64

# 九个测试，全部 exit 0 才算通过
.\build\test_onebot.exe
.\build\test_bot.exe
.\build\test_memory.exe
.\build\test_group_store.exe
.\build\test_util.exe
.\build\test_agent.exe
.\build\test_tools.exe
.\build\test_features.exe
.\build\test_intent_router.exe
python -X utf8 tests/test_pipeline.py
python -X utf8 tests/test_upgrades.py
```

- **改完任何代码必须重编译并跑全部测试**；测试通过前不得声称完成。
- 每次新增可测的纯逻辑，必须在 `tests/` 补对应 `assert` 用例（覆盖正常/边界/错误输入）。
- 编译警告（`/W4` 或 `-Wall -Wextra -Wpedantic`）**必须清零**，禁止用选项压警告。

### 2.4 提交规范

- 提交信息用中文，格式：`<类型>: <简述>`，类型取 `feat / fix / refactor / test / docs / chore`。
- 一次提交只做一件事；不混入无关改动。
- 禁止提交：`config/config.json`、`data/`、任何构建产物、密钥。

---

## 3. 开发流程与协作约定

### 3.1 分支管理

- 单人学习项目，默认直接在 `master` 上提交小步改动。
- 较大特性（如阶段 8 的流式、多模态）先开 `feature/xxx` 分支，完成并验证后合并。
- 不 force-push，不 rebase 已推送分支，不越过 git hooks。

### 3.2 测试要求

- 轻量测试用 `assert`，不引入 GoogleTest 等框架（技术选型已定）。
- 纯逻辑（解析、分片、触发判定、记忆检索）必须可脱离网络单测。
- 涉及网络的代码（ai / onebot_client）不做单测，靠运行验证。

### 3.3 部署与运行流程

前置条件（缺一不可）：
1. 环境变量 `DEEPSEEK_API_KEY` 已设置（或 `config.json` 里 `ai.api_key_env` 指向的那个变量）。
2. `config/config.json` 存在且 `onebot.access_token` 与 SnowLuma 当前登录号的 token 一致。
3. SnowLuma 已在 `127.0.0.1:3001` 监听，且无其它程序（如 madoka）抢占 3001。

```powershell
# 校验配置
.\build\qlume.exe --check     # 应输出 config check OK
# 启动（Ctrl+C 优雅退出）
.\build\qlume.exe
```

---

## 4. 核心设计原则与技术选型

| 项 | 选型 | 原因（不得擅自更换） |
|---|---|---|
| 语言 | C++17 | MSVC/MinGW 都稳定，够用不追新 |
| 构建 | CMake + Ninja | target 化，preset 固定 |
| 网络 | **Windows 原生 WinHTTP** | 免 vcpkg、免第三方网络库，内置 WS+HTTPS、重连/心跳 |
| JSON | nlohmann/json（单头） | 已在 `third_party/` |
| 测试 | `assert` | 学习项目轻量优先 |

设计原则（新代码必须遵守）：
1. **RAII**：资源生命周期绑定对象（`WinHandle` 即范例），业务代码零 `new`/`delete`。
2. **职责单一但不过度拆分**：一个类一个清晰职责；避免为了"看起来高级"上模板元编程或引入设计模式。
3. **逻辑与 IO 分离**：解析/判定/分片写成纯函数（`static`，无全局状态），便于测试。
4. **边界校验只在系统边界做**：用户输入、外部 API、文件 IO 处兜底；内部代码信任框架保证。
5. **线程安全显式化**：共享状态一律用 `std::mutex` / `std::atomic`，禁止 `volatile` 做同步。

---

## 5. 必须严格遵守的规则与注意事项

1. **不要引入 vcpkg / IXWebSocket / libcurl**。项目已用 WinHTTP 替代，README 早期阶段描述过这三者但属历史内容；新代码不得把它们加回来。SQLite 统一使用 `third_party/sqlite` 的官方 amalgamation（`sqlite3.c/.h`）静态编译，不走 vcpkg。
2. **保留 `/utf-8` 编译选项**（MSVC 下）：源码含中文注释，缺了会触发 `C4819` 并吞掉后续代码。
3. **头文件不 `using namespace std`**，实现文件也尽量用 `std::` 前缀。
4. **分片必须沿 UTF-8 码点/标点边界**，禁止按 `char` 硬切中文（中文 3 字节）。
5. **回调/调度线程不得做阻塞网络调用**，否则单会话卡住全站（历史 bug 教训）。
6. **长文/记忆历史数据**写入 `data/`，加锁 + 原子写（临时文件 + `rename`），禁止直接覆盖写。
7. **扩展默认关闭**。用户已要求阶段五至十一，RAG、语音和 MCP 在本轮实现。新扩展不得隐式使用主密钥访问其他服务。授权与工具可见性使用同一规则，执行时再次校验。
8. **改 `CMakeLists.txt` 后必须重新 `cmake --preset win64`** 再构建，直接 `--build` 可能沿用旧生成文件。
9. **不写死密钥**：API key 一律走环境变量；新增任何密钥类配置只能进 `config.example.json` 占位，不写真实值。
10. **测试可重复**：测试若产生临时文件（如 `test_memory`、`test_group_store`、`test_util` 在 `build/.test_*` 下的临时目录），必须在用例开头清理、结尾移除，避免二次运行失败。

---

*本文档随项目演进持续更新；发现描述与代码不一致时，以代码为准并回写本文档。*
