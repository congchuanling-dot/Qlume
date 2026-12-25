#include "qlume/net/ai.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <utility>

#include <nlohmann/json.hpp>

#include "qlume/util/time_utils.hpp"
#include "qlume/util/http_utils.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/string_utils.hpp"

namespace qlume {

void parse_usage(ModelSample& sample, const nlohmann::json& response) {
    using namespace ai_keys;
    const auto usage = response.find(kUsage);
    if (usage == response.end() || !usage->is_object()) return;
    for (const auto key : {kInputTokens, kOutputTokens}) {
        const auto it = usage->find(key);
        if (it == usage->end() || !it->is_number_integer() || *it < 0 || *it > 100000000)
            return;
    }
    sample.input = json_field_i64(*usage, kInputTokens);
    sample.output = json_field_i64(*usage, kOutputTokens);
}

namespace {

constexpr int kConnectTimeoutMs = 10000;
constexpr int kResolveTimeoutMs = 5000;
constexpr int kMinTimeoutMs = 1000;

// 单次 HTTP 请求结果
struct HttpResult {
    ModelSample usage;
    bool ended = false;
    long status = 0;
    std::vector<ToolCall> calls;
    std::string body;
    std::string error;
    bool retryable = false;
    bool cancelled = false;
};

std::string truncate_error_text(const std::string& text, std::size_t max_len) {
    if (text.size() <= max_len) return text;
    std::string out = text.substr(0, max_len);
    // 避免截断在多字节字符中间
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) {
        out.pop_back();
    }
    return out + "...";
}

bool is_https_url(const std::string& url) {
    return url.size() >= 8 && to_lower(url.substr(0, 8)) == "https://";
}

long query_status_code(HINTERNET request) {
    DWORD status = 0;
    DWORD len = sizeof(status);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &len,
                             WINHTTP_NO_HEADER_INDEX)) {
        return 0;
    }
    return static_cast<long>(status);
}

std::string format_status_error(long status, const std::string& body) {
    std::string out = "HTTP " + std::to_string(status);
    if (!body.empty()) out += ": " + truncate_error_text(body, 300);
    return out;
}

