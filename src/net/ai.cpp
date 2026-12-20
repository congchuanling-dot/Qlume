#include "qlume/net/ai.hpp"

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

// 组装请求体 JSON（stream 为 true 时走 SSE 流式）
std::string build_payload(const std::string& model, const std::vector<ChatMessage>& messages,
                          bool stream, bool web_search) {
    nlohmann::json body;
    body["model"] = model;
    if (stream) body["stream"] = true;
    if (web_search) body["web_search_options"] = nlohmann::json::object();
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

AiClient::AiClient(std::string api_base, std::string api_key, std::string model,
                   bool enable_web_search)
    : api_base_(std::move(api_base)), api_key_(std::move(api_key)),
      model_(std::move(model)), enable_web_search_(enable_web_search) {}

std::optional<std::string> AiClient::chat(const std::vector<ChatMessage>& messages) const {
    const std::string payload = build_payload(model_, messages, false, enable_web_search_);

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
    const std::string payload = build_payload(model_, messages, true, enable_web_search_);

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

}  // namespace qlume
