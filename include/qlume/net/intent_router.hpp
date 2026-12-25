#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <vector>

#include "qlume/config.hpp"
#include "qlume/core/intent_plan.hpp"
#include "qlume/net/ai.hpp"

namespace qlume {

struct IntentInput {
    std::string current;
    bool group = false, media = false, candidate = false;
    int recent_images = 0;
    bool quoted = false, audio = false, awaiting = false;
    std::string previous_type, active;
    bool quick_chat = false;
};

struct IntentResult {
    IntentPlan plan;
    std::string status = "off";
    std::string draft;
    bool valid() const { return status == "ok"; }
};

// 每个合并好的问题只分类一次。网络请求只在 Worker 内发生。
class IntentRouter {
public:
    explicit IntentRouter(const AppConfig& config);
    bool available() const;
    IntentResult classify(const IntentInput& input, const std::vector<ChatMessage>& history,
                          const std::function<bool()>& cancelled = {}) const;

private:
    IntentRouterConfig cfg_;
    std::string url_, model_, token_, prompt_;
    // WinHTTP 的超时按阶段计。达到整轮时限后，慢请求由本对象持有，避免阻塞会话或悬空引用。
    mutable std::atomic<std::int64_t> last_request_ms_{-1};
    mutable std::mutex mutex_;
    mutable std::vector<std::future<std::optional<std::string>>> late_;
};

}  // namespace qlume
