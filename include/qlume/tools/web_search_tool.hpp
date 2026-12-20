#pragma once

#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "qlume/config.hpp"
#include "qlume/core/agent.hpp"

namespace qlume {

struct SearchResult {
    std::string title;
    std::string url;
    std::string snippet;
};

// 联网搜索客户端（Agent Tool 模式）：不与模型厂商绑定，
// 支持 tavily / brave / searxng 三种 provider。
class WebSearchClient {
public:
    WebSearchClient(WebSearchConfig config, std::string api_key);

    // 当前配置是否完整可用（provider 受支持且必要的 key/base 已配置）
    bool available() const;

    std::optional<std::vector<SearchResult>> search(const std::string& query, int count) const;

    // 把搜索结果格式化成给模型看的文本
    static std::string format_results_for_prompt(const std::vector<SearchResult>& results);

    // 向工具注册表注册 web_search 工具（配置不可用时什么都不做）
    void register_tools(ToolRegistry& registry) const;

private:
    struct CacheEntry {
        std::vector<SearchResult> results;
        std::chrono::steady_clock::time_point expires;
    };
    WebSearchConfig config_;
    std::string api_key_;
    mutable std::mutex cache_mutex_;
    mutable std::map<std::string, CacheEntry> cache_;
};

}  // namespace qlume
