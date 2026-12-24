#include "qlume/conversation.hpp"

#include "qlume/core/reminders.hpp"
#include "qlume/core/voice_reply.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <unordered_set>

#include "qlume/core/extractor.hpp"
#include "qlume/net/extensions.hpp"
#include "qlume/util/string_utils.hpp"
#include "qlume/util/time_utils.hpp"

namespace qlume {

namespace {

// 只提前发送完整句子，保留不完整的控制标记与代码块供下次增量拼接。
std::size_t sentence_boundary(const std::string& text, int soft_chars) {
    if (text.size() < 20 && (soft_chars <= 0 || text.size() < static_cast<std::size_t>(soft_chars))) {
        return 0;
    }
    std::size_t boundary = 0;
    for (const std::string_view end : {"。", "！", "？", "!", "?", "；", ";", "…", "\n"}) {
        const auto pos = text.rfind(end);
        if (pos != std::string::npos) boundary = (std::max)(boundary, pos + end.size());
    }
    if (!boundary) return 0;
    const auto prefix = text.substr(0, boundary);
    const auto open = prefix.rfind('[');
    if (open != std::string::npos && prefix.find(']', open) == std::string::npos) return 0;
    if (utf8_char_count(prefix) >= 20 ||
        (soft_chars > 0 && utf8_char_count(text) >= static_cast<std::size_t>(soft_chars))) {
        return boundary;
    }
    return 0;
}

std::string build_group_context(GroupStore& store, OnebotClient& client,
                                const AppConfig& cfg, const MergedMessage& msg,
                                std::int64_t self_id,
                                const std::vector<ChatMessage>& history) {
    const std::int64_t group_id = msg.key.peer_id;
    std::string out;

    const auto git = cfg.groups.find(group_id);
    const GroupConfig* gcfg = (git == cfg.groups.end()) ? nullptr : &git->second;
    const bool context_enabled = gcfg == nullptr ? true : gcfg->context_enabled;
    int context_limit = cfg.group_context_limit;
    int max_chars = cfg.group_context_max_chars;
    if (gcfg != nullptr) {
        if (gcfg->context_limit > 0) context_limit = gcfg->context_limit;
        if (gcfg->context_max_chars > 0) max_chars = gcfg->context_max_chars;
    }

    const std::string group_name = client.fetch_group_name(group_id);
    if (!group_name.empty()) out += "【群名】" + group_name + "\n";

    if (context_enabled && msg.key.topic.empty()) {
        const auto& t = msg.triggers.front();
        std::unordered_set<std::int64_t> seen(t.message_ids.begin(), t.message_ids.end());
        seen.insert(t.quote_ids.begin(), t.quote_ids.end());
        auto recent = store.recent(group_id, context_limit);
        auto before = store.messages_before_user(group_id, t.sender_id, t.event_time,
            t.message_seq, t.message_id, cfg.user_context_before_seconds,
            cfg.user_context_before_count);
        recent.insert(recent.begin(), before.begin(), before.end());
        std::stable_sort(recent.begin(), recent.end(), [](const auto& left, const auto& right) {
            if (left.time != right.time) return left.time < right.time;
            return left.message_seq < right.message_seq;
        });
        std::string recent_lines;
        for (const auto& m : recent) {
            if (m.user_id == self_id || !seen.insert(m.message_id).second) continue;
            if (resolve_sender_role(cfg, MessageType::kGroup, group_id, m.user_id) ==
                SenderRole::kBlocked) continue;
            if (m.user_id == msg.sender_id) {
                auto content = m.content;
                const auto mention = "[@" + std::to_string(self_id) + "]";
                const auto pos = content.find(mention);
                if (pos != std::string::npos) content.erase(pos, mention.size());
                content = trim_whitespace(content);
                if (content.rfind("/", 0) == 0) continue;
                if (std::any_of(history.begin(), history.end(), [&](const auto& turn) {
                    return turn.role == Role::kUser && trim_whitespace(turn.content) == content;
                })) continue;
            }
            recent_lines += format_group_message_line(m) + "\n";
        }
        if (!recent_lines.empty()) out += "【群聊记录】\n" + tail_chars(recent_lines, max_chars);
    }
    for (const auto& t : msg.triggers) {
        std::string name = t.sender_name;
        std::string role = t.sender_role;
        // 事件未带身份/昵称时用成员信息兜底（带 TTL 缓存）
        if (role.empty() || name.empty()) {
            if (auto info = client.fetch_member_info(group_id, t.sender_id)) {
                if (role.empty()) role = info->role;
                if (name.empty()) name = info->card.empty() ? info->nickname : info->card;
            }
        }
        if (name.empty()) name = std::to_string(t.sender_id);
        const std::string role_text = role_display_name(role);
        std::string label = name + "(QQ:" + std::to_string(t.sender_id);
        if (!role_text.empty()) label += "，" + role_text;
        label += ")";

        out += "【当前提问者】" + label + "\n";

    }
    return out;
}

}  // namespace

void RecentImages::remember(const SessionKey& key, const std::vector<std::string>& images) {
    constexpr std::size_t kLimit = 32 * 1024 * 1024;
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [&](const Entry& item) {
        return item.key == key || item.expires <= now;
    }), entries_.end());
    std::size_t bytes = 0;
    for (const auto& image : images) bytes += image.size();
    if (bytes > kLimit || !bytes) return;
    auto total = bytes;
    for (const auto& item : entries_) total += item.bytes;
    while (total > kLimit) {
        total -= entries_.front().bytes;
        entries_.pop_front();
    }
    entries_.push_back({key, images, now + std::chrono::minutes(2), bytes});
}

