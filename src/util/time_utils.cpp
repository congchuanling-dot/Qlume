#include "qlume/util/time_utils.hpp"

#include <chrono>
#include <ctime>

namespace qlume {

std::int64_t now_epoch_seconds() {
    return static_cast<std::int64_t>(std::time(nullptr));
}

std::int64_t steady_now_ms() {
    return static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

std::string format_local_time(std::int64_t epoch_seconds) {
    if (epoch_seconds <= 0) return "未知时间";
    const std::time_t t = static_cast<std::time_t>(epoch_seconds);
    std::tm tm_buf{};
#ifdef _MSC_VER
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    char buf[32] = {};
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_buf);
    return buf;
}

}  // namespace qlume
