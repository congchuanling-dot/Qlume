#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "qlume/core/onebot.hpp"

namespace qlume {

// 会话唯一标识：私聊用对方 QQ，群聊用群号
struct SessionKey {
    MessageType type = MessageType::kUnknown;
    std::int64_t peer_id = 0;

    bool operator==(const SessionKey& other) const {
        return type == other.type && peer_id == other.peer_id;
    }
};

struct SessionKeyHash {
    std::size_t operator()(const SessionKey& key) const {
        return std::hash<int>{}(static_cast<int>(key.type)) ^
               (std::hash<std::int64_t>{}(key.peer_id) << 1);
    }
};

// 业务引擎：触发判定、防抖合并、回复分片、会话串行
class BotEngine {
public:
    // 防抖到期后，把合并好的消息交给上层处理
    using MergeCallback = std::function<void(const SessionKey&, const std::string&)>;

    BotEngine(int debounce_ms, int debounce_max_ms);
    ~BotEngine();

    BotEngine(const BotEngine&) = delete;
    BotEngine& operator=(const BotEngine&) = delete;

    void set_merge_callback(MergeCallback cb);

    // 收到一条消息后的入口：触发判定 + 写入防抖缓冲
    void on_message(const IncomingMessage& msg);

    // 停止调度线程
    void stop();

    // 纯函数，便于单元测试
    static bool should_reply(const IncomingMessage& msg);
    static SessionKey session_key(const IncomingMessage& msg);
    static std::vector<std::string> split_reply(const std::string& text, int limit);

private:
    struct Pending {
        std::string text;
        std::chrono::steady_clock::time_point first_at;
        std::chrono::steady_clock::time_point last_at;
    };

    void scheduler_loop();

    int debounce_ms_;
    int debounce_max_ms_;

    std::mutex mutex_;
    std::condition_variable cv_;
    std::unordered_map<SessionKey, Pending, SessionKeyHash> pending_;

    std::thread worker_;
    std::atomic<bool> running_{false};
    MergeCallback on_merge_;
};

}  // namespace qlume
