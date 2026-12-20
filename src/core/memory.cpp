#include "qlume/core/memory.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>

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

}  // namespace qlume
