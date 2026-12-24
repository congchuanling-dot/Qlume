#pragma once

#include "qlume/config.hpp"
#include "qlume/core/agent.hpp"
#include "qlume/core/activity.hpp"
#include "qlume/core/bot.hpp"
#include "qlume/core/group_store.hpp"
#include "qlume/core/media.hpp"
#include "qlume/net/onebot_client.hpp"

namespace qlume {

// 只在内存保留前一轮图片，供同一发言人短时追问。
class RecentImages {
public:
    void remember(const SessionKey& key, const std::vector<std::string>& images);
    int count(const SessionKey& key);
    std::vector<std::string> lookup(const SessionKey& key, int image_ref);
    std::vector<std::string> legacy_lookup(const SessionKey& key, const std::string& text);

private:
    struct Entry {
        SessionKey key;
        std::vector<std::string> images;
        std::chrono::steady_clock::time_point expires;
        std::size_t bytes;
    };
    std::deque<Entry> entries_;
    std::mutex mutex_;
};

// 仅记录已确认投递的结果。群总结只留短时副本，不写入长期记忆。
struct LastReply {
    std::string question, answer, kind;
    bool transient = false;
    std::chrono::steady_clock::time_point until;
};

class RecentReplies {
public:
    void delivered(const SessionKey& key, LastReply value);
    LastReply last(const SessionKey& key);

private:
    std::mutex mutex_;
    std::unordered_map<SessionKey, LastReply, SessionKeyHash> replies_;
};

struct ModelInput {
    std::string persona_path;
    std::string context;
    std::vector<std::string> images;
};

ModelInput prepare_input(const AppConfig& config, GroupStore& store, OnebotClient& client,
                         const MergedMessage& msg, std::int64_t self_id,
                         StickerLibrary& stickers, std::atomic<int>& media_seq,
                         const std::vector<ChatMessage>& history);

enum class VoiceOutput { kText, kModelChoice, kSpeak };

std::string answer(const AppConfig& config, OnebotClient& client, AiClient& primary,
                   AiClient* routed, const ToolRegistry& tools, ToolContext context,
                   const MergedMessage& msg, const std::vector<ChatMessage>& messages,
                   StickerLibrary& stickers, const std::vector<std::string>& image_roots,
                   TurnTrace& trace, VoiceOutput output, const std::string& receipt);

}  // namespace qlume
