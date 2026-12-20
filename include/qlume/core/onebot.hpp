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
    std::int64_t target_id = 0;   // at 的 qq（0 表示全体成员）/ reply 的 user_id
    std::string url;              // image 的网络地址（可能为空）
    std::string file;             // image 的文件标识（get_image 下载用）
    std::int64_t message_id = 0;  // reply 段引用的消息 id
};

// 一条收到的消息的"内部表示"（已和 OneBot 原始 JSON 解耦）
struct IncomingMessage {
    MessageType type = MessageType::kUnknown;
    std::int64_t peer_id = 0;      // 私聊=对方 QQ，群聊=群号
    std::int64_t sender_id = 0;    // 发送者 QQ
    std::int64_t self_id = 0;      // 机器人自己的 QQ
    std::int64_t message_id = 0;        // 本条消息 id（群聊引用回复用，负值合法）
    std::int64_t quoted_message_id = 0; // 本条消息引用（回复）的原消息 id
    std::int64_t time = 0;         // 事件时间（Unix 秒）
    std::int64_t message_seq = 0;  // QQ 消息序号，用于同秒消息排序
    std::string group_name;        // 群名（群聊事件可能为空）
    std::string text;              // 拼接后的纯文本（text 段）
    std::string sender_name;       // 兼容旧字段：群名片优先、昵称回退
    std::string sender_nickname;   // 发送者 QQ 昵称
    std::string sender_card;       // 发送者群名片（可能为空）
    std::string sender_role;       // 群内身份：owner / admin / member / 空
    std::vector<MessageSegment> segments;  // 原始消息段
    bool mentioned = false;        // 是否 @ 了机器人
    bool reply_to_bot = false;     // 是否回复了机器人的消息
};

// 群消息持久化记录（消息 ID 为有符号 32 位，负值合法）
struct GroupMessage {
    std::int64_t group_id = 0;
    std::int64_t message_id = 0;
    std::int64_t user_id = 0;      // 发送者 QQ
    std::int64_t time = 0;         // Unix 秒
    std::int64_t message_seq = 0;  // QQ 消息序号
    std::string nickname;          // QQ 昵称
    std::string card;              // 群名片
    std::string role;              // owner / admin / member
    std::string title;             // 群头衔
    std::string content;           // 渲染摘要（文本 + [图片] + [@QQ] 等）
    std::string segments_json;     // 原始消息段 JSON
};

// 从 OneBot v11 的 message / message_sent 事件 JSON 解析；其它事件返回 nullopt
std::optional<IncomingMessage> parse_message_event(std::string_view json_text);

// 解析群消息对象（消息事件或 get_group_msg_history 返回的单条消息）
std::optional<GroupMessage> parse_group_message(std::string_view json_text);

// 把实时收到的群消息事件转为持久化记录
GroupMessage to_group_message(const IncomingMessage& msg);

// 从消息中提取图片下载标识（file 优先，fallback url），多模态输入用
std::vector<std::string> image_urls_of(const IncomingMessage& msg);

// 把解析后的消息段渲染成简短摘要（[图片]、[@QQ] 等）
std::string format_segments(const std::vector<MessageSegment>& segments);

// 群身份中文名：owner→群主，admin→管理员，member→普通成员
std::string role_display_name(const std::string& role);

// 格式化为上下文行：[时间] 名称(QQ:xxx，身份)：内容
std::string format_group_message_line(const GroupMessage& msg);

// 待发送的回复消息段（发送侧）：文本 / QQ 表情 / 引用回复
struct ReplySegment {
    enum class Kind { kText, kFace, kReply };
    Kind kind = Kind::kText;
    std::string data;   // text 内容 / face 的表情 id / reply 引用的 message_id
};

// 把含 [face:id] 表情标记的回复文本，解析并分片成多条待发消息（每条是段数组）。
// 表情标记作为原子单元不被切断，纯文本按 limit 沿 UTF-8/标点边界分片。
std::vector<std::vector<ReplySegment>> build_reply(const std::string& text, int limit);

// AI 回复是否请求静默（包含 [[noreply]] / [[no_reply]] 即静默）
bool is_noreply(const std::string& reply);

// 从回复文本中剥离 [[noreply]] / [[no_reply]] 标记（保留其余内容）
std::string strip_noreply_markers(const std::string& reply);

// 按 [[split]] 把回复拆成多个气泡，最多 max_bubbles 个（超出合并到最后一个）
std::vector<std::string> split_bubbles(const std::string& reply, int max_bubbles);

}  // namespace qlume
