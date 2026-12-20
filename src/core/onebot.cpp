#include "qlume/core/onebot.hpp"

#include <cctype>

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

// 把 JSON 里可能是字符串或数字的值安全转成 int64（OneBot 中 QQ 号常为字符串）
std::int64_t json_i64(const nlohmann::json& v) {
    if (v.is_string()) return parse_i64(v.get<std::string>());
    if (v.is_number_integer()) return v.get<std::int64_t>();
    return 0;
}

// 判断 text[pos] 是否是可断句标点的起点，返回其占用字节数（0 表示不是）
std::size_t punct_len(const std::string& text, std::size_t pos) {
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
    msg.message_id = j.value("message_id", std::int64_t{0});

    const auto& sender = j.value("sender", nlohmann::json::object());
    std::string name = sender.value("card", "");
    if (name.empty()) name = sender.value("nickname", "");
    msg.sender_name = std::move(name);
    msg.sender_role = sender.value("role", "");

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
            s.file = seg.at("data").value("file", "");
        } else if (type == "face") {
            s.type = SegmentType::kFace;
            s.text = seg.at("data").value("id", "");
        } else if (type == "reply") {
            s.type = SegmentType::kReply;
            const auto& data = seg.at("data");
            s.target_id = json_i64(data.value("user_id", nlohmann::json()));
            s.message_id = json_i64(data.value("id", nlohmann::json()));
            msg.quoted_message_id = s.message_id;
            if (s.target_id == msg.self_id) msg.reply_to_bot = true;
        } else {
            s.type = SegmentType::kUnknown;
        }
        msg.segments.push_back(std::move(s));
    }
    return msg;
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
