#include "qlume/tools/web_search_tool.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "qlume/tools/fetch_url_tool.hpp"
#include "qlume/util/http_utils.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/string_utils.hpp"
#include "qlume/util/time_utils.hpp"

namespace qlume {

namespace {

constexpr char kBrowserUa[] =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";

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

// 从结果数组提取结构化搜索条目（tavily / brave）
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

// Brave 引擎经代理时可能返回 "/go/v1/..." 或 "http:///go/v1/..." 相对跳转链接，补全为绝对地址
std::string fix_brave_result_url(const std::string& url, const std::string& engine) {
    if (engine.rfind("brave", 0) != 0) return url;
    if (url.rfind("http:///", 0) == 0) return "https://search.brave.com/" + url.substr(8);
    if (url.rfind("https:///", 0) == 0) return "https://search.brave.com/" + url.substr(9);
    if (!url.empty() && url[0] == '/') return "https://search.brave.com" + url;
    return url;
}

// SearXNG JSON 搜索：categories 为空走通用搜索，传 "news" 走新闻分类
std::optional<std::vector<SearchResult>> search_searxng_once(const WebSearchConfig& cfg,
                                                             const std::string& query,
                                                             const std::string& categories) {
    if (cfg.api_base.empty()) return std::nullopt;
    std::string base = cfg.api_base;
    while (!base.empty() && base.back() == '/') base.pop_back();
    std::string url = base + "/search?q=" + url_encode(query) + "&format=json";
    if (!categories.empty()) url += "&categories=" + url_encode(categories);
    const std::vector<HttpHeader> headers = {{"Accept", "application/json"}};
    const auto resp = http_request("GET", url, headers, {}, cfg.timeout_ms);
    if (!resp) return std::nullopt;
    try {
        const auto j = nlohmann::json::parse(*resp);
        const auto it = j.find(search_keys::kResults);
        if (it == j.end() || !it->is_array()) return std::nullopt;
        std::vector<SearchResult> out;
        for (const auto& item : *it) {
            if (!item.is_object()) continue;
            SearchResult r;
            r.title = json_field_str(item, search_keys::kTitle);
            r.url = json_field_str(item, search_keys::kUrl);
            r.snippet = json_field_str(item, search_keys::kContent);
            if (r.snippet.empty()) r.snippet = json_field_str(item, search_keys::kSnippet);
            if (r.snippet.empty()) r.snippet = json_field_str(item, search_keys::kDescription);
            r.published = json_field_str(item, search_keys::kPublishedDate);
            const std::string engine = json_field_str(item, search_keys::kEngine);
            r.url = fix_brave_result_url(r.url, engine);
            r.source = categories == "news" ? "searxng-news" : "searxng";
            if (!engine.empty()) r.source += "/" + engine;
            if (r.title.empty() && r.url.empty() && r.snippet.empty()) continue;
            out.push_back(std::move(r));
            if (out.size() >= 30u) break;
        }
        return out;
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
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
    out = html_unescape(out);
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

const std::vector<HttpHeader>& html_headers() {
    static const std::vector<HttpHeader> kHeaders = {
        {"User-Agent", kBrowserUa},
        {"Accept", "text/html,application/xhtml+xml"},
        {"Accept-Language", "zh-CN,zh;q=0.9,en;q=0.8"},
    };
    return kHeaders;
}

bool has_non_ascii(const std::string& s) {
    for (unsigned char c : s) {
        if (c >= 0x80) return true;
    }
    return false;
}

// 无密钥 Bing HTML 结果解析（英文/无中文问句的内置兜底）
std::optional<std::vector<SearchResult>> search_bing(const WebSearchConfig& cfg,
                                                     const std::string& query, int count) {
    const std::string base =
        (cfg.provider == "bing" && !cfg.api_base.empty()) ? cfg.api_base
                                                         : "https://cn.bing.com/search";
    const std::string url = base + "?q=" + url_encode(query) + "&setlang=zh-Hans";
    const auto resp = http_request("GET", url, html_headers(), {}, cfg.timeout_ms);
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
        r.source = "bing";
        if (!r.title.empty() && !r.url.empty()) out.push_back(std::move(r));
    }
    return out;
}

bool is_internal_so_url(const std::string& url) {
    if (url.empty() || url[0] == '/') return true;
    return url.find("so.com/link") != std::string::npos ||
           url.find("news.so.com/ns") != std::string::npos ||
           url.find("www.so.com/s?") != std::string::npos;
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
        r.source = "360搜索";
        if (!r.title.empty() && !r.url.empty()) out.push_back(std::move(r));
    }
    return out;
}

// 360 资讯搜索结果（按发布时间排序，返回近期新闻标题/来源/时间）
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
        const std::size_t tpos = block.find("g-c-gray time");
        if (tpos != std::string::npos) {
            const std::size_t gt = block.find('>', tpos);
            const std::size_t end = block.find("</span>", gt == std::string::npos ? tpos : gt);
            if (gt != std::string::npos && end != std::string::npos) {
                r.published = strip_html_tags(block.substr(gt + 1, end - gt - 1));
            }
        }
        r.source = "360资讯";
        if (!r.title.empty() && !r.url.empty()) out.push_back(std::move(r));
    }
    return out;
}

// 生成 16 位十六进制 buvid3（B 站搜索接口只需要一个格式合法的随机 Cookie）
std::string make_buvid3() {
    std::uint64_t x = static_cast<std::uint64_t>(steady_now_ms()) ^ 0x9E3779B97F4A7C15ULL;
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(21);
    for (int i = 0; i < 16; ++i) {
        x = x * 6364136223846793005ULL + 1442695040888963407ULL;
        out.push_back(kHex[(x >> 60) & 0xF]);
    }
    out += "infoc";
    return out;
}

// B 站原生视频搜索（直连 api.bilibili.com，带发布时间，补充人物/评价/热点内容）
std::optional<std::vector<SearchResult>> search_bilibili(const WebSearchConfig& cfg,
                                                         const std::string& query, int count) {
    const std::string url =
        "https://api.bilibili.com/x/web-interface/search/type?__refresh__=true&page=1"
        "&page_size=20&single_column=0&keyword=" + url_encode(query) + "&search_type=video";
    const std::vector<HttpHeader> headers = {
        {"User-Agent", kBrowserUa},
        {"Referer", "https://www.bilibili.com/"},
        {"Accept", "application/json, text/javascript, */*; q=0.01"},
        {"Accept-Language", "zh-CN,zh;q=0.9,en;q=0.8"},
        {"Cookie", "buvid3=" + make_buvid3() +
                       "; innersign=0; i-wanna-go-back=-1; b_ut=7; FEED_LIVE_VERSION=V8; "
                       "header_theme_version=undefined; home_feed_column=4"},
    };
    const auto resp = http_request("GET", url, headers, {}, cfg.timeout_ms);
    if (!resp) return std::nullopt;
    try {
        const auto j = nlohmann::json::parse(*resp);
        if (json_field_i64(j, search_keys::kCode) != 0) return std::nullopt;
        const auto data_it = j.find(search_keys::kData);
        if (data_it == j.end() || !data_it->is_object()) return std::nullopt;
        const auto result_it = data_it->find(search_keys::kResult);
        if (result_it == data_it->end() || !result_it->is_array()) return std::nullopt;
        std::vector<SearchResult> out;
        for (const auto& item : *result_it) {
            if (!item.is_object()) continue;
            SearchResult r;
            r.title = strip_html_tags(json_field_str(item, search_keys::kTitle));
            r.url = json_field_str(item, search_keys::kArcurl);
            r.snippet = json_field_str(item, search_keys::kDescription);
            const std::int64_t pubdate = json_field_i64(item, search_keys::kPubdate);
            if (pubdate > 0) r.published = format_local_time(pubdate);
            const std::string author = json_field_str(item, search_keys::kAuthor);
            if (!author.empty()) {
                r.snippet = (r.snippet.empty() ? "" : r.snippet + " - ") + "作者: " + author;
            }
            r.source = "bilibili";
            if (r.title.empty() || r.url.empty()) continue;
            out.push_back(std::move(r));
            if (static_cast<int>(out.size()) >= count) break;
        }
        return out;
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

// ---- 问句理解与查询拆解 ----

const char* const kEvalWords[] = {
    "如何评价", "怎么评价", "怎样评价", "评价一下", "如何看待", "怎么看待",
    "是什么样的人", "是什么人", "你们觉得", "你觉得", "怎么样", "口碑",
    "风评", "黑历史", "黑料", "八卦", "为人",
};

const char* const kRecencyWords[] = {
    "最新", "新闻", "资讯", "近况", "最近", "近期", "是不是", "有没有",
    "了吗", "怎么了", "什么情况", "动态", "消息", "报道", "发生", "进展",
    "latest", "news", "recent", "breaking", "update", "today",
};

std::size_t find_token_ci(const std::string& text, const std::string& token,
                          std::size_t start = 0) {
    if (token.empty() || start >= text.size()) return std::string::npos;
    const std::string lower_token = to_lower(token);
    for (std::size_t pos = start; pos + token.size() <= text.size(); ++pos) {
        bool match = true;
        for (std::size_t k = 0; k < token.size(); ++k) {
            unsigned char a = static_cast<unsigned char>(text[pos + k]);
            if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a - 'A' + 'a');
            const unsigned char b = static_cast<unsigned char>(lower_token[k]);
            if (a != b) {
                match = false;
                break;
            }
        }
        if (match) return pos;
    }
    return std::string::npos;
}

bool contains_any_ci(const std::string& text, const char* const* words, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
        if (find_token_ci(text, words[i]) != std::string::npos) return true;
    }
    return false;
}

