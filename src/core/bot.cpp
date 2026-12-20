#include "qlume/core/bot.hpp"

namespace qlume {

namespace {

// 返回一个 UTF-8 字符占用的字节数（1~4），用于避免从多字节字符中间切断
int utf8_char_len(unsigned char c) {
    if ((c & 0x80u) == 0) return 1;
    if ((c & 0xE0u) == 0xC0u) return 2;
    if ((c & 0xF0u) == 0xE0u) return 3;
    if ((c & 0xF8u) == 0xF0u) return 4;
    return 1;  // 非法序列按单字节兜底
}

// 判断 text[pos] 是否是一个可断句标点的起点，返回其占用字节数（0 表示不是）
std::size_t punct_len(const std::string& text, std::size_t pos) {
    const unsigned char c = static_cast<unsigned char>(text[pos]);
    // 单字节标点/空白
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

std::vector<std::string> BotEngine::split_reply(const std::string& text, int limit) {
    std::vector<std::string> parts;
    if (text.empty()) return parts;
    if (limit <= 0) {
        parts.push_back(text);
        return parts;
    }

    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t remaining = text.size() - start;
        if (remaining <= static_cast<std::size_t>(limit)) {
            parts.push_back(text.substr(start));
            break;
        }

        const std::size_t max_cut = start + static_cast<std::size_t>(limit);
        // 优先在窗口内找一个标点作为切点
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
            // 无标点：回退到 UTF-8 边界硬切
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
    if (msg.text.empty()) return;   // 无文本（如纯图片）暂不触发

    const auto now = std::chrono::steady_clock::now();

    std::lock_guard<std::mutex> lock(mutex_);
    auto& p = pending_[session_key(msg)];
    if (p.text.empty()) {
        p.first_at = now;
    }
    p.text += msg.text;
    p.sender_id = msg.sender_id;   // 记录最后一次触发者，供上层按"人"维护记忆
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
        std::vector<Task> due;
        const auto now = std::chrono::steady_clock::now();
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (busy_.count(it->first) == 0 && deadline_of(it->second) <= now) {
                due.push_back({it->first, it->second.sender_id, it->second.text});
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

        Task task = std::move(queue_.front());
        queue_.pop_front();

        lock.unlock();
        try {
            if (on_merge_) on_merge_(task.key, task.sender_id, task.text);
        } catch (...) {
            // 保持 Worker 存活，避免一条异常消息拖垮整个池
        }
        lock.lock();

        busy_.erase(task.key);
        cv_.notify_all();  // 唤醒调度线程，处理该会话期间新到达的消息
    }
}

}  // namespace qlume
