#include "qlume/core/bot.hpp"

#include <algorithm>

#include "qlume/util/string_utils.hpp"
#include "qlume/util/validation_utils.hpp"

namespace qlume {

namespace {

using Clock = std::chrono::steady_clock;

// 判断条目是否“没说完”：空文本且没有图片/引用需要继续等，
// 文本按结尾标点、括号闭合与承接词规则判断
bool entry_incomplete(const TriggerInfo& info) {
    const std::string t = trim_whitespace(info.text);
    if (t.empty()) {
        const bool has_content = !info.image_urls.empty() || info.quoted_message_id != 0;
        return !has_content;
    }
    return is_likely_incomplete(t);
}

}  // namespace

bool BotEngine::should_reply(const IncomingMessage& msg) {
    if (msg.sender_id == msg.self_id) return false;   // 忽略自己发的，防死循环
    if (msg.type == MessageType::kPrivate) return true;
    if (msg.type == MessageType::kGroup) return msg.mentioned || msg.reply_to_bot;
    return false;
}

SessionKey BotEngine::session_key(const IncomingMessage& msg) {
    return {msg.type, msg.peer_id};
}

bool apply_typing_signal(std::chrono::steady_clock::time_point now,
                         std::chrono::steady_clock::time_point first_at,
                         std::chrono::steady_clock::time_point current_deadline,
                         int event_type, int extend_ms, int typing_max_ms, bool media_only,
                         std::chrono::steady_clock::time_point& out_deadline) {
    using std::chrono::milliseconds;
    if (extend_ms < 0) extend_ms = 0;
    if (typing_max_ms < 0) typing_max_ms = 0;
    if (event_type == 1 || event_type == 3) {
        const auto cap = first_at + milliseconds(typing_max_ms);
        auto extended = now + milliseconds(extend_ms);
        if (extended > cap) extended = cap;
        if (extended > current_deadline) {
            out_deadline = extended;
            return true;
        }
        return false;
    }
    if (event_type == 0 || event_type == 2) {
        const auto floor = now + milliseconds(media_only ? 2500 : 1600);
        if (current_deadline > floor) {
            out_deadline = floor;
            return true;
        }
        return false;
    }
    return false;
}

BotEngine::BotEngine(int debounce_ms, int debounce_max_ms, int worker_threads,
                     int incomplete_wait_ms, int incomplete_max_wait_ms,
                     int typing_extend_ms, int typing_max_ms)
    : debounce_ms_(std::max(0, debounce_ms)),
      debounce_max_ms_(std::max(std::max(0, debounce_ms), debounce_max_ms)),
      incomplete_wait_ms_(std::max(0, incomplete_wait_ms)),
      incomplete_max_wait_ms_(std::max(std::max(0, incomplete_wait_ms),
                                        incomplete_max_wait_ms)),
      typing_extend_ms_(std::max(0, typing_extend_ms)),
      typing_max_ms_(std::max(std::max(0, typing_extend_ms), typing_max_ms)) {
    if (worker_threads < 1) worker_threads = 1;
    running_ = true;
    scheduler_ = std::thread([this] { scheduler_loop(); });
    workers_.reserve(static_cast<std::size_t>(worker_threads));
    for (int i = 0; i < worker_threads; ++i) {
        workers_.emplace_back([this] { worker_loop(); });
    }
}

BotEngine::~BotEngine() {
    stop();
}

void BotEngine::set_merge_callback(MergeCallback cb) {
    on_merge_ = std::move(cb);
}

std::chrono::steady_clock::time_point BotEngine::deadline_of(
    const PendingEntry& entry) const {
    if (entry.has_deadline_override) return entry.override_deadline;
    if (entry.ready_now) return entry.last_at;   // 刚补充完整，立即到期
    if (entry.awaiting_more) {
        const auto by_silence = entry.last_at + std::chrono::milliseconds(incomplete_wait_ms_);
        const auto by_cap = entry.started_at + std::chrono::milliseconds(incomplete_max_wait_ms_);
        return std::min(by_silence, by_cap);
    }
    const auto by_silence = entry.last_at + std::chrono::milliseconds(debounce_ms_);
    const auto by_cap = entry.started_at + std::chrono::milliseconds(debounce_max_ms_);
    return std::min(by_silence, by_cap);
}

void BotEngine::on_message(const IncomingMessage& msg) {
    if (!running_) return;   // 已开始停止：不再接收新消息
    const auto now = Clock::now();
    const bool trigger = should_reply(msg);
    const auto urls = image_urls_of(msg);
    const auto media = media_refs_of(msg);
    const auto forwards = forward_ids_of(msg);

    // 非触发且无文本无图片/附件/转发的事件直接忽略（仍由上层写入群消息库）
    if (!trigger && msg.text.empty() && urls.empty() && media.empty() && forwards.empty()) return;

    const SessionKey key = session_key(msg);
    std::lock_guard<std::mutex> lock(mutex_);

    // 1) 如果该会话中已有这个人的待处理条目，则并入作为补充发言。
    //    这样 @ 之后同一人继续发消息（不 @ 也算）可以续接同一轮提问。
    auto pit = pending_.find(key);
    if (pit != pending_.end()) {
        PendingEntry* target = nullptr;
        for (auto& entry : pit->second.entries) {
            if (entry.info.sender_id == msg.sender_id) target = &entry;
        }
        if (target != nullptr) {
            auto& info = target->info;
            if (!msg.text.empty()) {
                if (!info.text.empty()) info.text += "\n";
                info.text += msg.text;
                info.followups.push_back({msg.time, msg.text});
            } else if (!urls.empty()) {
                info.followups.push_back({msg.time, "[图片]"});
            }
            info.image_urls.insert(info.image_urls.end(), urls.begin(), urls.end());
            info.media.insert(info.media.end(), media.begin(), media.end());
            info.forward_ids.insert(info.forward_ids.end(), forwards.begin(), forwards.end());
            if (msg.quoted_message_id != 0) info.quoted_message_id = msg.quoted_message_id;
            if (trigger && msg.message_id != 0) info.message_id = msg.message_id;
            if (info.sender_name.empty()) info.sender_name = msg.sender_name;
            if (info.sender_role.empty()) info.sender_role = msg.sender_role;
            target->last_at = now;
            target->has_deadline_override = false;   // 新消息到达：按常规防抖重新计时

            const bool was_awaiting = target->awaiting_more;
            const bool was_ready = target->ready_now;
            const bool incomplete = entry_incomplete(info);
            target->awaiting_more = incomplete;
            // 原来是“没说完”等来的补充，说完整后立即到期；普通防抖期间补充仍走防抖
            target->ready_now = !incomplete && (was_awaiting || was_ready);
            cv_.notify_one();
            return;
        }
    }

    // 2) 非触发消息只入库，不开启新的回答
    if (!trigger) return;

    // 3) 创建新的触发条目
    PendingEntry entry;
    entry.info.sender_id = msg.sender_id;
    entry.info.sender_name = msg.sender_name;
    entry.info.sender_role = msg.sender_role;
    entry.info.message_id = msg.message_id;
    entry.info.quoted_message_id = msg.quoted_message_id;
    entry.info.event_time = msg.time;
    entry.info.message_seq = msg.message_seq;
    entry.info.trigger_text = msg.text;
    entry.info.text = msg.text;
    entry.info.image_urls = std::move(urls);
    entry.info.media = std::move(media);
    entry.info.forward_ids = std::move(forwards);
    entry.started_at = now;
    entry.last_at = now;
    entry.awaiting_more = entry_incomplete(entry.info);
    entry.ready_now = false;
    pending_[key].entries.push_back(std::move(entry));
    cv_.notify_one();
}

void BotEngine::on_input_status(std::int64_t user_id, std::int64_t event_type) {
    if (!running_) return;
    const auto now = Clock::now();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& kv : pending_) {
            // QQ input_status 仅用于私聊输入态
            if (kv.first.type != MessageType::kPrivate || kv.first.peer_id != user_id) continue;
            for (auto& entry : kv.second.entries) {
                if (entry.info.sender_id != user_id) continue;
                const bool media_only =
                    trim_whitespace(entry.info.text).empty() && !entry.info.image_urls.empty();
                std::chrono::steady_clock::time_point out;
                if (apply_typing_signal(now, entry.started_at, deadline_of(entry),
                                        static_cast<int>(event_type), typing_extend_ms_,
                                        typing_max_ms_, media_only, out)) {
                    entry.has_deadline_override = true;
                    entry.override_deadline = out;
                }
            }
        }
    }
    cv_.notify_all();
}

