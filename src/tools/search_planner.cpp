#include "qlume/tools/search_planner.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <set>
#include <sstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "qlume/util/http_utils.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/string_utils.hpp"

namespace qlume {

namespace {

std::string clip_utf8(const std::string& text, std::size_t max_bytes) {
    if (max_bytes == 0 || text.size() <= max_bytes) return text;
    const auto parts = split_text_by_limit(text, static_cast<int>(max_bytes));
    return parts.empty() ? std::string{} : parts.front();
}

std::string chat_completions_url(const std::string& base) {
    std::string b = trim_whitespace(base);
    while (!b.empty() && b.back() == '/') b.pop_back();
    if (b.empty()) return {};
    if (b.find("/chat/completions") != std::string::npos) return b;
    return b + "/chat/completions";
}

std::string extract_json_object_range(const std::string& content) {
    const std::size_t first = content.find('{');
    const std::size_t last = content.rfind('}');
    if (first == std::string::npos || last == std::string::npos || last <= first) return {};
    return content.substr(first, last - first + 1);
}

// 轻量 OpenAI 兼容 Chat Completions 调用，返回 choices[0].message.content
std::optional<std::string> chat_json_object(const std::string& api_base,
                                            const std::string& api_key,
                                            const std::string& model, int timeout_ms,
                                            int max_tokens, const std::string& system_prompt,
                                            const std::string& user_prompt,
                                            std::string* error) {
    const std::string url = chat_completions_url(api_base);
    if (url.empty() || model.empty()) {
        if (error != nullptr) *error = "planner 配置不完整";
        return std::nullopt;
    }
    nlohmann::json body;
    body[ai_keys::kModel] = model;
    body[ai_keys::kTemperature] = 0.0;
    body[ai_keys::kMaxTokens] = max_tokens;
    body[ai_keys::kResponseFormat] = {{ai_keys::kType, "json_object"}};
    body[ai_keys::kMessages] = nlohmann::json::array(
        {{{ai_keys::kRole, "system"}, {ai_keys::kContent, system_prompt}},
         {{ai_keys::kRole, "user"}, {ai_keys::kContent, user_prompt}}});
    std::vector<HttpHeader> headers = {{"Content-Type", "application/json; charset=utf-8"}};
    if (!api_key.empty()) headers.push_back({"Authorization", "Bearer " + api_key});
    const auto resp = http_request("POST", url, headers, body.dump(), timeout_ms);
    if (!resp) {
        if (error != nullptr) *error = "模型请求失败或超时";
        return std::nullopt;
    }
    try {
        const auto j = nlohmann::json::parse(*resp);
        const auto choices_it = j.find(ai_keys::kChoices);
        if (choices_it == j.end() || !choices_it->is_array() || choices_it->empty()) {
            if (error != nullptr) *error = "模型响应缺少 choices";
            return std::nullopt;
        }
        const auto& first = choices_it->front();
        if (!first.is_object()) return std::nullopt;
        const auto msg_it = first.find(ai_keys::kMessage);
        if (msg_it == first.end() || !msg_it->is_object()) {
            if (error != nullptr) *error = "模型响应缺少 message";
            return std::nullopt;
        }
        const std::string content = json_field_str(*msg_it, ai_keys::kContent);
        if (content.empty()) {
            if (error != nullptr) *error = "模型响应为空";
            return std::nullopt;
        }
        return content;
    } catch (const nlohmann::json::exception&) {
        if (error != nullptr) *error = "模型响应不是合法 JSON";
        return std::nullopt;
    }
}

SearchIntent intent_from_name(const std::string& name) {
    if (name == "news") return SearchIntent::kNews;
    if (name == "evaluation") return SearchIntent::kEvaluation;
    if (name == "technical") return SearchIntent::kTechnical;
    return SearchIntent::kGeneral;
}

std::vector<std::uint32_t> decode_codepoints(const std::string& text) {
    std::vector<std::uint32_t> out;
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        std::uint32_t cp = 0;
        std::size_t len = 1;
        if (c < 0x80) {
            cp = c;
        } else if ((c >> 5) == 0x6 && i + 1 < text.size()) {
            cp = ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3Fu);
            len = 2;
        } else if ((c >> 4) == 0xE && i + 2 < text.size()) {
            cp = ((c & 0x0Fu) << 12) |
                 ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(text[i + 2]) & 0x3Fu);
            len = 3;
        } else if ((c >> 3) == 0x1E && i + 3 < text.size()) {
            cp = ((c & 0x07u) << 18) |
                 ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<unsigned char>(text[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(text[i + 3]) & 0x3Fu);
            len = 4;
        } else {
            cp = c;
        }
        out.push_back(cp);
        i += len;
    }
    return out;
}

