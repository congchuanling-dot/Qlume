#pragma once

#include <optional>
#include <string>

#include <windows.h>
#include <winhttp.h>

namespace qlume {

// 解析后的 URL 片段（WinHTTP 宽字符形式）
struct UrlParts {
    std::wstring host;
    INTERNET_PORT port = 0;
    std::wstring path;
};

// 解析 "ws://host:port/path" 形式的地址（暂不支持 wss://），默认端口 80
bool parse_ws_url(const std::string& url, UrlParts& out);

// 用 WinHttpCrackUrl 解析 http/https URL
bool parse_http_url(const std::string& url, UrlParts& out);

// 用 WinHttpCrackUrl 解析完整宽字符 URL（默认 HTTPS 端口 443）
bool parse_url(const std::wstring& url, UrlParts& out);

// WinHTTP GET 下载 url，返回原始字节；失败返回 nullopt
std::optional<std::string> http_get_bytes(const std::string& url);

// WinHTTP POST JSON（带 Authorization），返回响应体；失败返回 nullopt
std::optional<std::string> http_post_json(const std::string& url, const std::string& body,
                                          const std::string& token);

}  // namespace qlume
