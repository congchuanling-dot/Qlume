#include "qlume/tools/fetch_url_tool.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "qlume/util/http_utils.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/string_utils.hpp"

namespace qlume {

namespace {

constexpr int kMaxRedirects = 5;

struct ParsedUrl {
    std::string scheme;
    std::string host;
    int port = 80;
    std::string path = "/";
};

bool starts_with_ci(const std::string& text, const std::string& prefix) {
    if (text.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

bool parse_url_simple(const std::string& url, ParsedUrl& out, std::string& err) {
    std::string rest;
    if (starts_with_ci(url, "http://")) {
        out.scheme = "http";
        out.port = 80;
        rest = url.substr(7);
    } else if (starts_with_ci(url, "https://")) {
        out.scheme = "https";
        out.port = 443;
        rest = url.substr(8);
    } else {
        err = "只支持 http/https URL";
        return false;
    }
    if (rest.empty()) {
        err = "URL 为空";
        return false;
    }
    const std::size_t slash = rest.find_first_of("/?#");
    const std::string authority =
        slash == std::string::npos ? rest : rest.substr(0, slash);
    std::string tail = slash == std::string::npos ? "/" : rest.substr(slash);
    if (authority.empty() || authority.find('@') != std::string::npos) {
        err = "URL 主机非法（不支持 userinfo）";
        return false;
    }

    std::string host;
    std::string port_str;
    if (authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string::npos) {
            err = "IPv6 主机格式非法";
            return false;
        }
        host = authority.substr(1, close - 1);
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != ':') {
                err = "URL 端口格式非法";
                return false;
            }
            port_str = authority.substr(close + 2);
        }
    } else {
        const std::size_t colon = authority.rfind(':');
        if (colon != std::string::npos) {
            host = authority.substr(0, colon);
            port_str = authority.substr(colon + 1);
        } else {
            host = authority;
        }
    }
    if (host.empty()) {
        err = "URL 主机为空";
        return false;
    }
    if (!port_str.empty()) {
        try {
            const int p = std::stoi(port_str);
            if (p <= 0 || p > 65535) {
                err = "URL 端口超出范围";
                return false;
            }
            out.port = p;
        } catch (...) {
            err = "URL 端口非法";
            return false;
        }
    }
    std::string lower_host = to_lower(host);
    if (lower_host == "localhost" || lower_host == "localhost.") {
        err = "禁止访问本机地址";
        return false;
    }
    static const char* kBlocked[] = {
        ".localhost", ".local", ".internal", ".lan", ".home.arpa", ".ts.net",
    };
    for (const char* suffix : kBlocked) {
        if (ends_with(lower_host, suffix)) {
            err = "禁止访问内网/本地域名";
            return false;
        }
    }
    if (tail.empty()) tail = "/";
    if (tail[0] == '#') tail = "/";
    if (tail[0] != '/') tail = "/" + tail;
    out.host = host;
    out.path = tail;
    return true;
}

bool is_public_ipv4(const unsigned char* b) {
    if (b[0] == 0 || b[0] == 10 || b[0] == 127) return false;
    if (b[0] == 100 && b[1] >= 64 && b[1] <= 127) return false;     // CGNAT
    if (b[0] == 169 && b[1] == 254) return false;                   // link-local
    if (b[0] == 172 && b[1] >= 16 && b[1] <= 31) return false;      // private
    if (b[0] == 192 && b[1] == 168) return false;                   // private
    if (b[0] == 192 && b[1] == 0 && (b[2] == 0 || b[2] == 2)) return false;
    if (b[0] == 198 && (b[1] == 18 || b[1] == 19)) return false;
    if (b[0] == 198 && b[1] == 51 && b[2] == 100) return false;
    if (b[0] == 203 && b[1] == 0 && b[2] == 113) return false;
    if (b[0] >= 224) return false;                                  // multicast/reserved
    return true;
}

bool is_public_ipv6(const unsigned char* b) {
    bool all_zero = true;
    for (int i = 0; i < 16; ++i) {
        if (b[i] != 0) {
            all_zero = false;
            break;
        }
    }
    if (all_zero) return false;                                   // ::
    if (b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 0 && b[4] == 0 &&
        b[5] == 0 && b[6] == 0 && b[7] == 0 && b[8] == 0 && b[9] == 0 &&
        b[10] == 0 && b[11] == 0 && b[12] == 0 && b[13] == 0 && b[14] == 0 &&
        b[15] == 1) {
        return false;                                             // ::1
    }
    if ((b[0] & 0xFE) == 0xFC) return false;                      // fc00::/7 ULA
    if (b[0] == 0xFE && (b[1] & 0xC0) == 0x80) return false;      // fe80::/10
    if (b[0] == 0xFF) return false;                               // multicast
    // IPv4-mapped ::ffff:a.b.c.d
    bool mapped = true;
    for (int i = 0; i < 10; ++i) {
        if (b[i] != 0) {
            mapped = false;
            break;
        }
    }
    if (mapped && b[10] == 0xFF && b[11] == 0xFF) {
        return is_public_ipv4(b + 12);
    }
    return true;
}

bool ensure_winsock() {
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, [] {
        WSADATA data;
        ok = (WSAStartup(MAKEWORD(2, 2), &data) == 0);
    });
    return ok;
}