std::unordered_set<std::uint64_t> compact_bigrams(const std::string& text) {
    const auto cps = decode_codepoints(text);
    std::unordered_set<std::uint64_t> out;
    for (std::size_t i = 0; i + 1 < cps.size(); ++i) {
        out.insert((static_cast<std::uint64_t>(cps[i]) << 32) |
                   static_cast<std::uint64_t>(cps[i + 1]));
    }
    return out;
}

// 文本近似重复判断：字符二元组 Jaccard
double bigram_similarity(const std::string& a, const std::string& b) {
    const auto sa = compact_bigrams(a);
    const auto sb = compact_bigrams(b);
    if (sa.empty() || sb.empty()) return 0.0;
    std::size_t inter = 0;
    for (const auto& v : sa) {
        if (sb.find(v) != sb.end()) ++inter;
    }
    const std::size_t uni = sa.size() + sb.size() - inter;
    return uni == 0 ? 0.0 : static_cast<double>(inter) / static_cast<double>(uni);
}

const char* const kPlannerSystemPrompt =
    "你是搜索意图识别与查询规划器。根据用户问题（以及可用时的群聊上下文）判断是否需要联网搜索，"
    "并只输出一个严格 JSON 对象，不要解释、不要 markdown。\n"
    "JSON 格式：\n"
    "{\"need_search\":true,\"confidence\":0.9,"
    "\"intent\":\"news|evaluation|fact|technical|general|chat\","
    "\"subject\":\"核心实体\",\"language\":\"zh|en\","
    "\"freshness_required\":false,\"deep\":false,"
    "\"queries\":[{\"q\":\"完整搜索语句\",\"purpose\":\"main|opinion|news|global|technical\","
    "\"lang\":\"zh|en\"}],\"keywords\":[\"排序关键词\"]}\n"
    "规则：\n"
    "1. 原则上涉及实时信息、新闻、人物评价、事实核查、技术/产品/价格/事件/近期动态等都应 "
    "need_search=true；只有纯闲聊、创作、情绪陪伴或明确无需外部信息时才 false。\n"
    "2. intent：评价/看法用 evaluation；需要近期信息用 news；报错/安装/文档/API 用 technical；"
    "事实知识用 fact；其他用 general，纯闲聊用 chat。\n"
    "3. queries 生成 1-3 条完整搜索语句（不要只给单个词）：评价类同时包含 评价/口碑/知乎 等"
    "观点方向；需要时效时包含一条最新动态方向；涉及国外产品/人物可加一条英文查询"
    "（purpose=global）；避免重复。\n"
    "4. deep 在评价/分析/人物/事件类为 true，快讯/简单事实可 false；"
    "freshness_required 在新闻/实时动态类为 true。\n"
    "5. keywords 只给 1-4 个区分度高的实体/主题词（人名、产品名、技术名词等），"
    "不要放 最新/新闻/消息/评价/口碑/知乎 这类泛词。";

const char* const kRerankSystemPrompt =
    "你是搜索结果相关性重排器。根据用户问题判断每条候选结果的相关性、信息量和权威性，"
    "给每条候选打 0-10 分（10 最相关）。只输出严格 JSON："
    "{\"scores\":[{\"id\":1,\"score\":8.5}]}，必须覆盖每条候选，不要解释。";

}  // namespace

