#pragma once

#include <string>

#include <windows.h>
#include <winhttp.h>

namespace qlume {

// UTF-8 std::string → 宽字符（WinHTTP 使用宽字符 API）
inline std::wstring to_wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                                      nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// RAII 封装 WinHTTP 句柄：析构时自动关闭，避免手动 CloseHandle 遗漏
class WinHandle {
public:
    WinHandle() = default;
    explicit WinHandle(HINTERNET h) : handle_(h) {}
    ~WinHandle() { reset(); }

    WinHandle(const WinHandle&) = delete;
    WinHandle& operator=(const WinHandle&) = delete;

    void reset(HINTERNET h = nullptr) {
        if (handle_ != nullptr) WinHttpCloseHandle(handle_);
        handle_ = h;
    }

    HINTERNET get() const { return handle_; }
    explicit operator bool() const { return handle_ != nullptr; }

private:
    HINTERNET handle_ = nullptr;
};

}  // namespace qlume
