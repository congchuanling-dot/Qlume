#pragma once

#include <string_view>

namespace qlume {

// 判断一段文本是否明显没说完（用于自适应等待后续补充消息）。
// 规则：空文本、以逗号/冒号/分号/破折号/省略号结尾、括号引号未闭合、
// 以承接词（然后/还有/但是…）结尾均视为未说完。
bool is_likely_incomplete(std::string_view text);

}  // namespace qlume
