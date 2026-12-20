#include "qlume/core/onebot.hpp"

#include <nlohmann/json.hpp>

#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/string_utils.hpp"
#include "qlume/util/time_utils.hpp"

namespace qlume {

namespace {

// 把 OneBot 消息段数组（或 CQ 字符串）转成可读文本摘要，供存储与群上下文展示
std::string summarize_segments_json(const nlohmann::json& message) {
    if (message.is_string()) return message.get<std::string>();
    if (!message.is_array()) return {};
    std::string out;
    for (const auto& seg : message) {
        if (!seg.is_object()) continue;
        const std::string type = json_field_str(seg, onebot_keys::kType);
        nlohmann::json data = nlohmann::json::object();
        const auto data_it = seg.find(onebot_keys::kSegmentData);
        if (data_it != seg.end() && data_it->is_object()) data = *data_it;

        if (type == "text") {
            out += json_field_str(data, onebot_keys::kText);
        } else if (type == "image") {
            out += "[图片]";
        } else if (type == "face") {
            out += "[表情]";
        } else if (type == "at") {
            const auto it = data.find(onebot_keys::kQq);
            if (it != data.end() && it->is_string() && it->get<std::string>() == "all") {
                out += "[@全体成员]";
            } else {
                const std::string name = json_field_str(data, onebot_keys::kName);
                if (!name.empty()) out += "[@" + name + "]";
                else if (it != data.end()) out += "[@" + std::to_string(json_to_i64(*it)) + "]";
                else out += "[@]";
            }
        } else if (type == "reply") {
            // 引用关系由 quoted_message_id 单独表达，摘要里不重复展示
        } else if (type == "record" || type == "voice") {
            out += "[语音]";
        } else if (type == "video") {
            out += "[视频]";
        } else if (type == "file") {
            out += "[文件]";
        } else if (type == "mface") {
            out += "[表情]";
        } else if (type == "json") {
            out += "[卡片]";
        } else if (type == "xml") {
            out += "[XML卡片]";
        } else if (type == "markdown") {
            out += "[Markdown]";
        } else if (type == "poke") {
            out += "[戳一戳]";
        } else if (type == "forward") {
            out += "[合并转发]";
        } else if (!type.empty()) {
            out += "[" + type + "]";
        }
    }
    return out;
}

// 把解析后的 MessageSegment 重新序列化成 OneBot 段数组 JSON（用于持久化）
std::string serialize_segments_json(const std::vector<MessageSegment>& segments) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& s : segments) {
        switch (s.type) {
            case SegmentType::kText:
                arr.push_back({{onebot_keys::kType, "text"},
                               {onebot_keys::kSegmentData, {{onebot_keys::kText, s.text}}}});
                break;
            case SegmentType::kAt:
                arr.push_back({{onebot_keys::kType, "at"},
                               {onebot_keys::kSegmentData, {{onebot_keys::kQq, s.target_id == 0 ? "all"
                                                                 : std::to_string(s.target_id)}}}});
                break;
            case SegmentType::kImage:
                arr.push_back({{onebot_keys::kType, "image"},
                               {onebot_keys::kSegmentData,
                                {{onebot_keys::kUrl, s.url}, {onebot_keys::kFile, s.file}}}});
                break;
            case SegmentType::kFace:
                arr.push_back({{onebot_keys::kType, "face"}, {onebot_keys::kSegmentData, {{onebot_keys::kId, s.text}}}});
                break;
            case SegmentType::kReply:
                arr.push_back({{onebot_keys::kType, "reply"},
                               {onebot_keys::kSegmentData, {{onebot_keys::kId, std::to_string(s.message_id)}}}});
                break;
            case SegmentType::kUnknown:
                break;
        }
    }
    return arr.dump();
}

// 把含 [face:id] 标记的文本解析成段（其余为 text 段）
std::vector<ReplySegment> parse_reply_segments(const std::string& text) {
    std::vector<ReplySegment> out;
    std::string cur_text;
    std::size_t i = 0;
    while (i < text.size()) {
        if (text.compare(i, 6, "[face:") == 0) {
            const std::size_t end = text.find(']', i + 6);
            if (end != std::string::npos) {
                if (!cur_text.empty()) {
                    out.push_back({ReplySegment::Kind::kText, std::move(cur_text)});
                    cur_text.clear();
                }
                out.push_back({ReplySegment::Kind::kFace, text.substr(i + 6, end - i - 6)});
                i = end + 1;
                continue;
            }
        }
        cur_text += text[i];
        ++i;
    }
    if (!cur_text.empty()) out.push_back({ReplySegment::Kind::kText, std::move(cur_text)});
    return out;
}

}  // namespace

