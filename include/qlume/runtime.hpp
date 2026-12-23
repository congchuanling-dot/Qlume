#pragma once

#include "qlume/conversation.hpp"
#include "qlume/core/commands.hpp"
#include "qlume/persona.hpp"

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
    bool turn(MergedMessage msg, std::int64_t self, TurnTrace& trace);
    bool send(const MergedMessage& msg, ReplySegment part, TurnTrace& trace);
    ToolContext tool_context(Scope scope, SenderRole role, bool mcp,
                             const std::set<std::string>& paused, TurnTrace& trace) const;
    TurnPlan prepare_plan(const MergedMessage& msg, Scope scope, ModelInput& input,
                          const std::string& command, bool has_history,
                          ToolContext& ctx, TurnTrace& trace) const;
    std::string digest(const MergedMessage& msg, const std::string& count, std::int64_t self);

    const AppConfig& cfg_;
    OnebotClient& client_;
    AiClient& main_;
    MemoryManager& memory_;
    GroupStore& groups_;
    ActivityStore& db_;
    BotEngine& bot_;
    ToolRegistry tools_;
    std::unique_ptr<AiClient> fast_, vision_;
    Persona persona_;
    StickerLibrary stickers_;
    std::vector<std::string> roots_;
    std::atomic<int> media_seq_{0};
    RecentImages images_;
};

}  // namespace qlume
