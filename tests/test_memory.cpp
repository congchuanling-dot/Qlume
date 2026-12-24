#include <cassert>
#include <filesystem>
#include <fstream>
#include <string>

#include "qlume/core/memory.hpp"

int main() {
    using namespace qlume;

    const std::string dir = "build/.test_memory";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);   // 清理上次运行残留，保证测试可重复
    {
        MemoryManager m(dir, 4);   // max_history = 4
        SessionKey key{MessageType::kPrivate, 100};
        SessionKey group_a{MessageType::kGroup, 777};
        SessionKey group_b{MessageType::kGroup, 888};

        SessionKey first{MessageType::kGroup, 777, 100};
        SessionKey second{MessageType::kGroup, 777, 200};
        m.record_turns(first, "只属于甲", "好的[[split]]收到");
        m.record_turns(second, "只属于乙", "明白");
        assert(m.window(first).back().content == "好的\n收到");
        const auto prompt = m.build_prompt(200, second, "人格", "问题", {}, "不可信引用");
        for (const auto& item : prompt) {
            assert(item.content.find("只属于甲") == std::string::npos);
            if (item.role == Role::kSystem) {
                assert(item.content.find("不可信引用") == std::string::npos);
            }
        }
        assert(prompt.back().content.find("不可信引用") != std::string::npos);

        // 初始为空
        assert(m.window(key).empty());
        assert(m.summary(key).empty());

        // 记录两轮
        m.add_turn(key, Role::kUser, "你好");
        m.add_turn(key, Role::kAssistant, "你好呀");
        assert(m.window(key).size() == 2);

        // 溢出触发 eviction，滑窗被裁剪到 max_history
        for (int i = 0; i < 6; ++i) {
            m.add_turn(key, Role::kUser, "msg" + std::to_string(i));
        }
        assert(static_cast<int>(m.window(key).size()) == 4);
        const auto ev = m.take_evictions(key);
        assert(!ev.empty());
        assert(m.take_evictions(key).empty());   // 取走后清空

        // 滚动摘要
        m.set_summary(key, "摘要A");
        assert(m.summary(key) == "摘要A");

        // 长期记忆：写入 + 关键词检索
        MemoryFact f;
        f.category = "preference";
        f.content = "喜欢喝咖啡";
        f.keywords = {"咖啡"};
        f.importance = 0.8;
        m.add_fact(100, f);

        auto got = m.retrieve(100, "我想喝咖啡", 5);
        assert(!got.empty());
        assert(got[0].content == "喜欢喝咖啡");
        assert(m.snapshot(100)[0].hit_count == 0);
        m.confirm_recall(100, "private", got);
        assert(m.snapshot(100)[0].hit_count == 1);
        assert(m.retrieve(100, "今天的天气", 5).empty());
        auto unrelated = [](const auto& input) {
            assert(input.size() == 2);
            return std::vector<std::vector<float>>{{1, 0}, {0, 1}};
        };
        assert(m.retrieve(100, "咖啡期货价格", 5, "private", unrelated).empty());
        const std::int64_t id = got[0].id;

        // 更新 / 删除
        m.update_fact(100, id, "喜欢喝手冲咖啡");
        auto after = m.snapshot(100);
        assert(after.size() == 1 && after[0].content == "喜欢喝手冲咖啡");

        m.delete_fact(100, id);
        assert(m.snapshot(100).empty());

        // 记忆按 "人 + 群/私聊" 隔离：A 群记忆不会出现在 B 群或私聊
        MemoryFact private_f;
        private_f.content = "私聊里说的偏好";
        private_f.keywords = {"私聊"};
        m.add_fact(100, private_f, "private");

        MemoryFact group_f;
        group_f.content = "A 群里的约定";
        group_f.keywords = {"约定"};
        m.add_fact(100, group_f, "group:777");

        assert(m.snapshot(100, "private").size() == 1);
        assert(m.snapshot(100, "group:777").size() == 1);
        assert(m.snapshot(100, "group:888").empty());
        assert(m.retrieve(100, "约定", 5, "group:777").size() == 1);
        assert(m.retrieve(100, "约定", 5, "group:888").empty());
        // 私聊检索只会看到 private 作用域的记忆，不会串到 A 群
        const auto private_hits = m.retrieve(100, "约定", 5, "private");
        assert(private_hits.empty());  // 无关的同一人事实也不能强行填入提示
        assert(m.retrieve(100, "私聊", 5, "private").size() == 1);

        // 不同会话独立滑窗
        m.add_turn(group_a, Role::kUser, "A群消息");
        assert(m.window(group_a).size() == 1);
        assert(m.window(group_b).empty());

        // 异步通道用的拆分接口：record_turns 只写滑窗，consolidate_evictions 空输入不发请求
        m.record_turns(group_b, "问题", "回答");
        assert(m.window(group_b).size() == 2);
        const auto ev_b = m.take_evictions(group_b);
        assert(ev_b.empty());
        AiClient dummy_ai("not a url", "key", "model", 1000, 0);
        m.consolidate_evictions(dummy_ai, group_b, 100, ev_b);   // 空列表不应访问网络
    }

    // 重新打开同一 SQLite：会话、摘要、长期记忆都应持久化
    {
        MemoryManager reopened(dir, 4);
        assert(reopened.window({MessageType::kGroup, 777, 100}).front().content == "只属于甲");
        assert(reopened.window({MessageType::kGroup, 777, 200}).front().content == "只属于乙");
        assert(!reopened.pending_sessions().empty());
        AiClient offline("not a url", "key", "model", 1000, 0);
        assert(!reopened.flush_pending(offline, {MessageType::kPrivate, 100}));
        assert(!reopened.pending_sessions().empty());
        SessionKey key{MessageType::kPrivate, 100};
        SessionKey group_a{MessageType::kGroup, 777};
        assert(reopened.summary(key) == "摘要A");
        assert(static_cast<int>(reopened.window(key).size()) == 4);
        assert(reopened.window(group_a).size() == 1);
        assert(reopened.snapshot(100, "private").size() == 1);
        assert(reopened.snapshot(100, "private")[0].content == "私聊里说的偏好");
        assert(reopened.snapshot(100, "group:777").size() == 1);
        assert(reopened.snapshot(100, "group:777")[0].content == "A 群里的约定");
        assert(reopened.snapshot(100, "group:888").empty());
    }
    std::filesystem::remove_all(dir, ec);

    // 旧版 JSON 数据首次启动自动迁移到 SQLite
    const std::string legacy_dir = "build/.test_memory_legacy";
    std::filesystem::remove_all(legacy_dir, ec);
    std::filesystem::create_directories(legacy_dir, ec);
    {
        std::ofstream(legacy_dir + "/sessions.json") << R"({
            "private:200": {
                "summary": "旧摘要",
                "history": [
                    {"role": "user", "content": "旧问题"},
                    {"role": "assistant", "content": "旧回答"}
                ]
            }
        })";
        std::ofstream(legacy_dir + "/memory.json") << R"({
            "200": [{
                "id": 7,
                "category": "fact",
                "content": "旧长期记忆",
                "keywords": ["旧"],
                "importance": 0.9,
                "hit_count": 0,
                "created_at": 1,
                "updated_at": 1,
                "last_accessed_at": 0
            }]
        })";
    }
    {
        MemoryManager migrated(legacy_dir, 4);
        SessionKey key{MessageType::kPrivate, 200};
        assert(migrated.summary(key) == "旧摘要");
        assert(migrated.window(key).size() == 2);
        const auto facts = migrated.retrieve(200, "旧", 5, "private");
        assert(facts.size() == 1 && facts[0].content == "旧长期记忆");
        // 迁移后继续新增不会与旧 id 冲突
        MemoryFact extra;
        extra.content = "新记忆";
        migrated.add_fact(200, extra, "private");
        assert(migrated.snapshot(200, "private").size() == 2);
    }
    std::filesystem::remove_all(legacy_dir, ec);

    // AI 客户端：非法地址返回错误原因；取消后立即中止
    {
        AiClient bad("not a url", "key", "model", 1000, 0);
        std::string err;
        const auto r = bad.chat({{Role::kUser, "hi", {}, {}, {}}}, &err);
        assert(!r.has_value());
        assert(!err.empty());
        assert(!bad.cancelled());
    }
    {
        AiClient cancelled("http://127.0.0.1:1/v1", "key", "model", 1000, 2);
        cancelled.cancel();
        assert(cancelled.cancelled());
        std::string err;
        const auto r = cancelled.chat({{Role::kUser, "hi", {}, {}, {}}}, &err);
        assert(!r.has_value());
        assert(err == "已取消");
        std::string err2;
        const auto r2 = cancelled.chat_with_tools({{Role::kUser, "hi", {}, {}, {}}}, {}, &err2);
        assert(!r2.has_value() && err2 == "已取消");
        std::string err3;
        const auto r3 = cancelled.chat_stream({{Role::kUser, "hi", {}, {}, {}}}, {}, &err3);
        assert(!r3.has_value() && err3 == "已取消");
        cancelled.reset_cancel();
        assert(!cancelled.cancelled());
    }
    return 0;
}
