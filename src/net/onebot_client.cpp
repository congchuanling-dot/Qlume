#include "qlume/net/onebot_client.hpp"

#include <algorithm>
#include <iostream>
#include <vector>

#include <nlohmann/json.hpp>

#include "qlume/util/http_utils.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/string_utils.hpp"
#include "qlume/util/time_utils.hpp"

namespace qlume {

namespace {

// 解析 OneBot Action HTTP 响应：要求 status == "ok"，返回 data 字段
std::optional<nlohmann::json> parse_action_data(const std::string& body) {
    try {
        const auto j = nlohmann::json::parse(body);
        if (!j.is_object()) return std::nullopt;
        if (j.value(onebot_keys::kStatus, "") != "ok") return std::nullopt;
        const auto it = j.find(onebot_keys::kData);
        if (it == j.end()) return std::nullopt;
        return *it;
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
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
            last_heartbeat_ms_ = steady_now_ms();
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
    fail_pending("client stopping");
    if (websocket_) {
        WinHttpWebSocketClose(websocket_.get(), WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
    }
    stop_cv_.notify_all();
}

bool OnebotClient::connect_ws() {
    UrlParts url;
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
                last_heartbeat_ms_ = steady_now_ms();
            }
            // Action 回执优先消费，不交给事件回调
            if (handle_reply_frame(text)) continue;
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
        if (steady_now_ms() - last_heartbeat_ms_ > heartbeat_timeout_ms_) {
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
            arr.push_back({{onebot_keys::kType, "text"},
                           {onebot_keys::kData, {{onebot_keys::kText, s.data}}}});
        } else if (s.kind == ReplySegment::Kind::kFace) {
            arr.push_back({{onebot_keys::kType, "face"},
                           {onebot_keys::kData, {{onebot_keys::kId, s.data}}}});
        } else {
            arr.push_back({{onebot_keys::kType, "reply"},
                           {onebot_keys::kData, {{onebot_keys::kId, s.data}}}});
        }
    }
    return arr;
}

}  // namespace

bool OnebotClient::handle_reply_frame(const std::string& text) {
    if (text.find("\"echo\"") == std::string::npos) return false;
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(text);
    } catch (const nlohmann::json::exception&) {
        return false;
    }
    if (!j.is_object()) return false;
    const std::string echo = json_field_str(j, onebot_keys::kEcho);
    if (echo.rfind("qlume-", 0) != 0) return false;   // 非本客户端请求的回执

    const bool ok = json_field_str(j, onebot_keys::kStatus) == "ok" &&
                    json_field_i64(j, onebot_keys::kRetcode) == 0;
    const std::string wording = json_field_str(j, onebot_keys::kWording);
    {
        std::lock_guard<std::mutex> lock(pending_mutex_);
        const auto it = pending_replies_.find(echo);
        if (it != pending_replies_.end()) {
            it->second.done = true;
            it->second.ok = ok;
            it->second.wording = wording;
            pending_cv_.notify_all();
        }
    }
    return true;
}

void OnebotClient::fail_pending(const std::string& reason) {
    {
        std::lock_guard<std::mutex> lock(pending_mutex_);
        for (auto& kv : pending_replies_) {
            if (!kv.second.done) {
                kv.second.done = true;
                kv.second.ok = false;
                kv.second.wording = reason;
            }
        }
    }
    pending_cv_.notify_all();
}

bool OnebotClient::send_message_and_wait(const std::string& action,
                                         const std::string& id_key,
                                         std::int64_t target_id,
                                         const std::vector<ReplySegment>& segments,
                                         int timeout_ms) {
    if (timeout_ms < 1000) timeout_ms = 1000;
    const std::string echo = "qlume-" + std::to_string(++echo_seq_);
    nlohmann::json j;
    j[onebot_keys::kAction] = action;
    j[onebot_keys::kParams][id_key] = target_id;
    j[onebot_keys::kParams][onebot_keys::kMessage] = segments_to_json(segments);
    j[onebot_keys::kEcho] = echo;

    {
        std::lock_guard<std::mutex> lock(pending_mutex_);
        pending_replies_[echo] = PendingReply{};
    }
    const auto started = std::chrono::steady_clock::now();
    if (!send_raw(j.dump())) {
        std::lock_guard<std::mutex> lock(pending_mutex_);
        pending_replies_.erase(echo);
        std::cerr << "[" << format_local_time(now_epoch_seconds()) << "] [onebot] "
                  << action << " echo=" << echo << " 发送失败\n";
        return false;
    }

    bool done = false;
    bool ok = false;
    std::string wording;
    {
        std::unique_lock<std::mutex> lock(pending_mutex_);
        const auto it = pending_replies_.find(echo);
        if (it != pending_replies_.end()) {
            pending_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                 [this, &echo] {
                                     const auto cur = pending_replies_.find(echo);
                                     return cur == pending_replies_.end() ||
                                            cur->second.done;
                                 });
            const auto cur = pending_replies_.find(echo);
            if (cur != pending_replies_.end()) {
                done = cur->second.done;
                ok = cur->second.ok;
                wording = cur->second.wording;
            }
            pending_replies_.erase(echo);
        }
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    if (!done || !ok) {
        std::cerr << "[" << format_local_time(now_epoch_seconds()) << "] [onebot] "
                  << action << " echo=" << echo << " 失败"
                  << (done ? " wording=" + wording : " timeout")
                  << " elapsed=" << elapsed << "ms\n";
        return false;
    }
    std::cout << "[" << format_local_time(now_epoch_seconds()) << "] [onebot] "
              << action << " echo=" << echo << " ok elapsed=" << elapsed << "ms\n";
    return true;
}

