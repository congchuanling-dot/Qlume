#include "qlume/core/bot.hpp"
#include "qlume/core/intent.hpp"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <string_view>

#include "qlume/util/string_utils.hpp"
#include "qlume/util/validation_utils.hpp"

namespace qlume {

namespace {

using Clock = std::chrono::steady_clock;
constexpr auto kMentionWait = std::chrono::seconds(60);

bool standalone_mention(const IncomingMessage& msg) {
    if (msg.type != MessageType::kGroup || !msg.mentioned || msg.quoted_message_id) return false;
    for (const auto& part : msg.segments) {
        if (part.type == SegmentType::kAt && part.target_id == msg.self_id) continue;
        if (part.type != SegmentType::kText) return false;
    }
    // QQ 名片后有时附带全角空格或不换行空格。
    std::string_view rest(msg.text);
    while (!rest.empty()) {
        if (std::isspace(static_cast<unsigned char>(rest.front()))) rest.remove_prefix(1);
        else if (rest.substr(0, 3) == "　") rest.remove_prefix(3);
        else if (rest.substr(0, 2) == "\xc2\xa0") rest.remove_prefix(2);
        else return false;
    }
    return true;
}

// 判断条目是否“没说完”：空文本且没有图片/引用需要继续等，
// 文本按结尾标点、括号闭合与承接词规则判断
bool entry_incomplete(const TriggerInfo& info) {
    const std::string t = trim_whitespace(info.text);
    if (t.empty()) {
        const bool has_content = !info.image_urls.empty() || !info.media.empty() ||
                                 !info.forward_ids.empty() || info.quoted_message_id != 0;
        return !has_content;
    }
    return is_likely_incomplete(t);
}

void collect_ids(TriggerInfo& info, const IncomingMessage& msg) {
    info.message_ids.push_back(msg.message_id);
    const auto previous = info.quote_ids.size();
    for (const auto& segment : msg.segments) {
        if (segment.type == SegmentType::kReply && segment.message_id) {
            info.quote_ids.push_back(segment.message_id);
        }
    }
    if (previous == info.quote_ids.size() && msg.quoted_message_id) {
        info.quote_ids.push_back(msg.quoted_message_id);
    }
}

}  // namespace

bool BotEngine::should_reply(const IncomingMessage& msg) {
    if (msg.sender_id == msg.self_id) return false;   // 忽略自己发的，防死循环
    if (msg.type == MessageType::kPrivate) return true;
    if (msg.type == MessageType::kGroup) return msg.mentioned || msg.reply_to_bot;
    return false;
}

SessionKey BotEngine::session_key(const IncomingMessage& msg) {
    return {msg.type, msg.peer_id, msg.type == MessageType::kGroup ? msg.sender_id : 0};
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
                     int typing_extend_ms, int typing_max_ms, int followup_seconds)
    : debounce_ms_(std::max(0, debounce_ms)),
      debounce_max_ms_(std::max(std::max(0, debounce_ms), debounce_max_ms)),
      incomplete_wait_ms_(std::max(0, incomplete_wait_ms)),
      incomplete_max_wait_ms_(std::max(std::max(0, incomplete_wait_ms),
                                        incomplete_max_wait_ms)),
      typing_extend_ms_(std::max(0, typing_extend_ms)),
      typing_max_ms_(std::max(std::max(0, typing_extend_ms), typing_max_ms)),
      followup_seconds_(followup_seconds) {
    if (worker_threads < 1) worker_threads = 1;
    running_ = true;
    scheduler_ = std::thread([this] { scheduler_loop(); });
    workers_.reserve(static_cast<std::size_t>(worker_threads));
    for (int i = 0; i < worker_threads; ++i) {
        workers_.emplace_back([this] { worker_loop(); });
    }
    // 通用线程都在忙时，给私聊留一个独立入口。单线程模式保留严格串行。
    if (worker_threads > 1) workers_.emplace_back([this] { worker_loop(true); });
}

BotEngine::~BotEngine() {
    stop();
}

void BotEngine::set_control_callback(Control cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_ || !cb || controller_.joinable()) return;
    control_ = std::move(cb);
    controller_ = std::thread([this] { control_loop(); });
}

