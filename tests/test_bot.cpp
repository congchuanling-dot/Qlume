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

    return 0;
}
