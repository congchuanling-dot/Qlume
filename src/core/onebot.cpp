#include "qlume/core/onebot.hpp"

#include <algorithm>
#include <string_view>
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
            case SegmentType::kForward:
                arr.push_back({{onebot_keys::kType, "forward"},
                               {onebot_keys::kSegmentData, {{"id", s.forward_id}}}});
                break;
            case SegmentType::kFile:
                arr.push_back({{onebot_keys::kType, "file"},
                               {onebot_keys::kSegmentData,
                                {{onebot_keys::kFile, s.file},
                                 {onebot_keys::kUrl, s.url},
                                 {"file_id", s.file_id},
                                 {onebot_keys::kName, s.name}}}});
                break;
            case SegmentType::kVideo:
                arr.push_back({{onebot_keys::kType, "video"},
                               {onebot_keys::kSegmentData,
                                {{onebot_keys::kFile, s.file}, {onebot_keys::kUrl, s.url}}}});
                break;
            case SegmentType::kRecord:
                arr.push_back({{onebot_keys::kType, "record"},
                               {onebot_keys::kSegmentData,
                                {{onebot_keys::kFile, s.file}, {onebot_keys::kUrl, s.url}}}});
                break;
            case SegmentType::kUnknown:
                break;
        }
    }
    return arr.dump();
}

bool all_digits(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

bool valid_token_id(const std::string& s, bool allow_dash) {
    if (s.empty() || s.size() > 40) return false;
    for (unsigned char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || (allow_dash && c == '-');
        if (!ok) return false;
    }
    return true;
}

// 把含 [face:id] / [at:QQ] / [sticker:ID] / [image:path] 标记的文本解析成段
std::vector<ReplySegment> parse_reply_segments(const std::string& text) {
    struct Marker {
        const char* prefix;
        ReplySegment::Kind kind;
    };
    static const Marker kMarkers[] = {
        {"[face:", ReplySegment::Kind::kFace},
        {"[at:", ReplySegment::Kind::kAt},
        {"[sticker:", ReplySegment::Kind::kSticker},
        {"[image:", ReplySegment::Kind::kImage},
    };

    std::vector<ReplySegment> out;
    std::string cur_text;
    std::size_t i = 0;
    while (i < text.size()) {
        bool matched = false;
        for (const auto& marker : kMarkers) {
            const std::size_t plen = std::char_traits<char>::length(marker.prefix);
            if (text.compare(i, plen, marker.prefix) != 0) continue;
            const std::size_t end = text.find(']', i + plen);
            if (end == std::string::npos) continue;
            const std::string val =
                trim_whitespace(text.substr(i + plen, end - i - plen));
            bool ok = false;
            switch (marker.kind) {
                case ReplySegment::Kind::kFace:
                    ok = !val.empty() && val.size() <= 20;
                    break;
                case ReplySegment::Kind::kAt:
                    ok = val == "all" || (all_digits(val) && val.size() <= 20);
                    break;
                case ReplySegment::Kind::kSticker:
                    ok = valid_token_id(val, true) && val.size() <= 40;
                    break;
                case ReplySegment::Kind::kImage:
                    ok = !val.empty() && val.size() <= 512;
                    break;
                default:
                    break;
            }
            if (!ok) continue;
            if (!cur_text.empty()) {
                out.push_back({ReplySegment::Kind::kText, std::move(cur_text)});
                cur_text.clear();
            }
            out.push_back({marker.kind, val});
            i = end + 1;
            matched = true;
            break;
        }
        if (matched) continue;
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
                if (s.target_id == 0) s.target_id = json_field_i64(data, onebot_keys::kQq);
                s.message_id = json_field_i64(data, onebot_keys::kId);
                msg.quoted_message_id = s.message_id;
                if (msg.self_id != 0 && s.target_id == msg.self_id) msg.reply_to_bot = true;
            } else if (type == "forward") {
                s.type = SegmentType::kForward;
                s.forward_id = json_field_str(data, "id");
                if (s.forward_id.empty()) s.forward_id = json_field_str(data, "res_id");
                if (s.forward_id.empty()) s.forward_id = json_field_str(data, "file");
            } else if (type == "file") {
                s.type = SegmentType::kFile;
                s.file = json_field_str(data, onebot_keys::kFile);
                s.url = json_field_str(data, onebot_keys::kUrl);
                s.file_id = json_field_str(data, "file_id");
                s.name = json_field_str(data, onebot_keys::kName);
                if (s.name.empty()) s.name = json_field_str(data, onebot_keys::kFile);
                if (s.file.empty()) s.file = s.file_id;
            } else if (type == "video") {
                s.type = SegmentType::kVideo;
                s.file = json_field_str(data, onebot_keys::kFile);
                s.url = json_field_str(data, onebot_keys::kUrl);
                s.file_id = json_field_str(data, "file_id");
            } else if (type == "record" || type == "voice") {
                s.type = SegmentType::kRecord;
                s.file = json_field_str(data, onebot_keys::kFile);
                s.url = json_field_str(data, onebot_keys::kUrl);
                s.file_id = json_field_str(data, "file_id");
            } else {
                s.type = SegmentType::kUnknown;
            }
            msg.segments.push_back(std::move(s));
        }
    }
    return msg;
}

