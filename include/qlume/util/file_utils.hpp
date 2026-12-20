#pragma once

#include <optional>
#include <string>

namespace qlume {

// 递归创建目录（已存在则忽略错误）
void ensure_directory(const std::string& path);

// 原子写文件：先写临时文件再 rename，避免写一半崩溃留下坏文件
void atomic_write_file(const std::string& path, const std::string& content);

// 读取整个文件；文件不存在/打不开返回 nullopt
std::optional<std::string> read_file_text(const std::string& path);

}  // namespace qlume
