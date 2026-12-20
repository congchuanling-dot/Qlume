#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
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

    OnebotClient(std::string ws_url, std::string access_token, int heartbeat_timeout_ms = 45000,
                 std::string http_url = {}, std::string http_access_token = {});
    ~OnebotClient();

    OnebotClient(const OnebotClient&) = delete;
    OnebotClient& operator=(const OnebotClient&) = delete;

    void set_message_callback(MessageCallback cb);

    // 阻塞运行：连接 + 接收循环 + 自动重连，直到 stop()
    void run();
    void stop();

    // 发送消息段数组（支持 text / face / reply 等），message 用 OneBot 段数组形式
    void send_private_msg(std::int64_t user_id, const std::vector<ReplySegment>& segments);
    void send_group_msg(std::int64_t group_id, const std::vector<ReplySegment>& segments);
    void send_raw(const std::string& text);

    // 下载图片（file 为 image 段的 file 标识或 url）并转成 base64 data URL；失败返回 nullopt
    std::optional<std::string> fetch_image_data_url(const std::string& file) const;

    // 拉取被引用（回复）消息中的图片并转 base64 data URL；message_id 为被引用消息 id
    std::vector<std::string> fetch_quoted_images(std::int64_t message_id) const;

    // 拉取群主/管理员身份摘要（如 "群主：X\n管理员：Y、Z"）；失败返回空字符串
    std::string fetch_group_roles(std::int64_t group_id) const;

    // 拉取群聊最近消息（@ 触发时注入上下文），返回 "发送者(身份): 内容" 多行文本，过滤 self_id
    std::string fetch_group_history(std::int64_t group_id, int count,
                                    std::int64_t self_id) const;

private:
    bool connect_ws();
    void receive_loop();
    void watchdog_loop();
    void cleanup();
    bool stop_requested() const { return stop_requested_.load(); }

    MessageCallback on_message_;
    std::string ws_url_;
    std::string access_token_;
    std::string http_url_;
    std::string http_access_token_;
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
