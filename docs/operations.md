# Qlume 功能、配置与验收

[返回 README](../README.md) · [配置模板](../config/config.example.json) · [单测](../tests/test_features.cpp) · [本机全流程测试](../tests/test_pipeline.py)

## 第一次使用

1. 使用现有配置启动 Qlume。私聊直接说话。在群里先 @ 机器人，或引用它的消息。
2. 需要观察服务时双击 `admin.cmd`。管理台使用 Python 3.10+ 标准库，在本机随机端口打开浏览器。关闭命令窗口即停止管理台，机器人继续运行。
3. 如需开通外部能力，从模板复制需要的 `features` 子项到本机 `config/config.json`，保留原有 OneBot、AI 和白名单配置。密钥只放到运行机器人进程能读取的环境变量中。修改配置后执行 `.\build\qlume.exe --check` 和 `.\start.cmd restart`。检查只验证格式和参数，无法代替服务联调。

## 阶段五 · 追踪、分流、并发与权限

- 每轮结束后写入 `turn_traces`，保留最近 2,000 条。管理台统计最近 200 条的 P95 和错误，趋势图显示最近 40 条。性能表只记录渠道、路由、状态、耗时和工具名。聊天内容另有独立的群历史和记忆表。
- `debounce` 含会话串行等待，`queue` 是等待 Worker 的时间。`prep` 含媒体、预检索、任务规划和组装提示。首字从收到用户消息开始计时，可能包含工具轮前言。`model` 是模型耗时，`send` 是网关投递与回执等待。部分阶段重叠，以 `total` 为端到端耗时。
- 图片优先走 `features.vision`，短寒暄走 `features.fast`，其他对话用 `ai`。未配置、缺少可选密钥，或分流模型在发出首条回复前失败时回到主模型。主模型不支持图片时仍需单独配置视觉端点。
- 可重入的只读工具按 `parallel_tools` 分批运行，默认 3，范围 1 到 6。结果按调用顺序交付。相同工具和等价 JSON 参数在本轮复用。MCP 串行，同一请求不会在该轮重复执行。单批最多 8 次，整轮最多 16 次。
- 访客默认可以用当前群的历史、联网搜索和网页读取，具体取决于工具是否已配置。仓库和 B 站登录态工具需 `owner_qq` 或 `full_access_qq`。`disabled_tools` 对所有人禁用，`owner_only` 进一步限主人，`group_denied` 按群号禁止。三项都只能收紧权限，工具展示和执行各检查一次。群内授权用户的回答对全群可见，敏感工具建议限制到合适的群。

例如下面是 `features` 内可选的配置片段。模型名为示意，替换为服务实际提供的名称。

```json
{
  "fast": { "model": "your-fast-model", "timeout_ms": 8000 },
  "vision": { "model": "your-vision-model" },
  "embedding": { "model": "your-embedding-model", "timeout_ms": 2500 },
  "parallel_tools": 3,
  "followup_seconds": 25,
  "disabled_tools": [],
  "owner_only": ["reposcope"],
  "group_denied": { "12345": ["reposcope", "biliscope"] }
}
```

上述三个模型默认继承 `ai.api_base` 和 `ai.api_key_env`。改用另一服务时，显式填写对应的 `api_base` 和 `api_key_env`。扩展地址使用 HTTPS，或本机带端口的 `http://127.0.0.1`、`http://localhost`。如果服务需要鉴权，填环境变量名称，勿把密钥写入 JSON。

## 阶段六 · 对话控制

- 群里同一人在 `followup_seconds` 秒内可以直接问「那第二个呢」「为什么这么说」「换个说法」。设为 0 关闭自动追问。未开启意图识别时按短句规则续问。开启后在当前窗口内最多判断同一人三条未点名的短文本，成功送达下一轮时刷新窗口。
- 说「停一下」「别回了」会取消自己在当前会话排队中和生成中的回答。说「重来，换个角度分析」可改问。已发送的内容无法撤回，阻塞中的调用可能需要等到返回或超时。
- 群回复使用 OneBot 的 `at` 消息段，目标来自事件中提问人的 QQ 号。SnowLuma 遇到 `reply` 和 `at` 同时出现时可能重复提及，因此首条群文字回复只带 `at`，后续气泡不重复。语音使用独立的 `record` 段。
- 聊天使用后台配置的默认人格和群人格，不再按用户切换风格或主题。