// 组装请求体 JSON（stream 为 true 时走 SSE 流式）
std::string build_payload(const std::string& model, const std::vector<ChatMessage>& messages,
                          bool stream, const std::vector<ToolSpec>& tools, bool disable_thinking,
                          bool report = false) {
    nlohmann::json body;
    body[ai_keys::kModel] = model;
    if (stream) body[ai_keys::kStream] = true;
    if (stream && report)
        body[ai_keys::kStreamOptions] = {{ai_keys::kIncludeUsage, true}};
    if (disable_thinking) body[intent_keys::kThinking] = {{ai_keys::kType, "disabled"}};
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

// 读取响应体（支持取消检查）；返回 false 表示读取出错，read_error 写入原因
bool read_response_body(HINTERNET request, std::string& body, bool& cancelled,
                        const std::atomic<bool>& cancel_flag, std::string* read_error) {
    char buf[4096];
    while (true) {
        if (cancel_flag.load()) {
            cancelled = true;
            return false;
        }
        DWORD bytes_read = 0;
        const BOOL ok = WinHttpReadData(request, buf, sizeof(buf), &bytes_read);
        if (!ok) {
            const DWORD err = GetLastError();
            cancelled = cancel_flag.load();
            if (!cancelled && read_error != nullptr && err != ERROR_SUCCESS) {
                *read_error = "读取响应失败（WinHTTP " + std::to_string(err) + "）";
            }
            return false;
        }
        if (bytes_read == 0) return true;
        body.append(buf, bytes_read);
    }
}

// 发送一次非流式 Chat Completions 请求
HttpResult post_json_request(const std::string& url, const std::string& api_key,
                             const std::string& payload, int timeout_ms,
                             const std::atomic<bool>& cancel_flag) {
    HttpResult res;
    if (cancel_flag.load()) {
        res.cancelled = true;
        res.error = "已取消";
        return res;
    }
    UrlParts parts;
    if (!parse_url(to_wide(url), parts)) {
        res.error = "接口地址解析失败: " + url;
        return res;
    }

    WinHandle session(WinHttpOpen(L"qlume/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        res.error = "WinHTTP 初始化失败";
        return res;
    }
    WinHttpSetTimeouts(session.get(), kResolveTimeoutMs, kConnectTimeoutMs, timeout_ms,
                       timeout_ms);

    WinHandle connect(WinHttpConnect(session.get(), parts.host.c_str(), parts.port, 0));
    if (!connect) {
        res.error = "连接 AI 接口失败";
        res.retryable = true;
        return res;
    }

    WinHandle request(WinHttpOpenRequest(connect.get(), L"POST", parts.path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         is_https_url(url) ? WINHTTP_FLAG_SECURE : 0));
    if (!request) {
        res.error = "创建 HTTP 请求失败";
        return res;
    }

    std::wstring headers = L"Content-Type: application/json; charset=utf-8\r\n";
    headers += L"Authorization: Bearer " + to_wide(api_key) + L"\r\n";
    if (!WinHttpAddRequestHeaders(request.get(), headers.c_str(), static_cast<DWORD>(-1L),
                                  WINHTTP_ADDREQ_FLAG_ADD)) {
        res.error = "设置请求头失败";
        return res;
    }
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            const_cast<char*>(payload.c_str()),
                            static_cast<DWORD>(payload.size()),
                            static_cast<DWORD>(payload.size()), 0)) {
        res.error = "发送 AI 请求失败（WinHTTP " + std::to_string(GetLastError()) + "）";
        res.retryable = true;
        return res;
    }
    if (!WinHttpReceiveResponse(request.get(), nullptr)) {
        res.error = "等待 AI 响应失败（WinHTTP " + std::to_string(GetLastError()) + "）";
        res.retryable = true;
        return res;
    }

    const long status = query_status_code(request.get());
    if (status == 0) {
        res.error = "读取 HTTP 状态码失败";
        res.retryable = true;
        return res;
    }
    std::string body;
    bool cancelled = false;
    std::string read_err;
    const bool read_ok = read_response_body(request.get(), body, cancelled, cancel_flag, &read_err);
    if (cancelled) {
        res.cancelled = true;
        res.error = "已取消";
        return res;
    }
    if (!read_ok && !read_err.empty()) {
        res.error = read_err;
        res.retryable = true;
        return res;
    }
    res.status = status;
    res.body = std::move(body);
    if (status < 200 || status >= 300) {
        res.error = format_status_error(status, res.body);
        res.retryable = status == 429 || status == 500 || status == 502 || status == 503 ||
                        status == 504 || status == 529;
    }
    return res;
}

// 处理一个完整 SSE 事件，提取 delta 文本累积到 full 并回调 on_delta
// 按行消费 SSE，兼容 LF、CRLF、无空格的 data: 和跨包的工具参数。
bool consume_delta(const std::string& line, HttpResult& res, bool& finished,
                   const std::function<void(const std::string&)>& on_delta) {
    if (line.rfind("data:", 0) != 0) return true;
    const auto data = trim_whitespace(line.substr(5));
    if (data == "[DONE]") {
        res.ended = true;
        finished = true;
        return true;
    }
    if (data.empty()) return true;
    try {
        const auto event = nlohmann::json::parse(data);
        parse_usage(res.usage, event);
        const auto& choices = event.at(ai_keys::kChoices);
        if (choices.empty()) return true;
        const auto& choice = choices.at(0);
        if (choice.contains(ai_keys::kFinishReason) && !choice.at(ai_keys::kFinishReason).is_null()) {
            const auto reason = json_field_str(choice, ai_keys::kFinishReason);
            if (reason != "stop" && reason != "tool_calls") return false;
            finished = true;
        }
        if (!choice.contains(ai_keys::kDelta)) return true;
        const auto& delta = choice.at(ai_keys::kDelta);
        if (delta.contains(ai_keys::kToolCalls) && delta.at(ai_keys::kToolCalls).is_array()) {
            for (const auto& item : delta.at(ai_keys::kToolCalls)) {
                const auto idx = item.value(ai_keys::kIndex, std::size_t{0});
                if (idx >= 16) return false;
                if (res.calls.size() <= idx) res.calls.resize(idx + 1);
                auto& call = res.calls[idx];
                call.id += json_field_str(item, ai_keys::kId);
                if (item.contains(ai_keys::kFunction)) {
                    const auto& fn = item.at(ai_keys::kFunction);
                    call.name += json_field_str(fn, ai_keys::kName);
                    call.arguments += json_field_str(fn, ai_keys::kArguments);
                }
            }
        }
        const auto text = json_field_str(delta, ai_keys::kContent);
        if (!text.empty()) {
            res.body += text;
            if (on_delta && res.calls.empty()) on_delta(text);
        }
        return true;
    } catch (const nlohmann::json::exception&) {
        return false;
    }
}