std::vector<std::string> RecentImages::legacy_lookup(const SessionKey& key, const std::string& text) {
    if (text.find("这张图") == std::string::npos && text.find("上张图") == std::string::npos &&
        text.find("刚才那张") == std::string::npos && text.find("刚才的图") == std::string::npos &&
        text.find("图里") == std::string::npos && text.find("上一张") == std::string::npos) return {};
    return lookup(key, -1);
}

int RecentImages::count(const SessionKey& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    while (!entries_.empty() && entries_.front().expires <= now) entries_.pop_front();
    for (const auto& item : entries_) {
        if (item.key == key) return static_cast<int>(item.images.size());
    }
    return 0;
}

std::vector<std::string> RecentImages::lookup(const SessionKey& key, int image_ref) {
    if (image_ref == 0) return {};
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    for (const auto& item : entries_) {
        if (!(item.key == key) || item.expires <= now) continue;
        if (image_ref == -1) return item.images;
        if (image_ref > 0 && image_ref <= static_cast<int>(item.images.size()))
            return {item.images[image_ref - 1]};
    }
    return {};
}

void RecentReplies::delivered(const SessionKey& key, LastReply value) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    for (auto it = replies_.begin(); it != replies_.end();) {
        if (it->second.until <= now) it = replies_.erase(it);
        else ++it;
    }
    if (replies_.size() >= 256 && !replies_.count(key)) {
        auto oldest = std::min_element(replies_.begin(), replies_.end(),
            [](const auto& a, const auto& b) { return a.second.until < b.second.until; });
        replies_.erase(oldest);
    }
    value.until = now + std::chrono::minutes(2);
    value.question = truncate_utf8_tail(value.question, 1500);
    value.answer = truncate_utf8_tail(value.answer, 8192);
    replies_[key] = std::move(value);
}

LastReply RecentReplies::last(const SessionKey& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = replies_.find(key);
    if (it == replies_.end() || it->second.until <= std::chrono::steady_clock::now()) return {};
    return it->second;
}

