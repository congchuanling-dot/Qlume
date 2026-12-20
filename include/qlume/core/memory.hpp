#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "qlume/core/bot.hpp"
#include "qlume/net/ai.hpp"

namespace qlume {

// 长期记忆条目（按"人"= sender QQ 维度持久化）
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

// 短期（会话滑窗 + 滚动摘要）与长期（结构化记忆）的统一管理，带 JSON 持久化
class MemoryManager {
public:
    MemoryManager(std::string data_dir, int max_history);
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

    // ---- 长期记忆 ----
    std::vector<MemoryFact> snapshot(std::int64_t user_id) const;   // 某人的全部记忆（副本）
    std::vector<MemoryFact> retrieve(std::int64_t user_id, const std::string& query, int top_k);
    void add_fact(std::int64_t user_id, MemoryFact fact);
    void update_fact(std::int64_t user_id, std::int64_t id, const std::string& content);
    void delete_fact(std::int64_t user_id, std::int64_t id);

    // ---- 对话编排（LLM 记忆处理的内聚入口） ----
    // 组装一次完整请求：persona + 群上下文 + 长期记忆 + 滚动摘要 + 近期历史 + 当前消息
    // image_urls 为当前消息附带的多模态图片（base64 data URL），空则纯文本
    // group_context 为群聊 @ 时注入的最近消息上下文（私聊为空）
    std::vector<ChatMessage> build_prompt(std::int64_t user_id, const SessionKey& key,
                                          const std::string& persona, const std::string& text,
                                          const std::vector<std::string>& image_urls,
                                          const std::string& group_context);
    // 记录本轮对话，并在滑窗溢出时用 LLM 做滚动总结 + 长期记忆巩固
    void record_and_consolidate(AiClient& ai, const SessionKey& key, std::int64_t user_id,
                                const std::string& user_text, const std::string& reply);

    // ---- 持久化 ----
    void load();
    void save() const;

private:
    struct SessionMemory {
        std::deque<ChatMessage> history;
        std::vector<std::pair<Role, std::string>> evictions;
        std::string summary;
    };

    std::string data_dir_;
    int max_history_;

    mutable std::mutex mutex_;
    std::unordered_map<SessionKey, SessionMemory, SessionKeyHash> sessions_;
    std::unordered_map<std::int64_t, std::vector<MemoryFact>> facts_;
    std::int64_t next_fact_id_ = 1;
};

}  // namespace qlume
