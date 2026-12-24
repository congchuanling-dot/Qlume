# Qlume

Qlume 是 Windows 上的 QQ 聊天机器人。它通过 SnowLuma 的 OneBot v11 接收和发送消息，调用兼容 OpenAI Chat Completions 的模型，使用 SQLite 保存群历史与会话记忆。

已有配置可以直接沿用。启动后直接私聊，群内 @ 机器人即可。双击 [admin.cmd](admin.cmd) 打开本机管理台。分流模型、本机或远程向量、语音、绘图和 MCP 按需开启，详见 [功能、配置和验收清单](docs/operations.md)。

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

`debounce` 包含合并消息和等待同一会话空闲的时间，`queue` 是等待工作线程的时间，`prep` 包含上下文和附件准备，`model` 是模型请求耗时，`send` 包括等待 QQ 回执的时间，`total` 从本轮第一条消息到记忆写入完成。单位均为毫秒。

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

- 私聊直接提问。群内 @ 机器人，或引用带有机器人身份的消息。开启意图识别后，默认在回复后 25 秒内判断同一人的后续消息是否在接话。可以问「那另一个呢」或「预算再砍一半会怎样」。引用其他人或 @ 他人时不会自动续接。
- 同一群不同用户可并行提问，同一用户在同一会话内依次处理。说「别回了」可打断当前回答，说「重来，换个角度分析」可改问。通用工作线程数由 `worker_threads` 控制，超过 1 时另设一个私聊线程。待处理与执行中的会话槽位合计上限 256，每个会话最多排队 16 条，超过两分钟的任务停止后续处理。撤回会取消包含该消息或其引用的整轮任务，已发消息仍然可见。
- 群记录按消息 ID 去重，`group_context_max_chars` 按 Unicode 码点限制近期发言。群内短期对话和摘要按群号与发言人隔离。旧版仅有群号的记录保留在数据库中，不自动归属到个人。
- 支持图片、引用、合并转发和附件。每轮最多读取 8 张输入图片，图片下载每批最多 3 张。近两分钟内可用「上一张」「图里」等追问同一会话的最近图片。内存图片缓存合计上限 32 MiB。视频抽帧、文档解析按需使用 [Python 提取脚本](scripts/extract_tool.py)。语音先交给 SnowLuma 转码，再由语音服务识别。
- 启用统一意图识别后，先由规划模型给出检索和回复方式，再按本轮权限开放工具，搜索不会重复请求规划模型。可用工具包括群历史、网页读取、联网搜索、仓库查询和 B 站查询。具体开关和超时见配置模板。HTTPS 使用系统证书校验。
- 无工具的文字回复可按 `[[split]]` 直接发送。可能调用工具的回复会先确认模型已给出最终答案，再发送分段内容。收到 QQ 成功回执后才记录已发送内容。等待回执超时会停止发后续分片，避免重复投递。

单独调试搜索时可指定结果数和深度模式，需要启用 `web_search`。

```powershell
.\build\qlume.exe --search "C++17 filesystem" --max 5 --deep
```

## 统一意图识别

