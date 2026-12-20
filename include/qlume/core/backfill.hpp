#pragma once

#include <cstdint>
#include <mutex>
#include <unordered_set>

namespace qlume {

// 群历史回填状态跟踪：同一群同时只允许一个 Worker 回填，
// 成功后才标记完成；失败会清除运行标记，下次触发时可以重试。
class GroupBackfillTracker {
public:
    // 尝试开始回填：已成功或正在回填时返回 false
    bool try_begin(std::int64_t group_id);

    // 结束回填：success=true 永久标记完成；false 允许下次重试
    void finish(std::int64_t group_id, bool success);

    bool is_done(std::int64_t group_id) const;
    bool is_running(std::int64_t group_id) const;

private:
    mutable std::mutex mutex_;
    std::unordered_set<std::int64_t> done_;
    std::unordered_set<std::int64_t> running_;
};

}  // namespace qlume
