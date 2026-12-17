#include "qlume/core/onebot.hpp"

#include <nlohmann/json.hpp>

namespace qlume {

namespace {

bool is_at_me(const nlohmann::json& seg, std::int64_t self_id) {
    return seg.value("type", "") == "at" &&
           seg.at("data").value("qq", "") == std::to_string(self_id);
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

    // 遍历段数组：拼接文本 + 判定 @ / 回复
    for (const auto& seg : j.value("message", nlohmann::json::array())) {
        const auto type = seg.value("type", "");
        if (type == "text") {
            msg.text += seg.at("data").value("text", "");
        } else if (type == "at") {
            if (is_at_me(seg, msg.self_id)) {
                msg.mentioned = true;
            }
        } else if (type == "reply") {
            // OneBot v11 的 reply 段里通常带被回复者的 user_id
            const auto target = seg.at("data").value("user_id", std::int64_t{0});
            if (target == msg.self_id) {
                msg.reply_to_bot = true;
            }
        }
    }
    return msg;
}

}  // namespace qlume