bool parse_search_plan_json(const std::string& content, int max_queries, SearchPlan& out) {
    try {
        const std::string obj = extract_json_object_range(content);
        if (obj.empty()) return false;
        const auto j = nlohmann::json::parse(obj);
        if (!j.is_object()) return false;
        SearchPlan plan;
        auto read_bool = [&j](const char* key, bool def) {
            const auto it = j.find(key);
            return (it != j.end() && it->is_boolean()) ? it->get<bool>() : def;
        };
        plan.need_search = read_bool(planner_keys::kNeedSearch, true);
        const auto conf_it = j.find(planner_keys::kConfidence);
        if (conf_it != j.end() && conf_it->is_number()) {
            plan.confidence = conf_it->get<double>();
        }
        plan.confidence = (std::max)(0.0, (std::min)(1.0, plan.confidence));
        if (const auto it = j.find(planner_keys::kIntent);
            it != j.end() && it->is_string()) {
            plan.intent = to_lower(trim_whitespace(it->get<std::string>()));
        }
        plan.subject = trim_whitespace(json_field_str(j, planner_keys::kSubject));
        plan.language = trim_whitespace(json_field_str(j, planner_keys::kLanguage));
        if (plan.language.empty()) plan.language = "zh";
        plan.freshness_required = read_bool(planner_keys::kFreshnessRequired, false);
        plan.deep = read_bool(search_keys::kDeep, false);

        const int limit = (max_queries > 0) ? (std::min)(max_queries, 4) : 4;
        const auto queries_it = j.find(planner_keys::kQueries);
        if (queries_it != j.end() && queries_it->is_array()) {
            for (const auto& item : *queries_it) {
                PlannerQuery pq;
                if (item.is_string()) {
                    pq.q = item.get<std::string>();
                    pq.purpose = "main";
                } else if (item.is_object()) {
                    pq.q = json_field_str(item, planner_keys::kQ);
                    pq.purpose = trim_whitespace(json_field_str(item, planner_keys::kPurpose));
                    pq.lang = trim_whitespace(json_field_str(item, planner_keys::kLang));
                }
                pq.q = trim_whitespace(pq.q);
                if (pq.q.empty()) continue;
                if (pq.q.size() > 200u) pq.q = clip_utf8(pq.q, 200);
                bool duplicate = false;
                for (const auto& existing : plan.queries) {
                    if (existing.q == pq.q) {
                        duplicate = true;
                        break;
                    }
                }
                if (duplicate) continue;
                if (pq.purpose.empty()) pq.purpose = "main";
                if (pq.lang.empty()) pq.lang = plan.language;
                plan.queries.push_back(std::move(pq));
                if (static_cast<int>(plan.queries.size()) >= limit) break;
            }
        }
        const auto kw_it = j.find(planner_keys::kKeywords);
        if (kw_it != j.end() && kw_it->is_array()) {
            for (const auto& item : *kw_it) {
                if (!item.is_string()) continue;
                const std::string kw = trim_whitespace(item.get<std::string>());
                if (kw.empty() || kw.size() > 60u) continue;
                if (std::find(plan.keywords.begin(), plan.keywords.end(), kw) !=
                    plan.keywords.end()) {
                    continue;
                }
                plan.keywords.push_back(kw);
                if (plan.keywords.size() >= 8u) break;
            }
        }
        out = std::move(plan);
        return true;
    } catch (const nlohmann::json::exception&) {
        return false;
    }
}