std::optional<RecallNotice> parse_recall_event(std::string_view json_text) {
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(json_text);
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
    if (!j.is_object() || json_field_str(j, onebot_keys::kPostType) != "notice") {
        return std::nullopt;
    }
    const std::string notice_type = json_field_str(j, "notice_type");
    if (notice_type != "group_recall" && notice_type != "friend_recall") {
        return std::nullopt;
    }
    RecallNotice out;
    out.is_group = notice_type == "group_recall";
    out.group_id = out.is_group ? json_field_i64(j, onebot_keys::kGroupId) : 0;
    out.message_id = json_field_i64(j, onebot_keys::kMessageId);
    out.user_id = json_field_i64(j, onebot_keys::kUserId);
    if (out.message_id == 0) return std::nullopt;
    return out;
}

std::optional<InputStatusNotice> parse_input_status_event(std::string_view json_text) {
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(json_text);
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
    if (!j.is_object() || json_field_str(j, onebot_keys::kPostType) != "notice") {
        return std::nullopt;
    }
    if (json_field_str(j, "notice_type") != "notify" ||
        json_field_str(j, "sub_type") != "input_status") {
        return std::nullopt;
    }
    InputStatusNotice out;
    out.user_id = json_field_i64(j, onebot_keys::kUserId);
    out.event_type = json_field_i64(j, "event_type");
    if (json_field_str(j, "event_type").empty() && j.find("event_type") == j.end()) {
        out.event_type = 1;
    }
    return out;
}

std::optional<QuotedMessageInfo> parse_quoted_message(std::string_view data_json) {
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(data_json);
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
    if (!j.is_object()) return std::nullopt;
    QuotedMessageInfo out;
    nlohmann::json sender = nlohmann::json::object();
    const auto sender_it = j.find(onebot_keys::kSender);
    if (sender_it != j.end() && sender_it->is_object()) sender = *sender_it;
    out.user_id = json_field_i64(sender, onebot_keys::kUserId);
    if (out.user_id == 0) out.user_id = json_field_i64(j, onebot_keys::kUserId);
    out.sender_name = json_field_str(sender, onebot_keys::kCard);
    if (out.sender_name.empty()) out.sender_name = json_field_str(sender, onebot_keys::kNickname);
    const auto msg_it = j.find(onebot_keys::kMessage);
    if (msg_it != j.end()) {
        out.text = summarize_segments_json(*msg_it);
        if (msg_it->is_array()) {
            for (const auto& segment : *msg_it) {
                if (json_field_str(segment, onebot_keys::kType) != "image") continue;
                auto data = segment.find(onebot_keys::kData);
                if (data == segment.end() || !data->is_object()) continue;
                auto ref = json_field_str(*data, onebot_keys::kUrl);
                if (ref.empty()) ref = json_field_str(*data, onebot_keys::kFile);
                out.image_refs.push_back(ref);
            }
        }
    } else {
        out.text = json_field_str(j, onebot_keys::kRawMessage);
    }
    return out;
}

