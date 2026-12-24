#include "qlume/core/agent.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <future>
#include <map>
#include <set>
#include <utility>

#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"

namespace qlume {
namespace {

bool allowed(const ToolSpec& spec, const ToolContext& ctx) {
    return tool_allowed_for_role(ctx.role, spec.allow_guest) &&
           (!spec.owner_only || ctx.role == SenderRole::kOwner) &&
           std::find(ctx.disabled.begin(), ctx.disabled.end(), spec.name) == ctx.disabled.end();
}

}  // namespace

ToolContext make_tool_context(const FeatureConfig& f, std::int64_t group,
                              std::int64_t user, SenderRole role) {
    ToolContext ctx{group, user, role};
    ctx.parallel_tools = f.parallel_tools;
    ctx.disabled = f.disabled_tools;
    auto deny = [&](const auto& names) {
        ctx.disabled.insert(ctx.disabled.end(), names.begin(), names.end());
    };
    if (role != SenderRole::kOwner) deny(f.owner_only);
    const auto it = f.group_denied.find(std::to_string(group));
    if (group && it != f.group_denied.end()) deny(it->second);
    return ctx;
}

void ToolRegistry::register_tool(ToolSpec spec, Handler handler) {
    if (spec.name.empty() || !handler) return;
    // 同名工具以最新注册为准，避免重复项出现在模型工具列表里
    for (auto& entry : entries_) {
        if (entry.spec.name == spec.name) {
            entry.spec = spec;
            entry.handler = std::move(handler);
            for (auto& s : specs_) {
                if (s.name == spec.name) s = entry.spec;
            }
            return;
        }
    }
    specs_.push_back(spec);
    entries_.push_back({std::move(spec), std::move(handler)});
}

std::vector<ToolSpec> ToolRegistry::specs_for(const ToolContext& ctx) const {
    std::vector<ToolSpec> out;
    out.reserve(specs_.size());
    for (const auto& spec : specs_) {
        if (!allowed(spec, ctx)) continue;
        if (ctx.web_search_prefetched && spec.name == "web_search") continue;
        out.push_back(spec);
    }
    return out;
}

std::string ToolRegistry::execute(const std::string& name,
                                  const std::string& arguments_json,
                                  const ToolContext& ctx) const {
    const Entry* entry = nullptr;
    for (const auto& e : entries_) {
        if (e.spec.name == name) {
            entry = &e;
            break;
        }
    }
    if (entry == nullptr) return "工具不存在: " + name;
    if (!allowed(entry->spec, ctx)) {
        return "权限不足：当前身份不能使用工具 " + name;
    }
    if (ctx.web_search_prefetched && name == "web_search") {
        return "本轮已提供实时搜索结果，无需重复搜索，请直接依据已有结果回答。";
    }

    nlohmann::json args = nlohmann::json::object();
    if (!arguments_json.empty()) {
        try {
            args = nlohmann::json::parse(arguments_json);
        } catch (const nlohmann::json::exception& e) {
            return std::string("工具参数 JSON 解析失败: ") + e.what();
        }
    }
    if (!args.is_object()) return "工具参数必须是 JSON 对象";

    try {
        if ((entry->spec.exclusive || name == "mcp_call") &&
            ctx.begin_effect && !ctx.begin_effect()) return "本轮已取消，没有执行操作。";
        return entry->handler(args, ctx);
    } catch (const std::exception& e) {
        return std::string("工具执行失败: ") + e.what();
    } catch (...) {
        return "工具执行失败: 未知异常";
    }
}

AgentPlan parse_agent_plan(const std::string& raw, const std::vector<ToolSpec>& visible) {
    using namespace extension_keys;
    AgentPlan plan;
    const auto json = nlohmann::json::parse(extract_json_object(raw), nullptr, false);
    if (!json.is_object() || !json.contains(kSteps) || !json[kSteps].is_array()) return {};
    int steps = 0;
    for (const auto& step : json[kSteps]) {
        if (!step.is_object()) continue;
        const auto goal = json_field_str(step, kGoal);
        if (goal.empty() || goal.size() > 360) continue;
        const auto id = std::to_string(++steps);
        plan.objectives += id + ". " + goal + "\n";
        const auto tool = json_field_str(step, kTool);
        const auto q = json_field_str(step, search_keys::kQuery);
        if (!q.empty() && q.size() <= 300 && (tool == "web_search" || tool == "search_group_history") &&
            std::any_of(visible.begin(), visible.end(), [&](const auto& spec) {
                return spec.name == tool && spec.parallel_read;
            })) {
            nlohmann::json args{{search_keys::kQuery, q}};
            plan.reads.push_back({"plan_" + id, tool, args.dump()});
        }
        if (steps >= 4) break;
    }
    return plan;
}

std::optional<std::string> run_agent_loop(const ToolRegistry& tools,
                                          std::vector<ChatMessage> messages,
                                          const CompletionFn& complete, int max_rounds,
                                          const ToolContext& ctx, const CompletionFn& fallback) {
    if (max_rounds < 1) max_rounds = 1;
    auto visible_specs = tools.specs_for(ctx);
    auto cancelled = [&] { return ctx.expired && ctx.expired(); };
    auto parallel = [&](const ToolCall& call) {
        return std::any_of(visible_specs.begin(), visible_specs.end(), [&](const auto& spec) {
            return spec.name == call.name && spec.parallel_read;
        });
    };
    struct Result {
        std::string text;
        std::int64_t ms;
    };
    auto invoke = [&](const ToolCall& call) -> Result {
        if (cancelled()) return {"已取消", 0};
        if (std::none_of(visible_specs.begin(), visible_specs.end(), [&](const auto& spec) {
                return spec.name == call.name;
            })) return {"本轮不允许使用这个工具，未执行。", 0};
        const auto then = std::chrono::steady_clock::now();
        auto text = tools.execute(call.name, call.arguments, ctx);
        const auto elapsed = std::chrono::steady_clock::now() - then;
        return {std::move(text), std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()};
    };
    // 同一轮对话内复用只读请求。带副作用的工具是严格的串行边界。
    std::map<std::pair<std::string, std::string>, std::shared_future<Result>> cache;
    const auto width = static_cast<std::size_t>(std::clamp(ctx.parallel_tools, 1, 6));
    int budget = 16;
    std::set<std::string> mcp_requests;
    for (int round = ctx.initial_reads.empty() ? 0 : -1; round < max_rounds; ++round) {
        if (cancelled()) return std::nullopt;
        std::optional<ChatMessage> reply;
        if (round < 0) {
            reply = ChatMessage{Role::kAssistant, "", {}, ctx.initial_reads, {}};
        } else {
            reply = complete(messages, visible_specs);
        }
        if (!reply) break;
        if (reply->tool_calls.empty()) return reply->content;

        ChatMessage assistant;
        assistant.role = Role::kAssistant;
        assistant.content = reply->content;
        assistant.tool_calls = reply->tool_calls;
        messages.push_back(std::move(assistant));

        const auto& calls = reply->tool_calls;
        if (calls.size() > 8 || calls.size() > static_cast<std::size_t>(budget)) {
            messages.pop_back();
            break;
        }
        budget -= static_cast<int>(calls.size());

        // 独占工具与其他来源的结果双向隔离。执行时也按当前轮可见集复核。
        const auto exclusive = std::find_if(visible_specs.begin(), visible_specs.end(),
            [&](const auto& spec) {
                return spec.exclusive && std::any_of(calls.begin(), calls.end(),
                    [&](const auto& call) { return call.name == spec.name; });
            });
        if (exclusive != visible_specs.end()) {
            if (calls.size() != 1) {
                for (const auto& call : calls)
                    messages.push_back({Role::kTool, "这些操作都没执行，请只调用一个工具。",
                                        {}, {}, call.id});
                continue;
            }
            const auto only = *exclusive;
            visible_specs = {only};
        } else {
            visible_specs.erase(std::remove_if(visible_specs.begin(), visible_specs.end(),
                [](const auto& spec) { return spec.exclusive; }), visible_specs.end());
        }
        for (std::size_t i = 0; i < calls.size();) {
            if (cancelled()) return std::nullopt;
            auto append = [&](const ToolCall& call, const Result& result, bool reused) {
                if (!reused && ctx.observe) {
                    const bool visible = std::any_of(visible_specs.begin(), visible_specs.end(),
                        [&](const auto& spec) { return spec.name == call.name; });
                    ctx.observe(visible ? call.name : "blocked", result.ms);
                }
                messages.push_back({Role::kTool, result.text, {}, {}, call.id});
            };
            if (!parallel(calls[i])) {
                // MCP 的外部副作用不明，即使上一轮响应超时也不重复执行同一请求。
                const auto& call = calls[i];
                bool duplicate = false;
                if (call.name == "mcp_call") {
                    const auto args = nlohmann::json::parse(call.arguments, nullptr, false);
                    if (!args.is_discarded()) duplicate = !mcp_requests.insert(args.dump()).second;
                }
                if (duplicate) append(call, {"同一轮已调用过该 MCP 请求，不再重复执行。", 0}, true);
                else append(call, invoke(call), false);
                ++i;
                continue;
            }
            std::vector<std::pair<std::shared_future<Result>, bool>> batch;
            for (auto j = i; j < calls.size() && j < i + width && parallel(calls[j]); ++j) {
                auto args = nlohmann::json::parse(calls[j].arguments, nullptr, false);
                auto key = std::make_pair(calls[j].name,
                    args.is_discarded() ? calls[j].arguments : args.dump());
                auto [it, fresh] = cache.try_emplace(std::move(key));
                if (fresh) {
                    it->second = std::async(std::launch::async, invoke, calls[j]).share();
                }
                batch.emplace_back(it->second, !fresh);
            }
            // 模型侧必须按原顺序看到全部 call_id，观察器也只从当前线程调用。
            for (auto& [future, reused] : batch) {
                append(calls[i++], future.get(), reused);
            }
        }
    }
    if (fallback && !cancelled()) {
        const auto answer = fallback(messages, {});
        if (answer && answer->tool_calls.empty()) return answer->content;
    }
    return std::nullopt;
}

}  // namespace qlume
