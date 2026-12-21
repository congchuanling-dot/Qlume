#pragma once

#include <string>

#include "qlume/core/agent.hpp"
#include "qlume/config.hpp"

namespace qlume {

// 把 HTML 抽成正文纯文本（readability-lite：去脚本/导航/页脚，按文本密度选主内容块）
std::string extract_main_text(const std::string& html);

// 安全网页抓取工具：只允许公网 http/https，带 SSRf 防护、重定向校验、
// 下载大小/超时/输出字符数限制，并把 HTML 转成可读文本。
class FetchUrlClient {
public:
    explicit FetchUrlClient(FetchUrlConfig config);

    // 成功返回格式化后的网页文本（含最终 URL/类型）；失败返回中文错误说明
    std::string fetch(const std::string& url) const;

    void register_tools(ToolRegistry& registry) const;

private:
    FetchUrlConfig config_;
};

}  // namespace qlume
