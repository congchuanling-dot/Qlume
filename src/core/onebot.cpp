#include "qlume/core/onebot.hpp"

#include <nlohmann/json.hpp>

namespace qlume {

namespace {

// 把 OneBot 里以字符串形式携带的 QQ 号/消息 id 安全转成整数
std::int64_t parse_i64(const std::string& s) {
    if (s.empty()) return 0;
    try {
        return std::stoll(s);
    } catch (...) {
        return 0;
    }
}

}  // namespace

std::optional<IncomingMessage> parse_message_event(std::string_view json_text) {
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(json_text);
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;  // 非法 JSON：调用方决定如何处理
    }

    if (j.value("post_type", "") != "message") {
        return std::nullopt;  // 不是消息事件
    }

    IncomingMessage msg;
    const auto msg_type = j.value("message_type", "");
    if (msg_type == "private") {
        msg.type = MessageType::kPrivate;
    } else if (msg_type == "group") {
        msg.type = MessageType::kGroup;
    } else {
        msg.type = MessageType::kUnknown;
    }

    msg.peer_id = j.value("group_id", j.value("user_id", std::int64_t{0}));
    msg.sender_id = j.value("user_id", std::int64_t{0});
    msg.self_id = j.value("self_id", std::int64_t{0});

    const auto& sender = j.value("sender", nlohmann::json::object());
    std::string name = sender.value("card", "");
    if (name.empty()) name = sender.value("nickname", "");
    msg.sender_name = std::move(name);

    // 遍历段数组：保留原始段 + 拼接纯文本 + 判定 @ / 回复
    for (const auto& seg : j.value("message", nlohmann::json::array())) {
        const auto type = seg.value("type", "");
        MessageSegment s;
        if (type == "text") {
            s.type = SegmentType::kText;
            s.text = seg.at("data").value("text", "");
            msg.text += s.text;
        } else if (type == "at") {
            s.type = SegmentType::kAt;
            s.target_id = parse_i64(seg.at("data").value("qq", ""));
            if (s.target_id == msg.self_id) msg.mentioned = true;
        } else if (type == "image") {
            s.type = SegmentType::kImage;
            s.url = seg.at("data").value("url", "");
            if (s.url.empty()) s.url = seg.at("data").value("file", "");
        } else if (type == "face") {
            s.type = SegmentType::kFace;
            s.text = seg.at("data").value("id", "");
        } else if (type == "reply") {
            s.type = SegmentType::kReply;
            s.target_id = seg.at("data").value("user_id", std::int64_t{0});
            s.message_id = parse_i64(seg.at("data").value("id", ""));
            if (s.target_id == msg.self_id) msg.reply_to_bot = true;
        } else {
            s.type = SegmentType::kUnknown;
        }
        msg.segments.push_back(std::move(s));
    }
    return msg;
}

}  // namespace qlume
