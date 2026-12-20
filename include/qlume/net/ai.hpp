#pragma once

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
    std::string content;
};

// 调用 OpenAI 兼容 Chat Completions 接口的客户端
class AiClient {
public:
    AiClient(std::string api_base, std::string api_key, std::string model);

    // 发送多轮对话，返回助手回复文本；失败返回 nullopt
    std::optional<std::string> chat(const std::vector<ChatMessage>& messages) const;

private:
    std::string api_base_;
    std::string api_key_;
    std::string model_;
};

}  // namespace qlume