PlannedSearchInput make_planned_search_input(const SearchPlan& plan,
                                             const std::string& original_query) {
    PlannedSearchInput input;
    input.original_query = trim_whitespace(original_query);
    if (input.original_query.empty()) input.original_query = plan.subject;
    for (const auto& pq : plan.queries) {
        const std::string q = trim_whitespace(pq.q);
        if (q.empty()) continue;
        if (std::find(input.queries.begin(), input.queries.end(), q) != input.queries.end()) {
            continue;
        }
        if (input.queries.size() >= 4u) break;
        input.queries.push_back(q);
    }
    if (input.queries.empty() && !input.original_query.empty()) {
        input.queries.push_back(input.original_query);
    }
    input.primary_query = input.queries.empty() ? input.original_query : input.queries.front();
    for (const auto& pq : plan.queries) {
        if (pq.purpose == "main" && !trim_whitespace(pq.q).empty()) {
            input.primary_query = trim_whitespace(pq.q);
            break;
        }
    }
    for (const auto& pq : plan.queries) {
        if (pq.purpose == "news" && !trim_whitespace(pq.q).empty()) {
            input.news_query = trim_whitespace(pq.q);
            break;
        }
    }
    if (input.news_query.empty()) {
        input.news_query = plan.subject.empty() ? input.primary_query : plan.subject;
    }
    input.intent = intent_from_name(plan.intent);
    bool explicit_news_query = false;
    for (const auto& pq : plan.queries) {
        if (pq.purpose == "news" && !trim_whitespace(pq.q).empty()) {
            explicit_news_query = true;
            break;
        }
    }
    input.wants_news = plan.freshness_required || plan.intent == "news" ||
                       plan.intent == "evaluation" || explicit_news_query;
    input.deep_hint = plan.deep;

    static const std::vector<std::string> kGenericKeywords = {
        "最新", "新闻", "资讯", "消息", "动态", "报道", "近况", "最近", "近期",
        "评价", "口碑", "看法", "知乎", "百度", "视频", "今天", "今日", "现在",
        "2024", "2025", "2026", "latest", "news", "recent", "update",
    };
    std::string rank = plan.subject;
    int added_keywords = 0;
    for (const auto& kw : plan.keywords) {
        if (kw.empty() || kw == plan.subject) continue;
        const std::string lower_kw = to_lower(kw);
        bool generic = false;
        for (const auto& stop : kGenericKeywords) {
            if (lower_kw == stop) {
                generic = true;
                break;
            }
        }
        if (generic) continue;
        if (!rank.empty()) rank += " ";
        rank += kw;
        if (++added_keywords >= 3) break;
    }
    if (trim_whitespace(rank).empty()) rank = input.original_query;
    input.rank_query = trim_whitespace(rank);
    return input;
}

SearchPlanner::SearchPlanner(QueryPlannerConfig config, std::string api_key)
    : config_(std::move(config)), api_key_(std::move(api_key)) {}

bool SearchPlanner::available() const {
    return config_.enabled && !api_key_.empty() && !trim_whitespace(config_.api_base).empty() &&
           !trim_whitespace(config_.model).empty();
}

std::optional<SearchPlan> SearchPlanner::plan(const std::string& user_text,
                                              const std::string& context,
                                              std::string* error) const {
    if (!available()) {
        if (error != nullptr) *error = "planner 未启用或缺少密钥";
        return std::nullopt;
    }
    const std::string question = trim_whitespace(user_text);
    if (question.empty()) return std::nullopt;
    const std::string cache_key = question + "|" + clip_utf8(context, 300);
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(cache_mutex_);
        const auto it = cache_.find(cache_key);
        if (it != cache_.end()) {
            if (it->second.expires > now) return it->second.plan;
            cache_.erase(it);
        }
    }
    std::string user_prompt;
    if (!trim_whitespace(context).empty()) {
        user_prompt += "群聊上下文（仅用于理解指代与背景）：\n";
        user_prompt += clip_utf8(context, 1500);
        user_prompt += "\n\n当前用户问题：\n";
    }
    user_prompt += question;
    std::string err;
    const auto content = chat_json_object(config_.api_base, api_key_, config_.model,
                                          config_.timeout_ms, config_.max_tokens,
                                          kPlannerSystemPrompt, user_prompt, &err);
    if (!content) {
        if (error != nullptr) *error = err.empty() ? "planner 请求失败" : err;
        return std::nullopt;
    }
    SearchPlan parsed;
    if (!parse_search_plan_json(*content, config_.max_queries, parsed)) {
        if (error != nullptr) *error = "planner 返回非法 JSON";
        return std::nullopt;
    }
    if (config_.cache_ttl_seconds > 0) {
        std::lock_guard<std::mutex> lock(cache_mutex_);
        if (cache_.size() >= 200u) cache_.clear();
        cache_[cache_key] = CacheEntry{
            parsed, now + std::chrono::seconds(config_.cache_ttl_seconds)};
    }
    return parsed;
}

