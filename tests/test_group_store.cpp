#include <cassert>
#include <filesystem>
#include <string>

#include "qlume/core/group_store.hpp"

namespace {

qlume::GroupMessage make_msg(std::int64_t group_id, std::int64_t message_id,
                             std::int64_t user_id, std::int64_t time,
                             const std::string& content) {
    qlume::GroupMessage m;
    m.group_id = group_id;
    m.message_id = message_id;
    m.user_id = user_id;
    m.time = time;
    m.message_seq = time;
    m.nickname = "昵称" + std::to_string(user_id);
    m.card = "";
    m.role = "member";
    m.content = content;
    m.segments_json = "[]";
    return m;
}

}  // namespace

int main() {
    const std::string db_path = "build/.test_group_store/test.db";
    std::error_code ec;
    std::filesystem::remove_all("build/.test_group_store", ec);   // 清理上次残留

    {
        qlume::GroupStore store(db_path);
        assert(store.ok());

        // 写入：含负数 message_id；重复写入应被忽略
        assert(store.append(make_msg(1001, -101, 11, 1000, "a")));
        assert(store.append(make_msg(1001, 102, 11, 1010, "b")));
        assert(store.append(make_msg(1001, 103, 22, 1020, "c")));
        assert(!store.append(make_msg(1001, 102, 11, 1010, "b")));

        // 最近消息：时间正序返回，限制条数取最新的
        auto recent = store.recent(1001, 10);
        assert(recent.size() == 3);
        assert(recent[0].message_id == -101 && recent[0].content == "a");
        assert(recent[1].message_id == 102 && recent[1].content == "b");
        assert(recent[2].message_id == 103 && recent[2].content == "c");

        auto recent2 = store.recent(1001, 2);
        assert(recent2.size() == 2);
        assert(recent2[0].message_id == 102 && recent2[1].message_id == 103);

        // 其它群无数据
        assert(store.recent(9999, 10).empty());

        // 某人触发前发言：排除触发消息、按用户过滤、时间正序
        auto before = store.messages_before_user(1001, 11, 1020, 0, 999, 100, 10);
        assert(before.size() == 2);
        assert(before[0].message_id == -101 && before[1].message_id == 102);

        // limit 只取最近的 N 条（仍为正序）
        auto before_limited = store.messages_before_user(1001, 11, 1020, 0, 999, 100, 1);
        assert(before_limited.size() == 1 && before_limited[0].message_id == 102);

        // 时间窗过滤：1015~1020 之间用户 11 没有消息
        auto before_window = store.messages_before_user(1001, 11, 1020, 0, 999, 5, 10);
        assert(before_window.empty());

        // 排除触发消息本身
        auto before_exclude = store.messages_before_user(1001, 11, 1020, 0, 102, 100, 10);
        assert(before_exclude.size() == 1 && before_exclude[0].message_id == -101);

        // 内容搜索：关键词、通配符转义、用户过滤、时间过滤、条数限制
        auto k1 = make_msg(1003, 301, 11, 2000, "今天天气很好 100%");
        auto k2 = make_msg(1003, 302, 22, 2100, "天气不错_适合出门");
        auto k3 = make_msg(1003, 303, 11, 2200, "明天的天气如何");
        assert(store.append(k1) && store.append(k2) && store.append(k3));
        auto hits = store.search_messages(1003, "天气", 0, 0, 10);
        assert(hits.size() == 3);
        assert(hits[0].message_id == 303 && hits[2].message_id == 301);   // 最新在前
        assert(store.search_messages(1003, "天气", 11, 0, 10).size() == 2);
        assert(store.search_messages(1003, "天气", 0, 2150, 10).size() == 1);
        assert(store.search_messages(1003, "天气", 0, 0, 1).size() == 1);
        // LIKE 通配符应按字面量匹配
        assert(store.search_messages(1003, "100%", 0, 0, 10).size() == 1);
        auto pct_hits = store.search_messages(1003, "%", 0, 0, 10);
        assert(pct_hits.size() == 1 && pct_hits[0].message_id == 301);
        auto underscore_hits = store.search_messages(1003, "_", 0, 0, 10);
        assert(underscore_hits.size() == 1 && underscore_hits[0].message_id == 302);
        assert(store.search_messages(1003, "不存在的内容", 0, 0, 10).empty());

        // 3 个字符以上走 FTS5 trigram 索引
        auto fts_hits = store.search_messages(1003, "天气很好", 0, 0, 10);
        assert(fts_hits.size() == 1 && fts_hits[0].message_id == 301);
        auto fts_hits2 = store.search_messages(1003, "适合出门", 0, 0, 10);
        assert(fts_hits2.size() == 1 && fts_hits2[0].message_id == 302);

        // 撤回：删除消息后 LIKE/FTS 都查不到
        assert(store.remove_message(1003, 301));
        assert(!store.remove_message(1003, 301));   // 已不存在
        assert(store.search_messages(1003, "天气很好", 0, 0, 10).empty());
        assert(store.search_messages(1003, "100%", 0, 0, 10).empty());
        assert(store.recent(1003, 10).size() == 2);

        // 同一秒内按 message_seq 区分先后：seq=6 的消息在 seq=5 之后
        auto same_sec_a = make_msg(1002, 201, 11, 1010, "same-a");
        same_sec_a.message_seq = 5;
        auto same_sec_b = make_msg(1002, 202, 11, 1010, "same-b");
        same_sec_b.message_seq = 6;
        assert(store.append(same_sec_a));
        assert(store.append(same_sec_b));
        auto before_same_sec = store.messages_before_user(1002, 11, 1010, 6, 999, 100, 10);
        assert(before_same_sec.size() == 1);
        assert(before_same_sec[0].message_id == 201);
    }

    // 持久化：重新打开同一数据库仍能读到数据
    {
        qlume::GroupStore reopened(db_path);
        assert(reopened.ok());
        auto recent = reopened.recent(1001, 10);
        assert(recent.size() == 3);
        assert(recent[0].content == "a" && recent[2].content == "c");
        // 重开后 FTS 索引仍可用
        auto hits = reopened.search_messages(1003, "适合出门", 0, 0, 10);
        assert(hits.size() == 1 && hits[0].message_id == 302);
    }

    // 内存数据库：不落盘也能正常增查
    {
        qlume::GroupStore mem(":memory:");
        assert(mem.ok());
        assert(mem.append(make_msg(2002, 1, 33, 2000, "mem")));
        assert(mem.recent(2002, 5).size() == 1);
    }

    std::filesystem::remove_all("build/.test_group_store", ec);
    return 0;
}