bool OnebotClient::send_private_msg(std::int64_t user_id,
                                    const std::vector<ReplySegment>& segments,
                                    int timeout_ms) {
    return send_message_and_wait("send_private_msg", onebot_keys::kUserId, user_id,
                                 segments, timeout_ms);
}

bool OnebotClient::send_group_msg(std::int64_t group_id,
                                  const std::vector<ReplySegment>& segments,
                                  int timeout_ms) {
    return send_message_and_wait("send_group_msg", onebot_keys::kGroupId, group_id,
                                 segments, timeout_ms);
}

bool OnebotClient::send_raw(const std::string& text) {
    std::lock_guard<std::mutex> lock(send_mutex_);
    if (!websocket_) return false;
    const DWORD err =
        WinHttpWebSocketSend(websocket_.get(), WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                             const_cast<char*>(text.data()), static_cast<DWORD>(text.size()));
    if (err != ERROR_SUCCESS) {
        std::cerr << "[onebot] WebSocket 发送失败 err=" << err << "\n";
        return false;
    }
    return true;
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
        req[onebot_keys::kFile] = file;
        const auto resp = http_post_json(http_url_ + "/get_image", req.dump(), http_access_token_);
        if (!resp) {
            std::cerr << "[image] get_image 失败\n";
            return std::nullopt;
        }
        try {
            const auto j = nlohmann::json::parse(*resp);
            download_url = j.at(onebot_keys::kData).at(onebot_keys::kUrl).get<std::string>();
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
    req[onebot_keys::kMessageId] = message_id;
    const auto resp = http_post_json(http_url_ + "/get_msg", req.dump(), http_access_token_);
    if (!resp) return result;
    const auto data = parse_action_data(*resp);
    if (!data || !data->is_object()) return result;
    try {
        const auto it = data->find(onebot_keys::kMessage);
        if (it == data->end() || !it->is_array()) return result;
        for (const auto& seg : *it) {
            if (!seg.is_object() || json_field_str(seg, onebot_keys::kType) != "image") continue;
            result.had_images = true;
            const auto data_it = seg.find(onebot_keys::kData);
            if (data_it == seg.end() || !data_it->is_object()) continue;
            const auto& d = *data_it;
            std::string ref = json_field_str(d, onebot_keys::kUrl);
            if (ref.empty()) ref = json_field_str(d, onebot_keys::kFile);
            if (ref.empty()) continue;
            if (auto data_url = fetch_image_data_url(ref)) result.data_urls.push_back(*data_url);
        }
    } catch (const nlohmann::json::exception&) {
    }
    return result;
}

std::vector<GroupMessage> OnebotClient::fetch_group_messages(std::int64_t group_id, int count,
                                                             std::int64_t anchor_message_id,
                                                             bool reverse_order,
                                                             bool* request_ok) const {
    if (request_ok != nullptr) *request_ok = false;
    std::vector<GroupMessage> out;
    if (group_id <= 0 || count <= 0 || http_url_.empty()) return out;
    if (count > 500) count = 500;

    nlohmann::json req;
    req[onebot_keys::kGroupId] = group_id;
    req[onebot_keys::kCount] = count;
    // 省略 message_id 时从最新消息开始；reverse_order 仅在提供了锚点时生效
    if (anchor_message_id != 0) {
        req[onebot_keys::kMessageId] = anchor_message_id;
        req[onebot_keys::kReverseOrder] = reverse_order;
    }
    const auto resp = http_post_json(http_url_ + "/get_group_msg_history", req.dump(),
                                     http_access_token_);
    if (!resp) return out;
    const auto data = parse_action_data(*resp);
    if (!data || !data->is_object()) return out;
    if (request_ok != nullptr) *request_ok = true;
    try {
        const auto it = data->find(onebot_keys::kMessages);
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
    req[onebot_keys::kGroupId] = group_id;
    req[onebot_keys::kUserId] = user_id;
    const auto resp = http_post_json(http_url_ + "/get_group_member_info", req.dump(),
                                     http_access_token_);
    if (!resp) return std::nullopt;
    const auto data = parse_action_data(*resp);
    if (!data || !data->is_object()) return std::nullopt;

    MemberInfo info;
    try {
        info.user_id = data->value(onebot_keys::kUserId, user_id);
        info.nickname = json_field_str(*data, onebot_keys::kNickname);
        info.card = json_field_str(*data, onebot_keys::kCard);
        info.role = json_field_str(*data, onebot_keys::kRole);
        info.title = json_field_str(*data, onebot_keys::kTitle);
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
    fail_pending("connection closed");
    if (websocket_) {
        WinHttpWebSocketShutdown(websocket_.get(), WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS,
                                 nullptr, 0);
        websocket_.reset();
    }
    connect_.reset();
    session_.reset();
}

}  // namespace qlume
