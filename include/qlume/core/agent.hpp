#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "qlume/core/policy.hpp"
#include "qlume/net/ai.hpp"

namespace qlume {

class ReminderTurn;

// 当前工具调用所处的会话上下文（供按群/按用户限域的工具使用）
struct ToolContext {
    std::int64_t group_id = 0;   // 群聊时为群号；私聊为 0
    std::int64_t user_id = 0;    // 当前提问者 QQ
    SenderRole role = SenderRole::kOwner;   // 默认 owner 兼容单测/未指定身份
    bool web_search_prefetched = false;     // 本轮已预检索，禁用重复 web_search
    bool intent_planned = false;  // 搜索词已由统一意图入口决定，跳过二次模型规划
    std::string search_topic = "general";
    std::vector<std::string> search_variants;
    int parallel_tools = 3;
    std::vector<ToolCall> initial_reads;
    std::vector<std::string> disabled;
    // 只在当前会话的同步工具循环内有效，禁止在异步工具中访问。
    ReminderTurn* reminders = nullptr;
    std::function<bool()> expired;
    std::function<bool()> begin_effect;
    std::function<void(const std::string&, std::int64_t)> observe;
};

ToolContext make_tool_context(const FeatureConfig& features, std::int64_t group,
                              std::int64_t user, SenderRole role);

// 工具注册表：统一管理 ToolSpec 与执行函数，供 Agent 循环调用
class ToolRegistry {
public:
    using Handler =
        std::function<std::string(const nlohmann::json& args, const ToolContext& ctx)>;

    void register_tool(ToolSpec spec, Handler handler);
    bool empty() const { return entries_.empty(); }
    const std::vector<ToolSpec>& specs() const { return specs_; }
    // 按当前发送者权限过滤后提供给模型的工具列表
    std::vector<ToolSpec> specs_for(const ToolContext& ctx) const;

    // 执行工具：解析 JSON 参数并调用处理器；任何错误都以字符串形式返回给模型。
    // 发送者权限不足时直接拒绝，不执行处理器。
    std::string execute(const std::string& name, const std::string& arguments_json,
                        const ToolContext& ctx = {}) const;

private:
    struct Entry {
        ToolSpec spec;
        Handler handler;
    };
    std::vector<Entry> entries_;
    std::vector<ToolSpec> specs_;
};

struct AgentPlan {
    std::string objectives;
    std::vector<ToolCall> reads;
};

// 只接受可见、白名单内的独立检索。模型规划不能直接发起本地或 MCP 操作。
AgentPlan parse_agent_plan(const std::string& raw, const std::vector<ToolSpec>& visible);

// 单轮模型调用函数（可注入 mock 便于单测）
using CompletionFn = std::function<std::optional<ChatMessage>(
    const std::vector<ChatMessage>& messages, const std::vector<ToolSpec>& tools)>;

// 通用 Agent 工具调用循环：
// 模型返回 tool_calls → 执行工具并追加 tool 消息 → 继续请求，直到拿到最终文本或达到轮数上限。
std::optional<std::string> run_agent_loop(const ToolRegistry& tools,
                                          std::vector<ChatMessage> messages,
                                          const CompletionFn& complete, int max_rounds,
                                          const ToolContext& ctx = {},
                                          const CompletionFn& fallback = {});

}  // namespace qlume
