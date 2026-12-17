#include <cassert>
#include <string>

#include "qlume/core/onebot.hpp"

int main() {
    using qlume::MessageType;

    // 群聊 @ 机器人
    {
        const std::string json = R"({
            "post_type":"message","message_type":"group",
            "group_id":123456,"user_id":987654,"self_id":3414206421,
            "message":[
                {"type":"at","data":{"qq":"3414206421"}},
                {"type":"text","data":{"text":" 你好"}}
            ]
        })";
        const auto m = qlume::parse_message_event(json);
        assert(m.has_value());
        assert(m->type == MessageType::kGroup);
        assert(m->peer_id == 123456);
        assert(m->mentioned == true);
        assert(m->text == " 你好");
    }

    // 私聊（无 at、无回复）
    {
        const std::string json = R"({
            "post_type":"message","message_type":"private",
            "user_id":987654,"self_id":3414206421,
            "message":[{"type":"text","data":{"text":"hi"}}]
        })";
        const auto m = qlume::parse_message_event(json);
        assert(m.has_value());
        assert(m->type == MessageType::kPrivate);
        assert(m->mentioned == false);
        assert(m->reply_to_bot == false);
    }

    // 非 message 事件（如 heartbeat）→ 应返回 nullopt
    {
        const std::string json = R"({"post_type":"meta_event"})";
        assert(!qlume::parse_message_event(json).has_value());
    }

    // 非法 JSON → nullopt
    {
        const std::string json = "not a json";
        assert(!qlume::parse_message_event(json).has_value());
    }

    return 0;
}
