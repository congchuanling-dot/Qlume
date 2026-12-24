#pragma once

#include <optional>
#include <string>

#include "qlume/net/ai.hpp"

namespace qlume {

// 这是模型最终回答的可选输出格式，不直接访问 TTS 或网关。
inline constexpr char kVoiceReply[] = "reply_with_voice";
const ToolSpec& voice_reply_spec();
std::string voice_guidance(bool available);

// 仅接受独立、完整且有本轮用户原文依据的语音回答。
std::optional<std::string> voice_reply_text(const ChatMessage& response,
                                            const std::string& current_input);

}  // namespace qlume