bool BotEngine::begin_effect(const MergedMessage& msg) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = active_.find(msg.key);
    if (!running_ || msg.expired() || it == active_.end() ||
        it->second.cancelled != msg.cancelled) return false;
    it->second.replayable = false;
    return true;
}

void BotEngine::control_loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (running_) {
        auto found = pending_.end();
        auto wake = Clock::time_point::max();
        for (auto it = pending_.begin(); it != pending_.end(); ++it) {
            const auto active = active_.find(it->first);
            const auto& e = it->second.entries.front();
            if (active == active_.end() || active->second.cancelled->load() ||
                e.inspected || e.info.text.empty() || !e.info.media.empty() ||
                !e.info.image_urls.empty() || !e.info.forward_ids.empty() ||
                e.info.quoted_message_id || e.info.text.size() > 4096) continue;
            const auto due = e.last_at + std::chrono::milliseconds(90);
            if (due <= Clock::now()) {
                found = it;
                break;
            }
            wake = (std::min)(wake, due);
        }
        if (found == pending_.end()) {
            if (wake == Clock::time_point::max()) cv_.wait(lock);
            else cv_.wait_until(lock, wake);
            continue;
        }
        const auto key = found->first;
        auto& entry = found->second.entries.front();
        entry.inspected = true;
        const auto text = entry.info.text;
        const auto stamp = entry.last_at;
        const auto candidate = entry.info.intent_candidate;
        const auto old = active_.at(key);
        lock.unlock();
        auto decision = Intervention::kNone;
        try {
            decision = control_(old.question, text, key.type == MessageType::kGroup, candidate,
                [this, &old] { return !running_ || old.cancelled->load(); });
        } catch (const std::exception&) {
            // 检查失败保留两轮消息，走正常调度。
        }
        lock.lock();
        const auto active = active_.find(key);
        auto next = pending_.find(key);
        if (!running_ || decision == Intervention::kNone || active == active_.end() ||
            active->second.cancelled != old.cancelled || old.cancelled->load() ||
            next == pending_.end() || next->second.entries.front().last_at != stamp) continue;
        auto& update = next->second.entries.front();
        if (decision == Intervention::kAppend) {
            if (!active->second.replayable || old.question.empty() ||
                old.question.size() + text.size() > 8190) continue;
            update.info.text = old.question + "\n" + text;
            update.info.message_ids.insert(update.info.message_ids.end(), old.ids.begin(), old.ids.end());
        }
        old.cancelled->store(true);
        answered_.erase(key);
        if (decision == Intervention::kStop) pending_.erase(next);
        else {
            update.info.intent_candidate = false;
            update.ready_now = true;
        }
        cv_.notify_all();
    }
}

void BotEngine::set_merge_callback(MergeCallback cb) {
    on_merge_ = std::move(cb);
}

std::chrono::steady_clock::time_point BotEngine::deadline_of(
    const PendingEntry& entry) const {
    if (entry.info.unsolicited) return entry.last_at + std::chrono::seconds(4);
    if (entry.mention_only) return entry.started_at + kMentionWait;
    if (entry.has_deadline_override) return entry.override_deadline;
    if (entry.ready_now) return entry.last_at;   // 刚补充完整，立即到期
    if (entry.awaiting_more) {
        const auto by_silence = entry.last_at + std::chrono::milliseconds(incomplete_wait_ms_);
        const auto by_cap = entry.started_at + std::chrono::milliseconds(incomplete_max_wait_ms_);
        return std::min(by_silence, by_cap);
    }
    const auto& info = entry.info;
    const bool plain = !info.quoted_message_id && info.image_urls.empty() && info.media.empty() &&
                       info.forward_ids.empty() && !info.intent_candidate;
    int delay = debounce_ms_;
    if (plain && info.text.size() <= 120) {
        if (simple_greeting(info.text)) delay = std::min(delay, 250);
        else if (ends_with(info.text, "？") || ends_with(info.text, "?") ||
                 ends_with(info.text, "。") || ends_with(info.text, "！"))
            delay = std::min(delay, 380);
    }
    const auto by_silence = entry.last_at + std::chrono::milliseconds(delay);
    const auto by_cap = entry.started_at + std::chrono::milliseconds(debounce_max_ms_);
    return std::min(by_silence, by_cap);
}