std::vector<ForwardNode> parse_forward_nodes(std::string_view data_json) {
    std::vector<ForwardNode> out;
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(data_json);
    } catch (const nlohmann::json::exception&) {
        return out;
    }
    if (!j.is_object()) return out;
    const nlohmann::json* arr = nullptr;
    const auto msg_it = j.find("messages");
    if (msg_it != j.end() && msg_it->is_array()) arr = &(*msg_it);
    if (arr == nullptr) {
        const auto alt_it = j.find(onebot_keys::kMessage);
        if (alt_it != j.end() && alt_it->is_array()) arr = &(*alt_it);
    }
    if (arr == nullptr) return out;

    for (const auto& node : *arr) {
        if (!node.is_object()) continue;
        if (out.size() >= 80) break;
        ForwardNode n;
        nlohmann::json sender = nlohmann::json::object();
        const auto sender_it = node.find(onebot_keys::kSender);
        if (sender_it != node.end() && sender_it->is_object()) sender = *sender_it;
        n.user_id = json_field_i64(sender, onebot_keys::kUserId);
        if (n.user_id == 0) n.user_id = json_field_i64(node, onebot_keys::kUserId);
        n.sender_name = json_field_str(sender, onebot_keys::kCard);
        if (n.sender_name.empty()) n.sender_name = json_field_str(sender, onebot_keys::kNickname);
        const auto m_it = node.find(onebot_keys::kMessage);
        if (m_it != node.end()) {
            n.text = summarize_segments_json(*m_it);
            if (m_it->is_array()) {
                for (const auto& seg : *m_it) {
                    if (!seg.is_object()) continue;
                    const std::string type = json_field_str(seg, onebot_keys::kType);
                    nlohmann::json data = nlohmann::json::object();
                    const auto d_it = seg.find(onebot_keys::kSegmentData);
                    if (d_it != seg.end() && d_it->is_object()) data = *d_it;
                    if (type == "image") {
                        std::string ref = json_field_str(data, onebot_keys::kUrl);
                        if (ref.empty()) ref = json_field_str(data, onebot_keys::kFile);
                        if (!ref.empty()) n.image_refs.push_back(ref);
                    } else if (type == "forward") {
                        std::string id = json_field_str(data, "id");
                        if (id.empty()) id = json_field_str(data, "res_id");
                        if (id.empty()) id = json_field_str(data, onebot_keys::kFile);
                        if (!id.empty()) n.nested_forward_ids.push_back(id);
                    }
                }
            }
        } else {
            n.text = json_field_str(node, "content");
        }
        out.push_back(std::move(n));
    }
    return out;
}

std::vector<MediaRef> media_refs_of(const IncomingMessage& msg) {
    std::vector<MediaRef> out;
    for (const auto& s : msg.segments) {
        if (s.type != SegmentType::kFile && s.type != SegmentType::kVideo &&
            s.type != SegmentType::kRecord) {
            continue;
        }
        MediaRef ref;
        ref.type = s.type;
        ref.url = s.url;
        ref.file = s.file;
        ref.file_id = s.file_id;
        ref.name = s.name;
        if (!ref.url.empty() || !ref.file.empty() || !ref.file_id.empty()) {
            out.push_back(std::move(ref));
        }
    }
    return out;
}

