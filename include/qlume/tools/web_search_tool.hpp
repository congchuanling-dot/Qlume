#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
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
    std::string published;   // 发布时间（ISO 字符串或来源给出的时间文本）
    std::string source;      // 来源标识（searxng/360搜索/360资讯/bilibili/热榜 等）
    std::string content;     // 深度抓取到的正文节选（可选）
    double score = 0.0;      // 综合排序得分（调试/验收用）
};

enum class SearchIntent {
    kGeneral,
    kNews,
    kEvaluation,
    kTechnical,
};

// 问句理解结果：意图、实体、子查询与是否启用新闻/深度抓取
struct QueryPlan {
    std::string raw;
    std::string cleaned;
    std::string subject;
    SearchIntent intent = SearchIntent::kGeneral;
    std::vector<std::string> queries;
    std::string news_query;
    bool wants_news = false;
    bool wants_evaluation = false;
    bool deep_recommended = false;
};

// 清洗问句并生成检索计划
QueryPlan build_query_plan(const std::string& query);

// 清洗问句并拆解为 1~3 条检索 query（主查询在前）
std::vector<std::string> build_search_queries(const std::string& query);

// 结构化搜索输入：由语义规划器（或规则兜底）产出，多源编排按此执行
struct PlannedSearchInput {
    std::string original_query;          // 用户原始问题（缓存 key / 日志用）
    std::string primary_query;           // 主查询（原生中文源/B站使用）
    std::vector<std::string> queries;    // 全部搜索查询（SearXNG / 360 使用）
    std::string news_query;              // 新闻/热榜查询主体
    std::string rank_query;              // BM25 排序查询词（关键词/实体）
    SearchIntent intent = SearchIntent::kGeneral;
    bool wants_news = false;
    bool deep_hint = false;
};

// 归一化 URL 用于跨来源去重（去 fragment / 跟踪参数 / 末尾斜杠）
std::string normalize_result_url(const std::string& url);

// 标题 token 集合的 Jaccard 相似度（用于近似重复标题合并）
double title_jaccard_similarity(const std::string& a, const std::string& b);

// 热榜词条是否与查询主体匹配
bool hot_entry_matches_subject(const std::string& text, const std::string& subject);

// 多源结果去重，按 BM25/来源权重/发布时间/权威域名/意图/完整度综合打分排序并截断
std::vector<SearchResult> merge_and_rank_results(const std::vector<SearchResult>& all,
                                                 const std::string& query, int limit,
                                                 SearchIntent intent = SearchIntent::kGeneral);

// 搜索结果 TTL 缓存（线程安全，供工具调用复用，避免同一问句重复打上游）
class SearchResultCache {
public:
    explicit SearchResultCache(int ttl_seconds = 300, std::size_t capacity = 200);

    std::optional<std::vector<SearchResult>> get(
        const std::string& key, std::chrono::steady_clock::time_point now) const;
    void put(const std::string& key, const std::vector<SearchResult>& results,
             std::chrono::steady_clock::time_point now) const;
    void clear() const;
    std::size_t size() const;

private:
    struct Entry {
        std::vector<SearchResult> results;
        std::chrono::steady_clock::time_point expires;
    };
    mutable std::mutex mutex_;
    mutable std::map<std::string, Entry> entries_;
    int ttl_seconds_;
    std::size_t capacity_;
};

// 单源熔断器：连续失败达到阈值后冷却一段时间，冷却结束放行探测，成功即恢复
class SourceCircuitBreaker {
public:
    explicit SourceCircuitBreaker(int failure_threshold = 3, int cooldown_seconds = 120);

    bool allow(const std::string& source, std::int64_t now_ms) const;
    void record(const std::string& source, bool success, std::int64_t now_ms);
    void reset();

private:
    struct Entry {
        int failures = 0;
        std::int64_t cooldown_until_ms = 0;
    };
    mutable std::mutex mutex_;
    std::map<std::string, Entry> entries_;
    int failure_threshold_;
    std::int64_t cooldown_ms_;
};

// 联网搜索客户端（Agent Tool 模式）：不与模型厂商绑定，
// 支持 tavily / brave / searxng / fusion / bing / so。
// fusion：SearXNG + 360网页/资讯 + B站 + 热榜 并发多源融合，带硬截止与缓存/熔断。
class WebSearchClient {
public:
    WebSearchClient(WebSearchConfig config, std::string api_key);

    // 当前配置是否完整可用（provider 受支持且必要的 key/base 已配置）
    bool available() const;

    std::optional<std::vector<SearchResult>> search(const std::string& query, int count,
                                                    bool deep = false) const;

    // 使用语义规划器产出的结构化查询执行检索/排序/正文抓取（结果数量允许超过 max_results 以便重排）
    std::optional<std::vector<SearchResult>> search_with_plan(const PlannedSearchInput& plan,
                                                              int count,
                                                              bool deep = false) const;

    // 把搜索结果格式化成给模型看的文本
    static std::string format_results_for_prompt(const std::vector<SearchResult>& results);

    // 向工具注册表注册 web_search 工具（配置不可用时什么都不做）
    void register_tools(ToolRegistry& registry, const AppConfig* options = nullptr) const;
    std::optional<std::vector<SearchResult>> search_configured(
        const std::string& query, int count, bool deep, const ToolContext* ctx = nullptr) const;
    void configure_planning(const AppConfig& cfg);

private:
    int max_queries_ = 3;
    std::shared_ptr<class SearchPlanner> planner_;
    std::shared_ptr<class SemanticReranker> reranker_;
    int rerank_candidates_ = 10;
    int evidence_limit_ = 4500;
    WebSearchConfig config_;
    std::string api_key_;
    std::shared_ptr<SearchResultCache> cache_;
    std::shared_ptr<SourceCircuitBreaker> breaker_;
};

}  // namespace qlume
