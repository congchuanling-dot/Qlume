#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "qlume/core/onebot.hpp"
#include "qlume/core/intent.hpp"

namespace qlume {

// 会话唯一标识：私聊用对方 QQ，群聊用群号
struct SessionKey {
    MessageType type = MessageType::kUnknown;
    std::int64_t peer_id = 0;

    std::int64_t actor_id = 0;  // 群内按发言者隔离任务和记忆，0 表示旧版公共会话

    std::string topic;  // 只用于记忆、图片缓存，调度仍按会话串行

    bool operator==(const SessionKey& other) const {
        return type == other.type && peer_id == other.peer_id && actor_id == other.actor_id &&
               topic == other.topic;
    }
};

struct SessionKeyHash {
    std::size_t operator()(const SessionKey& key) const {
        return std::hash<int>{}(static_cast<int>(key.type)) ^
               (std::hash<std::int64_t>{}(key.peer_id) << 1) ^
               (std::hash<std::int64_t>{}(key.actor_id) << 2) ^ std::hash<std::string>{}(key.topic);
    }
};

// 触发后同一人继续补充的一条消息
struct FollowupMessage {
    std::int64_t time = 0;   // Unix 秒
    std::string text;        // 补充文本（纯图片时为 "[图片]"）
};

// 一次触发（@ 机器人 / 回复机器人 / 私聊）及其后续补充消息
struct TriggerInfo {
    bool unsolicited = false;
    bool intent_candidate = false;
    bool awaiting_details = false;
    std::vector<std::int64_t> message_ids;
    std::vector<std::int64_t> quote_ids;
    std::int64_t sender_id = 0;
    std::string sender_name;
    std::string sender_role;
    std::int64_t message_id = 0;
    std::int64_t quoted_message_id = 0;
    std::int64_t event_time = 0;          // 触发消息时间（Unix 秒）
    std::int64_t message_seq = 0;         // 触发消息序号（同秒消息排序用）
    std::string trigger_text;             // 触发消息原始文本
    std::string text;                     // 触发文本 + 后续补充合并（用于本轮提问）
    std::vector<FollowupMessage> followups;   // 触发后同一人的补充消息
    std::vector<std::string> image_urls;      // 触发及补充消息携带的图片地址
    std::vector<MediaRef> media;              // 视频/文件/语音等附件
    std::vector<std::string> forward_ids;     // 合并转发 id
};

// 防抖合并后投递给上层的任务信息（也是 MergeCallback 的参数）
struct MergedMessage {
    std::chrono::steady_clock::time_point received_at;
    std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
    bool expired() const {
        return cancelled->load() ||
               std::chrono::steady_clock::now() - received_at > std::chrono::minutes(2);
    }
    SessionKey key;
    std::int64_t sender_id = 0;           // 最后一次触发者 QQ（群聊时按"人"维护长期记忆）
    std::string sender_name;              // 最后一次触发者昵称
    std::string sender_role;              // 最后一次触发者群内身份 owner/admin/member
    std::int64_t message_id = 0;          // 最后一条触发消息 id（群聊引用回复用）
    std::int64_t quoted_message_id = 0;   // 最后一条触发消息引用（回复）的原消息 id
    std::string text;                     // 合并后的纯文本
    std::vector<std::string> image_urls;  // 消息直接携带的图片地址
    std::vector<MediaRef> media;          // 消息携带的视频/文件/语音
    std::vector<std::string> forward_ids; // 消息携带的合并转发 id
    std::vector<TriggerInfo> triggers;    // 本轮所有触发者条目（含补充消息）
    std::int64_t debounce_wait_ms = 0;    // 从首条触发消息到实际调度耗时（含防抖等待）
};

// 根据输入状态信号调整防抖截止时间；返回是否发生变化。
// event_type: 1=打字 3=语音输入 0/2=停止输入；停止输入会收紧过长的等待。
bool apply_typing_signal(std::chrono::steady_clock::time_point now,
                         std::chrono::steady_clock::time_point first_at,
                         std::chrono::steady_clock::time_point current_deadline,
                         int event_type, int extend_ms, int typing_max_ms, bool media_only,
                         std::chrono::steady_clock::time_point& out_deadline);

// 业务引擎：触发判定、防抖合并、Worker 池调度、每会话串行
class BotEngine {
public:
    // 防抖到期后，把合并好的消息交给上层处理（在 Worker 线程中执行）
    using MergeCallback = std::function<void(const MergedMessage&)>;

