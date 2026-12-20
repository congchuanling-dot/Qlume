#include "qlume/config.hpp"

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
        cfg.onebot.http_url = j.at("onebot").value("http_url", std::string{});
        cfg.onebot.http_access_token = j.at("onebot").value("http_access_token", std::string{});
        cfg.ai.api_base = j.at("ai").at("api_base").get<std::string>();
        cfg.ai.api_key_env = j.at("ai").at("api_key_env").get<std::string>();
        cfg.ai.model = j.at("ai").at("model").get<std::string>();
        cfg.ai.enable_web_search = j.at("ai").value("enable_web_search", false);
        cfg.debounce_ms = j.value("debounce_ms", 2000);
        cfg.debounce_max_ms = j.value("debounce_max_ms", 7000);
        cfg.split_chars = j.value("split_chars", 1800);
        cfg.worker_threads = j.value("worker_threads", 2);
        cfg.heartbeat_timeout_ms = j.value("heartbeat_timeout_ms", 45000);
        cfg.max_history = j.value("max_history", 20);
        cfg.group_context_limit = j.value("group_context_limit", 15);
        cfg.incomplete_wait_ms = j.value("incomplete_wait_ms", 2000);
        cfg.incomplete_max_wait_ms = j.value("incomplete_max_wait_ms", 6000);
        cfg.user_context_before_count = j.value("user_context_before_count", 10);
        cfg.user_context_before_seconds = j.value("user_context_before_seconds", 300);
        cfg.group_history_backfill_count = j.value("group_history_backfill_count", 100);
        cfg.db_path = j.value("db_path", std::string{});
        cfg.persona_path = j.value("persona_path", std::string{"config/persona.md"});
        cfg.data_dir = j.value("data_dir", std::string{"data"});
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
