#pragma once

#include "qlume/tools/web_search_tool.hpp"

namespace qlume::sources {

std::optional<std::vector<SearchResult>> search_tavily(const WebSearchConfig& cfg,
                                                       const std::string& api_key,
                                                       const std::string& query, int count);
std::optional<std::vector<SearchResult>> search_brave(const WebSearchConfig& cfg,
                                                      const std::string& api_key,
                                                      const std::string& query, int count);
std::optional<std::vector<SearchResult>> search_searxng_once(const WebSearchConfig& cfg,
                                                             const std::string& query,
                                                             const std::string& categories);
bool has_non_ascii(const std::string& s);
std::optional<std::vector<SearchResult>> search_bing(const WebSearchConfig& cfg,
                                                     const std::string& query, int count);
std::optional<std::vector<SearchResult>> search_so(const WebSearchConfig& cfg,
                                                   const std::string& query, int count);
std::optional<std::vector<SearchResult>> search_so_news(const WebSearchConfig& cfg,
                                                        const std::string& query, int count);
std::optional<std::vector<SearchResult>> search_bilibili(const WebSearchConfig& cfg,
                                                         const std::string& query, int count);

}  // namespace qlume::sources
