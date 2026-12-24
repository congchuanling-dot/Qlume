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

struct Reminder {
    std::int64_t id;
    Scope scope;
    std::int64_t due;
    std::string text;
    std::string notification;  // 到点直接发送的口语短句
};

// 独立连接。每次持锁只执行本地读写，禁止跨模型/OneBot 调用持锁。
class ActivityStore {
public:
    explicit ActivityStore(const std::string& path);
    void record(const TurnTrace& trace);
    void heartbeat(std::int64_t now, bool online);
    std::set<std::string> paused() const;

    std::int64_t schedule(Scope s, std::int64_t due, const std::string& text,
                          const std::string& notification = {});
    bool reschedule(Scope s, std::int64_t id, std::int64_t due,
                    const std::string& notification = {});
    bool cancel(Scope s, std::int64_t id);
    std::vector<Reminder> pending(Scope s) const;
    std::optional<Reminder> claim(std::int64_t now);
    void finish(std::int64_t id, bool sent);

private:
    struct Close { void operator()(sqlite3* db) const; };
    std::unique_ptr<sqlite3, Close> db_;
    mutable std::mutex mutex_;
};

}  // namespace qlume