// 解析主机并确认所有地址都是公网地址，防止 SSRF/DNS 指向内网
bool host_is_public(const std::string& host, std::string& err) {
    if (!ensure_winsock()) {
        err = "网络初始化失败";
        return false;
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    const int rc = getaddrinfo(host.c_str(), nullptr, &hints, &result);
    if (rc != 0 || result == nullptr) {
        err = "域名解析失败";
        return false;
    }
    bool has_public = false;
    bool has_private = false;
    for (addrinfo* p = result; p != nullptr; p = p->ai_next) {
        if (p->ai_family == AF_INET) {
            const auto* sin = reinterpret_cast<const sockaddr_in*>(p->ai_addr);
            const auto* b = reinterpret_cast<const unsigned char*>(&sin->sin_addr);
            if (is_public_ipv4(b)) has_public = true;
            else has_private = true;
        } else if (p->ai_family == AF_INET6) {
            const auto* sin6 = reinterpret_cast<const sockaddr_in6*>(p->ai_addr);
            const auto* b = reinterpret_cast<const unsigned char*>(&sin6->sin6_addr);
            if (is_public_ipv6(b)) has_public = true;
            else has_private = true;
        }
    }
    freeaddrinfo(result);
    if (!has_public || has_private) {
        err = "禁止访问内网或保留地址";
        return false;
    }
    return true;
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                                      nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), n,
                        nullptr, nullptr);
    return out;
}

std::string query_header(HINTERNET request, DWORD info_level) {
    DWORD len = 0;
    WinHttpQueryHeaders(request, info_level, WINHTTP_HEADER_NAME_BY_INDEX,
                        WINHTTP_NO_OUTPUT_BUFFER, &len, WINHTTP_NO_HEADER_INDEX);
    if (len == 0) return {};
    std::wstring buf(len / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(request, info_level, WINHTTP_HEADER_NAME_BY_INDEX,
                             buf.data(), &len, WINHTTP_NO_HEADER_INDEX)) {
        return {};
    }
    while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
    return wide_to_utf8(buf);
}

struct RawResponse {
    long status = 0;
    std::string body;
    std::string content_type;
    std::string location;
    bool truncated = false;
};

