#include "qlume/core/activity.hpp"

#include <stdexcept>

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include "qlume/util/time_utils.hpp"

namespace qlume {
namespace {

class Statement {
public:
    Statement(sqlite3* db, const char* sql) : db_(db) {
        check(sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr));
    }
    ~Statement() { sqlite3_finalize(stmt_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    Statement& bind(std::int64_t value) {
        check(sqlite3_bind_int64(stmt_, ++index_, value));
        return *this;
    }
    Statement& bind(const std::string& value) {
        check(sqlite3_bind_text(stmt_, ++index_, value.data(), static_cast<int>(value.size()),
                                SQLITE_TRANSIENT));
        return *this;
    }
    Statement& bind(Scope s) { return bind(s.user).bind(s.group); }
    bool next() {
        const auto result = sqlite3_step(stmt_);
        if (result == SQLITE_ROW) return true;
        if (result != SQLITE_DONE) check(result);
        return false;
    }
    bool run() {
        next();
        return sqlite3_changes(db_) != 0;
    }
    std::string str(int i) const {
        auto text = sqlite3_column_text(stmt_, i);
        return text ? reinterpret_cast<const char*>(text) : "";
    }
    std::int64_t number(int i) const { return sqlite3_column_int64(stmt_, i); }
    Reminder reminder() const { return {number(0), {number(1), number(2)}, number(3), str(4), str(5)}; }

private:
    void check(int code) const {
        if (code != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db_));
    }
    sqlite3* db_;
    sqlite3_stmt* stmt_ = nullptr;
    int index_ = 0;
};

}  // namespace

void ActivityStore::Close::operator()(sqlite3* db) const { sqlite3_close(db); }

ActivityStore::ActivityStore(const std::string& path) {
    sqlite3* db = nullptr;
    const int rc = sqlite3_open(path.c_str(), &db);
    db_.reset(db);
    if (rc != SQLITE_OK) throw std::runtime_error("无法打开活动数据库");
    sqlite3_busy_timeout(db, 3000);
    constexpr auto schema = R"sql(
        PRAGMA journal_mode=WAL;
        BEGIN IMMEDIATE;
        CREATE TABLE IF NOT EXISTS turn_traces(
            id INTEGER PRIMARY KEY, created INTEGER, channel TEXT, route TEXT, status TEXT,
            debounce INTEGER, queue INTEGER, prep INTEGER, first_delta INTEGER,
            model INTEGER, send INTEGER, total INTEGER, rounds INTEGER, tools TEXT);
        CREATE TABLE IF NOT EXISTS intent_traces(
            turn_id INTEGER PRIMARY KEY, elapsed INTEGER, status TEXT, intent TEXT, search TEXT,
            reply TEXT, outcome TEXT, emotion TEXT, length TEXT, confidence INTEGER, followup INTEGER,
            flagged INTEGER NOT NULL DEFAULT 0);
        CREATE TABLE IF NOT EXISTS routing_detail(
            turn_id INTEGER PRIMARY KEY, proposed_intent TEXT, proposed_search TEXT,
            proposed_reply TEXT, reason TEXT, target TEXT, candidate INTEGER, combined INTEGER,
            first_delivery INTEGER);
        CREATE TABLE IF NOT EXISTS runtime_health(
            id INTEGER PRIMARY KEY, updated INTEGER, online INTEGER);
        CREATE TABLE IF NOT EXISTS paused_features(name TEXT PRIMARY KEY);
        CREATE TABLE IF NOT EXISTS reminders(
            id INTEGER PRIMARY KEY AUTOINCREMENT, user_id INTEGER, group_id INTEGER,
            due INTEGER, content TEXT, state TEXT, notification TEXT NOT NULL DEFAULT '');
        CREATE INDEX IF NOT EXISTS reminder_due ON reminders(state,due);
        CREATE INDEX IF NOT EXISTS reminder_owner ON reminders(user_id,group_id,state);
        UPDATE reminders SET state='uncertain' WHERE state='sending';
        COMMIT;
    )sql";
    if (sqlite3_exec(db, schema, nullptr, nullptr, nullptr) != SQLITE_OK)
        throw std::runtime_error(sqlite3_errmsg(db));
    // 保留旧版未投递记录，缺失口语文案的提醒仍可按原内容发送。
    if (!Statement(db, "SELECT 1 FROM pragma_table_info('reminders') WHERE name='notification'").next())
        Statement(db, "ALTER TABLE reminders ADD COLUMN notification TEXT NOT NULL DEFAULT ''").run();
}

