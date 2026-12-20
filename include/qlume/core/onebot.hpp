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

// 从消息中提取图片 url 列表（多模态输入用）
std::vector<std::string> image_urls_of(const IncomingMessage& msg);

// 待发送的回复消息段（发送侧）：文本 / QQ 表情
struct ReplySegment {
    enum class Kind { kText, kFace };
    Kind kind = Kind::kText;
    std::string data;   // text 内容，或 face 的表情 id
};

// 把含 [face:id] 表情标记的回复文本，解析并分片成多条待发消息（每条是段数组）。
// 表情标记作为原子单元不被切断，纯文本按 limit 沿 UTF-8/标点边界分片。
std::vector<std::vector<ReplySegment>> build_reply(const std::string& text, int limit);

}  // namespace qlume
