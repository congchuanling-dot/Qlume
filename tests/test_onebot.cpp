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

    // ---- message_id 解析（引用回复用） ----
    {
        const std::string json = R"({
            "post_type":"message","message_type":"group",
            "group_id":123456,"user_id":987654,"self_id":3414206421,"message_id":999,
            "message":[{"type":"text","data":{"text":"hi"}}]
        })";
        const auto m = qlume::parse_message_event(json);
        assert(m.has_value());
        assert(m->message_id == 999);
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

    // ---- is_noreply / split_bubbles ----
    {
        assert(qlume::is_noreply("[[noreply]]"));
        assert(qlume::is_noreply("  [[noreply]] \n"));
        assert(qlume::is_noreply("[[NO_REPLY]]"));
        assert(!qlume::is_noreply("你好 [[noreply]]"));
        assert(!qlume::is_noreply(""));
    }
    {
        const auto b = qlume::split_bubbles("a [[split]] b [[split]] c", 6);
        assert(b.size() == 3 && b[0] == "a" && b[1] == "b" && b[2] == "c");
        const auto capped = qlume::split_bubbles("a [[split]] b [[split]] c", 2);
        assert(capped.size() == 2 && capped[0] == "a");
    }

    // ---- sender.role 与 reply 引用消息 id 解析 ----
    {
        const std::string json = R"({
            "post_type":"message","message_type":"group",
            "group_id":123456,"user_id":987654,"self_id":3414206421,"message_id":100,
            "sender":{"role":"owner","card":"群主"},
            "message":[
                {"type":"reply","data":{"id":"55","user_id":"111"}},
                {"type":"text","data":{"text":"评价一下群主"}}
            ]
        })";
        const auto m = qlume::parse_message_event(json);
        assert(m.has_value());
        assert(m->sender_role == "owner");
        assert(m->sender_name == "群主");
        assert(m->quoted_message_id == 55);
        assert(m->reply_to_bot == false);   // 引用的不是机器人
    }

    return 0;
}
