#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "qlume/config.hpp"
#include "qlume/core/backfill.hpp"
#include "qlume/core/bot.hpp"
#include "qlume/core/group_store.hpp"
#include "qlume/core/loop_guard.hpp"
#include "qlume/core/intent.hpp"
#include "qlume/core/memory.hpp"
#include "qlume/core/onebot.hpp"
#include "qlume/core/policy.hpp"
#include "qlume/net/ai.hpp"
#include "qlume/net/extensions.hpp"
#include "qlume/net/onebot_client.hpp"
#include "qlume/runtime.hpp"
#include "qlume/tools/web_search_tool.hpp"
#include "qlume/net/intent_router.hpp"
#include "qlume/util/string_utils.hpp"
#include "qlume/util/time_utils.hpp"

// Ctrl+C 优雅退出：控制台信号处理只置标志，由主线程完成收尾
std::atomic<bool> g_stop{false};

BOOL WINAPI ctrl_handler(DWORD) {
    g_stop = true;
    return TRUE;
}

namespace {

// Windows 命令行参数按系统 ANSI 代码页传入，转为内部统一使用的 UTF-8
std::string ansi_to_utf8(const char* text) {
    if (text == nullptr || text[0] == '\0') return {};
    const int wlen = MultiByteToWideChar(CP_ACP, 0, text, -1, nullptr, 0);
    if (wlen <= 0) return text;
    std::wstring wide(static_cast<std::size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_ACP, 0, text, -1, wide.data(), wlen);
    if (!wide.empty() && wide.back() == L'\0') wide.pop_back();
    if (wide.empty()) return {};
    const int ulen = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(),
                                         static_cast<int>(wide.size()), nullptr, 0, nullptr,
                                         nullptr);
    if (ulen <= 0) return text;
    std::string out(static_cast<std::size_t>(ulen), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(),
                        ulen, nullptr, nullptr);
    return out;
}

// 群消息数据库路径：未配置 db_path 时使用 data_dir/qlume.db
std::string resolve_db_path(const qlume::AppConfig& cfg) {
    if (!cfg.db_path.empty()) return cfg.db_path;
    return cfg.data_dir + "/qlume.db";
}

}  // namespace

