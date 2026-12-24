#include <cassert>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "qlume/config.hpp"
#include "qlume/core/backfill.hpp"
#include "qlume/core/bot.hpp"
#include "qlume/core/loop_guard.hpp"
#include "qlume/core/policy.hpp"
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

    // 群里 @ 和录音可以分开发。超过普通补充时间后仍可接续，只接同群同人。
    {
        std::mutex mu;
        std::condition_variable cv;
        std::vector<qlume::MergedMessage> answers;
        qlume::BotEngine engine(25, 50, 1, 20, 40);
        engine.set_merge_callback([&](const auto& m) {
            std::lock_guard<std::mutex> lock(mu);
            answers.push_back(m);
            cv.notify_one();
        });
        IncomingMessage at;
        at.type = MessageType::kGroup;
        at.peer_id = 100;
        at.sender_id = 21;
        at.self_id = 99;
        at.message_id = 1;
        at.mentioned = true;
        at.text = " 　\xc2\xa0\t";
        qlume::MessageSegment mention;
        mention.type = qlume::SegmentType::kAt;
        mention.target_id = 99;
        at.segments = {mention};
        engine.on_message(at);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        IncomingMessage record = at;
        record.message_id = 2;
        record.text.clear();
        record.mentioned = false;
        qlume::MessageSegment audio;
        audio.type = qlume::SegmentType::kRecord;
        audio.file = "voice.silk";
        record.segments = {audio};
        record.sender_id = 22;
        engine.on_message(record);
        record.sender_id = 21;
        record.peer_id = 101;
        engine.on_message(record);
        record.peer_id = 100;
        engine.on_message(record);
        {
            std::unique_lock<std::mutex> lock(mu);
            assert(cv.wait_for(lock, std::chrono::seconds(2), [&] { return !answers.empty(); }));
            assert(answers.size() == 1 && answers[0].text.empty());
            assert(answers[0].sender_id == 21 && answers[0].key.peer_id == 100);
            assert(answers[0].media.size() == 1 && answers[0].media.front().file == "voice.silk");
        }
        at.message_id = 3;
        engine.on_message(at);
        engine.recall({true, 100, 3, 21});
        engine.on_message(record);
        at.message_id = 4;
        engine.on_message(at);
        auto elsewhere = at;
        elsewhere.mentioned = false;
        elsewhere.segments[0].target_id = 66;
        engine.on_message(elsewhere);
        engine.on_message(record);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        engine.stop();
        assert(answers.size() == 1);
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

    // ---- 权限策略：owner/full_access/guest/blocked ----
    {
        using qlume::SenderRole;
        qlume::AppConfig cfg;
        cfg.owner_qq = {1001};
        cfg.full_access_qq = {1002};
        cfg.ignored_users = {9999};
        cfg.allowed_groups = {500};
        cfg.allowed_users = {3003};

        assert(qlume::resolve_sender_role(cfg, MessageType::kPrivate, 1001, 1001) ==
               SenderRole::kOwner);
        assert(qlume::resolve_sender_role(cfg, MessageType::kGroup, 500, 1001) ==
               SenderRole::kOwner);
        // 群白名单优先于 owner 身份：未授权群一律拦截
        assert(qlume::resolve_sender_role(cfg, MessageType::kGroup, 501, 1001) ==
               SenderRole::kBlocked);
        assert(qlume::resolve_sender_role(cfg, MessageType::kGroup, 501, 1002) ==
               SenderRole::kBlocked);
        assert(qlume::resolve_sender_role(cfg, MessageType::kGroup, 500, 1002) ==
               SenderRole::kFullAccess);
        assert(qlume::resolve_sender_role(cfg, MessageType::kGroup, 500, 3003) ==
               SenderRole::kGuest);
        // allowed_users 只约束私聊，群内普通群友仍可为 guest
        assert(qlume::resolve_sender_role(cfg, MessageType::kGroup, 500, 4004) ==
               SenderRole::kGuest);
        assert(qlume::resolve_sender_role(cfg, MessageType::kPrivate, 1002, 1002) ==
               SenderRole::kFullAccess);
        assert(qlume::resolve_sender_role(cfg, MessageType::kPrivate, 3003, 3003) ==
               SenderRole::kGuest);
        assert(qlume::resolve_sender_role(cfg, MessageType::kPrivate, 4004, 4004) ==
               SenderRole::kBlocked);
        // ignored 优先级最高
        assert(qlume::resolve_sender_role(cfg, MessageType::kGroup, 500, 9999) ==
               SenderRole::kBlocked);
        assert(qlume::resolve_sender_role(cfg, MessageType::kUnknown, 0, 1001) ==
               SenderRole::kBlocked);

        assert(qlume::tool_allowed_for_role(SenderRole::kOwner, false));
        assert(qlume::tool_allowed_for_role(SenderRole::kFullAccess, false));
        assert(!qlume::tool_allowed_for_role(SenderRole::kGuest, false));
        assert(qlume::tool_allowed_for_role(SenderRole::kGuest, true));
        assert(!qlume::tool_allowed_for_role(SenderRole::kBlocked, true));
    }

    // ---- 群历史回填状态：失败后允许重试，成功后不再重复 ----
    {
        qlume::GroupBackfillTracker tracker;
        assert(tracker.try_begin(1234));
        assert(!tracker.try_begin(1234));   // 正在回填时拒绝并发
        assert(tracker.is_running(1234));
        assert(!tracker.is_done(1234));
        tracker.finish(1234, false);        // 失败
        assert(!tracker.is_running(1234));
        assert(!tracker.is_done(1234));
        assert(tracker.try_begin(1234));    // 可以重试
        tracker.finish(1234, true);         // 成功
        assert(tracker.is_done(1234));
        assert(!tracker.is_running(1234));
        assert(!tracker.try_begin(1234));   // 成功后不再执行
    }

    // ---- 同一会话不同发送者：分开成任务，不合并到同一轮 ----
    {
        std::mutex mu;
        std::condition_variable cv;
        std::vector<qlume::MergedMessage> got;
        qlume::BotEngine engine(40, 80, 1, 40, 80);
        engine.set_merge_callback([&](const qlume::MergedMessage& m) {
            std::lock_guard<std::mutex> lock(mu);
            got.push_back(m);
            cv.notify_all();
        });

        IncomingMessage a;
        a.type = MessageType::kGroup;
        a.peer_id = 600;
        a.sender_id = 11;
        a.self_id = 200;
        a.mentioned = true;
        a.message_id = 1;
        a.time = 1700000100;
        a.text = "A的问题";
        IncomingMessage b = a;
        b.sender_id = 22;
        b.message_id = 2;
        b.time = 1700000101;
        b.text = "B的问题";

        engine.on_message(a);
        engine.on_message(b);
        {
            std::unique_lock<std::mutex> lock(mu);
            assert(cv.wait_for(lock, std::chrono::seconds(2), [&] { return got.size() >= 2; }));
        }
        assert(got.size() == 2);
        bool has_a = false;
        bool has_b = false;
        for (const auto& m : got) {
            assert(m.triggers.size() == 1);
            if (m.sender_id == 11) {
                has_a = true;
                assert(m.text == "A的问题");
            } else if (m.sender_id == 22) {
                has_b = true;
                assert(m.text == "B的问题");
            }
        }
        assert(has_a && has_b);
        engine.stop();
    }

    // ---- 会话正忙时另一人插话：不塞进正在执行的那轮，等当前轮结束后单独处理 ----
    {
        std::mutex mu;
        std::condition_variable cv;
        std::vector<qlume::MergedMessage> got;
        bool first_entered = false;
        bool release_first = false;
        qlume::BotEngine engine(30, 60, 1, 30, 60);
        engine.set_merge_callback([&](const qlume::MergedMessage& m) {
            std::unique_lock<std::mutex> lock(mu);
            got.push_back(m);
            cv.notify_all();
            if (m.sender_id == 11 && !first_entered) {
                first_entered = true;
                cv.notify_all();
                cv.wait(lock, [&] { return release_first; });
            }
        });

        IncomingMessage a;
        a.type = MessageType::kGroup;
        a.peer_id = 601;
        a.sender_id = 11;
        a.self_id = 200;
        a.mentioned = true;
        a.message_id = 10;
        a.time = 1700000200;
        a.text = "先处理这个";
        engine.on_message(a);
        {
            std::unique_lock<std::mutex> lock(mu);
            assert(cv.wait_for(lock, std::chrono::seconds(2), [&] { return first_entered; }));
        }

        IncomingMessage b = a;
        b.sender_id = 22;
        b.message_id = 11;
        b.time = 1700000201;
        b.text = "我插一句";
        engine.on_message(b);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        {
            std::lock_guard<std::mutex> lock(mu);
            assert(got.size() == 1);   // 忙时不会把 B 的问题塞进 A 的任务
            assert(got[0].sender_id == 11 && got[0].text == "先处理这个");
        }
        {
            std::lock_guard<std::mutex> lock(mu);
            release_first = true;
            cv.notify_all();
        }
        {
            std::unique_lock<std::mutex> lock(mu);
            assert(cv.wait_for(lock, std::chrono::seconds(2), [&] { return got.size() >= 2; }));
            assert(got.size() == 2);
            assert(got[1].sender_id == 22);
            assert(got[1].text == "我插一句");
            assert(got[1].triggers.size() == 1);
        }
        engine.stop();
    }

    // ---- 退出等待：在途任务超时返回 false，任务结束后可继续 join ----
    {
        std::mutex mu;
        std::condition_variable cv;
        bool entered = false;
        bool release = false;
        bool finished = false;
        qlume::BotEngine engine(20, 40, 1, 20, 40);
        engine.set_merge_callback([&](const qlume::MergedMessage&) {
            std::unique_lock<std::mutex> lock(mu);
            entered = true;
            cv.notify_all();
            cv.wait(lock, [&] { return release; });
            finished = true;
        });

        IncomingMessage msg;
        msg.type = MessageType::kPrivate;
        msg.peer_id = 700;
        msg.sender_id = 700;
        msg.self_id = 200;
        msg.message_id = 20;
        msg.time = 1700000300;
        msg.text = "在途任务";
        engine.on_message(msg);
        {
            std::unique_lock<std::mutex> lock(mu);
            assert(cv.wait_for(lock, std::chrono::seconds(2), [&] { return entered; }));
        }
        assert(!engine.stop(50));   // 在途任务未完成，限时等待超时
        {
            std::lock_guard<std::mutex> lock(mu);
            release = true;
            cv.notify_all();
        }
        assert(engine.stop(2000));  // 释放后可以正常完成 join
        {
            std::lock_guard<std::mutex> lock(mu);
            assert(finished);
        }
    }

    // ---- 输入态防抖：打字延长、达到上限、停止输入收紧 ----
    {
        using Clock = std::chrono::steady_clock;
        const auto t0 = Clock::now();
        const auto initial = t0 + std::chrono::milliseconds(2000);
        const auto t_typing = t0 + std::chrono::milliseconds(500);
        Clock::time_point out;

        // 打字中：延长到 now + extend，但不超过 first_at + typing_max
        assert(qlume::apply_typing_signal(t_typing, t0, initial, 1, 5500, 20000, false, out));
        assert(out > initial);
        assert(out <= t0 + std::chrono::milliseconds(20000));
        const auto extended = out;

        // 超过上限后不再延长
        const auto t_late = t0 + std::chrono::milliseconds(19000);
        assert(qlume::apply_typing_signal(t_late, t0, extended, 1, 5500, 20000, false, out));
        assert(out == t0 + std::chrono::milliseconds(20000));
        assert(!qlume::apply_typing_signal(t_late, t0, out, 1, 5500, 20000, false, out));

        // 语音输入 event_type=3 同样延长
        assert(qlume::apply_typing_signal(t_typing, t0, initial, 3, 5500, 20000, false, out));

        // 停止输入：文本收紧到 now+1600，纯媒体保留 now+2500
        Clock::time_point tightened;
        assert(qlume::apply_typing_signal(t_typing, t0, extended, 0, 5500, 20000, false,
                                          tightened));
        assert(tightened == t_typing + std::chrono::milliseconds(1600));
        Clock::time_point tightened_media;
        assert(qlume::apply_typing_signal(t_typing, t0, extended, 2, 5500, 20000, true,
                                          tightened_media));
        assert(tightened_media == t_typing + std::chrono::milliseconds(2500));

        // 未知 event_type 不处理
        assert(!qlume::apply_typing_signal(t_typing, t0, initial, 9, 5500, 20000, false, out));
    }

    // ---- 防机器人互刷：纯引用连续超限进入冷却，显式 @ 可解除 ----
    {
        qlume::LoopGuard guard({300, 8, 3, 120});
        std::string reason;
        // 连续 3 次纯引用触发：前两次允许，第 3 次进入冷却
        assert(guard.allow(1001, 2001, false, true, 1000, &reason));
        assert(guard.allow(1001, 2001, false, true, 1010, &reason));
        assert(!guard.allow(1001, 2001, false, true, 1020, &reason));
        assert(!reason.empty());
        // 冷却期内纯引用被拦截
        assert(!guard.allow(1001, 2001, false, true, 1030, &reason));
        // 显式 @ 解除冷却并允许
        assert(guard.allow(1001, 2001, true, false, 1040, &reason));
        assert(guard.allow(1001, 2001, true, false, 1050, &reason));

        // 不同群/用户互不影响
        assert(guard.allow(1002, 2001, false, true, 1000, &reason));
        assert(guard.allow(1001, 2002, false, true, 1000, &reason));

        // 高频触发超限：5 分钟内超过 max_triggers 后冷却
        qlume::LoopGuard rate_guard({300, 3, 10, 60});
        assert(rate_guard.allow(2001, 3001, true, false, 1000));
        assert(rate_guard.allow(2001, 3001, true, false, 1001));
        assert(rate_guard.allow(2001, 3001, true, false, 1002));
        assert(!rate_guard.allow(2001, 3001, true, false, 1003));
        // 冷却结束且窗口滚出旧记录后可以恢复
        assert(rate_guard.allow(2001, 3001, true, false, 1400));
    }

    {
        qlume::LoopGuard guard({60, 20, 2, 10});
        assert(guard.allow(1, 2, false, true, 100));
        assert(guard.allow(1, 2, false, true, 200));
        qlume::BotEngine bot(50, 100, 2);
        IncomingMessage msg;
        msg.type = MessageType::kGroup;
        msg.self_id = 99;
        msg.peer_id = 1;
        msg.sender_id = 2;
        msg.message_id = 42;
        msg.text = "然后呢";
        assert(!bot.is_followup(msg));
        bot.mark_answered(qlume::BotEngine::session_key(msg));
        assert(bot.is_followup(msg));
        bot.mark_answered(qlume::BotEngine::session_key(msg), true);
        msg.text = "明早八点半";
        msg.sender_id = 3;
        assert(!bot.is_followup(msg));
        msg.sender_id = 2;
        assert(bot.is_followup(msg));
        assert(!bot.is_followup(msg));
        bot.mark_answered(qlume::BotEngine::session_key(msg));
        bool candidate = false;
        msg.text = "后者的预算再说说吧";
        assert(bot.is_followup(msg, &candidate) && candidate);
        assert(!bot.is_followup(msg, &candidate) && !candidate);  // 重复事件
        msg.message_id++;
        assert(bot.is_followup(msg, &candidate) && candidate);
        msg.message_id++;
        assert(bot.is_followup(msg, &candidate) && candidate);
        msg.message_id++;
        assert(!bot.is_followup(msg, &candidate));
        bot.mark_answered(qlume::BotEngine::session_key(msg), true);
        assert(bot.is_followup(msg, &candidate) && candidate);
        msg.sender_id = 3;
        msg.mentioned = true;
        std::atomic<int> count{0};
        bot.set_merge_callback([&](const auto&) { ++count; });
        bot.on_message(msg);
        bot.recall({true, 1, msg.message_id, 3});
        std::this_thread::sleep_for(std::chrono::milliseconds(180));
        bot.stop();
        assert(count == 0);
    }
    // 先发生写操作时，补充不能把旧请求再跑一次。普通文本仍可取消后合并。
    for (bool written : {false, true}) {
        using namespace std::chrono_literals;
        std::promise<void> started, inspected, release;
        std::promise<std::string> second;
        auto wait = release.get_future();
        qlume::BotEngine bot(10, 30, 2, 2000, 6000, 5500, 20000, 0);
        bot.set_control_callback([&](const auto&, const auto&, bool, bool, const auto&) {
            inspected.set_value();
            return qlume::Intervention::kAppend;
        });
        bot.set_merge_callback([&](const qlume::MergedMessage& turn) {
            if (turn.message_id == 1) {
                if (written) assert(bot.begin_effect(turn));
                started.set_value();
                assert(wait.wait_for(3s) == std::future_status::ready);
                for (int i = 0; i < 50 && !turn.expired(); ++i) std::this_thread::sleep_for(4ms);
                assert(turn.expired() == !written);
                if (!written) assert(!bot.begin_effect(turn));
            } else {
                second.set_value(turn.text);
            }
        });
        IncomingMessage m;
        m.type = MessageType::kGroup;
        m.mentioned = true;
        m.peer_id = m.sender_id = 123;
        m.self_id = 999;
        m.message_id = 1;
        m.text = "原始请求";
        bot.on_message(m);
        assert(started.get_future().wait_for(2s) == std::future_status::ready);
        ++m.message_id;
        m.text = "补充条件";
        m.mentioned = false;
        bool candidate = false;
        assert(!bot.is_followup(m, &candidate) && !candidate);
        m.mentioned = true;
        bot.on_message(m);
        assert(inspected.get_future().wait_for(2s) == std::future_status::ready);
        release.set_value();
        auto next = second.get_future();
        assert(next.wait_for(2s) == std::future_status::ready);
        assert(next.get() == (written ? "补充条件" : "原始请求\n补充条件"));
        bot.stop();
    }
    return 0;
}
