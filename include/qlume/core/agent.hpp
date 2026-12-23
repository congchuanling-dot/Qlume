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

// 当前工具调用所处的会话上下文（供按群/按用户限域的工具使用）
struct ToolContext {
    std::int64_t group_id = 0;   // 群聊时为群号；私聊为 0
    std::int64_t user_id = 0;    // 当前提问者 QQ
    SenderRole role = SenderRole::kOwner;   // 默认 owner 兼容单测/未指定身份
    bool web_search_prefetched = false;     // 本轮已预检索，禁用重复 web_search
};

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
