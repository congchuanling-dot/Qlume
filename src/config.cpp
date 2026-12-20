#include "qlume/config.hpp"

#include <nlohmann/json.hpp>

#include "qlume/util/file_utils.hpp"
#include "qlume/util/json_keys.hpp"

namespace qlume {

std::optional<AppConfig> load_config(const std::string& path) {
    const auto text = read_file_text(path);
    if (!text) {
        return std::nullopt;
    }
    try {
        const auto j = nlohmann::json::parse(*text);
        AppConfig cfg;
        const auto& onebot = j.at(config_keys::kOnebot);
        cfg.onebot.ws_url = onebot.at(config_keys::kWsUrl).get<std::string>();
        cfg.onebot.access_token = onebot.at(config_keys::kAccessToken).get<std::string>();
        cfg.onebot.http_url = onebot.value(config_keys::kHttpUrl, std::string{});
        cfg.onebot.http_access_token =
            onebot.value(config_keys::kHttpAccessToken, std::string{});
        const auto& ai = j.at(config_keys::kAi);
        cfg.ai.api_base = ai.at(config_keys::kApiBase).get<std::string>();
        cfg.ai.api_key_env = ai.at(config_keys::kApiKeyEnv).get<std::string>();
        cfg.ai.model = ai.at(config_keys::kModel).get<std::string>();
        cfg.ai.enable_web_search = ai.value(config_keys::kEnableWebSearch, false);
        cfg.debounce_ms = j.value(config_keys::kDebounceMs, 2000);
        cfg.debounce_max_ms = j.value(config_keys::kDebounceMaxMs, 7000);
        cfg.split_chars = j.value(config_keys::kSplitChars, 1800);
        cfg.worker_threads = j.value(config_keys::kWorkerThreads, 2);
        cfg.heartbeat_timeout_ms = j.value(config_keys::kHeartbeatTimeoutMs, 45000);
        cfg.max_history = j.value(config_keys::kMaxHistory, 20);
        cfg.group_context_limit = j.value(config_keys::kGroupContextLimit, 15);
        cfg.incomplete_wait_ms = j.value(config_keys::kIncompleteWaitMs, 2000);
        cfg.incomplete_max_wait_ms = j.value(config_keys::kIncompleteMaxWaitMs, 6000);
        cfg.user_context_before_count = j.value(config_keys::kUserContextBeforeCount, 10);
        cfg.user_context_before_seconds = j.value(config_keys::kUserContextBeforeSeconds, 300);
        cfg.group_history_backfill_count =
            j.value(config_keys::kGroupHistoryBackfillCount, 100);
        cfg.db_path = j.value(config_keys::kDbPath, std::string{});
        cfg.persona_path =
            j.value(config_keys::kPersonaPath, std::string{"config/persona.md"});
        cfg.data_dir = j.value(config_keys::kDataDir, std::string{"data"});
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
