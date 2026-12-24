#include "qlume/core/intent_plan.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include <nlohmann/json.hpp>

#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/string_utils.hpp"

namespace qlume {
namespace {

constexpr std::array<std::string_view, 4> searches{"none", "optional", "required", "forbidden"};
constexpr std::array<std::string_view, 4> replies{"text", "voice", "read", "replay"};

bool member(std::string_view text, std::initializer_list<std::string_view> choices) {
    return std::find(choices.begin(), choices.end(), text) != choices.end();
}

bool literal(const std::string& text, const std::string& current) {
    return !text.empty() && text.find('\0') == std::string::npos &&
           current.find(text) != std::string::npos;
}

}  // namespace

std::string_view label(SearchMode value) { return searches.at(static_cast<unsigned>(value)); }
std::string_view label(ReplyMode value) { return replies.at(static_cast<unsigned>(value)); }

std::optional<IntentPlan> parse_intent_plan(const std::string& raw, const std::string& current) {
    using namespace intent_keys;
    if (raw.empty() || raw.size() > 8192) return {};
    const auto j = nlohmann::json::parse(raw, nullptr, false);
    if (!j.is_object()) return {};
    for (const auto& item : j.items()) {
        if (!member(item.key(), {kTopic, kVariants, kSteps, kIntent, kSearch, kQuery, kDeep, kReply, kQuote, kSource,
                kCount, kFollowup, kEmotion, kLength, kConfidence, kMemory, kTarget, kControl,
                kImageRef, kNetworkSubject, kReminderSource, kLightweight})) return {};
    }
    auto str = [&](const char* key) { return trim_whitespace(json_field_str(j, key)); };
    IntentPlan p;
    p.intent = str(kIntent);
    p.emotion = str(kEmotion);
    p.length = str(kLength);
    if (!member(p.intent, {"chat", "ask", "resource", "history", "digest", "draw", "plan",
                           "reminder", "mcp"}) ||
        !member(p.emotion, {"neutral", "anxious", "happy", "angry", "sad"}) ||
        !member(p.length, {"short", "normal", "detailed"})) return {};
    const auto search = std::find(searches.begin(), searches.end(), str(kSearch));
    const auto reply = std::find(replies.begin(), replies.end(), str(kReply));
    if (search == searches.end() || reply == replies.end()) return {};
    p.search = static_cast<SearchMode>(search - searches.begin());
    p.reply = static_cast<ReplyMode>(reply - replies.begin());
    if (!j.contains(kConfidence) || !j.at(kConfidence).is_number() ||
        !j.contains(kFollowup) || !j.at(kFollowup).is_boolean()) return {};
    p.confidence = j.at(kConfidence).get<double>();
    if (!std::isfinite(p.confidence) || p.confidence < 0 || p.confidence > 1) return {};
    for (auto key : {kDeep, kMemory, kLightweight}) if (j.contains(key) && !j.at(key).is_boolean()) return {};
    for (auto key : {kSource, kQuote, kQuery, kNetworkSubject, kReminderSource, kTarget, kControl}) if (j.contains(key) && !j.at(key).is_string()) return {};
    p.source = str(kSource);
    p.network_subject = str(kNetworkSubject);
    p.reminder_source = str(kReminderSource);
    p.lightweight = j.value(kLightweight, false);
    if (j.contains(kTarget)) p.target = str(kTarget);
    if (j.contains(kControl)) p.control = str(kControl);
    if (!member(p.target, {"bot", "other", "unknown"}) ||
        !member(p.control, {"continue", "stop", "replace", "append"})) return {};
    if (p.control != "continue" && !literal(p.source, current)) return {};
    if (!p.network_subject.empty() && (!literal(p.network_subject, current) ||
        !literal(p.source, current) || p.network_subject.size() > 360)) return {};
    if (!p.reminder_source.empty() && (!literal(p.reminder_source, current) ||
        p.reminder_source.size() > 600 || p.reminder_source == trim_whitespace(current)))
        return {};
    if (j.contains(kImageRef)) {
        const auto& ref = j.at(kImageRef);
        if (!ref.is_number_integer() || ref < -1 || ref > 8) return {};
        p.image_ref = ref.get<int>();
    }
    p.deep = j.value(kDeep, false);
    p.memory = j.value(kMemory, false);
    p.followup = j.at(kFollowup).get<bool>();
    if (j.contains(kCount)) {
        const auto& n = j.at(kCount);
        if (!n.is_number_unsigned() || n.get<std::uint64_t>() > 999999) return {};
        p.count = n.get<int>();
    }
    if (j.contains(kTopic)) {
        p.topic = str(kTopic);
        if (!member(p.topic, {"general", "technical", "news", "evaluation", "fact"})) return {};
    }
    auto list = [&](const char* key, std::size_t limit, auto& target) {
        if (!j.contains(key)) return true;
        const auto& items = j.at(key);
        if (!items.is_array() || items.size() > limit) return false;
        for (const auto& item : items) {
            if (!item.is_string()) return false;
            auto text = trim_whitespace(item.get<std::string>());
            if (text.empty() || text.size() > 300 || text.find('\0') != std::string::npos ||
                text.find_first_of("\r\n\t") != std::string::npos) return false;
            if (std::find(target.begin(), target.end(), text) == target.end())
                target.push_back(text);
        }
        return true;
    };
    if (!list(kVariants, 2, p.variants) || !list(kSteps, 4, p.steps)) return {};
    p.query = str(kQuery);
    p.quote = str(kQuote);
    if (p.search == SearchMode::kRequired && p.query.empty()) return {};
    if (p.query.size() > 480 || p.query.find_first_of("\r\n\t") != std::string::npos ||
        p.query.find('\0') != std::string::npos) return {};
    const bool action = member(p.intent, {"draw", "mcp", "reminder"});
    if ((action || p.reply != ReplyMode::kText) && !literal(str(kSource), current)) return {};
    if (p.reply == ReplyMode::kRead && !literal(p.quote, current)) return {};
    // 画面描述若被模型润色，只使用本人原始请求，不能带入模型补写的内容。
    if (p.intent == "draw" && !literal(p.quote, current)) p.quote = current;
    return p;
}

}  // namespace qlume