// 发送一次流式 Chat Completions 请求
HttpResult post_stream_request(const std::string& url, const std::string& api_key,
                               const std::string& payload, int timeout_ms,
                               const std::atomic<bool>& cancel_flag,
                               const std::function<void(const std::string&)>& on_delta,
                               const std::function<bool()>& expired, bool report) {
    HttpResult res;
    if (cancel_flag.load()) {
        res.cancelled = true;
        res.error = "已取消";
        return res;
    }
    UrlParts parts;
    if (!parse_url(to_wide(url), parts)) {
        res.error = "接口地址解析失败: " + url;
        return res;
    }

    WinHandle session(WinHttpOpen(L"qlume/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        res.error = "WinHTTP 初始化失败";
        return res;
    }
    WinHttpSetTimeouts(session.get(), kResolveTimeoutMs, kConnectTimeoutMs, timeout_ms,
                       timeout_ms);

    WinHandle connect(WinHttpConnect(session.get(), parts.host.c_str(), parts.port, 0));
    if (!connect) {
        res.error = "连接 AI 接口失败";
        res.retryable = true;
        return res;
    }

    WinHandle request(WinHttpOpenRequest(connect.get(), L"POST", parts.path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         is_https_url(url) ? WINHTTP_FLAG_SECURE : 0));
    if (!request) {
        res.error = "创建 HTTP 请求失败";
        return res;
    }

    std::wstring headers = L"Content-Type: application/json; charset=utf-8\r\n";
    headers += L"Authorization: Bearer " + to_wide(api_key) + L"\r\n";
    if (!WinHttpAddRequestHeaders(request.get(), headers.c_str(), static_cast<DWORD>(-1L),
                                  WINHTTP_ADDREQ_FLAG_ADD)) {
        res.error = "设置请求头失败";
        return res;
    }
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            const_cast<char*>(payload.c_str()),
                            static_cast<DWORD>(payload.size()),
                            static_cast<DWORD>(payload.size()), 0)) {
        res.error = "发送 AI 请求失败（WinHTTP " + std::to_string(GetLastError()) + "）";
        res.retryable = true;
        return res;
    }
    if (!WinHttpReceiveResponse(request.get(), nullptr)) {
        res.error = "等待 AI 响应失败（WinHTTP " + std::to_string(GetLastError()) + "）";
        res.retryable = true;
        return res;
    }

    const long status = query_status_code(request.get());
    if (status == 0) {
        res.error = "读取 HTTP 状态码失败";
        res.retryable = true;
        return res;
    }
    res.status = status;
    if (status < 200 || status >= 300) {
        std::string body;
        bool cancelled = false;
        read_response_body(request.get(), body, cancelled, cancel_flag, nullptr);
        if (cancelled) {
            res.cancelled = true;
            res.error = "已取消";
            return res;
        }
        res.error = format_status_error(status, body);
        res.retryable = status == 429 || status == 500 || status == 502 || status == 503 ||
                        status == 504 || status == 529;
        return res;
    }

    bool finished = false;
    std::string buffer;
    char buf[4096];
    while (!res.ended && (!finished || (report && res.usage.input < 0))) {
        if (cancel_flag.load() || (expired && expired())) {
            res.cancelled = true;
            return res;
        }
        DWORD bytes_read = 0;
        if (!WinHttpReadData(request.get(), buf, sizeof(buf), &bytes_read)) {
            res.error = "AI 流读取失败";
            return res;
        }
        buffer.append(buf, bytes_read);
        if (!bytes_read) buffer += '\n';
        std::size_t pos;
        while ((pos = buffer.find('\n')) != std::string::npos) {
            const auto line = buffer.substr(0, pos);
            buffer.erase(0, pos + 1);
            if (!consume_delta(line, res, finished, on_delta)) {
                res.error = "AI 流格式异常或回复被截断";
                return res;
            }
        }
        if (!bytes_read) break;
    }
    if (!finished) res.error = "AI 流意外中断";
    for (const auto& call : res.calls) {
        if (call.id.empty() || call.name.empty()) res.error = "工具调用不完整";
    }
    return res;
}