## 阶段七 · 自动记忆

- 机器人自动整理对话窗口外的长期事实。人工修正使用本机 `scripts/memory.py`，旧主题仍可通过 `--topic` 离线访问。旧版风格、主题选择和笔记表保留在原库，运行时不再读写。删除记忆事实不会清理原始发言和历史摘要。
- 没有向量模型时使用本地稀疏向量。语义向量可用时，先按余弦相似度筛选，再按相关性、重要度和近期访问排序。可选 `embedding` 会把当前问题和该作用域中尚未缓存的事实发送至 `/embeddings`，每批最多 32 条事实。向量只在进程内缓存，修正或删除即失效。接口错误或向量无效时仍可本地检索。

## 阶段八 · 规划、核查和 MCP

以下两项为关闭前置意图识别时的兼容路径。

- 「帮我规划一下比较两种部署方案的步骤」 增加一次主模型规划请求。解析最多四个子目标，第一批只运行已授权的独立联网或群历史检索，后续由工具循环结合结果处理。格式不合法时回到常规问答。
- 「请核实」「帮我查证」「联网核实」开头的请求会优先搜索，查询会交给配置的搜索服务。证据包去重链接和近似摘要，统计有内容的主机数和正文数量，来源不足时要求标明。主机数不能证明报道独立性，冲突和来源准确性仍需人工核对。
- `features.mcp` 接入单个 [MCP Streamable HTTP 服务](https://modelcontextprotocol.io/specification/2025-06-18/basic/transports)，协议版本 `2025-06-18`。实现初始化、会话头、列工具和文本结果调用。支持 JSON 和请求结束时能读完的单行 SSE 数据。暂不支持 stdio、常驻事件流、分页和 OAuth 登录。
- 仅主人私聊显式使用 「用 MCP 查询北京天气」 时才向模型开放 MCP。配置 `url`、`tools`（远端工具名数组）、`api_key_env` 和 `timeout_ms`。工具列表为空时关闭。模型会根据指令生成参数，建议先只接可信只读工具，涉及写操作的工具不要加入白名单。

## 阶段九 · 媒体服务

发语音时，SnowLuma 通过 `get_record` 把 QQ 的 SILK 转成 WAV，Qlume 优先读取 `data.base64`。其他网关可返回 HTTP(S) 音频链接。只提供本地路径或原始 SILK 时无法识别。每轮最多三段。直接发来的语音转成文字后可表达提醒请求。包含引用、图片、转发或其他附件的消息不会开放提醒工具。

群里可先单独 @ 机器人，再在 60 秒内发录音或文字。等待只对同群的原发言人生效，撤回 @、转而 @ 或引用他人会取消。超时自动结束，不会单独回复空的 @。也可以直接 @ 并附上文字。

开启前置意图模型后由它选择回复方式，关闭时由聊天模型在生成答案时选择。打字和录音都默认回文字。要听语音就说「你用语音给我发个早上好」「想听你亲口跟我道个晚安」。询问语音功能、翻译带有语音请求的引文或要求打字时仍回文字。下一轮会重新判断。

关闭前置分类时，已授权且合成可用的模型可以调用 `reply_with_voice`，提供本轮原话和要说的内容。程序校验后直接合成为一条语音，不会额外调用模型分类。超过 500 字或合成失败时回退文字。录音、朗读内容和绘图提示会交给对应服务处理，可能产生费用。

#### 普通用户的语音权限

| `features.media.allow_guest` | `features.media.allow_guest_voice` | 普通用户可用的媒体功能 |
| --- | --- | --- |
| `false` | `false` | 默认只向主人和完整授权用户开放媒体服务 |
| `false` | `true` | 语音识别、语音回复、朗读本人当前会话的上一条回答 |
| `true` | 任意 | 语音及绘图，兼容旧配置 |

本机可以在 `config/media.local.json` 写入 `{"allow_guest_voice": true}`，覆盖表中第二列。文件只接受这一个布尔字段。旧配置没有 `features` 时同样有效。删除本机覆盖文件后恢复主配置，改动后运行 `.\start.cmd restart`。启动检查中的 `guest permissions` 只显示配置授权，实际服务还要看模型是否可用和后台是否暂停。

语音开关不改变用户身份、群和私聊准入、提醒归属或记忆范围。可用 `group_denied` 在指定群禁用 `reply_with_voice`，这时仍能听懂录音并用文字回答。后台暂停媒体服务会同时停止语音识别、语音合成和绘图。

### 豆包语音

`features.media.speech_provider` 默认为 `auto`。配置过 `asr_model` 或 `tts_model` 时沿用兼容接口，否则按环境变量启用豆包。也可指定 `volcengine`、`openai` 或 `off`。管理台的媒体暂停开关同时作用于语音和图片。修改环境变量后从能读取变量的终端重新启动。

- 安装 `python -m pip install -r scripts/requirements-voice.txt`。适配脚本使用 `extract.python_bin`，默认 `python`。优先使用 PATH 中的 FFmpeg，也可使用 `imageio-ffmpeg` 自带程序。无需启动面试后端。
- 识别读取 `VOLC_ASR_API_KEY`，资源 `VOLC_ASR_RESOURCE_ID` 默认 `volc.seedasr.sauc.duration`。`VOLC_ASR_ENDPOINT` 默认 `wss://openspeech.bytedance.com/api/v3/sauc/bigmodel_async`。脚本将音频统一为 16 kHz 单声道 PCM，单段最多 300 秒、10 MiB。`ASR_HARD_MAX_SECONDS` 和 `ASR_MAX_AUDIO_BYTES` 可收紧上限。
- 合成优先读取 `VOLC_TTS_API_KEY`，缺省时复用识别密钥。`VOLC_TTS_RESOURCE_ID` 默认 `seed-tts-2.0`，`VOLC_TTS_SPEAKER` 默认 `zh_female_vv_uranus_bigtts`，`VOLC_TTS_ENDPOINT` 默认 `https://openspeech.bytedance.com/api/v3/tts/unidirectional/sse`。只发送完整合成的 24 kHz WAV。语音问答超过 500 字时回退文字。
- 可用 `ASR_ENABLED=false` 或 `TTS_ENABLED=false` 单独关闭。识别与合成需要各自的服务授权。管理台展示配置状态，未检查供应商的额度与授权。

### 兼容接口和图片

`features.media.api_base` 与 `api_key_env` 独立配置。`asr_model` 使用 `/audio/transcriptions`，`tts_model` 和 `voice` 使用 `/audio/speech`。说「帮我画一张雪中的松树」时，`image_model` 使用 `/images/generations`，服务需支持 `response_format=b64_json`。图片大小受 `max_image_bytes` 限制。

## 阶段十 · 本机管理台

`admin.cmd` 自动打开本机链接。若需要手动访问，用 `.\admin.cmd --no-open`，从控制台复制完整链接。每次启动生成独立随机凭证，链接等同管理权限，请勿分享。不开公网监听。管理台会显示提醒内容和用户号。

服务管理中的开关用于暂停和恢复能力，写入 SQLite，下一轮生效。恢复后仍受配置、权限和密钥限制。管理台可以取消待发提醒。后台与机器人可以独立重启，修改配置后需要分别重启。暂停提醒期间到期的任务会在恢复后补发。

## 阶段十一 · 提醒与群聊总结

对话模型结合当前发言和同一会话的上下文判断提醒意图，使用 `manage_reminder` 工具。开启前置分类后，仅在识别为提醒的直接请求中开放该工具。模型需要支持工具调用，工具权限和暂停状态可在管理台查看。`turn_traces.tools` 可以核对是否真正调用过提醒工具。

- 可以说「我眯一会，半小时后敲我一下」或「明天早上八点叫我出门」。如果它追问「几点叫你？」，直接补「八点一刻吧」就行。群里同一人可在 `followup_seconds` 窗口内补一句，不用再次 @。
- 说「还有什么事要提醒我」「刚才那个往后挪十分钟」「出门那条不用了」即可查询、改期、取消。改动前工具先查当前用户在本会话里的待发项。编号只用于内部匹配。有歧义时应先问清楚。
- 每轮最多改动一条，每人最多 20 条待发。仅支持未来 30 天内的一次性提醒，使用运行机器的本地时区。模型可能理解错时间或意图，留意确认消息中的时间。管理台可以核对实际到期时间或取消任务。
- 用户原话、群号、用户号和时间由程序复核。提醒工具不与检索、MCP 等其他工具混用。确认和到点文案由模型生成，到点直接投递已保存的纯文本，群里只 @ 发起人。模型确认环节出错时会依据实际操作结果回退。
- 重启后保留待发提醒。投递前复核准入，回执失败或投递期间异常退出的记录标为待确认，避免重发。已发送或已取消记录在到期七天后清理。

- 在群里 @ 机器人说「总结一下群聊消息」，默认取最近 50 条。说「帮我概括最近 30 条群消息」可指定范围，条数范围 1 到 200，输入最多 18,000 字节。只读取本群数据库中已有内容，过滤已屏蔽用户、机器人和命令。停用群历史工具时一并停用。回填尚未结束时可能缺失旧记录。

## 验收范围

`ctest --test-dir build --output-on-failure` 跑九组 C++ 测试。`python -X utf8 tests/test_pipeline.py` 启动独立的程序、WebSocket 网关、模拟 HTTP 服务和临时数据库，真实执行启动、错误配置保护、重启与停止。该测试不会给真实联系人发消息，也不会评估真实模型的语义质量、语音音质或绘图效果。接入服务后应使用本人私聊做一次媒体及工具验收。

## 阶段十二统一意图识别

### 启用

复制 [配置模板](../config/config.example.json) 的 `intent_router` 段，在本机配置中开启。老安装也可新建 `config/intent.local.json`，直接写入下面的对象。该文件只覆盖以下七个字段，不进 Git。它和主配置在同一目录，优先级更高。修改后重启 Qlume 及管理台。

```json
{
  "enabled": true,
  "timeout_ms": 1500,
  "cold_timeout_ms": 0,
  "history_turns": 2,
  "fast_chat": false,
  "local_embedding": false,
  "disable_thinking": false
}
```

同时配置并启用 `query_planner`。使用其模型、地址和专用密钥环境变量，要求兼容 Chat Completions 的 JSON 输出。仅接受 HTTPS 或本机回环 HTTP。仅在服务支持 `thinking.type=disabled` 时开启 `disable_thinking`。分类独立于主模型的工具调用。`.\build\qlume.exe --check` 的 `ready` 仅表示本地配置、密钥与 [提示文件](../config/intent_prompt.md) 就绪。

- `history_turns` 范围 0 到 5。每条历史最多 640 字节。0 表示只发当前问题。分类器接收本轮文本或语音转写、同一会话的最近用户和助手文本、群聊与附件标志、日期。不会附带群聊全量记录、工具结果、图片原件、昵称或账号字段。用户自行写入文本的个人信息仍可能随问题送往模型。每次分类可能产生费用。
- `timeout_ms` 范围 1000 到 10000。首次请求和闲置 60 秒后的第一条可单独设置 `cold_timeout_ms`，0 表示沿用普通超时，非零时应介于普通超时与 10000 毫秒之间。普通提问分类一次，回答期间的改口会额外请求一次控制判断。超时、缺密钥、格式错误、低置信度或后台暂停时，按普通文本处理，不发起搜索、朗读或执行工具。撤回或取消后丢弃迟到的结果。关闭配置中的 `enabled` 则回到旧版工具流程。
- 群聊在原有授权和时间窗内工作。同群同人的未点名纯文本每次最多 1024 字节，每个窗口最多判断三条。模型必须判断对方在和机器人说话、确认是追问且置信度至少 0.8 才回复。明确 @、引用、单独 @ 后补发的消息和提醒补充有各自的触发机制。停止与撤回在本地立即处理。

### 一轮消息如何执行

1. 合并消息，先转写录音。模型输出 [固定格式](../include/qlume/core/intent_plan.hpp)。只接受枚举、合法数值和当前用户原话。常规置信度低于 0.65 时降级，分数是模型自评。
2. `required` 先用精简查询词检索一次，最多携带两条互补检索词，遵守 `query_planner.max_queries`。结果提供给主模型后关闭本轮重复检索。`optional` 允许主模型按需调用。`none` 不开放网页搜索。`forbidden` 额外阻止网页读取、仓库、B 站与 MCP 工具。这里的禁止联网指外部资料检索，模型和语音服务仍需网络。用户明确发起的命令行 `--search` 仍按原目的执行。
3. 根据意图收紧工具范围。群总结只使用授权的本群记录。规划可带最多四个子目标，不直接执行模型返回的任意命令。提醒由原工具校验当前用户、原文、时间和实际执行结果。绘图和语音仍受媒体权限限制，MCP 仍限主人私聊。表情、语气和长度由当轮提示控制。
4. `text` 默认文字，`voice` 生成口语答案，`read` 直接朗读原文台词，`replay` 朗读同会话上一条已保存的回答。后两种路径可跳过主模型。语音回执不明确时不重复发送。合成失败或超过 500 字则回退文字。

### 观察与复测

管理台的「意图追踪」显示最近 200 条请求中的决策、实际回复、工具调用和耗时。通过请求编号对照「请求追踪」。标记误判只供本机复核，不自动训练模型。`intent_traces` 随性能记录保留最近 2000 条，不写原问题、查询词、账号或密钥。原有消息库和记忆的存储规则不变。分类耗时单独计量，并计入准备耗时。总时间包含额外模型调用、等待用户补发和网关回执。

```powershell
ctest --test-dir build --output-on-failure
python -X utf8 tests/test_pipeline.py
python -X utf8 tests/eval_intent.py
# 显式调用规划模型，按合成语料的条数计费。可加 --limit 10 做小样本检查。
python -X utf8 tests/eval_intent.py --live --workers 2
```

离线流程在临时目录启动模拟网关，覆盖关闭、开启、暂停、异常降级和重启。真实模型评测只读取 [合成用例](../tests/intent_cases.json)，不连接 QQ，不执行真实搜索或媒体工具。查看 `build/intent-eval.json` 核对每条期望与实际输出。模型结果可能随时间和网络变化，命中率只描述该套语料。

## 阶段十三连续对话与记忆

### 聊天与打断

- 先在群里 @ 机器人请它比较两个方案，回答后接着问「换成预算一千块呢」。同一个人中间对群友说一句话，模型判定为无关时不接话，剩余候选次数仍有效。引用或 @ 别人不触发自动追问。`features.followup_seconds` 设为 0 可关闭未点名的语义续接。
- 正在回答时，同一人可以补充限制、改问或让它先等等。新消息稳定 90 毫秒后，控制线程只提交原问题末尾最多 800 字节、新消息及必要标志。只有明确指向机器人、原文匹配且置信度至少 0.85 时才中止旧回答。普通提问继续排队。正在写提醒或执行 MCP 的请求不会因补充被合并重跑。取消不会撤销已成功写入的操作，也不能收回已经发出的消息。
- 发来多张图片后可问「第二张右上角红字是什么意思」。模型选择上一批的一张或整批，程序按会话取图。明确引用的新消息优先处理。找不到旧图时会请你重发。
- 「刚才那段念给我听」优先使用同一会话已送达的回答。群总结和回听仅短暂保存在进程内，最多两分钟，重启后清空。不会把群总结作为长期事实录入。历史窗口中的普通对话仍可回听。
- 区分「查查手机为什么不能联网」与「别联网，只分析这段话」。只有模型分别定位了故障、转述或被撤销的限制以及当前独立的查询请求，程序才会排除那一处歧义。其余禁令和隐私检查继续生效。明确停止、撤回、权限、消息大小、时间、工具参数以及结果校验始终由程序处理。

### 同一句话要求查询和提醒

明确提问时可以说「查成都天气，半小时后叫我喝水」。这是一次公开查询和一条独立的本人提醒。只有原文中能定位提醒子句且模型置信度至少 0.85 才进入此流程。提醒模型只检查当前用户的完整原话与子句，不能读网页结果、群历史或记忆。两次摘录都必须出自原文且互相包含。随后只允许调用一次 `create`，提醒回执与查询回答分开生成。引用、附件、未点名的群内追问不走组合流程。

依赖查询结果的条件提醒、批量任务和循环提醒暂未支持。只有收到明确的成功回执才算设好。遇到中途打断或回执不明，可以问「我还有什么提醒」核对。

### 轻量路由与本机向量

`config/intent.local.json` 中的两个选项都需要开启统一意图识别。模板默认关闭，调整后运行 `.\build\qlume.exe --check` 并重启 Qlume。检查结果只表示选项值与本机配置状态。

| 选项 | 开启后的行为 |
|---|---|
| `fast_chat` | 未单独配置 `features.fast` 时，闲聊和简单问答可以复用分类模型。只发送当前问题和按 `history_turns` 限制的短历史，不额外附加其他群友的发言或长期事实。首条回复发出前失败会尝试主模型。会产生回答模型调用费用。 |
| `local_embedding` | 优先调用 [本机向量脚本](../scripts/local_embedding.py)。不向远程向量接口提交数据。脚本超时、缺少文件或向量无效时回退本机词项检索。选中的相关事实仍会进入聊天模型的上下文。 |

仅在模型认为需要个人事实时召回长期记忆。按用户、群聊或私聊、主题隔离。每批最多编码 32 条尚未缓存的事实和本轮问题。有可比较的语义向量时，余弦相似度至少 0.46 才考虑使用。成功回复后才增加命中次数。后台「记忆语义向量」可暂停本机与远程向量模型。

**在新电脑部署本机向量**

在项目根目录执行，选用与 `extract.python_bin` 一致的 Python 环境。依赖和模型保存在 Git 忽略的 `build/embedding`，删除整个 `build` 后需要重新准备。下面会访问软件包仓库和模型仓库，机器人运行时不自动下载。

```powershell
python -m pip install --only-binary=:all: --target build/embedding/packages numpy onnxruntime tokenizers==0.22.2
$path = "build/embedding/bge-small-zh-v1.5"
New-Item -ItemType Directory -Force -Path $path
$base = "https://huggingface.co/Xenova/bge-small-zh-v1.5/resolve/75c43b069aac4d136ba6bc1122f995fedcfd2781"
Invoke-WebRequest -Uri "$base/tokenizer.json" -OutFile "$path/tokenizer.json"
Invoke-WebRequest -Uri "$base/onnx/model_quantized.onnx" -OutFile "$path/model_quantized.onnx"
Get-ChildItem -File -LiteralPath $path | Get-FileHash -Algorithm SHA256
python -X utf8 tests/test_local_embedding.py
```

| 文件 | SHA-256 |
|---|---|
| `model_quantized.onnx` | `15b717c382bcb518ba457b93ea6850ede7f4f1cd8937454aa06972366cd19bcc` |
| `tokenizer.json` | `48cea5d44424912a6fd1ea647bf4fe50b55ab8b1e5879c3275f80e339e8fae26` |

### 复核与回归

「意图追踪」里可对照模型原始建议、最终决策、改写原因、追问对象和首次送达耗时。`routing_detail` 仅保存这些枚举、标志和耗时。与主追踪表按同一请求编号清理，兼容升级前的记录。

`python -X utf8 tests/test_pipeline.py` 使用模拟网关及服务，验证消息、撤回、打断、提醒、搜索、回听、权限和后台。`python -X utf8 tests/eval_intent.py --live --workers 2 --category dialogue` 仅评测新增的对话场景。去掉 `--category dialogue` 可跑完整语料。真实模型评测会产生调用费用，耗时衡量的是分类请求，不含完整回答和 QQ 投递。
