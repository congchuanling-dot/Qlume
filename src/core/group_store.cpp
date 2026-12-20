#include "qlume/core/group_store.hpp"

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <utility>

#include <sqlite3.h>

namespace qlume {

namespace {

constexpr const char* kSelectColumns =
    "group_id, message_id, user_id, time, message_seq, "
    "nickname, card, role, title, content, segments_json";

// 读取文本列（NULL 视为空串）
std::string column_text(sqlite3_stmt* stmt, int index) {
    const unsigned char* p = sqlite3_column_text(stmt, index);
    if (p == nullptr) return {};
    return std::string(reinterpret_cast<const char*>(p),
                       static_cast<std::size_t>(sqlite3_column_bytes(stmt, index)));
}

// 文本绑定统一使用 SQLITE_TRANSIENT，避免字符串生命周期问题
void bind_text(sqlite3_stmt* stmt, int index, const std::string& value) {
    sqlite3_bind_text(stmt, index, value.c_str(), static_cast<int>(value.size()),
                      SQLITE_TRANSIENT);
}

// 按 kSelectColumns 的列顺序读取一行
GroupMessage read_row(sqlite3_stmt* stmt) {
    GroupMessage msg;
    msg.group_id = sqlite3_column_int64(stmt, 0);
    msg.message_id = sqlite3_column_int64(stmt, 1);
    msg.user_id = sqlite3_column_int64(stmt, 2);
    msg.time = sqlite3_column_int64(stmt, 3);
    msg.message_seq = sqlite3_column_int64(stmt, 4);
    msg.nickname = column_text(stmt, 5);
    msg.card = column_text(stmt, 6);
    msg.role = column_text(stmt, 7);
    msg.title = column_text(stmt, 8);
    msg.content = column_text(stmt, 9);
    msg.segments_json = column_text(stmt, 10);
    return msg;
}

}  // namespace

GroupStore::GroupStore(std::string db_path) : db_path_(std::move(db_path)) {
    if (db_path_.empty()) db_path_ = "data/qlume.db";
    // 文件型数据库：确保父目录存在（":memory:" / "file:" URI 不处理）
    if (db_path_ != ":memory:" && db_path_.rfind("file:", 0) != 0) {
        const std::filesystem::path p(db_path_);
        if (p.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(p.parent_path(), ec);
        }
    }

    const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX;
    if (sqlite3_open_v2(db_path_.c_str(), &db_, flags, nullptr) != SQLITE_OK) {
        last_error_ = db_ != nullptr ? sqlite3_errmsg(db_) : "sqlite3_open_v2 failed";
        if (db_ != nullptr) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
        return;
    }

    // WAL + NORMAL 在持久性与写入性能之间折中；busy_timeout 防止短暂锁冲突直接失败
    if (!exec_sql("PRAGMA journal_mode=WAL;") ||
        !exec_sql("PRAGMA synchronous=NORMAL;") ||
        !exec_sql("PRAGMA busy_timeout=5000;") ||
        !exec_sql(
            "CREATE TABLE IF NOT EXISTS group_messages ("
            "  group_id      INTEGER NOT NULL,"
            "  message_id    INTEGER NOT NULL,"
            "  user_id       INTEGER NOT NULL,"
            "  time          INTEGER NOT NULL,"
            "  message_seq   INTEGER NOT NULL DEFAULT 0,"
            "  nickname      TEXT NOT NULL DEFAULT '',"
            "  card          TEXT NOT NULL DEFAULT '',"
            "  role          TEXT NOT NULL DEFAULT '',"
            "  title         TEXT NOT NULL DEFAULT '',"
            "  content       TEXT NOT NULL DEFAULT '',"
            "  segments_json TEXT NOT NULL DEFAULT '',"
            "  created_at    INTEGER NOT NULL,"
            "  PRIMARY KEY (group_id, message_id)"
            ");") ||
        !exec_sql("CREATE INDEX IF NOT EXISTS idx_gm_group_time "
                  "ON group_messages(group_id, time);") ||
        !exec_sql("CREATE INDEX IF NOT EXISTS idx_gm_group_user_time "
                  "ON group_messages(group_id, user_id, time);")) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

GroupStore::~GroupStore() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ != nullptr) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

bool GroupStore::exec_sql(const char* sql) {
    char* err = nullptr;
    const int rc = sqlite3_exec(db_, sql, nullptr, nullptr, &err);
    if (rc != SQLITE_OK) {
        last_error_ = err != nullptr ? err : sqlite3_errmsg(db_);
        if (err != nullptr) sqlite3_free(err);
        return false;
    }
    return true;
}

bool GroupStore::ok() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return db_ != nullptr;
}

std::string GroupStore::last_error() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_error_;
}