bool http_get_once(const ParsedUrl& url, int timeout_ms, std::size_t max_bytes,
                   RawResponse& out, std::string& err) {
    const std::wstring host_w = to_wide(url.host);
    const std::wstring path_w = to_wide(url.path);
    const bool is_https = (url.scheme == "https");

    WinHandle session(WinHttpOpen(L"qlume/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        err = "WinHTTP 初始化失败";
        return false;
    }
    WinHttpSetTimeouts(session.get(), timeout_ms, timeout_ms, timeout_ms, timeout_ms);
    if (is_https) {
        const DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_1 |
                                WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(session.get(), WINHTTP_OPTION_SECURE_PROTOCOLS,
                         const_cast<DWORD*>(&protocols), sizeof(protocols));
    }

    WinHandle connect(WinHttpConnect(session.get(), host_w.c_str(),
                                     static_cast<INTERNET_PORT>(url.port), 0));
    if (!connect) {
        err = "连接目标失败";
        return false;
    }
    WinHandle request(WinHttpOpenRequest(connect.get(), L"GET", path_w.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         is_https ? WINHTTP_FLAG_SECURE : 0));
    if (!request) {
        err = "创建 HTTP 请求失败";
        return false;
    }

    DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirect_policy,
                     sizeof(redirect_policy));
    WinHttpAddRequestHeaders(
        request.get(),
        L"User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
        L"(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36\r\n"
        L"Accept: text/html,application/xhtml+xml,application/json,text/plain,*/*\r\n"
        L"Accept-Language: zh-CN,zh;q=0.9,en;q=0.8\r\n",
        static_cast<DWORD>(-1L), WINHTTP_ADDREQ_FLAG_ADD);

    BOOL ok = WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (ok) ok = WinHttpReceiveResponse(request.get(), nullptr);
    if (!ok) {
        err = "请求失败或超时";
        return false;
    }

    DWORD status = 0;
    DWORD status_len = sizeof(status);
    WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_len,
                        WINHTTP_NO_HEADER_INDEX);
    out.status = static_cast<long>(status);
    out.content_type = query_header(request.get(), WINHTTP_QUERY_CONTENT_TYPE);
    if (status >= 300 && status < 400) {
        out.location = query_header(request.get(), WINHTTP_QUERY_LOCATION);
        return true;
    }

    std::string body;
    char buf[8192];
    DWORD bytes_read = 0;
    while (WinHttpReadData(request.get(), buf, sizeof(buf), &bytes_read) && bytes_read > 0) {
        if (body.size() + bytes_read > max_bytes) {
            const std::size_t keep = max_bytes > body.size() ? max_bytes - body.size() : 0;
            body.append(buf, keep);
            out.truncated = true;
            break;
        }
        body.append(buf, bytes_read);
    }
    out.body = std::move(body);
    return true;
}

std::string resolve_redirect(const ParsedUrl& base, const std::string& location) {
    if (location.empty()) return {};
    if (starts_with_ci(location, "http://") || starts_with_ci(location, "https://")) {
        return location;
    }
    const bool default_port = (base.scheme == "http" && base.port == 80) ||
                              (base.scheme == "https" && base.port == 443);
    const std::string origin = base.scheme + "://" + base.host +
                               (default_port ? "" : ":" + std::to_string(base.port));
    if (location.rfind("//", 0) == 0) return base.scheme + ":" + location;
    if (location[0] == '/') return origin + location;
    std::string dir = base.path;
    const std::size_t q = dir.find('?');
    if (q != std::string::npos) dir = dir.substr(0, q);
    const std::size_t slash = dir.rfind('/');
    if (slash != std::string::npos) dir = dir.substr(0, slash + 1);
    else dir = "/";
    return origin + dir + location;
}

bool is_skip_content_tag(const std::string& tag) {
    static const char* kSkip[] = {
        "script", "style", "noscript", "textarea", "template", "svg", "iframe",
        "nav", "header", "footer", "aside", "form",
    };
    for (const char* t : kSkip) {
        if (tag == t) return true;
    }
    return false;
}

bool is_block_tag(const std::string& tag) {
    static const char* kBlocks[] = {
        "p", "div", "li", "h1", "h2", "h3", "h4", "h5", "h6", "tr", "section",
        "article", "main", "blockquote", "pre", "td", "th", "ul", "ol", "table",
        "dl", "dt", "dd", "hr",
    };
    for (const char* b : kBlocks) {
        if (tag == b) return true;
    }
    return false;
}

