#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qlume/core/intent.hpp"

namespace qlume {

enum class SearchMode { kNone, kOptional, kRequired, kForbidden };
enum class ReplyMode { kText, kVoice, kRead, kReplay };

struct IntentPlan {
    std::string intent = "ask", emotion = "neutral", length = "normal";
    SearchMode search = SearchMode::kNone;
    ReplyMode reply = ReplyMode::kText;
    std::string query, quote, topic = "general";
    std::vector<std::string> variants, steps;
    bool deep = false, followup = false, memory = false;
    double confidence = 0;
    int count = 0;
    // 语义引用只描述目标，实际内容和作用域由应用层解析。
    std::string target = "unknown", control = "continue";
    std::string network_subject, source, reminder_source;
    int image_ref = 0;   // 0 不引用，1..8 指定上一批图片，-1 表示整批
    bool lightweight = false;
};

std::string_view label(SearchMode value);
std::string_view label(ReplyMode value);
std::optional<IntentPlan> parse_intent_plan(const std::string& raw, const std::string& current);

}  // namespace qlume
