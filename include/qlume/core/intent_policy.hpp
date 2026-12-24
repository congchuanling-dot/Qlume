#pragma once

#include <string>

#include "qlume/core/intent_plan.hpp"

namespace qlume {

class ToolRegistry;
struct ToolContext;
void constrain_intent_tools(const ToolRegistry& tools, ToolContext& context,
                            const IntentPlan& plan, bool valid);

// 计划只收紧权限。工具展示、执行时还会独立检查身份和管理员配置。
bool public_search_query(const std::string& query);
bool forbids_network(const std::string& input);
bool apply_intent_policy(IntentPlan& plan, const std::string& input, bool group,
                         bool candidate, bool allow_voice, bool plain_message);
ChatRequest routed_request(const IntentPlan& plan, const std::string& text);
TurnPlan routed_turn(const IntentPlan& plan, bool images, bool group);

}  // namespace qlume