void erase_token(std::string& text, const std::string& token) {
    if (token.empty()) return;
    std::size_t pos = 0;
    while ((pos = find_token_ci(text, token, pos)) != std::string::npos) {
        text.erase(pos, token.size());
    }
}

std::string collapse_spaces(const std::string& text) {
    std::string out;
    bool prev_space = false;
    for (char c : text) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!out.empty() && !prev_space) out.push_back(' ');
            prev_space = true;
        } else {
            out.push_back(c);
            prev_space = false;
        }
    }
    return trim_whitespace(out);
}

bool is_eval_query(const std::string& query) {
    return contains_any_ci(query, kEvalWords, sizeof(kEvalWords) / sizeof(kEvalWords[0]));
}

bool is_recency_query(const std::string& query) {
    return contains_any_ci(query, kRecencyWords,
                           sizeof(kRecencyWords) / sizeof(kRecencyWords[0]));
}

// 通用分词：ASCII 词小写保留（长度>=2 或数字），中文按二元切片；结果去重
std::vector<std::string> tokenize_text(const std::string& text) {
    std::string s = text;
    static const char* kPuncts[] = {
        "，", "。", "？", "！", "、", "：", "；", "（", "）", "“", "”", "《", "》",
        "【", "】", "—", "…",
    };
    for (const char* p : kPuncts) erase_token(s, p);
    std::vector<std::string> tokens;
    auto push_unique = [&tokens](const std::string& tok) {
        if (tok.empty()) return;
        if (std::find(tokens.begin(), tokens.end(), tok) == tokens.end()) tokens.push_back(tok);
    };
    std::string ascii_word;
    std::string cjk_chunk;
    auto flush_ascii = [&]() {
        if (ascii_word.empty()) return;
        if (ascii_word.size() >= 2u ||
            std::isdigit(static_cast<unsigned char>(ascii_word[0]))) {
            push_unique(to_lower(ascii_word));
        }
        ascii_word.clear();
    };
    auto flush_cjk = [&]() {
        if (cjk_chunk.empty()) return;
        std::vector<std::size_t> bounds;
        for (std::size_t i = 0; i < cjk_chunk.size();) {
            bounds.push_back(i);
            const unsigned char c = static_cast<unsigned char>(cjk_chunk[i]);
            if (c < 0x80) i += 1;
            else if ((c >> 5) == 0x6) i += 2;
            else if ((c >> 4) == 0xE) i += 3;
            else if ((c >> 3) == 0x1E) i += 4;
            else i += 1;
        }
        bounds.push_back(cjk_chunk.size());
        const std::size_t count = bounds.size() - 1;
        if (count == 1) {
            push_unique(cjk_chunk.substr(bounds[0], bounds[1] - bounds[0]));
        } else {
            for (std::size_t i = 0; i + 1 < count; ++i) {
                push_unique(cjk_chunk.substr(bounds[i], bounds[i + 2] - bounds[i]));
            }
        }
        cjk_chunk.clear();
    };
    for (unsigned char c : s) {
        if (c < 0x80) {
            if (std::isalnum(c)) {
                flush_cjk();
                ascii_word.push_back(static_cast<char>(c));
            } else {
                flush_ascii();
                flush_cjk();
            }
        } else {
            flush_ascii();
            cjk_chunk.push_back(static_cast<char>(c));
        }
    }
    flush_ascii();
    flush_cjk();
    return tokens;
}

bool is_technical_query(const std::string& query) {
    static const char* kZh[] = {
        "报错", "错误", "异常", "教程", "怎么用", "怎么安装", "安装", "配置",
        "文档", "函数", "代码", "编译", "部署", "调试", "接口", "版本",
    };
    for (const char* w : kZh) {
        if (find_token_ci(query, w) != std::string::npos) return true;
    }
    static const char* kEn[] = {
        "error", "exception", "install", "documentation", "docs", "github", "sdk",
        "compile", "build", "debug", "traceback", "api", "cmake", "docker",
        "python", "cuda", "release", "notes",
    };
    const auto tokens = tokenize_text(query);
    for (const auto& t : tokens) {
        for (const char* w : kEn) {
            if (t == w) return true;
        }
    }
    return false;
}

std::string strip_query_prefixes(std::string s) {
    static const char* kPrefixes[] = {
        "帮我查一下", "帮忙查一下", "帮我看看", "帮我查", "帮忙查", "查一下",
        "查查", "搜一下", "搜搜", "搜索一下", "搜索", "查找", "请问", "麻烦",
        "你好", "帮我", "我想知道",
    };
    bool changed = true;
    while (changed) {
        changed = false;
        s = trim_whitespace(s);
        for (const char* p : kPrefixes) {
            const std::string prefix(p);
            if (s.rfind(prefix, 0) == 0) {
                s = s.substr(prefix.size());
                changed = true;
                break;
            }
        }
    }
    static const char* kTrail[] = {"？", "?", "！", "!", "。", "，", ",", "呢", "啊", "吧"};
    changed = true;
    while (changed) {
        changed = false;
        s = trim_whitespace(s);
        for (const char* t : kTrail) {
            const std::string tail(t);
            if (s.size() > tail.size() && ends_with(s, tail)) {
                s.resize(s.size() - tail.size());
                changed = true;
                break;
            }
        }
    }
    return s;
}

// 去掉评价/时效类修饰词，提取实体（如“如何评价周杰伦”→“周杰伦”）
std::string extract_subject(const std::string& cleaned) {
    std::string entity = cleaned;
    for (const char* w : kEvalWords) erase_token(entity, w);
    for (const char* w : kRecencyWords) erase_token(entity, w);
    entity = collapse_spaces(entity);
    const std::string suffix_de = "的";
    while (entity.size() > suffix_de.size() && ends_with(entity, suffix_de)) {
        entity.resize(entity.size() - suffix_de.size());
        entity = collapse_spaces(entity);
    }
    return entity;
}

// ---- 发布时间与打分 ----

