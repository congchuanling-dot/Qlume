#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <windows.h>
#include <winhttp.h>

namespace qlume {

// 通用 HTTP 请求头
struct HttpHeader {
    std::string name;
    std::string value;
};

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
std::optional<std::string> http_get_bytes(const std::string& url, std::size_t max_bytes = 0);

// WinHTTP POST JSON（带 Authorization），返回响应体；失败返回 nullopt
std::optional<std::string> http_post_json(const std::string& url, const std::string& body,
                                          const std::string& token);

// 配置式服务使用固定端点，不跟随重定向。可取回 MCP 会话头。
struct HttpOptions {
    std::size_t max_bytes = 16 * 1024 * 1024;
    bool fixed_endpoint = false;
    bool allow_empty = false;
    std::string* session_id = nullptr;
};

// 通用 WinHTTP 请求：支持自定义方法/请求头/请求体与超时；仅 2xx 视为成功
std::optional<std::string> http_request(const std::string& method, const std::string& url,
                                        const std::vector<HttpHeader>& headers,
                                        const std::string& body, int timeout_ms = 10000,
                                        const HttpOptions& options = {});

// URL 查询参数编码（RFC 3986 非保留字符原样保留，其余 %XX）
std::string url_encode(std::string_view text);

// RAII 封装 WinHTTP 句柄：析构时自动关闭，避免手动 CloseHandle 遗漏
class WinHandle {
public:
    WinHandle() = default;
    explicit WinHandle(HINTERNET h) : handle_(h) {}
    ~WinHandle() { reset(); }

    WinHandle(const WinHandle&) = delete;
    WinHandle& operator=(const WinHandle&) = delete;

    void reset(HINTERNET h = nullptr) {
        if (handle_ != nullptr) WinHttpCloseHandle(handle_);
        handle_ = h;
    }

    HINTERNET get() const { return handle_; }
    explicit operator bool() const { return handle_ != nullptr; }

private:
    HINTERNET handle_ = nullptr;
};

}  // namespace qlume
