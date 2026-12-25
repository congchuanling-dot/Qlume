#include "qlume/net/onebot_client.hpp"

#include <wincrypt.h>

#include <algorithm>
#include <functional>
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
            if (stop_requested()) {
                cleanup();
                break;
            }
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
    std::lock_guard<std::mutex> guard(send_mutex_);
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
        std::lock_guard<std::mutex> guard(send_mutex_);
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
    std::string fragments;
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

        if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) break;
        if (type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE) {
            fragments.append(buf.data(), bytes_read);
            if (fragments.size() > 8388608) break;
            continue;
        }
        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
            std::string text;
            text.swap(fragments);
            text.append(buf.data(), bytes_read);
            // 心跳：用子串匹配 meta_event.heartbeat，避免每条消息都做完整 JSON 解析
            if (text.find("\"heartbeat\"") != std::string::npos) {
                last_heartbeat_ms_ = steady_now_ms();
            }
            // Action 回执优先消费，不交给事件回调
            if (handle_reply_frame(text)) continue;
            try {
                if (on_message_) on_message_(std::move(text));
            } catch (const std::exception& error) {
                std::cerr << "[onebot] 事件处理失败 " << error.what() << '\n';
            }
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
            std::lock_guard<std::mutex> guard(send_mutex_);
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
        } else if (s.kind == ReplySegment::Kind::kAt) {
            arr.push_back({{onebot_keys::kType, "at"},
                           {onebot_keys::kData, {{onebot_keys::kQq, s.data}}}});
        } else if (s.kind == ReplySegment::Kind::kRecord) {
            arr.push_back({{onebot_keys::kType, "record"},
                           {onebot_keys::kData, {{onebot_keys::kFile, s.data}}}});
        } else if (s.kind == ReplySegment::Kind::kImage) {
            arr.push_back({{onebot_keys::kType, "image"},
                           {onebot_keys::kData, {{onebot_keys::kFile, s.data}}}});
        } else if (s.kind == ReplySegment::Kind::kReply) {
            arr.push_back({{onebot_keys::kType, "reply"},
                           {onebot_keys::kData, {{onebot_keys::kId, s.data}}}});
        } else {
            // 未解析的表情包占位不发送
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

bool OnebotClient::connected() {
    std::lock_guard<std::mutex> lock(send_mutex_);
    return static_cast<bool>(websocket_);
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

std::optional<std::string> OnebotClient::fetch_image_data_url(
    const std::string& file, std::size_t max_bytes) const {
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
            std::cerr << "[image] get_image 响应解析失败\n";
            return std::nullopt;
        }
    }
    if (download_url.empty()) return std::nullopt;

    const auto bytes = http_get_bytes(download_url, max_bytes);
    if (!bytes || bytes->empty()) {
        std::cerr << "[image] 下载失败或超出大小限制\n";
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
    if (auto info = fetch_quoted_message(message_id)) {
        result.had_images = !info->image_refs.empty();
        for (const auto& ref : info->image_refs) {
            if (auto url = fetch_image_data_url(ref)) result.data_urls.push_back(*url);
        }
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
    try {
        const auto it = data->find(onebot_keys::kMessages);
        if (it == data->end() || !it->is_array()) return out;
        if (request_ok != nullptr) *request_ok = true;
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

std::optional<QuotedMessageInfo> OnebotClient::fetch_quoted_message(
    std::int64_t message_id) const {
    if (message_id == 0 || http_url_.empty()) return std::nullopt;
    nlohmann::json req;
    req[onebot_keys::kMessageId] = message_id;
    const auto resp = http_post_json(http_url_ + "/get_msg", req.dump(), http_access_token_);
    if (!resp) return std::nullopt;
    const auto data = parse_action_data(*resp);
    if (!data || !data->is_object()) return std::nullopt;
    return parse_quoted_message(data->dump());
}

std::optional<ForwardContent> OnebotClient::fetch_forward_content(
    const std::string& forward_id, int depth) const {
    if (forward_id.empty() || http_url_.empty() || depth > 3) return std::nullopt;
    nlohmann::json req;
    req["id"] = forward_id;
    const auto resp =
        http_post_json(http_url_ + "/get_forward_msg", req.dump(), http_access_token_);
    if (!resp) return std::nullopt;
    const auto data = parse_action_data(*resp);
    if (!data || !data->is_object()) return std::nullopt;
    const auto nodes = parse_forward_nodes(data->dump());
    if (nodes.empty()) return std::nullopt;

    ForwardContent out;
    int node_count = 0;
    constexpr std::size_t kMaxChars = 8000;
    std::function<void(const std::vector<ForwardNode>&, int)> append;
    append = [&](const std::vector<ForwardNode>& list, int level) {
        for (const auto& n : list) {
            if (node_count >= 80 || out.text.size() >= kMaxChars) break;
            const std::string name =
                n.sender_name.empty() ? std::to_string(n.user_id) : n.sender_name;
            std::string line;
            line.append(static_cast<std::size_t>(level * 2), ' ');
            line += name + "：" + n.text;
            if (out.text.size() + line.size() + 1 > kMaxChars) {
                out.text += "...（转发内容过长已截断）\n";
                break;
            }
            out.text += line + "\n";
            ++node_count;
            for (const auto& ref : n.image_refs) {
                if (out.image_urls.size() < 8) out.image_urls.push_back(ref);
            }
            for (const auto& nested_id : n.nested_forward_ids) {
                if (depth + 1 > 3) continue;
                if (auto sub = fetch_forward_content(nested_id, depth + 1)) {
                    for (const auto& sub_line : split_text_by_limit(sub->text, 4000)) {
                        if (out.text.size() + sub_line.size() + 2 > kMaxChars) break;
                        for (std::size_t pos = 0; pos < sub_line.size();) {
                            const std::size_t nl = sub_line.find('\n', pos);
                            const std::string part =
                                nl == std::string::npos ? sub_line.substr(pos)
                                                        : sub_line.substr(pos, nl - pos);
                            out.text.append(static_cast<std::size_t>((level + 1) * 2), ' ');
                            out.text += part;
                            out.text += '\n';
                            if (nl == std::string::npos) break;
                            pos = nl + 1;
                        }
                    }
                    for (const auto& ref : sub->image_urls) {
                        if (out.image_urls.size() < 8) out.image_urls.push_back(ref);
                    }
                }
            }
        }
    };
    append(nodes, 0);
    if (out.text.empty()) return std::nullopt;
    return out;
}

std::optional<DownloadedMedia> OnebotClient::download_media(const MediaRef& ref,
                                                            std::size_t max_bytes) const {
    std::string url = ref.url;
    std::string filename = ref.name;
    const auto& record_id = ref.file.empty() ? ref.file_id : ref.file;
    if (ref.type == SegmentType::kRecord && !record_id.empty() && !http_url_.empty()) {
        // SnowLuma 的 url 可能仍然指向 SILK，转好的音频放在 data.base64。
        const auto limit = max_bytes ? (std::min)(max_bytes, std::size_t{12 * 1024 * 1024})
                                     : 12 * 1024 * 1024;
        nlohmann::json req{{onebot_keys::kFile, record_id}, {onebot_keys::kOutFormat, "wav"}};
        std::vector<HttpHeader> headers{{"Content-Type", "application/json"}};
        if (!http_access_token_.empty())
            headers.push_back({"Authorization", "Bearer " + http_access_token_});
        const auto resp = http_request("POST", http_url_ + "/get_record", headers, req.dump(),
                                       15000, {limit * 2 + 8192, true});
        if (resp) {
            if (auto data = parse_action_data(*resp); data && data->is_object()) {
                auto encoded = json_field_str(*data, onebot_keys::kBase64);
                if (encoded.rfind("base64://", 0) == 0) encoded.erase(0, 9);
                if (!encoded.empty()) {
                    DWORD size = 0;
                    const auto length = static_cast<DWORD>(encoded.size());
                    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT;
                    if (!CryptStringToBinaryA(encoded.data(), length, flags, nullptr, &size,
                                              nullptr, nullptr) || size == 0 || size > limit)
                        return std::nullopt;
                    std::string bytes(size, '\0');
                    if (!CryptStringToBinaryA(encoded.data(), length, flags,
                                              reinterpret_cast<BYTE*>(bytes.data()), &size,
                                              nullptr, nullptr)) return std::nullopt;
                    bytes.resize(size);
                    return DownloadedMedia{std::move(bytes), "record.wav"};
                }
                auto converted = json_field_str(*data, onebot_keys::kUrl);
                if (converted.empty()) converted = json_field_str(*data, onebot_keys::kFile);
                if (converted.rfind("http://", 0) == 0 || converted.rfind("https://", 0) == 0) {
                    url = converted;
                    filename = "record.wav";
                }
            }
        }
    }
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
        url.clear();
        if (http_url_.empty()) return std::nullopt;
        nlohmann::json req;
        if (!ref.file.empty()) req[onebot_keys::kFile] = ref.file;
        if (!ref.file_id.empty()) req["file_id"] = ref.file_id;
        const auto resp = http_post_json(http_url_ + "/get_file", req.dump(), http_access_token_);
        if (resp) {
            const auto data = parse_action_data(*resp);
            if (data && data->is_object()) {
                url = json_field_str(*data, onebot_keys::kUrl);
                if (url.empty()) url = json_field_str(*data, onebot_keys::kFile);
                if (filename.empty()) filename = json_field_str(*data, "file_name");
            }
        }
        if ((url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) &&
            !ref.file.empty()) {
            nlohmann::json img_req;
            img_req[onebot_keys::kFile] = ref.file;
            const auto img_resp =
                http_post_json(http_url_ + "/get_image", img_req.dump(), http_access_token_);
            if (img_resp) {
                const auto data = parse_action_data(*img_resp);
                if (data && data->is_object()) {
                    url = json_field_str(*data, onebot_keys::kUrl);
                }
            }
        }
    }
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) return std::nullopt;

    const auto bytes = http_get_bytes(url, max_bytes);
    if (!bytes || bytes->empty()) return std::nullopt;
    if (max_bytes > 0 && bytes->size() > max_bytes) return std::nullopt;
    if (filename.empty()) {
        const std::size_t q = url.find_first_of("?#");
        const std::string base = q == std::string::npos ? url : url.substr(0, q);
        const std::size_t slash = base.find_last_of('/');
        filename = slash == std::string::npos ? std::string{"media.bin"}
                                              : base.substr(slash + 1);
    }
    return DownloadedMedia{*bytes, filename};
}

std::string OnebotClient::fetch_group_name(std::int64_t group_id) const {
    if (group_id <= 0 || http_url_.empty()) return {};
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(group_name_mutex_);
        const auto it = group_name_cache_.find(group_id);
        if (it != group_name_cache_.end() && it->second.expires > now) {
            return it->second.name;
        }
    }
    nlohmann::json req;
    req[onebot_keys::kGroupId] = group_id;
    const auto resp =
        http_post_json(http_url_ + "/get_group_info", req.dump(), http_access_token_);
    if (!resp) return {};
    const auto data = parse_action_data(*resp);
    if (!data || !data->is_object()) return {};
    const std::string name = json_field_str(*data, "group_name");
    if (!name.empty()) {
        std::lock_guard<std::mutex> lock(group_name_mutex_);
        group_name_cache_[group_id] = GroupNameCacheEntry{
            name, now + std::chrono::minutes(10)};
    }
    return name;
}

void OnebotClient::cleanup() {
    fail_pending("connection closed");
    std::lock_guard<std::mutex> guard(send_mutex_);
    if (websocket_) {
        WinHttpWebSocketShutdown(websocket_.get(), WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS,
                                 nullptr, 0);
        websocket_.reset();
    }
    connect_.reset();
    session_.reset();
}

}  // namespace qlume
