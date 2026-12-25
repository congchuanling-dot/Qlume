#include "qlume/net/intent_router.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>

#include "qlume/core/intent_policy.hpp"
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

// 改口判断不生成回复、不规划工具，也不能从旧问题里取出操作指令。
constexpr auto kControlPrompt =
    "你是 QQ 意图分类器。机器人正在回答 active，判断同一人的新发言 current。只输出 JSON "
    R"({"control":"continue|stop|replace|append","target":"bot|other|unknown",)"
    R"("followup":true,"confidence":0.97,"source":"当前原话"})"
    "。要求停止或先等选 stop，纠正原问题、变更目标选 replace，追加约束或要求一并考虑"
    "其他因素选 append。独立问题、转述、给别人指令选 continue。私聊默认 target=bot。"
    "群内未点名时必须明确在跟机器人说话，否则 continue。stop、replace、append 要"
    " followup=true，source 精确复制 current 中表达改口的短句。不要回答问题。";

std::optional<IntentPlan> control_plan(const std::string& raw, const std::string& current) {
    using namespace intent_keys;
    auto j = Json::parse(raw, nullptr, false);
    if (!j.is_object() || !j.contains(kControl) || !j.contains(kTarget)) return {};
    for (const auto& item : j.items()) {
        const auto& key = item.key();
        if (key != kControl && key != kTarget && key != kFollowup &&
            key != kConfidence && key != kSource) return {};
    }
    j[kIntent] = "ask";
    j[kSearch] = "none";
    j[kReply] = "text";
    j[kEmotion] = "neutral";
    j[kLength] = "normal";
    return parse_intent_plan(j.dump(), current);
}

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
    if (input.recent_images > 0) user[kRecentImages] = input.recent_images;
    if (input.quoted) user[kQuoted] = true;
    if (input.audio) user[kAudio] = true;
    if (input.awaiting) user[kAwaiting] = true;
    if (!input.previous_type.empty()) user[kPreviousType] = input.previous_type;
    if (!input.active.empty()) user[kActive] = truncate_utf8_tail(input.active, 800);
    const bool control = !input.active.empty();
    std::string system = control ? kControlPrompt : prompt_;
    const bool quick = input.quick_chat && cfg_.fast_chat && !control && !input.candidate &&
                       !input.media && !input.audio && !input.recent_images;
    if (quick) {
        const auto pos = system.find("不回答，不执行");
        if (pos != std::string::npos) system.replace(pos, std::string("不回答，不执行").size(),
                                                    "不执行任何操作");
        system += "\n仅限高把握的纯闲聊 chat、无需资料、没有追问且文字短答时，可额外给 draft "
                  "字段，直接写给朋友的一句自然中文回复。禁用链接、格式、工具和承诺。"
                  "其余情况不要给 draft。";
    }
    if (!control && input.candidate)
        system += "\n本轮群内未点名，必填 target。若紧接你的回答、继续要求解释或补充已问的细节，"
                  "选 target=bot 且 followup=true。转向第三人时选 other。禁止回显输入字段。";
    if (!control && input.previous_type == "digest")
        system += "\n刚刚已发送群总结。只要求再听一遍刚才内容要用 ask + replay；"
                  "要求重新汇总新的群记录才是 digest。";
    if (!control && input.recent_images > 0)
        system += "\n查看上一批中的一张时 image_ref 必须是从 1 开始的编号。"
                  "用户说第二张就填 2，只有明确要求同时看多张才填 -1。";
    if (!control && forbids_network(input.current))
        system += "\n核实有否当前禁网指令。若明确要求查证网络故障或已撤销旧限制，必填 "
                  "network_subject（包含否定词的故障或过时禁令原文），source（单独的"
                  "肯定请求原话，不要整句），search=required 和公开 query。真禁令仍 forbidden。";
    Json body{{ai_keys::kModel, model_}, {ai_keys::kTemperature, 0},
              {ai_keys::kMaxTokens, control ? 144 : 320},
              {ai_keys::kResponseFormat, {{ai_keys::kType, "json_object"}}},
              {ai_keys::kMessages, Json::array({
                  {{ai_keys::kRole, "system"}, {ai_keys::kContent, std::move(system)}},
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
                observe_model({model_, steady_now_ms() - now});
                late_.push_back(std::move(pending));
                return {{}, stopped ? "cancelled" : "timeout"};
            }
            const auto until = (std::min)(Clock::now() + 40ms, deadline);
            if (pending.wait_until(until) == std::future_status::ready) break;
        }
        if (Clock::now() > deadline) return {{}, "timeout"};
        const auto raw = pending.get();
        if (!raw) {
            observe_model({model_, steady_now_ms() - now});
            return {{}, "network"};
        }
        const auto j = Json::parse(*raw, nullptr, false);
        ModelSample sample{model_, steady_now_ms() - now};
        parse_usage(sample, j);
        sample.success = j.is_object() && j.contains(ai_keys::kChoices) &&
                         !j[ai_keys::kChoices].empty();
        observe_model(sample);
        if (!j.is_object() || !j.contains(ai_keys::kChoices) ||
            !j.at(ai_keys::kChoices).is_array() || j.at(ai_keys::kChoices).empty())
            return {{}, "invalid"};
        const auto& choice = j.at(ai_keys::kChoices).front();
        if (choice.contains(ai_keys::kFinishReason) &&
            json_field_str(choice, ai_keys::kFinishReason) != "stop") return {{}, "invalid"};
        const auto& message = choice.at(ai_keys::kMessage);
        auto content = json_field_str(message, ai_keys::kContent);
        std::string draft;
        if (quick) {
            auto fields = Json::parse(content, nullptr, false);
            if (fields.is_object() && fields.contains(kDraft)) {
                draft = trim_whitespace(json_field_str(fields, kDraft));
                fields.erase(kDraft);
                content = fields.dump();
                if (draft.size() > 180 || draft.find_first_of("\r\n[]@<>") != std::string::npos ||
                    draft.find('\0') != std::string::npos || !public_search_query(draft) ||
                    draft.find("提醒") != std::string::npos || draft.find("已设置") != std::string::npos)
                    draft.clear();
            }
        }
        // 某些模型会照抄未点名标志。只能去掉与请求完全一致的布尔值，不能改变准入。
        if (input.candidate && !control) {
            auto echoed = Json::parse(content, nullptr, false);
            if (echoed.is_object() && echoed.contains(kCandidate) &&
                echoed.at(kCandidate).is_boolean() && echoed.at(kCandidate).get<bool>()) {
                echoed.erase(kCandidate);
                content = echoed.dump();
            }
        }
        auto parsed = control ? control_plan(content, input.current) :
                                parse_intent_plan(content, input.current);
        if (!parsed) return {{}, "invalid"};
        if (parsed->image_ref == -1 && input.recent_images == 1) parsed->image_ref = 1;
        if (input.previous_type == "digest" && parsed->reply == ReplyMode::kReplay &&
            parsed->intent == "digest") parsed->intent = "ask";
        if (parsed->intent != "chat" || parsed->confidence < 0.93 || parsed->memory ||
            parsed->search != SearchMode::kNone || parsed->reply != ReplyMode::kText ||
            parsed->followup || parsed->length != "short" || parsed->image_ref ||
            parsed->control != "continue" || !parsed->reminder_source.empty()) draft.clear();
        return {*parsed, parsed->confidence < 0.65 ? "uncertain" : "ok", std::move(draft)};
    } catch (const Json::exception&) {
        return {{}, "invalid"};
    } catch (const std::exception&) {
        return {{}, "network"};
    }
}

}  // namespace qlume
