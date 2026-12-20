#include "qlume/core/memory.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <optional>

#include <nlohmann/json.hpp>

namespace qlume {

namespace {

std::string session_key_str(const SessionKey& key) {
    const std::string prefix = (key.type == MessageType::kPrivate) ? "private:" : "group:";
    return prefix + std::to_string(key.peer_id);
}

std::int64_t now_epoch() {
    return static_cast<std::int64_t>(std::time(nullptr));
}

void ensure_dir(const std::string& path) {
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
}

// 原子写：先写临时文件再 rename，避免写一半崩溃留下坏文件
void atomic_write(const std::string& path, const std::string& content) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary);
        out << content;
    }
    std::rename(tmp.c_str(), path.c_str());
}

// 从 LLM 输出中剥离可能的 ```json 围栏，取出 {} 部分
std::string extract_json(const std::string& s) {
    const auto a = s.find('{');
    const auto b = s.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b < a) return {};
    return s.substr(a, b - a + 1);
}

// 把被挤出滑窗的旧对话压缩成滚动摘要
std::optional<std::string> summarize(AiClient& ai, const std::string& prev_summary,
                                     const std::string& turns_text) {
    std::vector<ChatMessage> msgs;
    msgs.push_back({Role::kSystem,
        "你是对话摘要助手。把对话压缩成简洁要点，保留关键事实、用户偏好、未完成事项。"
        "用中文，不超过 150 字，只输出摘要本身。"});
    std::string user;
    if (!prev_summary.empty()) user += "此前的摘要：" + prev_summary + "\n";
    user += "新对话：\n" + turns_text;
    msgs.push_back({Role::kUser, std::move(user)});
    return ai.chat(msgs);
}

// 长期记忆巩固结果
struct Consolidation {
    std::vector<MemoryFact> add;
    std::vector<std::pair<std::int64_t, std::string>> update;
    std::vector<std::int64_t> remove;
};

std::optional<Consolidation> consolidate(AiClient& ai,
                                         const std::vector<MemoryFact>& facts,
                                         const std::string& turns_text) {
    std::string existing = "（空）\n";
    if (!facts.empty()) {
        existing.clear();
        for (const auto& f : facts) existing += std::to_string(f.id) + ": " + f.content + "\n";
    }

    std::vector<ChatMessage> msgs;
    msgs.push_back({Role::kSystem,
        "你是长期记忆管理助手。根据已有记忆和新对话，提取值得长期记住的信息"
        "（用户身份、偏好、重要事实、事件、关系等）。严格只输出 JSON，不要任何解释：\n"
        "{\"add\":[{\"category\":\"\",\"content\":\"\",\"keywords\":[\"\"],\"importance\":0.5}],"
        "\"update\":[{\"id\":0,\"content\":\"\"}],\"delete\":[0]}\n"
        "add 存全新信息；update 用 id 修正已有记忆；delete 放过时/矛盾的 id；寒暄忽略。"});
    msgs.push_back({Role::kUser,
        "已有记忆(id: 内容)：\n" + existing + "\n新对话：\n" + turns_text});
    const auto raw = ai.chat(msgs);
    if (!raw) return std::nullopt;

    const std::string json_text = extract_json(*raw);
    if (json_text.empty()) return std::nullopt;

    try {
        const auto j = nlohmann::json::parse(json_text);
        Consolidation out;
        for (const auto& item : j.value("add", nlohmann::json::array())) {
            MemoryFact f;
            f.category = item.value("category", "other");
            f.content = item.value("content", "");
            f.importance = item.value("importance", 0.5);
            for (const auto& kw : item.value("keywords", nlohmann::json::array())) {
                if (kw.is_string()) f.keywords.push_back(kw.get<std::string>());
            }
            if (!f.content.empty()) out.add.push_back(std::move(f));
        }
        for (const auto& item : j.value("update", nlohmann::json::array())) {
            const std::int64_t id = item.value("id", std::int64_t{0});
            const std::string content = item.value("content", "");
            if (id > 0 && !content.empty()) out.update.emplace_back(id, content);
        }
        for (const auto& id : j.value("delete", nlohmann::json::array())) {
            if (id.is_number_integer()) out.remove.push_back(id.get<std::int64_t>());
        }
        return out;
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

}  // namespace

MemoryManager::MemoryManager(std::string data_dir, int max_history)
    : data_dir_(std::move(data_dir)), max_history_(max_history < 1 ? 20 : max_history) {
    ensure_dir(data_dir_);
    load();
}

MemoryManager::~MemoryManager() {
    save();
}

void MemoryManager::add_turn(const SessionKey& key, Role role, const std::string& content) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& sess = sessions_[key];
    sess.history.push_back({role, content});
    while (static_cast<int>(sess.history.size()) > max_history_) {
        const auto front = sess.history.front();
        sess.evictions.push_back({front.role, front.content});
        sess.history.pop_front();
    }
}

