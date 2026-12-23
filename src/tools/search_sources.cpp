#include "qlume/tools/search_sources.hpp"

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

namespace qlume::sources {

constexpr char kBrowserUa[] =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";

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

}  // namespace qlume::sources
