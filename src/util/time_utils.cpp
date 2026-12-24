#include "qlume/util/time_utils.hpp"

#include <chrono>
#include <ctime>
#include <iomanip>
#include <sstream>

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

std::optional<std::int64_t> parse_local_time(std::string text) {
    if (text.size() == 16) text += ":00";
    if (text.size() != 19) return std::nullopt;
    if (text[10] == 'T') text[10] = ' ';
    std::tm local{};
    std::istringstream input(text);
    if (!(input >> std::get_time(&local, "%Y-%m-%d %H:%M:%S"))) return std::nullopt;
    local.tm_isdst = -1;
    const auto seconds = std::mktime(&local);
    if (seconds <= 0 || format_local_time(seconds) != text) return std::nullopt;
    return seconds;
}

std::string local_weekday(std::int64_t epoch_seconds) {
    const auto t = static_cast<std::time_t>(epoch_seconds);
    std::tm local{};
#ifdef _MSC_VER
    if (localtime_s(&local, &t) != 0) return {};
#else
    if (!localtime_r(&t, &local)) return {};
#endif
    static constexpr const char* days[] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
    return days[local.tm_wday];
}

}  // namespace qlume
