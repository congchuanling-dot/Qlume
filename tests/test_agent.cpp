#include <cassert>
#include <stdexcept>
#include <string>
#include <vector>

#include "qlume/core/agent.hpp"

int main() {
    using namespace qlume;

    // ---- ToolRegistry：注册 / 参数解析 / 错误处理 ----
    {
        ToolRegistry reg;
        assert(reg.empty());
        ToolSpec spec;
        spec.name = "echo_tool";
        spec.description = "返回参数 value";
        spec.parameters = {{"type", "object"}};
        reg.register_tool(spec, [](const nlohmann::json& args,
                                   const ToolContext&) -> std::string {
            return "value=" + args.value("value", std::string{});
        });
        assert(!reg.empty());
        assert(reg.specs().size() == 1);
        assert(reg.execute("echo_tool", R"({"value":"abc"})") == "value=abc");
        // 空参数按空对象处理
        assert(reg.execute("echo_tool", "") == "value=");
        // 非法 JSON / 非对象参数 / 未知工具都返回错误字符串而不是抛异常
        assert(reg.execute("echo_tool", "{bad").find("失败") != std::string::npos);
        assert(reg.execute("echo_tool", "[1,2]").find("对象") != std::string::npos);
        assert(reg.execute("not_exist", "{}").find("不存在") != std::string::npos);

        // 同名工具覆盖，不重复出现在 specs
        spec.description = "new desc";
        reg.register_tool(spec, [](const nlohmann::json&,
                                   const ToolContext&) -> std::string { return "v2"; });
        assert(reg.specs().size() == 1);
        assert(reg.specs()[0].description == "new desc");
        assert(reg.execute("echo_tool", "{}") == "v2");

        // 工具抛异常被捕获为错误文本
        ToolSpec bad;
        bad.name = "bad";
        reg.register_tool(bad, [](const nlohmann::json&, const ToolContext&) -> std::string {
            throw std::runtime_error("boom");
        });
        assert(reg.execute("bad", "{}").find("boom") != std::string::npos);
    }

    // ---- Agent 循环：工具调用 → tool 消息 → 最终文本 ----
    {
        ToolRegistry reg;
        ToolSpec spec;
        spec.name = "add";
        spec.description = "加法";
        reg.register_tool(spec, [](const nlohmann::json& args,
                                   const ToolContext&) -> std::string {
            return std::to_string(args.value("a", 0) + args.value("b", 0));
        });

        int calls = 0;
        std::vector<ChatMessage> seen;
        const CompletionFn complete = [&](const std::vector<ChatMessage>& msgs,
                                          const std::vector<ToolSpec>& tools)
            -> std::optional<ChatMessage> {
            ++calls;
            assert(tools.size() == 1 && tools[0].name == "add");
            seen = msgs;
            ChatMessage reply;
            reply.role = Role::kAssistant;
            if (calls == 1) {
                ToolCall call;
                call.id = "call_1";
                call.name = "add";
                call.arguments = R"({"a":2,"b":3})";
                reply.tool_calls.push_back(call);
                return reply;
            }
            reply.content = "结果是 5";
            return reply;
        };

        std::vector<ChatMessage> initial;
        ChatMessage user;
        user.role = Role::kUser;
        user.content = "2+3=?";
        initial.push_back(user);

        const auto answer = run_agent_loop(reg, initial, complete, 4);
        assert(answer.has_value() && *answer == "结果是 5");
        assert(calls == 2);
        assert(seen.size() == 3);   // user + assistant(tool_calls) + tool
        assert(seen[1].role == Role::kAssistant && seen[1].tool_calls.size() == 1);
        assert(seen[2].role == Role::kTool);
        assert(seen[2].tool_call_id == "call_1");
        assert(seen[2].content == "5");
    }

    // ---- Agent 循环：直接文本回复，不执行工具 ----
    {
        ToolRegistry reg;
        int calls = 0;
        const CompletionFn complete = [&](const std::vector<ChatMessage>&,
                                          const std::vector<ToolSpec>&)
            -> std::optional<ChatMessage> {
            ++calls;
            ChatMessage reply;
            reply.role = Role::kAssistant;
            reply.content = "直接回答";
            return reply;
        };
        const auto answer = run_agent_loop(reg, {}, complete, 4);
        assert(answer.has_value() && *answer == "直接回答");
        assert(calls == 1);
    }

    // ---- Agent 循环：达到最大轮数仍未收敛返回 nullopt ----
    {
        ToolRegistry reg;
        ToolSpec spec;
        spec.name = "loop";
        reg.register_tool(spec, [](const nlohmann::json&,
                                   const ToolContext&) -> std::string { return "x"; });
        int calls = 0;
        const CompletionFn complete = [&](const std::vector<ChatMessage>&,
                                          const std::vector<ToolSpec>&)
            -> std::optional<ChatMessage> {
            ++calls;
            ChatMessage reply;
            reply.role = Role::kAssistant;
            ToolCall call;
            call.id = "c" + std::to_string(calls);
            call.name = "loop";
            call.arguments = "{}";
            reply.tool_calls.push_back(call);
            return reply;
        };
        const auto answer = run_agent_loop(reg, {}, complete, 2);
        assert(!answer.has_value());
        assert(calls == 2);
    }

    // ---- ToolRegistry：上下文信息传递给处理器 ----
    {
        ToolRegistry reg;
        ToolSpec spec;
        spec.name = "ctx_tool";
        reg.register_tool(spec, [](const nlohmann::json&, const ToolContext& ctx) {
            return std::to_string(ctx.group_id) + ":" + std::to_string(ctx.user_id);
        });
        ToolContext ctx;
        ctx.group_id = 123456;
        ctx.user_id = 789;
        assert(reg.execute("ctx_tool", "{}", ctx) == "123456:789");
        assert(reg.execute("ctx_tool", "{}") == "0:0");
    }

    // ---- Agent 循环：模型请求失败返回 nullopt ----
    {
        ToolRegistry reg;
        const CompletionFn complete = [](const std::vector<ChatMessage>&,
                                         const std::vector<ToolSpec>&)
            -> std::optional<ChatMessage> { return std::nullopt; };
        assert(!run_agent_loop(reg, {}, complete, 3).has_value());
    }

    // ---- 工具门禁：按发送者权限过滤 specs 并拒绝越权执行 ----
    {
        ToolRegistry reg;
        ToolSpec open;
        open.name = "guest_ok";
        open.description = "访客可用";
        open.allow_guest = true;
        reg.register_tool(open, [](const nlohmann::json&, const ToolContext&) -> std::string {
            return "ok";
        });
        ToolSpec secret;
        secret.name = "secret";
        secret.description = "仅白名单可用";
        secret.allow_guest = false;
        reg.register_tool(secret, [](const nlohmann::json&, const ToolContext&) -> std::string {
            return "secret";
        });

        ToolContext owner;   // 默认 owner
        assert(owner.role == SenderRole::kOwner);
        assert(reg.specs_for(owner).size() == 2);
        assert(reg.execute("secret", "{}", owner) == "secret");

        ToolContext guest;
        guest.role = SenderRole::kGuest;
        const auto guest_specs = reg.specs_for(guest);
        assert(guest_specs.size() == 1);
        assert(guest_specs[0].name == "guest_ok");
        assert(reg.execute("guest_ok", "{}", guest) == "ok");
        assert(reg.execute("secret", "{}", guest).find("权限不足") != std::string::npos);

        ToolContext blocked;
        blocked.role = SenderRole::kBlocked;
        assert(reg.specs_for(blocked).empty());
        assert(reg.execute("guest_ok", "{}", blocked).find("权限不足") != std::string::npos);

        // run_agent_loop 给模型只暴露当前身份可见的工具
        int visible = 0;
        const CompletionFn complete = [&](const std::vector<ChatMessage>&,
                                          const std::vector<ToolSpec>& specs)
            -> std::optional<ChatMessage> {
            visible = static_cast<int>(specs.size());
            ChatMessage reply;
            reply.role = Role::kAssistant;
            reply.content = "完成";
            return reply;
        };
        const auto answer = run_agent_loop(reg, {}, complete, 2, guest);
        assert(answer.has_value() && *answer == "完成");
        assert(visible == 1);
    }

    // ---- 预检索后本轮过滤 web_search，防止模型重复搜索 ----
    {
        ToolRegistry reg;
        ToolSpec search_spec;
        search_spec.name = "web_search";
        search_spec.description = "搜索";
        search_spec.allow_guest = true;
        reg.register_tool(search_spec, [](const nlohmann::json&, const ToolContext&) {
            return "searched";
        });
        ToolSpec other;
        other.name = "fetch_url";
        other.allow_guest = true;
        reg.register_tool(other, [](const nlohmann::json&, const ToolContext&) { return "ok"; });

        ToolContext normal;
        assert(reg.specs_for(normal).size() == 2);
        ToolContext prefetched;
        prefetched.web_search_prefetched = true;
        const auto specs = reg.specs_for(prefetched);
        assert(specs.size() == 1 && specs[0].name == "fetch_url");
        const auto denied = reg.execute("web_search", "{}", prefetched);
        assert(denied.find("无需重复搜索") != std::string::npos);
        assert(reg.execute("fetch_url", "{}", prefetched) == "ok");
    }

    {
        ToolRegistry registry;
        ToolSpec spec;
        spec.name = "lookup";
        registry.register_tool(spec, [](const auto&, const auto&) { return "已有证据"; });
        auto call = [](const auto&, const auto&) -> std::optional<ChatMessage> {
            ChatMessage response;
            response.tool_calls.push_back({"one", "lookup", "{}"});
            return response;
        };
        auto fallback = [](const auto& history, const auto& specs) -> std::optional<ChatMessage> {
            assert(specs.empty());
            assert(history.back().role == Role::kTool);
            return ChatMessage{Role::kAssistant, history.back().content};
        };
        assert(run_agent_loop(registry, {}, call, 1, {}, fallback).value() == "已有证据");
    }
    return 0;
}
