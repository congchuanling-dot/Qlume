#pragma once

#include <map>
#include <string>

#include <nlohmann/json.hpp>

#include "qlume/core/activity.hpp"

namespace qlume {

class ToolRegistry;

// 明确的日历表达由本机解析。不能推断的条件不交给普通创建路径。
std::optional<Reminder> calendar_request(const std::string& input, std::int64_t now);
std::int64_t next_occurrence(const Reminder& job, std::int64_t now);
std::string describe_rule(const JobRule& rule);
std::optional<Reminder> care_event(const std::string& text, std::int64_t now);

// 两次判断的原文可以长短不同，但必须指向本条输入的同一部分。
bool confirms_reminder(const std::string& input, const std::string& clause,
                       const std::string& source);

// 每轮独立。模型负责理解自然语言，用户身份、作用域和时间校验只由程序决定。
class ReminderTurn {
public:
    ReminderTurn(ActivityStore& store, Scope scope, std::string input);

    std::string execute(const nlohmann::json& args, std::int64_t now);
    bool awaiting_details() const { return awaiting_; }
    const std::string& fallback() const { return fallback_; }

private:
    std::string finish(const std::string& result, const std::string& fallback, bool ask = false);
    std::string list();

    ActivityStore& store_;
    Scope scope_;
    const std::string input_;
    std::map<std::int64_t, Reminder> listed_;
    std::string result_, fallback_;
    bool awaiting_ = false;
};

inline constexpr char kReminderTool[] = "manage_reminder";
void register_reminder_tool(ToolRegistry& registry);
std::string format_notification(const Reminder& job);

}  // namespace qlume