在配置中启用 `query_planner` 和 `intent_router.enabled` 后，规划模型统一判断联网、回复方式、连续追问和需要的工具。正在回答时收到新问题，会单独判断是否要打断。需要支持 JSON 输出的模型。开启前请确认可将问题和少量同会话历史发给该模型。新配置默认关闭，详见 [配置与隐私说明](docs/operations.md#阶段十二统一意图识别)。

- 「上海明天要带伞吗，讲给我听」会检索天气，再把回答合成语音。
- 「别联网，只分析这段文字」会关闭本轮外部检索。对话仍通过已配置的模型服务处理。
- 「用语音给我发个早上好」可以直接朗读。「把刚刚那句念一遍」使用同会话上一条回答。
- 总结完群消息后说「刚才那段念给我听」。发完两张图后问「第二张右上角红字是什么意思」。
- 「查一下成都明天的天气，顺便半小时后提醒我喝水」会分别处理查询和一次性提醒。依赖天气结果的条件提醒暂未支持。
- 打开 `admin.cmd` → **意图追踪**，可以对照模型建议、实际执行、权限拦截、首次送达耗时和误判标记。
- [连续对话与本机向量配置](docs/operations.md#阶段十三连续对话与记忆) 说明了轻量模型、语义记忆和打断的边界。

## 直接聊天

日常聊天沿用默认人格或群配置。群文字回复只在第一条消息中真实 @ 提问者。接着聊、问问题、让它停下来都可以直接说。

- 在群里 @ 机器人说「总结一下群聊消息」或「帮我概括最近 30 条群消息」。默认取最近 50 条，只用本群可见记录。
- 说「我眯一会儿，半小时后叫我」「刚才那个往后挪十分钟」「算了，不用喊我了」。提醒由对话模型理解，时间不清楚时会追问。一次性提醒保存在原会话，重启后继续生效。
- 在群里用 QQ 的 @ 功能选中机器人，打字说「你用语音给我发个早上好」，它会发一条语音说「早上好」。平时默认回文字，发来录音也一样。模型每轮按当下的请求选择回复方式，合成失败时回文字。
- 想用录音提问，可以先单独 @ 机器人并发送，再在同一个群里 **60 秒内** 发录音。只有你的下一条消息会接上。撤回这条 @ 或转头 @ 别人即可取消。

### 提醒怎么工作

文字和直接发来的语音都能用。聊天模型按上下文选择 `manage_reminder` 工具，程序校验时间和用户身份后写入 SQLite。模型拿到真实结果后再回复。到点直接发预先写好的短句，群内会 @ 发起人。当前支持未来 30 天内的一次性提醒。

### 复用 Grindset 的豆包语音

使用运行机器人的 Python 安装可选依赖。若已有 `websockets` 和 FFmpeg，且版本符合要求，可跳过安装。

```powershell
python -m pip install -r scripts/requirements-voice.txt
```

Qlume 会读取 `VOLC_ASR_API_KEY`，语音合成优先读 `VOLC_TTS_API_KEY`，未设置时复用识别密钥。无需启动 Grindset，也不用把密钥复制进项目。录音与朗读文本会提交给相应语音服务，可能产生费用。已有兼容模型的配置继续生效。可将 `features.media.speech_provider` 设为 `off` 关闭语音。

默认只有主人和完整授权用户能用语音。想让普通用户在私聊和群里都能发录音、听回复，可在 `config/media.local.json` 写入 `{"allow_guest_voice": true}`，再运行 `.\start.cmd restart`。这个开关只开放语音，绘图、后台和私人数据权限保持原样。该文件仅在本机生效，换机器时需重新配置。更多参数见[媒体服务](docs/operations.md#阶段九--媒体服务)。

## 自动记忆

记忆在后台按会话整理。群聊按群号和提问者分开。需要人工纠错时可以在本机维护。

### 离线维护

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
python -m pip install -r scripts/requirements-voice.txt
python tests/test_pipeline.py
```

第一条运行九组 C++ 测试。Python 集成测试使用临时目录、示例配置、模拟 OneBot 网关和本地模型，覆盖工具参数分片、回执超时、断流、并发、撤回、重启、向量回退、记忆纠错、权限、提醒追问与改期、群聊真实 @ 消息段、分开发送 @ 和录音、语音或文字的选择、自然语言群总结、豆包和兼容语音接口、图片、MCP 和后台读写。

消息调度见 [bot.cpp](src/core/bot.cpp)，上下文、附件和回执处理见 [conversation.cpp](src/conversation.cpp)，工具循环见 [agent.cpp](src/core/agent.cpp)，搜索来源见 [search_sources.cpp](src/tools/search_sources.cpp)。原项目的分阶段 C++ 教程保存在 [学习笔记](docs/learning.md)，其中早期示例使用过不同的构建与网络方案。