std::int64_t days_from_civil(int y, unsigned m, unsigned d) {
    if (m <= 2) y -= 1;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned mp = (m > 2) ? (m - 3) : (m + 9);
    const unsigned doy = (153 * mp + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

bool parse_ymd(const std::string& text, int& year, unsigned& month, unsigned& day) {
    std::vector<long> nums;
    long cur = 0;
    bool in_num = false;
    for (char c : text) {
        if (std::isdigit(static_cast<unsigned char>(c))) {
            cur = cur * 10 + (c - '0');
            in_num = true;
            if (cur > 100000000L) cur = 0;
        } else if (in_num) {
            nums.push_back(cur);
            cur = 0;
            in_num = false;
            if (nums.size() >= 3) break;
        }
    }
    if (in_num && nums.size() < 3) nums.push_back(cur);
    if (nums.size() < 3) return false;
    if (nums[0] < 1970 || nums[0] > 2100) return false;
    if (nums[1] < 1 || nums[1] > 12) return false;
    if (nums[2] < 1 || nums[2] > 31) return false;
    year = static_cast<int>(nums[0]);
    month = static_cast<unsigned>(nums[1]);
    day = static_cast<unsigned>(nums[2]);
    return true;
}

// 解析 published 中的日期（ISO / 2026年12月20日），无法解析返回 -1 交给关键词兜底
int published_recency_score(const std::string& published) {
    if (published.empty()) return -1;
    int y = 0;
    unsigned m = 0;
    unsigned d = 0;
    if (!parse_ymd(published, y, m, d)) return -1;
    const std::string now_s = format_local_time(now_epoch_seconds());
    int ny = 0;
    unsigned nm = 0;
    unsigned nd = 0;
    if (!parse_ymd(now_s, ny, nm, nd)) return -1;
    const std::int64_t diff = days_from_civil(ny, nm, nd) - days_from_civil(y, m, d);
    if (diff <= 0) return 100;
    if (diff == 1) return 95;
    if (diff <= 2) return 92;
    if (diff <= 7) return 88;
    if (diff <= 30) return 80;
    if (diff <= 90) return 70;
    if (diff <= 365) return 55;
    return 35;
}

// 根据摘要里的时间信息估算新鲜度，越新分数越高（0~100）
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

int freshness_score(const SearchResult& r) {
    const int dated = published_recency_score(r.published);
    if (dated >= 0) return dated;
    return recency_score(r.published + " " + r.snippet);
}

int source_weight(const std::string& source) {
    if (source.rfind("searxng-news", 0) == 0) return 15;
    if (source.rfind("360资讯", 0) == 0) return 14;
    if (source.rfind("searxng", 0) == 0) return 10;
    if (source.rfind("360", 0) == 0) return 9;
    if (source.rfind("bilibili", 0) == 0) return 9;
    if (source.rfind("热榜/", 0) == 0) return 8;
    if (source.rfind("bing", 0) == 0) return 8;
    return 7;
}

double source_trust_score(const std::string& source) {
    if (source.rfind("searxng-news", 0) == 0) return 0.95;
    if (source.rfind("360资讯", 0) == 0) return 0.90;
    if (source.rfind("searxng/brave", 0) == 0) return 0.85;
    if (source.rfind("searxng/wikipedia", 0) == 0) return 0.85;
    if (source.rfind("searxng/bing", 0) == 0) return 0.80;
    if (source.rfind("searxng/bilibili", 0) == 0) return 0.65;
    if (source.rfind("searxng", 0) == 0) return 0.75;
    if (source.rfind("360搜索", 0) == 0) return 0.80;
    if (source.rfind("bilibili", 0) == 0) return 0.65;
    if (source.rfind("热榜/", 0) == 0) return 0.60;
    if (source == "tavily" || source == "brave") return 0.85;
    if (source.rfind("bing", 0) == 0) return 0.75;
    return 0.60;
}

int authority_bonus(const std::string& url) {
    const std::string lower = to_lower(url);
    struct Rule {
        const char* needle;
        int bonus;
    };
    static const Rule kRules[] = {
        {"zhihu.com", 8},       {"baike.baidu.com", 7}, {"wikipedia.org", 7},
        {"weibo.com", 6},       {"douban.com", 6},      {"bilibili.com", 5},
        {"news.cn", 6},         {"xinhuanet.com", 6},   {"people.com.cn", 6},
        {"cctv.com", 6},        {"thepaper.cn", 6},     {"caixin.com", 6},
        {"36kr.com", 4},        {"ithome.com", 4},      {"jiqizhixin.com", 4},
        {"sspai.com", 4},       {"sina.com.cn", 3},     {"163.com", 3},
        {"qq.com", 3},          {"ifeng.com", 3},       {"sohu.com", 3},
        {"toutiao.com", 3},     {"openai.com", 5},
    };
    int bonus = 0;
    for (const auto& rule : kRules) {
        if (lower.find(rule.needle) != std::string::npos && rule.bonus > bonus) {
            bonus = rule.bonus;
        }
    }
    return bonus;
}

double intent_bonus_score(const SearchResult& r, SearchIntent intent) {
    if (intent == SearchIntent::kGeneral) return 0.0;
    const std::string lower_url = to_lower(r.url);
    if (intent == SearchIntent::kNews) {
        double bonus = 0.0;
        if (r.source.find("news") != std::string::npos ||
            r.source.find("资讯") != std::string::npos) {
            bonus += 0.7;
        }
        if (!r.published.empty() || recency_score(r.published + " " + r.snippet) > 0) {
            bonus += 0.3;
        }
        return (std::min)(bonus, 1.0);
    }
    if (intent == SearchIntent::kEvaluation) {
        static const char* kDomains[] = {
            "zhihu.com", "toutiao.com", "bilibili.com", "weibo.com", "douban.com",
            "baike.baidu.com",
        };
        for (const char* d : kDomains) {
            if (lower_url.find(d) != std::string::npos) return 1.0;
        }
        static const char* kMedia[] = {
            "news.cn", "xinhuanet.com", "people.com.cn", "thepaper.cn",
            "163.com", "sina.com.cn", "ifeng.com", "qq.com",
        };
        for (const char* d : kMedia) {
            if (lower_url.find(d) != std::string::npos) return 0.6;
        }
        if (r.source.rfind("热榜/", 0) == 0) return 0.8;
        return 0.0;
    }
    if (intent == SearchIntent::kTechnical) {
        static const char* kTech[] = {
            "github.com", "stackoverflow.com", "wikipedia.org", "python.org",
            "cmake.org", "docs.", "developer.", "openai.com", "microsoft.com",
            "readthedocs.io",
        };
        for (const char* d : kTech) {
            if (lower_url.find(d) != std::string::npos) return 1.0;
        }
        return 0.0;
    }
    return 0.0;
}

std::string url_domain_key(const std::string& url) {
    const std::string lower = to_lower(trim_whitespace(url));
    std::size_t start = lower.find("://");
    start = (start == std::string::npos) ? 0 : start + 3;
    const std::size_t end = lower.find_first_of("/?#", start);
    std::string host = lower.substr(start, end == std::string::npos ? std::string::npos
                                                                      : end - start);
    if (host.rfind("www.", 0) == 0) host = host.substr(4);
    return host;
}

bool hot_entry_matches_impl(const std::string& text, const std::string& subject) {
    if (text.empty() || subject.empty()) return false;
    const std::string lower_text = to_lower(text);
    const std::string lower_subject = to_lower(trim_whitespace(subject));
    if (lower_subject.empty()) return false;
    if (lower_text.find(lower_subject) != std::string::npos) return true;
    const auto tokens = tokenize_text(lower_subject);
    if (tokens.empty()) return false;
    int hits = 0;
    for (const auto& t : tokens) {
        if (lower_text.find(t) != std::string::npos) ++hits;
    }
    return hits > 0 && hits * 2 >= static_cast<int>(tokens.size());
}

// 知乎热榜（直连 api.zhihu.com）：按查询主体过滤热点条目
std::optional<std::vector<SearchResult>> search_zhihu_hot(const WebSearchConfig& cfg,
                                                          const std::string& subject,
                                                          int limit) {
    const std::vector<HttpHeader> headers = {
        {"User-Agent", kBrowserUa},
        {"Accept", "application/json"},
        {"Accept-Language", "zh-CN,zh;q=0.9,en;q=0.8"},
    };
    const auto resp = http_request(
        "GET", "https://api.zhihu.com/topstory/hot-lists/total?limit=50", headers, {},
        cfg.timeout_ms);
    if (!resp) return std::nullopt;
    try {
        const auto j = nlohmann::json::parse(*resp);
        const auto data_it = j.find(search_keys::kData);
        if (data_it == j.end() || !data_it->is_array()) return std::nullopt;
        std::vector<SearchResult> out;
        for (const auto& item : *data_it) {
            if (!item.is_object()) continue;
            const auto target_it = item.find(search_keys::kTarget);
            if (target_it == item.end() || !target_it->is_object()) continue;
            const std::string title = json_field_str(*target_it, search_keys::kTitle);
            const std::string excerpt = json_field_str(*target_it, search_keys::kExcerpt);
            if (!hot_entry_matches_impl(title + " " + excerpt, subject)) continue;
            SearchResult r;
            r.title = title;
            r.url = json_field_str(*target_it, search_keys::kUrl);
            if (r.url.empty()) {
                r.url = "https://www.zhihu.com/search?type=content&q=" + url_encode(subject);
            }
            const std::string heat = json_field_str(item, search_keys::kDetailText);
            if (!heat.empty()) r.snippet = "知乎热榜 " + heat;
            if (!excerpt.empty()) {
                r.snippet += (r.snippet.empty() ? "" : " - ") + excerpt;
            }
            r.source = "热榜/知乎";
            r.published = format_local_time(now_epoch_seconds());
            out.push_back(std::move(r));
            if (static_cast<int>(out.size()) >= limit) break;
        }
        return out;
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

// 百度热搜（直连 top.baidu.com）：按查询主体过滤热搜条目
std::optional<std::vector<SearchResult>> search_baidu_hot(const WebSearchConfig& cfg,
                                                          const std::string& subject,
                                                          int limit) {
    const std::vector<HttpHeader> headers = {
        {"User-Agent", kBrowserUa},
        {"Accept", "application/json"},
        {"Accept-Language", "zh-CN,zh;q=0.9,en;q=0.8"},
    };
    const auto resp = http_request(
        "GET", "https://top.baidu.com/api/board?platform=wise&tab=realtime", headers, {},
        cfg.timeout_ms);
    if (!resp) return std::nullopt;
    try {
        const auto j = nlohmann::json::parse(*resp);
        const auto data_it = j.find(search_keys::kData);
        if (data_it == j.end() || !data_it->is_object()) return std::nullopt;
        const auto cards_it = data_it->find(search_keys::kCards);
        if (cards_it == data_it->end() || !cards_it->is_array()) return std::nullopt;
        std::vector<SearchResult> out;
        for (const auto& card : *cards_it) {
            if (!card.is_object()) continue;
            const auto content_it = card.find(search_keys::kContentKey);
            if (content_it == card.end() || !content_it->is_array()) continue;
            for (const auto& group : *content_it) {
                if (!group.is_object()) continue;
                const auto items_it = group.find(search_keys::kContentKey);
                if (items_it == group.end() || !items_it->is_array()) continue;
                for (const auto& item : *items_it) {
                    if (!item.is_object()) continue;
                    const std::string word = json_field_str(item, search_keys::kWord);
                    if (!hot_entry_matches_impl(word, subject)) continue;
                    SearchResult r;
                    r.title = word;
                    r.url = json_field_str(item, search_keys::kUrl);
                    if (r.url.empty()) {
                        r.url = "https://www.baidu.com/s?wd=" + url_encode(subject);
                    }
                    r.snippet = "百度热搜";
                    r.source = "热榜/百度";
                    r.published = format_local_time(now_epoch_seconds());
                    out.push_back(std::move(r));
                    if (static_cast<int>(out.size()) >= limit) return out;
                }
            }
        }
        return out;
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

// ---- 并发多源调度与硬截止 ----

struct SourceTask {
    std::string name;
    bool completed = false;
    bool ok = false;
    std::vector<SearchResult> results;
};

struct ParallelState {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<SourceTask> tasks;
    int pending = 0;
};

template <typename Fn>
void launch_source(const std::shared_ptr<ParallelState>& state, const std::string& name, Fn fn) {
    std::size_t idx = 0;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        idx = state->tasks.size();
        SourceTask task;
        task.name = name;
        state->tasks.push_back(std::move(task));
        ++state->pending;
    }
    std::thread([state, idx, fn = std::move(fn)]() {
        std::vector<SearchResult> local;
        bool ok = false;
        try {
            auto opt = fn();
            if (opt) {
                ok = true;
                local = std::move(*opt);
            }
        } catch (...) {
            ok = false;
            local.clear();
        }
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            SourceTask& task = state->tasks[idx];
            task.completed = true;
            task.ok = ok;
            task.results = std::move(local);
            --state->pending;
        }
        state->cv.notify_all();
    }).detach();
}

struct TaskStatus {
    std::string name;
    bool completed = false;
    bool ok = false;
};

struct SourceSnapshot {
    std::vector<SearchResult> results;
    int pending = 0;
    std::vector<TaskStatus> statuses;
};

SourceSnapshot wait_sources_until(const std::shared_ptr<ParallelState>& state,
                                  std::chrono::steady_clock::time_point deadline) {
    std::unique_lock<std::mutex> lock(state->mutex);
    const auto now = std::chrono::steady_clock::now();
    if (deadline > now) {
        state->cv.wait_until(lock, deadline, [&state] { return state->pending == 0; });
    }
    SourceSnapshot snapshot;
    snapshot.pending = state->pending;
    for (const auto& task : state->tasks) {
        snapshot.statuses.push_back(TaskStatus{task.name, task.completed, task.ok});
        if (task.completed && task.ok) {
            snapshot.results.insert(snapshot.results.end(), task.results.begin(),
                                    task.results.end());
        }
    }
    return snapshot;
}

// ---- 深度正文抓取 ----

class BodyTextCache {
public:
    static BodyTextCache& instance() {
        static BodyTextCache cache;
        return cache;
    }

    std::string get(const std::string& key, std::chrono::steady_clock::time_point now) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = entries_.find(key);
        if (it == entries_.end()) return {};
        if (it->second.expires <= now) {
            entries_.erase(it);
            return {};
        }
        return it->second.text;
    }

    void put(const std::string& key, const std::string& text,
             std::chrono::steady_clock::time_point now) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (entries_.size() >= 128u) entries_.clear();
        entries_[key] = Entry{text, now + std::chrono::seconds(600)};
    }

private:
    struct Entry {
        std::string text;
        std::chrono::steady_clock::time_point expires;
    };
    std::mutex mutex_;
    std::map<std::string, Entry> entries_;
};

std::string extract_fetched_body(const std::string& fetched) {
    if (fetched.rfind("fetch_url 失败", 0) == 0) return {};
    const std::size_t sep = fetched.find("\n\n");
    const std::string body = sep == std::string::npos ? fetched : fetched.substr(sep + 2);
    return trim_whitespace(body);
}

bool is_fetchable_article_url(const std::string& url) {
    const std::string lower = to_lower(url);
    if (lower.rfind("http://", 0) != 0 && lower.rfind("https://", 0) != 0) return false;
    static const char* kSkip[] = {
        "youtube.com", "youtu.be", "bilibili.com/video", "douyin.com",
        "xiaohongshu.com", "weibo.com", "tiktok.com",
        // 强风控/登录墙站点，纯 HTTP 抓不到正文
        "zhihu.com", "mp.weixin.qq.com", "weixin.qq.com",
        // 搜索引擎跳转代理链接不是正文页，抓取会白白等待超时
        "search.brave.com/go/", "/go/v1/", "so.com/link", "bing.com/ck/",
        "google.com/url?",
    };
    for (const char* skip : kSkip) {
        if (lower.find(skip) != std::string::npos) return false;
    }
    return !ends_with(lower, ".pdf");
}

struct DeepFetchState {
    std::mutex mutex;
    std::condition_variable cv;
    int pending = 0;
    std::vector<std::pair<std::size_t, std::string>> contents;
};

// 并发抓取前 N 条结果的正文节选，硬截止超时后直接返回已完成项
void deep_fetch_contents(const WebSearchConfig& cfg, std::vector<SearchResult>& ranked) {
    if (cfg.deep_fetch_pages <= 0 || ranked.empty()) return;
    int pages = (std::min)(cfg.deep_fetch_pages, static_cast<int>(ranked.size()));
    if (pages > 3) pages = 3;

    FetchUrlConfig fcfg;
    fcfg.timeout_ms = cfg.deep_fetch_timeout_ms > 0 ? cfg.deep_fetch_timeout_ms : 800;
    fcfg.max_bytes = 1024 * 1024;
    fcfg.max_chars = cfg.deep_fetch_max_chars > 0 ? cfg.deep_fetch_max_chars : 1000;
    fcfg.max_redirects = 2;

    auto state = std::make_shared<DeepFetchState>();
    int launched = 0;
    for (int i = 0; i < pages; ++i) {
        const std::size_t idx = static_cast<std::size_t>(i);
        if (!is_fetchable_article_url(ranked[idx].url)) continue;
        const std::string key = normalize_result_url(ranked[idx].url);
        const std::string cached =
            BodyTextCache::instance().get(key, std::chrono::steady_clock::now());
        if (!cached.empty()) {
            ranked[idx].content = truncate_text(cached, fcfg.max_chars);
            continue;
        }
        const std::string url = ranked[idx].url;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            ++state->pending;
        }
        ++launched;
        std::thread([state, fcfg, url, idx]() {
            const FetchUrlClient client(fcfg);
            std::string body = extract_fetched_body(client.fetch(url));
            if (body.size() < 80u) body.clear();
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                if (!body.empty()) state->contents.emplace_back(idx, std::move(body));
                --state->pending;
            }
            state->cv.notify_all();
        }).detach();
    }
    if (launched == 0) return;

    std::vector<std::pair<std::size_t, std::string>> results;
    {
        std::unique_lock<std::mutex> lock(state->mutex);
        state->cv.wait_for(lock, std::chrono::milliseconds(fcfg.timeout_ms),
                           [&state] { return state->pending == 0; });
        results = state->contents;
    }
    const auto now = std::chrono::steady_clock::now();
    for (auto& item : results) {
        if (item.first >= ranked.size()) continue;
        const std::string text = truncate_text(item.second, fcfg.max_chars);
        ranked[item.first].content = text;
        const std::string key = normalize_result_url(ranked[item.first].url);
        if (!key.empty()) BodyTextCache::instance().put(key, text, now);
    }
}

