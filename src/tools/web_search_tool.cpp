#include "qlume/tools/web_search_tool.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iostream>
#include <unordered_set>
#include <utility>

#include <nlohmann/json.hpp>

#include "qlume/util/http_utils.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/string_utils.hpp"
#include "qlume/util/time_utils.hpp"

namespace qlume {

namespace {

int clamp_count(const WebSearchConfig& cfg, int requested) {
    int max_allowed = (std::max)(1, (std::min)(cfg.max_results > 0 ? cfg.max_results : 5, 10));
    if (requested <= 0) requested = max_allowed;
    return (std::max)(1, (std::min)(requested, max_allowed));
}

std::string truncate_text(const std::string& text, int max_bytes) {
    if (max_bytes <= 0 || static_cast<int>(text.size()) <= max_bytes) return text;
    const auto parts = split_text_by_limit(text, max_bytes);
    return parts.empty() ? std::string{} : parts.front();
}

// 从结果数组提取结构化搜索条目
std::vector<SearchResult> parse_result_items(const nlohmann::json& arr,
                                             const char* snippet_key) {
    std::vector<SearchResult> out;
    if (!arr.is_array()) return out;
    for (const auto& item : arr) {
        if (!item.is_object()) continue;
        SearchResult r;
        r.title = json_field_str(item, search_keys::kTitle);
        r.url = json_field_str(item, search_keys::kUrl);
        r.snippet = json_field_str(item, snippet_key);
        if (r.snippet.empty()) r.snippet = json_field_str(item, search_keys::kContent);
        if (r.snippet.empty()) r.snippet = json_field_str(item, search_keys::kDescription);
        if (r.title.empty() && r.url.empty() && r.snippet.empty()) continue;
        out.push_back(std::move(r));
    }
    return out;
}

std::optional<std::vector<SearchResult>> search_tavily(const WebSearchConfig& cfg,
                                                       const std::string& api_key,
                                                       const std::string& query, int count) {
    const std::string url =
        cfg.api_base.empty() ? "https://api.tavily.com/search" : cfg.api_base;
    nlohmann::json body = {{search_keys::kQuery, query}, {search_keys::kMaxResults, count}};
    const std::vector<HttpHeader> headers = {
        {"Content-Type", "application/json; charset=utf-8"},
        {"Authorization", "Bearer " + api_key},
    };
    const auto resp = http_request("POST", url, headers, body.dump(), cfg.timeout_ms);
    if (!resp) return std::nullopt;
    try {
        const auto j = nlohmann::json::parse(*resp);
        const auto it = j.find(search_keys::kResults);
        if (it == j.end()) return std::nullopt;
        return parse_result_items(*it, search_keys::kContent);
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

std::optional<std::vector<SearchResult>> search_brave(const WebSearchConfig& cfg,
                                                      const std::string& api_key,
                                                      const std::string& query, int count) {
    const std::string base =
        cfg.api_base.empty() ? "https://api.search.brave.com/res/v1/web/search" : cfg.api_base;
    const std::string url = base + "?q=" + url_encode(query) + "&count=" +
                            std::to_string(count);
    const std::vector<HttpHeader> headers = {
        {"Accept", "application/json"},
        {"X-Subscription-Token", api_key},
    };
    const auto resp = http_request("GET", url, headers, {}, cfg.timeout_ms);
    if (!resp) return std::nullopt;
    try {
        const auto j = nlohmann::json::parse(*resp);
        const auto web_it = j.find(search_keys::kWeb);
        if (web_it == j.end() || !web_it->is_object()) return std::nullopt;
        const auto res_it = web_it->find(search_keys::kResults);
        if (res_it == web_it->end()) return std::nullopt;
        return parse_result_items(*res_it, search_keys::kDescription);
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

std::optional<std::vector<SearchResult>> search_searxng(const WebSearchConfig& cfg,
                                                        const std::string& query, int count) {
    if (cfg.api_base.empty()) return std::nullopt;
    std::string base = cfg.api_base;
    while (!base.empty() && base.back() == '/') base.pop_back();
    const std::string url = base + "/search?q=" + url_encode(query) + "&format=json&count=" +
                            std::to_string(count);
    const std::vector<HttpHeader> headers = {{"Accept", "application/json"}};
    const auto resp = http_request("GET", url, headers, {}, cfg.timeout_ms);
    if (!resp) return std::nullopt;
    try {
        const auto j = nlohmann::json::parse(*resp);
        const auto it = j.find(search_keys::kResults);
        if (it == j.end()) return std::nullopt;
        return parse_result_items(*it, search_keys::kContent);
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

void append_utf8(std::string& out, unsigned long cp) {
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return;
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::string html_unescape_basic(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '&') {
            const std::size_t semi = s.find(';', i + 1);
            if (semi != std::string::npos && semi - i <= 12) {
                const std::string ent = s.substr(i + 1, semi - i - 1);
                if (!ent.empty() && ent[0] == '#') {
                    const bool hex = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X');
                    const std::string digits = hex ? ent.substr(2) : ent.substr(1);
                    if (!digits.empty()) {
                        char* end = nullptr;
                        const unsigned long cp =
                            std::strtoul(digits.c_str(), &end, hex ? 16 : 10);
                        if (end != nullptr && *end == '\0') {
                            append_utf8(out, cp);
                            i = semi;
                            continue;
                        }
                    }
                }
                std::string rep;
                if (ent == "amp") rep = "&";
                else if (ent == "lt") rep = "<";
                else if (ent == "gt") rep = ">";
                else if (ent == "quot") rep = "\"";
                else if (ent == "apos") rep = "'";
                else if (ent == "nbsp" || ent == "ensp" || ent == "emsp" ||
                         ent == "thinsp") rep = " ";
                else if (ent == "middot") rep = "·";
                else if (ent == "hellip") rep = "…";
                else if (ent == "mdash") rep = "—";
                else if (ent == "ndash") rep = "–";
                else if (ent == "ldquo") rep = "“";
                else if (ent == "rdquo") rep = "”";
                else if (ent == "lsquo") rep = "‘";
                else if (ent == "rsquo") rep = "’";
                else if (ent == "copy") rep = "©";
                else if (ent == "reg") rep = "®";
                else if (ent == "trade") rep = "™";
                if (!rep.empty()) {
                    out += rep;
                    i = semi;
                    continue;
                }
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

std::string strip_html_tags(const std::string& s) {
    std::string out;
    bool in_tag = false;
    for (char c : s) {
        if (c == '<') {
            in_tag = true;
        } else if (c == '>') {
            in_tag = false;
        } else if (!in_tag) {
            out.push_back(c);
        }
    }
    out = html_unescape_basic(out);
    std::string cleaned;
    bool space = false;
    for (char c : out) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!space && !cleaned.empty()) cleaned.push_back(' ');
            space = true;
        } else {
            cleaned.push_back(c);
            space = false;
        }
    }
    return trim_whitespace(cleaned);
}

std::string extract_attr(const std::string& block, const std::string& attr) {
    const std::string needle = attr + "=\"";
    const std::size_t pos = block.find(needle);
    if (pos == std::string::npos) return {};
    const std::size_t start = pos + needle.size();
    const std::size_t end = block.find('"', start);
    if (end == std::string::npos) return {};
    return block.substr(start, end - start);
}

// 无密钥 Bing HTML 结果解析（作为当前网络环境下可用的兜底 provider）
std::optional<std::vector<SearchResult>> search_bing(const WebSearchConfig& cfg,
                                                     const std::string& query, int count) {
    std::string base = cfg.api_base.empty() ? "https://cn.bing.com/search" : cfg.api_base;
    const std::string url = base + "?q=" + url_encode(query) + "&setlang=zh-Hans";
    const std::vector<HttpHeader> headers = {
        {"User-Agent",
         "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
         "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"},
        {"Accept", "text/html,application/xhtml+xml"},
    };
    const auto resp = http_request("GET", url, headers, {}, cfg.timeout_ms);
    if (!resp) return std::nullopt;
    std::vector<SearchResult> out;
    std::size_t pos = 0;
    const std::string marker = "class=\"b_algo\"";
    while (static_cast<int>(out.size()) < count) {
        const std::size_t li = resp->find(marker, pos);
        if (li == std::string::npos) break;
        const std::size_t next = resp->find(marker, li + 1);
        const std::size_t block_end = next == std::string::npos ? resp->size() : next;
        pos = (next == std::string::npos) ? resp->size() : next;
        const std::size_t h2 = resp->find("<h2", li);
        if (h2 == std::string::npos || h2 >= block_end) continue;
        const std::size_t a = resp->find("<a", h2);
        if (a == std::string::npos || a >= block_end) continue;
        const std::size_t a_end = resp->find("</a>", a);
        if (a_end == std::string::npos || a_end >= block_end) continue;
        const std::string a_block = resp->substr(a, a_end - a);
        std::string href = extract_attr(a_block, "href");
        const std::size_t gt = resp->find('>', a);
        if (gt == std::string::npos || gt >= a_end) continue;
        SearchResult r;
        r.title = strip_html_tags(resp->substr(gt + 1, a_end - gt - 1));
        if (href.rfind("//", 0) == 0) href = "https:" + href;
        r.url = href;
        const std::size_t p = resp->find("<p", a_end);
        if (p != std::string::npos && p < block_end) {
            const std::size_t p_end = resp->find("</p>", p);
            const std::size_t p_gt = resp->find('>', p);
            if (p_gt != std::string::npos && p_end != std::string::npos && p_end < block_end) {
                r.snippet = strip_html_tags(resp->substr(p_gt + 1, p_end - p_gt - 1));
            }
        }
        if (!r.title.empty() && !r.url.empty()) out.push_back(std::move(r));
    }
    return out;
}

// 中文查询在 Bing 上容易退化成品牌官网导航结果，改用 360 搜索兜底获取相关网页
bool has_non_ascii(const std::string& s) {
    for (unsigned char c : s) {
        if (c >= 0x80) return true;
    }
    return false;
}

bool is_internal_so_url(const std::string& url) {
    if (url.empty() || url[0] == '/') return true;
    return url.find("so.com/link") != std::string::npos ||
           url.find("news.so.com/ns") != std::string::npos ||
           url.find("www.so.com/s?") != std::string::npos;
}

const std::vector<HttpHeader>& html_headers() {
    static const std::vector<HttpHeader> kHeaders = {
        {"User-Agent",
         "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
         "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"},
        {"Accept", "text/html,application/xhtml+xml"},
    };
    return kHeaders;
}

std::optional<std::vector<SearchResult>> search_so(const WebSearchConfig& cfg,
                                                   const std::string& query, int count) {
    const std::string base = (cfg.provider == "so" && !cfg.api_base.empty())
                                 ? cfg.api_base
                                 : "https://www.so.com/s";
    const std::string url = base + "?q=" + url_encode(query);
    const auto resp = http_request("GET", url, html_headers(), {}, cfg.timeout_ms);
    if (!resp) return std::nullopt;
    std::vector<SearchResult> out;
    const std::string marker = "<li class=\"res-list\"";
    std::size_t pos = 0;
    while (static_cast<int>(out.size()) < count) {
        const std::size_t li = resp->find(marker, pos);
        if (li == std::string::npos) break;
        const std::size_t next = resp->find(marker, li + 1);
        const std::size_t block_end = next == std::string::npos ? resp->size() : next;
        pos = (next == std::string::npos) ? resp->size() : next;
        const std::size_t h3 = resp->find("<h3", li);
        if (h3 == std::string::npos || h3 >= block_end) continue;
        const std::size_t a = resp->find("<a", h3);
        if (a == std::string::npos || a >= block_end) continue;
        const std::size_t a_tag_end = resp->find('>', a);
        if (a_tag_end == std::string::npos || a_tag_end >= block_end) continue;
        const std::size_t a_close = resp->find("</a>", a_tag_end);
        if (a_close == std::string::npos || a_close >= block_end) continue;
        const std::string a_open = resp->substr(a, a_tag_end - a);
        SearchResult r;
        r.title = strip_html_tags(resp->substr(a_tag_end + 1, a_close - a_tag_end - 1));
        r.url = extract_attr(a_open, "data-mdurl");
        if (r.url.empty()) r.url = extract_attr(a_open, "href");
        if (is_internal_so_url(r.url)) continue;
        const std::size_t p = resp->find("res-desc", a_close);
        if (p != std::string::npos && p < block_end) {
            const std::size_t p_gt = resp->find('>', p);
            const std::size_t p_end = resp->find("</p>", p_gt == std::string::npos ? p : p_gt);
            if (p_gt != std::string::npos && p_end != std::string::npos && p_end < block_end) {
                r.snippet = strip_html_tags(resp->substr(p_gt + 1, p_end - p_gt - 1));
            }
        }
        if (!r.title.empty() && !r.url.empty()) out.push_back(std::move(r));
    }
    return out;
}

// 360 资讯搜索结果（按焦点排序，返回近期新闻标题/来源/时间）
std::optional<std::vector<SearchResult>> search_so_news(const WebSearchConfig& cfg,
                                                        const std::string& query, int count) {
    const std::string url =
        "https://news.so.com/ns?q=" + url_encode(query) + "&src=srp&rank=pdate";
    const auto resp = http_request("GET", url, html_headers(), {}, cfg.timeout_ms);
    if (!resp) return std::nullopt;
    std::vector<SearchResult> out;
    const std::string marker = "class=\"full-txt res-list";
    std::size_t pos = 0;
    while (static_cast<int>(out.size()) < count) {
        const std::size_t li = resp->find(marker, pos);
        if (li == std::string::npos) break;
        const std::size_t next = resp->find(marker, li + 1);
        const std::size_t block_end = next == std::string::npos ? resp->size() : next;
        pos = (next == std::string::npos) ? resp->size() : next;
        const std::string block = resp->substr(li, block_end - li);
        SearchResult r;
        r.url = extract_attr(block, "data-url");
        if (r.url.empty()) r.url = extract_attr(block, "href");
        r.title = strip_html_tags(extract_attr(block, "title"));
        if (r.title.empty()) {
            const std::size_t h3 = block.find("<h3");
            if (h3 != std::string::npos) {
                const std::size_t gt = block.find('>', h3);
                const std::size_t h3_end = block.find("</h3>", h3);
                if (gt != std::string::npos && h3_end != std::string::npos) {
                    r.title = strip_html_tags(block.substr(gt + 1, h3_end - gt - 1));
                }
            }
        }
        const std::size_t p = block.find("class=\"summary");
        if (p != std::string::npos) {
            const std::size_t gt = block.find('>', p);
            const std::size_t p_end = block.find("</p>", gt == std::string::npos ? p : gt);
            if (gt != std::string::npos && p_end != std::string::npos) {
                r.snippet = strip_html_tags(block.substr(gt + 1, p_end - gt - 1));
            }
        }
        std::string source;
        const std::size_t cite = block.find("<cite");
        if (cite != std::string::npos) {
            const std::size_t gt = block.find('>', cite);
            const std::size_t end = block.find("</cite>", gt == std::string::npos ? cite : gt);
            if (gt != std::string::npos && end != std::string::npos) {
                source = strip_html_tags(block.substr(gt + 1, end - gt - 1));
            }
        }
        std::string time;
        const std::size_t tpos = block.find("g-c-gray time");
        if (tpos != std::string::npos) {
            const std::size_t gt = block.find('>', tpos);
            const std::size_t end = block.find("</span>", gt == std::string::npos ? tpos : gt);
            if (gt != std::string::npos && end != std::string::npos) {
                time = strip_html_tags(block.substr(gt + 1, end - gt - 1));
            }
        }
        std::string meta = source;
        if (!time.empty()) meta += (meta.empty() ? "" : " · ") + time;
        if (!meta.empty()) r.snippet = meta + (r.snippet.empty() ? "" : " - " + r.snippet);
        if (!r.title.empty() && !r.url.empty()) out.push_back(std::move(r));
    }
    return out;
}

// 从问句里提取核心关键词，用于新闻搜索兜底（例如“查一下苍井空是不是又出道了”→“苍井空”）
std::string simplify_query_for_news(const std::string& query) {
    std::string s = trim_whitespace(query);
    static const char* kPrefixes[] = {
        "帮我查一下", "帮忙查一下", "帮我看看", "帮我查", "帮忙查", "查一下",
        "查查", "搜一下", "搜搜", "搜索一下", "搜索", "查找", "请问", "麻烦", "你好",
    };
    bool changed = true;
    while (changed) {
        changed = false;
        for (const char* p : kPrefixes) {
            const std::string prefix(p);
            if (s.rfind(prefix, 0) == 0) {
                s = trim_whitespace(s.substr(prefix.size()));
                changed = true;
                break;
            }
        }
    }
    static const char* kCuts[] = {
        "是不是", "有没有", "怎么了", "怎么样", "什么情况", "了吗", "吗", "呢", "啊",
        "最新", "最近", "近期", "近况", "新闻", "消息", "报道", "资讯", "动态",
        "？", "?", "！", "!", "。", "，", ",",
    };
    std::size_t cut = std::string::npos;
    for (const char* c : kCuts) {
        const std::size_t pos = s.find(c);
        if (pos != std::string::npos && pos > 0 && (cut == std::string::npos || pos < cut)) {
            cut = pos;
        }
    }
    if (cut != std::string::npos) s = trim_whitespace(s.substr(0, cut));
    if (s.empty()) return trim_whitespace(query);
    return s;
}

// 根据摘要里的时间信息估算新鲜度，越新分数越高
int recency_score(const std::string& snippet) {
    if (snippet.find("刚刚") != std::string::npos ||
        snippet.find("分钟前") != std::string::npos) {
        return 100;
    }
    if (snippet.find("小时前") != std::string::npos) return 90;
    if (snippet.find("天前") != std::string::npos) return 85;
    if (snippet.find("今天") != std::string::npos ||
        snippet.find("昨天") != std::string::npos) {
        return 80;
    }
    const std::string now = format_local_time(now_epoch_seconds());
    if (now.size() >= 7) {
        const std::string ym = now.substr(0, 7);
        if (snippet.find(ym) != std::string::npos) return 75;
        if (now.size() >= 4) {
            const std::string year = now.substr(0, 4);
            if (snippet.find(year + "年") != std::string::npos) return 60;
        }
    }
    return 0;
}

bool is_recency_query(const std::string& query) {
    static const char* kWords[] = {
        "最新", "新闻", "资讯", "近况", "最近", "近期", "是不是", "有没有", "了吗",
        "怎么了", "什么情况", "动态", "消息", "报道", "发生", "进展",
    };
    for (const char* w : kWords) {
        if (query.find(w) != std::string::npos) return true;
    }
    return false;
}

// 中文查询：涉及近期动态时先查新闻（提炼关键词），命中近期结果就直接返回；
// 否则再查通用网页并与新闻合并去重、按新鲜度排序。避免并发请求被搜索站限流。
std::optional<std::vector<SearchResult>> search_chinese_multi(const WebSearchConfig& cfg,
                                                              const std::string& query,
                                                              int count) {
    std::vector<SearchResult> merged;
    std::unordered_set<std::string> seen;
    auto append = [&](const std::optional<std::vector<SearchResult>>& list) {
        if (!list) return;
        for (const auto& r : *list) {
            const std::string key = !r.url.empty() ? r.url : r.title;
            if (key.empty() || !seen.insert(key).second) continue;
            merged.push_back(r);
        }
    };

    if (is_recency_query(query)) {
        const std::string news_q = simplify_query_for_news(query);
        const auto news = search_so_news(cfg, news_q, count);
        if (news && !news->empty()) {
            bool has_recent = false;
            for (const auto& r : *news) {
                if (recency_score(r.snippet) >= 75) {
                    has_recent = true;
                    break;
                }
            }
            if (has_recent) {
                auto sorted = *news;
                std::stable_sort(sorted.begin(), sorted.end(),
                                 [](const SearchResult& a, const SearchResult& b) {
                                     return recency_score(a.snippet) > recency_score(b.snippet);
                                 });
                if (static_cast<int>(sorted.size()) > count) {
                    sorted.resize(static_cast<std::size_t>(count));
                }
                return sorted;
            }
            append(news);
        }
    }

    append(search_so(cfg, query, count));
    if (merged.empty()) return std::nullopt;
    std::stable_sort(merged.begin(), merged.end(),
                     [](const SearchResult& a, const SearchResult& b) {
                         return recency_score(a.snippet) > recency_score(b.snippet);
                     });
    if (static_cast<int>(merged.size()) > count) merged.resize(static_cast<std::size_t>(count));
    return merged;
}

std::optional<std::vector<SearchResult>> execute_search(const WebSearchConfig& cfg,
                                                        const std::string& api_key,
                                                        const std::string& query, int count) {
    const std::string q = trim_whitespace(query);
    if (q.empty()) return std::nullopt;
    const int n = clamp_count(cfg, count);
    if (cfg.provider == "tavily") return search_tavily(cfg, api_key, q, n);
    if (cfg.provider == "brave") return search_brave(cfg, api_key, q, n);
    if (cfg.provider == "searxng") return search_searxng(cfg, q, n);
    if (cfg.provider == "so") {
        if (has_non_ascii(q)) return search_chinese_multi(cfg, q, n);
        return search_so(cfg, q, n);
    }
    if (cfg.provider == "bing") {
        if (has_non_ascii(q)) return search_chinese_multi(cfg, q, n);
        return search_bing(cfg, q, n);
    }
    return std::nullopt;
}

std::string format_results(const std::string& query,
                           const std::vector<SearchResult>& results) {
    if (results.empty()) return "没有搜索到与「" + query + "」相关的结果。";
    std::string out = "搜索「" + query + "」的结果：\n";
    for (std::size_t i = 0; i < results.size(); ++i) {
        const auto& r = results[i];
        out += "[" + std::to_string(i + 1) + "] " + r.title + "\n";
        if (!r.url.empty()) out += "URL: " + r.url + "\n";
        if (!r.snippet.empty()) out += "摘要: " + truncate_text(r.snippet, 600) + "\n";
        out += "\n";
    }
    return out;
}

}  // namespace

WebSearchClient::WebSearchClient(WebSearchConfig config, std::string api_key)
    : config_(std::move(config)), api_key_(std::move(api_key)) {}

bool WebSearchClient::available() const {
    if (!config_.enabled) return false;
    if (config_.provider == "tavily" || config_.provider == "brave") {
        return !api_key_.empty();
    }
    if (config_.provider == "searxng") {
        return !config_.api_base.empty();
    }
    if (config_.provider == "bing" || config_.provider == "so") return true;   // 无密钥 HTML 兜底
    return false;
}

std::optional<std::vector<SearchResult>> WebSearchClient::search(const std::string& query,
                                                                 int count) const {
    if (!available()) return std::nullopt;
    const std::string key =
        config_.provider + "|" + std::to_string(count) + "|" + trim_whitespace(query);
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(cache_mutex_);
        const auto it = cache_.find(key);
        if (it != cache_.end() && it->second.expires > now) return it->second.results;
    }
    auto result = execute_search(config_, api_key_, query, count);
    if (result && !result->empty()) {
        std::lock_guard<std::mutex> lock(cache_mutex_);
        if (cache_.size() > 200) cache_.clear();
        cache_[key] = CacheEntry{*result, now + std::chrono::seconds(300)};
    }
    return result;
}

std::string WebSearchClient::format_results_for_prompt(
    const std::vector<SearchResult>& results) {
    if (results.empty()) return "没有搜索到相关结果。";
    std::string out;
    for (std::size_t i = 0; i < results.size(); ++i) {
        const auto& r = results[i];
        out += "[" + std::to_string(i + 1) + "] " + r.title + "\n";
        if (!r.url.empty()) out += "URL: " + r.url + "\n";
        if (!r.snippet.empty()) out += "摘要: " + truncate_text(r.snippet, 600) + "\n";
        out += "\n";
    }
    return out;
}

void WebSearchClient::register_tools(ToolRegistry& registry) const {
    if (!available()) return;
    ToolSpec spec;
    spec.name = "web_search";
    spec.allow_guest = true;   // 当前内置工具对所有可交互用户开放
    spec.description =
        "联网搜索互联网获取最新信息（中文查询会自动同时检索近期新闻并按新鲜度排序）。"
        "需要实时信息或你不确定的事实时调用；query 用核心关键词即可（可带年份/人名），"
        "max_results 是返回结果数（1-10）。回答时请汇总结果并给出来源链接。";
    spec.parameters = {
        {"type", "object"},
        {"properties",
         {{search_keys::kQuery,
           {{"type", "string"}, {"description", "搜索关键词"}}},
          {search_keys::kMaxResults,
           {{"type", "integer"}, {"minimum", 1}, {"maximum", 10},
            {"description", "返回结果数量"}}}}},
        {"required", nlohmann::json::array({search_keys::kQuery})},
    };

    const WebSearchConfig cfg = config_;
    const std::string key = api_key_;
    registry.register_tool(spec, [cfg, key](const nlohmann::json& args,
                                            const ToolContext&) -> std::string {
        const std::string query = json_field_str(args, search_keys::kQuery);
        if (query.empty()) return "web_search 缺少 query 参数";
        int count = cfg.max_results;
        const auto it = args.find(search_keys::kMaxResults);
        if (it != args.end() && it->is_number_integer()) {
            count = it->get<int>();
        }
        const auto results = execute_search(cfg, key, query, count);
        if (!results) return "联网搜索失败，请稍后再试或直接根据已有知识回答。";
        return format_results(query, *results);
    });
}

}  // namespace qlume