    BotEngine(int debounce_ms, int debounce_max_ms, int worker_threads = 2,
              int incomplete_wait_ms = 2000, int incomplete_max_wait_ms = 6000,
              int typing_extend_ms = 5500, int typing_max_ms = 20000, int followup_seconds = 25);
    ~BotEngine();

    BotEngine(const BotEngine&) = delete;
    BotEngine& operator=(const BotEngine&) = delete;

    void set_merge_callback(MergeCallback cb);
    // 仅有回答正在进行时才检查改口，独立于会话串行的回答线程。
    using Control = std::function<Intervention(const std::string&, const std::string&,
                                                bool, bool, const std::function<bool()>&)>;
    void set_control_callback(Control cb);
    // 写操作与合并重跑互斥，已执行的提醒不能因后续补充被再建一次。
    bool begin_effect(const MergedMessage& msg);

    // 收到一条消息后的入口：触发判定 + 写入/续接防抖缓冲
    void recall(const RecallNotice& notice);
    bool is_followup(const IncomingMessage& msg, bool* candidate = nullptr,
                     bool* awaiting = nullptr);
    void mark_answered(const SessionKey& key, bool awaiting_details = false);
    void on_message(const IncomingMessage& msg);

    // 收到输入状态通知：对匹配私聊会话的待处理条目延长/收紧等待
    void on_input_status(std::int64_t user_id, std::int64_t event_type);

    // 停止调度线程与 Worker 池。
    // wait_ms < 0 时等待所有在途任务结束；否则最多等待 wait_ms 毫秒。
    // 返回 true 表示线程已全部 join；false 表示超时仍在执行在途任务。
    bool stop(int wait_ms = -1);

    // 纯函数，便于单元测试
    static bool should_reply(const IncomingMessage& msg);
    static SessionKey session_key(const IncomingMessage& msg);

private:
    // 单条触发记录（含定时状态）
    struct PendingEntry {
        TriggerInfo info;
        std::chrono::steady_clock::time_point started_at;
        std::chrono::steady_clock::time_point last_at;
        bool inspected = false;
        bool mention_only = false;    // 群里单独 @，等待同一人录完语音
        bool awaiting_more = false;   // 最近一次判断为“没说完”，等待补充
        bool ready_now = false;       // 补充后刚刚说完整，立即到期
        bool has_deadline_override = false;   // 输入态信号调整后的截止时间
        std::chrono::steady_clock::time_point override_deadline;
    };

    struct Pending {
        std::vector<PendingEntry> entries;
    };

    // 计算条目的到期时间：未说完走 incomplete 等待，完整走普通防抖
    std::chrono::steady_clock::time_point deadline_of(const PendingEntry& entry) const;

    void scheduler_loop();
    void control_loop();
    void worker_loop(bool direct_only = false);

    int debounce_ms_;
    int debounce_max_ms_;
    int incomplete_wait_ms_;
    int incomplete_max_wait_ms_;
    int typing_extend_ms_;
    int typing_max_ms_;
    int followup_seconds_;

    mutable std::mutex mutex_;      // mutable：供 const 方法加锁
    std::condition_variable cv_;       // 调度线程等待
    std::condition_variable work_cv_;  // Worker 等待任务
    std::condition_variable done_cv_;  // 停止时等待在途任务结束

    std::unordered_map<SessionKey, Pending, SessionKeyHash> pending_;  // 防抖缓冲
    std::deque<MergedMessage> queue_;    // 待执行的合并任务
    std::unordered_set<SessionKey, SessionKeyHash> busy_;  // 正在处理的会话

    struct Active {
        std::vector<std::int64_t> ids;
        std::shared_ptr<std::atomic<bool>> cancelled;
        std::string question;
        bool replayable = true;
        int probes = 0;
    };
    std::unordered_map<SessionKey, Active, SessionKeyHash> active_;
    struct FollowupWindow {
        std::chrono::steady_clock::time_point until;
        bool awaiting_details;
        std::vector<std::int64_t> candidates;
    };
    std::unordered_map<SessionKey, FollowupWindow, SessionKeyHash> answered_;
    Control control_;
    std::thread controller_;
    std::thread scheduler_;
    std::vector<std::thread> workers_;
    std::atomic<bool> running_{false};
    int active_workers_ = 0;   // 正在执行回调的 Worker 数（持 mutex_ 访问）
    MergeCallback on_merge_;
};

}  // namespace qlume
