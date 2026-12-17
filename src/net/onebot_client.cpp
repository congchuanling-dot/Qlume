#include "qlume/net/onebot_client.hpp"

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

}  // namespace

OnebotClient::OnebotClient(std::string ws_url, std::string access_token)
    : ws_url_(std::move(ws_url)), access_token_(std::move(access_token)) {}

OnebotClient::~OnebotClient() {
    stop();
}

void OnebotClient::set_message_callback(MessageCallback cb) {
    on_message_ = std::move(cb);
}

void OnebotClient::run() {
    if (!connect_ws()) {
        std::cout << "[onebot] 连接失败\n";
        return;
    }
    std::cout << "[onebot] 已连接\n";

    running_ = true;
    recv_thread_ = std::thread([this] { receive_loop(); });

    std::unique_lock<std::mutex> lock(stop_mutex_);
    stop_cv_.wait(lock, [this] { return stop_requested_; });

    cleanup();
}

void OnebotClient::stop() {
    running_ = false;
    if (websocket_) {
        WinHttpWebSocketClose(websocket_.get(), WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
    }
    {
        std::lock_guard<std::mutex> lock(stop_mutex_);
        stop_requested_ = true;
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
            if (running_) {
                std::cout << "[onebot] 连接断开\n";
            }
            break;
        }
        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE && on_message_) {
            on_message_(std::string(buf.data(), bytes_read));
        }
    }
}

void OnebotClient::send_private_msg(std::int64_t user_id, const std::string& text) {
    nlohmann::json j;
    j["action"] = "send_private_msg";
    j["params"]["user_id"] = user_id;
    j["params"]["message"] = text;
    send_raw(j.dump());
}

void OnebotClient::send_group_msg(std::int64_t group_id, const std::string& text) {
    nlohmann::json j;
    j["action"] = "send_group_msg";
    j["params"]["group_id"] = group_id;
    j["params"]["message"] = text;
    send_raw(j.dump());
}

void OnebotClient::send_raw(const std::string& text) {
    std::lock_guard<std::mutex> lock(send_mutex_);
    if (!websocket_) return;
    WinHttpWebSocketSend(websocket_.get(), WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                         const_cast<char*>(text.data()), static_cast<DWORD>(text.size()));
}

void OnebotClient::cleanup() {
    if (recv_thread_.joinable()) {
        recv_thread_.join();
    }
    if (websocket_) {
        WinHttpWebSocketShutdown(websocket_.get(), WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS,
                                 nullptr, 0);
        websocket_.reset();
    }
    connect_.reset();
    session_.reset();
}

}  // namespace qlume
