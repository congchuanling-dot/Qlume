#include "qlume/tools/group_history_tool.hpp"

#include <algorithm>
#include <string>

#include "qlume/core/onebot.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/time_utils.hpp"

namespace qlume {

void register_group_history_tool(ToolRegistry& registry, const GroupStore& store,
                                 const std::vector<std::int64_t>& ignored) {
    ToolSpec spec;
    spec.name = "search_group_history";
    spec.parallel_read = true;
    spec.allow_guest = true;   // 只读且按当前群作用域查询，允许普通群友使用
    spec.description =
        "搜索当前 QQ 群的历史消息，按时间倒序返回（最新在前）。"
        "仅在群聊中可用；回答时结合消息时间、发送者和身份说明。";
    spec.parameters = {
        {"type", "object"},
        {"properties",
         {{search_keys::kQuery,
           {{"type", "string"}, {"description", "搜索关键词（按消息内容匹配）"}}},
          {search_keys::kUserId,
           {{"type", "integer"}, {"description", "可选：只看某个 QQ 号的消息"}}},
          {search_keys::kDays,
           {{"type", "integer"}, {"minimum", 0}, {"maximum", 30},
            {"description", "可选：最近多少天内的消息，0 表示不限时间"}}},
          {search_keys::kLimit,
           {{"type", "integer"}, {"minimum", 1}, {"maximum", 20},
            {"description", "返回条数上限，默认 10"}}}}},
        {"required", nlohmann::json::array({search_keys::kQuery})},
    };

    registry.register_tool(spec, [&store, ignored](const nlohmann::json& args,
                                          const ToolContext& ctx) -> std::string {
        if (ctx.group_id <= 0) return "search_group_history 只能在群聊中使用";
        const std::string query = json_field_str(args, search_keys::kQuery);
        if (query.empty()) return "search_group_history 缺少 query 参数";
        int limit = 10;
        const auto limit_it = args.find(search_keys::kLimit);
        if (limit_it != args.end() && limit_it->is_number_integer()) {
            limit = limit_it->get<int>();
        }
        limit = (std::max)(1, (std::min)(limit, 20));
        std::int64_t user_id = json_field_i64(args, search_keys::kUserId);
        if (user_id < 0) user_id = 0;
        int days = 0;
        const auto days_it = args.find(search_keys::kDays);
        if (days_it != args.end() && days_it->is_number_integer()) {
            days = days_it->get<int>();
        }
        days = (std::max)(0, (std::min)(days, 30));
        const std::int64_t since = days > 0 ? now_epoch_seconds() - days * 86400 : 0;

        auto messages =
            store.search_messages(ctx.group_id, query, user_id, since, limit);
        messages.erase(std::remove_if(messages.begin(), messages.end(), [&](const auto& m) {
            return std::find(ignored.begin(), ignored.end(), m.user_id) != ignored.end();
        }), messages.end());
        if (messages.empty()) return "没有在当前群历史中找到匹配「" + query + "」的消息。";
        std::string out = "群历史消息搜索「" + query + "」（共 " +
                          std::to_string(messages.size()) + " 条，最新在前）：\n";
        for (const auto& m : messages) out += format_group_message_line(m) + "\n";
        return out;
    });
}

}  // namespace qlume
