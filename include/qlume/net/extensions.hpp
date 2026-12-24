#pragma once

#include <optional>
#include <string>

#include "qlume/config.hpp"
#include "qlume/core/agent.hpp"

namespace qlume {

// 输入原始音频，返回纯文本。合成与绘图返回可直接投给 OneBot 的 base64 文件。
bool can_transcribe(const MediaConfig& config);
bool can_synthesize(const MediaConfig& config);
std::optional<std::string> transcribe(const MediaConfig& config, const std::string& bytes);
std::optional<std::string> synthesize(const MediaConfig& config, const std::string& text);
std::optional<std::string> generate_image(const MediaConfig& config, const std::string& prompt,
                                          std::size_t max_bytes);

// 批量嵌入按 index 对齐，输出单位向量。任何格式错误均交由调用方回退本地检索。
std::vector<std::vector<float>> embed_texts(const AiConfig& config,
                                            const std::vector<std::string>& texts,
                                            const std::string& local_python = {});

void register_mcp(ToolRegistry& tools, const McpConfig& config);

}  // namespace qlume
