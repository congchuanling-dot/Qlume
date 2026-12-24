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
};

std::string_view label(SearchMode value);
std::string_view label(ReplyMode value);
std::optional<IntentPlan> parse_intent_plan(const std::string& raw, const std::string& current);

}  // namespace qlume