// 判断错误是否值得重试（网络错误或限流/服务端瞬态错误）
bool should_retry(const HttpResult& res) {
    if (res.cancelled) return false;
    if (res.retryable) return true;
    if (res.status == 0 && !res.error.empty()) {
        // 连接类错误已在上面标记 retryable；URL 解析/初始化错误不重试
        return false;
    }
    return false;
}

// 可取消的指数退避等待
void sleep_backoff(int attempt, const std::atomic<bool>& cancel_flag) {
    const int shift = (std::min)(attempt, 4);
    const int ms = 500 * (1 << shift);
    for (int slept = 0; slept < ms && !cancel_flag.load(); slept += 50) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

void set_error(std::string* error, const std::string& message) {
    if (error != nullptr) *error = message;
}

// 从响应 JSON 提取接口错误字段（部分网关返回 200 + error 体）
std::string extract_api_error(const nlohmann::json& j) {
    const auto it = j.find("error");
    if (it == j.end()) return {};
    if (it->is_string()) return it->get<std::string>();
    return truncate_error_text(it->dump(), 300);
}

}  // namespace

AiClient::AiClient(std::string api_base, std::string api_key, std::string model,
                   int timeout_ms, int max_retries, bool disable_thinking)
    : api_base_(std::move(api_base)), api_key_(std::move(api_key)),
      model_(std::move(model)),
      timeout_ms_((std::max)(kMinTimeoutMs, timeout_ms)),
      max_retries_((std::max)(0, (std::min)(max_retries, 6))), disable_thinking_(disable_thinking) {}

void AiClient::cancel() {
    cancelled_ = true;
}

void AiClient::reset_cancel() {
    cancelled_ = false;
}

bool AiClient::cancelled() const {
    return cancelled_.load();
}

std::optional<std::string> AiClient::chat(const std::vector<ChatMessage>& messages,
                                          std::string* error) const {
    set_error(error, "");
    const std::string payload = build_payload(model_, messages, false, {}, disable_thinking_);
    const std::string url = api_base_ + "/chat/completions";
    const int attempts = 1 + max_retries_;
    std::string last_error;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (cancelled_.load()) {
            set_error(error, "已取消");
            return std::nullopt;
        }
        const auto begin = steady_now_ms();
        const HttpResult res = post_json_request(url, api_key_, payload, timeout_ms_, cancelled_);
        ModelSample sample{model_, steady_now_ms() - begin};
        const auto parsed = nlohmann::json::parse(res.body, nullptr, false);
        parse_usage(sample, parsed);
        sample.success = res.status >= 200 && res.status < 300 && parsed.is_object() &&
                         parsed.contains(ai_keys::kChoices) && !parsed[ai_keys::kChoices].empty();
        observe_model(sample);
        if (res.cancelled || cancelled_.load()) {
            set_error(error, "已取消");
            return std::nullopt;
        }
        if (res.status >= 200 && res.status < 300) {
            try {
                const auto& j = parsed;
                const std::string api_err = extract_api_error(j);
                if (!api_err.empty()) {
                    last_error = "接口返回错误: " + api_err;
                    break;
                }
                const auto& msg = j.at(ai_keys::kChoices).at(0).at(ai_keys::kMessage);
                const auto it = msg.find(ai_keys::kContent);
                if (it != msg.end() && it->is_string()) return it->get<std::string>();
                return std::string{};
            } catch (const nlohmann::json::exception& e) {
                last_error = std::string("响应解析失败: ") + e.what();
                break;
            }
        }
        last_error = res.error.empty() ? "未知错误" : res.error;
        if (attempt + 1 < attempts && should_retry(res)) {
            sleep_backoff(attempt, cancelled_);
            continue;
        }
        break;
    }
    set_error(error, last_error);
    return std::nullopt;
}

