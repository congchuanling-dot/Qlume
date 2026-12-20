#pragma once

#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

namespace qlume {

// 把 JSON 里可能是字符串或数字的值安全转成 int64（失败返回 0）
std::int64_t json_to_i64(const nlohmann::json& v);

// 读取 JSON 对象字段并转 int64；字段不存在/类型不符返回 0
std::int64_t json_field_i64(const nlohmann::json& obj, const char* key);

// 读取 JSON 对象字符串字段；不存在/不是字符串返回空串
std::string json_field_str(const nlohmann::json& obj, const char* key);

// 从 LLM 输出中剥离可能的 ```json 围栏，取出首尾花括号之间的 JSON 片段
std::string extract_json_object(const std::string& s);

}  // namespace qlume
