#include "qlume/net/ai.hpp"

#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "qlume/net/winhttp_util.hpp"
#include "qlume/util/http_utils.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/string_utils.hpp"

namespace qlume {

namespace {

// 组装请求体 JSON（stream 为 true 时走 SSE 流式）
std::string build_payload(const std::string& model, const std::vector<ChatMessage>& messages,
                          bool stream, bool web_search) {
    nlohmann::json body;
    body[ai_keys::kModel] = model;
    if (stream) body[ai_keys::kStream] = true;
    if (web_search) body[ai_keys::kWebSearchOptions] = nlohmann::json::object();
    for (const auto& m : messages) {
        nlohmann::json entry;
        entry[ai_keys::kRole] = role_to_string(m.role);
        if (m.image_urls.empty()) {
            entry[ai_keys::kContent] = m.content;
        } else {
            nlohmann::json content = nlohmann::json::array();
            if (!m.content.empty()) {
                content.push_back({{ai_keys::kType, "text"},
                                   {ai_keys::kText, m.content}});
            }
            for (const auto& u : m.image_urls) {
                content.push_back({{ai_keys::kType, "image_url"},
                                   {ai_keys::kImageUrl, {{ai_keys::kUrl, u}}}});
            }
            entry[ai_keys::kContent] = std::move(content);
        }
        body[ai_keys::kMessages].push_back(std::move(entry));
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
            const auto& choices = j.value(ai_keys::kChoices, nlohmann::json::array());
            if (!choices.empty()) {
                const auto content = choices[0]
                                         .value(ai_keys::kDelta, nlohmann::json::object())
                                         .value(ai_keys::kContent, "");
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
        return j.at(ai_keys::kChoices)
            .at(0)
            .at(ai_keys::kMessage)
            .at(ai_keys::kContent)
            .get<std::string>();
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
