#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

struct sqlite3;

namespace qlume {

// 观测只记录性能和工具名，不记录提问、工具参数、QQ 号或密钥。
struct ModelSample {
    std::string name;
    std::int64_t elapsed = 0, input = -1, output = -1;
    bool success = false;
};

// 调用方在线程完成一轮工作后批量落库，避免模型流读取时等待 SQLite。
void observe_model(ModelSample sample);

struct TurnTrace {
    bool group = false;
    std::string route = "local", status = "failed";
    std::int64_t debounce = 0, queue = 0, prep = 0, first = -1, model = 0, send = 0, total = 0;
    int rounds = 0;
    std::int64_t intent_ms = 0;
    std::string intent_status = "off", intent = "-", search = "-", reply = "-", outcome = "-";
    std::string emotion = "-", length = "-";
    int confidence = 0;
    bool followup = false;
    std::int64_t first_delivery = -1;
    std::string requested_search, requested_reply, requested_intent, reason, target;
    bool candidate = false, combined = false;
    std::vector<std::pair<std::string, std::int64_t>> tools;
};

struct Scope {
    std::int64_t user, group;
};

struct JobRule {
    std::string mode = "plain", place;
    int period = 0;  // 秒。负值代表每月的第几天，短月取月底
};

struct Relationship {
    std::string nickname, style, note;
    std::int64_t turns = 0;
    bool care = false;
};

struct Reminder {
    std::int64_t id;
    Scope scope;
    std::int64_t due;
    std::string text;
    std::string notification;  // 到点直接发送的口语短句
    JobRule rule;
};

// 独立连接。每次持锁只执行本地读写，禁止跨模型/OneBot 调用持锁。
class ActivityStore {
public:
    explicit ActivityStore(const std::string& path);
    bool accept_event(Scope s, std::int64_t message, std::int64_t now);
    void flush_usage();
    void record(const TurnTrace& trace);
    void heartbeat(std::int64_t now, bool online);
    std::set<std::string> paused() const;

    std::int64_t schedule(Scope s, std::int64_t due, const std::string& text,
                          const std::string& notification = {}, const JobRule& rule = {});
    bool reschedule(Scope s, std::int64_t id, std::int64_t due,
                    const std::string& notification = {});
    bool cancel(Scope s, std::int64_t id);
    std::vector<Reminder> pending(Scope s) const;
    std::optional<Reminder> claim(std::int64_t now, bool plain_only = false);
    void finish(std::int64_t id, bool sent);
    void complete(const Reminder& job, const std::string& state, std::int64_t next);
    Relationship relationship(Scope s, std::int64_t now);
    void preference(Scope s, const std::string& field, const std::string& value,
                    std::int64_t until = 0);
    void interacted(Scope s);
    bool participate(std::int64_t group, std::int64_t now, int cooldown, int limit);


private:
    struct Close { void operator()(sqlite3* db) const; };
    std::unique_ptr<sqlite3, Close> db_;
    mutable std::mutex mutex_;
};

}  // namespace qlume