// ---- 融合检索主流程 ----

std::vector<SearchResult> run_fusion_planned(const WebSearchConfig& cfg,
                                             const PlannedSearchInput& input, int count,
                                             bool use_searxng, bool use_builtin, bool deep,
                                             SourceCircuitBreaker* breaker) {
    if (input.queries.empty() && input.primary_query.empty()) return {};
    std::vector<std::string> queries = input.queries;
    if (queries.empty()) queries.push_back(input.primary_query);
    const std::string primary =
        input.primary_query.empty() ? queries.front() : input.primary_query;
    const std::string news_query = input.news_query.empty() ? primary : input.news_query;
    const std::string rank_query =
        input.rank_query.empty() ? input.original_query : input.rank_query;
    const int per_source = (std::max)(count, 8);

    WebSearchConfig req_cfg = cfg;
    const int base_deadline = cfg.search_deadline_ms > 0 ? cfg.search_deadline_ms : 1100;
    const int search_deadline = deep ? (std::min)(base_deadline, 1000) : base_deadline;
    const int extend_ms = deep ? 0 : (cfg.search_extend_ms > 0 ? cfg.search_extend_ms : 0);
    const int req_timeout = (std::max)(1000, search_deadline + extend_ms + 150);
    if (req_cfg.timeout_ms <= 0 || req_cfg.timeout_ms > req_timeout) {
        req_cfg.timeout_ms = req_timeout;
    }

    const auto start = std::chrono::steady_clock::now();
    auto state = std::make_shared<ParallelState>();
    const std::int64_t launch_now = steady_now_ms();
    auto launch = [&](const std::string& name, auto fn) {
        if (breaker != nullptr && !breaker->allow(name, launch_now)) return;
        launch_source(state, name, std::move(fn));
    };

    if (use_searxng && !cfg.api_base.empty()) {
        int launched = 0;
        for (const auto& q : queries) {
            if (trim_whitespace(q).empty()) continue;
            launch("searxng", [req_cfg, q]() { return search_searxng_once(req_cfg, q, ""); });
            if (++launched >= 4) break;
        }
        if (input.wants_news && !news_query.empty()) {
            const std::string news_q = news_query;
            launch("searxng_news", [req_cfg, news_q]() {
                return search_searxng_once(req_cfg, news_q, "news");
            });
        }
    }
    if (use_builtin) {
        if (has_non_ascii(primary)) {
            launch("so", [req_cfg, primary, per_source]() {
                return search_so(req_cfg, primary, per_source);
            });
            if (queries.size() > 1u && !trim_whitespace(queries[1]).empty() &&
                queries[1] != primary) {
                const std::string second = queries[1];
                launch("so", [req_cfg, second, per_source]() {
                    return search_so(req_cfg, second, per_source);
                });
            }
            if (input.wants_news && !news_query.empty()) {
                const std::string news_q = news_query;
                launch("so_news", [req_cfg, news_q, per_source]() {
                    return search_so_news(req_cfg, news_q, per_source);
                });
            }
            if (cfg.enable_bilibili) {
                launch("bilibili", [req_cfg, primary, per_source]() {
                    return search_bilibili(req_cfg, primary, per_source);
                });
            }
        } else {
            launch("bing", [req_cfg, primary, per_source]() {
                return search_bing(req_cfg, primary, per_source);
            });
            if (cfg.enable_bilibili && input.intent == SearchIntent::kEvaluation) {
                launch("bilibili", [req_cfg, primary, per_source]() {
                    return search_bilibili(req_cfg, primary, per_source);
                });
            }
        }
    }
    if (cfg.enable_hot_lists &&
        (input.intent == SearchIntent::kEvaluation || input.intent == SearchIntent::kNews) &&
        !news_query.empty()) {
        WebSearchConfig hot_cfg = cfg;
        hot_cfg.timeout_ms = cfg.hot_list_timeout_ms > 0 ? cfg.hot_list_timeout_ms : 500;
        const std::string subject = news_query;
        launch("hot_zhihu", [hot_cfg, subject]() {
            return search_zhihu_hot(hot_cfg, subject, 2);
        });
        launch("hot_baidu", [hot_cfg, subject]() {
            return search_baidu_hot(hot_cfg, subject, 2);
        });
    }

    constexpr int kHardTotalMs = 1900;
    const int want_deep_ms = cfg.deep_fetch_timeout_ms > 0 ? cfg.deep_fetch_timeout_ms : 800;
    const int search_budget_ms = kHardTotalMs;
    auto needs_more_sources = [](const std::vector<SearchResult>& results) {
        if (results.size() < 3u) return true;
        std::string first_domain;
        for (const auto& r : results) {
            const std::string domain = url_domain_key(r.url);
            if (first_domain.empty()) {
                first_domain = domain;
            } else if (domain != first_domain) {
                return false;   // 已有多个域名，覆盖足够
            }
        }
        return true;
    };
    auto has_pending_core = [](const SourceSnapshot& snap) {
        for (const auto& st : snap.statuses) {
            if (st.completed) continue;
            if (st.name == "so" || st.name == "so_news" || st.name == "bing") return true;
        }
        return false;
    };
    auto insufficient = [&](const SourceSnapshot& snap) {
        return needs_more_sources(snap.results) || has_pending_core(snap);
    };
    auto snapshot = wait_sources_until(
        state, start + std::chrono::milliseconds(search_deadline));
    int waited_ms = search_deadline;
    if (snapshot.pending > 0 && insufficient(snapshot)) {
        // 深度模式若首轮覆盖不足直接等到预算结束（期间源全部返回会提前结束），
        // 剩余时间再用于正文抓取；快路径先延长 extend_ms，再按需到预算上限
        const int next_ms =
            deep ? search_budget_ms : (std::min)(search_deadline + extend_ms, search_budget_ms);
        if (next_ms > waited_ms) {
            snapshot = wait_sources_until(state, start + std::chrono::milliseconds(next_ms));
            waited_ms = next_ms;
        }
    }
    if (snapshot.pending > 0 && insufficient(snapshot) && search_budget_ms > waited_ms) {
        // 覆盖不足兜底：冷启动/弱网时在预算内尽量等到核心源返回
        snapshot = wait_sources_until(state,
                                      start + std::chrono::milliseconds(search_budget_ms));
        waited_ms = search_budget_ms;
    }
    if (snapshot.results.empty() && snapshot.pending > 0 && kHardTotalMs > waited_ms) {
        // 零结果时放宽到整体硬上限（深度路径此时会放弃抓正文，保证总耗时不超过上限）
        snapshot = wait_sources_until(state, start + std::chrono::milliseconds(kHardTotalMs));
    }

    if (breaker != nullptr && !snapshot.statuses.empty()) {
        std::map<std::string, bool> any_ok;
        for (const auto& st : snapshot.statuses) {
            if (st.completed && st.ok) {
                any_ok[st.name] = true;
            } else if (any_ok.find(st.name) == any_ok.end()) {
                any_ok[st.name] = false;
            }
        }
        const std::int64_t record_now = steady_now_ms();
        for (const auto& kv : any_ok) {
            breaker->record(kv.first, kv.second, record_now);
        }
    }

    if (snapshot.results.empty()) return {};
    auto ranked = merge_and_rank_results(snapshot.results, rank_query, count, input.intent);
    if (deep && !ranked.empty()) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - start)
                                 .count();
        const int remaining = kHardTotalMs - static_cast<int>(elapsed);
        if (remaining >= 100) {
            WebSearchConfig deep_cfg = cfg;
            deep_cfg.deep_fetch_timeout_ms = (std::min)(want_deep_ms, remaining);
            deep_fetch_contents(deep_cfg, ranked);
        }
    }
    return ranked;
}