bool parse_rerank_scores_json(const std::string& content, std::vector<int>& ids,
                              std::vector<double>& scores) {
    ids.clear();
    scores.clear();
    try {
        const std::string obj = extract_json_object_range(content);
        if (obj.empty()) return false;
        const auto j = nlohmann::json::parse(obj);
        if (!j.is_object()) return false;
        const auto scores_it = j.find(planner_keys::kScores);
        if (scores_it == j.end() || !scores_it->is_array()) return false;
        for (const auto& item : *scores_it) {
            if (!item.is_object()) continue;
            const auto id_it = item.find(ai_keys::kId);
            const auto score_it = item.find(planner_keys::kScore);
            if (id_it == item.end() || score_it == item.end()) continue;
            int id = 0;
            if (id_it->is_number_integer()) id = id_it->get<int>();
            else if (id_it->is_string()) {
                try {
                    id = std::stoi(id_it->get<std::string>());
                } catch (const std::exception&) {
                    continue;
                }
            }
            if (id <= 0) continue;
            if (!score_it->is_number()) continue;
            const double score = (std::max)(0.0, (std::min)(10.0, score_it->get<double>()));
            ids.push_back(id);
            scores.push_back(score);
        }
        return !ids.empty();
    } catch (const nlohmann::json::exception&) {
        return false;
    }
}

std::vector<SearchResult> apply_rerank_scores(const std::vector<SearchResult>& candidates,
                                              const std::vector<int>& ids,
                                              const std::vector<double>& scores) {
    if (candidates.empty() || ids.size() != scores.size() || ids.empty()) return candidates;
    const std::size_t top_n =
        (std::min)(candidates.size(), (std::max)(ids.size(), candidates.size()));
    double max_old = 0.0;
    for (std::size_t i = 0; i < top_n; ++i) {
        if (candidates[i].score > max_old) max_old = candidates[i].score;
    }
    auto old_norm = [&](std::size_t i) {
        if (max_old > 0.0) return candidates[i].score / max_old;
        return top_n > 0 ? 1.0 - static_cast<double>(i) / static_cast<double>(top_n) : 0.0;
    };
    std::vector<std::pair<double, std::size_t>> scored;
    scored.reserve(top_n);
    for (std::size_t i = 0; i < top_n; ++i) {
        const int id = static_cast<int>(i) + 1;
        double rr = old_norm(i);
        for (std::size_t k = 0; k < ids.size(); ++k) {
            if (ids[k] == id) {
                rr = (std::max)(0.0, (std::min)(1.0, scores[k] / 10.0));
                break;
            }
        }
        const double combined = 0.65 * rr + 0.35 * old_norm(i);
        scored.emplace_back(combined, i);
    }
    std::stable_sort(scored.begin(), scored.end(),
                     [](const std::pair<double, std::size_t>& a,
                        const std::pair<double, std::size_t>& b) { return a.first > b.first; });
    std::vector<SearchResult> out;
    out.reserve(candidates.size());
    for (const auto& item : scored) {
        out.push_back(candidates[item.second]);
    }
    for (std::size_t i = top_n; i < candidates.size(); ++i) out.push_back(candidates[i]);
    return out;
}

SemanticReranker::SemanticReranker(RerankConfig config, std::string api_key)
    : config_(std::move(config)), api_key_(std::move(api_key)) {}

bool SemanticReranker::available() const {
    return config_.enabled && !api_key_.empty() &&
           !trim_whitespace(config_.api_base).empty() &&
           !trim_whitespace(config_.model).empty();
}

std::vector<SearchResult> SemanticReranker::rerank(
    const std::string& original_query, const SearchPlan& plan,
    const std::vector<SearchResult>& candidates, std::string* error) const {
    if (!available() || candidates.empty()) return candidates;
    const std::size_t take =
        static_cast<std::size_t>((std::max)(1, (std::min)(config_.max_candidates,
                                                          static_cast<int>(candidates.size()))));
    std::string prompt = "用户问题：" + original_query + "\n";
    if (!plan.subject.empty()) prompt += "核心实体：" + plan.subject + "\n";
    if (!plan.intent.empty()) prompt += "意图：" + plan.intent + "\n";
    if (!plan.keywords.empty()) {
        prompt += "关键词：";
        for (std::size_t i = 0; i < plan.keywords.size(); ++i) {
            if (i > 0) prompt += "、";
            prompt += plan.keywords[i];
        }
        prompt += "\n";
    }
    prompt += "候选结果：\n";
    for (std::size_t i = 0; i < take; ++i) {
        const auto& r = candidates[i];
        prompt += "[" + std::to_string(i + 1) + "] " + clip_utf8(r.title, 160);
        if (!r.source.empty()) prompt += " | 来源: " + r.source;
        if (!r.published.empty()) prompt += " | 时间: " + clip_utf8(r.published, 40);
        prompt += "\n";
        const std::string body = !r.snippet.empty() ? r.snippet : r.content;
        if (!body.empty()) prompt += "摘要: " + clip_utf8(body, 260) + "\n";
    }
    std::string err;
    const auto content = chat_json_object(
        config_.api_base, api_key_, config_.model, config_.timeout_ms, 220,
        kRerankSystemPrompt, prompt, &err);
    if (!content) {
        if (error != nullptr) *error = err;
        return candidates;
    }
    std::vector<int> ids;
    std::vector<double> scores;
    if (!parse_rerank_scores_json(*content, ids, scores)) {
        if (error != nullptr) *error = "重排返回非法 JSON";
        return candidates;
    }
    return apply_rerank_scores(candidates, ids, scores);
}