std::vector<ChatMessage> MemoryManager::window(const SessionKey& key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(key);
    if (it == sessions_.end()) return {};
    return {it->second.history.begin(), it->second.history.end()};
}

std::string MemoryManager::summary(const SessionKey& key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(key);
    return (it == sessions_.end()) ? std::string{} : it->second.summary;
}

void MemoryManager::set_summary(const SessionKey& key, const std::string& s) {
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_[key].summary = s;
}

std::vector<std::pair<Role, std::string>> MemoryManager::take_evictions(const SessionKey& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& sess = sessions_[key];
    std::vector<std::pair<Role, std::string>> out;
    out.swap(sess.evictions);
    return out;
}

std::vector<MemoryFact> MemoryManager::snapshot(std::int64_t user_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = facts_.find(user_id);
    if (it == facts_.end()) return {};
    return it->second;
}

std::vector<MemoryFact> MemoryManager::retrieve(std::int64_t user_id, const std::string& query,
                                                int top_k) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& list = facts_[user_id];
    if (list.empty()) return {};

    const std::int64_t now = now_epoch();
    std::vector<std::pair<double, std::size_t>> scored;
    scored.reserve(list.size());
    for (std::size_t i = 0; i < list.size(); ++i) {
        const auto& f = list[i];
        double score = f.importance;
        for (const auto& kw : f.keywords) {
            if (!kw.empty() && query.find(kw) != std::string::npos) score += 2.0;
        }
        if (f.last_accessed_at != 0) {
            const double days = static_cast<double>(now - f.last_accessed_at) / 86400.0;
            if (days >= 0.0 && days < 30.0) score += 0.3 * (1.0 - days / 30.0);
        }
        score += std::min(1.0, f.hit_count * 0.05);
        scored.emplace_back(score, i);
    }
    std::sort(scored.begin(), scored.end(),
              [](const auto& a, const auto& b) { return a.first > b.first; });

    std::vector<MemoryFact> out;
    const std::size_t k = (top_k <= 0) ? 0 : static_cast<std::size_t>(top_k);
    for (std::size_t i = 0; i < scored.size() && i < k; ++i) {
        const std::size_t idx = scored[i].second;
        list[idx].hit_count += 1;
        list[idx].last_accessed_at = now;
        out.push_back(list[idx]);
    }
    return out;
}

void MemoryManager::add_fact(std::int64_t user_id, MemoryFact fact) {
    std::lock_guard<std::mutex> lock(mutex_);
    fact.id = next_fact_id_++;
    const std::int64_t now = now_epoch();
    fact.created_at = now;
    fact.updated_at = now;
    fact.last_accessed_at = 0;
    fact.hit_count = 0;
    facts_[user_id].push_back(std::move(fact));
}

void MemoryManager::update_fact(std::int64_t user_id, std::int64_t id, const std::string& content) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = facts_.find(user_id);
    if (it == facts_.end()) return;
    for (auto& f : it->second) {
        if (f.id == id) {
            f.content = content;
            f.updated_at = now_epoch();
            return;
        }
    }
}

void MemoryManager::delete_fact(std::int64_t user_id, std::int64_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = facts_.find(user_id);
    if (it == facts_.end()) return;
    auto& list = it->second;
    list.erase(std::remove_if(list.begin(), list.end(),
                              [id](const MemoryFact& f) { return f.id == id; }),
               list.end());
}

