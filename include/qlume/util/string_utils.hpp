#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace qlume {

std::size_t utf8_char_count(const std::string& text);
std::size_t utf8_char_bytes(unsigned char lead);
std::string tail_chars(const std::string& text, int count);

// ---- 字符串操作 ----

// 去掉首尾空白字符（isspace）
std::string trim_whitespace(std::string_view text);

// 去掉首尾出现在 chars 集合中的字符（如引号/反引号等）
std::string trim_chars(std::string_view text, std::string_view chars);

// 转小写（仅处理 ASCII，与原实现一致）
std::string to_lower(std::string s);

// 判断 text 是否以 suffix 结尾
bool ends_with(std::string_view text, std::string_view suffix);

// 统计 needle 在 text 中出现的次数（不重叠）
std::size_t count_occurrences(std::string_view text, std::string_view needle);

// 按长度上限切分纯文本：标点优先、UTF-8 码点边界兜底，每段不超过 limit 字节
std::vector<std::string> split_text_by_limit(const std::string& text, int limit);

// 只保留文本末尾不超过 max_bytes 字节（不切断 UTF-8 码点），用于上下文窗口裁剪
std::string truncate_utf8_tail(const std::string& text, int max_bytes);

// ---- 编码转换 ----

// UTF-8 std::string → 宽字符（WinHTTP 宽字符 API 用）
std::wstring to_wide(const std::string& s);

// 标准 base64 编码（多模态图片用）
std::string base64_encode(const std::string& data);

// 解码常见 HTML 实体（命名实体 + 十进制/十六进制数字实体）
std::string html_unescape(std::string_view text);

}  // namespace qlume