ModelInput prepare_input(const AppConfig& config, GroupStore& store, OnebotClient& client,
                         const MergedMessage& msg, std::int64_t self_id,
                         StickerLibrary& stickers, std::atomic<int>& media_seq,
                         const std::vector<ChatMessage>& history) {
    const bool is_group = msg.key.type == MessageType::kGroup;
    std::string gctx;
    if (is_group) gctx = build_group_context(store, client, config, msg, self_id, history);
    std::vector<std::string> refs = msg.image_urls;
    std::unordered_set<std::int64_t> quoted;
    for (auto id : msg.triggers.front().quote_ids) {
        if (msg.expired()) break;
        if (!quoted.insert(id).second) continue;
        if (auto info = client.fetch_quoted_message(id)) {
            const auto who = info->sender_name.empty() ? std::to_string(info->user_id)
                                                       : info->sender_name;
            gctx += "【引用】" + who + "：" + info->text + "\n";
            refs.insert(refs.end(), info->image_refs.begin(), info->image_refs.end());
        } else gctx += "【引用读取失败】\n";
    }
    for (std::size_t i = 0; i < msg.forward_ids.size() && i < 2 && !msg.expired(); ++i) {
        if (auto fwd = client.fetch_forward_content(msg.forward_ids[i])) {
            gctx += "【合并转发内容】\n" + fwd->text + "\n";
            refs.insert(refs.end(), fwd->image_urls.begin(), fwd->image_urls.end());
        } else gctx += "【合并转发】内容获取失败\n";
    }
    const auto max_bytes = static_cast<std::size_t>((std::max)(0, config.max_image_bytes));
    std::vector<std::string> data_urls;
    if (refs.size() > 8) {
        refs.resize(8);
        gctx += "图片较多，只读取前八张。\n";
    }
    for (std::size_t i = 0; i < refs.size() && !msg.expired(); i += 3) {
        std::vector<std::future<std::optional<std::string>>> batch;
        for (auto j = i; j < refs.size() && j < i + 3; ++j) {
            batch.push_back(std::async(std::launch::async, [&client, max_bytes, ref = refs[j]] {
                return client.fetch_image_data_url(ref, max_bytes);
            }));
        }
        for (auto& task : batch) {
            if (auto image = task.get()) data_urls.push_back(std::move(*image));
            else gctx += "图片下载失败，无法查看该图，请告知用户。\n";
        }
    }
    // 视频/文件附件：下载到临时目录后抽帧或解析文档
    const std::string tmp_root = config.data_dir + "/tmp_media";
    for (const auto& ref : msg.media) {
        if (msg.expired()) break;
        if (!config.extract.enabled) {
            gctx += "【附件】收到媒体/文件，但解析功能未启用\n";
            continue;
        }
        const auto downloaded =
            client.download_media(ref, static_cast<std::size_t>((std::max)(0, config.extract.max_media_bytes)));
        if (!downloaded) {
            gctx += "【附件】媒体/文件下载失败\n";
            continue;
        }
        std::string ext = "bin";
        const std::size_t dot = downloaded->filename.find_last_of('.');
        if (dot != std::string::npos && dot + 1 < downloaded->filename.size()) {
            ext.clear();
            for (std::size_t k = dot + 1; k < downloaded->filename.size() && ext.size() < 8; ++k) {
                const unsigned char c = static_cast<unsigned char>(downloaded->filename[k]);
                if (std::isalnum(c)) ext += static_cast<char>(std::tolower(c));
            }
            if (ext.empty()) ext = "bin";
        }
        const std::string temp_dir =
            tmp_root + "/" + std::to_string(now_epoch_seconds()) + "_" +
            std::to_string(media_seq.fetch_add(1));
        std::error_code ec;
        std::filesystem::create_directories(temp_dir, ec);
        const std::string local_path = temp_dir + "/input." + ext;
        {
            std::ofstream out(local_path, std::ios::binary);
            out.write(downloaded->bytes.data(),
                      static_cast<std::streamsize>(downloaded->bytes.size()));
        }

        if (ref.type == SegmentType::kVideo) {
            const auto frames =
                extract_media_frames(local_path, temp_dir + "/frames", config.extract);
            if (frames.ok) {
                int added = 0;
                for (const auto& frame : frames.frames) {
                    if (data_urls.size() >= 8) break;
                    std::ifstream in(frame, std::ios::binary);
                    if (!in) continue;
                    std::string bytes((std::istreambuf_iterator<char>(in)),
                                      std::istreambuf_iterator<char>());
                    if (bytes.empty()) continue;
                    data_urls.push_back("data:image/jpeg;base64," +
                                        base64_encode(bytes));
                    ++added;
                }
                gctx += "【视频抽帧】已抽取 " + std::to_string(added) + " 帧\n";
            } else {
                gctx += "【视频抽帧失败】" + frames.error + "\n";
            }
        } else if (ref.type == SegmentType::kFile) {
            const auto doc = extract_document_text(local_path, config.extract);
            if (doc.ok && !doc.text.empty()) {
                gctx += "【附件内容 " + downloaded->filename + "】\n" + doc.text + "\n";
            } else {
                gctx += "【附件解析失败】" + doc.error + "\n";
            }
        }
        std::filesystem::remove_all(temp_dir, ec);
    }

    const std::string sticker_catalog = stickers.catalog_text();
    if (!sticker_catalog.empty()) gctx += sticker_catalog;

    std::string persona_path = config.persona_path;
    if (is_group) {
        const auto git = config.groups.find(msg.key.peer_id);
        if (git != config.groups.end() && !git->second.persona_path.empty()) {
            persona_path = git->second.persona_path;
        }
    }
    return {std::move(persona_path), std::move(gctx), std::move(data_urls)};
}

