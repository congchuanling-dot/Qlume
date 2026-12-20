#include "qlume/net/ai.hpp"

#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "qlume/util/http_utils.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/string_utils.hpp"

namespace qlume {

namespace {

// 组装请求体 JSON（stream 为 true 时走 SSE 流式）
std::string build_payload(const std::string& model, const std::vector<ChatMessage>& messages,
                          bool stream, const std::vector<ToolSpec>& tools) {
    nlohmann::json body;
    body[ai_keys::kModel] = model;
    if (stream) body[ai_keys::kStream] = true;
    if (!tools.empty()) {
        nlohmann::json tool_arr = nlohmann::json::array();
        for (const auto& t : tools) {
            tool_arr.push_back({{ai_keys::kType, "function"},
                                {ai_keys::kFunction,
                                 {{ai_keys::kName, t.name},
                                  {ai_keys::kDescriptionKey, t.description},
                                  {ai_keys::kParameters, t.parameters}}}});
        }
        body[ai_keys::kTools] = std::move(tool_arr);
    }
    for (const auto& m : messages) {
        nlohmann::json entry;
        entry[ai_keys::kRole] = role_to_string(m.role);
        if (m.role == Role::kTool) {
            entry[ai_keys::kToolCallId] = m.tool_call_id;
            entry[ai_keys::kContent] = m.content;
            body[ai_keys::kMessages].push_back(std::move(entry));
            continue;
        }
        if (!m.tool_calls.empty()) {
            entry[ai_keys::kContent] = m.content;
            nlohmann::json calls = nlohmann::json::array();
            for (const auto& c : m.tool_calls) {
                calls.push_back({{ai_keys::kId, c.id},
                                 {ai_keys::kType, "function"},
                                 {ai_keys::kFunction,
                                  {{ai_keys::kName, c.name},
                                   {ai_keys::kArguments, c.arguments}}}});
            }
            entry[ai_keys::kToolCalls] = std::move(calls);
            body[ai_keys::kMessages].push_back(std::move(entry));
            continue;
        }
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

// 发送一次非流式 Chat Completions 请求，返回响应体；失败返回 false
bool post_chat_request(const std::string& api_base, const std::string& api_key,
                       const std::string& payload, std::string& response) {
    UrlParts parts;
    if (!parse_url(to_wide(api_base + "/chat/completions"), parts)) {
        return false;
    }

    WinHandle session(WinHttpOpen(L"qlume/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return false;

    WinHandle connect(WinHttpConnect(session.get(), parts.host.c_str(), parts.port, 0));
    if (!connect) return false;

    WinHandle request(WinHttpOpenRequest(connect.get(), L"POST", parts.path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         WINHTTP_FLAG_SECURE));
    if (!request) return false;

    std::wstring headers = L"Content-Type: application/json; charset=utf-8\r\n";
    headers += L"Authorization: Bearer " + to_wide(api_key) + L"\r\n";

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
    if (!ok) return false;

    response.clear();
    char buf[4096];
    DWORD bytes_read = 0;
    while (WinHttpReadData(request.get(), buf, sizeof(buf), &bytes_read) && bytes_read > 0) {
        response.append(buf, bytes_read);
    }
    return !response.empty();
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

AiClient::AiClient(std::string api_base, std::string api_key, std::string model)
    : api_base_(std::move(api_base)), api_key_(std::move(api_key)),
      model_(std::move(model)) {}

std::optional<std::string> AiClient::chat(const std::vector<ChatMessage>& messages) const {
    const std::string payload = build_payload(model_, messages, false, {});
    std::string response;
    if (!post_chat_request(api_base_, api_key_, payload, response)) {
        return std::nullopt;
    }
    try {
        const auto j = nlohmann::json::parse(response);
        const auto& msg = j.at(ai_keys::kChoices).at(0).at(ai_keys::kMessage);
        const auto it = msg.find(ai_keys::kContent);
        if (it != msg.end() && it->is_string()) return it->get<std::string>();
        return std::string{};
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

std::optional<ChatMessage> AiClient::chat_with_tools(
    const std::vector<ChatMessage>& messages, const std::vector<ToolSpec>& tools) const {
    const std::string payload = build_payload(model_, messages, false, tools);
    std::string response;
    if (!post_chat_request(api_base_, api_key_, payload, response)) {
        return std::nullopt;
    }
    try {
        const auto j = nlohmann::json::parse(response);
        const auto& msg = j.at(ai_keys::kChoices).at(0).at(ai_keys::kMessage);
        ChatMessage out;
        out.role = Role::kAssistant;
        out.content = json_field_str(msg, ai_keys::kContent);
        const auto calls_it = msg.find(ai_keys::kToolCalls);
        if (calls_it != msg.end() && calls_it->is_array()) {
            for (const auto& call : *calls_it) {
                if (!call.is_object()) continue;
                ToolCall tc;
                tc.id = json_field_str(call, ai_keys::kId);
                const auto fn_it = call.find(ai_keys::kFunction);
                if (fn_it != call.end() && fn_it->is_object()) {
                    tc.name = json_field_str(*fn_it, ai_keys::kName);
                    const auto args_it = fn_it->find(ai_keys::kArguments);
                    if (args_it != fn_it->end()) {
                        if (args_it->is_string()) tc.arguments = args_it->get<std::string>();
                        else tc.arguments = args_it->dump();
                    }
                }
                if (!tc.name.empty()) out.tool_calls.push_back(std::move(tc));
            }
        }
        return out;
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

std::optional<std::string> AiClient::chat_stream(
    const std::vector<ChatMessage>& messages,
    const std::function<void(const std::string&)>& on_delta) const {
    const std::string payload = build_payload(model_, messages, true, {});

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
