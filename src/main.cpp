#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "qlume/config.hpp"
#include "qlume/core/agent.hpp"
#include "qlume/core/backfill.hpp"
#include "qlume/core/bot.hpp"
#include "qlume/core/extractor.hpp"
#include "qlume/core/group_store.hpp"
#include "qlume/core/loop_guard.hpp"
#include "qlume/core/media.hpp"
#include "qlume/core/memory.hpp"
#include "qlume/core/onebot.hpp"
#include "qlume/core/policy.hpp"
#include "qlume/util/string_utils.hpp"
#include "qlume/net/ai.hpp"
#include "qlume/net/onebot_client.hpp"
#include "qlume/persona.hpp"
#include "qlume/tools/builtin_tools.hpp"
#include "qlume/tools/search_planner.hpp"
#include "qlume/tools/web_search_tool.hpp"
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

// 取文本末尾不超过 max_bytes 的合法 UTF-8 片段（给规划器当对话上下文）
std::string tail_utf8(const std::string& text, std::size_t max_bytes) {
    if (text.size() <= max_bytes) return text;
    std::size_t start = text.size() - max_bytes;
    while (start < text.size() &&
           (static_cast<unsigned char>(text[start]) & 0xC0u) == 0x80u) {
        ++start;
    }
    return text.substr(start);
}

// 群消息数据库路径：未配置 db_path 时使用 data_dir/qlume.db
std::string resolve_db_path(const qlume::AppConfig& cfg) {
    if (!cfg.db_path.empty()) return cfg.db_path;
    return cfg.data_dir + "/qlume.db";
}

// 判断是否需要进入工具调用循环（仓库/B站/群历史/链接等）；普通闲聊走流式直答
bool needs_specific_tools(const std::string& text) {
    static const char* kWords[] = {
        "http://", "https://", "仓库", "代码", "reposcope", "bilibili", "B站",
        "群历史", "历史消息", "网页", "链接", "文档", "PDF", "pdf", "文件",
        "转发", "表情包", "表情", "图片", "附件", "README", "项目", "代码库",
    };
    for (const char* w : kWords) {
        if (text.find(w) != std::string::npos) return true;
    }
    return false;
}

std::size_t utf8_char_count_main(const std::string& text) {
    std::size_t n = 0;
    for (unsigned char c : text) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n;
}

// 返回不超过 max_chars 个字符的前缀字节数（不切断 UTF-8 码点）
std::size_t utf8_prefix_bytes(const std::string& text, std::size_t max_chars) {
    std::size_t i = 0;
    std::size_t count = 0;
    while (i < text.size() && count < max_chars) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        std::size_t len = 1;
        if ((lead & 0xE0) == 0xC0) len = 2;
        else if ((lead & 0xF0) == 0xE0) len = 3;
        else if ((lead & 0xF8) == 0xF0) len = 4;
        if (i + len > text.size()) len = 1;
        i += len;
        ++count;
    }
    return i;
}

// 找最后一个完整句子的结束位置（返回该位置之后的字节下标；没有则 npos）
std::size_t last_sentence_end(const std::string& text) {
    static const char* kEnds[] = {"。", "！", "？", "!", "?", "；", ";", "…", "\n"};
    std::size_t best = std::string::npos;
    for (const char* e : kEnds) {
        const std::size_t elen = std::char_traits<char>::length(e);
        const std::size_t pos = text.rfind(e);
        if (pos != std::string::npos) {
            const std::size_t end = pos + elen;
            if (best == std::string::npos || end > best) best = end;
        }
    }
    return best;
}

