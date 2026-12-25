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

std::vector<std::string> read_string_array(const nlohmann::json& j, const char* key) {
    std::vector<std::string> out;
    const auto it = j.find(key);
    if (it == j.end() || !it->is_array()) return out;
    for (const auto& item : *it) {
        if (item.is_string() && !item.get<std::string>().empty()) {
            out.push_back(item.get<std::string>());
        }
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
        cfg.report_usage = j.value(config_keys::kReportUsage, false);
        cfg.debounce_ms = j.value(config_keys::kDebounceMs, 1000);
        cfg.debounce_max_ms = j.value(config_keys::kDebounceMaxMs, 4000);
        cfg.split_chars = j.value(config_keys::kSplitChars, 1800);
        cfg.max_bubbles = j.value(config_keys::kMaxBubbles, 6);
        cfg.bubble_soft_chars = j.value(config_keys::kBubbleSoftChars, 140);
        cfg.worker_threads = j.value(config_keys::kWorkerThreads, 2);
        cfg.heartbeat_timeout_ms = j.value(config_keys::kHeartbeatTimeoutMs, 45000);
        cfg.max_history = j.value(config_keys::kMaxHistory, 20);
        cfg.group_context_limit = j.value(config_keys::kGroupContextLimit, 15);
        cfg.group_context_max_chars = j.value(config_keys::kGroupContextMaxChars, 3000);
        cfg.incomplete_wait_ms = j.value(config_keys::kIncompleteWaitMs, 1000);
        cfg.incomplete_max_wait_ms = j.value(config_keys::kIncompleteMaxWaitMs, 4000);
        cfg.debounce_typing_extend_ms =
            j.value(config_keys::kDebounceTypingExtendMs, 5500);
        cfg.debounce_typing_max_ms = j.value(config_keys::kDebounceTypingMaxMs, 20000);
        cfg.loop_guard_enabled = j.value(config_keys::kLoopGuardEnabled, true);
        cfg.loop_guard_window_secs = j.value(config_keys::kLoopGuardWindowSecs, 300);
        cfg.loop_guard_max_triggers = j.value(config_keys::kLoopGuardMaxTriggers, 20);
        cfg.loop_guard_max_quote_only = j.value(config_keys::kLoopGuardMaxQuoteOnly, 6);
        cfg.loop_guard_cooldown_secs = j.value(config_keys::kLoopGuardCooldownSecs, 60);
        cfg.stickers_dir = j.value(config_keys::kStickersDir, std::string{"data/stickers"});
        cfg.local_image_dirs = read_string_array(j, config_keys::kLocalImageDirs);
        cfg.max_image_bytes = j.value(config_keys::kMaxImageBytes, 4 * 1024 * 1024);
        cfg.user_context_before_count = j.value(config_keys::kUserContextBeforeCount, 10);
        cfg.user_context_before_seconds = j.value(config_keys::kUserContextBeforeSeconds, 300);
        cfg.group_history_backfill_count =
            j.value(config_keys::kGroupHistoryBackfillCount, 100);
        cfg.send_timeout_ms = j.value(config_keys::kSendTimeoutMs, 10000);
        cfg.bubble_interval_ms = j.value(config_keys::kBubbleIntervalMs, 180);
        cfg.shutdown_wait_ms = j.value(config_keys::kShutdownWaitMs, 30000);
        cfg.agent_max_tool_rounds = j.value(config_keys::kAgentMaxToolRounds, 4);
        const auto qp_it = j.find(config_keys::kQueryPlanner);
        if (qp_it != j.end() && qp_it->is_object()) {
            const auto& qp = *qp_it;
            cfg.query_planner.enabled = qp.value(config_keys::kEnabled, false);
            cfg.query_planner.api_base = qp.value(
                config_keys::kApiBase, std::string{"https://api.deepseek.com/v1"});
            cfg.query_planner.api_key_env =
                qp.value(config_keys::kApiKeyEnv, std::string{"DEEPSEEK_API_KEY"});
            cfg.query_planner.model =
                qp.value(config_keys::kModel, std::string{"deepseek-flash"});
            cfg.query_planner.timeout_ms = qp.value(config_keys::kTimeoutMs, 3000);
            cfg.query_planner.max_tokens = qp.value(config_keys::kMaxTokens, 500);
            cfg.query_planner.max_queries = qp.value(config_keys::kMaxQueries, 3);
            cfg.query_planner.cache_ttl_seconds =
                qp.value(config_keys::kCacheTtlSeconds, 300);
        }
        // 本地覆盖只允许开关和性能项，不能更改目标地址或密钥。
        auto configure_router = [&](const auto& value) {
            using namespace config_keys;
            auto& r = cfg.intent_router;
            r.enabled = value.value(kEnabled, r.enabled);
            r.timeout_ms = value.value(kTimeoutMs, r.timeout_ms);
            r.cold_timeout_ms = value.value(kColdTimeoutMs, r.cold_timeout_ms);
            r.history_turns = value.value(kHistoryTurns, r.history_turns);
            r.disable_thinking = value.value(kDisableThinking, r.disable_thinking);
            r.fast_chat = value.value(kFastChat, r.fast_chat);
            r.local_embedding = value.value(kLocalEmbedding, r.local_embedding);
        };
        if (j.contains(config_keys::kIntentRouter)) configure_router(j.at(config_keys::kIntentRouter));
        const auto config_dir = path.substr(0, path.find_last_of("/\\") + 1);
        if (const auto local = read_file_text(config_dir + "intent.local.json")) {
            configure_router(nlohmann::json::parse(*local));
        }
        const auto rr_it = j.find(config_keys::kRerank);
        if (rr_it != j.end() && rr_it->is_object()) {
            const auto& rr = *rr_it;
            cfg.rerank.enabled = rr.value(config_keys::kEnabled, false);
            cfg.rerank.api_base = rr.value(
                config_keys::kApiBase, std::string{"https://api.deepseek.com/v1"});
            cfg.rerank.api_key_env =
                rr.value(config_keys::kApiKeyEnv, std::string{"DEEPSEEK_API_KEY"});
            cfg.rerank.model =
                rr.value(config_keys::kModel, std::string{"deepseek-flash"});
            cfg.rerank.timeout_ms = rr.value(config_keys::kTimeoutMs, 1200);
            cfg.rerank.max_candidates = rr.value(config_keys::kMaxCandidates, 8);
        }
        const auto ev_it = j.find(config_keys::kEvidence);
        if (ev_it != j.end() && ev_it->is_object()) {
            cfg.evidence.max_chars = ev_it->value(config_keys::kMaxChars, 4500);
        }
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
            cfg.web_search.timeout_ms = ws.value(config_keys::kTimeoutMs, 6000);
            cfg.web_search.search_deadline_ms =
                ws.value(config_keys::kSearchDeadlineMs, 1100);
            cfg.web_search.search_extend_ms = ws.value(config_keys::kSearchExtendMs, 500);
            cfg.web_search.deep_fetch_pages = ws.value(config_keys::kDeepFetchPages, 2);
            cfg.web_search.deep_fetch_timeout_ms =
                ws.value(config_keys::kDeepFetchTimeoutMs, 800);
            cfg.web_search.deep_fetch_max_chars =
                ws.value(config_keys::kDeepFetchMaxChars, 1000);
            cfg.web_search.cache_ttl_seconds = ws.value(config_keys::kCacheTtlSeconds, 300);
            cfg.web_search.source_failure_threshold =
                ws.value(config_keys::kSourceFailureThreshold, 3);
            cfg.web_search.source_cooldown_seconds =
                ws.value(config_keys::kSourceCooldownSeconds, 120);
            cfg.web_search.enable_bilibili = ws.value(config_keys::kEnableBilibili, true);
            cfg.web_search.enable_hot_lists = ws.value(config_keys::kEnableHotLists, true);
            cfg.web_search.hot_list_timeout_ms =
                ws.value(config_keys::kHotListTimeoutMs, 500);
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
        const auto groups_it = j.find(config_keys::kGroups);
        if (groups_it != j.end() && groups_it->is_object()) {
            for (auto it = groups_it->begin(); it != groups_it->end(); ++it) {
                std::int64_t gid = 0;
                try {
                    gid = std::stoll(it.key());
                } catch (const std::exception&) {
                    continue;
                }
                if (gid <= 0 || !it.value().is_object()) continue;
                const auto& g = it.value();
                GroupConfig gc;
                gc.context_enabled = g.value(config_keys::kContextEnabled, true);
                gc.context_limit = g.value(config_keys::kContextLimit, 0);
                gc.context_max_chars = g.value(config_keys::kContextMaxChars, 0);
                gc.persona_path = g.value(config_keys::kPersonaPath, std::string{});
                gc.chat_topics = g.value(config_keys::kChatTopics, std::vector<std::string>{});
                gc.chat_alias = g.value(config_keys::kChatAlias, std::string{});
                gc.cooldown = g.value(config_keys::kChatCooldown, 600);
                gc.daily_limit = g.value(config_keys::kChatLimit, 5);
                if (gc.cooldown < 60 || gc.daily_limit < 1 || gc.daily_limit > 100 ||
                    gc.chat_topics.size() > 32 || gc.chat_alias.size() > 48) return {};
                for (const auto& topic : gc.chat_topics)
                    if (topic.empty() || topic.size() > 80) return {};
                cfg.groups[gid] = std::move(gc);
            }
        }
        const auto ex_it = j.find(config_keys::kExtract);
        if (ex_it != j.end() && ex_it->is_object()) {
            const auto& e = *ex_it;
            cfg.extract.enabled = e.value(config_keys::kEnabled, true);
            cfg.extract.python_bin =
                e.value(config_keys::kPythonBin, std::string{"python"});
            cfg.extract.script_path =
                e.value(config_keys::kScriptPath, std::string{"scripts/extract_tool.py"});
            cfg.extract.timeout_ms = e.value(config_keys::kTimeoutMs, 30000);
            cfg.extract.max_doc_chars = e.value(config_keys::kMaxDocChars, 6000);
            cfg.extract.max_frames = e.value(config_keys::kMaxFrames, 4);
            cfg.extract.max_media_bytes =
                e.value(config_keys::kMaxMediaBytes, 20 * 1024 * 1024);
        }
        cfg.db_path = j.value(config_keys::kDbPath, std::string{});
        cfg.persona_path =
            j.value(config_keys::kPersonaPath, std::string{"config/persona.md"});
        cfg.data_dir = j.value(config_keys::kDataDir, std::string{"data"});
        cfg.features.media.python_bin = cfg.extract.python_bin;
        if (j.contains(config_keys::kFeatures)) {
            using namespace config_keys;
            const auto& node = j.at(kFeatures);
            auto& f = cfg.features;
            auto route = [&](const char* name) {
                const auto v = node.value(name, nlohmann::json::object());
                AiConfig model = cfg.ai;
                model.model = v.value(kModel, std::string{});
                model.api_base = v.value(kApiBase, cfg.ai.api_base);
                // 不把主密钥自动传给不同的服务。
                model.api_key_env = v.value(kApiKeyEnv,
                    model.api_base == cfg.ai.api_base ? cfg.ai.api_key_env : std::string{});
                model.timeout_ms = v.value(kTimeoutMs, cfg.ai.timeout_ms);
                model.max_retries = 0;
                return model;
            };
            f.fast = route(kFast);
            f.vision = route(kVision);
            f.embedding = route(kEmbedding);
            if (!f.embedding.model.empty() && !node.at(kEmbedding).contains(kTimeoutMs))
                f.embedding.timeout_ms = 2500;
            f.parallel_tools = node.value(kParallelTools, 3);
            f.followup_seconds = node.value(kFollowupSeconds, 25);
            f.disabled_tools = node.value(kDisabledTools, std::vector<std::string>{});
            f.owner_only = node.value(kOwnerOnly, std::vector<std::string>{});
            f.group_denied = node.value(kGroupDenied, decltype(f.group_denied){});
            const auto media = node.value(kMedia, nlohmann::json::object());
            f.media.api_base = media.value(kApiBase, std::string{});
            f.media.api_key_env = media.value(kApiKeyEnv, std::string{});
            f.media.speech_provider = media.value(kSpeechProvider, f.media.speech_provider);
            f.media.asr_model = media.value(kAsrModel, std::string{});
            f.media.tts_model = media.value(kTtsModel, std::string{});
            f.media.image_model = media.value(kImageModel, std::string{});
            f.media.voice = media.value(kVoice, f.media.voice);
            f.media.timeout_ms = media.value(kTimeoutMs, f.media.timeout_ms);
            f.media.allow_guest = media.value(kAllowGuest, false);
            f.media.allow_guest_voice = media.value(kAllowGuestVoice, false);
            const auto mcp = node.value(kMcp, nlohmann::json::object());
            f.mcp.url = mcp.value(kUrl, std::string{});
            f.mcp.api_key_env = mcp.value(kApiKeyEnv, std::string{});
            f.mcp.timeout_ms = mcp.value(kTimeoutMs, f.mcp.timeout_ms);
            f.mcp.tools = mcp.value(kTools, std::vector<std::string>{});
        }
        // 旧配置可能没有 features。本机只允许覆盖访客语音，不接受其他权限或服务地址。
        if (const auto local = read_file_text(config_dir + "media.local.json")) {
            const auto node = nlohmann::json::parse(*local);
            using config_keys::kAllowGuestVoice;
            if (node.size() != 1 || !node.contains(kAllowGuestVoice) ||
                !node.at(kAllowGuestVoice).is_boolean())
                return std::nullopt;
            cfg.features.media.allow_guest_voice = node.at(kAllowGuestVoice).get<bool>();
        }
        return cfg;
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

std::string validate_config(const AppConfig& cfg) {
    if (cfg.onebot.ws_url.empty()) return "onebot.ws_url 不能为空";
    if (cfg.onebot.access_token.empty()) return "onebot.access_token 不能为空";
    if (cfg.ai.api_base.empty()) return "ai.api_base 不能为空";
    const auto& f = cfg.features;
    if (f.parallel_tools < 1 || f.parallel_tools > 6) return "parallel_tools 应在 1 到 6 之间";
    if (f.followup_seconds < 0 || f.followup_seconds > 180) return "followup_seconds 应在 0 到 180 之间";
    auto safe_url = [](const std::string& u) {
        if (u.find_first_of("@\r\n\t #") != std::string::npos) return false;
        return u.rfind("https://", 0) == 0 || u.rfind("http://127.0.0.1:", 0) == 0 ||
               u.rfind("http://localhost:", 0) == 0;
    };
    for (const auto* route : {&f.fast, &f.vision, &f.embedding}) {
        if (!route->model.empty() && (!safe_url(route->api_base) || route->api_key_env.empty() ||
            route->timeout_ms < 1000 || route->timeout_ms > 120000)) return "请检查分流模型配置";
    }
    const auto& router = cfg.intent_router;
    if (router.timeout_ms < 1000 || router.timeout_ms > 10000 ||
        router.history_turns < 0 || router.history_turns > 5)
        return "intent_router 超时应为 1000~10000 毫秒，历史轮数应为 0~5";
    if (router.cold_timeout_ms != 0 && (router.cold_timeout_ms < router.timeout_ms ||
        router.cold_timeout_ms > 10000)) return "冷启动超时应为 0 或普通超时到 10000 毫秒之间";
    if (router.enabled && (!cfg.query_planner.enabled || !safe_url(cfg.query_planner.api_base) ||
        cfg.query_planner.model.empty() || cfg.query_planner.api_key_env.empty()))
        return "开启 intent_router 需配置独立可用的 query_planner";
    const auto& speech = f.media.speech_provider;
    if (speech != "auto" && speech != "volcengine" && speech != "openai" && speech != "off")
        return "请检查 media.speech_provider";
    if (!f.media.image_model.empty() || !f.media.tts_model.empty() || !f.media.asr_model.empty()) {
        if (!safe_url(f.media.api_base) || f.media.timeout_ms < 1000 || f.media.timeout_ms > 90000 ||
            f.media.asr_model.find_first_of("\r\n") != std::string::npos)
            return "请检查 media 地址、模型和超时";
    }
    if (!f.mcp.tools.empty() && (!safe_url(f.mcp.url) || f.mcp.tools.size() > 16 ||
        f.mcp.timeout_ms < 1000 || f.mcp.timeout_ms > 15000)) return "请检查 MCP 配置";
    for (const auto& tool : f.mcp.tools) {
        if (tool.empty() || tool.size() > 60 || tool.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)
            return "MCP 工具名无效";
    }
    if (cfg.ai.model.empty()) return "ai.model 不能为空";
    return "";
}

}  // namespace qlume
