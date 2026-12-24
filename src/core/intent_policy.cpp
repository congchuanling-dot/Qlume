#include "qlume/core/intent_policy.hpp"

#include <algorithm>
#include <cctype>

#include "qlume/util/string_utils.hpp"
#include "qlume/core/agent.hpp"
#include "qlume/core/reminders.hpp"

namespace qlume {

void constrain_intent_tools(const ToolRegistry& tools, ToolContext& ctx,
                            const IntentPlan& plan, bool valid) {
    ctx.intent_planned = true;
    ctx.search_topic = plan.topic;
    if (plan.search == SearchMode::kRequired) ctx.search_variants = plan.variants;
    const bool online = plan.search != SearchMode::kForbidden;
    // 默认拒绝新工具。只添加禁用项，不覆盖管理员配置和身份检查。
    for (const auto& spec : tools.specs()) {
        const auto& name = spec.name;
        bool allowed = false;
        if (name == "web_search") {
            allowed = plan.search == SearchMode::kRequired || plan.search == SearchMode::kOptional;
        } else if (name == "fetch_url" || name == "reposcope" || name == "biliscope") {
            allowed = online && plan.intent == "resource";
        } else if (name == "mcp_list" || name == "mcp_call") {
            allowed = online && plan.intent == "mcp";
        } else if (name == "search_group_history") {
            allowed = plan.intent == "history" || plan.intent == "digest";
        } else if (name == kReminderTool) {
            allowed = plan.intent == "reminder";
        }
        if (!allowed || !valid) ctx.disabled.push_back(name);
    }
}

bool forbids_network(const std::string& input) {
    // 独立的拒绝保护。该规则永远不能主动发起搜索，也不授予工具权限。
    auto text = to_lower(input);
    text.erase(std::remove_if(text.begin(), text.end(), [](unsigned char c) {
        return std::isspace(c);
    }), text.end());
    for (auto veto : {"别", "不要", "不用", "不许", "严禁", "禁止", "无需", "不准", "不可", "不需要", "不能", "不必", "不允许"}) {
        for (auto verb : {"联网", "搜索", "上网", "去搜", "查网", "查资料", "搜", "访问网页"}) {
            if (text.find(std::string(veto) + verb) != std::string::npos) return true;
        }
    }
    for (auto veto : {"不联网", "不要去网上", "别去网上", "不要在网上", "别在网上",
                      "donotsearch", "don'tsearch", "don'tbrowse", "offlineonly", "nowebsearch"}) {
        if (text.find(veto) != std::string::npos) return true;
    }
    return false;
}

bool public_search_query(const std::string& input) {
    // 自动查询只传公开关键词，不应传账号、凭据、链接或用户的长串号码。
    int digits = 0;
    for (unsigned char c : input) {
        digits = std::isdigit(c) ? digits + 1 : 0;
        if (digits >= 10 || c == '@') return false;
    }
    const auto query = to_lower(input);
    for (auto token : {"://", "bearer ", "sk-", "token=", "api_key", "密码", "密钥"})
        if (query.find(token) != std::string::npos) return false;
    return true;
}

bool apply_intent_policy(IntentPlan& p, const std::string& input, bool group,
                         bool candidate, bool allow_voice, bool plain_message) {
    if (candidate && (!p.followup || p.target != "bot" || p.confidence < 0.8)) return false;
    // 模型须同时定位故障描述、引文或已撤销的限制，以及独立的当前正向请求。
    // 只剔除这一处资料，不允许一段豁免掩盖另一处禁令。
    auto directive = input;
    const auto at = input.find(p.network_subject);
    if (!p.network_subject.empty() && at != std::string::npos && p.confidence >= 0.85 &&
        !p.source.empty() && p.search == SearchMode::kRequired &&
        forbids_network(p.network_subject)) {
        auto outside = input;
        outside.replace(at, p.network_subject.size(), " ");
        if (outside.find(p.source) != std::string::npos) directive = std::move(outside);
    }
    bool veto = p.search == SearchMode::kForbidden || forbids_network(directive);
    if (p.search == SearchMode::kRequired && !public_search_query(p.query)) veto = true;
    p.variants.erase(std::remove_if(p.variants.begin(), p.variants.end(), [&](const auto& q) {
        return q == p.query || !public_search_query(q);
    }), p.variants.end());
    if (p.confidence < 0.65) p = IntentPlan{};
    if ((p.intent == "mcp" && to_lower(input).find("mcp") == std::string::npos) ||
        (!group && (p.intent == "digest" || p.intent == "history")) ||
        (!plain_message && (p.intent == "draw" || p.intent == "mcp" || p.intent == "reminder")) ||
        (candidate && (p.intent == "draw" || p.intent == "mcp")) ||
        (veto && (p.intent == "mcp" || p.intent == "resource"))) {
        p.intent = "ask";
    }
    // 组合任务只允许独立的公开查询和本人本轮的提醒，二者分别执行。
    if (veto || !plain_message || candidate || p.confidence < 0.85 ||
        p.search != SearchMode::kRequired ||
        (p.intent != "ask" && p.intent != "plan" && p.intent != "reminder"))
        p.reminder_source.clear();
    if (!p.reminder_source.empty() && p.intent == "reminder") p.intent = "ask";
    if (p.intent == "draw" || p.intent == "mcp" || !plain_message) p.image_ref = 0;
    if (!allow_voice || p.intent == "mcp" || p.intent == "draw") p.reply = ReplyMode::kText;
    if (!plain_message && p.reply == ReplyMode::kReplay) p.reply = ReplyMode::kVoice;
    if (p.intent == "reminder" || p.intent == "digest" || p.search == SearchMode::kRequired) {
        if (p.reply == ReplyMode::kRead || p.reply == ReplyMode::kReplay) p.reply = ReplyMode::kVoice;
    }
    if (p.intent == "digest" || p.intent == "history" || p.intent == "draw" ||
        p.intent == "reminder" || p.intent == "mcp" ||
        p.reply == ReplyMode::kRead || p.reply == ReplyMode::kReplay)
        p.search = SearchMode::kNone;
    if (veto) p.search = SearchMode::kForbidden;
    if (p.search != SearchMode::kRequired) {
        p.query.clear();
        p.variants.clear();
    }
    return true;
}

ChatRequest routed_request(const IntentPlan& p, const std::string& text) {
    if (p.intent == "digest")
        return {ChatIntent::kDigest, p.count ? std::to_string(p.count) : ""};
    if (p.intent == "draw") return {ChatIntent::kDraw, p.quote};
    if (p.intent == "reminder") return {ChatIntent::kReminder, text};
    if (p.intent == "plan") return {ChatIntent::kPlan, text};
    if (p.intent == "mcp") return {ChatIntent::kMcp, text};
    return {};
}

TurnPlan routed_turn(const IntentPlan& p, bool images, bool group) {
    TurnPlan t;
    t.small_talk = p.intent == "chat" && !p.memory && p.search != SearchMode::kRequired &&
                   p.search != SearchMode::kOptional;
    const bool simple = p.lightweight && p.intent == "ask" && p.search == SearchMode::kNone &&
                        !p.memory && p.length != "detailed" && !p.followup;
    t.route = images ? Route::kVision : (t.small_talk || simple) ? Route::kFast : Route::kMain;
    t.verify = p.search == SearchMode::kRequired;
    auto& g = t.guidance;
    g = group ? "群内会自动提及对方，不手写账号。先说重点。" : "像熟人聊天，直接接话。";
    g += "先回应眼前这句话，少用套话，不重复用户整句话。普通闲聊一两句就停，"
         "不机械追问、不强行称兄道弟，不把每次聊天都写成操作指南。";
    if (p.followup) g += "结合最近对话理解指代，只补充新信息。指代不清时问一句。";
    if (p.emotion == "sad" || p.emotion == "anxious")
        g += "先回应对方的具体感受，别说教，避免模板式安慰。";
    if (p.emotion == "angry") g += "先说清对方在意的具体问题，有错就改，别说教。";
    if (p.emotion == "anxious") g += "给一个眼下能做的小步骤，不夸大风险。";
    if (p.emotion == "happy") g += "接住对方的好心情，语气轻松些。";
    if (p.length == "short") g += "一两句说清楚即可。";
    if (p.length == "detailed") g += "给出具体依据和必要步骤。";
    if (p.intent == "plan") g += "按可执行步骤组织，交代依赖、依据和验收方式。";
    if (p.intent == "history") g += "只查本群可见记录，找不到就如实说。";
    if (p.search == SearchMode::kForbidden) g += "本轮禁止联网检索，只用已有材料。";
    if (t.verify) g += "只用检索到的证据回答时效性问题，核对日期和出处。证据不足就明说，"
                       "不要拿记忆中的旧数字、版本和价格代替，也不要拼凑链接。";
    if (p.reply != ReplyMode::kText)
        g += "答案会直接转语音。写能自然说出口的短句，500字内，不要链接、表情、格式标记或旁白。";
    else g += "本轮用文字回复，不声称已发语音。";
    return t;
}

}  // namespace qlume
