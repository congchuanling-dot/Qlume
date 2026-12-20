#include "qlume/util/validation_utils.hpp"

#include <string>

#include "qlume/util/string_utils.hpp"

namespace qlume {

bool is_likely_incomplete(std::string_view text) {
    const std::string t = trim_whitespace(text);
    if (t.empty()) return true;

    // 1) 括号/引号未闭合：常见于“（补充说明”“【重点”等没打完的输入
    struct Pair {
        const char* open;
        const char* close;
    };
    static const Pair kPairs[] = {
        {"(", ")"},
        {"[", "]"},
        {"{", "}"},
        {"（", "）"},
        {"【", "】"},
        {"「", "」"},
        {"『", "』"},
        {"《", "》"},
        {"“", "”"},
    };
    for (const auto& p : kPairs) {
        if (count_occurrences(t, p.open) > count_occurrences(t, p.close)) return true;
    }

    // 2) 结尾是明显的未完标点（句号/问号/感叹号/省略号不算）
    static const char* kIncompleteEndings[] = {
        "，", ",", "、", "：", ":", "；", ";", "—", "——", "-", "…", "...",
        "（", "(", "【", "[", "「", "『", "《", "“", "{",
    };
    for (const char* ending : kIncompleteEndings) {
        if (ends_with(t, ending)) return true;
    }

    // 3) 结尾是承接词，通常后面还有话
    static const char* kContinuationWords[] = {
        "然后", "还有", "而且", "但是", "不过", "因为", "所以", "就是", "接着",
        "另外", "以及", "或者", "比如", "例如", "如果", "虽然", "并且", "同时",
        "顺便", "帮我", "麻烦", "请帮我", "再帮我", "想问", "我想问", "还有就是",
        "另外就是", "或者说",
    };
    for (const char* word : kContinuationWords) {
        if (ends_with(t, word)) return true;
    }

    return false;
}

}  // namespace qlume