bool BotEngine::stop(int wait_ms) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        running_ = false;
        queue_.clear();   // 丢弃尚未开始的任务，只等待正在执行的回调结束
    }
    cv_.notify_all();
    work_cv_.notify_all();
    if (scheduler_.joinable()) scheduler_.join();

    if (wait_ms < 0) {
        for (auto& w : workers_) {
            if (w.joinable()) w.join();
        }
        workers_.clear();
        return true;
    }

    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!done_cv_.wait_for(lock, std::chrono::milliseconds(wait_ms),
                               [this] { return active_workers_ == 0; })) {
            return false;   // 超时：保留线程句柄供调用方取消后继续等待或强退
        }
    }
    for (auto& w : workers_) {
        if (w.joinable()) w.join();
    }
    workers_.clear();
    return true;
}

void BotEngine::scheduler_loop() {
    std::unique_lock<std::mutex> lock(mutex_);

    while (running_) {
        const auto now = Clock::now();

        // 1. 对非忙会话，取出已到期的条目组装任务；未到期的条目保留
        bool dispatched = false;
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (busy_.count(it->first) != 0) {
                ++it;
                continue;
            }
            // 同一轮只合并同一个发送者的条目：不同人的问题分开处理，避免答非所问
            std::int64_t target_sender = 0;
            bool found_due = false;
            for (const auto& e : it->second.entries) {
                if (deadline_of(e) <= now) {
                    target_sender = e.info.sender_id;
                    found_due = true;
                    break;
                }
            }
            if (!found_due) {
                ++it;
                continue;
            }

            std::vector<PendingEntry> due;
            std::vector<PendingEntry> remain;
            for (auto& e : it->second.entries) {
                if (e.info.sender_id == target_sender && deadline_of(e) <= now) {
                    due.push_back(std::move(e));
                } else {
                    remain.push_back(std::move(e));
                }
            }

            MergedMessage task;
            task.key = it->first;
            auto earliest = due.front().started_at;
            for (const auto& e : due) {
                if (e.started_at < earliest) earliest = e.started_at;
            }
            task.debounce_wait_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                        now - earliest)
                                        .count();
            for (const auto& e : due) {
                task.triggers.push_back(e.info);
                if (!task.text.empty() && !e.info.text.empty()) task.text += "\n";
                task.text += e.info.text;
                task.image_urls.insert(task.image_urls.end(), e.info.image_urls.begin(),
                                       e.info.image_urls.end());
                task.media.insert(task.media.end(), e.info.media.begin(), e.info.media.end());
                task.forward_ids.insert(task.forward_ids.end(), e.info.forward_ids.begin(),
                                        e.info.forward_ids.end());
            }
            const auto& last = due.back().info;
            task.sender_id = last.sender_id;
            task.sender_name = last.sender_name;
            task.sender_role = last.sender_role;
            task.message_id = last.message_id;
            task.quoted_message_id = last.quoted_message_id;
            queue_.push_back(std::move(task));
            busy_.insert(it->first);
            dispatched = true;
            if (remain.empty()) it = pending_.erase(it);
            else {
                it->second.entries = std::move(remain);
                ++it;
            }
        }

        if (dispatched) {
            work_cv_.notify_all();
            continue;
        }

        // 2. 计算下一个非忙会话条目最早到期时间并等待
        auto next = Clock::time_point::max();
        for (const auto& kv : pending_) {
            if (busy_.count(kv.first) != 0) continue;
            for (const auto& e : kv.second.entries) {
                const auto d = deadline_of(e);
                if (d < next) next = d;
            }
        }
        if (next == Clock::time_point::max()) {
            cv_.wait(lock);   // 无待处理条目，等新消息
        } else {
            cv_.wait_until(lock, next);
        }
    }
}

void BotEngine::worker_loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        work_cv_.wait(lock, [this] { return !running_ || !queue_.empty(); });
        if (!running_) break;

        MergedMessage task = std::move(queue_.front());
        queue_.pop_front();
        ++active_workers_;

        lock.unlock();
        try {
            if (on_merge_) on_merge_(task);
        } catch (...) {
            // 保持 Worker 存活，避免一条异常消息拖垮整个池
        }
        lock.lock();

        --active_workers_;
        busy_.erase(task.key);
        done_cv_.notify_all();   // 唤醒等待退出的线程
        cv_.notify_all();        // 唤醒调度线程，处理该会话期间新到达的消息
    }
}

}  // namespace qlume
