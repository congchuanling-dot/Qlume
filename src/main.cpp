#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "qlume/config.hpp"
#include "qlume/core/agent.hpp"
#include "qlume/core/backfill.hpp"
#include "qlume/core/bot.hpp"
#include "qlume/core/group_store.hpp"
#include "qlume/core/memory.hpp"
#include "qlume/core/onebot.hpp"
#include "qlume/core/policy.hpp"
#include "qlume/net/ai.hpp"
#include "qlume/net/onebot_client.hpp"
#include "qlume/persona.hpp"
#include "qlume/tools/builtin_tools.hpp"
#include "qlume/util/time_utils.hpp"

// Ctrl+C 优雅退出：控制台信号处理只置标志，由主线程完成收尾
std::atomic<bool> g_stop{false};

BOOL WINAPI ctrl_handler(DWORD) {
    g_stop = true;
    return TRUE;
}

namespace {

// 群消息数据库路径：未配置 db_path 时使用 data_dir/qlume.db
std::string resolve_db_path(const qlume::AppConfig& cfg) {
    if (!cfg.db_path.empty()) return cfg.db_path;
    return cfg.data_dir + "/qlume.db";
}

// 组装群聊上下文：
// 1) 最近群消息（带时间、QQ、昵称/群名片、群身份）
// 2) 当前提问者身份
// 3) 提问者在本次 @ 之前的发言
// 4) 本次 @ 消息与提问后的补充发言
std::string build_group_context(qlume::GroupStore& store, qlume::OnebotClient& client,
                                const qlume::AppConfig& cfg, const qlume::MergedMessage& msg,
                                std::int64_t self_id) {
    const std::int64_t group_id = msg.key.peer_id;
    std::string out;

    // 本次触发消息 id 集合：最近群消息里跳过，避免与下方“本次 @ 的消息”重复
    std::unordered_set<std::int64_t> trigger_ids;
    for (const auto& t : msg.triggers) {
        if (t.message_id != 0) trigger_ids.insert(t.message_id);
    }

    const auto recent = store.recent(group_id, cfg.group_context_limit);
    std::string recent_lines;
    for (const auto& m : recent) {
        if (m.user_id == self_id) continue;   // 不把机器人自己的发言当作人类上下文
        if (trigger_ids.count(m.message_id) != 0) continue;
        recent_lines += qlume::format_group_message_line(m) + "\n";
    }
    if (!recent_lines.empty()) out += "【群聊最近消息】\n" + recent_lines;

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
        const std::string role_text = qlume::role_display_name(role);
        std::string label = name + "(QQ:" + std::to_string(t.sender_id);
        if (!role_text.empty()) label += "，" + role_text;
        label += ")";

        out += "【当前提问者】" + label + "\n";

        const auto before = store.messages_before_user(
            group_id, t.sender_id, t.event_time, t.message_seq, t.message_id,
            cfg.user_context_before_seconds, cfg.user_context_before_count);
        out += "【TA 之前的发言】\n";
        if (before.empty()) out += "（暂无记录）\n";
        for (const auto& m : before) out += qlume::format_group_message_line(m) + "\n";

        std::string trig_text = t.trigger_text;
        if (trig_text.empty()) {
            if (!t.image_urls.empty()) trig_text = "[图片]";
            else if (t.quoted_message_id != 0) trig_text = "[引用消息]";
            else trig_text = "（未输入文本）";
        }
        out += "【本次 @ 机器人的消息】\n[" + qlume::format_local_time(t.event_time) + "] " +
               label + "：" + trig_text + "\n";

        out += "【TA 在提问后的补充发言】\n";
        if (t.followups.empty()) {
            out += "（无）\n";
        } else {
            for (const auto& f : t.followups) {
                out += "[" + qlume::format_local_time(f.time) + "] " + label + "：" +
                       f.text + "\n";
            }
        }
    }
    return out;
}

}  // namespace