std::optional<IncomingMessage> parse_message_event(std::string_view json_text) {
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(json_text);
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;  // 非法 JSON：调用方决定如何处理
    }
    if (!j.is_object()) return std::nullopt;

    const auto post_type = json_field_str(j, onebot_keys::kPostType);
    if (post_type != "message" && post_type != "message_sent") {
        return std::nullopt;  // 不是消息事件
    }

    IncomingMessage msg;
    const auto msg_type = json_field_str(j, onebot_keys::kMessageType);
    if (msg_type == "private") {
        msg.type = MessageType::kPrivate;
    } else if (msg_type == "group") {
        msg.type = MessageType::kGroup;
    } else {
        msg.type = MessageType::kUnknown;
    }

    const std::int64_t group_id = json_field_i64(j, onebot_keys::kGroupId);
    const std::int64_t user_id = json_field_i64(j, onebot_keys::kUserId);
    msg.peer_id = (msg.type == MessageType::kGroup) ? group_id : user_id;
    msg.sender_id = user_id;
    msg.self_id = json_field_i64(j, onebot_keys::kSelfId);
    msg.message_id = json_field_i64(j, onebot_keys::kMessageId);
    msg.time = json_field_i64(j, onebot_keys::kTime);
    msg.message_seq = json_field_i64(j, onebot_keys::kMessageSeq);
    msg.group_name = json_field_str(j, onebot_keys::kGroupName);

    nlohmann::json sender = nlohmann::json::object();
    const auto sender_it = j.find(onebot_keys::kSender);
    if (sender_it != j.end() && sender_it->is_object()) sender = *sender_it;
    msg.sender_nickname = json_field_str(sender, onebot_keys::kNickname);
    msg.sender_card = json_field_str(sender, onebot_keys::kCard);
    // 兼容旧字段：群名片优先、昵称回退
    msg.sender_name = msg.sender_card.empty() ? msg.sender_nickname : msg.sender_card;
    msg.sender_role = json_field_str(sender, onebot_keys::kRole);

    // 遍历段数组：保留原始段 + 拼接纯文本 + 判定 @ / 回复
    const auto msg_it = j.find(onebot_keys::kMessage);
    if (msg_it != j.end() && msg_it->is_array()) {
        for (const auto& seg : *msg_it) {
            if (!seg.is_object()) continue;
            const auto type = json_field_str(seg, onebot_keys::kType);
            nlohmann::json data = nlohmann::json::object();
            const auto data_it = seg.find(onebot_keys::kSegmentData);
            if (data_it != seg.end() && data_it->is_object()) data = *data_it;

            MessageSegment s;
            if (type == "text") {
                s.type = SegmentType::kText;
                s.text = json_field_str(data, onebot_keys::kText);
                msg.text += s.text;
            } else if (type == "at") {
                s.type = SegmentType::kAt;
                const auto it = data.find(onebot_keys::kQq);
                if (it != data.end() && it->is_string() &&
                    it->get<std::string>() == "all") {
                    s.target_id = 0;
                } else if (it != data.end()) {
                    s.target_id = json_to_i64(*it);
                }
                if (msg.self_id != 0 && s.target_id == msg.self_id) msg.mentioned = true;
            } else if (type == "image") {
                s.type = SegmentType::kImage;
                s.url = json_field_str(data, onebot_keys::kUrl);
                s.file = json_field_str(data, onebot_keys::kFile);
            } else if (type == "face") {
                s.type = SegmentType::kFace;
                const auto it = data.find(onebot_keys::kId);
                if (it != data.end()) {
                    s.text = it->is_string() ? it->get<std::string>()
                                             : std::to_string(json_to_i64(*it));
                }
            } else if (type == "reply") {
                s.type = SegmentType::kReply;
                s.target_id = json_field_i64(data, onebot_keys::kUserId);
                s.message_id = json_field_i64(data, onebot_keys::kId);
                msg.quoted_message_id = s.message_id;
                if (msg.self_id != 0 && s.target_id == msg.self_id) msg.reply_to_bot = true;
            } else {
                s.type = SegmentType::kUnknown;
            }
            msg.segments.push_back(std::move(s));
        }
    }
    return msg;
}

