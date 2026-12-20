#include "qlume/core/bot.hpp"

#include <algorithm>
#include <cctype>

namespace qlume {

namespace {

using Clock = std::chrono::steady_clock;

// 去掉首尾空白
std::string trim_text(std::string_view text) {
    std::size_t b = 0;
    std::size_t e = text.size();
    while (b < e && std::isspace(static_cast<unsigned char>(text[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(text[e - 1]))) --e;
    return std::string(text.substr(b, e - b));
}

// 判断 text 是否以指定 UTF-8 字符串结尾
bool ends_with(const std::string& text, const char* suffix) {
    const std::string s(suffix);
    return text.size() >= s.size() && text.compare(text.size() - s.size(), s.size(), s) == 0;
}

// 统计子串出现次数（用于判断括号/引号是否闭合）
std::size_t count_substr(const std::string& text, const char* sub) {
    const std::string needle(sub);
    if (needle.empty()) return 0;
    std::size_t n = 0;
    std::size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string::npos) {
        ++n;
        pos += needle.size();
    }
    return n;
}

// 判断条目是否“没说完”：空文本且没有图片/引用需要继续等，
// 文本按结尾标点、括号闭合与承接词规则判断
bool entry_incomplete(const TriggerInfo& info) {
    const std::string t = trim_text(info.text);
    if (t.empty()) {
        const bool has_content = !info.image_urls.empty() || info.quoted_message_id != 0;
        return !has_content;
    }
    return is_likely_incomplete(t);
}

}  // namespace

bool is_likely_incomplete(std::string_view text) {
    const std::string t = trim_text(text);
    if (t.empty()) return true;

    // 1) 括号/引号未闭合：常见于“（补充说明”“【重点”等没打完的输入
    struct Pair {
        const char* open;
        const char* close;
    };
    static const Pair kPairs[] = {
        {"(", ")"},
        {"[", "]"},
        {"{", "}"},
        {"（", "）"},
        {"【", "】"},
        {"「", "」"},
        {"『", "』"},
        {"《", "》"},
        {"“", "”"},
    };
    for (const auto& p : kPairs) {
        if (count_substr(t, p.open) > count_substr(t, p.close)) return true;
    }

    // 2) 结尾是明显的未完标点（句号/问号/感叹号/省略号不算）
    static const char* kIncompleteEndings[] = {
        "，", ",", "、", "：", ":", "；", ";", "—", "——", "-", "…", "...",
        "（", "(", "【", "[", "「", "『", "《", "“", "{",
    };
    for (const char* ending : kIncompleteEndings) {
        if (ends_with(t, ending)) return true;
    }

    // 3) 结尾是承接词，通常后面还有话
    static const char* kContinuationWords[] = {
        "然后", "还有", "而且", "但是", "不过", "因为", "所以", "就是", "接着",
        "另外", "以及", "或者", "比如", "例如", "如果", "虽然", "并且", "同时",
        "顺便", "帮我", "麻烦", "请帮我", "再帮我", "想问", "我想问", "还有就是",
        "另外就是", "或者说",
    };
    for (const char* word : kContinuationWords) {
        if (ends_with(t, word)) return true;
    }

    return false;
}

bool BotEngine::should_reply(const IncomingMessage& msg) {
    if (msg.sender_id == msg.self_id) return false;   // 忽略自己发的，防死循环
    if (msg.type == MessageType::kPrivate) return true;
    if (msg.type == MessageType::kGroup) return msg.mentioned || msg.reply_to_bot;
    return false;
}

SessionKey BotEngine::session_key(const IncomingMessage& msg) {
    return {msg.type, msg.peer_id};
}

BotEngine::BotEngine(int debounce_ms, int debounce_max_ms, int worker_threads,
                     int incomplete_wait_ms, int incomplete_max_wait_ms)
    : debounce_ms_(std::max(0, debounce_ms)),
      debounce_max_ms_(std::max(std::max(0, debounce_ms), debounce_max_ms)),
      incomplete_wait_ms_(std::max(0, incomplete_wait_ms)),
      incomplete_max_wait_ms_(std::max(std::max(0, incomplete_wait_ms),
                                        incomplete_max_wait_ms)) {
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
    const auto now = Clock::now();
    const bool trigger = should_reply(msg);
    const auto urls = image_urls_of(msg);

    // 非触发且无文本无图片的事件直接忽略（仍由上层写入群消息库）
    if (!trigger && msg.text.empty() && urls.empty()) return;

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
            if (msg.quoted_message_id != 0) info.quoted_message_id = msg.quoted_message_id;
            if (trigger && msg.message_id != 0) info.message_id = msg.message_id;
            if (info.sender_name.empty()) info.sender_name = msg.sender_name;
            if (info.sender_role.empty()) info.sender_role = msg.sender_role;
            target->last_at = now;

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
    entry.started_at = now;
    entry.last_at = now;
    entry.awaiting_more = entry_incomplete(entry.info);
    entry.ready_now = false;
    pending_[key].entries.push_back(std::move(entry));
    cv_.notify_one();
}

void BotEngine::stop() {
    running_ = false;
    cv_.notify_all();
    work_cv_.notify_all();
    if (scheduler_.joinable()) scheduler_.join();
    for (auto& w : workers_) {
        if (w.joinable()) w.join();
    }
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
            std::vector<PendingEntry> due;
            std::vector<PendingEntry> remain;
            for (auto& e : it->second.entries) {
                if (deadline_of(e) <= now) due.push_back(std::move(e));
                else remain.push_back(std::move(e));
            }
            if (due.empty()) {
                it->second.entries = std::move(remain);
                ++it;
                continue;
            }

            MergedMessage task;
            task.key = it->first;
            for (const auto& e : due) {
                task.triggers.push_back(e.info);
                if (!task.text.empty() && !e.info.text.empty()) task.text += "\n";
                task.text += e.info.text;
                task.image_urls.insert(task.image_urls.end(), e.info.image_urls.begin(),
                                       e.info.image_urls.end());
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
    while (running_) {
        work_cv_.wait(lock, [this] { return !running_ || !queue_.empty(); });
        if (!running_ && queue_.empty()) break;

        MergedMessage task = std::move(queue_.front());
        queue_.pop_front();

        lock.unlock();
        try {
            if (on_merge_) on_merge_(task);
        } catch (...) {
            // 保持 Worker 存活，避免一条异常消息拖垮整个池
        }
        lock.lock();

        busy_.erase(task.key);
        cv_.notify_all();  // 唤醒调度线程，处理该会话期间新到达的消息
    }
}

}  // namespace qlume