int main(int argc, char* argv[]) try {
    bool check_only = false;
    bool search_mode = false;
    bool search_deep = false;
    std::string search_query;
    int search_max = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--check") {
            check_only = true;
        } else if (arg == "--search") {
            if (i + 1 >= argc) {
                std::cerr << "--search 缺少查询关键词\n";
                return 1;
            }
            search_query = ansi_to_utf8(argv[++i]);
            search_mode = true;
        } else if (arg == "--deep") {
            search_deep = true;
        } else if (arg == "--max") {
            if (i + 1 >= argc) {
                std::cerr << "--max 缺少数值\n";
                return 1;
            }
            search_max = std::atoi(argv[++i]);
        }
    }

    const auto cfg = qlume::load_config("config/config.json");
    if (!cfg) {
        std::cerr << "无法加载配置，请检查 config/config.json 和同目录的本地覆盖文件。\n";
        return 1;
    }
    const auto err = qlume::validate_config(*cfg);
    if (!err.empty()) {
        std::cerr << "配置错误: " << err << '\n';
        return 1;
    }

    if (check_only) {
        if (cfg->intent_router.enabled) {
            const qlume::IntentRouter router(*cfg);
            std::cout << "intent router (offline): "
                      << (router.available() ? "ready" : "fallback") << '\n';
        }
        const auto& media = cfg->features.media;
        std::cout << "intent options (config): fast_chat="
                  << (cfg->intent_router.fast_chat ? "on" : "off")
                  << " local_embedding=" << (cfg->intent_router.local_embedding ? "on" : "off") << '\n';
        std::cout << "config check OK\n"
                  << "speech config (offline): ASR=" << (qlume::can_transcribe(media) ? "on" : "off")
                  << " TTS=" << (qlume::can_synthesize(media) ? "on" : "off") << '\n'
                  << "guest permissions (config): voice="
                  << (media.guest_voice_enabled() ? "on" : "off")
                  << " image_generation=" << (media.allow_guest ? "on" : "off") << '\n';
        return 0;
    }

    // 独立搜索调试入口：不启动 QQ 网关，直接打印耗时、来源分布和结果
    if (search_mode) {
        auto read_env = [](const std::string& name) -> std::string {
            if (name.empty()) return {};
            const char* v = std::getenv(name.c_str());
            return v == nullptr ? std::string{} : std::string(v);
        };
        qlume::WebSearchClient client(cfg->web_search, read_env(cfg->web_search.api_key_env));
        if (!client.available()) {
            std::cerr << "web_search 配置不可用（检查 enabled/provider/api_base/api_key_env）\n";
            return 1;
        }
        client.configure_planning(*cfg);
        const int count = search_max > 0 ? search_max : cfg->web_search.max_results;
        const auto t0 = std::chrono::steady_clock::now();
        auto results = client.search_configured(search_query, count, search_deep);
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        if (!results) {
            std::cout << "搜索失败：上游不可用或无结果（耗时 " << elapsed << "ms）\n";
            return 1;
        }
        std::map<std::string, int> source_counts;
        for (const auto& r : *results) {
            ++source_counts[r.source.empty() ? "未知" : r.source];
        }
        std::cout << "搜索「" << search_query << "」 结果 " << results->size() << " 条，耗时 "
                  << elapsed << "ms\n";
        std::cout << "来源分布: ";
        bool first = true;
        for (const auto& kv : source_counts) {
            if (!first) std::cout << ", ";
            std::cout << kv.first << " x" << kv.second;
            first = false;
        }
        if (first) std::cout << "无";
        std::cout << "\n";
        std::cout << qlume::WebSearchClient::format_results_for_prompt(*results);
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
    qlume::ActivityStore activity(resolve_db_path(*cfg));
    qlume::LoopGuard loop_guard(qlume::LoopGuardConfig{
        cfg->loop_guard_window_secs, cfg->loop_guard_max_triggers,
        cfg->loop_guard_max_quote_only, cfg->loop_guard_cooldown_secs});
    qlume::BotEngine bot(cfg->debounce_ms, cfg->debounce_max_ms, cfg->worker_threads,
                         cfg->incomplete_wait_ms, cfg->incomplete_max_wait_ms,
                         cfg->debounce_typing_extend_ms, cfg->debounce_typing_max_ms,
                         cfg->features.followup_seconds);
    std::atomic<std::int64_t> self_id{0};   // 机器人自身 QQ，从事件里学到
    qlume::Runtime runtime(*cfg, client, ai, memory, store, activity, bot);

    // 异步记忆巩固线程：先发回复，再在后台做摘要 + 长期记忆抽取
    qlume::AiClient memory_ai(cfg->ai.api_base, key_env, cfg->ai.model, cfg->ai.timeout_ms,
                              cfg->ai.max_retries);
    std::mutex mem_mutex;
    std::condition_variable mem_cv;
    bool mem_stop = false;
    bool mem_ready = true;
    std::thread memory_thread([&] {
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(mem_mutex);
                mem_cv.wait_for(lock, std::chrono::seconds(60),
                                [&] { return mem_stop || mem_ready; });
                if (mem_stop) break;
                mem_ready = false;
            }
            try {
                for (const auto& key : memory.pending_sessions()) {
                    if (memory_ai.cancelled()) break;
                    if (!memory.flush_pending(memory_ai, key)) {
                        std::cerr << "[memory] 暂未完成，下轮重试\n";
                    }
                    activity.flush_usage();
                }
            } catch (const std::exception& error) {
                std::cerr << "[memory] " << error.what() << '\n';
            }
        }
    });

    // 每个群首次触发时异步回填一次历史消息；失败后可重试，成功后才永久标记完成
    qlume::GroupBackfillTracker backfill_tracker;
    std::mutex backfill_mutex;
    std::condition_variable backfill_cv;
    std::deque<std::int64_t> backfill_queue;
    bool backfill_stop = false;
    auto run_group_backfill = [&](std::int64_t group_id) {
        bool complete = true;
        try {
            int fetched = 0;
            std::int64_t anchor = 0;
            while (fetched < cfg->group_history_backfill_count) {
                const int remain = cfg->group_history_backfill_count - fetched;
                const int page = remain > 50 ? 50 : remain;
                const int request_count = (anchor == 0) ? page : (page + 1);
                bool request_ok = false;
                const auto batch =
                    client.fetch_group_messages(group_id, request_count, anchor, true, &request_ok);
                if (!request_ok) {
                    complete = false;
                    break;
                }
                if (batch.empty()) break;

                int visited = 0;
                const qlume::GroupMessage* oldest = nullptr;
                for (const auto& m : batch) {
                    if (m.group_id != group_id || m.message_id == anchor) continue;
                    ++visited;
                    if (qlume::resolve_sender_role(*cfg, qlume::MessageType::kGroup,
                                                   group_id, m.user_id) != qlume::SenderRole::kBlocked)
                        store.append(m);
                    if (oldest == nullptr || m.time < oldest->time ||
                        (m.time == oldest->time && m.message_seq < oldest->message_seq)) {
                        oldest = &m;
                    }
                }
                fetched += visited;
                if (visited == 0 || static_cast<int>(batch.size()) < request_count ||
                    oldest == nullptr) {
                    break;
                }
                if (oldest->message_id == anchor) break;
                anchor = oldest->message_id;
            }
        } catch (const std::exception& error) {
            std::cerr << "[backfill] " << error.what() << '\n';
            complete = false;
        }
        backfill_tracker.finish(group_id, complete);
    };
    std::thread backfill_thread([&] {
        while (true) {
            std::int64_t group_id = 0;
            {
                std::unique_lock<std::mutex> lock(backfill_mutex);
                backfill_cv.wait(lock, [&] { return backfill_stop || !backfill_queue.empty(); });
                if (backfill_stop) break;
                group_id = backfill_queue.front();
                backfill_queue.pop_front();
            }
            const auto t0 = std::chrono::steady_clock::now();
            run_group_backfill(group_id);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();
            std::cerr << "[latency] backfill_bg=" << ms << "ms group=" << group_id << "\n";
        }
    });
    auto schedule_group_backfill = [&](std::int64_t group_id) {
        if (cfg->group_history_backfill_count <= 0) return;
        if (!backfill_tracker.try_begin(group_id)) return;
        {
            std::lock_guard<std::mutex> lock(backfill_mutex);
            backfill_queue.push_back(group_id);
        }
        backfill_cv.notify_one();
    };

    bot.set_merge_callback([&](const qlume::MergedMessage& msg) {
        const bool is_group = (msg.key.type == qlume::MessageType::kGroup);
        // 纯空触发（例如只 @ 没内容且等待超时）不调用 AI
        if (msg.text.empty() && msg.image_urls.empty() && msg.media.empty() &&
            msg.forward_ids.empty() && msg.quoted_message_id == 0) {
            return;
        }

        if (is_group) schedule_group_backfill(msg.key.peer_id);
        if (runtime.process(msg, self_id.load())) {
            std::lock_guard<std::mutex> lock(mem_mutex);
            mem_ready = true;
            mem_cv.notify_one();
        }
    });

    auto handle_event = [&](const std::string& json_text) {
        // 撤回通知：从群消息库删除对应消息
        if (auto recall = qlume::parse_recall_event(json_text)) {
            bot.recall(*recall);
            if (recall->is_group && recall->group_id > 0) {
                store.remove_message(recall->group_id, recall->message_id);
            }
            return;
        }
        // 输入状态通知：交给 BotEngine 调整私聊防抖截止时间
        if (auto status = qlume::parse_input_status_event(json_text)) {
            bot.on_input_status(status->user_id, status->event_type);
            return;
        }
        auto msg = qlume::parse_message_event(json_text);
        if (!msg) return;
        self_id = msg->self_id;
        // 权限判定：被忽略/未授权群或个人直接丢弃，不做入库与回复
        const qlume::SenderRole role = qlume::resolve_sender_role(
            *cfg, msg->type, msg->peer_id, msg->sender_id);
        if (role == qlume::SenderRole::kBlocked) return;
        const bool group = msg->type == qlume::MessageType::kGroup;
        if (!activity.accept_event({msg->sender_id, group ? msg->peer_id : 0},
                                   msg->message_id, qlume::now_epoch_seconds())) return;
        // 所有群消息先入库（含未 @ 机器人的消息），供上下文与前后发言查询
        if (msg->type == qlume::MessageType::kGroup) {
            const auto record = qlume::to_group_message(*msg);
            if (record.group_id > 0 && record.message_id != 0) store.append(record);
            auto* candidate = cfg->intent_router.enabled ? &msg->intent_candidate : nullptr;
            if (bot.is_followup(*msg, candidate, &msg->awaiting_details)) msg->reply_to_bot = true;
            const auto settings = cfg->groups.find(msg->peer_id);
            if (settings != cfg->groups.end() && !qlume::BotEngine::should_reply(*msg) &&
                msg->sender_id != msg->self_id && msg->message_id && !msg->text.empty() &&
                msg->text.size() <= 360 && !msg->quoted_message_id &&
                std::all_of(msg->segments.begin(), msg->segments.end(), [](const auto& part) {
                    return part.type == qlume::SegmentType::kText;
                })) {
                const auto& prefs = settings->second;
                const bool called = !prefs.chat_alias.empty() &&
                                    msg->text.rfind(prefs.chat_alias, 0) == 0;
                const bool question = qlume::ends_with(msg->text, "？") ||
                                      qlume::ends_with(msg->text, "?");
                if (called || (question && std::any_of(prefs.chat_topics.begin(),
                        prefs.chat_topics.end(), [&](const auto& topic) {
                            return msg->text.find(topic) != std::string::npos;
                        }))) {
                    msg->reply_to_bot = true;
                    msg->unsolicited = true;
                }
            }
            // 群聊防机器人互刷：只拦截会触发回复的消息
            if (cfg->loop_guard_enabled && qlume::BotEngine::should_reply(*msg) &&
                qlume::intervention(msg->text) != qlume::Intervention::kStop) {
                std::string reason;
                if (!loop_guard.allow(msg->peer_id, msg->sender_id, msg->mentioned,
                                      msg->reply_to_bot && !msg->intent_candidate,
                                      qlume::now_epoch_seconds(), &reason)) {
                    std::cerr << "[loop_guard] 拦截群 " << msg->peer_id << " 用户 "
                              << msg->sender_id << "：" << reason << "\n";
                    return;
                }
            }
        }
        bot.on_message(*msg);
    };

    // 接收线程只拆回执和入队。单消费者保持撤回、历史写入和触发顺序。
    std::mutex inbox_mutex;
    std::condition_variable inbox_cv;
    std::deque<std::string> inbox;
    std::size_t queued_bytes = 0;
    bool closing = false;
    std::thread events([&] {
        for (;;) {
            std::unique_lock<std::mutex> lock(inbox_mutex);
            inbox_cv.wait(lock, [&] { return closing || !inbox.empty(); });
            if (inbox.empty()) break;
            auto frame = std::move(inbox.front());
            queued_bytes -= frame.size();
            inbox.pop_front();
            lock.unlock();
            try {
                handle_event(frame);
            } catch (const std::exception& error) {
                std::cerr << "[event] " << error.what() << '\n';
            }
        }
    });
    client.set_message_callback([&](const std::string& frame) {
        std::lock_guard<std::mutex> lock(inbox_mutex);
        if (closing) return;
        if (inbox.size() >= 4096 || queued_bytes + frame.size() > 32 * 1024 * 1024) {
            std::cerr << "[event] 接收队列已满，丢弃新事件\n";
            return;
        }
        inbox.push_back(frame);
        queued_bytes += frame.size();
        inbox_cv.notify_one();
    });

    SetConsoleCtrlHandler(ctrl_handler, TRUE);
    const auto stop_name = L"Local\\QlumeStop-" + std::to_wstring(GetCurrentProcessId());
    HANDLE stop_event = CreateEventW(nullptr, TRUE, FALSE, stop_name.c_str());

    std::cout << std::unitbuf << "Qlume 启动，正在连接 OneBot ...\n";
    std::thread run_thread([&] { client.run(); });
    std::atomic<bool> schedule_stop{false};
    std::thread schedule_thread([&] { runtime.run_schedule(schedule_stop); });

    // 主线程等待退出信号（Ctrl+C）
    while (!g_stop) {
        if (stop_event) {
            if (WaitForSingleObject(stop_event, 100) == WAIT_OBJECT_0) break;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    if (stop_event) CloseHandle(stop_event);
    schedule_stop = true;
    {
        std::lock_guard<std::mutex> lock(inbox_mutex);
        closing = true;
    }
    inbox_cv.notify_one();
    events.join();

    // 先停止接收新消息并等待在途任务；给 AI 请求留出自然结束的宽限期，超时后取消
    const int shutdown_wait = (std::max)(1000, cfg->shutdown_wait_ms);
    const int grace_ms = (std::min)(5000, shutdown_wait);
    if (!bot.stop(grace_ms)) {
        std::cout << "等待在途任务超时，取消 AI 请求并继续退出...\n";
        runtime.cancel();
        if (!bot.stop(shutdown_wait - grace_ms)) {
            std::cerr << "在途任务仍未结束，强制退出\n";
            memory.save();
            std::_Exit(1);
        }
    }
    // 停止后台记忆巩固与历史回填线程
    {
        std::lock_guard<std::mutex> lock(mem_mutex);
        mem_stop = true;
    }
    mem_cv.notify_all();
    memory_ai.cancel();
    if (memory_thread.joinable()) memory_thread.join();
    {
        std::lock_guard<std::mutex> lock(backfill_mutex);
        backfill_stop = true;
    }
    backfill_cv.notify_all();
    if (backfill_thread.joinable()) backfill_thread.join();

    schedule_thread.join();
    client.stop();      // 触发 run() 返回（含自动重连循环退出）
    run_thread.join();
    memory.save();      // 落盘（SQLite 已增量写入，此处兼容收尾）
    std::cout << "Qlume 已退出\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << "[qlume] " << error.what() << '\n';
    return 1;
}
