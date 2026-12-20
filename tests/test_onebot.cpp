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

    // ---- image 段解析 + image_urls_of ----
    {
        const std::string json = R"({
            "post_type":"message","message_type":"group",
            "group_id":123456,"user_id":987654,"self_id":3414206421,
            "message":[
                {"type":"image","data":{"url":"http://127.0.0.1:3000/a.png","file":""}},
                {"type":"text","data":{"text":"看这个"}}
            ]
        })";
        const auto m = qlume::parse_message_event(json);
        assert(m.has_value());
        const auto urls = qlume::image_urls_of(*m);
        assert(urls.size() == 1 && urls[0] == "http://127.0.0.1:3000/a.png");
        assert(m->text == "看这个");
    }

    // ---- build_reply：回复文本 → 段数组 + 分片 ----
    {
        // 纯文本短回复：单条单 text 段
        const auto msgs = qlume::build_reply("短文本", 100);
        assert(msgs.size() == 1 && msgs[0].size() == 1);
        assert(msgs[0][0].kind == qlume::ReplySegment::Kind::kText);
        assert(msgs[0][0].data == "短文本");
    }
    {
        // 表情标记解析成 face 段
        const auto msgs = qlume::build_reply("你好[face:178]", 100);
        assert(msgs.size() == 1 && msgs[0].size() == 2);
        assert(msgs[0][0].kind == qlume::ReplySegment::Kind::kText && msgs[0][0].data == "你好");
        assert(msgs[0][1].kind == qlume::ReplySegment::Kind::kFace && msgs[0][1].data == "178");
    }
    {
        // 长文本分片，不切断中文（复用 UTF-8 边界逻辑）
        std::string long_text;
        for (int i = 0; i < 50; ++i) long_text += "你好";
        const auto msgs = qlume::build_reply(long_text, 30);
        assert(msgs.size() > 1);
        for (const auto& m : msgs) assert(!m.empty());
    }

    return 0;
}
