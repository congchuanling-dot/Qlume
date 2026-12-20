#include "qlume/config.hpp"

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "qlume/util/file_utils.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"

namespace qlume {

namespace {

std::vector<std::int64_t> read_i64_array(const nlohmann::json& j, const char* key) {
    std::vector<std::int64_t> out;
    const auto it = j.find(key);
    if (it == j.end() || !it->is_array()) return out;
    for (const auto& item : *it) {
        const std::int64_t v = json_to_i64(item);
        if (v != 0) out.push_back(v);
    }
    return out;
}

}  // namespace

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
        cfg.ai.timeout_ms = ai.value(config_keys::kTimeoutMs, 60000);
        cfg.ai.max_retries = ai.value(config_keys::kMaxRetries, 2);
        cfg.owner_qq = read_i64_array(j, config_keys::kOwnerQq);
        cfg.full_access_qq = read_i64_array(j, config_keys::kFullAccessQq);
        cfg.allowed_groups = read_i64_array(j, config_keys::kAllowedGroups);
        cfg.allowed_users = read_i64_array(j, config_keys::kAllowedUsers);
        cfg.ignored_users = read_i64_array(j, config_keys::kIgnoredUsers);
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
        cfg.send_timeout_ms = j.value(config_keys::kSendTimeoutMs, 10000);
        cfg.bubble_interval_ms = j.value(config_keys::kBubbleIntervalMs, 400);
        cfg.shutdown_wait_ms = j.value(config_keys::kShutdownWaitMs, 30000);
        cfg.agent_max_tool_rounds = j.value(config_keys::kAgentMaxToolRounds, 4);
        const auto ws_it = j.find(config_keys::kWebSearch);
        if (ws_it != j.end() && ws_it->is_object()) {
            const auto& ws = *ws_it;
            cfg.web_search.enabled = ws.value(config_keys::kEnabled, false);
            cfg.web_search.provider =
                ws.value(config_keys::kProvider, std::string{"tavily"});
            cfg.web_search.api_base = ws.value(config_keys::kApiBase, std::string{});
            cfg.web_search.api_key_env =
                ws.value(config_keys::kApiKeyEnv, std::string{"TAVILY_API_KEY"});
            cfg.web_search.max_results = ws.value(config_keys::kMaxResults, 5);
            cfg.web_search.timeout_ms = ws.value(config_keys::kTimeoutMs, 10000);
        }
        const auto fetch_it = j.find(config_keys::kFetchUrl);
        if (fetch_it != j.end() && fetch_it->is_object()) {
            const auto& f = *fetch_it;
            cfg.fetch_url.timeout_ms = f.value(config_keys::kTimeoutMs, 20000);
            cfg.fetch_url.max_bytes = f.value(config_keys::kMaxBytes, 6 * 1024 * 1024);
            cfg.fetch_url.max_chars = f.value(config_keys::kMaxChars, 12000);
            cfg.fetch_url.max_redirects = f.value(config_keys::kMaxRedirects, 5);
        }
        const auto repo_it = j.find(config_keys::kReposcope);
        if (repo_it != j.end() && repo_it->is_object()) {
            const auto& r = *repo_it;
            cfg.reposcope.enabled = r.value(config_keys::kEnabled, false);
            cfg.reposcope.default_repo =
                r.value(config_keys::kDefaultRepo, std::string{});
            cfg.reposcope.timeout_ms = r.value(config_keys::kTimeoutMs, 8000);
            cfg.reposcope.max_output_bytes =
                r.value(config_keys::kMaxOutputBytes, 24576);
            const auto repos_it = r.find(config_keys::kRepos);
            if (repos_it != r.end() && repos_it->is_object()) {
                for (auto it = repos_it->begin(); it != repos_it->end(); ++it) {
                    if (it.value().is_string()) {
                        cfg.reposcope.repos[it.key()] = it.value().get<std::string>();
                    }
                }
            }
        }
        const auto bili_it = j.find(config_keys::kBiliscope);
        if (bili_it != j.end() && bili_it->is_object()) {
            const auto& b = *bili_it;
            cfg.biliscope.enabled = b.value(config_keys::kEnabled, false);
            cfg.biliscope.bili_bin =
                b.value(config_keys::kBiliBin, std::string{"bili"});
            cfg.biliscope.timeout_ms = b.value(config_keys::kTimeoutMs, 20000);
            cfg.biliscope.max_output_bytes =
                b.value(config_keys::kMaxOutputBytes, 32768);
        }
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
