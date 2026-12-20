#pragma once

#include <optional>
#include <string>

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
    bool enable_web_search = false;   // 豆包搜索（需控制台开通「豆包搜索」组件）
};

// 全部成员默认构造即“空”，加载失败时用 std::optional 表达“无配置”
struct AppConfig {
    OnebotConfig onebot;
    AiConfig ai;
    int debounce_ms = 2000;
    int debounce_max_ms = 7000;
    int split_chars = 1800;
    int worker_threads = 2;
    int heartbeat_timeout_ms = 45000;
    int max_history = 20;
    int group_context_limit = 50;   // 群聊 @ 时注入的最近消息条数
    // 自适应等待：判定“没说完”后的静默续接时长，以及累计等待上限
    int incomplete_wait_ms = 2000;
    int incomplete_max_wait_ms = 6000;
    // 提问者在 @ 之前的发言上下文条数与时间窗（秒）
    int user_context_before_count = 10;
    int user_context_before_seconds = 300;
    // 群历史回填条数（0 表示不回填）
    int group_history_backfill_count = 100;
    std::string db_path;            // 群消息 SQLite 路径；空则使用 data_dir/qlume.db
    std::string persona_path = "config/persona.md";
    std::string data_dir = "data";
};

// 从 JSON 文件加载配置；文件不存在/字段缺失/类型错误时返回 nullopt
std::optional<AppConfig> load_config(const std::string& path);

// 校验必填项，返回错误描述；合法时返回空字符串
std::string validate_config(const AppConfig& cfg);

}  // namespace qlume
