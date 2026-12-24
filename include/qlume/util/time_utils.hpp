#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace qlume {

// 当前 Unix 时间戳（秒）
std::int64_t now_epoch_seconds();

// 单调时钟毫秒数（用于心跳/看门狗计时，不受系统时间调整影响）
std::int64_t steady_now_ms();

// Unix 秒转本地时间字符串 YYYY-MM-DD HH:MM:SS；<=0 返回“未知时间”
std::string format_local_time(std::int64_t epoch_seconds);

// 按机器本地时区解析 YYYY-MM-DD HH:MM[:SS]，拒绝非法日历日期。
std::optional<std::int64_t> parse_local_time(std::string text);
std::string local_weekday(std::int64_t epoch_seconds);

}  // namespace qlume