std::optional<ChatMessage> AiClient::chat_with_tools(
    const std::vector<ChatMessage>& messages, const std::vector<ToolSpec>& tools,
    std::string* error) const {
    set_error(error, "");
    const std::string payload = build_payload(model_, messages, false, tools, disable_thinking_);
    const std::string url = api_base_ + "/chat/completions";
    const int attempts = 1 + max_retries_;
    std::string last_error;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (cancelled_.load()) {
            set_error(error, "已取消");
            return std::nullopt;
        }
        const auto begin = steady_now_ms();
        const HttpResult res = post_json_request(url, api_key_, payload, timeout_ms_, cancelled_);
        ModelSample sample{model_, steady_now_ms() - begin};
        const auto parsed = nlohmann::json::parse(res.body, nullptr, false);
        parse_usage(sample, parsed);
        sample.success = res.status >= 200 && res.status < 300 && parsed.is_object() &&
                         parsed.contains(ai_keys::kChoices) && !parsed[ai_keys::kChoices].empty();
        observe_model(sample);
        if (res.cancelled || cancelled_.load()) {
            set_error(error, "已取消");
            return std::nullopt;
        }
        if (res.status >= 200 && res.status < 300) {
            try {
                const auto& j = parsed;
                const std::string api_err = extract_api_error(j);
                if (!api_err.empty()) {
                    last_error = "接口返回错误: " + api_err;
                    break;
                }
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
                                if (args_it->is_string()) {
                                    tc.arguments = args_it->get<std::string>();
                                } else {
                                    tc.arguments = args_it->dump();
                                }
                            }
                        }
                        if (!tc.name.empty()) out.tool_calls.push_back(std::move(tc));
                    }
                }
                return out;
            } catch (const nlohmann::json::exception& e) {
                last_error = std::string("响应解析失败: ") + e.what();
                break;
            }
        }
        last_error = res.error.empty() ? "未知错误" : res.error;
        if (attempt + 1 < attempts && should_retry(res)) {
            sleep_backoff(attempt, cancelled_);
            continue;
        }
        break;
    }
    set_error(error, last_error);
    return std::nullopt;
}

std::optional<std::string> AiClient::chat_stream(
    const std::vector<ChatMessage>& messages,
    const std::function<void(const std::string&)>& on_delta,
    std::string* error) const {
    set_error(error, "");
    auto result = stream_completion(messages, {}, on_delta, error);
    if (!result) return std::nullopt;
    return result->content;
}

std::optional<ChatMessage> AiClient::stream_completion(
    const std::vector<ChatMessage>& messages, const std::vector<ToolSpec>& tools,
    const std::function<void(const std::string&)>& on_delta, std::string* error,
    const std::function<bool()>& expired) const {
    set_error(error, "");
    const std::string payload = build_payload(model_, messages, true, tools, disable_thinking_, report_usage_);
    const std::string url = api_base_ + "/chat/completions";
    const int attempts = 1 + max_retries_;
    std::string last_error;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (cancelled_.load()) {
            set_error(error, "已取消");
            return std::nullopt;
        }
        const auto begin = steady_now_ms();
        auto res = post_stream_request(url, api_key_, payload, timeout_ms_, cancelled_,
                                       on_delta, expired, report_usage_);
        res.usage.name = model_;
        res.usage.elapsed = steady_now_ms() - begin;
        res.usage.success = !res.cancelled && res.status >= 200 && res.status < 300 &&
                            res.error.empty() && (!res.body.empty() || !res.calls.empty());
        observe_model(res.usage);
        if (res.cancelled || cancelled_.load()) {
            set_error(error, "已取消");
            return std::nullopt;
        }
        if (res.status >= 200 && res.status < 300) {
            if (res.error.empty() && (!res.body.empty() || !res.calls.empty())) {
                return ChatMessage{Role::kAssistant, res.body, {}, res.calls, {}};
            }
            last_error = res.error.empty() ? "模型返回为空" : res.error;
            break;
        }
        last_error = res.error.empty() ? "未知错误" : res.error;
        // 仅在没有收到任何增量文本时重试，避免重复流式输出
        if (attempt + 1 < attempts && should_retry(res) && res.body.empty()) {
            sleep_backoff(attempt, cancelled_);
            continue;
        }
        break;
    }
    set_error(error, last_error);
    return std::nullopt;
}

}  // namespace qlume
