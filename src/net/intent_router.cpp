#include "qlume/net/intent_router.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>

#include "qlume/util/file_utils.hpp"
#include "qlume/util/http_utils.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/string_utils.hpp"
#include "qlume/util/time_utils.hpp"

namespace qlume {
namespace {

using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;

Json recent(const std::vector<ChatMessage>& history, int turns) {
    Json rows = Json::array();
    const auto n = (std::min)(history.size(), static_cast<std::size_t>(turns * 2));
    for (auto i = history.size() - n; i < history.size(); ++i) {
        const auto& m = history[i];
        if (m.role != Role::kUser && m.role != Role::kAssistant) continue;
        rows.push_back({{ai_keys::kRole, role_to_string(m.role)},
                        {ai_keys::kContent, truncate_utf8_tail(m.content, 640)}});
    }
    return rows;
}

}  // namespace

IntentRouter::IntentRouter(const AppConfig& config) : cfg_(config.intent_router) {
    if (!cfg_.enabled || !config.query_planner.enabled) return;
    const auto& planner = config.query_planner;
    model_ = planner.model;
    const auto* key = std::getenv(planner.api_key_env.c_str());
    if (!key || !*key) return;
    token_ = key;
    url_ = trim_whitespace(planner.api_base);
    while (!url_.empty() && url_.back() == '/') url_.pop_back();
    if (!ends_with(url_, "/chat/completions")) url_ += "/chat/completions";
    prompt_ = read_file_text("config/intent_prompt.md").value_or("");
}

bool IntentRouter::available() const {
    return cfg_.enabled && !prompt_.empty() && !model_.empty() && !token_.empty();
}

IntentResult IntentRouter::classify(const IntentInput& input,
                                    const std::vector<ChatMessage>& history,
                                    const std::function<bool()>& cancelled) const {
    using namespace std::chrono_literals;
    using namespace intent_keys;
    if (!cfg_.enabled) return {};
    if (!available()) return {{}, "unavailable"};
    if (input.current.empty() || input.current.size() > 8192) return {{}, "skipped"};
    if (cancelled && cancelled()) return {{}, "cancelled"};
    const auto now = steady_now_ms();
    const auto previous = last_request_ms_.exchange(now);
    const bool cold = previous < 0 || now - previous >= 60000;
    const int timeout = cold && cfg_.cold_timeout_ms ? cfg_.cold_timeout_ms : cfg_.timeout_ms;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout);
    Json user{{kCurrent, input.current}, {kGroup, input.group}, {kMedia, input.media},
              {kCandidate, input.candidate}, {kDate, format_local_time(now_epoch_seconds()).substr(0, 10)},
              {kHistory, recent(history, cfg_.history_turns)}};
    Json body{{ai_keys::kModel, model_}, {ai_keys::kTemperature, 0}, {ai_keys::kMaxTokens, 320},
              {ai_keys::kResponseFormat, {{ai_keys::kType, "json_object"}}},
              {ai_keys::kMessages, Json::array({
                  {{ai_keys::kRole, "system"}, {ai_keys::kContent, prompt_}},
                  {{ai_keys::kRole, "user"}, {ai_keys::kContent, user.dump()}}})}};
    if (cfg_.disable_thinking) body[kThinking] = {{ai_keys::kType, "disabled"}};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        late_.erase(std::remove_if(late_.begin(), late_.end(), [](const auto& request) {
            return request.wait_for(0ms) == std::future_status::ready;
        }), late_.end());
        if (late_.size() >= 6) return {{}, "busy"};
    }
    try {
        // 请求只捕获值。超时或撤回后绝不应用迟到的分类。
        auto pending = std::async(std::launch::async, [url = url_, token = token_,
                                  data = body.dump(), timeout] {
            HttpOptions options;
            options.fixed_endpoint = true;
            options.max_bytes = 32768;
            return http_request("POST", url, {{"Authorization", "Bearer " + token},
                {"Content-Type", "application/json; charset=utf-8"}}, data, timeout, options);
        });
        for (;;) {
            const bool stopped = cancelled && cancelled();
            if (stopped || Clock::now() >= deadline) {
                std::lock_guard<std::mutex> lock(mutex_);
                late_.push_back(std::move(pending));
                return {{}, stopped ? "cancelled" : "timeout"};
            }
            const auto until = (std::min)(Clock::now() + 40ms, deadline);
            if (pending.wait_until(until) == std::future_status::ready) break;
        }
        if (Clock::now() > deadline) return {{}, "timeout"};
        const auto raw = pending.get();
        if (!raw) return {{}, "network"};
        const auto j = Json::parse(*raw, nullptr, false);
        if (!j.is_object() || !j.contains(ai_keys::kChoices) ||
            !j.at(ai_keys::kChoices).is_array() || j.at(ai_keys::kChoices).empty())
            return {{}, "invalid"};
        const auto& choice = j.at(ai_keys::kChoices).front();
        if (choice.contains(ai_keys::kFinishReason) &&
            json_field_str(choice, ai_keys::kFinishReason) != "stop") return {{}, "invalid"};
        const auto& message = choice.at(ai_keys::kMessage);
        const auto parsed = parse_intent_plan(json_field_str(message, ai_keys::kContent), input.current);
        if (!parsed) return {{}, "invalid"};
        return {*parsed, parsed->confidence < 0.65 ? "uncertain" : "ok"};
    } catch (const Json::exception&) {
        return {{}, "invalid"};
    } catch (const std::exception&) {
        return {{}, "network"};
    }
}

}  // namespace qlume