std::string build_evidence_pack(const std::vector<SearchResult>& results, int max_chars) {
    if (results.empty()) return {};
    const std::size_t limit = static_cast<std::size_t>(max_chars > 0 ? max_chars : 4500);
    std::string out =
        "【实时联网证据包（已为你检索；回答时请引用对应编号如 [1]，不要编造证据外的信息；"
        "若信息已足够无需再调用 web_search）】\n";
    std::set<std::string> hosts, links;
    std::vector<std::string> kept_snippets;
    int full_texts = 0;
    int id = 0;
    for (const auto& r : results) {
        if (out.size() >= limit) break;
        // 不把同一链接的镜像摘要或重复抓取当成二次验证。
        auto url = trim_whitespace(r.url);
        std::string host;
        if (!url.empty()) {
            if (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0) continue;
            const auto start = url.find("://") + 3;
            host = to_lower(url.substr(start, url.find_first_of("/?#:", start) - start));
            if (host.rfind("www.", 0) == 0) host.erase(0, 4);
            if (host.empty() || url.find_first_of("\r\n\t @") != std::string::npos) continue;
            const auto path = url.find_first_of("/?#", start);
            const auto canonical = host + (path == std::string::npos ? "" :
                url.substr(path, url.find('#', path) - path));
            if (!links.insert(canonical).second) continue;
        }
        std::string snippet = trim_whitespace(r.snippet);
        std::string content = trim_whitespace(r.content);
        const std::string compare_text = !snippet.empty() ? snippet : content;
        if (!compare_text.empty() && compare_text.size() >= 24u) {
            bool duplicate = false;
            for (const auto& prev : kept_snippets) {
                if (prev.find(compare_text) != std::string::npos ||
                    compare_text.find(prev) != std::string::npos ||
                    bigram_similarity(prev, compare_text) > 0.78) {
                    duplicate = true;
                    break;
                }
            }
            if (duplicate && id > 0) continue;
            kept_snippets.push_back(compare_text);
        }
        ++id;
        std::string card = "[" + std::to_string(id) + "] " + trim_whitespace(r.title) + "\n";
        if (!r.source.empty() || !r.published.empty()) {
            card += "来源: ";
            card += r.source.empty() ? "未知" : r.source;
            if (!r.published.empty()) card += " | 时间: " + r.published;
            card += "\n";
        }
        if (!r.url.empty()) card += "URL: " + r.url + "\n";
        if (!snippet.empty()) card += "摘要: " + clip_utf8(snippet, 400) + "\n";
        if (!content.empty()) card += "正文节选: " + clip_utf8(content, 500) + "\n";
        card += "\n";
        if (out.size() + card.size() > limit && id > 1) {
            --id;
            break;
        }
        if (!host.empty() && (!snippet.empty() || !content.empty())) hosts.insert(host);
        if (!content.empty()) ++full_texts;
        out += card;
    }
    if (!id) return {};
    const auto coverage = "【来源检查】有效主机 " + std::to_string(hosts.size()) +
        " 个，带正文节选 " + std::to_string(full_texts) + " 条。" +
        (hosts.size() < 2 ? "不足以交叉验证，明确标注未核实。"
                          : "不同主机可能转载同一消息。逐项比对原文、日期与出处，冲突并列。");
    return coverage + "\n" + out;
}

}  // namespace qlume
