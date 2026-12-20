#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "qlume/core/onebot.hpp"

struct sqlite3;   // 前置声明，避免头文件引入 sqlite3.h

namespace qlume {

// 群消息持久化仓库（SQLite，WAL 模式，单连接 + mutex 串行访问）
// 负责：实时群消息追加（按 group_id + message_id 去重）、历史回填写入、
// 最近消息查询、某人触发前的发言查询。
class GroupStore {
public:
    explicit GroupStore(std::string db_path);
    ~GroupStore();

    GroupStore(const GroupStore&) = delete;
    GroupStore& operator=(const GroupStore&) = delete;

    // 数据库是否打开且建表成功
    bool ok() const;
    // 最近一次错误信息（无错误为空）
    std::string last_error() const;

    // 追加一条群消息；返回 true 表示新插入，false 表示已存在或失败
    bool append(const GroupMessage& msg);

    // 删除指定消息（撤回通知用）；返回 true 表示确实删除了一条
    bool remove_message(std::int64_t group_id, std::int64_t message_id);

    // 查询某群最近 limit 条消息，按时间正序返回（旧→新）
    std::vector<GroupMessage> recent(std::int64_t group_id, int limit) const;

    // 在当前群内按内容关键词搜索消息，按时间倒序返回（最新在前）。
    // filter_user_id > 0 时只看该用户；since_time > 0 时只看该时间之后的消息。
    std::vector<GroupMessage> search_messages(std::int64_t group_id,
                                              const std::string& keyword,
                                              std::int64_t filter_user_id,
                                              std::int64_t since_time, int limit) const;

    // 查询某人在触发消息之前的时间窗内发言（不含触发消息本身），按时间正序返回。
    // anchor_time 为触发消息的 Unix 秒；anchor_message_seq 为触发消息序号（0 表示未知），
    // 用于同一秒内多条消息的先后判断；window_seconds <= 0 表示不限制下限。
    std::vector<GroupMessage> messages_before_user(std::int64_t group_id, std::int64_t user_id,
                                                   std::int64_t anchor_time,
                                                   std::int64_t anchor_message_seq,
                                                   std::int64_t anchor_message_id,
                                                   int window_seconds, int limit) const;

private:
    bool exec_sql(const char* sql);

    sqlite3* db_ = nullptr;
    std::string db_path_;
    bool fts_ready_ = false;
    mutable std::mutex mutex_;
    mutable std::string last_error_;
};

}  // namespace qlume
