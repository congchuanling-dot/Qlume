#pragma once

#include "qlume/core/activity.hpp"

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace qlume {

// 消息角色
enum class Role { kSystem, kUser, kAssistant, kTool };

inline std::string role_to_string(Role role) {
    switch (role) {
        case Role::kSystem: return "system";
        case Role::kUser: return "user";
        case Role::kAssistant: return "assistant";
        case Role::kTool: return "tool";
    }
    return "user";
}

inline Role role_from_string(const std::string& s) {
    if (s == "system") return Role::kSystem;
    if (s == "assistant") return Role::kAssistant;
    if (s == "tool") return Role::kTool;
    return Role::kUser;
}

// 模型返回的一次工具调用（OpenAI 兼容格式）
struct ToolCall {
    std::string id;
    std::string name;
    std::string arguments;   // JSON 字符串
};

// 提供给模型的工具定义
struct ToolSpec {
    std::string name;
    std::string description;
    nlohmann::json parameters = nlohmann::json::object();   // JSON Schema
    bool allow_guest = false;
    bool parallel_read = false;  // 仅无副作用、可重入的工具可并行和复用结果
    bool owner_only = false;
    bool exclusive = false;      // 单独执行，不能与外部工具在同一轮对话中互相传递数据
};

struct ChatMessage {
    Role role = Role::kUser;
    std::string content;                    // 纯文本
    std::vector<std::string> image_urls;    // 图片（base64 data URL 或 http url，多模态）
    std::vector<ToolCall> tool_calls;       // assistant 发起的工具调用
    std::string tool_call_id;               // tool 消息对应的调用 id
};

// 调用 OpenAI 兼容 Chat Completions 接口的客户端
// 统一处理超时、瞬态错误重试、取消中断，并通过 error 输出失败原因
void parse_usage(ModelSample& sample, const nlohmann::json& response);

class AiClient {
public:
    AiClient(std::string api_base, std::string api_key, std::string model,
             int timeout_ms = 60000, int max_retries = 2, bool disable_thinking = false);

    // 发送多轮对话，返回助手回复文本；失败返回 nullopt 并写入 error
    std::optional<std::string> chat(const std::vector<ChatMessage>& messages,
                                    std::string* error = nullptr) const;

    // 流式请求（SSE），返回完整回复；on_delta 每收到一段增量文本时回调（可空）。
    // 用于长回复：边生成边接收，避免非流式整体等待导致超时。
    std::optional<std::string> chat_stream(
        const std::vector<ChatMessage>& messages,
        const std::function<void(const std::string&)>& on_delta = {},
        std::string* error = nullptr) const;

    std::optional<ChatMessage> stream_completion(
        const std::vector<ChatMessage>& messages, const std::vector<ToolSpec>& tools,
        const std::function<void(const std::string&)>& on_delta, std::string* error,
        const std::function<bool()>& expired = {}) const;

    // 带工具定义的非流式请求，返回完整的 assistant 消息（可能包含 tool_calls）
    std::optional<ChatMessage> chat_with_tools(
        const std::vector<ChatMessage>& messages,
        const std::vector<ToolSpec>& tools,
        std::string* error = nullptr) const;

    // 请求退出时中断在途请求（读循环检查该标志）
    void request_usage(bool enabled) { report_usage_ = enabled; }
    void cancel();
    void reset_cancel();
    bool cancelled() const;

private:
    std::string api_base_;
    std::string api_key_;
    std::string model_;
    int timeout_ms_;
    int max_retries_;
    bool report_usage_ = false;
    bool disable_thinking_;
    std::atomic<bool> cancelled_{false};
};

}  // namespace qlume
