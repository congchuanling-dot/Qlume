#include "qlume/core/loop_guard.hpp"

#include <algorithm>

namespace qlume {

LoopGuard::LoopGuard(LoopGuardConfig cfg) : cfg_(cfg) {
    if (cfg_.window_secs <= 0) cfg_.window_secs = 300;
    if (cfg_.max_triggers <= 0) cfg_.max_triggers = 20;
    if (cfg_.max_quote_only <= 0) cfg_.max_quote_only = 6;
    if (cfg_.cooldown_secs <= 0) cfg_.cooldown_secs = 60;
}

bool LoopGuard::allow(std::int64_t group_id, std::int64_t user_id, bool is_at,
                      bool is_reply_to_bot, std::int64_t now_secs, std::string* reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& st = states_[{group_id, user_id}];
    const std::int64_t window_start = now_secs - cfg_.window_secs;
    while (!st.triggers.empty() && st.triggers.front() < window_start) {
        st.triggers.pop_front();
    }
    if (st.triggers.empty()) st.quote_only_streak = 0;
    if (now_secs < st.cooldown_until) {
        if (!is_at) {
            if (reason != nullptr) *reason = "疑似机器人互刷冷却中";
            return false;
        }
        st.cooldown_until = 0;   // 人类显式 @ 解除冷却
    }
    st.triggers.push_back(now_secs);
    if (static_cast<int>(st.triggers.size()) > cfg_.max_triggers) {
        st.cooldown_until = now_secs + cfg_.cooldown_secs;
        if (reason != nullptr) *reason = "群内触发过于频繁";
        return false;
    }
    const bool quote_only = is_reply_to_bot && !is_at;
    if (quote_only) {
        ++st.quote_only_streak;
        if (st.quote_only_streak >= cfg_.max_quote_only) {
            st.cooldown_until = now_secs + cfg_.cooldown_secs;
            st.quote_only_streak = 0;
            if (reason != nullptr) *reason = "连续纯引用触发过多";
            return false;
        }
    } else {
        st.quote_only_streak = 0;
    }
    return true;
}

}  // namespace qlume
