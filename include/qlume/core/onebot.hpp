#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace qlume {

enum class MessageType { kPrivate, kGroup, kUnknown };

// 消息段类型，对应 OneBot v11 message 数组里元素的 type 字段
enum class SegmentType { kText, kAt, kImage, kFace, kReply, kUnknown };

// 一条消息段（与 OneBot v11 的 message 数组元素对应）
struct MessageSegment {
    SegmentType type = SegmentType::kUnknown;
    std::string text;             // text 段内容 / face 的 id
    std::int64_t target_id = 0;   // at 的 qq / reply 的 user_id
    std::string url;              // image 的 url 或 file
    std::int64_t message_id = 0;  // reply 段引用的消息 id
};

// 一条收到的消息的"内部表示"（已和 OneBot 原始 JSON 解耦）
struct IncomingMessage {
    MessageType type = MessageType::kUnknown;
    std::int64_t peer_id = 0;      // 私聊=对方 QQ，群聊=群号
    std::int64_t sender_id = 0;    // 发送者 QQ
    std::int64_t self_id = 0;      // 机器人自己的 QQ
    std::string text;              // 拼接后的纯文本（text 段）
    std::string sender_name;       // 发送者昵称/群名片
    std::vector<MessageSegment> segments;  // 原始消息段
    bool mentioned = false;        // 是否 @ 了机器人
    bool reply_to_bot = false;     // 是否回复了机器人的消息
};

// 从 OneBot v11 的 message 事件 JSON 解析；不是 message 事件返回 nullopt
std::optional<IncomingMessage> parse_message_event(std::string_view json_text);

}  // namespace qlume
