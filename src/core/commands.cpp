#include "qlume/core/commands.hpp"

#include <charconv>

#include "qlume/util/string_utils.hpp"
#include "qlume/util/time_utils.hpp"

namespace qlume {
namespace {

Command split_arg(const std::string& value) {
    const auto pos = value.find_first_of(" \r\n\t");
    return {value.substr(0, pos), pos == std::string::npos ? "" : trim_whitespace(value.substr(pos))};
}

std::int64_t positive(const std::string& text) {
    std::int64_t n = 0;
    auto end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, n);
    return result.ec == std::errc{} && result.ptr == end && n > 0 ? n : -1;
}

std::int64_t record_id(const std::string& text) {
    return positive(text.rfind("#", 0) == 0 ? text.substr(1) : text);
}

std::int64_t duration(const std::string& text) {
    const auto pos = text.find_first_not_of("0123456789");
    if (!pos || pos == std::string::npos) return -1;
    const auto n = positive(text.substr(0, pos));
    if (n <= 0 || n > 2592000) return -1;
    const auto suffix = text.substr(pos);
    if (suffix == "s" || suffix == "秒") return n;
    if (suffix == "m" || suffix == "分钟" || suffix == "分") return n * 60;
    if (suffix == "h" || suffix == "小时") return n * 3600;
    if (suffix == "d" || suffix == "天") return n * 86400;
    return -1;
}

}  // namespace

Command parse_command(const std::string& text) {
    const auto t = trim_whitespace(text);
    if (t.empty()) return {};
    if (t.front() == '/') return split_arg(t);
    const std::string marker = "后提醒我";
    const auto pos = t.find(marker);
    if (pos < 24 && duration(t.substr(0, pos)) > 0)
        return {"/提醒", t.substr(0, pos) + " " + trim_whitespace(t.substr(pos + marker.size()))};
    return {};
}

std::optional<std::string> local_command(const Command& cmd, const SessionKey& key,
                                        Scope scope, MemoryManager& memory, ActivityStore& db,
                                        std::int64_t now, const std::set<std::string>& paused) {
    const auto& [name, args] = cmd;
    if (name.empty()) return std::nullopt;
    const auto display = key.topic.empty() ? "默认" : key.topic;
    if (name == "/帮助") return
        "/停止 · /重来 问题 · /规划 目标 · /主题 名称 · /主题 默认 · /风格 简洁\n"
        "/记住 内容 · /记忆 · /纠正 编号 新内容 · /忘记 编号\n"
        "/提醒 10m 内容 · /任务 · /取消 编号 · /总结 50\n"
        "私聊可用 /收藏 内容 · /知识 关键词 · /删除知识 编号\n"
        "可选服务 /语音 问题 · /朗读 内容 · /画图 描述 · /mcp 问题";
    if (name == "/风格") {
        if (!args.empty() && !db.set_style(scope, args)) return "可选 默认、简洁、详细、轻松。";
        return "本会话回复风格为「" + db.style(scope) + "」。";
    }
    if (name == "/主题") {
        if (args.empty()) {
            std::string out = "当前主题「" + display + "」\n可切换到 默认";
            for (const auto& topic : db.topics(scope)) out += "、" + topic;
            return out;
        }
        if (!db.switch_topic(scope, args == "默认" ? "" : args))
            return "主题最多 24 个，名称限 60 字节，不能含 # 或换行。";
        return "已切换到「" + args + "」。";
    }
    const auto fact_scope = MemoryManager::fact_scope(key);
    if (name == "/记忆") {
        auto facts = memory.snapshot(scope.user, fact_scope);
        if (facts.empty()) return "当前主题还没有长期记忆。";
        const auto offset = args.empty() ? 1 : positive(args);
        if (offset < 1 || offset > 20000) return "页码无效。";
        const auto start = static_cast<std::size_t>(offset - 1) * 10;
        if (start >= facts.size()) return "本页没有记忆。";
        std::string out = "「" + display + "」记忆";
        for (auto i = start; i < facts.size() && i < start + 10; ++i) {
            const auto& f = facts[facts.size() - i - 1];
            out += "\n#" + std::to_string(f.id) + " " + tail_chars(f.content, 120);
        }
        if (start + 10 < facts.size()) out += "\n下一页 /记忆 " + std::to_string(offset + 1);
        return out;
    }
    if (name == "/记住" || name == "/纠正" || name == "/忘记") {
        const auto arg = split_arg(args);
        const auto id = name == "/记住" ? 0 : record_id(arg.name);
        const auto content = name == "/记住" ? args : arg.args;
        if (id < 0 || (name == "/忘记") != content.empty())
            return "格式为 /记住 内容、/纠正 编号 新内容 或 /忘记 编号。";
        if (!memory.edit_fact(scope.user, fact_scope, id, content))
            return "没有对应的记忆，或内容超过上限。";
        return content.empty() ? "已删除这条长期记忆。" : "已记住，自动整理不会覆盖这条记忆。";
    }
    if (name == "/收藏" || name == "/知识" || name == "/删除知识") {
        if (scope.group) return "个人知识库只在私聊可用。";
        if (name == "/删除知识")
            return db.delete_note(scope.user, record_id(args)) ? "已删除。" : "未找到这条知识。";
        if (paused.count("knowledge")) return "知识库已暂停。";
        if (name == "/收藏") return db.save_note(scope.user, args) ? "已存入个人知识库。"
            : "内容为空、重复或达到上限（每条 6000 字节，每人 200 条）。";
        if (args.rfind("#", 0) == 0) {
            const auto id = record_id(args);
            for (const auto& note : db.notes(scope.user, "", 200)) {
                if (note.id == id) return note.text;
            }
            return "没有匹配的个人知识。";
        }
        std::string out;
        for (const auto& note : db.notes(scope.user, args, 8)) {
            const auto parts = split_text_by_limit(note.text, 360);
            if (!parts.empty()) out += "#" + std::to_string(note.id) + " " + parts.front() +
                                       (parts.size() > 1 ? "…" : "") + "\n";
        }
        return out.empty() ? "没有匹配的个人知识。" : trim_whitespace(out);
    }
    if (name == "/提醒") {
        if (paused.count("reminders")) return "定时提醒已暂停。";
        auto arg = split_arg(args);
        auto delay = duration(arg.name);
        if (delay < 1 || delay > 30 * 86400 || arg.args.empty())
            return "例如 /提醒 10m 取快递，支持秒、分钟、小时和天，最长 30 天。";
        const auto id = db.schedule(scope, now + delay, arg.args);
        if (!id) return "每人最多 20 个待办，每条限 600 字节。";
        return "已安排 #" + std::to_string(id) + "，将在 " + format_local_time(now + delay) + " 提醒。";
    }
    if (name == "/取消")
        return db.cancel(scope, record_id(args)) ? "已取消。" : "未找到可取消的任务。";
    if (name == "/任务") {
        std::string out;
        for (const auto& task : db.pending(scope)) {
            out += "#" + std::to_string(task.id) + " " + format_local_time(task.due) + " " +
                   tail_chars(task.text, 48) + "\n";
        }
        return out.empty() ? "没有待办。" : trim_whitespace(out);
    }
    return std::nullopt;
}

}  // namespace qlume
