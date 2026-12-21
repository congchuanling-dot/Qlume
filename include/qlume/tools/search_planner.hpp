#pragma once

#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "qlume/config.hpp"
#include "qlume/tools/web_search_tool.hpp"

namespace qlume {

struct PlannerQuery {
    std::string q;
    std::string purpose;   // main / opinion / news / global / technical
    std::string lang;      // zh / en
};

// 语义搜索规划结果（由快速大模型产出，取代关键词路由与规则拆词）
struct SearchPlan {
    bool need_search = true;
    double confidence = 0.7;
    std::string intent = "general";   // news/evaluation/fact/technical/general/chat
    std::string subject;
    std::string language = "zh";
    bool freshness_required = false;
    bool deep = false;
    std::vector<PlannerQuery> queries;
    std::vector<std::string> keywords;
};

// 解析模型输出的规划 JSON（容错 markdown 代码块）
bool parse_search_plan_json(const std::string& content, int max_queries, SearchPlan& out);

// 把模型计划转换为多源检索输入（查询/排序词/意图/新闻与深度标记）
PlannedSearchInput make_planned_search_input(const SearchPlan& plan,
                                             const std::string& original_query);

// 调用 OpenAI 兼容快速模型做搜索意图识别 + 子查询改写，带 TTL 缓存
class SearchPlanner {
public:
    SearchPlanner(QueryPlannerConfig config, std::string api_key);

    bool available() const;

    std::optional<SearchPlan> plan(const std::string& user_text,
                                   const std::string& context = {},
                                   std::string* error = nullptr) const;

private:
    struct CacheEntry {
        SearchPlan plan;
        std::chrono::steady_clock::time_point expires;
    };
    QueryPlannerConfig config_;
    std::string api_key_;
    mutable std::mutex cache_mutex_;
    mutable std::map<std::string, CacheEntry> cache_;
};

// 解析重排模型返回的评分 JSON（id 从 1 开始）
bool parse_rerank_scores_json(const std::string& content, std::vector<int>& ids,
                              std::vector<double>& scores);

// 将模型评分与原有 BM25 分数融合后重排（未评分的候选用原排序分兜底）
std::vector<SearchResult> apply_rerank_scores(const std::vector<SearchResult>& candidates,
                                              const std::vector<int>& ids,
                                              const std::vector<double>& scores);

// 语义重排器：对候选结果做相关性打分，失败/超时返回原顺序
class SemanticReranker {
public:
    SemanticReranker(RerankConfig config, std::string api_key);

    bool available() const;

    std::vector<SearchResult> rerank(const std::string& original_query, const SearchPlan& plan,
                                     const std::vector<SearchResult>& candidates,
                                     std::string* error = nullptr) const;

private:
    RerankConfig config_;
    std::string api_key_;
};

// 构建注入上下文的编号证据包：相似摘要去重、限制总长度、保留来源/时间/链接
std::string build_evidence_pack(const std::vector<SearchResult>& results, int max_chars);

}  // namespace qlume
