#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace qlume {

struct OnebotConfig {
    std::string ws_url;
    std::string access_token;
    std::string http_url;          // OneBot HTTP API 地址（下载图片 get_image 用）
    std::string http_access_token; // HTTP API 的 accessToken（与 WS token 可能不同）
};

struct AiConfig {
    std::string api_base;
    std::string api_key_env;
    std::string model;
    int timeout_ms = 60000;   // 单次读写超时（毫秒）
    int max_retries = 2;      // 网络错误/429/5xx 时的重试次数
};

// 搜索规划器配置：用快速大模型做语义意图识别 + 子查询改写（取代关键词路由）
struct QueryPlannerConfig {
    bool enabled = false;
    std::string api_base = "https://api.deepseek.com/v1";
    std::string api_key_env = "DEEPSEEK_API_KEY";
    std::string model = "deepseek-flash";
    int timeout_ms = 3000;
    int max_tokens = 500;
    int max_queries = 3;
    int cache_ttl_seconds = 300;
};

// 语义重排配置：对候选结果做相关性重打分（失败/超时自动退回 BM25 顺序）
struct RerankConfig {
    bool enabled = false;
    std::string api_base = "https://api.deepseek.com/v1";
    std::string api_key_env = "DEEPSEEK_API_KEY";
    std::string model = "deepseek-flash";
    int timeout_ms = 1200;
    int max_candidates = 8;
};

// 证据包注入配置
struct EvidenceConfig {
    int max_chars = 4500;
};

// 联网搜索工具配置（Agent Tool 模式，不再依赖模型厂商的 web_search_options）
struct WebSearchConfig {
    bool enabled = false;
    std::string provider = "tavily";   // tavily / brave / searxng / fusion / bing / so
                                       // fusion：SearXNG(api_base) + 360/Bing/B站/热榜 并发多源融合
                                       // bing/so 遇中文查询同样走内置多源融合
    std::string api_base;              // 空则使用 provider 默认地址；searxng/fusion 填本地服务地址
    std::string api_key_env = "TAVILY_API_KEY";
    int max_results = 5;
    int timeout_ms = 6000;             // tavily/brave 单请求超时；fusion 下受检索截止时间约束
    int search_deadline_ms = 1100;     // fusion 检索阶段硬截止（毫秒）
    int search_extend_ms = 500;        // 结果不足 3 条时的延长等待（快路径，毫秒）
    int deep_fetch_pages = 2;          // 深度抓取正文的结果条数（上限 3），0 关闭
    int deep_fetch_timeout_ms = 800;   // 单页正文抓取硬超时（毫秒）
    int deep_fetch_max_chars = 1000;   // 单页正文节选最大字符数（字节上限）
    int cache_ttl_seconds = 300;       // 搜索结果缓存时长（秒）
    int source_failure_threshold = 3;  // 单源连续失败多少次触发熔断
    int source_cooldown_seconds = 120; // 熔断冷却时长（秒）
    bool enable_bilibili = true;       // 融合模式启用 B 站原生搜索源
    bool enable_hot_lists = true;      // 评价/新闻意图启用知乎/百度热榜补充
    int hot_list_timeout_ms = 500;     // 热榜请求超时（毫秒）
};

// fetch_url 安全网页抓取配置
struct FetchUrlConfig {
    int timeout_ms = 20000;
    int max_bytes = 6 * 1024 * 1024;
    int max_chars = 12000;
    int max_redirects = 5;
};

// reposcope 只读 Git 仓库查询配置：repo_id -> 本地仓库根目录
struct ReposcopeConfig {
    bool enabled = false;
    std::string default_repo;                     // 未传 repo 时使用的 id
    std::map<std::string, std::string> repos;     // 允许访问的仓库白名单
    int timeout_ms = 8000;
    int max_output_bytes = 24576;
};

// biliscope 外部 bili CLI 包装配置（只读查询）
struct BiliscopeConfig {
    bool enabled = false;
    std::string bili_bin = "bili";
    int timeout_ms = 20000;
    int max_output_bytes = 32768;
};

// 单群覆盖配置（未配置项回退全局值）
struct GroupConfig {
    std::vector<std::string> chat_topics;
    std::string chat_alias;
    int cooldown = 600, daily_limit = 5;
    bool context_enabled = true;
    int context_limit = 0;        // 0 表示使用全局 group_context_limit
    int context_max_chars = 0;    // 0 表示使用全局 group_context_max_chars
    std::string persona_path;     // 空表示使用全局 persona_path
};

// 外部媒体/文档抽取脚本配置（frames / doc 子命令）
struct ExtractToolConfig {
    bool enabled = true;
    std::string python_bin = "python";
    std::string script_path = "scripts/extract_tool.py";
    int timeout_ms = 30000;
    int max_doc_chars = 6000;
    int max_frames = 4;
    int max_media_bytes = 20 * 1024 * 1024;
};

// 全部成员默认构造即“空”，加载失败时用 std::optional 表达“无配置”
// 可选扩展只有显式配置后才向外部服务发送数据。
struct MediaConfig {
    std::string api_base;
    std::string api_key_env;
    std::string speech_provider = "auto";
    std::string python_bin = "python";  // 沿用 extract.python_bin
    std::string asr_model;
    std::string tts_model;
    std::string image_model;
    std::string voice = "alloy";
    int timeout_ms = 20000;
    bool allow_guest = false;        // 兼容原有语音和绘图一起开放的配置
    bool allow_guest_voice = false;  // 单独开放语音识别和语音回复

