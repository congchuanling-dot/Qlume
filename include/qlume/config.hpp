#pragma once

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
    int debounce_ms = 2000;
    int debounce_max_ms = 7000;
    int split_chars = 1800;
    int worker_threads = 2;
    int heartbeat_timeout_ms = 45000;
    int max_history = 20;
    std::string persona_path = "config/persona.md";
    std::string data_dir = "data";
};

// 从 JSON 文件加载配置；文件不存在/字段缺失/类型错误时返回 nullopt
std::optional<AppConfig> load_config(const std::string& path);

// 校验必填项，返回错误描述；合法时返回空字符串
std::string validate_config(const AppConfig& cfg);

}  // namespace qlume
