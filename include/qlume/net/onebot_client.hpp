#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "qlume/core/onebot.hpp"
#include "qlume/net/winhttp_util.hpp"

namespace qlume {

// 连接 SnowLuma 的 OneBot v11 WebSocket 客户端（基于 Windows 原生 WinHTTP）
class OnebotClient {
public:
    // 收到一条文本消息（JSON 字符串）时的回调
    using MessageCallback = std::function<void(const std::string&)>;

    OnebotClient(std::string ws_url, std::string access_token, int heartbeat_timeout_ms = 45000);
    ~OnebotClient();

    OnebotClient(const OnebotClient&) = delete;
    OnebotClient& operator=(const OnebotClient&) = delete;

    void set_message_callback(MessageCallback cb);

    // 阻塞运行：连接 + 接收循环 + 自动重连，直到 stop()
    void run();
    void stop();

    void send_private_msg(std::int64_t user_id, const std::string& text);
    void send_group_msg(std::int64_t group_id, const std::string& text);
    // 发送消息段数组（支持 text / face 等），message 用 OneBot 段数组形式
    void send_private_msg(std::int64_t user_id, const std::vector<ReplySegment>& segments);
    void send_group_msg(std::int64_t group_id, const std::vector<ReplySegment>& segments);
    void send_raw(const std::string& text);

private:
    bool connect_ws();
    void receive_loop();
    void watchdog_loop();
    void cleanup();
    bool stop_requested() const { return stop_requested_.load(); }

    MessageCallback on_message_;
    std::string ws_url_;
    std::string access_token_;
    int heartbeat_timeout_ms_;

    WinHandle session_;
    WinHandle connect_;
    WinHandle websocket_;

    std::thread recv_thread_;
    std::thread watchdog_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> connection_lost_{false};
    std::atomic<long long> last_heartbeat_ms_{0};

    std::mutex send_mutex_;
    std::mutex stop_mutex_;
    std::condition_variable stop_cv_;
};

}  // namespace qlume
