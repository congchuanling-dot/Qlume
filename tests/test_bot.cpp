#include <cassert>
#include <string>

#include "qlume/core/bot.hpp"

int main() {
    using qlume::IncomingMessage;
    using qlume::MessageType;

    // ---- should_reply：触发判定 ----
    {
        IncomingMessage m;
        m.type = MessageType::kPrivate;
        m.sender_id = 100;
        m.self_id = 200;
        assert(qlume::BotEngine::should_reply(m));   // 私聊回复
    }
    {
        IncomingMessage m;
        m.type = MessageType::kPrivate;
        m.sender_id = 200;
        m.self_id = 200;
        assert(!qlume::BotEngine::should_reply(m));   // 自己发的不回复
    }
    {
        IncomingMessage m;
        m.type = MessageType::kGroup;
        m.sender_id = 100;
        m.self_id = 200;
        m.mentioned = true;
        assert(qlume::BotEngine::should_reply(m));   // 群聊 @ 了回复
    }
    {
        IncomingMessage m;
        m.type = MessageType::kGroup;
        m.sender_id = 100;
        m.self_id = 200;
        m.mentioned = false;
        m.reply_to_bot = false;
        assert(!qlume::BotEngine::should_reply(m));   // 群聊不 @ 不回复
    }

    // ---- session_key：会话标识 ----
    {
        IncomingMessage m;
        m.type = MessageType::kGroup;
        m.peer_id = 123456;
        const auto k = qlume::BotEngine::session_key(m);
        assert(k.type == MessageType::kGroup && k.peer_id == 123456);
    }
    {
        IncomingMessage m;
        m.type = MessageType::kPrivate;
        m.peer_id = 987654;
        const auto k = qlume::BotEngine::session_key(m);
        assert(k.type == MessageType::kPrivate && k.peer_id == 987654);
    }

    // ---- split_reply：长文分片 ----
    {
        assert(qlume::BotEngine::split_reply("", 10).empty());   // 空串
        const auto parts = qlume::BotEngine::split_reply("短文本", 100);
        assert(parts.size() == 1 && parts[0] == "短文本");       // 短文本不分片
    }
    {
        // 中文长文本按 UTF-8 边界切，不出现半个字
        std::string long_text;
        for (int i = 0; i < 50; ++i) long_text += "你好";
        const auto parts = qlume::BotEngine::split_reply(long_text, 30);
        assert(parts.size() > 1);
        for (const auto& p : parts) assert(!p.empty());
    }
    {
        // 标点优先断句：切点落在句号后，而不是硬切中文
        const auto parts = qlume::BotEngine::split_reply("你好。世界", 9);
        assert(parts.size() == 2);
        assert(parts[0] == "你好。");
        assert(parts[1] == "世界");
    }

    return 0;
}