struct MemoryJob {
    qlume::SessionKey key;
    std::int64_t user_id = 0;
    std::vector<std::pair<qlume::Role, std::string>> evictions;
};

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

    const auto git = cfg.groups.find(group_id);
    const qlume::GroupConfig* gcfg = (git == cfg.groups.end()) ? nullptr : &git->second;
    const bool context_enabled = gcfg == nullptr ? true : gcfg->context_enabled;
    int context_limit = cfg.group_context_limit;
    int max_chars = cfg.group_context_max_chars;
    if (gcfg != nullptr) {
        if (gcfg->context_limit > 0) context_limit = gcfg->context_limit;
        if (gcfg->context_max_chars > 0) max_chars = gcfg->context_max_chars;
    }

    const std::string group_name = client.fetch_group_name(group_id);
    if (!group_name.empty()) out += "【群名】" + group_name + "\n";

    if (context_enabled) {
        // 本次触发消息 id 集合：最近群消息里跳过，避免与下方“本次 @ 的消息”重复
        std::unordered_set<std::int64_t> trigger_ids;
        for (const auto& t : msg.triggers) {
            if (t.message_id != 0) trigger_ids.insert(t.message_id);
        }

        const auto recent = store.recent(group_id, context_limit);
        std::string recent_lines;
        for (const auto& m : recent) {
            if (m.user_id == self_id) continue;   // 不把机器人自己的发言当作人类上下文
            if (trigger_ids.count(m.message_id) != 0) continue;
            recent_lines += qlume::format_group_message_line(m) + "\n";
        }
        if (max_chars > 0 && static_cast<int>(recent_lines.size()) > max_chars) {
            recent_lines = "（较早的群消息已截断）\n" +
                           qlume::truncate_utf8_tail(recent_lines, max_chars);
        }
        if (!recent_lines.empty()) out += "【群聊最近消息】\n" + recent_lines;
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
        qlume::SearchPlanner planner(cfg->query_planner,
                                     read_env(cfg->query_planner.api_key_env));
        qlume::SemanticReranker reranker(cfg->rerank, read_env(cfg->rerank.api_key_env));
        const int display_count = search_max > 0 ? search_max : cfg->web_search.max_results;
        const auto t0 = std::chrono::steady_clock::now();
        auto elapsed_ms = [&t0]() {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - t0)
                       .count();
        };
        std::optional<std::vector<qlume::SearchResult>> results;
        qlume::SearchPlan plan;
        bool have_plan = false;
        long long plan_ms = 0;
        long long search_stage_ms = 0;
        long long rerank_ms = 0;
        if (planner.available()) {
            std::string plan_err;
            const auto tp0 = std::chrono::steady_clock::now();
            auto plan_opt = planner.plan(search_query, {}, &plan_err);
            plan_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - tp0)
                          .count();
            if (plan_opt) {
                plan = *plan_opt;
                have_plan = true;
                if (!plan.need_search) {
                    std::cout << "规划器判定无需搜索（intent=" << plan.intent << "，耗时 "
                              << elapsed_ms() << "ms）\n";
                    return 0;
                }
                const auto planned = qlume::make_planned_search_input(plan, search_query);
                int candidate_count = display_count;
                if (reranker.available() &&
                    cfg->rerank.max_candidates > candidate_count) {
                    candidate_count = cfg->rerank.max_candidates;
                }
                const auto ts0 = std::chrono::steady_clock::now();
                results =
                    client.search_with_plan(planned, candidate_count, search_deep || plan.deep);
                search_stage_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now() - ts0)
                                      .count();
                if (results && !results->empty() && reranker.available()) {
                    const auto tr0 = std::chrono::steady_clock::now();
                    std::string rerank_err;
                    *results = reranker.rerank(search_query, plan, *results, &rerank_err);
                    rerank_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - tr0)
                                    .count();
                }
                if (results && static_cast<int>(results->size()) > display_count) {
                    results->resize(static_cast<std::size_t>(display_count));
                }
            } else {
                std::cerr << "规划器失败（" << plan_err << "），退回规则检索\n";
            }
        }
        if (!results) results = client.search(search_query, display_count, search_deep);
        const auto elapsed = elapsed_ms();
        if (!results) {
            std::cout << "搜索失败：上游不可用或无结果（耗时 " << elapsed << "ms）\n";
            return 1;
        }
        std::map<std::string, int> source_counts;
        for (const auto& r : *results) {
            ++source_counts[r.source.empty() ? "未知" : r.source];
        }
        std::cout << "搜索「" << search_query << "」 结果 " << results->size() << " 条，耗时 "
                  << elapsed << "ms（规划 " << plan_ms << "ms / 检索 " << search_stage_ms
                  << "ms / 重排 " << rerank_ms << "ms）"
                  << (search_deep ? "（深度）" : "（快路径）") << "\n";
        if (have_plan) {
            std::cout << "规划: intent=" << plan.intent << " subject=" << plan.subject
                      << " deep=" << (plan.deep ? "true" : "false") << " queries=";
            for (std::size_t i = 0; i < plan.queries.size(); ++i) {
                if (i > 0) std::cout << " | ";
                std::cout << plan.queries[i].q;
            }
            std::cout << "\n";
        }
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
    qlume::Persona persona;
    qlume::StickerLibrary stickers(cfg->stickers_dir,
                                   static_cast<std::size_t>((std::max)(0, cfg->max_image_bytes)));
    qlume::LoopGuard loop_guard(qlume::LoopGuardConfig{
        cfg->loop_guard_window_secs, cfg->loop_guard_max_triggers,
        cfg->loop_guard_max_quote_only, cfg->loop_guard_cooldown_secs});
    std::vector<std::string> image_roots = cfg->local_image_dirs;
    if (image_roots.empty()) image_roots.push_back(cfg->data_dir + "/images");
    // 通用 Agent 工具包：按配置注册 search_group_history / fetch_url / reposcope / biliscope / web_search
    qlume::ToolRegistry tools;
    qlume::register_builtin_tools(tools, *cfg, store);
    // 语义搜索规划与重排：快速模型判断是否搜索、改写子查询、重排候选
    auto read_env_key = [](const std::string& name) -> std::string {
        if (name.empty()) return {};
        const char* env = std::getenv(name.c_str());
        return env == nullptr ? std::string{} : std::string(env);
    };
    std::unique_ptr<qlume::SearchPlanner> planner;
    if (cfg->query_planner.enabled) {
        auto p = std::make_unique<qlume::SearchPlanner>(
            cfg->query_planner, read_env_key(cfg->query_planner.api_key_env));
        if (p->available()) {
            planner = std::move(p);
        } else {
            std::cerr << "[search] query_planner 已启用但缺少密钥/配置，降级为主模型工具调用\n";
        }
    }
    std::unique_ptr<qlume::SemanticReranker> reranker;
    if (cfg->rerank.enabled) {
        auto r = std::make_unique<qlume::SemanticReranker>(
            cfg->rerank, read_env_key(cfg->rerank.api_key_env));
        if (r->available()) reranker = std::move(r);
    }
    // 预检索客户端：由语义规划器决定是否搜索并注入证据包
    std::unique_ptr<qlume::WebSearchClient> auto_search;
    if (cfg->web_search.enabled) {
        auto search_client = std::make_unique<qlume::WebSearchClient>(
            cfg->web_search, read_env_key(cfg->web_search.api_key_env));
        if (search_client->available()) auto_search = std::move(search_client);
    }
    qlume::BotEngine bot(cfg->debounce_ms, cfg->debounce_max_ms, cfg->worker_threads,
                         cfg->incomplete_wait_ms, cfg->incomplete_max_wait_ms,
                         cfg->debounce_typing_extend_ms, cfg->debounce_typing_max_ms);
    std::atomic<std::int64_t> self_id{0};   // 机器人自身 QQ，从事件里学到
    std::atomic<int> media_seq{0};

    // 异步记忆巩固线程：先发回复，再在后台做摘要 + 长期记忆抽取
    qlume::AiClient memory_ai(cfg->ai.api_base, key_env, cfg->ai.model, cfg->ai.timeout_ms,
                              cfg->ai.max_retries);
    std::mutex mem_mutex;
    std::condition_variable mem_cv;
    std::deque<MemoryJob> mem_queue;
    bool mem_stop = false;
    std::thread memory_thread([&] {
        while (true) {
            MemoryJob job;
            {
                std::unique_lock<std::mutex> lock(mem_mutex);
                mem_cv.wait(lock, [&] { return mem_stop || !mem_queue.empty(); });
                if (mem_stop) break;
                job = std::move(mem_queue.front());
                mem_queue.pop_front();
            }
            const auto t0 = std::chrono::steady_clock::now();
            memory.consolidate_evictions(memory_ai, job.key, job.user_id, job.evictions);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();
            std::cerr << "[latency] memory_bg=" << ms << "ms\n";
        }
    });

    // 每个群首次触发时异步回填一次历史消息；失败后可重试，成功后才永久标记完成
    qlume::GroupBackfillTracker backfill_tracker;
    std::mutex backfill_mutex;
    std::condition_variable backfill_cv;
    std::deque<std::int64_t> backfill_queue;
    bool backfill_stop = false;
    auto run_group_backfill = [&](std::int64_t group_id) {
        bool any_request_ok = false;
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
                if (!request_ok) break;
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
                if (inserted == 0 || static_cast<int>(batch.size()) < request_count ||
                    oldest == nullptr) {
                    break;
                }
                if (oldest->message_id == anchor) break;
                anchor = oldest->message_id;
            }
        } catch (...) {
            any_request_ok = false;
        }
        backfill_tracker.finish(group_id, any_request_ok);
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
        const std::int64_t user_id = is_group ? msg.sender_id : msg.key.peer_id;
        const qlume::SenderRole role =
            qlume::resolve_sender_role(*cfg, msg.key.type, msg.key.peer_id, user_id);
        if (role == qlume::SenderRole::kBlocked) return;

        // 纯空触发（例如只 @ 没内容且等待超时）不调用 AI
        if (msg.text.empty() && msg.image_urls.empty() && msg.media.empty() &&
            msg.forward_ids.empty() && msg.quoted_message_id == 0) {
            return;
        }

        using Clock = std::chrono::steady_clock;
        const auto t_start = Clock::now();
        auto t_mark = t_start;
        auto lap_ms = [&]() -> long long {
            const auto now = Clock::now();
            const auto ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(now - t_mark).count();
            t_mark = now;
            return ms;
        };
        long long prep_ms = 0;
        long long search_ms = 0;
        long long model_ms = 0;
        long long memory_ms = 0;
        long long send_accum_ms = 0;
        auto log_latency = [&]() {
            const long long total_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t_start)
                    .count();
            std::cerr << "[latency] debounce=" << msg.debounce_wait_ms << "ms prep=" << prep_ms
                      << "ms search=" << search_ms << "ms model=" << model_ms
                      << "ms memory=" << memory_ms << "ms send=" << send_accum_ms
                      << "ms total=" << total_ms << "ms\n";
        };

        // 群历史回填放后台线程，先回复用户
        if (is_group) schedule_group_backfill(msg.key.peer_id);

        // 图片多模态：消息直接携带的 + 引用（回复）消息里的，统一下载转 base64 data URL
        std::vector<std::string> data_urls;
        bool image_failed = false;
        for (const auto& u : msg.image_urls) {
            if (auto d = client.fetch_image_data_url(u)) data_urls.push_back(*d);
            else image_failed = true;
        }
        std::string quoted_prefix;
        if (msg.quoted_message_id != 0) {
            const auto quoted = client.fetch_quoted_images(msg.quoted_message_id);
            data_urls.insert(data_urls.end(), quoted.data_urls.begin(), quoted.data_urls.end());
            if (quoted.had_images && quoted.data_urls.empty()) image_failed = true;
            if (auto info = client.fetch_quoted_message(msg.quoted_message_id)) {
                if (!info->text.empty()) {
                    const std::string who = info->sender_name.empty()
                                                ? std::to_string(info->user_id)
                                                : info->sender_name;
                    quoted_prefix = "【引用消息】" + who + "：" + info->text + "\n";
                }
            }
        }

        // 群上下文：结构化消息（QQ/昵称/身份/时间）+ 提问者前后发言
        std::string gctx;
        if (is_group) {
            gctx = build_group_context(store, client, *cfg, msg, self_id.load());
            if (image_failed) {
                gctx += "【注意】用户发送或引用了图片，但图片下载失败，无法查看图片内容。\n";
            }
        }

        // 合并转发展开：提取文本并收集转发里的图片（限制数量）
        for (std::size_t i = 0; i < msg.forward_ids.size() && i < 2; ++i) {
            if (auto fwd = client.fetch_forward_content(msg.forward_ids[i])) {
                gctx += "【合并转发内容】\n" + fwd->text + "\n";
                for (const auto& ref : fwd->image_urls) {
                    if (data_urls.size() >= 8) break;
                    if (auto d = client.fetch_image_data_url(ref)) data_urls.push_back(*d);
                }
            } else {
                gctx += "【合并转发】内容获取失败\n";
            }
        }

        // 视频/文件/语音附件：下载到临时目录后抽帧或解析文档
        const std::string tmp_root = cfg->data_dir + "/tmp_media";
        for (const auto& ref : msg.media) {
            if (!cfg->extract.enabled) {
                gctx += "【附件】收到媒体/文件，但解析功能未启用\n";
                continue;
            }
            const auto downloaded =
                client.download_media(ref, static_cast<std::size_t>((std::max)(0, cfg->extract.max_media_bytes)));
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
                tmp_root + "/" + std::to_string(qlume::now_epoch_seconds()) + "_" +
                std::to_string(media_seq.fetch_add(1));
            std::error_code ec;
            std::filesystem::create_directories(temp_dir, ec);
            const std::string local_path = temp_dir + "/input." + ext;
            {
                std::ofstream out(local_path, std::ios::binary);
                out.write(downloaded->bytes.data(),
                          static_cast<std::streamsize>(downloaded->bytes.size()));
            }

            if (ref.type == qlume::SegmentType::kVideo) {
                const auto frames =
                    qlume::extract_media_frames(local_path, temp_dir + "/frames", cfg->extract);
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
                                            qlume::base64_encode(bytes));
                        ++added;
                    }
                    gctx += "【视频抽帧】已抽取 " + std::to_string(added) + " 帧\n";
                } else {
                    gctx += "【视频抽帧失败】" + frames.error + "\n";
                }
            } else if (ref.type == qlume::SegmentType::kFile) {
                const auto doc = qlume::extract_document_text(local_path, cfg->extract);
                if (doc.ok && !doc.text.empty()) {
                    gctx += "【附件内容 " + downloaded->filename + "】\n" + doc.text + "\n";
                } else {
                    gctx += "【附件解析失败】" + doc.error + "\n";
                }
            } else if (ref.type == qlume::SegmentType::kRecord) {
                gctx += "【语音】收到语音消息（暂未转文字）\n";
            }
            std::filesystem::remove_all(temp_dir, ec);
        }

        const std::string sticker_catalog = stickers.catalog_text();
        if (!sticker_catalog.empty()) gctx += sticker_catalog;

        std::string persona_path = cfg->persona_path;
        if (is_group) {
            const auto git = cfg->groups.find(msg.key.peer_id);
            if (git != cfg->groups.end() && !git->second.persona_path.empty()) {
                persona_path = git->second.persona_path;
            }
        }
        const std::string prompt_text = quoted_prefix + msg.text;
        prep_ms = lap_ms();
        bool search_prefetched = false;
        bool planner_failed = false;
        bool plan_need_search = false;
        if (!prompt_text.empty()) {
            if (planner && auto_search) {
                std::string plan_err;
                const auto plan_opt =
                    planner->plan(prompt_text, tail_utf8(gctx, 1500), &plan_err);
                if (plan_opt) {
                    plan_need_search = plan_opt->need_search;
                    if (plan_opt->need_search) {
                        const auto planned =
                            qlume::make_planned_search_input(*plan_opt, prompt_text);
                        int candidate_count = cfg->web_search.max_results;
                        if (reranker && reranker->available() &&
                            cfg->rerank.max_candidates > candidate_count) {
                            candidate_count = cfg->rerank.max_candidates;
                        }
                        auto results = auto_search->search_with_plan(
                            planned, candidate_count, plan_opt->deep);
                        if (results && !results->empty()) {
                            if (reranker && reranker->available()) {
                                std::string rerank_err;
                                *results = reranker->rerank(prompt_text, *plan_opt, *results,
                                                             &rerank_err);
                            }
                            if (static_cast<int>(results->size()) >
                                cfg->web_search.max_results) {
                                results->resize(
                                    static_cast<std::size_t>(cfg->web_search.max_results));
                            }
                            std::string evidence = qlume::build_evidence_pack(
                                *results, cfg->evidence.max_chars);
                            if (evidence.empty()) {
                                evidence =
                                    "【实时联网搜索结果（已为你检索，请直接据此回答）】\n" +
                                    qlume::WebSearchClient::format_results_for_prompt(*results);
                            }
                            gctx += evidence + "\n";
                            search_prefetched = true;
                        }
                    }
                } else {
                    planner_failed = true;
                    std::cerr << "[search] planner 失败，降级为主模型工具调用: " << plan_err
                              << "\n";
                }
            } else {
                // 未配置/不可用规划器：不做关键词预检索，交给主模型工具循环决定
                planner_failed = true;
            }
        }
        search_ms = lap_ms();
        const auto messages = memory.build_prompt(user_id, msg.key, persona.get(persona_path),
                                                  prompt_text, data_urls, gctx);

        // 发送辅助：单气泡 -> 分段发送 -> 整段发送
        bool first_msg = true;
        bool send_aborted = false;
        bool sent_any = false;
        const int max_bubbles = cfg->max_bubbles > 0 ? cfg->max_bubbles : 6;
        auto send_segments = [&](std::vector<qlume::ReplySegment> parts) -> bool {
            if (send_aborted) return false;
            if (sent_any && cfg->bubble_interval_ms > 0) {
                const auto ts = Clock::now();
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(cfg->bubble_interval_ms));
                send_accum_ms +=
                    std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - ts)
                        .count();
            }
            if (is_group && first_msg && msg.message_id != 0) {
                parts.insert(parts.begin(), {qlume::ReplySegment::Kind::kReply,
                                             std::to_string(msg.message_id)});
            }
            first_msg = false;
            const auto ts = Clock::now();
            bool sent = false;
            for (int attempt = 1; attempt <= 2 && !sent; ++attempt) {
                sent = is_group ? client.send_group_msg(msg.key.peer_id, parts,
                                                        cfg->send_timeout_ms)
                                : client.send_private_msg(msg.key.peer_id, parts,
                                                          cfg->send_timeout_ms);
                if (!sent) {
                    std::cerr << "[send] 分片发送失败，第 " << attempt << " 次尝试\n";
                }
            }
            send_accum_ms +=
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - ts).count();
            if (!sent) {
                std::cerr << "[send] 分片发送失败，停止后续分片以避免乱序\n";
                send_aborted = true;
                return false;
            }
            sent_any = true;
            return true;
        };
        auto send_bubble = [&](const std::string& bubble) -> bool {
            const std::string cleaned =
                qlume::strip_markdown_light(qlume::strip_noreply_markers(bubble));
            if (cleaned.empty()) return true;
            const auto reply_msgs = qlume::build_reply(cleaned, cfg->split_chars);
            for (const auto& segs : reply_msgs) {
                auto parts = qlume::resolve_reply_media(
                    segs, stickers, image_roots,
                    static_cast<std::size_t>((std::max)(0, cfg->max_image_bytes)));
                if (parts.empty()) continue;
                if (!send_segments(std::move(parts))) return false;
            }
            return true;
        };
        auto send_text = [&](const std::string& reply_text) {
            if (send_aborted) return;
            for (const auto& bubble :
                 qlume::split_chat_bubbles(reply_text, max_bubbles, cfg->bubble_soft_chars)) {
                if (!send_bubble(bubble)) break;
            }
        };

        std::optional<std::string> reply;
        std::string ai_error;
        bool used_streaming = false;
        int stream_sent_bubbles = 0;
        std::string stream_pending;
        bool stream_suppress = false;

        // 规划器已判定无需搜索且无本地工具需求时直接流式回答；
        // 规划失败/预检索失败/需要本地工具时进入工具循环（主模型仍可随时补搜）
        const bool local_tools_needed = needs_specific_tools(prompt_text);
        bool use_tool_loop = false;
        if (!tools.empty()) {
            if (search_prefetched) {
                use_tool_loop = local_tools_needed;
            } else if (planner_failed || plan_need_search) {
                use_tool_loop = true;
            } else {
                use_tool_loop = local_tools_needed;
            }
        }
        t_mark = Clock::now();
        if (!use_tool_loop) {
            used_streaming = true;
            auto on_delta = [&](const std::string& chunk) {
                if (send_aborted || stream_suppress) return;
                stream_pending += chunk;
                if (stream_pending.find("[[noreply]]") != std::string::npos ||
                    stream_pending.find("[[no_reply]]") != std::string::npos) {
                    return;
                }
                while (!send_aborted && !stream_suppress &&
                       stream_sent_bubbles < max_bubbles - 1) {
                    static const std::string kSplitMarker = "[[split]]";
                    const std::size_t sp = stream_pending.find(kSplitMarker);
                    if (sp != std::string::npos) {
                        std::string bubble = stream_pending.substr(0, sp);
                        stream_pending.erase(0, sp + kSplitMarker.size());
                        if (!qlume::trim_whitespace(bubble).empty() && send_bubble(bubble)) {
                            ++stream_sent_bubbles;
                        }
                        continue;
                    }
                    if (qlume::count_occurrences(stream_pending, "```") % 2 == 1) break;
                    const std::size_t total_chars = utf8_char_count_main(stream_pending);
                    const std::size_t cut = last_sentence_end(stream_pending);
                    if (cut != std::string::npos) {
                        const std::string prefix = stream_pending.substr(0, cut);
                        if (utf8_char_count_main(prefix) >= 20 ||
                            (cfg->bubble_soft_chars > 0 &&
                             total_chars >= static_cast<std::size_t>(cfg->bubble_soft_chars))) {
                            stream_pending.erase(0, cut);
                            if (!qlume::trim_whitespace(prefix).empty() && send_bubble(prefix)) {
                                ++stream_sent_bubbles;
                            }
                            continue;
                        }
                    }
                    if (cfg->bubble_soft_chars > 0 &&
                        total_chars >= static_cast<std::size_t>(cfg->bubble_soft_chars)) {
                        const std::size_t bytes = utf8_prefix_bytes(
                            stream_pending, static_cast<std::size_t>(cfg->bubble_soft_chars));
                        const std::string prefix = stream_pending.substr(0, bytes);
                        stream_pending.erase(0, bytes);
                        if (!qlume::trim_whitespace(prefix).empty() && send_bubble(prefix)) {
                            ++stream_sent_bubbles;
                        }
                        continue;
                    }
                    break;
                }
            };
            reply = ai.chat_stream(messages, on_delta, &ai_error);
        } else {
            const qlume::CompletionFn complete =
                [&ai, &ai_error](const std::vector<qlume::ChatMessage>& msgs,
                                 const std::vector<qlume::ToolSpec>& specs) {
                    std::string err;
                    auto result = ai.chat_with_tools(msgs, specs, &err);
                    if (!result) ai_error = err;
                    return result;
                };
            const qlume::ToolContext tool_ctx{is_group ? msg.key.peer_id : 0, user_id, role,
                                              search_prefetched};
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
        }
        model_ms = lap_ms();

        if (!reply || reply->empty()) {
            if (!ai_error.empty()) {
                std::cerr << "[ai] 请求失败（" << qlume::format_local_time(
                                 qlume::now_epoch_seconds()) << "）：" << ai_error << "\n";
                if (!ai.cancelled() && stream_sent_bubbles == 0) {
                    send_text("我这边暂时没连上，稍等一下再问。");
                }
            }
            log_latency();
            return;
        }

        // 静默：AI 请求不回（包含 [[noreply]] 即静默，并剥掉正文中的残留标记）
        if (qlume::is_noreply(*reply)) {
            log_latency();
            return;
        }
        const std::string reply_text =
            qlume::strip_markdown_light(qlume::strip_noreply_markers(*reply));
        if (reply_text.empty()) {
            log_latency();
            return;
        }

        if (used_streaming) {
            if (!send_aborted && !stream_suppress) {
                const std::string pending_clean =
                    qlume::strip_markdown_light(qlume::strip_noreply_markers(stream_pending));
                if (!pending_clean.empty()) {
                    const int remaining = (std::max)(1, max_bubbles - stream_sent_bubbles);
                    for (const auto& bubble : qlume::split_chat_bubbles(
                                                  pending_clean, remaining,
                                                  cfg->bubble_soft_chars)) {
                        if (!send_bubble(bubble)) break;
                    }
                }
            }
        } else {
            send_text(reply_text);
        }

        const auto mem_start = Clock::now();
        const std::string mem_text = prompt_text.empty() ? "[图片]" : prompt_text;
        memory.record_turns(msg.key, mem_text, reply_text);
        const auto evictions = memory.take_evictions(msg.key);
        if (!evictions.empty()) {
            {
                std::lock_guard<std::mutex> lock(mem_mutex);
                mem_queue.push_back(MemoryJob{msg.key, user_id, evictions});
            }
            mem_cv.notify_one();
        }
        memory.save();
        memory_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - mem_start)
                .count();
        log_latency();
    });

    client.set_message_callback([&](const std::string& json_text) {
        // 撤回通知：从群消息库删除对应消息
        if (auto recall = qlume::parse_recall_event(json_text)) {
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
        // 所有群消息先入库（含未 @ 机器人的消息），供上下文与前后发言查询
        if (msg->type == qlume::MessageType::kGroup) {
            const auto record = qlume::to_group_message(*msg);
            if (record.group_id > 0 && record.message_id != 0) store.append(record);
            // 群聊防机器人互刷：只拦截会触发回复的消息
            if (cfg->loop_guard_enabled && qlume::BotEngine::should_reply(*msg)) {
                std::string reason;
                if (!loop_guard.allow(msg->peer_id, msg->sender_id, msg->mentioned,
                                      msg->reply_to_bot, qlume::now_epoch_seconds(), &reason)) {
                    std::cerr << "[loop_guard] 拦截群 " << msg->peer_id << " 用户 "
                              << msg->sender_id << "：" << reason << "\n";
                    return;
                }
            }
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

    client.stop();      // 触发 run() 返回（含自动重连循环退出）
    run_thread.join();
    memory.save();      // 落盘（SQLite 已增量写入，此处兼容收尾）
    std::cout << "Qlume 已退出\n";
    return 0;
}
