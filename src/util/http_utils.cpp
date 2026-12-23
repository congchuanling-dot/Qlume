#include "qlume/util/http_utils.hpp"

#include <iostream>

#include "qlume/util/string_utils.hpp"

namespace qlume {

bool parse_ws_url(const std::string& url, UrlParts& out) {
    const std::string prefix = "ws://";
    if (url.rfind(prefix, 0) != 0) {
        return false;   // 暂不支持 wss://
    }
    const std::string rest = url.substr(prefix.size());

    const std::size_t slash = rest.find('/');
    const std::string hostport = (slash == std::string::npos) ? rest : rest.substr(0, slash);
    const std::string path = (slash == std::string::npos) ? "/" : rest.substr(slash);

    out.port = INTERNET_DEFAULT_HTTP_PORT;   // 保持原有默认端口 80
    const std::size_t colon = hostport.rfind(':');
    if (colon != std::string::npos) {
        out.host = to_wide(hostport.substr(0, colon));
        out.port = static_cast<INTERNET_PORT>(std::stoi(hostport.substr(colon + 1)));
    } else {
        out.host = to_wide(hostport);
    }
    out.path = to_wide(path);
    return true;
}

bool parse_http_url(const std::string& url, UrlParts& out) {
    URL_COMPONENTS comp;
    ZeroMemory(&comp, sizeof(comp));
    comp.dwStructSize = sizeof(comp);
    comp.dwHostNameLength = static_cast<DWORD>(-1);
    comp.dwUrlPathLength = static_cast<DWORD>(-1);
    comp.dwExtraInfoLength = static_cast<DWORD>(-1);

    const std::wstring w = to_wide(url);
    if (!WinHttpCrackUrl(w.c_str(), 0, 0, &comp)) return false;
    out.host.assign(comp.lpszHostName, comp.dwHostNameLength);
    out.path.assign(comp.lpszUrlPath, comp.dwUrlPathLength);
    if (comp.lpszExtraInfo != nullptr && comp.dwExtraInfoLength > 0) {
        out.path.append(comp.lpszExtraInfo, comp.dwExtraInfoLength);
    }
    out.port = comp.nPort;
    if (out.port == 0) {
        out.port = (comp.nScheme == INTERNET_SCHEME_HTTPS) ? INTERNET_DEFAULT_HTTPS_PORT
                                                           : INTERNET_DEFAULT_HTTP_PORT;
    }
    return true;
}

bool parse_url(const std::wstring& url, UrlParts& out) {
    URL_COMPONENTS comp;
    ZeroMemory(&comp, sizeof(comp));
    comp.dwStructSize = sizeof(comp);
    comp.dwHostNameLength = static_cast<DWORD>(-1);
    comp.dwUrlPathLength = static_cast<DWORD>(-1);
    comp.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &comp)) {
        return false;
    }
    out.host.assign(comp.lpszHostName, comp.dwHostNameLength);
    out.path.assign(comp.lpszUrlPath, comp.dwUrlPathLength);
    if (comp.lpszExtraInfo != nullptr && comp.dwExtraInfoLength > 0) {
        out.path.append(comp.lpszExtraInfo, comp.dwExtraInfoLength);
    }
    out.port = comp.nPort;
    if (out.port == 0) {
        out.port = INTERNET_DEFAULT_HTTPS_PORT;
    }
    return true;
}

std::optional<std::string> http_get_bytes(const std::string& url, std::size_t max_bytes) {
    UrlParts parts;
    if (!parse_http_url(url, parts)) return std::nullopt;
    const bool is_https = (url.rfind("https://", 0) == 0);

    WinHandle session(WinHttpOpen(L"qlume/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return std::nullopt;
    WinHttpSetTimeouts(session.get(), 5000, 10000, 20000, 20000);

    WinHandle connect(WinHttpConnect(session.get(), parts.host.c_str(), parts.port, 0));
    if (!connect) return std::nullopt;
    WinHandle request(WinHttpOpenRequest(connect.get(), L"GET", parts.path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         is_https ? WINHTTP_FLAG_SECURE : 0));
    if (!request) return std::nullopt;

    // 腾讯等下载地址需要 User-Agent
    WinHttpAddRequestHeaders(request.get(), L"User-Agent: qlume/0.1\r\n",
                             static_cast<DWORD>(-1L), WINHTTP_ADDREQ_FLAG_ADD);

    BOOL ok = WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (ok) ok = WinHttpReceiveResponse(request.get(), nullptr);
    if (!ok) {
        std::cerr << "[image] 请求失败 err=" << GetLastError() << "\n";
        return std::nullopt;
    }

    DWORD status = 0;
    DWORD size = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             nullptr, &status, &size, nullptr) || status < 200 || status >= 300) {
        return std::nullopt;
    }
    std::string out;
    char buf[8192];
    DWORD bytes_read = 0;
    for (;;) {
        if (!WinHttpReadData(request.get(), buf, sizeof(buf), &bytes_read)) return std::nullopt;
        if (!bytes_read) break;
        if (max_bytes && out.size() + bytes_read > max_bytes) return std::nullopt;
        out.append(buf, bytes_read);
    }
    if (out.empty()) return std::nullopt;
    return out;
}