std::string answer(const AppConfig& config, OnebotClient& client, AiClient& primary,
                   AiClient* routed, const ToolRegistry& tools, ToolContext context,
                   const MergedMessage& msg, const std::vector<ChatMessage>& messages,
                   StickerLibrary& stickers, const std::vector<std::string>& image_roots,
                   TurnTrace& trace, VoiceOutput output, const std::string& receipt) {
    const bool allow_voice = output == VoiceOutput::kModelChoice;
    const bool force_voice = output == VoiceOutput::kSpeak;
    const bool is_group = msg.key.type == MessageType::kGroup;
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::duration t) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(t).count();
    };
    auto* ai = routed ? routed : &primary;
    std::string delivered;
    bool failed = false;
    auto send = [&](const std::string& bubble) {
        auto clean = strip_markdown_light(strip_noreply_markers(bubble));
        for (const auto& segments : build_reply(clean, config.split_chars)) {
            auto parts = resolve_reply_media(segments, stickers, image_roots,
                static_cast<std::size_t>((std::max)(0, config.max_image_bytes)));
            if (is_group) {
                address_group_reply(parts, msg.sender_id, msg.sender_name, msg.message_id, delivered.empty());
            }
            if (parts.empty()) continue;
            if (!delivered.empty() && config.bubble_interval_ms > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(config.bubble_interval_ms));
            }
            if (msg.expired()) return;
            // 回执超时无法判断网关是否已投递，避免重发造成重复消息。
            const auto sent_at = Clock::now();
            const bool ok = is_group ?
                client.send_group_msg(msg.key.peer_id, parts, config.send_timeout_ms) :
                client.send_private_msg(msg.key.peer_id, parts, config.send_timeout_ms);
            trace.send += ms(Clock::now() - sent_at);
            if (!ok) {
                failed = true;
                return;
            }
            if (trace.first_delivery < 0) trace.first_delivery = ms(Clock::now() - msg.received_at);
            if (!delivered.empty()) delivered += "\n";
            for (const auto& part : parts) {
                switch (part.kind) {
                    case ReplySegment::Kind::kText: delivered += part.data; break;
                    case ReplySegment::Kind::kReply: break;
                    case ReplySegment::Kind::kAt:
                        if (!is_group || part.data != std::to_string(msg.sender_id))
                            delivered += "@" + part.data;
                        break;
                    case ReplySegment::Kind::kImage: delivered += "[图片]"; break;
                    default: delivered += "[表情]"; break;
                }
            }
        }
    };

    // 流式读取与等待 QQ 回执分离。单个任务只有一个发送者，保证分片顺序。
    const int limit = config.max_bubbles > 0 ? config.max_bubbles : 6;
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::string> bubbles;
    bool done = false;
    auto publish = [&](std::string text) {
        std::lock_guard<std::mutex> lock(mutex);
        bubbles.push_back(std::move(text));
        cv.notify_one();
    };
    auto sender = std::async(std::launch::async, [&] {
        for (;;) {
            std::unique_lock<std::mutex> lock(mutex);
            cv.wait(lock, [&] { return done || !bubbles.empty(); });
            if (bubbles.empty()) return;
            auto bubble = std::move(bubbles.front());
            bubbles.pop_front();
            lock.unlock();
            if (!failed && !msg.expired()) send(bubble);
        }
    });
    auto finish = [&] {
        {
            std::lock_guard<std::mutex> lock(mutex);
            done = true;
        }
        cv.notify_one();
        sender.get();
    };
    std::string error;
    int emitted = 0;
    bool voice = force_voice;
    std::optional<std::string> reply;
    try {
        auto expired = [&] { return msg.expired() || primary.cancelled(); };
        auto complete = [&](const auto& conversation, const auto& specs)
            -> std::optional<ChatMessage> {
            if (expired()) return std::nullopt;
            // 输出格式只在本轮可用，语音工具直接返回最终答复，不触发第二轮生成。
            auto options = specs;
            if (allow_voice) options.push_back(voice_reply_spec());
            std::string pending;
            std::vector<std::string> staged;
            auto delta = [&](const std::string& chunk) {
                if (trace.first == -1) trace.first = ms(Clock::now() - msg.received_at);
                // 已选语音时保留完整回答。禁止把模型前言或分段气泡提前投递成文字。
                if (force_voice) return;
                pending += chunk;
                if (!receipt.empty()) return;
                // 工具轮可能先输出解释再调用工具；确认是最终答案后再发。
                while (emitted + static_cast<int>(staged.size()) < limit - 1 && !is_noreply(pending)) {
                    const auto marker = pending.find("[[split]]");
                    const bool explicit_split = marker != std::string::npos;
                    const auto pos = explicit_split ? marker :
                        sentence_boundary(pending, config.bubble_soft_chars);
                    if ((!explicit_split && !pos) ||
                        count_occurrences(pending.substr(0, pos), "```") % 2) break;
                    auto bubble = trim_whitespace(pending.substr(0, pos));
                    pending.erase(0, pos + (explicit_split ? 9 : 0));
                    if (!bubble.empty()) {
                        if (options.empty()) {
                            publish(std::move(bubble));
                            ++emitted;
                        } else {
                            staged.push_back(std::move(bubble));
                        }
                    }
                }
            };
            const auto start = Clock::now();
            ++trace.rounds;
            auto result = ai->stream_completion(conversation, options, delta, &error, expired);
            if (!result && ai != &primary && !emitted && !expired()) {
                // 仅在没有发出气泡时切回主模型，避免重复投递。
                pending.clear();
                staged.clear();
                ai = &primary;
                trace.route += "->main";
                ++trace.rounds;
                result = ai->stream_completion(conversation, options, delta, &error, expired);
            }
            trace.model += ms(Clock::now() - start);
            if (expired()) return std::nullopt;
            if (!result && !emitted && !options.empty() &&
                (error.find("HTTP 400") == 0 || error.find("HTTP 422") == 0 ||
                 error == "AI 流意外中断")) {
                // 部分兼容服务只支持非流式工具请求。
                const auto then = Clock::now();
                ++trace.rounds;
                result = ai->chat_with_tools(conversation, options, &error);
                trace.model += ms(Clock::now() - then);
                staged.clear();
                pending = result ? result->content : std::string{};
            }
            if (result && !result->tool_calls.empty()) {
                if (allow_voice && !emitted) {
                    if (const auto spoken = voice_reply_text(*result, msg.text)) {
                        voice = true;
                        return ChatMessage{Role::kAssistant, *spoken};
                    }
                }
                // 其他工具操作先执行。混合或无效的语音选择不触发合成。
                auto& calls = result->tool_calls;
                const auto end = std::remove_if(calls.begin(), calls.end(),
                    [](const auto& call) { return call.name == kVoiceReply; });
                if (end != calls.end()) {
                    calls.erase(end, calls.end());
                    if (calls.empty()) return std::nullopt;
                }
            }
            if (!force_voice && result && result->tool_calls.empty()) {
                for (auto& bubble : staged) {
                    publish(std::move(bubble));
                    ++emitted;
                }
                result->content = std::move(pending);
            }
            return result;
        };
        auto fallback = [&](const auto& conversation, const auto&) -> std::optional<ChatMessage> {
            if (expired() || emitted) return std::nullopt;
            const auto then = Clock::now();
            ++trace.rounds;
            auto text = ai->chat(conversation, &error);
            trace.model += ms(Clock::now() - then);
            if (!text) return std::nullopt;
            return ChatMessage{Role::kAssistant, *text, {}, {}, {}};
        };
        context.expired = expired;
        reply = run_agent_loop(tools, messages, complete, config.agent_max_tool_rounds,
                               context, fallback);
        // 已经落库后，就算第二轮模型超时，也按真实操作结果反馈，不引导用户重复创建。
        if (context.reminders && !emitted && !expired() &&
            (!reply || reply->empty() || is_noreply(*reply)) && !context.reminders->fallback().empty())
            reply = context.reminders->fallback();
        if (!receipt.empty() && !expired()) {
            if (!reply || reply->empty() || is_noreply(*reply)) reply = receipt + " 资料暂时没查到。";
            else *reply = receipt + "\n" + *reply;
        }
        if (reply && !is_noreply(*reply) && !expired()) {
            if (voice) {
                auto text = strip_markdown_light(strip_noreply_markers(*reply));
                for (auto pos = text.find("[[split]]"); pos != std::string::npos;
                     pos = text.find("[[split]]")) text.replace(pos, 9, " ");
                const auto then = Clock::now();
                const auto audio = synthesize(config.features.media, text);
                trace.tools.emplace_back(audio ? "tts" : "tts_fallback", ms(Clock::now() - then));
                if (audio && !expired()) {
                    // 语音模式不发布增量文本，只在合成失败时回退到文字。
                    const auto sent_at = Clock::now();
                    const std::vector<ReplySegment> parts{{ReplySegment::Kind::kRecord, *audio}};
                    const auto ok = is_group ?
                        client.send_group_msg(msg.key.peer_id, parts, config.send_timeout_ms) :
                        client.send_private_msg(msg.key.peer_id, parts, config.send_timeout_ms);
                    trace.send += ms(Clock::now() - sent_at);
                    if (ok) {
                        trace.first_delivery = ms(Clock::now() - msg.received_at);
                        delivered = text;
                        trace.outcome = "voice";
                    }
                    else failed = true;
                }
            }
            if (!voice || (delivered.empty() && !failed)) {
                if (voice) trace.outcome = "tts_fallback";
                for (auto& text : split_chat_bubbles(*reply, limit - emitted, config.bubble_soft_chars)) {
                    publish(std::move(text));
                }
            }
        }
    } catch (...) {
        finish();
        throw;
    }
    finish();
    if (!reply && !msg.expired() && !primary.cancelled()) {
        trace.status = "model_error";
        std::cerr << "[ai] " << error << '\n';
        const auto confirmed = delivered;
        if (!failed) {
            send(confirmed.empty() ? "刚才没连上，等会儿再试试吧。" : "刚才断了一下，后面那段没发出来。");
        }
        return confirmed;
    }
    if (failed) trace.outcome = "send_error";
    else if (trace.outcome == "-") trace.outcome = delivered.empty() ? "silent" : "text";
    trace.status = failed ? "send_error" : delivered.empty() ? "silent" : "ok";
    return delivered;
}

}  // namespace qlume
