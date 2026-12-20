#include "qlume/core/onebot.hpp"

#include <cctype>
#include <ctime>

#include <nlohmann/json.hpp>

namespace qlume {

namespace {

// 把 OneBot 里以字符串形式携带的 QQ 号/消息 id 安全转成整数（支持负值）
std::int64_t parse_i64(const std::string& s) {
    if (s.empty()) return 0;
    try {
        return std::stoll(s);
    } catch (...) {
        return 0;
    }
}

// 把 JSON 里可能是字符串或数字的值安全转成 int64（OneBot 中 QQ 号常为字符串）
std::int64_t json_i64(const nlohmann::json& v) {
    if (v.is_string()) return parse_i64(v.get<std::string>());
    if (v.is_number_integer()) return v.get<std::int64_t>();
    if (v.is_number_unsigned()) return static_cast<std::int64_t>(v.get<std::uint64_t>());
    return 0;
}

// 读取对象字段并转 int64；字段不存在/类型不符返回 0
std::int64_t field_i64(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object()) return 0;
    const auto it = obj.find(key);
    if (it == obj.end()) return 0;
    return json_i64(*it);
}

// 读取对象字符串字段；不存在/不是字符串返回空串
std::string field_str(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object()) return {};
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) return {};
    return it->get<std::string>();
}