std::vector<SearchResult> run_fusion(const WebSearchConfig& cfg, const std::string& query,
                                     int count, bool use_searxng, bool use_builtin, bool deep,
                                     SourceCircuitBreaker* breaker) {
    const QueryPlan plan = build_query_plan(query);
    if (plan.queries.empty()) return {};
    PlannedSearchInput input;
    input.original_query = query;
    input.primary_query = plan.cleaned;
    input.queries = plan.queries;
    input.news_query = plan.news_query;
    input.rank_query = plan.cleaned;
    input.intent = plan.intent;
    input.wants_news = plan.wants_news;
    input.deep_hint = plan.deep_recommended;
    return run_fusion_planned(cfg, input, count, use_searxng, use_builtin, deep, breaker);
}

std::optional<std::vector<SearchResult>> execute_search(const WebSearchConfig& cfg,
                                                        const std::string& api_key,
                                                        const std::string& query, int count,
                                                        bool deep, SourceCircuitBreaker* breaker) {
    const std::string q = trim_whitespace(query);
    if (q.empty()) return std::nullopt;
    const int n = clamp_count(cfg, count);

    if (cfg.provider == "tavily") {
        auto list = search_tavily(cfg, api_key, q, n);
        if (list) {
            for (auto& r : *list) {
                if (r.source.empty()) r.source = "tavily";
            }
        }
        return list;
    }
    if (cfg.provider == "brave") {
        auto list = search_brave(cfg, api_key, q, n);
        if (list) {
            for (auto& r : *list) {
                if (r.source.empty()) r.source = "brave";
            }
        }
        return list;
    }
    if (cfg.provider == "searxng") {
        const auto fused = run_fusion(cfg, q, n, true, false, deep, breaker);
        if (fused.empty()) return std::nullopt;
        return fused;
    }
    if (cfg.provider == "fusion") {
        const auto fused = run_fusion(cfg, q, n, true, true, deep, breaker);
        if (fused.empty()) return std::nullopt;
        return fused;
    }
    if (cfg.provider == "so" || cfg.provider == "bing") {
        if (has_non_ascii(q)) {
            const auto fused = run_fusion(cfg, q, n, false, true, deep, breaker);
            if (fused.empty()) return std::nullopt;
            return fused;
        }
        auto list = (cfg.provider == "so") ? search_so(cfg, q, n) : search_bing(cfg, q, n);
        if (!list) return std::nullopt;
        const QueryPlan plan = build_query_plan(q);
        auto ranked = merge_and_rank_results(*list, plan.cleaned.empty() ? q : plan.cleaned, n,
                                             plan.intent);
        if (deep && !ranked.empty()) deep_fetch_contents(cfg, ranked);
        return ranked;
    }
    return std::nullopt;
}

