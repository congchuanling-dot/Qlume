#include "qlume/core/intent.hpp"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <string_view>

#include "qlume/util/string_utils.hpp"

namespace qlume {
namespace {

bool begins(const std::string& s, std::initializer_list<const char*> words) {
    for (auto word : words) if (s.rfind(word, 0) == 0) return true;
    return false;
}

bool contains(const std::string& s, std::initializer_list<const char*> words) {
    for (auto word : words) if (s.find(word) != std::string::npos) return true;
    return false;
}

std::string normalize(const std::string& text) {
    auto s = to_lower(trim_whitespace(text));
    for (;;) {
        const auto n = s.size();
        for (std::string_view end : {"。", "！", "？", "?", "!", ".", " ", "~", "～"}) {
            if (ends_with(s, end)) s.resize(s.size() - end.size());
        }
        if (s.size() == n) return s;
    }
}

}  // namespace

bool simple_greeting(const std::string& text) {
    if (text.size() > 48) return false;
    const auto s = normalize(text);
    for (auto word : {"你好", "你好呀", "嗨", "早安", "在吗", "在嘛", "晚安", "早上好",
                      "谢谢", "谢啦", "晚上好", "下午好", "哈喽", "hi", "hello"})
        if (s == word) return true;
    return false;
}

Intervention intervention(const std::string& text) {
    const auto s = normalize(text);
    for (const auto word : {"停", "停止", "别回了", "不用回了", "先停一下", "别说了",
                            "取消回答", "停止生成", "停一下", "不用回答了"}) {
        if (s == word) return Intervention::kStop;
    }
    // 仅旧模式使用改口前缀，统一全角与半角标点。
    auto normalized = s;
    if (const auto comma = normalized.find(','); comma != std::string::npos)
        normalized.replace(comma, 1, "，");
    if (begins(normalized, {"重来，", "算了，改成", "不对，我是说", "打断一下，", "重来一下，"}))
        return Intervention::kReplace;
    return Intervention::kNone;
}

bool natural_followup(const std::string& text) {
    if (text.size() > 144) return false;
    const auto s = normalize(text);
    for (const auto word : {"继续", "然后呢", "为什么", "展开说说", "比如呢", "详细点",
                            "再举个例子", "有例子吗", "怎么做", "还有呢", "换一个",
                            "啥意思", "说人话", "说简单点", "具体呢", "出处呢", "靠谱吗"}) {
        if (s == word) return true;
    }
    if (begins(s, {"刚才你说", "你上面说", "再解释一下", "能展开讲", "接着说", "换个说法",
                   "你刚说", "举个例子", "那如果", "那这个怎么", "那为什么", "为什么这么"}))
        return true;
    return begins(s, {"那", "这个", "上一个", "第二个", "刚才那个", "还有别的"}) &&
           (ends_with(s, "呢") || ends_with(s, "吗") || ends_with(s, "怎么办"));
}

ChatRequest understand_request(const std::string& text, bool group) {
    const auto t = trim_whitespace(text);
    if (t.empty() || t.front() == '/') return {};
    auto s = normalize(t);
    for (std::string_view prefix : {"麻烦你", "请你", "麻烦", "请", "能不能", "可以"}) {
        if (s.rfind(prefix, 0) == 0) {
            s = trim_whitespace(s.substr(prefix.size()));
            break;
        }
    }
    for (std::string_view verb : {"帮我", "帮忙", "给我"}) {
        if (s.rfind(verb, 0) == 0) {
            s = trim_whitespace(s.substr(verb.size()));
            break;
        }
    }
    if (begins(s, {"不要", "别", "不用", "不想", "不需要"})) return {};
    if (group && s.size() <= 240) {
        const bool explicit_summary = begins(s, {"总结", "概括", "回顾", "整理", "汇总", "归纳", "梳理"}) &&
            contains(s, {"群聊", "聊天记录", "群消息", "群里", "群内", "群的消息", "聊天消息", "刚才聊", "刚刚聊",
                         "大家聊", "条消息", "条发言", "条聊天"});
        if (explicit_summary || begins(s, {"群聊总结", "群里刚才聊", "刚才群里聊", "群里都聊",
                                            "群里最近聊", "群里在聊", "群里刚刚聊", "大家刚才聊",
                                            "今天群里聊", "群里今天聊", "群里都在聊"})) {
            std::string count;
            const auto pos = s.find("条");
            if (pos != std::string::npos) {
                auto end = pos;
                while (end && s[end - 1] == ' ') --end;
                auto start = end;
                while (start && s[start - 1] >= '0' && s[start - 1] <= '9') --start;
                count = s.substr(start, end - start);
            }
            return {ChatIntent::kDigest, count};
        }
    }
    // 只有用户主动要求才走额外的服务。保留原始大小写和标点。
    auto argument = [&](std::string_view marker) {
        const auto pos = to_lower(t).find(marker);
        if (pos == std::string::npos) return std::string{};
        auto arg = trim_whitespace(t.substr(pos + marker.size()));
        for (std::string_view delim : {"，", "：", ",", ":"}) {
            if (arg.rfind(delim, 0) == 0) return trim_whitespace(arg.substr(delim.size()));
        }
        return arg;
    };
    for (std::string_view phrase : {"画一张", "画一幅", "生成一张图片", "画张"}) {
        if (s.rfind(phrase, 0) == 0) return {ChatIntent::kDraw, argument(phrase)};
    }
    if (begins(s, {"用mcp ", "用 mcp ", "调用mcp ", "调用 mcp "}))
        return {ChatIntent::kMcp, argument("mcp")};
    if (begins(s, {"规划一下", "做个计划", "制定计划", "制定一个计划", "分步规划"}))
        return {ChatIntent::kPlan, t};
    return {};
}

TurnPlan plan_turn(const std::string& text, bool images, bool group, bool has_history) {
    TurnPlan p;
    const auto s = normalize(text);
    p.guidance = group ? "群回复会自动提及提问者，不要手写 @昵称 或账号，避免替别人发言。先给重点，默认简短。"
                       : "像熟人聊天一样直接回应，沿用用户的称呼和语气，不必每次寒暄或反问。";
    const bool followup = natural_followup(text);
    if (followup) {
        p.guidance += has_history ? "这是追问，先从上一轮还原指代，延续话题，只补充新信息。"
                                  : "若缺少指代对象，问一个必要的澄清问题。";
    }
    if (contains(s, {"好累", "难受", "不开心", "烦死", "很焦虑", "压力好大", "想哭"}))
        p.guidance += "先接住对方的感受，别急着给一长串建议。";
    p.verify = !images && begins(s, {"帮我查证", "核实一下", "请核实", "查证一下", "交叉验证", "联网核实"});
    if (p.verify)
        p.guidance += "先明确待核实的说法，检查来源、原文、日期和独立性。若证据冲突或单一，明确说明。结论逐条标明来源编号。";
    else if (contains(s, {"对比", "比较", "分别查", "规划", "分析", "排查"}))
        p.guidance += "把问题分解为可独立验证的子问题。同轮并发请求独立的只读工具，依赖前一步结果的查询放到下一轮。最后按相同标准比较，标明不确定项。";
    if (images) p.route = Route::kVision;
    else if (!followup && !p.verify && s.size() <= 42 &&
             (s == "hello" || s == "hi" || begins(s, {"你好", "早安", "晚安", "早上好", "在吗", "谢谢", "哈哈", "嗨", "讲个笑话", "晚上好"})) &&
             !contains(s, {"查", "搜", "帮", "怎么", "代码", "分析", "http", "今天", "最新", "价格", "?"})) {
        p.small_talk = true;
        p.route = Route::kFast;
    }
    return p;
}

TextVector vectorize(const std::string& text) {
    auto s = to_lower(text);
    for (const auto& [from, to] : {
             std::pair{"爱好", "喜欢"}, {"喜爱", "喜欢"}, {"偏好", "喜欢"},
             {"住址", "住在"}, {"故乡", "老家"}, {"生日", "出生日期"},
             {"笔记本电脑", "电脑"}, {"计算机", "电脑"}, {"工作单位", "公司"},
             {"口味", "饮食"}, {"食物", "饮食"}, {"联系方式", "电话"}}) {
        for (auto pos = s.find(from); pos != std::string::npos;
             pos = s.find(from, pos + std::char_traits<char>::length(to))) {
            s.replace(pos, std::char_traits<char>::length(from), to);
        }
    }
    TextVector v;
    std::string prev;
    for (std::size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        const auto start = i;
        if (c < 128 && std::isalnum(c)) {
            while (i < s.size() && std::isalnum(static_cast<unsigned char>(s[i]))) ++i;
        } else {
            i += (std::max)(std::size_t{1}, utf8_char_bytes(c));
            if (c < 128) {
                prev.clear();
                continue;
            }
        }
        const auto word = s.substr(start, i - start);
        if (std::string_view("，。！？、：；的了我你他吗呢啊是在").find(word) != std::string_view::npos) {
            prev.clear();
            continue;
        }
        v[word] += c < 128 ? 2.0 : 1.0;
        if (!prev.empty()) v[prev + "/" + word] += 1.8;
        prev = word;
    }
    double norm = 0;
    for (const auto& e : v) norm += e.second * e.second;
    norm = std::sqrt(norm);
    for (auto& e : v) e.second /= norm;
    return v;
}

double cosine(const TextVector& a, const TextVector& b) {
    if (a.size() > b.size()) return cosine(b, a);
    double score = 0;
    for (const auto& [key, weight] : a) {
        const auto it = b.find(key);
        if (it != b.end()) score += weight * it->second;
    }
    return score;
}

}  // namespace qlume
