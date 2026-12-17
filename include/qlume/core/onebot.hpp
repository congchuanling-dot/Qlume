#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace qlume {

enum class MessageType { kPrivate, kGroup, kUnknown };

// 一条收到的消息的"内部表示"（已和 OneBot 原始 JSON 解耦）
struct IncomingMessage {
    MessageType type = MessageType::kUnknown;
    std::int64_t peer_id = 0;      // 私聊=对方 QQ，群聊=群号
    std::int64_t sender_id = 0;    // 发送者 QQ
    std::int64_t self_id = 0;      // 机器人自己的 QQ
    std::string text;              // 拼接后的纯文本
    bool mentioned = false;        // 是否 @ 了机器人
    bool reply_to_bot = false;     // 是否回复了机器人的消息
};

// 从 OneBot v11 的 message 事件 JSON 解析；不是 message 事件返回 nullopt
std::optional<IncomingMessage> parse_message_event(std::string_view json_text);

}  // namespace qlume
