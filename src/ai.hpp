#pragma once

#include <optional>
#include <string>
#include <vector>

namespace qlume {

struct ChatMessage {
    std::string role;     // "system" / "user" / "assistant"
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