    bool guest_voice_enabled() const { return allow_guest || allow_guest_voice; }
};

struct McpConfig {
    std::string url;
    std::string api_key_env;
    std::vector<std::string> tools;
    int timeout_ms = 5000;
};

struct FeatureConfig {
    AiConfig fast;
    AiConfig vision;
    AiConfig embedding;
    MediaConfig media;
    McpConfig mcp;
    int parallel_tools = 3;
    int followup_seconds = 25;
    std::vector<std::string> disabled_tools;
    std::vector<std::string> owner_only;
    std::map<std::string, std::vector<std::string>> group_denied;
};

// 使用已配置的搜索规划模型及其独立密钥。未显式开启时沿用原有对话流程。
struct IntentRouterConfig {
    bool enabled = false;
    int timeout_ms = 1500;
    int cold_timeout_ms = 0;   // 0 表示和普通请求相同
    int history_turns = 2;
    bool disable_thinking = false;
    bool fast_chat = false;        // 简单对话复用意图模型，优先显式 fast
    bool local_embedding = false;  // 只用本机模型处理个人事实
};

struct AppConfig {
    bool report_usage = false;
    IntentRouterConfig intent_router;
    FeatureConfig features;
    OnebotConfig onebot;
    AiConfig ai;
    int debounce_ms = 1000;
    int debounce_max_ms = 4000;
    int split_chars = 1800;
    int max_bubbles = 6;              // 单次回复最多拆成几个气泡
    int bubble_soft_chars = 140;      // 未写 [[split]] 时，超过该字数自动拆成多个气泡
    int worker_threads = 2;
    int heartbeat_timeout_ms = 45000;
    int max_history = 20;
    int group_context_limit = 50;   // 群聊 @ 时注入的最近消息条数
    int group_context_max_chars = 3000;   // 群聊最近消息上下文的最大字符数
    // 自适应等待：判定“没说完”后的静默续接时长，以及累计等待上限
    int incomplete_wait_ms = 1000;
    int incomplete_max_wait_ms = 4000;
    // 输入态感知：打字中延长防抖，但不超过累计上限
    int debounce_typing_extend_ms = 5500;
    int debounce_typing_max_ms = 20000;
    // 提问者在 @ 之前的发言上下文条数与时间窗（秒）
    int user_context_before_count = 10;
    int user_context_before_seconds = 300;
    // 群历史回填条数（0 表示不回填）
    int group_history_backfill_count = 100;
    int send_timeout_ms = 10000;        // 单条消息发送等待回执超时
    int bubble_interval_ms = 180;       // 连续气泡之间的停顿（毫秒）
    int shutdown_wait_ms = 30000;       // 退出时等待在途任务的时限（毫秒）
    int agent_max_tool_rounds = 4;      // Agent 工具调用最大轮数
    // 防机器人互刷
    bool loop_guard_enabled = true;
    int loop_guard_window_secs = 300;
    int loop_guard_max_triggers = 20;
    int loop_guard_max_quote_only = 6;
    int loop_guard_cooldown_secs = 60;
    // 表情包与本地图片
    std::string stickers_dir = "data/stickers";   // manifest.json + 图片
    std::vector<std::string> local_image_dirs;    // 允许发送的本地图片目录（空则用 data_dir/images）
    int max_image_bytes = 4 * 1024 * 1024;
    // 按群覆盖：group_id -> GroupConfig
    std::map<std::int64_t, GroupConfig> groups;
    // 权限与白名单：工具有独立角色限制
    std::vector<std::int64_t> owner_qq;
    std::vector<std::int64_t> full_access_qq;
    std::vector<std::int64_t> allowed_groups;   // 非空时只处理这些群
    std::vector<std::int64_t> allowed_users;    // 非空时私聊只允许这些用户（owner/full 除外）
    std::vector<std::int64_t> ignored_users;    // 静默忽略这些用户
    QueryPlannerConfig query_planner;   // 语义搜索规划（意图识别 + 子查询改写）
    RerankConfig rerank;                // 语义重排
    EvidenceConfig evidence;            // 证据包注入
    WebSearchConfig web_search;         // 联网搜索工具
    FetchUrlConfig fetch_url;           // 安全网页抓取工具
    ReposcopeConfig reposcope;          // Git 仓库只读查询工具
    BiliscopeConfig biliscope;          // B 站 CLI 包装工具
    ExtractToolConfig extract;          // 媒体抽帧/文档解析
    std::string db_path;            // 群消息 SQLite 路径；空则使用 data_dir/qlume.db
    std::string persona_path = "config/persona.md";
    std::string data_dir = "data";
};

// 从 JSON 文件加载配置；文件不存在/字段缺失/类型错误时返回 nullopt
std::optional<AppConfig> load_config(const std::string& path);

// 校验必填项，返回错误描述；合法时返回空字符串
std::string validate_config(const AppConfig& cfg);

}  // namespace qlume
