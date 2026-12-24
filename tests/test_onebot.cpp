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

    // ---- split_chat_bubbles：显式 [[split]] 优先，无标记长文自动拆短气泡 ----
    {
        // 短回复不拆
        const auto short_b = qlume::split_chat_bubbles("短回复", 4, 140);
        assert(short_b.size() == 1 && short_b[0] == "短回复");

        // 显式 [[split]] 按模型意图拆
        const auto explicit_b = qlume::split_chat_bubbles("第一段[[split]]第二段", 4, 140);
        assert(explicit_b.size() == 2 && explicit_b[0] == "第一段" && explicit_b[1] == "第二段");

        // 无标记但很长：按段落自动拆成多个气泡
        std::string long_text;
        for (int i = 0; i < 6; ++i) {
            long_text += "这是第" + std::to_string(i) + "段比较长的测试文本，用来验证自动分段逻辑。\n";
        }
        const auto auto_b = qlume::split_chat_bubbles(long_text, 4, 40);
        assert(auto_b.size() > 1);
        assert(auto_b.size() <= 4);
        for (const auto& b : auto_b) assert(!b.empty());

        // 单段超长无标点：按字数硬切且不破坏 UTF-8
        std::string no_punct;
        for (int i = 0; i < 30; ++i) no_punct += "你好";
        const auto hard_b = qlume::split_chat_bubbles(no_punct, 4, 20);
        assert(hard_b.size() > 1);
        for (const auto& b : hard_b) assert(b.size() % 3 == 0);   // 全中文，每字 3 字节
        std::string joined;
        for (const auto& b : hard_b) joined += b;
        assert(joined == no_punct);

        // 超过 max_bubbles 时合并尾部
        const auto capped2 = qlume::split_chat_bubbles(long_text, 2, 30);
        assert(capped2.size() == 2);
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

    // ---- 撤回通知解析 ----
    {
        const std::string group_recall = R"({
            "post_type":"notice","notice_type":"group_recall",
            "group_id":123456,"message_id":-99,"user_id":111
        })";
        const auto r = qlume::parse_recall_event(group_recall);
        assert(r.has_value());
        assert(r->is_group && r->group_id == 123456 && r->message_id == -99 && r->user_id == 111);

        const std::string friend_recall = R"({
            "post_type":"notice","notice_type":"friend_recall",
            "message_id":88,"user_id":222
        })";
        const auto fr = qlume::parse_recall_event(friend_recall);
        assert(fr.has_value());
        assert(!fr->is_group && fr->group_id == 0 && fr->message_id == 88);

        assert(!qlume::parse_recall_event(R"({"post_type":"notice","notice_type":"group_increase"})").has_value());
        assert(!qlume::parse_recall_event(R"({"post_type":"message"})").has_value());
        assert(!qlume::parse_recall_event("bad json").has_value());
    }

    // ---- 输入状态通知解析 ----
    {
        const std::string typing = R"({
            "post_type":"notice","notice_type":"notify","sub_type":"input_status",
            "user_id":200001,"event_type":1,"status_text":"对方正在输入..."
        })";
        const auto s = qlume::parse_input_status_event(typing);
        assert(s.has_value());
        assert(s->user_id == 200001 && s->event_type == 1);

        const std::string stop = R"({
            "post_type":"notice","notice_type":"notify","sub_type":"input_status",
            "user_id":200001,"event_type":0
        })";
        const auto s2 = qlume::parse_input_status_event(stop);
        assert(s2.has_value() && s2->event_type == 0);

        const std::string no_event_type = R"({
            "post_type":"notice","notice_type":"notify","sub_type":"input_status","user_id":9
        })";
        const auto s3 = qlume::parse_input_status_event(no_event_type);
        assert(s3.has_value() && s3->event_type == 1);

        assert(!qlume::parse_input_status_event(R"({"post_type":"notice","notice_type":"group_recall"})").has_value());
        assert(!qlume::parse_input_status_event(R"({"post_type":"notice","notice_type":"notify","sub_type":"poke"})").has_value());
    }

    // ---- 被引用消息解析（get_msg 的 data） ----
    {
        const std::string data = R"({
            "sender":{"user_id":111,"nickname":"小明","card":"群名片"},
            "message":[
                {"type":"text","data":{"text":"你看这句"}},
                {"type":"image","data":{"url":"http://x/a.png"}}
            ]
        })";
        const auto q = qlume::parse_quoted_message(data);
        assert(q.has_value());
        assert(q->user_id == 111);
        assert(q->sender_name == "群名片");
        assert(q->text == "你看这句[图片]");
        assert(!qlume::parse_quoted_message("[]").has_value());
    }

    // ---- 合并转发节点解析 ----
    {
        const std::string data = R"({
            "messages":[
                {"sender":{"user_id":111,"nickname":"甲"},
                 "message":[
                    {"type":"text","data":{"text":"第一句"}},
                    {"type":"image","data":{"url":"http://x/a.png"}}
                 ]},
                {"sender":{"user_id":222,"card":"乙"},
                 "message":[{"type":"forward","data":{"id":"nested-1"}}]}
            ]
        })";
        const auto nodes = qlume::parse_forward_nodes(data);
        assert(nodes.size() == 2);
        assert(nodes[0].user_id == 111 && nodes[0].sender_name == "甲");
        assert(nodes[0].text == "第一句[图片]");
        assert(nodes[0].image_refs.size() == 1 && nodes[0].image_refs[0] == "http://x/a.png");
        assert(nodes[1].sender_name == "乙");
        assert(nodes[1].nested_forward_ids.size() == 1 && nodes[1].nested_forward_ids[0] == "nested-1");
        assert(qlume::parse_forward_nodes("{}").empty());
        assert(qlume::parse_forward_nodes("bad").empty());
    }

    // ---- 消息段：forward/file/video/record 解析与提取 ----
    {
        const std::string json = R"({
            "post_type":"message","message_type":"group",
            "group_id":123456,"user_id":987654,"self_id":3414206421,"message_id":321,
            "message":[
                {"type":"forward","data":{"id":"fwd-1"}},
                {"type":"file","data":{"file":"a.pdf","url":"http://x/a.pdf","file_id":"fid1","name":"报告.pdf"}},
                {"type":"video","data":{"file":"v.mp4","url":"http://x/v.mp4"}},
                {"type":"record","data":{"file":"r.amr","url":"http://x/r.amr"}}
            ]
        })";
        const auto m = qlume::parse_message_event(json);
        assert(m.has_value());
        assert(m->segments.size() == 4);
        assert(m->segments[0].type == qlume::SegmentType::kForward);
        assert(m->segments[0].forward_id == "fwd-1");
        const auto fids = qlume::forward_ids_of(*m);
        assert(fids.size() == 1 && fids[0] == "fwd-1");
        const auto media = qlume::media_refs_of(*m);
        assert(media.size() == 3);
        assert(media[0].type == qlume::SegmentType::kFile && media[0].file_id == "fid1");
        assert(media[0].name == "报告.pdf");
        assert(media[1].type == qlume::SegmentType::kVideo);
        assert(media[2].type == qlume::SegmentType::kRecord);
        assert(qlume::format_segments(m->segments) == "[合并转发][文件][视频][语音]");
    }

    // ---- 回复标记：[at:QQ] / [sticker:ID] / [image:path] ----
    {
        const auto msgs = qlume::build_reply(
            "hi [at:12345] [sticker:hi_1] [image:data/images/a.png] end", 100);
        assert(msgs.size() == 1);
        bool has_at = false;
        bool has_sticker = false;
        bool has_image = false;
        for (const auto& s : msgs[0]) {
            if (s.kind == qlume::ReplySegment::Kind::kAt && s.data == "12345") has_at = true;
            if (s.kind == qlume::ReplySegment::Kind::kSticker && s.data == "hi_1") has_sticker = true;
            if (s.kind == qlume::ReplySegment::Kind::kImage &&
                s.data == "data/images/a.png") {
                has_image = true;
            }
        }
        assert(has_at && has_sticker && has_image);

        const auto at_all = qlume::build_reply("[at:all]", 100);
        assert(at_all.size() == 1 && at_all[0][0].kind == qlume::ReplySegment::Kind::kAt);
        assert(at_all[0][0].data == "all");

        // 非法 token 原样留在文本里，不生成危险段
        const auto bad = qlume::build_reply("x[sticker:../bad]y", 100);
        assert(bad.size() == 1 && bad[0].size() == 1);
        assert(bad[0][0].kind == qlume::ReplySegment::Kind::kText);
        assert(bad[0][0].data.find("[sticker:../bad]") != std::string::npos);

        const auto bad_at = qlume::build_reply("[at:abc]", 100);
        assert(bad_at.size() == 1 && bad_at[0].size() == 1 &&
               bad_at[0][0].kind == qlume::ReplySegment::Kind::kText);
    }

    // 群里第一次真实 @ 提问者，后续气泡和模型重复称呼不会多发提醒。
    {
        using Kind = qlume::ReplySegment::Kind;
        for (auto source : {"@测试，收到", "＠测试 收到", "[@123] 收到", "[at:123] 收到",
                            "@123 收到", "[CQ:at,qq=123] 收到", "[at:all]收到"}) {
            auto parts = qlume::build_reply(source, 100).front();
            qlume::address_group_reply(parts, 123, "测试", 456, true);
            assert(parts.size() == 2);
            assert(parts[0].kind == Kind::kAt && parts[0].data == "123");
            assert(parts[1].kind == Kind::kText && parts[1].data == "收到");
        }
        std::vector<qlume::ReplySegment> parts{{Kind::kText, "原消息"}};
        qlume::address_group_reply(parts, 0, "", 456, true);
        assert(parts.size() == 2 && parts[0].kind == Kind::kReply && parts[0].data == "456");
        parts = qlume::build_reply("[at:123]第二句[at:789]", 100).front();
        qlume::address_group_reply(parts, 123, "测试", 456, false);
        assert(parts.size() == 2 && parts[0].data == "第二句" && parts[1].data == "789");
        parts = {{Kind::kText, "@测试员 test@example.com"}};
        qlume::address_group_reply(parts, 123, "测试", 0, true);
        assert(parts.size() == 2 && parts[0].kind == Kind::kAt);
        assert(parts[1].data == "@测试员 test@example.com");
    }

    // ---- Markdown 轻量清理 ----
    {
        assert(qlume::strip_markdown_light("**你好**") == "你好");
        assert(qlume::strip_markdown_light("```cpp\nint main(){}\n```") == "int main(){}");
        assert(qlume::strip_markdown_light("a\n```\nb\n```\nc") == "a\nb\nc");
        assert(qlume::strip_markdown_light("普通文本") == "普通文本");
    }

    return 0;
}
