#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <utility>

namespace qlume {

struct LoopGuardConfig {
    int window_secs = 300;
    int max_triggers = 20;
    int max_quote_only = 6;
    int cooldown_secs = 60;
};

// 群聊防机器人互刷：按 (群, 用户) 统计触发频率与连续纯引用，
// 超限后进入冷却；显式 @ 可以解除冷却。
class LoopGuard {
public:
    explicit LoopGuard(LoopGuardConfig cfg = {});

    // 判断一次群聊触发是否允许；now_secs 为 Unix 秒（便于单测注入）
    bool allow(std::int64_t group_id, std::int64_t user_id, bool is_at, bool is_reply_to_bot,
               std::int64_t now_secs, std::string* reason = nullptr);

private:
    struct State {
        std::deque<std::int64_t> triggers;
        int quote_only_streak = 0;
        std::int64_t cooldown_until = 0;
    };

    LoopGuardConfig cfg_;
    std::mutex mutex_;
    std::map<std::pair<std::int64_t, std::int64_t>, State> states_;
};

}  // namespace qlume
