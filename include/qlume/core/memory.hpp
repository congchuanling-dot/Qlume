#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "qlume/core/bot.hpp"
#include "qlume/core/intent.hpp"
#include "qlume/net/ai.hpp"

struct sqlite3;   // 前置声明，避免头文件引入 sqlite3.h

namespace qlume {

// 长期记忆条目（按"人 + 语境"维度持久化：私聊与各群互相隔离）
struct MemoryFact {
    std::int64_t id = 0;
    std::string category;              // identity / preference / fact / event / relation / other
    std::string content;
    std::vector<std::string> keywords;
    double importance = 0.5;           // 0~1
    int hit_count = 0;
    std::int64_t created_at = 0;       // epoch 秒
    std::int64_t updated_at = 0;
    std::int64_t last_accessed_at = 0;
};

// 短期（会话滑窗 + 滚动摘要）与长期（结构化记忆）的统一管理。
// 持久化使用 SQLite 增量写入（memory_sessions / memory_turns / memory_facts 表），
// 首次启动时会兼容导入旧版 sessions.json / memory.json。
class MemoryManager {
public:
    MemoryManager(std::string data_dir, int max_history, std::string db_path = {});
    ~MemoryManager();

    MemoryManager(const MemoryManager&) = delete;
    MemoryManager& operator=(const MemoryManager&) = delete;

    // ---- 短期记忆 ----
    void add_turn(const SessionKey& key, Role role, const std::string& content);
    std::vector<ChatMessage> window(const SessionKey& key) const;   // 当前滑窗（副本）
    std::string summary(const SessionKey& key) const;               // 滚动摘要
    void set_summary(const SessionKey& key, const std::string& s);
    // 取出被挤出滑窗、待总结的对话（一次性取走并清空）
    std::vector<std::pair<Role, std::string>> take_evictions(const SessionKey& key);

    // ---- 长期记忆（scope 为空或 "private" 表示私聊；群聊使用 "group:<群号>"） ----
    std::vector<MemoryFact> snapshot(std::int64_t user_id,
                                     const std::string& scope = "private") const;
    using Embed = std::function<std::vector<std::vector<float>>(const std::vector<std::string>&)>;
    std::vector<MemoryFact> retrieve(std::int64_t user_id, const std::string& query, int top_k,
                                     const std::string& scope = "private", const Embed& embed = {});
    void add_fact(std::int64_t user_id, MemoryFact fact,
                  const std::string& scope = "private");
    void update_fact(std::int64_t user_id, std::int64_t id, const std::string& content,
                     const std::string& scope = "private");
    void delete_fact(std::int64_t user_id, std::int64_t id,
                     const std::string& scope = "private");

    // id 为 0 新增，非零时空内容删除，否则纠正并锁定为人工记忆。
    bool edit_fact(std::int64_t user_id, const std::string& scope, std::int64_t id,
                   const std::string& content);
    static std::string fact_scope(const SessionKey& key);

    // ---- 对话编排（LLM 记忆处理的内聚入口） ----
    // 组装一次完整请求：persona + 群上下文 + 长期记忆 + 滚动摘要 + 近期历史 + 当前消息
    // image_urls 为当前消息附带的多模态图片（base64 data URL），空则纯文本
    // group_context 为群聊 @ 时注入的最近消息上下文（私聊为空）
    std::vector<ChatMessage> build_prompt(std::int64_t user_id, const SessionKey& key,
                                          const std::string& persona, const std::string& text,
                                          const std::vector<std::string>& image_urls,
                                          const std::string& group_context,
                                          const Embed& embed = {}, bool recall = true,
                                          std::vector<MemoryFact>* selected = nullptr);
    void confirm_recall(std::int64_t user_id, const std::string& scope,
                        const std::vector<MemoryFact>& selected);
    // 记录本轮对话，并在滑窗溢出时用 LLM 做滚动总结 + 长期记忆巩固
    void record_and_consolidate(AiClient& ai, const SessionKey& key, std::int64_t user_id,
                                const std::string& user_text, const std::string& reply);
    // 仅同步记录本轮对话（不做 LLM），溢出条目由调用方稍后异步总结
    void record_turns(const SessionKey& key, const std::string& user_text,
                      const std::string& reply);
    // 对已经取出的溢出对话做摘要 + 长期记忆巩固（可放到后台线程执行）
    std::vector<SessionKey> pending_sessions() const;
    bool flush_pending(AiClient& ai, const SessionKey& key);
    bool consolidate_evictions(AiClient& ai, const SessionKey& key, std::int64_t user_id,
                               const std::vector<std::pair<Role, std::string>>& evictions,
                               std::int64_t last = 0);

    // ---- 持久化（SQLite 为增量写入；save 保留用于兼容旧调用） ----
    void load();
    void save() const;

private:
    struct SessionMemory {
        std::deque<ChatMessage> history;
        std::vector<std::pair<Role, std::string>> evictions;
        std::string summary;
    };

    std::int64_t revision_ = -1;
    void refresh_facts();
    void read_facts();
    bool open_db();
    void transaction(const std::function<void()>& action);
    bool exec_sql(const char* sql);
    void prune_turns(const std::string& scope_key);
    void import_legacy_json();

    std::string data_dir_;
    int max_history_;
    std::string db_path_;
    sqlite3* db_ = nullptr;

    mutable std::recursive_mutex mutex_;
    std::unordered_map<SessionKey, SessionMemory, SessionKeyHash> sessions_;
    // key = "<user_id>|<scope>"
    std::unordered_map<std::string, std::vector<MemoryFact>> facts_;
    std::unordered_map<std::int64_t, TextVector> vectors_;
    std::unordered_map<std::int64_t, std::vector<float>> dense_;
    std::vector<float> encode_query(const std::string& key, const std::string& query,
                                    const Embed& embed);
    std::int64_t next_fact_id_ = 1;
};

}  // namespace qlume