void MemoryManager::load() {
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_.clear();
    facts_.clear();
    next_fact_id_ = 1;

    {
        std::ifstream in(data_dir_ + "/sessions.json");
        if (in) {
            try {
                const auto j = nlohmann::json::parse(in);
                for (auto it = j.begin(); it != j.end(); ++it) {
                    SessionKey key;
                    const std::string& name = it.key();
                    if (name.rfind("private:", 0) == 0) {
                        key.type = MessageType::kPrivate;
                        key.peer_id = std::stoll(name.substr(8));
                    } else if (name.rfind("group:", 0) == 0) {
                        key.type = MessageType::kGroup;
                        key.peer_id = std::stoll(name.substr(6));
                    } else {
                        continue;
                    }
                    SessionMemory sm;
                    sm.summary = it.value().value("summary", "");
                    for (const auto& m : it.value().value("history", nlohmann::json::array())) {
                        sm.history.push_back({role_from_string(m.value("role", "user")),
                                              m.value("content", "")});
                    }
                    sessions_[key] = std::move(sm);
                }
            } catch (const nlohmann::json::exception&) {
            } catch (const std::exception&) {
            }
        }
    }

    {
        std::ifstream in(data_dir_ + "/memory.json");
        if (in) {
            try {
                const auto j = nlohmann::json::parse(in);
                for (auto it = j.begin(); it != j.end(); ++it) {
                    const std::int64_t uid = std::stoll(it.key());
                    std::vector<MemoryFact> list;
                    for (const auto& f : it.value()) {
                        MemoryFact fact;
                        fact.id = f.value("id", std::int64_t{0});
                        fact.category = f.value("category", "");
                        fact.content = f.value("content", "");
                        fact.keywords = f.value("keywords", std::vector<std::string>{});
                        fact.importance = f.value("importance", 0.5);
                        fact.hit_count = f.value("hit_count", 0);
                        fact.created_at = f.value("created_at", std::int64_t{0});
                        fact.updated_at = f.value("updated_at", std::int64_t{0});
                        fact.last_accessed_at = f.value("last_accessed_at", std::int64_t{0});
                        next_fact_id_ = std::max(next_fact_id_, fact.id + 1);
                        list.push_back(std::move(fact));
                    }
                    facts_[uid] = std::move(list);
                }
            } catch (const nlohmann::json::exception&) {
            } catch (const std::exception&) {
            }
        }
    }
}

void MemoryManager::save() const {
    std::lock_guard<std::mutex> lock(mutex_);
    ensure_dir(data_dir_);

    {
        nlohmann::json j = nlohmann::json::object();
        for (const auto& kv : sessions_) {
            nlohmann::json entry;
            entry["summary"] = kv.second.summary;
            for (const auto& m : kv.second.history) {
                entry["history"].push_back({{"role", role_to_string(m.role)},
                                            {"content", m.content}});
            }
            j[session_key_str(kv.first)] = std::move(entry);
        }
        atomic_write(data_dir_ + "/sessions.json", j.dump(2));
    }

    {
        nlohmann::json j = nlohmann::json::object();
        for (const auto& kv : facts_) {
            nlohmann::json arr = nlohmann::json::array();
            for (const auto& f : kv.second) {
                arr.push_back({{"id", f.id},
                               {"category", f.category},
                               {"content", f.content},
                               {"keywords", f.keywords},
                               {"importance", f.importance},
                               {"hit_count", f.hit_count},
                               {"created_at", f.created_at},
                               {"updated_at", f.updated_at},
                               {"last_accessed_at", f.last_accessed_at}});
            }
            j[std::to_string(kv.first)] = std::move(arr);
        }
        atomic_write(data_dir_ + "/memory.json", j.dump(2));
    }
}

std::vector<ChatMessage> MemoryManager::build_prompt(std::int64_t user_id, const SessionKey& key,
                                                     const std::string& persona,
                                                     const std::string& text,
                                                     const std::vector<std::string>& image_urls,
                                                     const std::string& group_context) {
    std::vector<ChatMessage> messages;
    messages.push_back({Role::kSystem, persona});

    if (!group_context.empty()) {
        messages.push_back({Role::kSystem, "群聊信息：\n" + group_context});
    }

    const auto facts = retrieve(user_id, text, 5);
    if (!facts.empty()) {
        std::string mem = "你关于这个用户的长期记忆：\n";
        for (const auto& f : facts) mem += "- " + f.content + "\n";
        messages.push_back({Role::kSystem, std::move(mem)});
    }

    const auto sum = summary(key);
    if (!sum.empty()) {
        messages.push_back({Role::kSystem, "此前的对话摘要：" + sum});
    }

    for (const auto& m : window(key)) messages.push_back(m);

    ChatMessage user_msg;
    user_msg.role = Role::kUser;
    user_msg.content = text;
    user_msg.image_urls = image_urls;
    messages.push_back(std::move(user_msg));
    return messages;
}

void MemoryManager::record_and_consolidate(AiClient& ai, const SessionKey& key,
                                           std::int64_t user_id, const std::string& user_text,
                                           const std::string& reply) {
    add_turn(key, Role::kUser, user_text);
    add_turn(key, Role::kAssistant, reply);

    auto evictions = take_evictions(key);
    if (evictions.empty()) return;

    std::string turns_text;
    for (const auto& [role, content] : evictions) {
        turns_text += (role == Role::kUser ? "用户: " : "助手: ") + content + "\n";
    }

    const auto new_summary = summarize(ai, summary(key), turns_text);
    if (new_summary) set_summary(key, *new_summary);

    const auto result = consolidate(ai, snapshot(user_id), turns_text);
    if (!result) return;
    for (const auto& f : result->add) add_fact(user_id, f);
    for (const auto& [id, content] : result->update) update_fact(user_id, id, content);
    for (const auto id : result->remove) delete_fact(user_id, id);
}

}  // namespace qlume