// 把 OneBot 消息段数组（或 CQ 字符串）转成可读文本摘要，供存储与群上下文展示
std::string summarize_segments_json(const nlohmann::json& message) {
    if (message.is_string()) return message.get<std::string>();
    if (!message.is_array()) return {};
    std::string out;
    for (const auto& seg : message) {
        if (!seg.is_object()) continue;
        const std::string type = field_str(seg, "type");
        nlohmann::json data = nlohmann::json::object();
        const auto data_it = seg.find("data");
        if (data_it != seg.end() && data_it->is_object()) data = *data_it;

        if (type == "text") {
            out += field_str(data, "text");
        } else if (type == "image") {
            out += "[图片]";
        } else if (type == "face") {
            out += "[表情]";
        } else if (type == "at") {
            const auto it = data.find("qq");
            if (it != data.end() && it->is_string() && it->get<std::string>() == "all") {
                out += "[@全体成员]";
            } else {
                const std::string name = field_str(data, "name");
                if (!name.empty()) out += "[@" + name + "]";
                else if (it != data.end()) out += "[@" + std::to_string(json_i64(*it)) + "]";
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
                arr.push_back({{"type", "text"}, {"data", {{"text", s.text}}}});
                break;
            case SegmentType::kAt:
                arr.push_back({{"type", "at"},
                               {"data", {{"qq", s.target_id == 0 ? "all"
                                                                 : std::to_string(s.target_id)}}}});
                break;
            case SegmentType::kImage:
                arr.push_back({{"type", "image"}, {"data", {{"url", s.url}, {"file", s.file}}}});
                break;
            case SegmentType::kFace:
                arr.push_back({{"type", "face"}, {"data", {{"id", s.text}}}});
                break;
            case SegmentType::kReply:
                arr.push_back({{"type", "reply"},
                               {"data", {{"id", std::to_string(s.message_id)}}}});
                break;
            case SegmentType::kUnknown:
                break;
        }
    }
    return arr.dump();
}

// 判断 text[pos] 是否是可断句标点的起点，返回其占用字节数（0 表示不是）
std::size_t punct_len(const std::string& text, std::size_t pos) {
    if (pos >= text.size()) return 0;
    const unsigned char c = static_cast<unsigned char>(text[pos]);
    if (c == '\n' || c == ' ' || c == '!' || c == '?' || c == ';' ||
        c == ':' || c == ',' || c == '.') {
        return 1;
    }
    // 中文标点（UTF-8 三字节）：。！？；，、
    static const char* kZh[] = {
        "\xE3\x80\x82", "\xEF\xBC\x81", "\xEF\xBC\x9F",
        "\xEF\xBC\x9B", "\xEF\xBC\x8C", "\xE3\x80\x81",
    };
    if (pos + 3 <= text.size()) {
        for (const char* p : kZh) {
            if (text.compare(pos, 3, p, 3) == 0) return 3;
        }
    }
    return 0;
}

// 把一段纯文本按 limit 切成若干子串（标点优先、UTF-8 边界兜底），每段 ≤ limit
std::vector<std::string> split_text(const std::string& text, int limit) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t remaining = text.size() - start;
        if (remaining <= static_cast<std::size_t>(limit)) {
            parts.push_back(text.substr(start));
            break;
        }
        const std::size_t max_cut = start + static_cast<std::size_t>(limit);
        std::size_t cut = std::string::npos;
        std::size_t plen = 0;
        for (std::size_t pos = max_cut; pos > start; --pos) {
            plen = punct_len(text, pos);
            if (plen > 0) {
                cut = pos;
                break;
            }
        }
        if (cut == std::string::npos) {
            cut = max_cut;
            while (cut > start && (static_cast<unsigned char>(text[cut]) & 0xC0u) == 0x80u) {
                --cut;
            }
            plen = 0;
        }
        parts.push_back(text.substr(start, cut - start + plen));
        start = cut + plen;
    }
    return parts;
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

    const auto post_type = field_str(j, "post_type");
    if (post_type != "message" && post_type != "message_sent") {
        return std::nullopt;  // 不是消息事件
    }

    IncomingMessage msg;
    const auto msg_type = field_str(j, "message_type");
    if (msg_type == "private") {
        msg.type = MessageType::kPrivate;
    } else if (msg_type == "group") {
        msg.type = MessageType::kGroup;
    } else {
        msg.type = MessageType::kUnknown;
    }

    const std::int64_t group_id = field_i64(j, "group_id");
    const std::int64_t user_id = field_i64(j, "user_id");
    msg.peer_id = (msg.type == MessageType::kGroup) ? group_id : user_id;
    msg.sender_id = user_id;
    msg.self_id = field_i64(j, "self_id");
    msg.message_id = field_i64(j, "message_id");
    msg.time = field_i64(j, "time");
    msg.message_seq = field_i64(j, "message_seq");
    msg.group_name = field_str(j, "group_name");

    nlohmann::json sender = nlohmann::json::object();
    const auto sender_it = j.find("sender");
    if (sender_it != j.end() && sender_it->is_object()) sender = *sender_it;
    msg.sender_nickname = field_str(sender, "nickname");
    msg.sender_card = field_str(sender, "card");
    // 兼容旧字段：群名片优先、昵称回退
    msg.sender_name = msg.sender_card.empty() ? msg.sender_nickname : msg.sender_card;
    msg.sender_role = field_str(sender, "role");

    // 遍历段数组：保留原始段 + 拼接纯文本 + 判定 @ / 回复
    const auto msg_it = j.find("message");
    if (msg_it != j.end() && msg_it->is_array()) {
        for (const auto& seg : *msg_it) {
            if (!seg.is_object()) continue;
            const auto type = field_str(seg, "type");
            nlohmann::json data = nlohmann::json::object();
            const auto data_it = seg.find("data");
            if (data_it != seg.end() && data_it->is_object()) data = *data_it;

            MessageSegment s;
            if (type == "text") {
                s.type = SegmentType::kText;
                s.text = field_str(data, "text");
                msg.text += s.text;
            } else if (type == "at") {
                s.type = SegmentType::kAt;
                const auto it = data.find("qq");
                if (it != data.end() && it->is_string() &&
                    it->get<std::string>() == "all") {
                    s.target_id = 0;
                } else if (it != data.end()) {
                    s.target_id = json_i64(*it);
                }
                if (msg.self_id != 0 && s.target_id == msg.self_id) msg.mentioned = true;
            } else if (type == "image") {
                s.type = SegmentType::kImage;
                s.url = field_str(data, "url");
                s.file = field_str(data, "file");
            } else if (type == "face") {
                s.type = SegmentType::kFace;
                const auto it = data.find("id");
                if (it != data.end()) {
                    s.text = it->is_string() ? it->get<std::string>()
                                             : std::to_string(json_i64(*it));
                }
            } else if (type == "reply") {
                s.type = SegmentType::kReply;
                s.target_id = field_i64(data, "user_id");
                s.message_id = field_i64(data, "id");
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
    const std::string msg_type = field_str(j, "message_type");
    const std::int64_t group_id = field_i64(j, "group_id");
    if (msg_type == "private" || group_id <= 0) return std::nullopt;

    GroupMessage out;
    out.group_id = group_id;
    out.message_id = field_i64(j, "message_id");
    if (out.message_id == 0) out.message_id = field_i64(j, "real_id");
    if (out.message_id == 0) return std::nullopt;   // 无有效消息 ID 无法去重/定位

    out.user_id = field_i64(j, "user_id");
    nlohmann::json sender = nlohmann::json::object();
    const auto sender_it = j.find("sender");
    if (sender_it != j.end() && sender_it->is_object()) sender = *sender_it;
    if (out.user_id == 0) out.user_id = field_i64(sender, "user_id");

    out.time = field_i64(j, "time");
    out.message_seq = field_i64(j, "message_seq");
    out.nickname = field_str(sender, "nickname");
    out.card = field_str(sender, "card");
    out.role = field_str(sender, "role");
    out.title = field_str(sender, "title");

    const auto msg_it = j.find("message");
    if (msg_it != j.end()) {
        out.content = summarize_segments_json(*msg_it);
        if (out.content.empty()) {
            out.content = (msg_it->is_array() && !msg_it->empty()) ? "[消息]" : "[空消息]";
        }
        out.segments_json = msg_it->dump();
    } else {
        out.content = field_str(j, "raw_message");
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

std::string format_local_time(std::int64_t epoch_seconds) {
    if (epoch_seconds <= 0) return "未知时间";
    const std::time_t t = static_cast<std::time_t>(epoch_seconds);
    std::tm tm_buf{};
#ifdef _MSC_VER
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    char buf[32] = {};
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_buf);
    return buf;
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
        for (auto& part : split_text(seg.data, limit)) {
            if (cur_len + part.size() > static_cast<std::size_t>(limit)) flush();
            cur_len += part.size();
            cur.push_back({ReplySegment::Kind::kText, std::move(part)});
        }
    }
    flush();
    return messages;
}

namespace {

std::string trim_reply(const std::string& s) {
    const auto is_trim = [](char c) {
        return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '`' || c == '"' ||
               c == '\'';
    };
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && is_trim(s[b])) ++b;
    while (e > b && is_trim(s[e - 1])) --e;
    return s.substr(b, e - b);
}

std::string to_lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

bool is_noreply(const std::string& reply) {
    const std::string t = to_lower(trim_reply(reply));
    return t == "[[noreply]]" || t == "[[no_reply]]";
}

std::vector<std::string> split_bubbles(const std::string& reply, int max_bubbles) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    const std::string marker = "[[split]]";
    while (true) {
        const std::size_t pos = reply.find(marker, start);
        const std::string seg = (pos == std::string::npos) ? reply.substr(start)
                                                           : reply.substr(start, pos - start);
        const std::string t = trim_reply(seg);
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
        parts.push_back(trim_reply(tail));
    }
    return parts;
}

}  // namespace qlume