void append_result_text(std::string& out, std::size_t index, const SearchResult& r) {
    out += "[" + std::to_string(index + 1) + "] " + r.title + "\n";
    if (!r.url.empty()) out += "URL: " + r.url + "\n";
    if (!r.source.empty() || !r.published.empty()) {
        out += "来源: ";
        out += r.source.empty() ? "未知" : r.source;
        if (!r.published.empty()) out += " | 时间: " + r.published;
        out += "\n";
    }
    if (!r.snippet.empty()) out += "摘要: " + truncate_text(r.snippet, 600) + "\n";
    if (!r.content.empty()) out += "正文节选: " + truncate_text(r.content, 1200) + "\n";
    out += "\n";
}

std::string format_results(const std::string& query,
                           const std::vector<SearchResult>& results) {
    if (results.empty()) return "没有搜索到与「" + query + "」相关的结果。";
    std::string out = "搜索「" + query + "」的结果：\n";
    for (std::size_t i = 0; i < results.size(); ++i) {
        append_result_text(out, i, results[i]);
    }
    return out;
}

}  // namespace

QueryPlan build_query_plan(const std::string& query) {
    QueryPlan plan;
    plan.raw = trim_whitespace(query);
    plan.cleaned = strip_query_prefixes(plan.raw);
    if (plan.cleaned.empty()) return plan;
    plan.subject = extract_subject(plan.cleaned);
    const std::string entity = plan.subject.empty() ? plan.cleaned : plan.subject;
    const bool eval = is_eval_query(plan.cleaned);
    const bool news = is_recency_query(plan.cleaned);
    if (eval) {
        plan.intent = SearchIntent::kEvaluation;
    } else if (news) {
        plan.intent = SearchIntent::kNews;
    } else if (is_technical_query(plan.cleaned)) {
        plan.intent = SearchIntent::kTechnical;
    } else {
        plan.intent = SearchIntent::kGeneral;
    }
    plan.wants_news = eval || news;
    plan.wants_evaluation = eval;
    plan.deep_recommended = eval;
    if (!entity.empty()) plan.news_query = entity;

    auto add = [&plan](const std::string& q) {
        if (q.empty()) return;
        if (std::find(plan.queries.begin(), plan.queries.end(), q) != plan.queries.end()) return;
        plan.queries.push_back(q);
    };
    if (eval) {
        add(entity + " 评价");
        add(entity + " 知乎");
    } else if (news) {
        add(plan.cleaned);
        add(entity + " 最新消息");
    } else {
        add(plan.cleaned);
    }
    return plan;
}

std::vector<std::string> build_search_queries(const std::string& query) {
    return build_query_plan(query).queries;
}

std::string normalize_result_url(const std::string& url) {
    std::string s = trim_whitespace(url);
    if (s.empty()) return {};
    const std::size_t hash = s.find('#');
    if (hash != std::string::npos) s.erase(hash);

    const std::size_t scheme_end = s.find("://");
    if (scheme_end != std::string::npos) {
        std::string scheme = to_lower(s.substr(0, scheme_end));
        if (scheme == "http") scheme = "https";
        const std::size_t rest = scheme_end + 3;
        const std::size_t path_pos = s.find_first_of("/?", rest);
        const std::string host =
            to_lower(s.substr(rest, path_pos == std::string::npos ? std::string::npos
                                                                  : path_pos - rest));
        s = scheme + "://" + host + (path_pos == std::string::npos ? "" : s.substr(path_pos));
    } else {
        s = to_lower(s);
    }

    const std::size_t qpos = s.find('?');
    std::string path = qpos == std::string::npos ? s : s.substr(0, qpos);
    const std::string query = qpos == std::string::npos ? "" : s.substr(qpos + 1);
    while (!path.empty() && path.back() == '/') path.pop_back();

    std::string kept;
    if (!query.empty()) {
        std::size_t start = 0;
        while (start <= query.size()) {
            const std::size_t amp = query.find('&', start);
            const std::string part =
                query.substr(start, amp == std::string::npos ? std::string::npos : amp - start);
            if (!part.empty()) {
                const std::string key = to_lower(part.substr(0, part.find('=')));
                const bool drop = key.rfind("utm_", 0) == 0 || key == "spm" || key == "from" ||
                                  key == "fr" || key == "source" || key == "fbclid" ||
                                  key == "gclid" || key == "nsukey" || key == "share_token";
                if (!drop) {
                    if (!kept.empty()) kept += "&";
                    kept += part;
                }
            }
            if (amp == std::string::npos) break;
            start = amp + 1;
        }
    }
    return kept.empty() ? path : path + "?" + kept;
}