void BotEngine::mark_answered(const SessionKey& key, bool awaiting_details) {
    if (key.type != MessageType::kGroup) return;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = Clock::now();
    for (auto it = answered_.begin(); it != answered_.end();) {
        if (it->second.until <= now) it = answered_.erase(it);
        else ++it;
    }
    answered_[key] = {now + std::chrono::seconds(followup_seconds_), awaiting_details};
}

bool BotEngine::is_followup(const IncomingMessage& msg, bool* candidate, bool* awaiting) {
    if (awaiting) *awaiting = false;
    if (candidate) *candidate = false;
    if (msg.type != MessageType::kGroup || msg.sender_id == msg.self_id ||
        msg.quoted_message_id != 0) return false;
    for (const auto& segment : msg.segments) {
        if (segment.type == SegmentType::kAt) return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto key = session_key(msg);
    const auto instant = intervention(msg.text);
    if (instant == Intervention::kStop || (!candidate && instant == Intervention::kReplace))
        return pending_.count(key) || active_.count(key);
    if (followup_seconds_ <= 0) return false;
    auto it = answered_.find(key);
    const bool open = it != answered_.end() && it->second.until > Clock::now();
    if (!candidate) {
        if (!open) return false;
        if (it->second.awaiting_details && !msg.text.empty() && msg.text.size() <= 144) {
            it->second.awaiting_details = false;
            return true;
        }
        return natural_followup(msg.text);
    }
    if (pending_.count(key) || msg.reply_to_bot || msg.mentioned || msg.text.empty() ||
        msg.text.size() > 1024) return false;
    for (const auto& part : msg.segments) if (part.type != SegmentType::kText) return false;
    if (open) {
        auto& ids = it->second.candidates;
        if (ids.size() >= 3 || std::find(ids.begin(), ids.end(), msg.message_id) != ids.end())
            return false;
        ids.push_back(msg.message_id);
        if (awaiting) *awaiting = it->second.awaiting_details;
    } else {
        auto active = active_.find(key);
        if (!control_ || active == active_.end() || active->second.probes >= 3) return false;
        ++active->second.probes;
    }
    *candidate = true;
    return true;
}

void BotEngine::recall(const RecallNotice& notice) {
    if (!notice.message_id) return;
    std::lock_guard<std::mutex> lock(mutex_);
    auto matches = [&](const SessionKey& key) {
        return notice.is_group ? key.type == MessageType::kGroup && key.peer_id == notice.group_id
                               : key.type == MessageType::kPrivate && key.peer_id == notice.user_id;
    };
    auto contains = [&](const auto& ids) {
        return std::find(ids.begin(), ids.end(), notice.message_id) != ids.end();
    };
    for (auto it = pending_.begin(); it != pending_.end();) {
        auto& entries = it->second.entries;
        if (matches(it->first)) {
            entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const auto& e) {
                return contains(e.info.message_ids) || contains(e.info.quote_ids);
            }), entries.end());
        }
        if (entries.empty()) it = pending_.erase(it);
        else ++it;
    }
    for (auto& [key, task] : active_) {
        if (matches(key) && contains(task.ids)) task.cancelled->store(true);
    }
}

