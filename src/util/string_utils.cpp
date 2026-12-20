#include "qlume/util/string_utils.hpp"

#include <cctype>

#include <windows.h>

namespace qlume {

namespace {

// 判断 text[pos] 是否是可断句标点的起点，返回其占用字节数（0 表示不是）
std::size_t punct_len(const std::string& text, std::size_t pos) {
    if (pos >= text.size()) return 0;
    const unsigned char c = static_cast<unsigned char>(text[pos]);
    if (c == '\n' || c == ' ' || c == '!' || c == '?' || c == ';' ||
        c == ':' || c == ',' || c == '.') {
        return 1;
    }
    // 中文标点（UTF-8 三字节）：。！？；，、
    static const char* kZh[] = {
        "\xE3\x80\x82", "\xEF\xBC\x81", "\xEF\xBC\x9F",
        "\xEF\xBC\x9B", "\xEF\xBC\x8C", "\xE3\x80\x81",
    };
    if (pos + 3 <= text.size()) {
        for (const char* p : kZh) {
            if (text.compare(pos, 3, p, 3) == 0) return 3;
        }
    }
    return 0;
}

}  // namespace

std::string trim_whitespace(std::string_view text) {
    std::size_t b = 0;
    std::size_t e = text.size();
    while (b < e && std::isspace(static_cast<unsigned char>(text[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(text[e - 1]))) --e;
    return std::string(text.substr(b, e - b));
}

std::string trim_chars(std::string_view text, std::string_view chars) {
    std::size_t b = 0;
    std::size_t e = text.size();
    while (b < e && chars.find(text[b]) != std::string_view::npos) ++b;
    while (e > b && chars.find(text[e - 1]) != std::string_view::npos) --e;
    return std::string(text.substr(b, e - b));
}

std::string truncate_utf8_tail(const std::string& text, int max_bytes) {
    if (max_bytes <= 0 || static_cast<int>(text.size()) <= max_bytes) return text;
    std::size_t start = text.size() - static_cast<std::size_t>(max_bytes);
    while (start < text.size() &&
           (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80) {
        ++start;
    }
    return text.substr(start);
}

std::string to_lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() &&
           text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::size_t count_occurrences(std::string_view text, std::string_view needle) {
    if (needle.empty()) return 0;
    std::size_t n = 0;
    std::size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string_view::npos) {
        ++n;
        pos += needle.size();
    }
    return n;
}

std::vector<std::string> split_text_by_limit(const std::string& text, int limit) {
    std::vector<std::string> parts;
    if (limit <= 0) {
        if (!text.empty()) parts.push_back(text);
        return parts;
    }
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t remaining = text.size() - start;
        if (remaining <= static_cast<std::size_t>(limit)) {
            parts.push_back(text.substr(start));
            break;
        }
        const std::size_t max_cut = start + static_cast<std::size_t>(limit);
        std::size_t cut = std::string::npos;
        std::size_t plen = 0;
        for (std::size_t pos = max_cut; pos > start; --pos) {
            plen = punct_len(text, pos);
            if (plen > 0) {
                cut = pos;
                break;
            }
        }
        if (cut == std::string::npos) {
            cut = max_cut;
            while (cut > start && (static_cast<unsigned char>(text[cut]) & 0xC0u) == 0x80u) {
                --cut;
            }
            plen = 0;
        }
        parts.push_back(text.substr(start, cut - start + plen));
        start = cut + plen;
    }
    return parts;
}

std::wstring to_wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                                      nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string base64_encode(const std::string& data) {
    static const char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    std::size_t i = 0;
    while (i + 3 <= data.size()) {
        const unsigned int n = (static_cast<unsigned char>(data[i]) << 16) |
                               (static_cast<unsigned char>(data[i + 1]) << 8) |
                               static_cast<unsigned char>(data[i + 2]);
        out.push_back(kTable[(n >> 18) & 0x3F]);
        out.push_back(kTable[(n >> 12) & 0x3F]);
        out.push_back(kTable[(n >> 6) & 0x3F]);
        out.push_back(kTable[n & 0x3F]);
        i += 3;
    }
    const std::size_t rem = data.size() - i;
    if (rem == 1) {
        const unsigned int n = static_cast<unsigned char>(data[i]) << 16;
        out.push_back(kTable[(n >> 18) & 0x3F]);
        out.push_back(kTable[(n >> 12) & 0x3F]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2) {
        const unsigned int n = (static_cast<unsigned char>(data[i]) << 16) |
                               (static_cast<unsigned char>(data[i + 1]) << 8);
        out.push_back(kTable[(n >> 18) & 0x3F]);
        out.push_back(kTable[(n >> 12) & 0x3F]);
        out.push_back(kTable[(n >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

}  // namespace qlume