// 去掉注释和整块非正文标签（脚本/样式/导航/页眉页脚等）
std::string strip_non_content_blocks(const std::string& html) {
    const std::string lower = to_lower(html);
    std::string out;
    out.reserve(html.size());
    std::size_t i = 0;
    while (i < html.size()) {
        if (html[i] == '<') {
            if (lower.compare(i, 4, "<!--") == 0) {
                const std::size_t end = html.find("-->", i + 4);
                i = (end == std::string::npos) ? html.size() : end + 3;
                continue;
            }
            std::size_t k = i + 1;
            bool closing = false;
            if (k < html.size() && html[k] == '/') {
                closing = true;
                ++k;
            }
            std::string tag;
            while (k < html.size() &&
                   (std::isalnum(static_cast<unsigned char>(lower[k])) || lower[k] == '-')) {
                tag.push_back(lower[k]);
                ++k;
            }
            if (!closing && !tag.empty() && is_skip_content_tag(tag)) {
                const std::string close_needle = "</" + tag;
                const std::size_t close = lower.find(close_needle, k);
                if (close == std::string::npos) break;
                const std::size_t gt = lower.find('>', close);
                i = (gt == std::string::npos) ? html.size() : gt + 1;
                continue;
            }
        }
        out.push_back(html[i]);
        ++i;
    }
    return out;
}

struct ArticleBlock {
    std::string text;
    std::size_t link_chars = 0;
    bool in_article = false;
    bool heading = false;
};

void flush_article_block(std::vector<ArticleBlock>& blocks, std::string& current,
                         std::size_t& link_chars, bool in_article, bool heading) {
    const std::string text = trim_whitespace(html_unescape(current));
    if (!text.empty()) {
        ArticleBlock block;
        block.text = text;
        block.link_chars = link_chars;
        block.in_article = in_article;
        block.heading = heading;
        blocks.push_back(std::move(block));
    }
    current.clear();
    link_chars = 0;
}

std::size_t count_utf8_chars(const std::string& text) {
    std::size_t n = 0;
    for (unsigned char c : text) {
        if ((c & 0xC0u) != 0x80u) ++n;
    }
    return n;
}

std::size_t count_punctuation(const std::string& text) {
    std::size_t n = 0;
    for (char c : text) {
        if (c == ',' || c == '.' || c == '!' || c == '?' || c == ';' || c == ':') ++n;
    }
    static const char* kZhPunct[] = {"，", "。", "！", "？", "；", "：", "、"};
    for (const char* p : kZhPunct) {
        n += count_occurrences(text, p);
    }
    return n;
}

double article_block_score(const ArticleBlock& block) {
    const std::size_t chars = count_utf8_chars(block.text);
    if (chars < 6) return 0.0;
    const double len = static_cast<double>(chars);
    const double punct = static_cast<double>(count_punctuation(block.text));
    const double total_bytes = static_cast<double>(block.text.size());
    const double link_ratio =
        total_bytes > 0.0 ? static_cast<double>(block.link_chars) / total_bytes : 0.0;
    double score = len * (1.0 + 0.06 * punct);
    score *= 1.0 - 1.5 * (std::min)(link_ratio, 0.8);
    if (link_ratio > 0.5 && chars < 120) score *= 0.25;
    if (block.in_article) score += 25.0;
    if (block.heading) score += 8.0;
    return score;
}

std::string truncate_utf8_keep_head(const std::string& text, std::size_t max_bytes) {
    if (text.size() <= max_bytes) return text;
    std::size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0u) == 0x80u) --cut;
    return text.substr(0, cut);
}