std::vector<std::string> forward_ids_of(const IncomingMessage& msg) {
    std::vector<std::string> out;
    for (const auto& s : msg.segments) {
        if (s.type == SegmentType::kForward && !s.forward_id.empty()) {
            out.push_back(s.forward_id);
        }
    }
    return out;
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
            case SegmentType::kForward:
                out += "[合并转发]";
                break;
            case SegmentType::kFile:
                out += "[文件]";
                break;
            case SegmentType::kVideo:
                out += "[视频]";
                break;
            case SegmentType::kRecord:
                out += "[语音]";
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

void address_group_reply(std::vector<ReplySegment>& parts, std::int64_t sender,
                         const std::string& name, std::int64_t message_id, bool first) {
    using Kind = ReplySegment::Kind;
    if (parts.empty() || parts.front().kind == Kind::kRecord) return;
    // SnowLuma 在 reply 与 at 并存时会补一次提及。只有缺失发送者时才退回引用。
    if (sender <= 0) {
        if (first && message_id) parts.insert(parts.begin(), {Kind::kReply, std::to_string(message_id)});
        return;
    }
    const auto qq = std::to_string(sender);
    parts.erase(std::remove_if(parts.begin(), parts.end(), [&](const auto& part) {
        return part.kind == Kind::kAt && (part.data == qq || part.data == "all");
    }), parts.end());
    // 只去掉明确指向本次提问者的前缀，避免误删邮箱、正文和其他成员的名字。
    if (!parts.empty() && parts.front().kind == Kind::kText) {
        auto& text = parts.front().data;
        text = trim_whitespace(text);
        auto remove_prefix = [&](const std::string& token, bool bracketed) {
            if (text.rfind(token, 0) != 0) return false;
            std::string_view rest(text);
            rest.remove_prefix(token.size());
            bool boundary = bracketed || rest.empty();
            for (std::string_view sep : {" ", "\t", "\n", "\r", "，", ",", "：", ":", "、", "　"}) {
                if (rest.substr(0, sep.size()) != sep) continue;
                rest.remove_prefix(sep.size());
                boundary = true;
                break;
            }
            if (boundary) text = trim_whitespace(std::string(rest));
            return boundary;
        };
        for (const auto& label : {name, qq}) {
            if (label.empty()) continue;
            if (remove_prefix("[@" + label + "]", true) ||
                remove_prefix("[CQ:at,qq=" + qq + "]", true) ||
                remove_prefix("@" + label, false) || remove_prefix("＠" + label, false)) break;
        }
        if (text.empty()) parts.erase(parts.begin());
    }
    if (!first || parts.empty()) return;
    parts.insert(parts.begin(), {Kind::kAt, qq});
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
        if (seg.kind != ReplySegment::Kind::kText) {
            const std::size_t len = seg.data.size() + 8;   // 特殊标记的近似长度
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

std::string strip_markdown_light(const std::string& text) {
    std::string out;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t nl = text.find('\n', start);
        std::string line = (nl == std::string::npos) ? text.substr(start)
                                                     : text.substr(start, nl - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string trimmed = trim_whitespace(line);
        if (trimmed.rfind("```", 0) != 0) {
            // 去掉行内粗体标记 **，不处理其它 Markdown 语法
            std::string cleaned;
            for (std::size_t i = 0; i < line.size();) {
                if (i + 1 < line.size() && line[i] == '*' && line[i + 1] == '*') {
                    i += 2;
                    continue;
                }
                cleaned += line[i];
                ++i;
            }
            if (!out.empty()) out += '\n';
            out += cleaned;
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return trim_chars(out, " \n\r\t");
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

namespace {

std::vector<std::string> split_by_char_limit(const std::string& text, int max_chars) {
    std::vector<std::string> out;
    if (max_chars <= 0) {
        if (!text.empty()) out.push_back(text);
        return out;
    }
    std::size_t start = 0;
    std::size_t i = 0;
    int count = 0;
    while (i < text.size()) {
        std::size_t len = utf8_char_bytes(static_cast<unsigned char>(text[i]));
        if (i + len > text.size()) len = 1;
        if (count >= max_chars) {
            out.push_back(text.substr(start, i - start));
            start = i;
            count = 0;
        }
        i += len;
        ++count;
    }
    if (start < text.size()) out.push_back(text.substr(start));
    return out;
}

// 按中英文句末标点拆句，保留标点
std::vector<std::string> split_sentences(const std::string& text) {
    static const char* kEnds[] = {"。", "！", "？", "!", "?", "；", ";", "…"};
    std::vector<std::string> out;
    std::size_t start = 0;
    std::size_t i = 0;
    while (i < text.size()) {
        std::size_t matched = 0;
        for (const char* e : kEnds) {
            const std::size_t elen = std::char_traits<char>::length(e);
            if (text.compare(i, elen, e) == 0) {
                matched = elen;
                break;
            }
        }
        if (matched > 0) {
            const std::size_t end = i + matched;
            const std::string part = trim_whitespace(text.substr(start, end - start));
            if (!part.empty()) out.push_back(part);
            start = end;
            i = end;
            continue;
        }
        i += utf8_char_bytes(static_cast<unsigned char>(text[i]));
    }
    if (start < text.size()) {
        const std::string part = trim_whitespace(text.substr(start));
        if (!part.empty()) out.push_back(part);
    }
    if (out.empty() && !trim_whitespace(text).empty()) out.push_back(trim_whitespace(text));
    return out;
}

}  // namespace

std::vector<std::string> split_chat_bubbles(const std::string& reply, int max_bubbles,
                                            int soft_chars) {
    if (reply.find("[[split]]") != std::string::npos) {
        return split_bubbles(reply, max_bubbles);
    }
    const std::string trimmed = trim_chars(reply, " \n\r\t");
    if (trimmed.empty()) return {};
    if (soft_chars <= 0 || static_cast<int>(utf8_char_count(trimmed)) <= soft_chars) {
        return {trimmed};
    }

    // 先按段落拆，再把过长段落按句子/字数拆成单元
    std::vector<std::string> units;
    std::size_t start = 0;
    while (start <= trimmed.size()) {
        const std::size_t nl = trimmed.find('\n', start);
        const std::string line = trim_whitespace(
            nl == std::string::npos ? trimmed.substr(start) : trimmed.substr(start, nl - start));
        if (!line.empty()) {
            if (static_cast<int>(utf8_char_count(line)) <= soft_chars) {
                units.push_back(line);
            } else {
                for (const auto& sent : split_sentences(line)) {
                    if (static_cast<int>(utf8_char_count(sent)) <= soft_chars) {
                        units.push_back(sent);
                    } else {
                        for (auto& chunk : split_by_char_limit(sent, soft_chars)) {
                            const std::string t = trim_whitespace(chunk);
                            if (!t.empty()) units.push_back(t);
                        }
                    }
                }
            }
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    if (units.empty()) return {trimmed};

    // 把单元合并成尽量接近 soft_chars 的气泡
    std::vector<std::string> bubbles;
    std::string cur;
    int cur_len = 0;
    for (const auto& unit : units) {
        const int ulen = static_cast<int>(utf8_char_count(unit));
        if (cur.empty()) {
            cur = unit;
            cur_len = ulen;
        } else if (cur_len + 1 + ulen <= soft_chars) {
            cur += '\n';
            cur += unit;
            cur_len += 1 + ulen;
        } else {
            bubbles.push_back(cur);
            cur = unit;
            cur_len = ulen;
        }
    }
    if (!cur.empty()) bubbles.push_back(cur);

    if (max_bubbles > 0 && static_cast<int>(bubbles.size()) > max_bubbles) {
        std::string tail;
        for (std::size_t i = static_cast<std::size_t>(max_bubbles - 1); i < bubbles.size(); ++i) {
            if (!tail.empty()) tail += '\n';
            tail += bubbles[i];
        }
        bubbles.resize(static_cast<std::size_t>(max_bubbles - 1));
        bubbles.push_back(tail);
    }
    return bubbles;
}

}  // namespace qlume