std::optional<std::string> http_post_json(const std::string& url, const std::string& body,
                                          const std::string& token) {
    UrlParts parts;
    if (!parse_http_url(url, parts)) return std::nullopt;
    const bool is_https = (url.rfind("https://", 0) == 0);

    WinHandle session(WinHttpOpen(L"qlume/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return std::nullopt;
    WinHttpSetTimeouts(session.get(), 5000, 10000, 15000, 15000);
    WinHandle connect(WinHttpConnect(session.get(), parts.host.c_str(), parts.port, 0));
    if (!connect) return std::nullopt;
    WinHandle request(WinHttpOpenRequest(connect.get(), L"POST", parts.path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         is_https ? WINHTTP_FLAG_SECURE : 0));
    if (!request) return std::nullopt;

    std::wstring headers = L"Content-Type: application/json; charset=utf-8\r\n";
    if (!token.empty()) headers += L"Authorization: Bearer " + to_wide(token) + L"\r\n";

    BOOL ok = WinHttpAddRequestHeaders(request.get(), headers.c_str(), static_cast<DWORD>(-1L),
                                       WINHTTP_ADDREQ_FLAG_ADD);
    if (ok) {
        ok = WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                const_cast<char*>(body.c_str()),
                                static_cast<DWORD>(body.size()),
                                static_cast<DWORD>(body.size()), 0);
    }
    if (ok) ok = WinHttpReceiveResponse(request.get(), nullptr);

    std::string out;
    if (ok) {
        char buf[4096];
        DWORD bytes_read = 0;
        while (WinHttpReadData(request.get(), buf, sizeof(buf), &bytes_read) && bytes_read > 0) {
            out.append(buf, bytes_read);
        }
    }
    if (!ok || out.empty()) return std::nullopt;
    return out;
}

std::optional<std::string> http_request(const std::string& method, const std::string& url,
                                        const std::vector<HttpHeader>& headers,
                                        const std::string& body, int timeout_ms,
                                        const HttpOptions& options) {
    UrlParts parts;
    if (!parse_http_url(url, parts)) return std::nullopt;
    const bool is_https = (url.rfind("https://", 0) == 0);
    if (timeout_ms < 1000) timeout_ms = 1000;

    // 本机服务（如本地 SearXNG）直连，避免系统代理把 127.0.0.1 请求转发出去
    const bool is_local = parts.host == L"127.0.0.1" || parts.host == L"localhost" ||
                          parts.host == L"::1";
    WinHandle session(WinHttpOpen(L"qlume/0.1",
                                  is_local ? WINHTTP_ACCESS_TYPE_NO_PROXY
                                           : WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return std::nullopt;
    WinHttpSetTimeouts(session.get(), timeout_ms, timeout_ms, timeout_ms, timeout_ms);

    WinHandle connect(WinHttpConnect(session.get(), parts.host.c_str(), parts.port, 0));
    if (!connect) return std::nullopt;
    WinHandle request(WinHttpOpenRequest(connect.get(), to_wide(method).c_str(),
                                         parts.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         is_https ? WINHTTP_FLAG_SECURE : 0));
    if (!request) return std::nullopt;

    if (options.fixed_endpoint) {
        DWORD flags = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
        if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &flags, sizeof(flags)))
            return std::nullopt;
    }
    std::wstring wh;
    for (const auto& h : headers) {
        if (h.value.find_first_of("\r\n") != std::string::npos) return std::nullopt;
        wh += to_wide(h.name) + L": " + to_wide(h.value) + L"\r\n";
    }
    if (!wh.empty()) {
        if (!WinHttpAddRequestHeaders(request.get(), wh.c_str(), static_cast<DWORD>(-1L),
                                      WINHTTP_ADDREQ_FLAG_ADD)) return std::nullopt;
    }

    const char* body_ptr = body.empty() ? nullptr : body.c_str();
    const DWORD body_len = static_cast<DWORD>(body.size());
    BOOL ok = WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 const_cast<char*>(body_ptr), body_len, body_len, 0);
    if (ok) ok = WinHttpReceiveResponse(request.get(), nullptr);
    if (!ok) return std::nullopt;

    DWORD status = 0;
    DWORD status_len = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_len,
                             WINHTTP_NO_HEADER_INDEX) || status < 200 || status >= 300) return std::nullopt;
    if (options.session_id) {
        wchar_t value[1024] = {};
        DWORD length = sizeof(value);
        if (WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_CUSTOM, L"Mcp-Session-Id",
                                value, &length, WINHTTP_NO_HEADER_INDEX)) {
            for (const wchar_t ch : std::wstring(value)) {
                if (ch < 33 || ch > 126) return std::nullopt;
                options.session_id->push_back(static_cast<char>(ch));
            }
        } else if (GetLastError() != ERROR_WINHTTP_HEADER_NOT_FOUND) return std::nullopt;
    }
    std::string out;
    char buf[4096];
    DWORD bytes_read = 0;
    for (;;) {
        if (!WinHttpReadData(request.get(), buf, sizeof(buf), &bytes_read)) return std::nullopt;
        if (!bytes_read) break;
        if (out.size() + bytes_read > options.max_bytes) return std::nullopt;
        out.append(buf, bytes_read);
    }
    if (out.empty() && !options.allow_empty) return std::nullopt;
    return out;
}

std::string url_encode(std::string_view text) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text) {
        const bool unreserved =
            (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

}  // namespace qlume