void BotEngine::on_message(const IncomingMessage& msg) {
    if (!running_) return;   // 已开始停止：不再接收新消息
    const auto now = Clock::now();
    const bool trigger = should_reply(msg);
    const auto urls = image_urls_of(msg);
    const auto media = media_refs_of(msg);
    const auto forwards = forward_ids_of(msg);

    const bool addressed_elsewhere = !trigger && (msg.quoted_message_id ||
        std::any_of(msg.segments.begin(), msg.segments.end(), [](const auto& segment) {
            return segment.type == SegmentType::kAt;
        }));
    if (!trigger && !addressed_elsewhere && msg.text.empty() && urls.empty() &&
        media.empty() && forwards.empty()) return;
    const bool mention_only = standalone_mention(msg);

    const SessionKey key = session_key(msg);
    std::lock_guard<std::mutex> lock(mutex_);

    if (!running_) return;
    auto waiting = pending_.find(key);
    if (waiting != pending_.end() && waiting->second.entries.back().mention_only &&
        (addressed_elsewhere || now >= deadline_of(waiting->second.entries.back()) || mention_only)) {
        waiting->second.entries.pop_back();
        if (waiting->second.entries.empty()) pending_.erase(waiting);
        cv_.notify_all();
    }
    if (addressed_elsewhere) return;
    const auto action = intervention(msg.text);
    if (trigger && !msg.unsolicited && (action == Intervention::kStop ||
                    (!control_ && action == Intervention::kReplace))) {
        pending_.erase(key);
        answered_.erase(key);
        auto active = active_.find(key);
        if (active != active_.end()) active->second.cancelled->store(true);
        cv_.notify_all();
        if (action == Intervention::kStop) return;
    }
    // 1) 如果该会话中已有这个人的待处理条目，则并入作为补充发言。
    //    这样 @ 之后同一人继续发消息（不 @ 也算）可以续接同一轮提问。
    auto pit = pending_.find(key);
    if (msg.unsolicited && (pit != pending_.end() || busy_.count(key))) return;
    if (pit != pending_.end() && pit->second.entries.back().info.unsolicited && !trigger) {
        pending_.erase(pit);
        return;
    }
    if (pit != pending_.end() && pit->second.entries.back().info.unsolicited && trigger) {
        pending_.erase(pit);
        pit = pending_.end();
    }
    if (pit != pending_.end()) {
        auto* target = &pit->second.entries.back();
        if (target->info.sender_id == msg.sender_id) {
            auto& info = target->info;
            if (info.message_ids.size() >= 32 || info.text.size() + msg.text.size() > 65536) {
                std::cerr << "[bot] 补充消息超出单轮上限\n";
                return;
            }
            target->inspected = false;
            target->mention_only = false;
            if (trigger && !msg.intent_candidate) info.intent_candidate = false;
            collect_ids(info, msg);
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
            cv_.notify_all();
            return;
        }
    }

    // 2) 非触发消息只入库，不开启新的回答
    if (!trigger) return;

    // 3) 创建新的触发条目
    if ((pit != pending_.end() && pit->second.entries.size() >= 16) ||
        pending_.size() + busy_.size() >= 256) {
        std::cerr << "[bot] 队列已满\n";
        return;
    }
    PendingEntry entry;
    collect_ids(entry.info, msg);
    entry.info.awaiting_details = msg.awaiting_details;
    entry.info.unsolicited = msg.unsolicited;
    entry.info.intent_candidate = msg.intent_candidate;
    entry.info.sender_id = msg.sender_id;
    entry.info.sender_name = msg.sender_name;
    entry.info.sender_role = msg.sender_role;
    entry.info.message_id = msg.message_id;
    entry.info.quoted_message_id = msg.quoted_message_id;
    entry.info.event_time = msg.time;
    entry.info.message_seq = msg.message_seq;
    entry.mention_only = mention_only;
    if (!mention_only) {
        entry.info.trigger_text = msg.text;
        entry.info.text = msg.text;
    }
    entry.info.image_urls = std::move(urls);
    entry.info.media = std::move(media);
    entry.info.forward_ids = std::move(forwards);
    entry.started_at = now;
    entry.last_at = now;
    entry.awaiting_more = entry_incomplete(entry.info);
    pending_[key].entries.push_back(std::move(entry));
    cv_.notify_all();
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
    if (controller_.joinable()) controller_.join();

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
            auto& entry = it->second.entries.front();
            if (deadline_of(entry) > now) {
                ++it;
                continue;
            }
            if (entry.mention_only) {
                // 无补充时静默过期，既不调模型，也不占用工作线程。
                auto& entries = it->second.entries;
                entries.erase(entries.begin());
                if (entries.empty()) it = pending_.erase(it);
                else ++it;
                continue;
            }
            MergedMessage task;
            task.key = it->first;
            task.received_at = entry.started_at;
            task.debounce_wait_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - entry.started_at).count();
            auto& info = entry.info;
            task.sender_id = info.sender_id;
            task.sender_name = info.sender_name;
            task.sender_role = info.sender_role;
            task.message_id = info.message_id;
            task.quoted_message_id = info.quoted_message_id;
            task.text = info.text;
            task.image_urls = std::move(info.image_urls);
            task.media = std::move(info.media);
            task.forward_ids = std::move(info.forward_ids);
            auto ids = info.message_ids;
            ids.insert(ids.end(), info.quote_ids.begin(), info.quote_ids.end());
            const bool plain = !task.quoted_message_id && task.media.empty() &&
                               task.image_urls.empty() && task.forward_ids.empty();
            active_[task.key] = {std::move(ids), task.cancelled, plain ? task.text : ""};
            task.triggers.push_back(std::move(info));
            queue_.push_back(std::move(task));
            busy_.insert(it->first);
            dispatched = true;
            auto& entries = it->second.entries;
            entries.erase(entries.begin());
            if (entries.empty()) it = pending_.erase(it);
            else ++it;
        }

        if (dispatched) {
            work_cv_.notify_all();
            continue;
        }

        // 2. 计算下一个非忙会话条目最早到期时间并等待
        auto next = Clock::time_point::max();
        for (const auto& kv : pending_) {
            if (busy_.count(kv.first) != 0) continue;
            next = std::min(next, deadline_of(kv.second.entries.front()));
        }
        if (next == Clock::time_point::max()) {
            cv_.wait(lock);   // 无待处理条目，等新消息
        } else {
            cv_.wait_until(lock, next);
        }
    }
}

