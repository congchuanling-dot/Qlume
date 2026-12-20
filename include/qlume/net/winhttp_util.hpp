#pragma once

#include <windows.h>
#include <winhttp.h>

namespace qlume {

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
