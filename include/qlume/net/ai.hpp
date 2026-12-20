#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace qlume {

// 消息角色
enum class Role { kSystem, kUser, kAssistant };

inline std::string role_to_string(Role role) {
    switch (role) {
        case Role::kSystem: return "system";
        case Role::kUser: return "user";
        case Role::kAssistant: return "assistant";
    }
    return "user";
}

inline Role role_from_string(const std::string& s) {
    if (s == "system") return Role::kSystem;
    if (s == "assistant") return Role::kAssistant;
    return Role::kUser;
}

struct ChatMessage {
    Role role = Role::kUser;
    std::string content;                    // 纯文本
    std::vector<std::string> image_urls;    // 图片（base64 data URL 或 http url，多模态）
};

// 调用 OpenAI 兼容 Chat Completions 接口的客户端
class AiClient {
public:
    AiClient(std::string api_base, std::string api_key, std::string model);

    // 发送多轮对话，返回助手回复文本；失败返回 nullopt
    std::optional<std::string> chat(const std::vector<ChatMessage>& messages) const;

    // 流式请求（SSE），返回完整回复；on_delta 每收到一段增量文本时回调（可空）。
    // 用于长回复：边生成边接收，避免非流式整体等待导致超时。
    std::optional<std::string> chat_stream(
        const std::vector<ChatMessage>& messages,
        const std::function<void(const std::string&)>& on_delta = {}) const;

    // 下载图片（http/https url 或本地文件路径）并转成 base64 data URL；失败返回 nullopt
    std::optional<std::string> fetch_image_data_url(const std::string& url) const;

private:
    std::string api_base_;
    std::string api_key_;
    std::string model_;
};

}  // namespace qlume