bool GroupStore::append(const GroupMessage& msg) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) return false;

    static constexpr const char* kSql =
        "INSERT OR IGNORE INTO group_messages ("
        "  group_id, message_id, user_id, time, message_seq,"
        "  nickname, card, role, title, content, segments_json, created_at"
        ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) {
        last_error_ = sqlite3_errmsg(db_);
        return false;
    }

    sqlite3_bind_int64(stmt, 1, msg.group_id);
    sqlite3_bind_int64(stmt, 2, msg.message_id);
    sqlite3_bind_int64(stmt, 3, msg.user_id);
    sqlite3_bind_int64(stmt, 4, msg.time);
    sqlite3_bind_int64(stmt, 5, msg.message_seq);
    bind_text(stmt, 6, msg.nickname);
    bind_text(stmt, 7, msg.card);
    bind_text(stmt, 8, msg.role);
    bind_text(stmt, 9, msg.title);
    bind_text(stmt, 10, msg.content);
    bind_text(stmt, 11, msg.segments_json);
    sqlite3_bind_int64(stmt, 12, static_cast<sqlite3_int64>(std::time(nullptr)));

    const int rc = sqlite3_step(stmt);
    bool inserted = false;
    if (rc == SQLITE_DONE) {
        inserted = sqlite3_changes(db_) > 0;
    } else {
        last_error_ = sqlite3_errmsg(db_);
    }
    sqlite3_finalize(stmt);
    return inserted;
}

std::vector<GroupMessage> GroupStore::recent(std::int64_t group_id, int limit) const {
    std::vector<GroupMessage> out;
    if (limit <= 0) return out;
    if (limit > 1000) limit = 1000;

    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) return out;

    const std::string sql = std::string("SELECT ") + kSelectColumns +
                            " FROM group_messages WHERE group_id = ?"
                            " ORDER BY time DESC, message_seq DESC, rowid DESC LIMIT ?;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        last_error_ = sqlite3_errmsg(db_);
        return out;
    }
    sqlite3_bind_int64(stmt, 1, group_id);
    sqlite3_bind_int(stmt, 2, limit);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        out.push_back(read_row(stmt));
    }
    sqlite3_finalize(stmt);
    // 查询按时间倒序取最新 N 条，这里翻回正序（旧→新）方便拼上下文
    std::reverse(out.begin(), out.end());
    return out;
}

std::vector<GroupMessage> GroupStore::search_messages(std::int64_t group_id,
                                                      const std::string& keyword,
                                                      std::int64_t filter_user_id,
                                                      std::int64_t since_time,
                                                      int limit) const {
    std::vector<GroupMessage> out;
    if (limit <= 0 || keyword.empty()) return out;
    if (limit > 50) limit = 50;

    // 转义 LIKE 通配符，避免用户输入的 % _ 被当作模式
    std::string pattern;
    pattern.reserve(keyword.size() + 2);
    pattern.push_back('%');
    for (char c : keyword) {
        if (c == '\\' || c == '%' || c == '_') pattern.push_back('\\');
        pattern.push_back(c);
    }
    pattern.push_back('%');

    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) return out;

    std::string sql = std::string("SELECT ") + kSelectColumns +
                      " FROM group_messages WHERE group_id = ? AND content LIKE ? ESCAPE '\\'";
    if (filter_user_id > 0) sql += " AND user_id = ?";
    if (since_time > 0) sql += " AND time >= ?";
    sql += " ORDER BY time DESC, message_seq DESC, rowid DESC LIMIT ?;";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        last_error_ = sqlite3_errmsg(db_);
        return out;
    }
    int idx = 1;
    sqlite3_bind_int64(stmt, idx++, group_id);
    bind_text(stmt, idx++, pattern);
    if (filter_user_id > 0) sqlite3_bind_int64(stmt, idx++, filter_user_id);
    if (since_time > 0) sqlite3_bind_int64(stmt, idx++, since_time);
    sqlite3_bind_int(stmt, idx, limit);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        out.push_back(read_row(stmt));
    }
    sqlite3_finalize(stmt);
    return out;
}

std::vector<GroupMessage> GroupStore::messages_before_user(std::int64_t group_id,
                                                           std::int64_t user_id,
                                                           std::int64_t anchor_time,
                                                           std::int64_t anchor_message_seq,
                                                           std::int64_t anchor_message_id,
                                                           int window_seconds, int limit) const {
    std::vector<GroupMessage> out;
    if (limit <= 0) return out;
    if (limit > 500) limit = 500;

    const std::int64_t since_time =
        window_seconds > 0 ? anchor_time - window_seconds : 0;

    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) return out;

    // 同一秒内可能有多条消息：用 message_seq 判断是否早于触发消息；
    // anchor_message_seq == 0 时退化为只按时间比较。
    const std::string sql = std::string("SELECT ") + kSelectColumns +
                            " FROM group_messages"
                            " WHERE group_id = ? AND user_id = ?"
                            "   AND message_id <> ? AND time >= ?"
                            "   AND (time < ? OR (time = ? AND (? = 0 OR message_seq < ?)))"
                            " ORDER BY time DESC, message_seq DESC, rowid DESC LIMIT ?;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        last_error_ = sqlite3_errmsg(db_);
        return out;
    }
    sqlite3_bind_int64(stmt, 1, group_id);
    sqlite3_bind_int64(stmt, 2, user_id);
    sqlite3_bind_int64(stmt, 3, anchor_message_id);
    sqlite3_bind_int64(stmt, 4, since_time);
    sqlite3_bind_int64(stmt, 5, anchor_time);
    sqlite3_bind_int64(stmt, 6, anchor_time);
    sqlite3_bind_int64(stmt, 7, anchor_message_seq);
    sqlite3_bind_int64(stmt, 8, anchor_message_seq);
    sqlite3_bind_int(stmt, 9, limit);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        out.push_back(read_row(stmt));
    }
    sqlite3_finalize(stmt);
    std::reverse(out.begin(), out.end());
    return out;
}

}  // namespace qlume
