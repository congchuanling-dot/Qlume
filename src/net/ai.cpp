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

}  // namespace

AiClient::AiClient(std::string api_base, std::string api_key, std::string model)
    : api_base_(std::move(api_base)), api_key_(std::move(api_key)), model_(std::move(model)) {}

std::optional<std::string> AiClient::chat(const std::vector<ChatMessage>& messages) const {
    nlohmann::json body;
    body["model"] = model_;
    for (const auto& m : messages) {
        body["messages"].push_back({{"role", role_to_string(m.role)}, {"content", m.content}});
    }
    const std::string payload = body.dump();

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

}  // namespace qlume
