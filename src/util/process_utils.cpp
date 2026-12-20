#include "qlume/util/process_utils.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <thread>

#include "qlume/util/string_utils.hpp"

namespace qlume {

namespace {

// 按 Windows CreateProcess 规则给单个参数加引号
std::wstring quote_arg(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    if (arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            backslashes = 0;
            out.push_back(c);
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

std::wstring build_command_line(const std::string& exe, const std::vector<std::string>& args) {
    std::wstring line = quote_arg(to_wide(exe));
    for (const auto& a : args) {
        line += L" ";
        line += quote_arg(to_wide(a));
    }
    return line;
}

bool has_batch_extension(const std::string& exe) {
    const std::string lower = to_lower(exe);
    return ends_with(lower, ".cmd") || ends_with(lower, ".bat");
}

}  // namespace

ProcessResult run_process(const std::string& executable, const std::vector<std::string>& args,
                          int timeout_ms, std::size_t max_output_bytes) {
    ProcessResult result;
    if (executable.empty()) return result;
    if (timeout_ms <= 0) timeout_ms = 10000;
    if (max_output_bytes == 0) max_output_bytes = 64 * 1024;

    std::wstring cmdline = build_command_line(executable, args);
    // .cmd/.bat 需要经 cmd.exe 解释执行（仅用于受信任的配置路径）
    if (has_batch_extension(executable)) {
        cmdline = L"cmd.exe /d /s /c \"" + cmdline + L"\"";
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) return result;
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = nul != INVALID_HANDLE_VALUE ? nul : nullptr;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;

    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mutable_cmd(cmdline.begin(), cmdline.end());
    mutable_cmd.push_back(L'\0');
    const BOOL ok = CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(write_pipe);
    if (nul != INVALID_HANDLE_VALUE && nul != nullptr) CloseHandle(nul);
    if (!ok) {
        CloseHandle(read_pipe);
        return result;
    }
    result.started = true;

    const auto started = std::chrono::steady_clock::now();
    char buf[4096];
    bool process_done = false;
    while (true) {
        DWORD avail = 0;
        if (PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            const DWORD want = (std::min)(static_cast<DWORD>(sizeof(buf)), avail);
            DWORD got = 0;
            if (!ReadFile(read_pipe, buf, want, &got, nullptr) || got == 0) break;
            const std::size_t room =
                result.output.size() < max_output_bytes ? max_output_bytes - result.output.size() : 0;
            if (got > room) {
                result.output.append(buf, room);
                result.output_truncated = true;
                TerminateProcess(pi.hProcess, 1);
                break;
            }
            result.output.append(buf, got);
            continue;
        }
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
            process_done = true;
            // 进程退出后把管道剩余内容读完
            if (!PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) break;
            continue;
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - started)
                                 .count();
        if (elapsed > timeout_ms) {
            result.timed_out = true;
            TerminateProcess(pi.hProcess, 1);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    WaitForSingleObject(pi.hProcess, 1000);
    DWORD exit_code = 0;
    if (GetExitCodeProcess(pi.hProcess, &exit_code)) {
        result.exit_code = static_cast<int>(exit_code);
    }
    if (process_done && !result.timed_out) {
        // 保持真实退出码
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(read_pipe);
    return result;
}

}  // namespace qlume
