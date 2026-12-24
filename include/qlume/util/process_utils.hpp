#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace qlume {

struct ProcessResult {
    bool started = false;
    bool timed_out = false;
    bool output_truncated = false;
    int exit_code = -1;
    std::string output;   // 传入二进制输入时只收 stdout，否则合并 stderr
};

// 运行外部只读 CLI（如 git / bili），合并捕获 stdout/stderr，带超时与输出上限。
// executable 可以是可执行文件名（由系统 PATH 查找）或绝对路径；不经过 shell。
ProcessResult run_process(const std::string& executable,
                          const std::vector<std::string>& args,
                          int timeout_ms = 10000,
                          std::size_t max_output_bytes = 256 * 1024,
                          const std::string& input = {});

}  // namespace qlume
