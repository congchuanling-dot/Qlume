#pragma once

#include <filesystem>
#include <mutex>
#include <string>

namespace qlume {

// 机器人人格（system prompt）：从 persona.md 读取，按文件 mtime 热加载
class Persona {
public:
    Persona() = default;

    // 读取指定路径的人格文本；文件不存在/为空时返回默认值
    std::string get(const std::string& path);

private:
    void reload(const std::string& path);

    std::string text_ = "你是一个友好的 QQ 聊天助手，回答简洁、自然。";
    std::filesystem::file_time_type mtime_{};
    std::mutex mu_;
};

}  // namespace qlume
