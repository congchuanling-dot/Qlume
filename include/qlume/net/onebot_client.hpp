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
#include <unordered_map>
#include <vector>

#include "qlume/core/onebot.hpp"
#include "qlume/util/http_utils.hpp"

namespace qlume {

// 引用消息图片拉取结果：had_images 用于区分“没有图片”和“有图但下载失败”
struct ImageFetchResult {
    bool had_images = false;
    std::vector<std::string> data_urls;
};

// 下载后的通用媒体附件
struct DownloadedMedia {
    std::string bytes;
    std::string filename;
};

// 合并转发展开结果（递归展开后的可读文本 + 图片引用）
struct ForwardContent {
    std::string text;
    std::vector<std::string> image_urls;
};

// 群成员信息（用于身份/昵称兜底）
struct MemberInfo {
    std::int64_t user_id = 0;
    std::string nickname;
    std::string card;
    std::string role;    // owner / admin / member
    std::string title;
};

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

    // 发送消息段数组（支持 text / face / reply 等），message 用 OneBot 段数组形式。
    // 通过 echo 等待 SnowLuma 回执后再返回，timeout_ms 超时返回 false。
    bool send_private_msg(std::int64_t user_id, const std::vector<ReplySegment>& segments,
                          int timeout_ms = 10000);
    bool send_group_msg(std::int64_t group_id, const std::vector<ReplySegment>& segments,
                        int timeout_ms = 10000);
    bool connected();
    bool send_raw(const std::string& text);

    // 下载图片（file 为 image 段的 file 标识或 url）并转成 base64 data URL；失败返回 nullopt
    std::optional<std::string> fetch_image_data_url(
        const std::string& file, std::size_t max_bytes = 4194304) const;

    // 拉取被引用（回复）消息中的图片并转 base64 data URL；message_id 为被引用消息 id
    // 注意：message_id 为有符号值，负值合法，只有 0 才视为无效
    ImageFetchResult fetch_quoted_images(std::int64_t message_id) const;

    // 拉取被引用消息的文本与发送者信息
    std::optional<QuotedMessageInfo> fetch_quoted_message(std::int64_t message_id) const;

    // 递归展开合并转发（get_forward_msg），深度/节点/字符有上限
    std::optional<ForwardContent> fetch_forward_content(const std::string& forward_id,
                                                        int depth = 0) const;

    // 下载视频/文件/语音等媒体附件（优先用消息自带 url，否则通过 get_file 解析）
    std::optional<DownloadedMedia> download_media(const MediaRef& ref,
                                                  std::size_t max_bytes = 20 * 1024 * 1024) const;

    // 查询群名（带 TTL 缓存，失败返回空字符串）
    std::string fetch_group_name(std::int64_t group_id) const;

    // 拉取群消息历史（get_group_msg_history）。
    // anchor_message_id 为 0 时从最新消息开始；非 0 时以其为锚点翻页，
    // reverse_order=true 返回锚点及更旧消息，false 返回锚点及更新消息。
    // request_ok 非空时回写本次请求是否成功拿到合法响应（用于区分“无历史”与“网络失败”）
    std::vector<GroupMessage> fetch_group_messages(std::int64_t group_id, int count,
                                                   std::int64_t anchor_message_id = 0,
                                                   bool reverse_order = true,
                                                   bool* request_ok = nullptr) const;

    // 查询群成员信息（带 TTL 缓存，供 sender.role 缺失时兜底）
    std::optional<MemberInfo> fetch_member_info(std::int64_t group_id,
                                                std::int64_t user_id) const;
    // 仅取群身份（owner/admin/member）；失败返回空字符串
    std::string fetch_member_role(std::int64_t group_id, std::int64_t user_id) const;

private:
    struct PendingReply {
        bool done = false;
        bool ok = false;
        std::string wording;
    };

    bool connect_ws();
    void receive_loop();
    void watchdog_loop();
    void cleanup();
    bool stop_requested() const { return stop_requested_.load(); }

    // 发送 Action 并等待对应 echo 的回执；用于分片消息串行发送
    bool send_message_and_wait(const std::string& action, const std::string& id_key,
                               std::int64_t target_id,
                               const std::vector<ReplySegment>& segments, int timeout_ms);
    // 解析响应帧；返回 true 表示该帧是 Action 回执（已被消费，不交给事件回调）
    bool handle_reply_frame(const std::string& text);
    // 连接断开/停止时唤醒所有等待中的发送调用
    void fail_pending(const std::string& reason);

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

    // echo 回执等待：send_message_and_wait 注册 PendingReply，接收线程回填
    std::atomic<std::int64_t> echo_seq_{0};
    std::mutex pending_mutex_;
    std::condition_variable pending_cv_;
    std::unordered_map<std::string, PendingReply> pending_replies_;

    // 成员信息缓存：key = "group_id:user_id"，TTL 5 分钟
    struct MemberCacheEntry {
        MemberInfo info;
        std::chrono::steady_clock::time_point expires;
    };
    mutable std::mutex member_cache_mutex_;
    mutable std::unordered_map<std::string, MemberCacheEntry> member_cache_;

    // 群名缓存：key = group_id，TTL 10 分钟
    struct GroupNameCacheEntry {
        std::string name;
        std::chrono::steady_clock::time_point expires;
    };
    mutable std::mutex group_name_mutex_;
    mutable std::unordered_map<std::int64_t, GroupNameCacheEntry> group_name_cache_;
};

}  // namespace qlume
