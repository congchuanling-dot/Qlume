#include "qlume/core/bot.hpp"

namespace qlume {

bool BotEngine::should_reply(const IncomingMessage& msg) {
    if (msg.sender_id == msg.self_id) return false;   // 忽略自己发的，防死循环
    if (msg.type == MessageType::kPrivate) return true;
    if (msg.type == MessageType::kGroup) return msg.mentioned || msg.reply_to_bot;
    return false;
}

SessionKey BotEngine::session_key(const IncomingMessage& msg) {
    return {msg.type, msg.peer_id};
}

BotEngine::BotEngine(int debounce_ms, int debounce_max_ms, int worker_threads)
    : debounce_ms_(debounce_ms), debounce_max_ms_(debounce_max_ms) {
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

void BotEngine::on_message(const IncomingMessage& msg) {
    if (!should_reply(msg)) return;

    const auto urls = image_urls_of(msg);
    if (msg.text.empty() && urls.empty()) return;   // 无文本且无图片，不触发

    const auto now = std::chrono::steady_clock::now();

    std::lock_guard<std::mutex> lock(mutex_);
    auto& p = pending_[session_key(msg)];
    if (p.text.empty() && p.image_urls.empty()) {
        p.first_at = now;
    }
    p.text += msg.text;
    p.image_urls.insert(p.image_urls.end(), urls.begin(), urls.end());
    p.sender_id = msg.sender_id;                 // 记录最后一次触发者，供上层按"人"维护记忆
    p.sender_name = msg.sender_name;
    p.sender_role = msg.sender_role;
    p.message_id = msg.message_id;               // 最后一条触发消息 id，供群聊引用回复
    p.quoted_message_id = msg.quoted_message_id; // 被引用原消息 id，供取被引用内容
    p.last_at = now;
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

    // 某会话的到期时间：静默 debounce_ms 或累计 debounce_max_ms，取较早者
    const auto deadline_of = [this](const Pending& p) {
        return std::min(p.last_at + std::chrono::milliseconds(debounce_ms_),
                        p.first_at + std::chrono::milliseconds(debounce_max_ms_));
    };

    while (running_) {
        // 1. 收集已到期且未在处理中的会话
        std::vector<MergedMessage> due;
        const auto now = std::chrono::steady_clock::now();
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (busy_.count(it->first) == 0 && deadline_of(it->second) <= now) {
                due.push_back(MergedMessage{it->first, it->second.sender_id,
                                            it->second.sender_name, it->second.sender_role,
                                            it->second.message_id, it->second.quoted_message_id,
                                            it->second.text, it->second.image_urls});
                busy_.insert(it->first);
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }

        // 2. 投递给 Worker 池，回到等待
        if (!due.empty()) {
            for (auto& t : due) queue_.push_back(std::move(t));
            work_cv_.notify_all();
            continue;
        }

        // 3. 计算下一个非 busy 会话的最早到期时间并等待
        auto next = std::chrono::steady_clock::time_point::max();
        for (const auto& kv : pending_) {
            if (busy_.count(kv.first)) continue;
            const auto d = deadline_of(kv.second);
            if (d < next) next = d;
        }

        if (next == std::chrono::steady_clock::time_point::max()) {
            cv_.wait(lock);   // 无待处理会话，等新消息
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
