#include "qlume/core/agent.hpp"

#include <exception>
#include <utility>

namespace qlume {

void ToolRegistry::register_tool(ToolSpec spec, Handler handler) {
    if (spec.name.empty() || !handler) return;
    // 同名工具以最新注册为准，避免重复项出现在模型工具列表里
    for (auto& entry : entries_) {
        if (entry.spec.name == spec.name) {
            entry.spec = spec;
            entry.handler = std::move(handler);
            for (auto& s : specs_) {
                if (s.name == spec.name) s = entry.spec;
            }
            return;
        }
    }
    specs_.push_back(spec);
    entries_.push_back({std::move(spec), std::move(handler)});
}

std::vector<ToolSpec> ToolRegistry::specs_for(const ToolContext& ctx) const {
    std::vector<ToolSpec> out;
    out.reserve(specs_.size());
    for (const auto& spec : specs_) {
        if (!tool_allowed_for_role(ctx.role, spec.allow_guest)) continue;
        if (ctx.web_search_prefetched && spec.name == "web_search") continue;
        out.push_back(spec);
    }
    return out;
}

std::string ToolRegistry::execute(const std::string& name,
                                  const std::string& arguments_json,
                                  const ToolContext& ctx) const {
    const Entry* entry = nullptr;
    for (const auto& e : entries_) {
        if (e.spec.name == name) {
            entry = &e;
            break;
        }
    }
    if (entry == nullptr) return "工具不存在: " + name;
    if (!tool_allowed_for_role(ctx.role, entry->spec.allow_guest)) {
        return "权限不足：当前身份不能使用工具 " + name;
    }
    if (ctx.web_search_prefetched && name == "web_search") {
        return "本轮已提供实时搜索结果，无需重复搜索，请直接依据已有结果回答。";
    }

    nlohmann::json args = nlohmann::json::object();
    if (!arguments_json.empty()) {
        try {
            args = nlohmann::json::parse(arguments_json);
        } catch (const nlohmann::json::exception& e) {
            return std::string("工具参数 JSON 解析失败: ") + e.what();
        }
    }
    if (!args.is_object()) return "工具参数必须是 JSON 对象";

    try {
        return entry->handler(args, ctx);
    } catch (const std::exception& e) {
        return std::string("工具执行失败: ") + e.what();
    } catch (...) {
        return "工具执行失败: 未知异常";
    }
}

std::optional<std::string> run_agent_loop(const ToolRegistry& tools,
                                          std::vector<ChatMessage> messages,
                                          const CompletionFn& complete, int max_rounds,
                                          const ToolContext& ctx, const CompletionFn& fallback) {
    if (max_rounds < 1) max_rounds = 1;
    const auto visible_specs = tools.specs_for(ctx);
    for (int round = 0; round < max_rounds; ++round) {
        const auto reply = complete(messages, visible_specs);
        if (!reply) break;
        if (reply->tool_calls.empty()) return reply->content;

        ChatMessage assistant;
        assistant.role = Role::kAssistant;
        assistant.content = reply->content;
        assistant.tool_calls = reply->tool_calls;
        messages.push_back(std::move(assistant));

        for (const auto& call : reply->tool_calls) {
            const std::string result = tools.execute(call.name, call.arguments, ctx);
            ChatMessage tool_msg;
            tool_msg.role = Role::kTool;
            tool_msg.content = result;
            tool_msg.tool_call_id = call.id;
            messages.push_back(std::move(tool_msg));
        }
    }
    if (fallback) {
        const auto answer = fallback(messages, {});
        if (answer && answer->tool_calls.empty()) return answer->content;
    }
    return std::nullopt;
}

}  // namespace qlume
