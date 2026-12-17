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