std::optional<GroupMessage> parse_group_message(std::string_view json_text) {
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(json_text);
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
    if (!j.is_object()) return std::nullopt;

    // 群消息：message_type 为 group，或历史/事件对象里带有效 group_id
    const std::string msg_type = json_field_str(j, onebot_keys::kMessageType);
    const std::int64_t group_id = json_field_i64(j, onebot_keys::kGroupId);
    if (msg_type == "private" || group_id <= 0) return std::nullopt;

    GroupMessage out;
    out.group_id = group_id;
    out.message_id = json_field_i64(j, onebot_keys::kMessageId);
    if (out.message_id == 0) out.message_id = json_field_i64(j, onebot_keys::kRealId);
    if (out.message_id == 0) return std::nullopt;   // 无有效消息 ID 无法去重/定位

    out.user_id = json_field_i64(j, onebot_keys::kUserId);
    nlohmann::json sender = nlohmann::json::object();
    const auto sender_it = j.find(onebot_keys::kSender);
    if (sender_it != j.end() && sender_it->is_object()) sender = *sender_it;
    if (out.user_id == 0) out.user_id = json_field_i64(sender, onebot_keys::kUserId);

    out.time = json_field_i64(j, onebot_keys::kTime);
    out.message_seq = json_field_i64(j, onebot_keys::kMessageSeq);
    out.nickname = json_field_str(sender, onebot_keys::kNickname);
    out.card = json_field_str(sender, onebot_keys::kCard);
    out.role = json_field_str(sender, onebot_keys::kRole);
    out.title = json_field_str(sender, onebot_keys::kTitle);

    const auto msg_it = j.find(onebot_keys::kMessage);
    if (msg_it != j.end()) {
        out.content = summarize_segments_json(*msg_it);
        if (out.content.empty()) {
            out.content = (msg_it->is_array() && !msg_it->empty()) ? "[消息]" : "[空消息]";
        }
        out.segments_json = msg_it->dump();
    } else {
        out.content = json_field_str(j, onebot_keys::kRawMessage);
        out.segments_json = "[]";
    }
    return out;
}

GroupMessage to_group_message(const IncomingMessage& msg) {
    GroupMessage out;
    out.group_id = msg.peer_id;
    out.message_id = msg.message_id;
    out.user_id = msg.sender_id;
    out.time = msg.time;
    out.message_seq = msg.message_seq;
    out.nickname = msg.sender_nickname.empty() ? msg.sender_name : msg.sender_nickname;
    out.card = msg.sender_card;
    out.role = msg.sender_role;
    out.content = format_segments(msg.segments);
    if (out.content.empty()) out.content = "[消息]";
    out.segments_json = serialize_segments_json(msg.segments);
    return out;
}

std::vector<std::string> image_urls_of(const IncomingMessage& msg) {
    std::vector<std::string> refs;
    for (const auto& seg : msg.segments) {
        if (seg.type != SegmentType::kImage) continue;
        if (!seg.url.empty()) refs.push_back(seg.url);           // 优先 url（SnowLuma 直接给下载地址）
        else if (!seg.file.empty()) refs.push_back(seg.file);    // 退化 file（走 get_image）
    }
    return refs;
}

std::string format_segments(const std::vector<MessageSegment>& segments) {
    std::string out;
    for (const auto& s : segments) {
        switch (s.type) {
            case SegmentType::kText:
                out += s.text;
                break;
            case SegmentType::kAt:
                if (s.target_id == 0) out += "[@全体成员]";
                else out += "[@" + std::to_string(s.target_id) + "]";
                break;
            case SegmentType::kImage:
                out += "[图片]";
                break;
            case SegmentType::kFace:
                out += "[表情]";
                break;
            case SegmentType::kReply:
            case SegmentType::kUnknown:
                break;
        }
    }
    return out;
}

std::string role_display_name(const std::string& role) {
    if (role == "owner") return "群主";
    if (role == "admin") return "管理员";
    if (role == "member") return "普通成员";
    return role;
}

std::string format_group_message_line(const GroupMessage& msg) {
    std::string name = msg.card.empty() ? msg.nickname : msg.card;
    if (name.empty()) name = std::to_string(msg.user_id);
    std::string label = name;
    if (!msg.card.empty() && !msg.nickname.empty() && msg.nickname != msg.card) {
        label += "（昵称:" + msg.nickname + "）";
    }
    label += "(QQ:" + std::to_string(msg.user_id);
    const std::string role = role_display_name(msg.role);
    if (!role.empty()) label += "，" + role;
    label += ")";
    return "[" + format_local_time(msg.time) + "] " + label + "：" + msg.content;
}