void ActivityStore::record(const TurnTrace& t) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto* db = db_.get();
    Statement(db, "INSERT INTO turn_traces VALUES(NULL,?,?,?,?,?,?,?,?,?,?,?,?,?)")
        .bind(now_epoch_seconds()).bind(t.group ? "group" : "private").bind(t.route).bind(t.status)
        .bind(t.debounce).bind(t.queue).bind(t.prep).bind(t.first).bind(t.model).bind(t.send)
        .bind(t.total).bind(t.rounds).bind(nlohmann::json(t.tools).dump()).run();
    const auto id = sqlite3_last_insert_rowid(db);
    if (t.intent_status != "off") {
        Statement(db, "INSERT OR REPLACE INTO intent_traces VALUES(?,?,?,?,?,?,?,?,?,?,?,0)")
            .bind(id).bind(t.intent_ms).bind(t.intent_status).bind(t.intent).bind(t.search)
            .bind(t.reply).bind(t.outcome).bind(t.emotion).bind(t.length)
            .bind(t.confidence).bind(t.followup ? 1 : 0).run();
        Statement(db, "INSERT OR REPLACE INTO routing_detail VALUES(?,?,?,?,?,?,?,?,?)")
            .bind(id).bind(t.requested_intent).bind(t.requested_search).bind(t.requested_reply)
            .bind(t.reason).bind(t.target).bind(t.candidate ? 1 : 0)
            .bind(t.combined ? 1 : 0).bind(t.first_delivery).run();
    }
    Statement(db, "DELETE FROM turn_traces WHERE id<=?").bind(id - 2000).run();
    Statement(db, "DELETE FROM intent_traces WHERE turn_id<=?").bind(id - 2000).run();
    Statement(db, "DELETE FROM routing_detail WHERE turn_id<=?").bind(id - 2000).run();
}

void ActivityStore::heartbeat(std::int64_t now, bool online) {
    std::lock_guard<std::mutex> lock(mutex_);
    Statement(db_.get(), "INSERT OR REPLACE INTO runtime_health VALUES(1,?,?)")
        .bind(now).bind(online).run();
    Statement(db_.get(), "DELETE FROM reminders WHERE due < ? AND state IN ('sent','cancelled')")
        .bind(now - 7 * 86400).run();
}

std::set<std::string> ActivityStore::paused() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Statement q(db_.get(), "SELECT name FROM paused_features");
    std::set<std::string> out;
    while (q.next()) out.insert(q.str(0));
    return out;
}

std::int64_t ActivityStore::schedule(Scope s, std::int64_t due, const std::string& text,
                                     const std::string& notification) {
    if (text.empty() || text.size() > 600 || notification.size() > 600) return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    auto* db = db_.get();
    const auto ok = Statement(db,
        "INSERT INTO reminders(user_id,group_id,due,content,notification,state) "
        "SELECT ?,?,?,?,?,'pending' WHERE NOT EXISTS "
        "(SELECT 1 FROM paused_features WHERE name='reminders') AND "
        "(SELECT count(*) FROM reminders WHERE user_id=? AND state='pending') < 20")
        .bind(s).bind(due).bind(text).bind(notification).bind(s.user).run();
    return ok ? sqlite3_last_insert_rowid(db) : 0;
}

bool ActivityStore::reschedule(Scope s, std::int64_t id, std::int64_t due,
                               const std::string& notification) {
    if (notification.size() > 600) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    return Statement(db_.get(), "UPDATE reminders SET due=?, notification=? WHERE user_id=? AND group_id=? "
        "AND id=? AND state='pending' AND NOT EXISTS "
        "(SELECT 1 FROM paused_features WHERE name='reminders')")
        .bind(due).bind(notification).bind(s).bind(id).run();
}

bool ActivityStore::cancel(Scope s, std::int64_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    return Statement(db_.get(), "UPDATE reminders SET state='cancelled' WHERE user_id=? AND group_id=? "
        "AND id=? AND state='pending'").bind(s).bind(id).run();
}

std::vector<Reminder> ActivityStore::pending(Scope s) const {
    std::lock_guard<std::mutex> lock(mutex_);
    Statement q(db_.get(), "SELECT id,user_id,group_id,due,content,notification FROM reminders "
        "WHERE user_id=? AND group_id=? AND state='pending' ORDER BY due,id");
    q.bind(s);
    std::vector<Reminder> out;
    while (q.next()) out.push_back(q.reminder());
    return out;
}

std::optional<Reminder> ActivityStore::claim(std::int64_t now) {
    std::lock_guard<std::mutex> lock(mutex_);
    // 原子领取后才投递。断电或回执丢失时保留不确定状态，避免重发。
    Statement q(db_.get(), "UPDATE reminders SET state='sending' WHERE id=(SELECT id FROM reminders "
        "WHERE state='pending' AND due<=? ORDER BY due,id LIMIT 1) RETURNING id,user_id,group_id,due,content,notification");
    if (!q.bind(now).next()) return std::nullopt;
    auto task = q.reminder();
    q.next();
    return task;
}

void ActivityStore::finish(std::int64_t id, bool sent) {
    std::lock_guard<std::mutex> lock(mutex_);
    Statement(db_.get(), "UPDATE reminders SET state=? WHERE id=? AND state='sending'")
        .bind(sent ? "sent" : "uncertain").bind(id).run();
}

}  // namespace qlume
