#include "qlume/net/onebot_client.hpp"

#include <algorithm>
#include <iostream>
#include <vector>

#include <nlohmann/json.hpp>

namespace qlume {

namespace {

// 解析 "ws://host:port/path" 形式的地址
struct WsUrl {
    std::wstring host;
    INTERNET_PORT port = 80;
    std::wstring path = L"/";
};

bool parse_ws_url(const std::string& url, WsUrl& out) {
    const std::string prefix = "ws://";
    if (url.rfind(prefix, 0) != 0) {
        return false;   // 暂不支持 wss://
    }
    const std::string rest = url.substr(prefix.size());

    const std::size_t slash = rest.find('/');
    const std::string hostport = (slash == std::string::npos) ? rest : rest.substr(0, slash);
    const std::string path = (slash == std::string::npos) ? "/" : rest.substr(slash);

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

long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// 用 WinHttpCrackUrl 解析 http/https URL
struct HttpUrl {
    std::wstring host;
    INTERNET_PORT port = 0;
    std::wstring path;
};

bool parse_http_url(const std::string& url, HttpUrl& out) {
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

// WinHTTP GET 下载 url，返回原始字节；失败返回 nullopt
std::optional<std::string> http_get_bytes(const std::string& url) {
    HttpUrl parts;
    if (!parse_http_url(url, parts)) return std::nullopt;
    const bool is_https = (url.rfind("https://", 0) == 0);

    WinHandle session(WinHttpOpen(L"qlume/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return std::nullopt;

    // 启用 TLS 1.1/1.2（腾讯 CDN 可能要求）
    const DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_1 |
                            WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    WinHttpSetOption(session.get(), WINHTTP_OPTION_SECURE_PROTOCOLS,
                     const_cast<DWORD*>(&protocols), sizeof(protocols));

    WinHandle connect(WinHttpConnect(session.get(), parts.host.c_str(), parts.port, 0));
    if (!connect) return std::nullopt;
    WinHandle request(WinHttpOpenRequest(connect.get(), L"GET", parts.path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         is_https ? WINHTTP_FLAG_SECURE : 0));
    if (!request) return std::nullopt;

    // 忽略证书链错误（腾讯多媒体 CDN 证书链 WinHttp 可能不信任）
    const DWORD sec_flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                            SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                            SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
    WinHttpSetOption(request.get(), WINHTTP_OPTION_SECURITY_FLAGS,
                     const_cast<DWORD*>(&sec_flags), sizeof(sec_flags));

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

    std::string out;
    char buf[8192];
    DWORD bytes_read = 0;
    while (WinHttpReadData(request.get(), buf, sizeof(buf), &bytes_read) && bytes_read > 0) {
        out.append(buf, bytes_read);
    }
    if (out.empty()) return std::nullopt;
    return out;
}

// WinHTTP POST JSON（带 Authorization），返回响应体；失败返回 nullopt
std::optional<std::string> http_post_json(const std::string& url, const std::string& body,
                                          const std::string& token) {
    HttpUrl parts;
    if (!parse_http_url(url, parts)) return std::nullopt;
    const bool is_https = (url.rfind("https://", 0) == 0);

    WinHandle session(WinHttpOpen(L"qlume/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return std::nullopt;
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

// 解析 OneBot Action HTTP 响应：要求 status == "ok"，返回 data 字段
std::optional<nlohmann::json> parse_action_data(const std::string& body) {
    try {
        const auto j = nlohmann::json::parse(body);
        if (!j.is_object()) return std::nullopt;
        if (j.value("status", "") != "ok") return std::nullopt;
        const auto it = j.find("data");
        if (it == j.end()) return std::nullopt;
        return *it;
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

// 读取 JSON 对象字符串字段（缺失/类型不符返回空串）
std::string json_str_field(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object()) return {};
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) return {};
    return it->get<std::string>();
}

}  // namespace

OnebotClient::OnebotClient(std::string ws_url, std::string access_token, int heartbeat_timeout_ms,
                           std::string http_url, std::string http_access_token)
    : ws_url_(std::move(ws_url)),
      access_token_(std::move(access_token)),
      http_url_(std::move(http_url)),
      http_access_token_(std::move(http_access_token)),
      heartbeat_timeout_ms_(heartbeat_timeout_ms) {}

OnebotClient::~OnebotClient() {
    stop();
}

void OnebotClient::set_message_callback(MessageCallback cb) {
    on_message_ = std::move(cb);
}

void OnebotClient::run() {
    int backoff_ms = 1000;
    while (!stop_requested()) {
        if (connect_ws()) {
            std::cout << "[onebot] 已连接\n";
            connection_lost_ = false;
            last_heartbeat_ms_ = now_ms();
            running_ = true;
            recv_thread_ = std::thread([this] { receive_loop(); });
            watchdog_ = std::thread([this] { watchdog_loop(); });

            // 等待：stop 或断线
            {
                std::unique_lock<std::mutex> lock(stop_mutex_);
                stop_cv_.wait(lock, [this] { return stop_requested_ || connection_lost_; });
            }

            running_ = false;
            if (recv_thread_.joinable()) recv_thread_.join();
            if (watchdog_.joinable()) watchdog_.join();
            cleanup();
            backoff_ms = 1000;   // 曾连接成功，重置退避
        }

        if (stop_requested()) break;

        std::cout << "[onebot] " << backoff_ms << "ms 后重连...\n";
        {
            std::unique_lock<std::mutex> lock(stop_mutex_);
            stop_cv_.wait_for(lock, std::chrono::milliseconds(backoff_ms),
                              [this] { return stop_requested(); });
        }
        backoff_ms *= 2;
        if (backoff_ms > 30000) backoff_ms = 30000;
    }
}

void OnebotClient::stop() {
    running_ = false;
    stop_requested_ = true;
    if (websocket_) {
        WinHttpWebSocketClose(websocket_.get(), WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
    }
    stop_cv_.notify_all();
}

bool OnebotClient::connect_ws() {
    WsUrl url;
    if (!parse_ws_url(ws_url_, url)) {
        return false;
    }

    session_.reset(WinHttpOpen(L"qlume/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session_) return false;

    connect_.reset(WinHttpConnect(session_.get(), url.host.c_str(), url.port, 0));
    if (!connect_) return false;

    WinHandle request(WinHttpOpenRequest(connect_.get(), L"GET", url.path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0));
    if (!request) return false;

    // 请求升级到 WebSocket
    WinHttpSetOption(request.get(), WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0);

    // OneBot v11 鉴权头
    std::wstring auth = L"Authorization: Bearer " + to_wide(access_token_) + L"\r\n";
    WinHttpAddRequestHeaders(request.get(), auth.c_str(), static_cast<DWORD>(-1L),
                             WINHTTP_ADDREQ_FLAG_ADD);

    BOOL ok = WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (ok) {
        ok = WinHttpReceiveResponse(request.get(), nullptr);
    }
    if (ok) {
        websocket_.reset(WinHttpWebSocketCompleteUpgrade(request.get(), 0));
        ok = static_cast<bool>(websocket_);
    }
    // request 是局部变量，离开作用域自动关闭（升级后不再需要）

    if (!ok) {
        cleanup();
        return false;
    }
    return true;
}

void OnebotClient::receive_loop() {
    std::vector<char> buf(65536);
    while (running_) {
        DWORD bytes_read = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
        const DWORD err = WinHttpWebSocketReceive(websocket_.get(),
                                                  reinterpret_cast<BYTE*>(buf.data()),
                                                  static_cast<DWORD>(buf.size()),
                                                  &bytes_read, &type);
        if (err != ERROR_SUCCESS) {
            break;
        }

        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
            std::string text(buf.data(), bytes_read);
            // 心跳：用子串匹配 meta_event.heartbeat，避免每条消息都做完整 JSON 解析
            if (text.find("\"heartbeat\"") != std::string::npos) {
                last_heartbeat_ms_ = now_ms();
            }
            if (on_message_) on_message_(std::move(text));
        }
    }

    if (running_) connection_lost_ = true;   // 非 stop 导致的退出 → 断线
    stop_cv_.notify_all();
}

void OnebotClient::watchdog_loop() {
    std::unique_lock<std::mutex> lock(stop_mutex_);
    while (running_) {
        // 用 wait_for 代替 sleep，便于 stop() 立即唤醒
        if (stop_cv_.wait_for(lock, std::chrono::seconds(5),
                              [this] { return !running_; })) {
            break;
        }
        if (now_ms() - last_heartbeat_ms_ > heartbeat_timeout_ms_) {
            // 心跳超时：强制断开，触发 receive_loop 退出 → run() 重连
            if (websocket_) {
                WinHttpWebSocketClose(websocket_.get(),
                                      WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
            }
            break;
        }
    }
}

namespace {

// 把回复段数组序列化成 OneBot v11 的 message 段数组
nlohmann::json segments_to_json(const std::vector<ReplySegment>& segments) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& s : segments) {
        if (s.kind == ReplySegment::Kind::kText) {
            arr.push_back({{"type", "text"}, {"data", {{"text", s.data}}}});
        } else if (s.kind == ReplySegment::Kind::kFace) {
            arr.push_back({{"type", "face"}, {"data", {{"id", s.data}}}});
        } else {
            arr.push_back({{"type", "reply"}, {"data", {{"id", s.data}}}});
        }
    }
    return arr;
}

}  // namespace

void OnebotClient::send_private_msg(std::int64_t user_id,
                                    const std::vector<ReplySegment>& segments) {
    nlohmann::json j;
    j["action"] = "send_private_msg";
    j["params"]["user_id"] = user_id;
    j["params"]["message"] = segments_to_json(segments);
    send_raw(j.dump());
}

void OnebotClient::send_group_msg(std::int64_t group_id,
                                  const std::vector<ReplySegment>& segments) {
    nlohmann::json j;
    j["action"] = "send_group_msg";
    j["params"]["group_id"] = group_id;
    j["params"]["message"] = segments_to_json(segments);
    send_raw(j.dump());
}

void OnebotClient::send_raw(const std::string& text) {
    std::lock_guard<std::mutex> lock(send_mutex_);
    if (!websocket_) return;
    WinHttpWebSocketSend(websocket_.get(), WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                         const_cast<char*>(text.data()), static_cast<DWORD>(text.size()));
}

std::optional<std::string> OnebotClient::fetch_image_data_url(const std::string& file) const {
    std::string download_url;
    if (file.rfind("http://", 0) == 0 || file.rfind("https://", 0) == 0) {
        download_url = file;   // 直接给了 url
    } else {
        // 走 OneBot HTTP API get_image 解析出可下载 url
        if (http_url_.empty()) {
            std::cerr << "[image] http_url 未配置\n";
            return std::nullopt;
        }
        nlohmann::json req;
        req["file"] = file;
        const auto resp = http_post_json(http_url_ + "/get_image", req.dump(), http_access_token_);
        if (!resp) {
            std::cerr << "[image] get_image 失败\n";
            return std::nullopt;
        }
        try {
            const auto j = nlohmann::json::parse(*resp);
            download_url = j.at("data").at("url").get<std::string>();
        } catch (const nlohmann::json::exception&) {
            std::cerr << "[image] get_image 响应解析失败: " << *resp << "\n";
            return std::nullopt;
        }
    }
    if (download_url.empty()) return std::nullopt;

    const auto bytes = http_get_bytes(download_url);
    if (!bytes || bytes->empty()) {
        std::cerr << "[image] 下载失败: " << download_url << "\n";
        return std::nullopt;
    }

    std::string mime = "image/jpeg";
    if (download_url.rfind(".png") != std::string::npos) mime = "image/png";
    else if (download_url.rfind(".gif") != std::string::npos) mime = "image/gif";
    else if (download_url.rfind(".webp") != std::string::npos) mime = "image/webp";

    return "data:" + mime + ";base64," + base64_encode(*bytes);
}

ImageFetchResult OnebotClient::fetch_quoted_images(std::int64_t message_id) const {
    ImageFetchResult result;
    // SnowLuma 的 message_id 为有符号 32 位，负值合法；只有 0 才无效
    if (message_id == 0 || http_url_.empty()) return result;

    nlohmann::json req;
    req["message_id"] = message_id;
    const auto resp = http_post_json(http_url_ + "/get_msg", req.dump(), http_access_token_);
    if (!resp) return result;
    const auto data = parse_action_data(*resp);
    if (!data || !data->is_object()) return result;
    try {
        const auto it = data->find("message");
        if (it == data->end() || !it->is_array()) return result;
        for (const auto& seg : *it) {
            if (!seg.is_object() || json_str_field(seg, "type") != "image") continue;
            result.had_images = true;
            const auto data_it = seg.find("data");
            if (data_it == seg.end() || !data_it->is_object()) continue;
            const auto& d = *data_it;
            std::string ref = json_str_field(d, "url");
            if (ref.empty()) ref = json_str_field(d, "file");
            if (ref.empty()) continue;
            if (auto data_url = fetch_image_data_url(ref)) result.data_urls.push_back(*data_url);
        }
    } catch (const nlohmann::json::exception&) {
    }
    return result;
}

std::vector<GroupMessage> OnebotClient::fetch_group_messages(std::int64_t group_id, int count,
                                                             std::int64_t anchor_message_id,
                                                             bool reverse_order) const {
    std::vector<GroupMessage> out;
    if (group_id <= 0 || count <= 0 || http_url_.empty()) return out;
    if (count > 500) count = 500;

    nlohmann::json req;
    req["group_id"] = group_id;
    req["count"] = count;
    // 省略 message_id 时从最新消息开始；reverse_order 仅在提供了锚点时生效
    if (anchor_message_id != 0) {
        req["message_id"] = anchor_message_id;
        req["reverse_order"] = reverse_order;
    }
    const auto resp = http_post_json(http_url_ + "/get_group_msg_history", req.dump(),
                                     http_access_token_);
    if (!resp) return out;
    const auto data = parse_action_data(*resp);
    if (!data || !data->is_object()) return out;
    try {
        const auto it = data->find("messages");
        if (it == data->end() || !it->is_array()) return out;
        for (const auto& item : *it) {
            if (!item.is_object()) continue;
            if (auto parsed = parse_group_message(item.dump())) {
                out.push_back(std::move(*parsed));
            }
        }
    } catch (const nlohmann::json::exception&) {
    }
    return out;
}

std::optional<MemberInfo> OnebotClient::fetch_member_info(std::int64_t group_id,
                                                          std::int64_t user_id) const {
    if (group_id <= 0 || user_id <= 0 || http_url_.empty()) return std::nullopt;
    const std::string key = std::to_string(group_id) + ":" + std::to_string(user_id);
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(member_cache_mutex_);
        const auto it = member_cache_.find(key);
        if (it != member_cache_.end() && it->second.expires > now) {
            return it->second.info;
        }
    }

    nlohmann::json req;
    req["group_id"] = group_id;
    req["user_id"] = user_id;
    const auto resp = http_post_json(http_url_ + "/get_group_member_info", req.dump(),
                                     http_access_token_);
    if (!resp) return std::nullopt;
    const auto data = parse_action_data(*resp);
    if (!data || !data->is_object()) return std::nullopt;

    MemberInfo info;
    try {
        info.user_id = data->value("user_id", user_id);
        info.nickname = json_str_field(*data, "nickname");
        info.card = json_str_field(*data, "card");
        info.role = json_str_field(*data, "role");
        info.title = json_str_field(*data, "title");
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }

    {
        std::lock_guard<std::mutex> lock(member_cache_mutex_);
        member_cache_[key] = MemberCacheEntry{
            info, now + std::chrono::seconds(300)};
    }
    return info;
}

std::string OnebotClient::fetch_member_role(std::int64_t group_id, std::int64_t user_id) const {
    const auto info = fetch_member_info(group_id, user_id);
    return info ? info->role : std::string{};
}

void OnebotClient::cleanup() {
    if (websocket_) {
        WinHttpWebSocketShutdown(websocket_.get(), WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS,
                                 nullptr, 0);
        websocket_.reset();
    }
    connect_.reset();
    session_.reset();
}

}  // namespace qlume
