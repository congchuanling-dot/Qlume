#include <cassert>
#include <string>

#include "qlume/core/onebot.hpp"
#include "qlume/util/time_utils.hpp"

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

    // ---- is_noreply / strip_noreply_markers / split_bubbles ----
    {
        assert(qlume::is_noreply("[[noreply]]"));
        assert(qlume::is_noreply("  [[noreply]] \n"));
        assert(qlume::is_noreply("[[NO_REPLY]]"));
        // 包含标记即静默（不再要求整条严格相等）
        assert(qlume::is_noreply("你好 [[noreply]]"));
        assert(qlume::is_noreply("好的。[[no_reply]]"));
        assert(qlume::is_noreply("好的[[Noreply]]，不说了"));
        assert(!qlume::is_noreply(""));
        assert(!qlume::is_noreply("普通回复"));

        assert(qlume::strip_noreply_markers("[[noreply]]").empty());
        assert(qlume::strip_noreply_markers("好的[[noreply]]").empty() == false);
        assert(qlume::strip_noreply_markers("好的[[noreply]]") == "好的");
        assert(qlume::strip_noreply_markers("  [[NO_REPLY]]  ") == "");
        assert(qlume::strip_noreply_markers("a[[noreply]]b[[no_reply]]c") == "abc");
        assert(qlume::strip_noreply_markers("正常文本") == "正常文本");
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

    // ---- 新增字段：时间、序号、昵称/群名片、群名 ----
    {
        const std::string json = R"({
            "post_type":"message","message_type":"group",
            "group_id":123456,"group_name":"测试群","user_id":987654,
            "self_id":3414206421,"message_id":-321,"message_seq":77,
            "time":1700000000,
            "sender":{"nickname":"小明","card":"群名片A","role":"admin"},
            "message":[{"type":"text","data":{"text":"你好"}}]
        })";
        const auto m = qlume::parse_message_event(json);
        assert(m.has_value());
        assert(m->time == 1700000000);
        assert(m->message_seq == 77);
        assert(m->group_name == "测试群");
        assert(m->message_id == -321);
        assert(m->sender_nickname == "小明");
        assert(m->sender_card == "群名片A");
        assert(m->sender_name == "群名片A");
        assert(m->sender_role == "admin");
    }

    // ---- 群消息持久化解析：摘要包含图片/@/表情 ----
    {
        const std::string json = R"({
            "post_type":"message","message_type":"group",
            "group_id":123456,"user_id":987654,"self_id":3414206421,
            "message_id":-888,"time":1700000001,"message_seq":78,
            "sender":{"nickname":"小明","card":"","role":"owner","title":"头衔"},
            "message":[
                {"type":"at","data":{"qq":"123"}},
                {"type":"text","data":{"text":" 看图"}},
                {"type":"image","data":{"url":"http://x/a.png","file":"a.png"}},
                {"type":"face","data":{"id":"1"}}
            ]
        })";
        const auto gm = qlume::parse_group_message(json);
        assert(gm.has_value());
        assert(gm->group_id == 123456);
        assert(gm->message_id == -888);
        assert(gm->user_id == 987654);
        assert(gm->time == 1700000001);
        assert(gm->message_seq == 78);
        assert(gm->nickname == "小明");
        assert(gm->card.empty());
        assert(gm->role == "owner");
        assert(gm->title == "头衔");
        assert(gm->content == "[@123] 看图[图片][表情]");
        assert(gm->segments_json.find("image") != std::string::npos);
    }

    // ---- 群消息解析：非群消息/无消息 ID/非法 JSON 均返回 nullopt ----
    {
        const std::string priv = R"({
            "post_type":"message","message_type":"private",
            "user_id":987654,"self_id":3414206421,"message_id":1,
            "message":[{"type":"text","data":{"text":"hi"}}]
        })";
        assert(!qlume::parse_group_message(priv).has_value());
        assert(!qlume::parse_group_message("not a json").has_value());
        const std::string no_id = R"({
            "message_type":"group","group_id":123456,"user_id":987654,
            "message":[{"type":"text","data":{"text":"hi"}}]
        })";
        assert(!qlume::parse_group_message(no_id).has_value());
    }

    // ---- 历史消息对象（无 post_type）也能解析 ----
    {
        const std::string json = R"({
            "time":1700000002,"message_type":"group","sub_type":"normal",
            "message_id":-100,"real_id":-100,"group_id":123456,"user_id":111,
            "sender":{"user_id":111,"nickname":"历史用户","card":"","role":"member"},
            "message":[{"type":"reply","data":{"id":"-99"}},
                       {"type":"text","data":{"text":"历史消息"}}]
        })";
        const auto gm = qlume::parse_group_message(json);
        assert(gm.has_value());
        assert(gm->message_id == -100);
        assert(gm->user_id == 111);
        assert(gm->content == "历史消息");
    }

    // ---- to_group_message + 角色中文名 + 上下文行格式化 ----
    {
        const std::string json = R"({
            "post_type":"message","message_type":"group",
            "group_id":123456,"user_id":987654,"self_id":3414206421,
            "message_id":-5,"time":1700000000,"message_seq":9,
            "sender":{"nickname":"昵称A","card":"名片A","role":"admin"},
            "message":[
                {"type":"image","data":{"url":"http://x/a.png","file":"a.png"}},
                {"type":"text","data":{"text":"看图"}}
            ]
        })";
        const auto m = qlume::parse_message_event(json);
        assert(m.has_value());
        const auto gm = qlume::to_group_message(*m);
        assert(gm.group_id == 123456);
        assert(gm.message_id == -5);
        assert(gm.nickname == "昵称A");
        assert(gm.card == "名片A");
        assert(gm.role == "admin");
        assert(gm.content == "[图片]看图");
        assert(qlume::role_display_name("owner") == "群主");
        assert(qlume::role_display_name("admin") == "管理员");
        assert(qlume::role_display_name("member") == "普通成员");
        assert(!qlume::format_local_time(1700000000).empty());
        const auto line = qlume::format_group_message_line(gm);
        assert(line.find("名片A") != std::string::npos);
        assert(line.find("昵称A") != std::string::npos);
        assert(line.find("QQ:987654") != std::string::npos);
        assert(line.find("管理员") != std::string::npos);
        assert(line.find("看图") != std::string::npos);
    }

    // ---- format_segments：普通文本/at 全体/回复段忽略 ----
    {
        using qlume::MessageSegment;
        using qlume::SegmentType;
        std::vector<MessageSegment> segs;
        MessageSegment a; a.type = SegmentType::kText; a.text = "hi"; segs.push_back(a);
        MessageSegment b; b.type = SegmentType::kAt; b.target_id = 0; segs.push_back(b);
        MessageSegment c; c.type = SegmentType::kReply; c.message_id = 1; segs.push_back(c);
        assert(qlume::format_segments(segs) == "hi[@全体成员]");
    }

    return 0;
}
