#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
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

// 业务引擎：触发判定、防抖合并、Worker 池调度、每会话串行
class BotEngine {
public:
    // 防抖到期后，把合并好的消息交给上层处理（在 Worker 线程中执行）
    // sender_id 为最后一次触发消息的发送者 QQ（群聊时用于按"人"维护长期记忆）
    // image_urls 为合并期间收到的图片地址（多模态输入）
    using MergeCallback = std::function<void(const SessionKey&, std::int64_t sender_id,
                                             const std::string& text,
                                             const std::vector<std::string>& image_urls)>;

    BotEngine(int debounce_ms, int debounce_max_ms, int worker_threads = 2);
    ~BotEngine();

    BotEngine(const BotEngine&) = delete;
    BotEngine& operator=(const BotEngine&) = delete;

    void set_merge_callback(MergeCallback cb);

    // 收到一条消息后的入口：触发判定 + 写入防抖缓冲
    void on_message(const IncomingMessage& msg);

    // 停止调度线程与 Worker 池
    void stop();

    // 纯函数，便于单元测试
    static bool should_reply(const IncomingMessage& msg);
    static SessionKey session_key(const IncomingMessage& msg);

private:
    struct Pending {
        std::string text;
        std::int64_t sender_id = 0;
        std::vector<std::string> image_urls;
        std::chrono::steady_clock::time_point first_at;
        std::chrono::steady_clock::time_point last_at;
    };
    struct Task {
        SessionKey key;
        std::int64_t sender_id = 0;
        std::string text;
        std::vector<std::string> image_urls;
    };

    void scheduler_loop();
    void worker_loop();

    int debounce_ms_;
    int debounce_max_ms_;

    std::mutex mutex_;
    std::condition_variable cv_;       // 调度线程等待
    std::condition_variable work_cv_;  // Worker 等待任务

    std::unordered_map<SessionKey, Pending, SessionKeyHash> pending_;  // 防抖缓冲
    std::deque<Task> queue_;           // 待执行的合并任务
    std::unordered_set<SessionKey, SessionKeyHash> busy_;  // 正在处理的会话

    std::thread scheduler_;
    std::vector<std::thread> workers_;
    std::atomic<bool> running_{false};
    MergeCallback on_merge_;
};

}  // namespace qlume
