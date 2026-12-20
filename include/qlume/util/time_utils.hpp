#pragma once

#include <cstdint>
#include <string>

namespace qlume {

// 当前 Unix 时间戳（秒）
std::int64_t now_epoch_seconds();

// 单调时钟毫秒数（用于心跳/看门狗计时，不受系统时间调整影响）
std::int64_t steady_now_ms();

// Unix 秒转本地时间字符串 YYYY-MM-DD HH:MM:SS；<=0 返回“未知时间”
std::string format_local_time(std::int64_t epoch_seconds);

}  // namespace qlume
