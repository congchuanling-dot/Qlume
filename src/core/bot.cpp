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

    std::string cur;
    std::size_t i = 0;
    while (i < text.size()) {
        const std::size_t len = static_cast<std::size_t>(
            utf8_char_len(static_cast<unsigned char>(text[i])));
        // 当前段装不下下一个字符时，先切一段（保证每段至少一个字符）
        if (cur.size() + len > static_cast<std::size_t>(limit) && !cur.empty()) {
            parts.push_back(cur);
            cur.clear();
        }
        cur.append(text, i, len);
        i += len;
    }
    if (!cur.empty()) parts.push_back(cur);
    return parts;
}

BotEngine::BotEngine(int debounce_ms, int debounce_max_ms)
    : debounce_ms_(debounce_ms), debounce_max_ms_(debounce_max_ms) {
    running_ = true;
    worker_ = std::thread([this] { scheduler_loop(); });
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
    p.last_at = now;
    cv_.notify_one();
}

void BotEngine::stop() {
    running_ = false;
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void BotEngine::scheduler_loop() {
    std::unique_lock<std::mutex> lock(mutex_);

    // 某会话的到期时间：静默 debounce_ms 或累计 debounce_max_ms，取较早者
    const auto deadline_of = [this](const Pending& p) {
        return std::min(p.last_at + std::chrono::milliseconds(debounce_ms_),
                        p.first_at + std::chrono::milliseconds(debounce_max_ms_));
    };

    while (running_) {
        // 1. 收集已到期的会话
        std::vector<std::pair<SessionKey, std::string>> due;
        const auto now = std::chrono::steady_clock::now();
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (deadline_of(it->second) <= now) {
                due.emplace_back(it->first, it->second.text);
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }

        // 2. 解锁后执行回调，避免在持锁状态下调用外部代码
        if (!due.empty()) {
            lock.unlock();
            for (const auto& kv : due) {
                if (on_merge_) on_merge_(kv.first, kv.second);
            }
            lock.lock();
            continue;
        }

        // 3. 计算下一个最早到期时间并等待
        auto next = std::chrono::steady_clock::time_point::max();
        for (const auto& kv : pending_) {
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

}  // namespace qlume
