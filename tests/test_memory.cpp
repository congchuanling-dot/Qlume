#include <cassert>
#include <filesystem>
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
        const std::int64_t id = got[0].id;

        // 更新 / 删除
        m.update_fact(100, id, "喜欢喝手冲咖啡");
        auto after = m.snapshot(100);
        assert(after.size() == 1 && after[0].content == "喜欢喝手冲咖啡");

        m.delete_fact(100, id);
        assert(m.snapshot(100).empty());
    }
    std::filesystem::remove_all(dir, ec);
    return 0;
}