// 解析 HTML 文本块并按文本密度选择主内容
std::string extract_main_text_impl(const std::string& html) {
    const std::string body = strip_non_content_blocks(html);
    const std::string lower = to_lower(body);
    std::vector<ArticleBlock> blocks;
    std::string current;
    std::size_t link_chars = 0;
    int article_depth = 0;
    int anchor_depth = 0;
    bool heading = false;

    std::size_t i = 0;
    while (i < body.size()) {
        if (body[i] == '<') {
            const std::size_t end = body.find('>', i + 1);
            if (end == std::string::npos) break;
            std::size_t k = i + 1;
            bool closing = false;
            if (k < end && body[k] == '/') {
                closing = true;
                ++k;
            }
            std::string tag;
            while (k < end && (std::isalnum(static_cast<unsigned char>(lower[k])) ||
                               lower[k] == '-')) {
                tag.push_back(lower[k]);
                ++k;
            }
            const bool self_closing =
                end > i + 1 && body[end - 1] == '/' ||
                tag == "br" || tag == "hr" || tag == "img" || tag == "meta" ||
                tag == "link" || tag == "input";
            if (tag == "a") {
                if (closing) {
                    if (anchor_depth > 0) --anchor_depth;
                } else if (!self_closing) {
                    ++anchor_depth;
                }
            }
            if (tag == "article" || tag == "main") {
                if (closing) {
                    flush_article_block(blocks, current, link_chars, article_depth > 0, heading);
                    heading = false;
                    if (article_depth > 0) --article_depth;
                } else {
                    flush_article_block(blocks, current, link_chars, article_depth > 0, heading);
                    heading = false;
                    ++article_depth;
                }
            } else if (tag == "br") {
                current.push_back(' ');
            } else if (tag == "h1" || tag == "h2" || tag == "h3") {
                if (closing) {
                    flush_article_block(blocks, current, link_chars, article_depth > 0,
                                        heading);
                    heading = false;
                } else {
                    flush_article_block(blocks, current, link_chars, article_depth > 0, heading);
                    heading = true;
                }
            } else if (is_block_tag(tag)) {
                if (closing || !self_closing) {
                    flush_article_block(blocks, current, link_chars, article_depth > 0, heading);
                    heading = false;
                }
            }
            i = end + 1;
            continue;
        }
        current.push_back(body[i]);
        if (anchor_depth > 0) ++link_chars;
        ++i;
    }
    flush_article_block(blocks, current, link_chars, article_depth > 0, heading);

    std::size_t best = blocks.size();
    double best_score = 0.0;
    for (std::size_t idx = 0; idx < blocks.size(); ++idx) {
        const double s = article_block_score(blocks[idx]);
        if (s > best_score) {
            best_score = s;
            best = idx;
        }
    }
    if (best == blocks.size() || best_score <= 0.0) {
        std::string fallback;
        for (const auto& b : blocks) {
            if (!fallback.empty()) fallback += "\n\n";
            fallback += b.text;
        }
        return truncate_utf8_keep_head(trim_whitespace(fallback), 40000);
    }

    const double threshold = best_score * 0.30;
    std::string out;
    for (const auto& b : blocks) {
        if (article_block_score(b) < threshold) continue;
        if (!out.empty()) out += "\n\n";
        out += b.text;
    }
    if (out.empty()) out = blocks[best].text;
    return truncate_utf8_keep_head(trim_whitespace(out), 40000);
}

std::string truncate_output(const std::string& text, int max_chars) {
    if (max_chars <= 0 || static_cast<int>(text.size()) <= max_chars) return text;
    const auto parts = split_text_by_limit(text, max_chars);
    std::string first = parts.empty() ? std::string{} : parts.front();
    first += "\n...[内容过长已截断]";
    return first;
}

}  // namespace

std::string extract_main_text(const std::string& html) {
    return extract_main_text_impl(html);
}

FetchUrlClient::FetchUrlClient(FetchUrlConfig config) : config_(config) {}

