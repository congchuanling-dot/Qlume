#include "qlume/core/extractor.hpp"

#include <filesystem>
#include <string>
#include <vector>

#include "qlume/util/process_utils.hpp"

namespace qlume {

ExtractResult extract_document_text(const std::string& path, const ExtractToolConfig& cfg) {
    ExtractResult out;
    if (!cfg.enabled) {
        out.error = "extract 未启用";
        return out;
    }
    const auto res = run_process(
        cfg.python_bin,
        {cfg.script_path, "doc", path, std::to_string(cfg.max_doc_chars)},
        cfg.timeout_ms, 512 * 1024);
    if (!res.started) {
        out.error = "无法启动 python";
        return out;
    }
    if (res.timed_out) {
        out.error = "文档解析超时";
        return out;
    }
    if (res.exit_code != 0) {
        out.error = res.output.empty() ? "文档解析失败" : res.output;
        return out;
    }
    out.ok = true;
    out.text = res.output;
    return out;
}

FrameExtractResult extract_media_frames(const std::string& path, const std::string& out_dir,
                                        const ExtractToolConfig& cfg) {
    FrameExtractResult out;
    if (!cfg.enabled) {
        out.error = "extract 未启用";
        return out;
    }
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    const auto res = run_process(
        cfg.python_bin,
        {cfg.script_path, "frames", path, out_dir, std::to_string(cfg.max_frames)},
        cfg.timeout_ms, 256 * 1024);
    if (!res.started) {
        out.error = "无法启动 python";
        return out;
    }
    if (res.timed_out) {
        out.error = "媒体抽帧超时";
        return out;
    }
    if (res.exit_code != 0) {
        out.error = res.output.empty() ? "媒体抽帧失败" : res.output;
        return out;
    }
    std::size_t start = 0;
    while (start <= res.output.size()) {
        const std::size_t nl = res.output.find('\n', start);
        std::string line = (nl == std::string::npos) ? res.output.substr(start)
                                                     : res.output.substr(start, nl - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && std::filesystem::is_regular_file(std::filesystem::u8path(line), ec)) {
            out.frames.push_back(line);
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    out.ok = !out.frames.empty();
    if (!out.ok && out.error.empty()) out.error = "未抽取到任何帧";
    return out;
}

}  // namespace qlume