double title_jaccard_similarity(const std::string& a, const std::string& b) {
    const auto ta = tokenize_text(a);
    const auto tb = tokenize_text(b);
    if (ta.empty() || tb.empty()) return 0.0;
    std::size_t intersection = 0;
    for (const auto& t : ta) {
        if (std::find(tb.begin(), tb.end(), t) != tb.end()) ++intersection;
    }
    const std::size_t union_size = ta.size() + tb.size() - intersection;
    if (union_size == 0) return 0.0;
    return static_cast<double>(intersection) / static_cast<double>(union_size);
}

bool hot_entry_matches_subject(const std::string& text, const std::string& subject) {
    return hot_entry_matches_impl(text, subject);
}

std::vector<SearchResult> merge_and_rank_results(const std::vector<SearchResult>& all,
                                                 const std::string& query, int limit,
                                                 SearchIntent intent) {
    if (limit <= 0) limit = 1;
    std::vector<SearchResult> merged;
    std::unordered_map<std::string, std::size_t> index;
    for (const auto& r : all) {
        if (r.title.empty() && r.url.empty() && r.snippet.empty()) continue;
        std::string key = normalize_result_url(r.url);
        if (key.empty()) key = to_lower(trim_whitespace(r.title));
        if (key.empty()) continue;
        const auto it = index.find(key);
        if (it == index.end()) {
            index[key] = merged.size();
            merged.push_back(r);
            continue;
        }
        SearchResult& dst = merged[it->second];
        if (dst.title.empty()) dst.title = r.title;
        if (dst.url.empty()) dst.url = r.url;
        if (r.snippet.size() > dst.snippet.size()) dst.snippet = r.snippet;
        if (dst.published.empty()) dst.published = r.published;
        if (r.content.size() > dst.content.size()) dst.content = r.content;
        if (source_weight(r.source) > source_weight(dst.source)) dst.source = r.source;
        if (authority_bonus(r.url) > authority_bonus(dst.url)) dst.url = r.url;
    }

    // 近似重复标题合并（Jaccard > 0.8），标题 token 只计算一次避免 O(n²) 重复分词
    auto tokens_jaccard = [](const std::vector<std::string>& a,
                             const std::vector<std::string>& b) {
        if (a.empty() || b.empty()) return 0.0;
        std::size_t intersection = 0;
        for (const auto& t : a) {
            if (std::find(b.begin(), b.end(), t) != b.end()) ++intersection;
        }
        const std::size_t union_size = a.size() + b.size() - intersection;
        if (union_size == 0) return 0.0;
        return static_cast<double>(intersection) / static_cast<double>(union_size);
    };
    std::vector<std::vector<std::string>> merged_title_tokens;
    merged_title_tokens.reserve(merged.size());
    for (const auto& r : merged) {
        merged_title_tokens.push_back(tokenize_text(truncate_text(r.title, 300)));
    }
    std::vector<SearchResult> deduped;
    std::vector<std::vector<std::string>> deduped_tokens;
    for (std::size_t idx = 0; idx < merged.size(); ++idx) {
        auto& r = merged[idx];
        bool merged_into = false;
        if (!merged_title_tokens[idx].empty()) {
            for (std::size_t j = 0; j < deduped.size(); ++j) {
                if (tokens_jaccard(merged_title_tokens[idx], deduped_tokens[j]) > 0.8) {
                    auto& d = deduped[j];
                    if (r.snippet.size() > d.snippet.size()) d.snippet = r.snippet;
                    if (d.published.empty()) d.published = r.published;
                    if (r.content.size() > d.content.size()) d.content = r.content;
                    if (source_weight(r.source) > source_weight(d.source)) d.source = r.source;
                    if (authority_bonus(r.url) > authority_bonus(d.url)) d.url = r.url;
                    merged_into = true;
                    break;
                }
            }
        }
        if (!merged_into) {
            deduped.push_back(std::move(r));
            deduped_tokens.push_back(std::move(merged_title_tokens[idx]));
        }
    }
    merged = std::move(deduped);

    const auto query_tokens = tokenize_text(query);

    // BM25 语料准备：标题权重 3、摘要 1.5、正文 1
    struct Bm25Doc {
        std::unordered_map<std::string, double> tf;
        double length = 0.0;
    };
    std::vector<Bm25Doc> docs(merged.size());
    double total_length = 0.0;
    for (std::size_t i = 0; i < merged.size(); ++i) {
        const auto title_tokens = tokenize_text(truncate_text(merged[i].title, 300));
        const auto snippet_tokens = tokenize_text(truncate_text(merged[i].snippet, 600));
        const auto content_tokens = tokenize_text(truncate_text(merged[i].content, 600));
        auto add_tokens = [&docs, i](const std::vector<std::string>& tokens, double weight) {
            for (const auto& token : tokens) {
                docs[i].tf[token] += weight;
                docs[i].length += weight;
            }
        };
        add_tokens(title_tokens, 3.0);
        add_tokens(snippet_tokens, 1.5);
        add_tokens(content_tokens, 1.0);
        total_length += docs[i].length;
    }
    const double doc_count = static_cast<double>(merged.size());
    const double avg_dl = doc_count > 0.0 ? total_length / doc_count : 1.0;
    const double safe_avg_dl = avg_dl > 0.0 ? avg_dl : 1.0;
    std::vector<double> bm25(merged.size(), 0.0);
    double max_bm25 = 0.0;
    constexpr double k1 = 1.2;
    constexpr double b = 0.75;
    for (const auto& term : query_tokens) {
        std::size_t df = 0;
        for (const auto& doc : docs) {
            if (doc.tf.find(term) != doc.tf.end()) ++df;
        }
        if (df == 0) continue;
        const double idf =
            std::log((doc_count - static_cast<double>(df) + 0.5) /
                         (static_cast<double>(df) + 0.5) +
                     1.0);
        for (std::size_t i = 0; i < merged.size(); ++i) {
            const auto it = docs[i].tf.find(term);
            if (it == docs[i].tf.end()) continue;
            const double tf = it->second;
            const double denom = tf + k1 * (1.0 - b + b * docs[i].length / safe_avg_dl);
            if (denom > 0.0) bm25[i] += idf * (tf * (k1 + 1.0)) / denom;
        }
    }
    for (double v : bm25) {
        if (v > max_bm25) max_bm25 = v;
    }

    std::vector<std::pair<double, std::size_t>> scored;
    scored.reserve(merged.size());
    for (std::size_t i = 0; i < merged.size(); ++i) {
        const auto& r = merged[i];
        const double bm25_norm = max_bm25 > 0.0 ? bm25[i] / max_bm25 : 0.0;
        int fresh = freshness_score(r);
        if (fresh == 0 && r.source.rfind("searxng-news", 0) == 0) fresh = 85;
        const double fresh_norm = static_cast<double>(fresh) / 100.0;
        const double trust = source_trust_score(r.source);
        const double auth =
            static_cast<double>((std::min)(authority_bonus(r.url), 8)) / 8.0;
        const double intent_b = intent_bonus_score(r, intent);
        const double richness =
            static_cast<double>((std::min)(r.snippet.size() + r.content.size(),
                                           static_cast<std::size_t>(800))) /
            800.0;
        const double score = 0.35 * bm25_norm + 0.20 * fresh_norm + 0.15 * trust +
                             0.10 * auth + 0.10 * intent_b + 0.10 * richness;
        merged[i].score = score;
        scored.emplace_back(score, i);
    }
    std::stable_sort(scored.begin(), scored.end(),
                     [](const std::pair<double, std::size_t>& a,
                        const std::pair<double, std::size_t>& b) { return a.first > b.first; });

    // 同一域名最多取 2 条，避免结果被单一站点占满，保证多来源覆盖
    std::vector<SearchResult> out;
    std::vector<bool> used(scored.size(), false);
    std::unordered_map<std::string, int> domain_counts;
    const std::size_t cap = static_cast<std::size_t>(limit);
    constexpr int kMaxPerDomain = 2;
    for (std::size_t i = 0; i < scored.size() && out.size() < cap; ++i) {
        const auto& r = merged[scored[i].second];
        const std::string domain = url_domain_key(r.url);
        if (!domain.empty() && domain_counts[domain] >= kMaxPerDomain) continue;
        if (!domain.empty()) ++domain_counts[domain];
        out.push_back(r);
        used[i] = true;
    }
    // 候选不足时用剩余结果补齐
    for (std::size_t i = 0; i < scored.size() && out.size() < cap; ++i) {
        if (used[i]) continue;
        out.push_back(merged[scored[i].second]);
    }
    return out;
}

