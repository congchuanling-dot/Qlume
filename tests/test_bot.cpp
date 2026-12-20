#include <cassert>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include "qlume/core/bot.hpp"
#include "qlume/util/validation_utils.hpp"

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

    // ---- is_likely_incomplete：没说完判定 ----
    {
        using qlume::is_likely_incomplete;
        // 未说完
        assert(is_likely_incomplete(""));
        assert(is_likely_incomplete("   "));
        assert(is_likely_incomplete("我想问，"));
        assert(is_likely_incomplete("然后"));
        assert(is_likely_incomplete("还有"));
        assert(is_likely_incomplete("帮我"));
        assert(is_likely_incomplete("看看这个（补充说明"));
        assert(is_likely_incomplete("重点【"));
        assert(is_likely_incomplete("他说：“你好"));
        assert(is_likely_incomplete("第一点："));
        assert(is_likely_incomplete("等等..."));
        // 已说完
        assert(!is_likely_incomplete("这个图里是什么"));
        assert(!is_likely_incomplete("你好！"));
        assert(!is_likely_incomplete("帮我看看这个图是什么"));
        assert(!is_likely_incomplete("已经完成。"));
        assert(!is_likely_incomplete("（补充说明）"));
        assert(!is_likely_incomplete("a (b)"));
    }

    // ---- 自适应等待：未说完时等补充，补充完整后立即处理 ----
    {
        std::mutex mu;
        std::condition_variable cv;
        bool got = false;
        qlume::MergedMessage received;
        std::chrono::steady_clock::time_point fired;

        qlume::BotEngine engine(1500, 3000, 1, 80, 400);   // 普通防抖 1500ms，补充等待 80ms
        engine.set_merge_callback([&](const qlume::MergedMessage& m) {
            std::lock_guard<std::mutex> lock(mu);
            received = m;
            got = true;
            fired = std::chrono::steady_clock::now();
            cv.notify_all();
        });

        IncomingMessage trigger;
        trigger.type = MessageType::kGroup;
        trigger.peer_id = 555;
        trigger.sender_id = 100;
        trigger.self_id = 200;
        trigger.mentioned = true;
        trigger.message_id = 777;
        trigger.time = 1700000000;
        trigger.sender_name = "张三";
        trigger.sender_role = "admin";
        trigger.text = "帮我";   // 承接词，未说完

        const auto t0 = std::chrono::steady_clock::now();
        engine.on_message(trigger);

        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        // 同一人不 @ 继续补充，应被并入上一条触发
        IncomingMessage follow;
        follow.type = MessageType::kGroup;
        follow.peer_id = 555;
        follow.sender_id = 100;
        follow.self_id = 200;
        follow.mentioned = false;
        follow.message_id = 778;
        follow.time = 1700000001;
        follow.sender_name = "张三";
        follow.sender_role = "admin";
        follow.text = "看看这个图里是什么";
        engine.on_message(follow);

        {
            std::unique_lock<std::mutex> lock(mu);
            assert(cv.wait_for(lock, std::chrono::seconds(2), [&] { return got; }));
        }
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    fired - t0).count();
        assert(elapsed_ms < 1000);   // 走补充等待（~100ms），不是 1500ms 普通防抖
        assert(received.text.find("帮我") != std::string::npos);
        assert(received.text.find("看看这个图里是什么") != std::string::npos);
        assert(received.triggers.size() == 1);
        assert(received.triggers[0].followups.size() == 1);
        assert(received.triggers[0].followups[0].text == "看看这个图里是什么");
        engine.stop();
    }

    // ---- 自适应等待：一直没补充时按上限超时处理 ----
    {
        std::mutex mu;
        std::condition_variable cv;
        bool got = false;
        qlume::MergedMessage received;
        qlume::BotEngine engine2(1500, 3000, 1, 80, 250);
        engine2.set_merge_callback([&](const qlume::MergedMessage& m) {
            std::lock_guard<std::mutex> lock(mu);
            received = m;
            got = true;
            cv.notify_all();
        });
        IncomingMessage trigger;
        trigger.type = MessageType::kGroup;
        trigger.peer_id = 556;
        trigger.sender_id = 101;
        trigger.self_id = 200;
        trigger.mentioned = true;
        trigger.message_id = 888;
        trigger.time = 1700000002;
        trigger.text = "然后";
        const auto t0 = std::chrono::steady_clock::now();
        engine2.on_message(trigger);
        {
            std::unique_lock<std::mutex> lock(mu);
            assert(cv.wait_for(lock, std::chrono::seconds(2), [&] { return got; }));
        }
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - t0).count();
        assert(elapsed_ms < 1000);
        assert(received.text == "然后");
        assert(received.triggers.size() == 1);
        engine2.stop();
    }

    return 0;
}
