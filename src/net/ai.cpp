#include "qlume/net/ai.hpp"

#include <fstream>
#include <sstream>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "qlume/net/winhttp_util.hpp"

namespace qlume {

namespace {

struct UrlParts {
    std::wstring host;
    INTERNET_PORT port = 0;
    std::wstring path;
};

// 用 WinHttpCrackUrl 解析完整 URL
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

// 标准 base64 编码
std::string base64_encode(const std::string& data) {
    static const char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    std::size_t i = 0;
    while (i + 3 <= data.size()) {
        const unsigned int n = (static_cast<unsigned char>(data[i]) << 16) |
                               (static_cast<unsigned char>(data[i + 1]) << 8) |
                               static_cast<unsigned char>(data[i + 2]);
        out.push_back(kTable[(n >> 18) & 0x3F]);
        out.push_back(kTable[(n >> 12) & 0x3F]);
        out.push_back(kTable[(n >> 6) & 0x3F]);
        out.push_back(kTable[n & 0x3F]);
        i += 3;
    }
    const std::size_t rem = data.size() - i;
    if (rem == 1) {
        const unsigned int n = static_cast<unsigned char>(data[i]) << 16;
        out.push_back(kTable[(n >> 18) & 0x3F]);
        out.push_back(kTable[(n >> 12) & 0x3F]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2) {
        const unsigned int n = (static_cast<unsigned char>(data[i]) << 16) |
                               (static_cast<unsigned char>(data[i + 1]) << 8);
        out.push_back(kTable[(n >> 18) & 0x3F]);
        out.push_back(kTable[(n >> 12) & 0x3F]);
        out.push_back(kTable[(n >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

// 用 WinHTTP GET 下载 url（http/https），返回原始字节；失败返回 nullopt
std::optional<std::string> http_get(const std::string& url) {
    UrlParts parts;
    if (!parse_url(to_wide(url), parts)) return std::nullopt;

    const bool is_https = (url.rfind("https://", 0) == 0);
    if (!is_https && parts.port == INTERNET_DEFAULT_HTTPS_PORT) {
        parts.port = INTERNET_DEFAULT_HTTP_PORT;   // http 且未显式带端口 → 80
    }

    WinHandle session(WinHttpOpen(L"qlume/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return std::nullopt;

    WinHandle connect(WinHttpConnect(session.get(), parts.host.c_str(), parts.port, 0));
    if (!connect) return std::nullopt;

    WinHandle request(WinHttpOpenRequest(connect.get(), L"GET", parts.path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         is_https ? WINHTTP_FLAG_SECURE : 0));
    if (!request) return std::nullopt;

    BOOL ok = WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (ok) {
        ok = WinHttpReceiveResponse(request.get(), nullptr);
    }

    std::string out;
    if (ok) {
        char buf[8192];
        DWORD bytes_read = 0;
        while (WinHttpReadData(request.get(), buf, sizeof(buf), &bytes_read) && bytes_read > 0) {
            out.append(buf, bytes_read);
        }
    }

    if (!ok || out.empty()) return std::nullopt;
    return out;
}

// 组装请求体 JSON（stream 为 true 时走 SSE 流式）
std::string build_payload(const std::string& model, const std::vector<ChatMessage>& messages,
                          bool stream) {
    nlohmann::json body;
    body["model"] = model;
    if (stream) body["stream"] = true;
    for (const auto& m : messages) {
        nlohmann::json entry;
        entry["role"] = role_to_string(m.role);
        if (m.image_urls.empty()) {
            entry["content"] = m.content;
        } else {
            nlohmann::json content = nlohmann::json::array();
            if (!m.content.empty()) {
                content.push_back({{"type", "text"}, {"text", m.content}});
            }
            for (const auto& u : m.image_urls) {
                content.push_back({{"type", "image_url"}, {"image_url", {{"url", u}}}});
            }
            entry["content"] = std::move(content);
        }
        body["messages"].push_back(std::move(entry));
    }
    return body.dump();
}

// 处理一个完整 SSE 事件，提取 delta 文本累积到 full 并回调 on_delta
void handle_sse_event(const std::string& event, std::string& full,
                      const std::function<void(const std::string&)>& on_delta) {
    std::size_t line_start = 0;
    while (line_start < event.size()) {
        std::size_t line_end = event.find('\n', line_start);
        if (line_end == std::string::npos) line_end = event.size();
        std::string line = event.substr(line_start, line_end - line_start);
        line_start = line_end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("data: ", 0) != 0) continue;

        const std::string data = line.substr(6);
        if (data == "[DONE]") continue;
        try {
            const auto j = nlohmann::json::parse(data);
            const auto& choices = j.value("choices", nlohmann::json::array());
            if (!choices.empty()) {
                const auto content =
                    choices[0].value("delta", nlohmann::json::object()).value("content", "");
                if (!content.empty()) {
                    full += content;
                    if (on_delta) on_delta(content);
                }
            }
        } catch (const nlohmann::json::exception&) {
        }
    }
}

}  // namespace

AiClient::AiClient(std::string api_base, std::string api_key, std::string model)
    : api_base_(std::move(api_base)), api_key_(std::move(api_key)), model_(std::move(model)) {}

std::optional<std::string> AiClient::chat(const std::vector<ChatMessage>& messages) const {
    const std::string payload = build_payload(model_, messages, false);

    UrlParts parts;
    if (!parse_url(to_wide(api_base_ + "/chat/completions"), parts)) {
        return std::nullopt;
    }

    WinHandle session(WinHttpOpen(L"qlume/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return std::nullopt;

    WinHandle connect(WinHttpConnect(session.get(), parts.host.c_str(), parts.port, 0));
    if (!connect) return std::nullopt;

    WinHandle request(WinHttpOpenRequest(connect.get(), L"POST", parts.path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         WINHTTP_FLAG_SECURE));
    if (!request) return std::nullopt;

    std::wstring headers = L"Content-Type: application/json; charset=utf-8\r\n";
    headers += L"Authorization: Bearer " + to_wide(api_key_) + L"\r\n";

    BOOL ok = WinHttpAddRequestHeaders(request.get(), headers.c_str(), static_cast<DWORD>(-1L),
                                       WINHTTP_ADDREQ_FLAG_ADD);
    if (ok) {
        ok = WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                const_cast<char*>(payload.c_str()),
                                static_cast<DWORD>(payload.size()),
                                static_cast<DWORD>(payload.size()), 0);
    }
    if (ok) {
        ok = WinHttpReceiveResponse(request.get(), nullptr);
    }

    std::string response;
    if (ok) {
        char buf[4096];
        DWORD bytes_read = 0;
        while (WinHttpReadData(request.get(), buf, sizeof(buf), &bytes_read) && bytes_read > 0) {
            response.append(buf, bytes_read);
        }
    }

    if (!ok || response.empty()) {
        return std::nullopt;
    }

    try {
        const auto j = nlohmann::json::parse(response);
        return j.at("choices").at(0).at("message").at("content").get<std::string>();
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

std::optional<std::string> AiClient::chat_stream(
    const std::vector<ChatMessage>& messages,
    const std::function<void(const std::string&)>& on_delta) const {
    const std::string payload = build_payload(model_, messages, true);

    UrlParts parts;
    if (!parse_url(to_wide(api_base_ + "/chat/completions"), parts)) {
        return std::nullopt;
    }

    WinHandle session(WinHttpOpen(L"qlume/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return std::nullopt;

    WinHandle connect(WinHttpConnect(session.get(), parts.host.c_str(), parts.port, 0));
    if (!connect) return std::nullopt;

    WinHandle request(WinHttpOpenRequest(connect.get(), L"POST", parts.path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         WINHTTP_FLAG_SECURE));
    if (!request) return std::nullopt;

    std::wstring headers = L"Content-Type: application/json; charset=utf-8\r\n";
    headers += L"Authorization: Bearer " + to_wide(api_key_) + L"\r\n";

    BOOL ok = WinHttpAddRequestHeaders(request.get(), headers.c_str(), static_cast<DWORD>(-1L),
                                       WINHTTP_ADDREQ_FLAG_ADD);
    if (ok) {
        ok = WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                const_cast<char*>(payload.c_str()),
                                static_cast<DWORD>(payload.size()),
                                static_cast<DWORD>(payload.size()), 0);
    }
    if (ok) {
        ok = WinHttpReceiveResponse(request.get(), nullptr);
    }

    std::string full;
    if (ok) {
        std::string buffer;
        char buf[4096];
        DWORD bytes_read = 0;
        while (WinHttpReadData(request.get(), buf, sizeof(buf), &bytes_read) && bytes_read > 0) {
            buffer.append(buf, bytes_read);
            std::size_t pos;
            while ((pos = buffer.find("\n\n")) != std::string::npos) {
                const std::string event = buffer.substr(0, pos);
                buffer.erase(0, pos + 2);
                handle_sse_event(event, full, on_delta);
            }
        }
        // 处理末尾未以空行结尾的最后一个事件
        if (!buffer.empty()) handle_sse_event(buffer, full, on_delta);
    }

    if (!ok || full.empty()) return std::nullopt;
    return full;
}

std::optional<std::string> AiClient::fetch_image_data_url(const std::string& url) const {
    std::optional<std::string> bytes;
    if (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0) {
        bytes = http_get(url);
    } else {
        std::ifstream in(url, std::ios::binary);
        if (!in) return std::nullopt;
        std::ostringstream ss;
        ss << in.rdbuf();
        bytes = ss.str();
    }
    if (!bytes || bytes->empty()) return std::nullopt;

    std::string mime = "image/jpeg";
    if (url.rfind(".png") != std::string::npos) mime = "image/png";
    else if (url.rfind(".gif") != std::string::npos) mime = "image/gif";
    else if (url.rfind(".webp") != std::string::npos) mime = "image/webp";

    return "data:" + mime + ";base64," + base64_encode(*bytes);
}

}  // namespace qlume