void BotEngine::worker_loop(bool direct_only) {
    std::unique_lock<std::mutex> lock(mutex_);
    const auto direct = [](const auto& item) { return item.key.type == MessageType::kPrivate; };
    while (true) {
        work_cv_.wait(lock, [&] {
            if (!running_) return true;
            if (direct_only) return std::any_of(queue_.begin(), queue_.end(), direct);
            return !queue_.empty();
        });
        if (!running_) break;

        auto next = queue_.begin();
        if (direct_only || Clock::now() - next->received_at < std::chrono::seconds(2)) {
            const auto first_private = std::find_if(queue_.begin(), queue_.end(), direct);
            if (first_private != queue_.end()) next = first_private;
        }
        MergedMessage task = std::move(*next);
        queue_.erase(next);
        ++active_workers_;

        lock.unlock();
        try {
            if (!task.expired() && on_merge_) on_merge_(task);
        } catch (const std::exception& error) {
            std::cerr << "[bot] 处理失败 " << error.what() << '\n';
        } catch (...) {
            std::cerr << "[bot] 未知异常\n";
        }
        lock.lock();

        --active_workers_;
        busy_.erase(task.key);
        active_.erase(task.key);
        done_cv_.notify_all();   // 唤醒等待退出的线程
        cv_.notify_all();        // 唤醒调度线程，处理该会话期间新到达的消息
    }
}

}  // namespace qlume
