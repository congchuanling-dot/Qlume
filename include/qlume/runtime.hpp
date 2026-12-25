#pragma once

#include <deque>
#include <mutex>
#include <utility>

#include "qlume/conversation.hpp"
#include "qlume/core/intent.hpp"
#include "qlume/core/memory.hpp"
#include "qlume/core/reminders.hpp"
#include "qlume/persona.hpp"
#include "qlume/net/intent_router.hpp"

namespace qlume {

// 应用层组装。消息线程只负责准入、撤回和入队，慢操作在 Worker 或定时线程执行。
class Runtime {
public:
    Runtime(const AppConfig& cfg, OnebotClient& client, AiClient& main, MemoryManager& memory,
            GroupStore& groups, ActivityStore& db, BotEngine& bot);
    // 返回 true 表示有新的待巩固记忆。
    bool process(const MergedMessage& msg, std::int64_t self);
    void cancel();
    void run_schedule(const std::atomic<bool>& stop);

private:
    std::optional<IntentResult> classify(const MergedMessage& msg, IntentInput input,
                                         const std::vector<ChatMessage>& history,
                                         bool paused, bool plain, bool voice, TurnTrace& trace) const;
    std::string combined_reminder(const MergedMessage& msg, Scope scope, ToolContext ctx,
                                  const std::string& clause, TurnTrace& trace);
    std::optional<std::string> local_request(const MergedMessage& msg, Scope scope,
                                              const ToolContext& ctx, SenderRole role);
    std::string scheduled_text(const Reminder& job, std::string& state);
    bool join_group(const MergedMessage& msg, TurnTrace& trace);
    bool turn(MergedMessage msg, std::int64_t self, TurnTrace& trace);
    bool send(const MergedMessage& msg, ReplySegment part, TurnTrace& trace, bool first = true);
    ToolContext tool_context(Scope scope, SenderRole role, bool mcp,
                             const std::set<std::string>& paused, TurnTrace& trace) const;
    TurnPlan prepare_plan(const MergedMessage& msg, ModelInput& input,
                          ChatIntent intent, bool has_history,
                          ToolContext& ctx, TurnTrace& trace, const IntentPlan* routed) const;
    std::string digest(const MergedMessage& msg, const std::string& count, std::int64_t self,
                       const std::string& date = {});

    const AppConfig& cfg_;
    OnebotClient& client_;
    AiClient& main_;
    MemoryManager& memory_;
    GroupStore& groups_;
    ActivityStore& db_;
    BotEngine& bot_;
    IntentRouter router_;
    ToolRegistry tools_;
    std::unique_ptr<AiClient> fast_, vision_;
    Persona persona_;
    StickerLibrary stickers_;
    std::vector<std::string> roots_;
    std::atomic<int> media_seq_{0};
    std::atomic<std::int64_t> self_id_{0};
    RecentImages images_;
    RecentReplies replies_;
    std::mutex digest_mutex_;
    std::deque<std::pair<std::int64_t, std::int64_t>> digest_ids_;
};

}  // namespace qlume
