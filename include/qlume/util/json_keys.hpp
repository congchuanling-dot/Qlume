#pragma once

// JSON 字段名统一常量：避免手写字符串拼错后静默返回默认值。
// 仅用于 JSON key 位置；字段取值（如 "group"/"text"）仍按语义保留字面量。

namespace qlume {

// OneBot v11 协议字段
namespace onebot_keys {
inline constexpr char kAction[] = "action";
inline constexpr char kParams[] = "params";
inline constexpr char kEcho[] = "echo";
inline constexpr char kStatus[] = "status";
inline constexpr char kRetcode[] = "retcode";
inline constexpr char kWording[] = "wording";
inline constexpr char kData[] = "data";

inline constexpr char kPostType[] = "post_type";
inline constexpr char kMessageType[] = "message_type";
inline constexpr char kGroupId[] = "group_id";
inline constexpr char kUserId[] = "user_id";
inline constexpr char kSelfId[] = "self_id";
inline constexpr char kMessageId[] = "message_id";
inline constexpr char kRealId[] = "real_id";
inline constexpr char kTime[] = "time";
inline constexpr char kMessageSeq[] = "message_seq";
inline constexpr char kGroupName[] = "group_name";
inline constexpr char kSender[] = "sender";
inline constexpr char kNickname[] = "nickname";
inline constexpr char kCard[] = "card";
inline constexpr char kRole[] = "role";
inline constexpr char kTitle[] = "title";
inline constexpr char kMessage[] = "message";
inline constexpr char kRawMessage[] = "raw_message";
inline constexpr char kMessages[] = "messages";
inline constexpr char kCount[] = "count";
inline constexpr char kReverseOrder[] = "reverse_order";

inline constexpr char kType[] = "type";
inline constexpr char kSegmentData[] = "data";
inline constexpr char kText[] = "text";
inline constexpr char kQq[] = "qq";
inline constexpr char kName[] = "name";
inline constexpr char kUrl[] = "url";
inline constexpr char kFile[] = "file";
inline constexpr char kId[] = "id";
inline constexpr char kBase64[] = "base64";
inline constexpr char kOutFormat[] = "out_format";
}  // namespace onebot_keys

// 大模型 OpenAI 兼容接口字段
namespace ai_keys {
inline constexpr char kUsage[] = "usage";
inline constexpr char kInputTokens[] = "prompt_tokens";
inline constexpr char kOutputTokens[] = "completion_tokens";
inline constexpr char kStreamOptions[] = "stream_options";
inline constexpr char kIncludeUsage[] = "include_usage";
inline constexpr char kFinishReason[] = "finish_reason";
inline constexpr char kIndex[] = "index";
inline constexpr char kModel[] = "model";
inline constexpr char kStream[] = "stream";
inline constexpr char kWebSearchOptions[] = "web_search_options";
inline constexpr char kMessages[] = "messages";
inline constexpr char kRole[] = "role";
inline constexpr char kContent[] = "content";
inline constexpr char kType[] = "type";
inline constexpr char kText[] = "text";
inline constexpr char kImageUrl[] = "image_url";
inline constexpr char kUrl[] = "url";
inline constexpr char kChoices[] = "choices";
inline constexpr char kDelta[] = "delta";
inline constexpr char kMessage[] = "message";
// Tool Calling 字段
inline constexpr char kTools[] = "tools";
inline constexpr char kToolCalls[] = "tool_calls";
inline constexpr char kToolCallId[] = "tool_call_id";
inline constexpr char kFunction[] = "function";
inline constexpr char kName[] = "name";
inline constexpr char kDescriptionKey[] = "description";
inline constexpr char kParameters[] = "parameters";
inline constexpr char kArguments[] = "arguments";
inline constexpr char kId[] = "id";
inline constexpr char kTemperature[] = "temperature";
inline constexpr char kMaxTokens[] = "max_tokens";
inline constexpr char kResponseFormat[] = "response_format";
}  // namespace ai_keys

// 搜索规划器 / 重排器输出 JSON 字段
namespace planner_keys {
inline constexpr char kNeedSearch[] = "need_search";
inline constexpr char kConfidence[] = "confidence";
inline constexpr char kIntent[] = "intent";
inline constexpr char kSubject[] = "subject";
inline constexpr char kLanguage[] = "language";
inline constexpr char kFreshnessRequired[] = "freshness_required";
inline constexpr char kQueries[] = "queries";
inline constexpr char kQ[] = "q";
inline constexpr char kPurpose[] = "purpose";
inline constexpr char kLang[] = "lang";
inline constexpr char kKeywords[] = "keywords";
inline constexpr char kScores[] = "scores";
inline constexpr char kScore[] = "score";
}  // namespace planner_keys

// 联网搜索请求/响应字段
namespace search_keys {
inline constexpr char kQuery[] = "query";
inline constexpr char kMaxResults[] = "max_results";
inline constexpr char kResults[] = "results";
inline constexpr char kResult[] = "result";   // Bilibili 搜索接口返回的数组字段名
inline constexpr char kTitle[] = "title";
inline constexpr char kUrl[] = "url";
inline constexpr char kContent[] = "content";
inline constexpr char kSnippet[] = "snippet";
inline constexpr char kDescription[] = "description";
inline constexpr char kWeb[] = "web";
inline constexpr char kPublishedDate[] = "publishedDate";
inline constexpr char kEngine[] = "engine";
inline constexpr char kDeep[] = "deep";
inline constexpr char kLimit[] = "limit";
inline constexpr char kDays[] = "days";
inline constexpr char kDepth[] = "depth";
inline constexpr char kUserId[] = "user_id";
inline constexpr char kRepository[] = "repository";
inline constexpr char kCommand[] = "command";
inline constexpr char kPath[] = "path";
inline constexpr char kStart[] = "start";
inline constexpr char kEnd[] = "end";
inline constexpr char kType[] = "type";
inline constexpr char kPage[] = "page";
inline constexpr char kDay[] = "day";
inline constexpr char kSubtitle[] = "subtitle";
inline constexpr char kComments[] = "comments";
inline constexpr char kAi[] = "ai";
inline constexpr char kRelated[] = "related";
inline constexpr char kTarget[] = "target";
inline constexpr char kMax[] = "max";
inline constexpr char kData[] = "data";
inline constexpr char kCode[] = "code";
inline constexpr char kArcurl[] = "arcurl";
inline constexpr char kPubdate[] = "pubdate";
inline constexpr char kAuthor[] = "author";
inline constexpr char kDetailText[] = "detail_text";
inline constexpr char kWord[] = "word";
inline constexpr char kCards[] = "cards";
inline constexpr char kContentKey[] = "content";
inline constexpr char kExcerpt[] = "excerpt";
}  // namespace search_keys

// 记忆持久化（sessions.json / memory.json）字段
namespace memory_keys {
inline constexpr char kSummary[] = "summary";
inline constexpr char kHistory[] = "history";
inline constexpr char kRole[] = "role";
inline constexpr char kContent[] = "content";
inline constexpr char kId[] = "id";
inline constexpr char kCategory[] = "category";
inline constexpr char kKeywords[] = "keywords";
inline constexpr char kImportance[] = "importance";
inline constexpr char kHitCount[] = "hit_count";
inline constexpr char kCreatedAt[] = "created_at";
inline constexpr char kUpdatedAt[] = "updated_at";
inline constexpr char kLastAccessedAt[] = "last_accessed_at";
// 长期记忆巩固（LLM 输出 JSON）字段
inline constexpr char kAdd[] = "add";
inline constexpr char kUpdate[] = "update";
inline constexpr char kDelete[] = "delete";
}  // namespace memory_keys

// 配置（config.json）字段
namespace config_keys {
inline constexpr char kChatTopics[] = "chat_topics";
inline constexpr char kChatAlias[] = "chat_alias";
inline constexpr char kChatCooldown[] = "chat_cooldown_seconds";
inline constexpr char kChatLimit[] = "chat_daily_limit";
inline constexpr char kReportUsage[] = "report_usage";
inline constexpr char kOnebot[] = "onebot";
inline constexpr char kWsUrl[] = "ws_url";
inline constexpr char kAccessToken[] = "access_token";
inline constexpr char kHttpUrl[] = "http_url";
inline constexpr char kHttpAccessToken[] = "http_access_token";
inline constexpr char kAi[] = "ai";
inline constexpr char kApiBase[] = "api_base";
inline constexpr char kApiKeyEnv[] = "api_key_env";
inline constexpr char kModel[] = "model";
inline constexpr char kMaxRetries[] = "max_retries";
inline constexpr char kDebounceMs[] = "debounce_ms";
inline constexpr char kDebounceMaxMs[] = "debounce_max_ms";
inline constexpr char kSplitChars[] = "split_chars";
inline constexpr char kMaxBubbles[] = "max_bubbles";
inline constexpr char kBubbleSoftChars[] = "bubble_soft_chars";
inline constexpr char kWorkerThreads[] = "worker_threads";
inline constexpr char kHeartbeatTimeoutMs[] = "heartbeat_timeout_ms";
inline constexpr char kMaxHistory[] = "max_history";
inline constexpr char kGroupContextLimit[] = "group_context_limit";
inline constexpr char kGroupContextMaxChars[] = "group_context_max_chars";
inline constexpr char kIncompleteWaitMs[] = "incomplete_wait_ms";
inline constexpr char kIncompleteMaxWaitMs[] = "incomplete_max_wait_ms";
inline constexpr char kDebounceTypingExtendMs[] = "debounce_typing_extend_ms";
inline constexpr char kDebounceTypingMaxMs[] = "debounce_typing_max_ms";
inline constexpr char kStickersDir[] = "stickers_dir";
inline constexpr char kLocalImageDirs[] = "local_image_dirs";
inline constexpr char kMaxImageBytes[] = "max_image_bytes";
inline constexpr char kGroups[] = "groups";
inline constexpr char kContextEnabled[] = "context_enabled";
inline constexpr char kContextLimit[] = "context_limit";
inline constexpr char kContextMaxChars[] = "context_max_chars";
inline constexpr char kLoopGuardEnabled[] = "loop_guard_enabled";
inline constexpr char kLoopGuardWindowSecs[] = "loop_guard_window_secs";
inline constexpr char kLoopGuardMaxTriggers[] = "loop_guard_max_triggers";
inline constexpr char kLoopGuardMaxQuoteOnly[] = "loop_guard_max_quote_only";
inline constexpr char kLoopGuardCooldownSecs[] = "loop_guard_cooldown_secs";
inline constexpr char kExtract[] = "extract";
inline constexpr char kPythonBin[] = "python_bin";
inline constexpr char kScriptPath[] = "script_path";
inline constexpr char kMaxDocChars[] = "max_doc_chars";
inline constexpr char kMaxFrames[] = "max_frames";
inline constexpr char kMaxMediaBytes[] = "max_media_bytes";
inline constexpr char kUserContextBeforeCount[] = "user_context_before_count";
inline constexpr char kUserContextBeforeSeconds[] = "user_context_before_seconds";
inline constexpr char kGroupHistoryBackfillCount[] = "group_history_backfill_count";
inline constexpr char kDbPath[] = "db_path";
inline constexpr char kPersonaPath[] = "persona_path";
inline constexpr char kDataDir[] = "data_dir";
inline constexpr char kSendTimeoutMs[] = "send_timeout_ms";
inline constexpr char kBubbleIntervalMs[] = "bubble_interval_ms";
inline constexpr char kShutdownWaitMs[] = "shutdown_wait_ms";
inline constexpr char kAgentMaxToolRounds[] = "agent_max_tool_rounds";
inline constexpr char kOwnerQq[] = "owner_qq";
inline constexpr char kFullAccessQq[] = "full_access_qq";
inline constexpr char kAllowedGroups[] = "allowed_groups";
inline constexpr char kAllowedUsers[] = "allowed_users";
inline constexpr char kIgnoredUsers[] = "ignored_users";
inline constexpr char kIntentRouter[] = "intent_router";
inline constexpr char kColdTimeoutMs[] = "cold_timeout_ms";
inline constexpr char kHistoryTurns[] = "history_turns";
inline constexpr char kDisableThinking[] = "disable_thinking";
inline constexpr char kQueryPlanner[] = "query_planner";
inline constexpr char kRerank[] = "rerank";
inline constexpr char kEvidence[] = "evidence";
inline constexpr char kMaxTokens[] = "max_tokens";
inline constexpr char kMaxQueries[] = "max_queries";
inline constexpr char kMaxCandidates[] = "max_candidates";
inline constexpr char kWebSearch[] = "web_search";
inline constexpr char kEnabled[] = "enabled";
inline constexpr char kProvider[] = "provider";
inline constexpr char kMaxResults[] = "max_results";
inline constexpr char kTimeoutMs[] = "timeout_ms";
inline constexpr char kSearchDeadlineMs[] = "search_deadline_ms";
inline constexpr char kSearchExtendMs[] = "search_extend_ms";
inline constexpr char kDeepFetchPages[] = "deep_fetch_pages";
inline constexpr char kDeepFetchTimeoutMs[] = "deep_fetch_timeout_ms";
inline constexpr char kDeepFetchMaxChars[] = "deep_fetch_max_chars";
inline constexpr char kCacheTtlSeconds[] = "cache_ttl_seconds";
inline constexpr char kSourceFailureThreshold[] = "source_failure_threshold";
inline constexpr char kSourceCooldownSeconds[] = "source_cooldown_seconds";
inline constexpr char kEnableBilibili[] = "enable_bilibili";
inline constexpr char kEnableHotLists[] = "enable_hot_lists";
inline constexpr char kHotListTimeoutMs[] = "hot_list_timeout_ms";
inline constexpr char kFetchUrl[] = "fetch_url";
inline constexpr char kMaxBytes[] = "max_bytes";
inline constexpr char kMaxChars[] = "max_chars";
inline constexpr char kMaxRedirects[] = "max_redirects";
inline constexpr char kReposcope[] = "reposcope";
inline constexpr char kRepos[] = "repos";
inline constexpr char kDefaultRepo[] = "default_repo";
inline constexpr char kMaxOutputBytes[] = "max_output_bytes";
inline constexpr char kBiliscope[] = "biliscope";
inline constexpr char kBiliBin[] = "bili_bin";
inline constexpr char kFeatures[] = "features";
inline constexpr char kFast[] = "fast";
inline constexpr char kVision[] = "vision";
inline constexpr char kParallelTools[] = "parallel_tools";
inline constexpr char kFollowupSeconds[] = "followup_seconds";
inline constexpr char kDisabledTools[] = "disabled_tools";
inline constexpr char kOwnerOnly[] = "owner_only";
inline constexpr char kGroupDenied[] = "group_denied";
inline constexpr char kMedia[] = "media";
inline constexpr char kMcp[] = "mcp";
inline constexpr char kSpeechProvider[] = "speech_provider";
inline constexpr char kAsrModel[] = "asr_model";
inline constexpr char kTtsModel[] = "tts_model";
inline constexpr char kImageModel[] = "image_model";
inline constexpr char kVoice[] = "voice";
inline constexpr char kAllowGuest[] = "allow_guest";
inline constexpr char kAllowGuestVoice[] = "allow_guest_voice";
inline constexpr char kTools[] = "tools";
inline constexpr char kUrl[] = "url";
inline constexpr char kEmbedding[] = "embedding";
inline constexpr char kLocalEmbedding[] = "local_embedding";
inline constexpr char kFastChat[] = "fast_chat";
}  // namespace config_keys

namespace intent_keys {
inline constexpr char kDraft[] = "draft";
inline constexpr char kTarget[] = "target";
inline constexpr char kControl[] = "control";
inline constexpr char kActive[] = "active";
inline constexpr char kAwaiting[] = "awaiting";
inline constexpr char kImageRef[] = "image_ref";
inline constexpr char kRecentImages[] = "recent_images";
inline constexpr char kNetworkSubject[] = "network_subject";
inline constexpr char kReminderSource[] = "reminder_source";
inline constexpr char kQuoted[] = "quoted";
inline constexpr char kAudio[] = "audio";
inline constexpr char kPreviousType[] = "previous_type";
inline constexpr char kLightweight[] = "lightweight";

inline constexpr char kTopic[] = "topic";
inline constexpr char kVariants[] = "variants";
inline constexpr char kSteps[] = "steps";
inline constexpr char kIntent[] = "intent";
inline constexpr char kSearch[] = "search";
inline constexpr char kQuery[] = "query";
inline constexpr char kDeep[] = "deep";
inline constexpr char kReply[] = "reply";
inline constexpr char kQuote[] = "quote";
inline constexpr char kSource[] = "source";
inline constexpr char kCount[] = "count";
inline constexpr char kFollowup[] = "followup";
inline constexpr char kEmotion[] = "emotion";
inline constexpr char kLength[] = "length";
inline constexpr char kConfidence[] = "confidence";
inline constexpr char kMemory[] = "memory";
inline constexpr char kCurrent[] = "current";
inline constexpr char kHistory[] = "history";
inline constexpr char kGroup[] = "group";
inline constexpr char kMedia[] = "media";
inline constexpr char kCandidate[] = "candidate";
inline constexpr char kDate[] = "date";
inline constexpr char kThinking[] = "thinking";
}  // namespace intent_keys

namespace voice_keys {
inline constexpr char kType[] = "type";
inline constexpr char kProperties[] = "properties";
inline constexpr char kRequired[] = "required";
inline constexpr char kDescription[] = "description";
inline constexpr char kExtra[] = "additionalProperties";
inline constexpr char kSource[] = "source";
inline constexpr char kText[] = "text";
}  // namespace voice_keys

namespace reminder_keys {
inline constexpr char kRepeat[] = "repeat";
inline constexpr char kAction[] = "action";
inline constexpr char kSource[] = "source";
inline constexpr char kSeconds[] = "delay_seconds";
inline constexpr char kShift[] = "shift_seconds";
inline constexpr char kAt[] = "local_time";
inline constexpr char kTask[] = "task";
inline constexpr char kNotification[] = "notification";
inline constexpr char kId[] = "id";
inline constexpr char kType[] = "type";
inline constexpr char kDescription[] = "description";
inline constexpr char kEnum[] = "enum";
inline constexpr char kProperties[] = "properties";
inline constexpr char kRequired[] = "required";
inline constexpr char kExtra[] = "additionalProperties";
inline constexpr char kMinimum[] = "minimum";
inline constexpr char kMaximum[] = "maximum";
}  // namespace reminder_keys

namespace extension_keys {
inline constexpr char kJsonrpc[] = "jsonrpc";
inline constexpr char kMethod[] = "method";
inline constexpr char kParams[] = "params";
inline constexpr char kId[] = "id";
inline constexpr char kResult[] = "result";
inline constexpr char kName[] = "name";
inline constexpr char kArguments[] = "arguments";
inline constexpr char kProtocolVersion[] = "protocolVersion";
inline constexpr char kCapabilities[] = "capabilities";
inline constexpr char kClientInfo[] = "clientInfo";
inline constexpr char kVersion[] = "version";
inline constexpr char kTools[] = "tools";
inline constexpr char kDescription[] = "description";
inline constexpr char kInputSchema[] = "inputSchema";
inline constexpr char kContent[] = "content";
inline constexpr char kText[] = "text";
inline constexpr char kIsError[] = "isError";
inline constexpr char kVoice[] = "voice";
inline constexpr char kInput[] = "input";
inline constexpr char kResponseFormat[] = "response_format";
inline constexpr char kPrompt[] = "prompt";
inline constexpr char kData[] = "data";
inline constexpr char kB64Json[] = "b64_json";
inline constexpr char kModel[] = "model";
inline constexpr char kEmbedding[] = "embedding";
inline constexpr char kIndex[] = "index";
inline constexpr char kSteps[] = "steps";
inline constexpr char kGoal[] = "goal";
inline constexpr char kTool[] = "tool";
}  // namespace extension_keys

}  // namespace qlume