SearchResultCache::SearchResultCache(int ttl_seconds, std::size_t capacity)
    : ttl_seconds_(ttl_seconds > 0 ? ttl_seconds : 300),
      capacity_(capacity > 0 ? capacity : 200) {}

std::optional<std::vector<SearchResult>> SearchResultCache::get(
    const std::string& key, std::chrono::steady_clock::time_point now) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(key);
    if (it == entries_.end()) return std::nullopt;
    if (it->second.expires <= now) {
        entries_.erase(it);
        return std::nullopt;
    }
    return it->second.results;
}

void SearchResultCache::put(const std::string& key,
                            const std::vector<SearchResult>& results,
                            std::chrono::steady_clock::time_point now) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (entries_.size() >= capacity_) entries_.clear();
    entries_[key] = Entry{results, now + std::chrono::seconds(ttl_seconds_)};
}

void SearchResultCache::clear() const {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
}

std::size_t SearchResultCache::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

SourceCircuitBreaker::SourceCircuitBreaker(int failure_threshold, int cooldown_seconds)
    : failure_threshold_(failure_threshold > 0 ? failure_threshold : 3),
      cooldown_ms_(static_cast<std::int64_t>(cooldown_seconds > 0 ? cooldown_seconds : 120) *
                   1000) {}

bool SourceCircuitBreaker::allow(const std::string& source, std::int64_t now_ms) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(source);
    if (it == entries_.end()) return true;
    return now_ms >= it->second.cooldown_until_ms;
}

void SourceCircuitBreaker::record(const std::string& source, bool success,
                                  std::int64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    Entry& entry = entries_[source];
    if (success) {
        entry.failures = 0;
        entry.cooldown_until_ms = 0;
        return;
    }
    ++entry.failures;
    if (entry.failures >= failure_threshold_) {
        entry.cooldown_until_ms = now_ms + cooldown_ms_;
    }
}

void SourceCircuitBreaker::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
}

WebSearchClient::WebSearchClient(WebSearchConfig config, std::string api_key)
    : config_(std::move(config)), api_key_(std::move(api_key)) {
    cache_ = std::make_shared<SearchResultCache>(config_.cache_ttl_seconds, 200);
    breaker_ = std::make_shared<SourceCircuitBreaker>(config_.source_failure_threshold,
                                                      config_.source_cooldown_seconds);
}

bool WebSearchClient::available() const {
    if (!config_.enabled) return false;
    if (config_.provider == "tavily" || config_.provider == "brave") {
        return !api_key_.empty();
    }
    if (config_.provider == "searxng") {
        return !config_.api_base.empty();
    }
    if (config_.provider == "fusion") return true;   // api_base 为空时退化到内置多源
    if (config_.provider == "bing" || config_.provider == "so") return true;
    return false;
}

std::optional<std::vector<SearchResult>> WebSearchClient::search(const std::string& query,
                                                                 int count, bool deep) const {
    if (!available()) return std::nullopt;
    const std::string key = config_.provider + "|" + std::to_string(count) + "|" +
                            (deep ? "deep|" : "fast|") + trim_whitespace(query);
    const auto now = std::chrono::steady_clock::now();
    if (auto cached = cache_->get(key, now)) return cached;
    auto result = execute_search(config_, api_key_, query, count, deep, breaker_.get());
    if (result && !result->empty()) cache_->put(key, *result, now);
    return result;
}

std::optional<std::vector<SearchResult>> WebSearchClient::search_with_plan(
    const PlannedSearchInput& plan, int count, bool deep) const {
    if (!available()) return std::nullopt;
    const auto now = std::chrono::steady_clock::now();
    const int n = (std::max)(1, (std::min)(count, 10));
    if (plan.deep_hint) deep = true;
    std::string key = config_.provider + "|" + std::to_string(n) + "|" +
                      (deep ? "deep|" : "fast|") + plan.original_query + "|" + plan.rank_query;
    for (const auto& q : plan.queries) key += "|" + q;
    if (auto cached = cache_->get(key, now)) return cached;

    std::optional<std::vector<SearchResult>> result;
    const std::string primary =
        plan.primary_query.empty() ? plan.original_query : plan.primary_query;
    if (config_.provider == "fusion") {
        auto ranked =
            run_fusion_planned(config_, plan, n, true, true, deep, breaker_.get());
        if (!ranked.empty()) result = std::move(ranked);
    } else if (config_.provider == "searxng") {
        auto ranked =
            run_fusion_planned(config_, plan, n, true, false, deep, breaker_.get());
        if (!ranked.empty()) result = std::move(ranked);
    } else if (config_.provider == "so" || config_.provider == "bing") {
        if (has_non_ascii(primary)) {
            auto ranked =
                run_fusion_planned(config_, plan, n, false, true, deep, breaker_.get());
            if (!ranked.empty()) result = std::move(ranked);
        } else {
            result = execute_search(config_, api_key_,
                                    plan.original_query.empty() ? primary : plan.original_query,
                                    n, deep, breaker_.get());
        }
    } else {
        result = execute_search(config_, api_key_, plan.original_query, n, deep,
                                breaker_.get());
    }
    if (result && !result->empty()) cache_->put(key, *result, now);
    return result;
}

std::string WebSearchClient::format_results_for_prompt(
    const std::vector<SearchResult>& results) {
    if (results.empty()) return "没有搜索到相关结果。";
    std::string out;
    for (std::size_t i = 0; i < results.size(); ++i) {
        append_result_text(out, i, results[i]);
    }
    return out;
}

void WebSearchClient::register_tools(ToolRegistry& registry) const {
    if (!available()) return;
    ToolSpec spec;
    spec.name = "web_search";
    spec.allow_guest = true;   // 当前内置工具对所有可交互用户开放
    spec.description =
        "联网搜索互联网获取最新信息（多源并发聚合：SearXNG/360网页/360资讯/B站/热榜，"
        "中文问句会自动拆解子查询，涉及近期动态时同时检索新闻，并按 BM25+新鲜度+权威度+意图排序）。"
        "需要实时信息或你不确定的事实时调用；query 用核心关键词即可（可带年份/人名），"
        "max_results 是返回结果数（1-10）；deep=true 时并发抓取前几条结果正文（readability 抽取），"
        "评价/人物/事件分析类问题建议开启，快讯类可不开启。回答时请汇总结果并给出来源链接。";
    spec.parameters = {
        {"type", "object"},
        {"properties",
         {{search_keys::kQuery,
           {{"type", "string"}, {"description", "搜索关键词"}}},
          {search_keys::kMaxResults,
           {{"type", "integer"}, {"minimum", 1}, {"maximum", 10},
            {"description", "返回结果数量"}}},
          {search_keys::kDeep,
           {{"type", "boolean"},
            {"description", "是否抓取前几条结果正文（评价/人物/分析类问题建议 true）"}}}}},
        {"required", nlohmann::json::array({search_keys::kQuery})},
    };

    const WebSearchConfig cfg = config_;
    auto self = std::make_shared<WebSearchClient>(*this);
    registry.register_tool(spec, [cfg, self](const nlohmann::json& args,
                                             const ToolContext&) -> std::string {
        const std::string query = json_field_str(args, search_keys::kQuery);
        if (query.empty()) return "web_search 缺少 query 参数";
        int count = cfg.max_results;
        const auto it = args.find(search_keys::kMaxResults);
        if (it != args.end() && it->is_number_integer()) {
            count = it->get<int>();
        }
        bool deep = false;
        const auto dit = args.find(search_keys::kDeep);
        if (dit != args.end() && dit->is_boolean()) deep = dit->get<bool>();
        // 评价/分析类问题默认抓正文，提升回答的全面性
        if (!deep && cfg.deep_fetch_pages > 0) {
            const QueryPlan plan = build_query_plan(query);
            if (plan.deep_recommended) deep = true;
        }
        const auto results = self->search(query, count, deep);
        if (!results) return "联网搜索失败，请稍后再试或直接根据已有知识回答。";
        return format_results(query, *results);
    });
}

}  // namespace qlume