std::string FetchUrlClient::fetch(const std::string& url) const {
    std::string current = trim_whitespace(url);
    if (current.empty()) return "fetch_url 失败：URL 为空";
    const int max_bytes = config_.max_bytes > 0 ? config_.max_bytes : 6 * 1024 * 1024;
    const int timeout_ms = config_.timeout_ms > 0 ? config_.timeout_ms : 20000;
    const int max_chars = config_.max_chars > 0 ? config_.max_chars : 12000;
    int max_redirects = config_.max_redirects > 0 ? config_.max_redirects : kMaxRedirects;
    if (max_redirects > kMaxRedirects) max_redirects = kMaxRedirects;

    for (int redirect = 0; redirect <= max_redirects; ++redirect) {
        ParsedUrl parsed;
        std::string err;
        if (!parse_url_simple(current, parsed, err)) {
            return "fetch_url 失败：" + err;
        }
        if (!host_is_public(parsed.host, err)) {
            return "fetch_url 失败：" + err;
        }
        RawResponse resp;
        if (!http_get_once(parsed, timeout_ms, static_cast<std::size_t>(max_bytes), resp, err)) {
            return "fetch_url 失败：" + err;
        }
        if (resp.status >= 300 && resp.status < 400) {
            if (resp.location.empty()) {
                return "fetch_url 失败：重定向缺少 Location（HTTP " +
                       std::to_string(resp.status) + "）";
            }
            if (redirect == max_redirects) return "fetch_url 失败：重定向次数过多";
            const std::string next = resolve_redirect(parsed, resp.location);
            if (next.empty()) return "fetch_url 失败：无法解析重定向地址";
            current = next;
            continue;
        }
        if (resp.status < 200 || resp.status >= 300) {
            return "fetch_url 失败：HTTP 状态码 " + std::to_string(resp.status);
        }

        const std::string ct_lower = to_lower(resp.content_type);
        const bool is_text = ct_lower.empty() ||
                             ct_lower.find("text/") != std::string::npos ||
                             ct_lower.find("json") != std::string::npos ||
                             ct_lower.find("xml") != std::string::npos ||
                             ct_lower.find("javascript") != std::string::npos;
        if (!is_text) {
            return "fetch_url 失败：目标不是可读文本（Content-Type: " +
                   resp.content_type + "）";
        }
        std::string text;
        if (ct_lower.find("html") != std::string::npos || ct_lower.empty()) {
            text = extract_main_text(resp.body);
        } else {
            text = trim_whitespace(resp.body);
        }
        text = truncate_output(text, max_chars);
        if (text.empty()) return "fetch_url 失败：页面没有可提取的文本内容";
        std::string out = "URL: " + current + "\n";
        if (!resp.content_type.empty()) out += "Content-Type: " + resp.content_type + "\n";
        if (resp.truncated) out += "注意：响应体超过大小上限，已截断下载。\n";
        out += "\n" + text;
        return out;
    }
    return "fetch_url 失败：重定向次数过多";
}

void FetchUrlClient::register_tools(ToolRegistry& registry) const {
    ToolSpec spec;
    spec.name = "fetch_url";
    spec.parallel_read = true;
    spec.allow_guest = true;   // 当前内置工具对所有可交互用户开放
    spec.description =
        "抓取公网网页并提取可读文本。仅支持 http/https 公网地址，禁止内网/本机；"
        "需要了解某个链接内容时调用，回答时引用来源 URL。";
    spec.parameters = {
        {"type", "object"},
        {"properties",
         {{search_keys::kUrl,
           {{"type", "string"}, {"description", "要抓取的 http/https 公网 URL"}}}}},
        {"required", nlohmann::json::array({search_keys::kUrl})},
    };
    const FetchUrlConfig cfg = config_;
    registry.register_tool(spec, [cfg](const nlohmann::json& args,
                                       const ToolContext&) -> std::string {
        const std::string url = json_field_str(args, search_keys::kUrl);
        if (url.empty()) return "fetch_url 缺少 url 参数";
        return FetchUrlClient(cfg).fetch(url);
    });
}

}  // namespace qlume
