#include "qlume/core/activity.hpp"

#include <algorithm>
#include <stdexcept>

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include "qlume/core/intent.hpp"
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
    Reminder reminder() const { return {number(0), {number(1), number(2)}, number(3), str(4)}; }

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
        CREATE TABLE IF NOT EXISTS runtime_health(
            id INTEGER PRIMARY KEY, updated INTEGER, online INTEGER);
        CREATE TABLE IF NOT EXISTS paused_features(name TEXT PRIMARY KEY);
        CREATE TABLE IF NOT EXISTS conversation_styles(
            user_id INTEGER, group_id INTEGER, style TEXT,
            PRIMARY KEY(user_id,group_id));
        CREATE TABLE IF NOT EXISTS conversation_topics(
            user_id INTEGER, group_id INTEGER, name TEXT, selected INTEGER,
            PRIMARY KEY(user_id,group_id,name));
        CREATE TABLE IF NOT EXISTS personal_notes(
            id INTEGER PRIMARY KEY AUTOINCREMENT, user_id INTEGER, content TEXT, created INTEGER,
            UNIQUE(user_id,content));
        CREATE TABLE IF NOT EXISTS reminders(
            id INTEGER PRIMARY KEY AUTOINCREMENT, user_id INTEGER, group_id INTEGER,
            due INTEGER, content TEXT, state TEXT);
        CREATE INDEX IF NOT EXISTS reminder_due ON reminders(state,due);
        CREATE INDEX IF NOT EXISTS reminder_owner ON reminders(user_id,group_id,state);
        UPDATE reminders SET state='uncertain' WHERE state='sending';
        COMMIT;
    )sql";
    if (sqlite3_exec(db, schema, nullptr, nullptr, nullptr) != SQLITE_OK)
        throw std::runtime_error(sqlite3_errmsg(db));
}

void ActivityStore::record(const TurnTrace& t) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto* db = db_.get();
    Statement(db, "INSERT INTO turn_traces VALUES(NULL,?,?,?,?,?,?,?,?,?,?,?,?,?)")
        .bind(now_epoch_seconds()).bind(t.group ? "group" : "private").bind(t.route).bind(t.status)
        .bind(t.debounce).bind(t.queue).bind(t.prep).bind(t.first).bind(t.model).bind(t.send)
        .bind(t.total).bind(t.rounds).bind(nlohmann::json(t.tools).dump()).run();
    Statement(db, "DELETE FROM turn_traces WHERE id <= (SELECT max(id)-2000 FROM turn_traces)").run();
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

std::string ActivityStore::style(Scope s) const {
    std::lock_guard<std::mutex> lock(mutex_);
    Statement q(db_.get(), "SELECT style FROM conversation_styles WHERE user_id=? AND group_id=?");
    return q.bind(s).next() ? q.str(0) : "默认";
}

bool ActivityStore::set_style(Scope s, const std::string& style) {
    if (style != "默认" && style != "简洁" && style != "详细" && style != "轻松") return false;
    std::lock_guard<std::mutex> lock(mutex_);
    return Statement(db_.get(), "INSERT OR REPLACE INTO conversation_styles VALUES(?,?,?)")
        .bind(s).bind(style).run();
}

std::string ActivityStore::topic(Scope s) const {
    std::lock_guard<std::mutex> lock(mutex_);
    Statement q(db_.get(), "SELECT name FROM conversation_topics WHERE user_id=? AND group_id=? AND selected=1");
    return q.bind(s).next() ? q.str(0) : "";
}

std::vector<std::string> ActivityStore::topics(Scope s) const {
    std::lock_guard<std::mutex> lock(mutex_);
    Statement q(db_.get(), "SELECT name FROM conversation_topics WHERE user_id=? AND group_id=? ORDER BY name");
    q.bind(s);
    std::vector<std::string> out;
    while (q.next()) out.push_back(q.str(0));
    return out;
}

bool ActivityStore::switch_topic(Scope s, const std::string& name) {
    if (name.size() > 60 || name.find_first_of("#\r\n") != std::string::npos) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto* db = db_.get();
    if (!name.empty()) {
        Statement count(db, "SELECT count(*) FROM conversation_topics WHERE user_id=? AND group_id=? AND name<>?");
        if (count.bind(s).bind(name).next() && count.number(0) >= 24) return false;
        Statement(db, "INSERT OR IGNORE INTO conversation_topics VALUES(?,?,?,0)").bind(s).bind(name).run();
    }
    Statement(db, "UPDATE conversation_topics SET selected=(name=?) WHERE user_id=? AND group_id=?")
        .bind(name).bind(s).run();
    return true;
}

bool ActivityStore::save_note(std::int64_t user, const std::string& text) {
    if (text.empty() || text.size() > 6000) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    return Statement(db_.get(), "INSERT OR IGNORE INTO personal_notes(user_id,content,created) "
        "SELECT ?,?,? WHERE (SELECT count(*) FROM personal_notes WHERE user_id=?) < 200")
        .bind(user).bind(text).bind(now_epoch_seconds()).bind(user).run();
}

bool ActivityStore::delete_note(std::int64_t user, std::int64_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    return Statement(db_.get(), "DELETE FROM personal_notes WHERE user_id=? AND id=?")
        .bind(user).bind(id).run();
}

std::vector<Note> ActivityStore::notes(std::int64_t user, const std::string& query, int limit) const {
    std::vector<Note> items;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Statement q(db_.get(), "SELECT id,content FROM personal_notes WHERE user_id=? ORDER BY id DESC LIMIT 200");
        q.bind(user);
        while (q.next()) items.push_back({q.number(0), q.str(1)});
    }
    std::vector<std::pair<double, std::size_t>> scores;
    const auto v = vectorize(query);
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto& text = items[i].text;
        const double score = text.find(query) != std::string::npos ? 1.0 : cosine(v, vectorize(text));
        if (score >= 0.12) scores.emplace_back(score, i);
    }
    std::stable_sort(scores.begin(), scores.end(), [](auto& a, auto& b) { return a.first > b.first; });
    std::vector<Note> out;
    for (const auto& score : scores) {
        if (static_cast<int>(out.size()) >= limit) break;
        out.push_back(std::move(items[score.second]));
    }
    return out;
}

std::int64_t ActivityStore::schedule(Scope s, std::int64_t due, const std::string& text) {
    if (text.empty() || text.size() > 600) return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    auto* db = db_.get();
    const auto ok = Statement(db, "INSERT INTO reminders(user_id,group_id,due,content,state) "
        "SELECT ?,?,?,?,'pending' WHERE (SELECT count(*) FROM reminders WHERE user_id=? "
        "AND state='pending') < 20").bind(s).bind(due).bind(text).bind(s.user).run();
    return ok ? sqlite3_last_insert_rowid(db) : 0;
}

bool ActivityStore::cancel(Scope s, std::int64_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    return Statement(db_.get(), "UPDATE reminders SET state='cancelled' WHERE user_id=? AND group_id=? "
        "AND id=? AND state='pending'").bind(s).bind(id).run();
}

std::vector<Reminder> ActivityStore::pending(Scope s) const {
    std::lock_guard<std::mutex> lock(mutex_);
    Statement q(db_.get(), "SELECT id,user_id,group_id,due,content FROM reminders "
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
        "WHERE state='pending' AND due<=? ORDER BY due,id LIMIT 1) RETURNING id,user_id,group_id,due,content");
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