int main(int argc, char* argv[]) {
    const bool check_only = argc > 1 && std::string{argv[1]} == "--check";

    const auto cfg = qlume::load_config("config/config.json");
    if (!cfg) {
        std::cerr << "无法加载配置 config/config.json（先复制 example 并填写）\n";
        return 1;
    }
    const auto err = qlume::validate_config(*cfg);
    if (!err.empty()) {
        std::cerr << "配置错误: " << err << '\n';
        return 1;
    }

    if (check_only) {
        std::cout << "config check OK\n";
        return 0;
    }

    // AI 密钥从环境变量读取，不写死在配置里
    const char* key_env = std::getenv(cfg->ai.api_key_env.c_str());
    if (key_env == nullptr || key_env[0] == '\0') {
        std::cerr << "未设置环境变量 " << cfg->ai.api_key_env << '\n';
        return 1;
    }

    qlume::AiClient ai(cfg->ai.api_base, key_env, cfg->ai.model, cfg->ai.timeout_ms,
                       cfg->ai.max_retries);
    qlume::OnebotClient client(cfg->onebot.ws_url, cfg->onebot.access_token,
                               cfg->heartbeat_timeout_ms,
                               cfg->onebot.http_url, cfg->onebot.http_access_token);
    qlume::MemoryManager memory(cfg->data_dir, cfg->max_history, resolve_db_path(*cfg));
    qlume::GroupStore store(resolve_db_path(*cfg));
    if (!store.ok()) {
        std::cerr << "无法打开群消息数据库 " << resolve_db_path(*cfg) << ": "
                  << store.last_error() << '\n';
        return 1;
    }
    qlume::Persona persona;
    // 通用 Agent 工具包：按配置注册 search_group_history / fetch_url / reposcope / biliscope / web_search
    qlume::ToolRegistry tools;
    qlume::register_builtin_tools(tools, *cfg, store);
    qlume::BotEngine bot(cfg->debounce_ms, cfg->debounce_max_ms, cfg->worker_threads,
                         cfg->incomplete_wait_ms, cfg->incomplete_max_wait_ms);
    std::atomic<std::int64_t> self_id{0};   // 机器人自身 QQ，从事件里学到

    // 每个群首次触发时回填一次历史消息；失败后可重试，成功后才永久标记完成
    qlume::GroupBackfillTracker backfill_tracker;
    auto ensure_group_backfilled = [&](std::int64_t group_id) {
        if (cfg->group_history_backfill_count <= 0) return;
        if (!backfill_tracker.try_begin(group_id)) return;

        bool any_request_ok = false;
        int fetched = 0;
        std::int64_t anchor = 0;
        while (fetched < cfg->group_history_backfill_count) {
            const int remain = cfg->group_history_backfill_count - fetched;
            const int page = remain > 50 ? 50 : remain;
            // 带锚点翻页时响应包含锚点本身，因此多请求 1 条来换取 page 条更旧消息
            const int request_count = (anchor == 0) ? page : (page + 1);
            bool request_ok = false;
            const auto batch =
                client.fetch_group_messages(group_id, request_count, anchor, true, &request_ok);
            if (!request_ok) break;   // 网络/接口失败：不标记完成，下次触发重试
            any_request_ok = true;
            if (batch.empty()) break;

            int inserted = 0;
            const qlume::GroupMessage* oldest = nullptr;
            for (const auto& m : batch) {
                if (store.append(m)) ++inserted;
                if (oldest == nullptr || m.time < oldest->time ||
                    (m.time == oldest->time && m.message_seq < oldest->message_seq)) {
                    oldest = &m;
                }
            }
            fetched += inserted;
            // 返回不足请求数说明已到最早记录；锚点无进展则停止，避免死循环
            if (inserted == 0 || static_cast<int>(batch.size()) < request_count ||
                oldest == nullptr) {
                break;
            }
            if (oldest->message_id == anchor) break;
            anchor = oldest->message_id;
        }
        backfill_tracker.finish(group_id, any_request_ok);
    };

    bot.set_merge_callback([&](const qlume::MergedMessage& msg) {
        const bool is_group = (msg.key.type == qlume::MessageType::kGroup);
        const std::int64_t user_id = is_group ? msg.sender_id : msg.key.peer_id;
        const qlume::SenderRole role =
            qlume::resolve_sender_role(*cfg, msg.key.type, msg.key.peer_id, user_id);
        if (role == qlume::SenderRole::kBlocked) return;

        // 纯空触发（例如只 @ 没内容且等待超时）不调用 AI
        if (msg.text.empty() && msg.image_urls.empty() && msg.quoted_message_id == 0) return;

        // 群历史回填（首次触发该群时执行；在 Worker 线程内做网络调用）
        if (is_group) ensure_group_backfilled(msg.key.peer_id);

        // 图片多模态：消息直接携带的 + 引用（回复）消息里的，统一下载转 base64 data URL
        std::vector<std::string> data_urls;
        bool image_failed = false;
        for (const auto& u : msg.image_urls) {
            if (auto d = client.fetch_image_data_url(u)) data_urls.push_back(*d);
            else image_failed = true;
        }
        if (msg.quoted_message_id != 0) {
            const auto quoted = client.fetch_quoted_images(msg.quoted_message_id);
            data_urls.insert(data_urls.end(), quoted.data_urls.begin(), quoted.data_urls.end());
            if (quoted.had_images && quoted.data_urls.empty()) image_failed = true;
        }

        // 群上下文：结构化消息（QQ/昵称/身份/时间）+ 提问者前后发言
        std::string gctx;
        if (is_group) {
            gctx = build_group_context(store, client, *cfg, msg, self_id.load());
            if (image_failed) {
                gctx += "【注意】用户发送或引用了图片，但图片下载失败，无法查看图片内容。\n";
            }
        }

        const auto messages = memory.build_prompt(user_id, msg.key, persona.get(cfg->persona_path),
                                                  msg.text, data_urls, gctx);
        // 有工具时走通用 Agent 工具调用循环；失败则回退普通流式对话
        std::optional<std::string> reply;
        std::string ai_error;
        if (!tools.empty()) {
            const qlume::CompletionFn complete =
                [&ai, &ai_error](const std::vector<qlume::ChatMessage>& msgs,
                                 const std::vector<qlume::ToolSpec>& specs) {
                    std::string err;
                    auto result = ai.chat_with_tools(msgs, specs, &err);
                    if (!result) ai_error = err;
                    return result;
                };
            const qlume::ToolContext tool_ctx{is_group ? msg.key.peer_id : 0, user_id, role};
            reply = qlume::run_agent_loop(tools, messages, complete,
                                          cfg->agent_max_tool_rounds, tool_ctx);
            if (!reply) {
                std::cerr << "[agent] 工具调用失败或超过最大轮数"
                          << (ai_error.empty() ? "" : "（" + ai_error + "）")
                          << "，回退普通对话\n";
                if (!ai.cancelled()) {
                    ai_error.clear();
                    reply = ai.chat_stream(messages, {}, &ai_error);
                }
            }
        } else {
            // 流式接收完整回复（底层 SSE，避免长回复整体等待超时）
            reply = ai.chat_stream(messages, {}, &ai_error);
        }

        // 发送回复：多气泡 [[split]] + 表情/分片 + 群聊引用回复 + 气泡间隔；
        // 每片等待 SnowLuma echo 回执后再发下一片，保证顺序；失败重试一次后中止后续分片
        auto send_text = [&](const std::string& reply_text) {
            bool first_msg = true;
            bool send_aborted = false;
            bool sent_any = false;
            for (const auto& bubble : qlume::split_bubbles(reply_text, 6)) {
                const auto reply_msgs = qlume::build_reply(bubble, cfg->split_chars);
                for (const auto& segs : reply_msgs) {
                    if (sent_any && cfg->bubble_interval_ms > 0) {
                        std::this_thread::sleep_for(
                            std::chrono::milliseconds(cfg->bubble_interval_ms));
                    }
                    auto parts = segs;
                    if (is_group && first_msg && msg.message_id != 0) {
                        parts.insert(parts.begin(), {qlume::ReplySegment::Kind::kReply,
                                                     std::to_string(msg.message_id)});
                    }
                    first_msg = false;
                    bool sent = false;
                    for (int attempt = 1; attempt <= 2 && !sent; ++attempt) {
                        sent = is_group
                                   ? client.send_group_msg(msg.key.peer_id, parts,
                                                           cfg->send_timeout_ms)
                                   : client.send_private_msg(msg.key.peer_id, parts,
                                                             cfg->send_timeout_ms);
                        if (!sent) {
                            std::cerr << "[send] 分片发送失败，第 " << attempt << " 次尝试\n";
                        }
                    }
                    if (!sent) {
                        std::cerr << "[send] 分片发送失败，停止后续分片以避免乱序\n";
                        send_aborted = true;
                        break;
                    }
                    sent_any = true;
                }
                if (send_aborted) break;
            }
        };

        if (!reply || reply->empty()) {
            if (!ai_error.empty()) {
                std::cerr << "[ai] 请求失败（" << qlume::format_local_time(
                                 qlume::now_epoch_seconds()) << "）：" << ai_error << "\n";
                if (!ai.cancelled()) {
                    send_text("我这边暂时没连上，稍等一下再问。");
                }
            }
            return;
        }

        // 静默：AI 请求不回（包含 [[noreply]] 即静默，并剥掉正文中的残留标记）
        if (qlume::is_noreply(*reply)) return;
        const std::string reply_text = qlume::strip_noreply_markers(*reply);
        if (reply_text.empty()) return;

        const std::string mem_text = msg.text.empty() ? "[图片]" : msg.text;
        memory.record_and_consolidate(ai, msg.key, user_id, mem_text, reply_text);
        memory.save();

        send_text(reply_text);
    });

    client.set_message_callback([&](const std::string& json_text) {
        auto msg = qlume::parse_message_event(json_text);
        if (!msg) return;
        self_id = msg->self_id;
        // 权限判定：被忽略/未授权群或个人直接丢弃，不做入库与回复
        const qlume::SenderRole role = qlume::resolve_sender_role(
            *cfg, msg->type, msg->peer_id, msg->sender_id);
        if (role == qlume::SenderRole::kBlocked) return;
        // 所有群消息先入库（含未 @ 机器人的消息），供上下文与前后发言查询
        if (msg->type == qlume::MessageType::kGroup) {
            const auto record = qlume::to_group_message(*msg);
            if (record.group_id > 0 && record.message_id != 0) store.append(record);
        }
        bot.on_message(*msg);
    });

    SetConsoleCtrlHandler(ctrl_handler, TRUE);

    std::cout << "Qlume 启动，连接 " << cfg->onebot.ws_url << " ...\n";
    std::thread run_thread([&] { client.run(); });

    // 主线程等待退出信号（Ctrl+C）
    while (!g_stop) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    // 先停止接收新消息并等待在途任务；给 AI 请求留出自然结束的宽限期，超时后取消
    const int shutdown_wait = (std::max)(1000, cfg->shutdown_wait_ms);
    const int grace_ms = (std::min)(5000, shutdown_wait);
    if (!bot.stop(grace_ms)) {
        std::cout << "等待在途任务超时，取消 AI 请求并继续退出...\n";
        ai.cancel();
        if (!bot.stop(shutdown_wait - grace_ms)) {
            std::cerr << "在途任务仍未结束，强制退出\n";
            memory.save();
            std::_Exit(1);
        }
    }
    client.stop();      // 触发 run() 返回（含自动重连循环退出）
    run_thread.join();
    memory.save();      // 落盘（SQLite 已增量写入，此处兼容收尾）
    std::cout << "Qlume 已退出\n";
    return 0;
}