std::vector<std::vector<ReplySegment>> build_reply(const std::string& text, int limit) {
    std::vector<std::vector<ReplySegment>> messages;
    if (text.empty()) return messages;
    if (limit <= 0) {
        messages.push_back(parse_reply_segments(text));
        return messages;
    }

    std::vector<ReplySegment> cur;
    std::size_t cur_len = 0;

    auto flush = [&]() {
        if (!cur.empty()) {
            messages.push_back(std::move(cur));
            cur.clear();
            cur_len = 0;
        }
    };

    for (auto& seg : parse_reply_segments(text)) {
        if (seg.kind == ReplySegment::Kind::kFace) {
            const std::size_t len = seg.data.size() + 8;   // "[face:…]" 的近似长度
            if (cur_len + len > static_cast<std::size_t>(limit) && !cur.empty()) flush();
            cur.push_back(std::move(seg));
            cur_len += len;
            continue;
        }
        // text 段：未超限直接累积，超限内部切分
        if (seg.data.size() <= static_cast<std::size_t>(limit)) {
            if (cur_len + seg.data.size() > static_cast<std::size_t>(limit)) flush();
            cur_len += seg.data.size();
            cur.push_back(std::move(seg));
            continue;
        }
        for (auto& part : split_text_by_limit(seg.data, limit)) {
            if (cur_len + part.size() > static_cast<std::size_t>(limit)) flush();
            cur_len += part.size();
            cur.push_back({ReplySegment::Kind::kText, std::move(part)});
        }
    }
    flush();
    return messages;
}

namespace {

// ASCII 大小写不敏感匹配（避免 to_lower 处理多字节字符时受 locale 影响）
bool marker_at(const std::string& text, std::size_t pos, const std::string& marker) {
    if (pos + marker.size() > text.size()) return false;
    for (std::size_t i = 0; i < marker.size(); ++i) {
        unsigned char a = static_cast<unsigned char>(text[pos + i]);
        unsigned char b = static_cast<unsigned char>(marker[i]);
        if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

// 查找下一个静默标记，返回位置；未找到返回 npos，并通过 len 返回标记长度
std::size_t find_noreply_marker(const std::string& text, std::size_t start, std::size_t& len) {
    static const char* kMarkers[] = {"[[noreply]]", "[[no_reply]]"};
    for (std::size_t i = start; i < text.size(); ++i) {
        for (const char* marker : kMarkers) {
            const std::string m(marker);
            if (marker_at(text, i, m)) {
                len = m.size();
                return i;
            }
        }
    }
    len = 0;
    return std::string::npos;
}

}  // namespace

bool is_noreply(const std::string& reply) {
    std::size_t len = 0;
    return find_noreply_marker(reply, 0, len) != std::string::npos;
}

std::string strip_noreply_markers(const std::string& reply) {
    std::string out;
    std::size_t cursor = 0;
    while (cursor < reply.size()) {
        std::size_t len = 0;
        const std::size_t pos = find_noreply_marker(reply, cursor, len);
        if (pos == std::string::npos) {
            out.append(reply, cursor, std::string::npos);
            break;
        }
        out.append(reply, cursor, pos - cursor);
        cursor = pos + len;
    }
    return trim_chars(out, " \n\r\t`\"'");
}

std::vector<std::string> split_bubbles(const std::string& reply, int max_bubbles) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    const std::string marker = "[[split]]";
    while (true) {
        const std::size_t pos = reply.find(marker, start);
        const std::string seg = (pos == std::string::npos) ? reply.substr(start)
                                                           : reply.substr(start, pos - start);
        const std::string t = trim_chars(seg, " \n\r\t`\"'");
        if (!t.empty()) parts.push_back(t);
        if (pos == std::string::npos) break;
        start = pos + marker.size();
    }
    if (parts.empty()) return parts;
    if (max_bubbles > 0 && static_cast<int>(parts.size()) > max_bubbles) {
        std::string tail;
        for (std::size_t i = static_cast<std::size_t>(max_bubbles - 1); i < parts.size(); ++i) {
            tail += parts[i];
            tail += '\n';
        }
        parts.resize(static_cast<std::size_t>(max_bubbles - 1));
        parts.push_back(trim_chars(tail, " \n\r\t`\"'"));
    }
    return parts;
}

}  // namespace qlume
