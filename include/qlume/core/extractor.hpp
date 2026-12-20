#pragma once

#include <string>
#include <vector>

#include "qlume/config.hpp"

namespace qlume {

struct ExtractResult {
    bool ok = false;
    std::string text;
    std::string error;
};

struct FrameExtractResult {
    bool ok = false;
    std::vector<std::string> frames;   // 生成的图片文件路径
    std::string error;
};

// 调用外部 Python 脚本抽取文档文本（PDF/Office/纯文本）
ExtractResult extract_document_text(const std::string& path, const ExtractToolConfig& cfg);

// 调用外部 Python 脚本对图片/视频抽帧，输出到 out_dir
FrameExtractResult extract_media_frames(const std::string& path, const std::string& out_dir,
                                        const ExtractToolConfig& cfg);

}  // namespace qlume
