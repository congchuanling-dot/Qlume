# Qlume

Qlume 是 Windows 上的 QQ 聊天机器人。它通过 SnowLuma 的 OneBot v11 接收和发送消息，调用兼容 OpenAI Chat Completions 的模型，使用 SQLite 保存群历史与会话记忆。

## 启动与重启

已有编译产物和配置时，启动 SnowLuma，双击 [start.cmd](start.cmd)。也可以在项目根目录打开 PowerShell。

```powershell
.\start.cmd
.\start.cmd restart
.\start.cmd stop
```

重复启动会保留当前进程。重启前先检查配置和主模型密钥环境变量，再通知当前目录的 Qlume 收尾。脚本等待最多 90 秒，超时会报错并停止重启。旧版本若缺少退出事件，先在原控制台按 Ctrl+C。程序内部的 `shutdown_wait_ms` 控制处理在途任务的时间，默认 30 秒，超时可能强制退出。未执行的队列任务会丢弃。

日志每次启动会覆盖。需要保留时请在重启前复制。后台运行期间可查看错误和每轮耗时。

```powershell
Get-Content .\build\qlume.stderr.log -Encoding UTF8 -Wait
Get-Content .\build\qlume.stdout.log -Encoding UTF8 -Wait
```

`debounce` 包含合并消息和等待同一会话空闲的时间，`queue` 是等待工作线程的时间，`prep` 包含上下文和附件准备，`answer` 包含模型、工具和 QQ 回执，`total` 从本轮第一条消息到记忆写入完成。单位均为毫秒。

## 首次配置与编译

1. 安装 Visual Studio 2022 的 C++ 桌面开发组件，包括 CMake、Ninja 和 Windows SDK。使用 x64 Developer PowerShell，在项目根目录运行下方命令。
2. 首次运行时，将 [config/config.example.json](config/config.example.json) 复制为 `config/config.json`。填写 SnowLuma 的 WebSocket 地址、HTTP 地址和对应令牌。模板使用本机 3001 和 3000 端口。
3. 填写 `ai.api_base`、`ai.model` 和 `ai.api_key_env`。最后一项填写环境变量名。双击启动时，密钥需在 Windows 用户环境变量中可用。需要工具调用或看图时，选择支持对应能力的模型。
4. 按需填写 `allowed_groups`、`allowed_users`、`ignored_users`、`owner_qq` 和 `full_access_qq`。两个允许列表留空分别表示允许所有群和私聊。机器人会保存可访问群的消息，包括没有 @ 它的发言。

```powershell
cmake --preset win64
cmake --build --preset win64
.\build\qlume.exe --check
.\start.cmd
```

`--check` 检查配置格式和必填项。实际连接状态请看日志中的「已连接」。更新源码后先停止机器人，再重新构建。启动脚本运行现有的可执行文件。

## 聊天和工具

- 私聊直接提问。群内 @ 机器人，或引用带有机器人身份的消息。回复后 25 秒内，同一人可直接发「然后呢」「继续」「为什么」「展开说说」等短追问。引用其他人或 @ 他人时不会自动续接。
- 同一群不同用户可并行提问，同一用户在同一会话内依次处理。通用工作线程数由 `worker_threads` 控制，超过 1 时另设一个私聊线程。待处理与执行中的任务合计上限 256，超过两分钟的任务停止后续处理。撤回会取消包含该消息或其引用的整轮任务，已发消息仍然可见。
- 群记录按消息 ID 去重，`group_context_max_chars` 按 Unicode 码点限制近期发言。群内短期对话和摘要按群号与发言人隔离。旧版仅有群号的记录保留在数据库中，不自动归属到个人。
- 支持图片、引用、合并转发和附件。每轮最多读取 8 张输入图片，图片下载每批最多 3 张。近两分钟内可用「上一张」「图里」等追问同一会话的最近图片。内存图片缓存合计上限 32 MiB。视频抽帧、文档解析按需使用 [Python 提取脚本](scripts/extract_tool.py)，语音尚无转写。
- 主模型按权限获得工具定义。搜索规划和重排只在检索时调用，规划器接收检索词。可用工具包括群历史、网页读取、联网搜索、仓库查询和 B 站查询。具体开关和超时见配置模板。HTTPS 使用系统证书校验。
- 模型输出 `[[split]]` 后可提前发送完整气泡。收到 QQ 成功回执后才记录已发送内容。等待回执超时会停止发后续分片，避免重复投递。

单独调试搜索时可指定结果数和深度模式，需要启用 `web_search`。

```powershell
.\build\qlume.exe --search "C++17 filesystem" --max 5 --deep
```

## 纠正长期记忆

先停止机器人。以下示例用 12345 表示用户 QQ，67890 表示群号，7 表示查询结果中的记忆 ID。省略 `--group` 时操作私聊记忆。每个修改命令只处理指定作用域中的一条事实。原始群消息、对话窗口和摘要独立保存。

```powershell
.\start.cmd stop
python scripts/memory.py 12345 --group 67890
python scripts/memory.py 12345 --group 67890 --edit 7 --text "喜欢手冲咖啡"
python scripts/memory.py 12345 --group 67890 --delete 7
```

`max_history` 按消息条数计算，一问一答占两条。超过窗口的记录在摘要和事实事务提交后才清理。失败时保留数据，后台会在后续溢出、定时检查或重启时重试。

## 验证与开发

```powershell
ctest --test-dir build --output-on-failure
python -m pip install "websockets>=14"
python tests/test_pipeline.py
```

第一条运行七组 C++ 测试。Python 集成测试使用临时目录、示例配置、模拟 OneBot 网关和本地模型，覆盖工具参数分片、回执超时、断流、并发、撤回、重启和记忆纠错。

消息调度见 [bot.cpp](src/core/bot.cpp)，上下文、附件和回执处理见 [conversation.cpp](src/conversation.cpp)，工具循环见 [agent.cpp](src/core/agent.cpp)，搜索来源见 [search_sources.cpp](src/tools/search_sources.cpp)。原项目的分阶段 C++ 教程保存在 [学习笔记](docs/learning.md)，其中早期示例使用过不同的构建与网络方案。
