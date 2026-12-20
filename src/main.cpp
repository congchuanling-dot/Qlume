#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "qlume/config.hpp"
#include "qlume/core/bot.hpp"
#include "qlume/core/memory.hpp"
#include "qlume/core/onebot.hpp"
#include "qlume/net/ai.hpp"
#include "qlume/net/onebot_client.hpp"

// Ctrl+C 优雅退出：控制台信号处理只置标志，由主线程完成收尾
std::atomic<bool> g_stop{false};

BOOL WINAPI ctrl_handler(DWORD) {
    g_stop = true;
    return TRUE;
}

namespace {

constexpr const char* kDefaultPersona = "你是一个友好的 QQ 聊天助手，回答简洁、自然。";

// persona.md 热加载：文件 mtime 变化时重新读取
struct Persona {
    std::string get(const std::string& path) {
        std::lock_guard<std::mutex> lock(mu_);
        reload(path);
        return text_;
    }

private:
    void reload(const std::string& path) {
        std::error_code ec;
        const auto t = std::filesystem::last_write_time(path, ec);
        if (ec) return;   // 文件不存在，保留默认
        if (t == mtime_) return;
        std::ifstream in(path);
        if (!in) return;
        std::ostringstream ss;
        ss << in.rdbuf();
        const std::string s = ss.str();
        if (!s.empty()) {
            text_ = s;
            mtime_ = t;
        }
    }

    std::string text_ = kDefaultPersona;
    std::filesystem::file_time_type mtime_{};
    std::mutex mu_;
};

// 从 LLM 输出中剥离可能的 ```json 围栏，取出 {} 部分
std::string extract_json(const std::string& s) {
    const auto a = s.find('{');
    const auto b = s.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b < a) return {};
    return s.substr(a, b - a + 1);
}

// 短期记忆：把挤出的旧对话压缩成滚动摘要
std::optional<std::string> summarize(qlume::AiClient& ai, const std::string& prev_summary,
                                     const std::string& turns_text) {
    std::vector<qlume::ChatMessage> msgs;
    msgs.push_back({qlume::Role::kSystem,
        "你是对话摘要助手。把对话压缩成简洁要点，保留关键事实、用户偏好、未完成事项。"
        "用中文，不超过 150 字，只输出摘要本身。"});
    std::string user;
    if (!prev_summary.empty()) user += "此前的摘要：" + prev_summary + "\n";
    user += "新对话：\n" + turns_text;
    msgs.push_back({qlume::Role::kUser, std::move(user)});
    return ai.chat(msgs);
}

// 长期记忆巩固结果
struct Consolidation {
    std::vector<qlume::MemoryFact> add;
    std::vector<std::pair<std::int64_t, std::string>> update;
    std::vector<std::int64_t> remove;
};

std::optional<Consolidation> consolidate(qlume::AiClient& ai,
                                         const std::vector<qlume::MemoryFact>& facts,
                                         const std::string& turns_text) {
    std::string existing = "（空）\n";
    if (!facts.empty()) {
        existing.clear();
        for (const auto& f : facts) existing += std::to_string(f.id) + ": " + f.content + "\n";
    }

    std::vector<qlume::ChatMessage> msgs;
    msgs.push_back({qlume::Role::kSystem,
        "你是长期记忆管理助手。根据已有记忆和新对话，提取值得长期记住的信息"
        "（用户身份、偏好、重要事实、事件、关系等）。严格只输出 JSON，不要任何解释：\n"
        "{\"add\":[{\"category\":\"\",\"content\":\"\",\"keywords\":[\"\"],\"importance\":0.5}],"
        "\"update\":[{\"id\":0,\"content\":\"\"}],\"delete\":[0]}\n"
        "add 存全新信息；update 用 id 修正已有记忆；delete 放过时/矛盾的 id；寒暄忽略。"});
    msgs.push_back({qlume::Role::kUser,
        "已有记忆(id: 内容)：\n" + existing + "\n新对话：\n" + turns_text});
    const auto raw = ai.chat(msgs);
    if (!raw) return std::nullopt;

    const std::string json_text = extract_json(*raw);
    if (json_text.empty()) return std::nullopt;

    try {
        const auto j = nlohmann::json::parse(json_text);
        Consolidation out;
        for (const auto& item : j.value("add", nlohmann::json::array())) {
            qlume::MemoryFact f;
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

int main(int argc, char* argv[]) {
    const bool check_only = argc > 1 && std::string{argv[1]} == "--check";

    const auto cfg = qlume::load_config("config/config.json");
    if (!cfg) {
        std::cerr << "无法加载配置 config/config.json（先复制 example 并填写）\n";
        return 1;
    }
    const auto err = qlume::validate_config(*cfg);
    if (!err.empty()) {
        std::cerr << "配置错误: " << err << '\n';
        return 1;
    }

    if (check_only) {
        std::cout << "config check OK\n";
        return 0;
    }

    // AI 密钥从环境变量读取，不写死在配置里
    const char* key_env = std::getenv(cfg->ai.api_key_env.c_str());
    if (key_env == nullptr || key_env[0] == '\0') {
        std::cerr << "未设置环境变量 " << cfg->ai.api_key_env << '\n';
        return 1;
    }

    qlume::AiClient ai(cfg->ai.api_base, key_env, cfg->ai.model);
    qlume::OnebotClient client(cfg->onebot.ws_url, cfg->onebot.access_token,
                               cfg->heartbeat_timeout_ms);
    qlume::BotEngine bot(cfg->debounce_ms, cfg->debounce_max_ms, cfg->worker_threads);
    qlume::MemoryManager memory(cfg->data_dir, cfg->max_history);
    Persona persona;

    bot.set_merge_callback([&](const qlume::SessionKey& key, std::int64_t sender_id,
                               const std::string& text) {
        const bool is_group = (key.type == qlume::MessageType::kGroup);
        const std::int64_t user_id = is_group ? sender_id : key.peer_id;

        // 组装上下文：persona + 长期记忆 + 滚动摘要 + 近期历史 + 当前消息
        std::vector<qlume::ChatMessage> messages;
        messages.push_back({qlume::Role::kSystem, persona.get(cfg->persona_path)});

        const auto facts = memory.retrieve(user_id, text, 5);
        if (!facts.empty()) {
            std::string mem = "你关于这个用户的长期记忆：\n";
            for (const auto& f : facts) mem += "- " + f.content + "\n";
            messages.push_back({qlume::Role::kSystem, std::move(mem)});
        }

        const auto sum = memory.summary(key);
        if (!sum.empty()) {
            messages.push_back({qlume::Role::kSystem, "此前的对话摘要：" + sum});
        }

        for (const auto& m : memory.window(key)) messages.push_back(m);
        messages.push_back({qlume::Role::kUser, text});

        const auto reply = ai.chat(messages);
        if (!reply || reply->empty()) return;

        // 记录本轮到短期记忆
        memory.add_turn(key, qlume::Role::kUser, text);
        memory.add_turn(key, qlume::Role::kAssistant, *reply);

        // 处理被挤出窗口的旧对话：滚动总结 + 长期记忆巩固
        auto evictions = memory.take_evictions(key);
        if (!evictions.empty()) {
            std::string turns_text;
            for (const auto& [role, content] : evictions) {
                turns_text += (role == qlume::Role::kUser ? "用户: " : "助手: ") + content + "\n";
            }

            const auto new_summary = summarize(ai, memory.summary(key), turns_text);
            if (new_summary) memory.set_summary(key, *new_summary);

            const auto result = consolidate(ai, memory.snapshot(user_id), turns_text);
            if (result) {
                for (const auto& f : result->add) memory.add_fact(user_id, f);
                for (const auto& [id, content] : result->update) {
                    memory.update_fact(user_id, id, content);
                }
                for (const auto id : result->remove) memory.delete_fact(user_id, id);
            }
        }

        memory.save();

        // 分片发送
        for (const auto& part : qlume::BotEngine::split_reply(*reply, cfg->split_chars)) {
            if (is_group) client.send_group_msg(key.peer_id, part);
            else client.send_private_msg(key.peer_id, part);
        }
    });

    client.set_message_callback([&](const std::string& json_text) {
        auto msg = qlume::parse_message_event(json_text);
        if (msg) bot.on_message(*msg);
    });

    SetConsoleCtrlHandler(ctrl_handler, TRUE);

    std::cout << "Qlume 启动，连接 " << cfg->onebot.ws_url << " ...\n";
    std::thread run_thread([&] { client.run(); });

    // 主线程等待退出信号（Ctrl+C）
    while (!g_stop) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    client.stop();      // 触发 run() 返回（含自动重连循环退出）
    run_thread.join();
    bot.stop();         // 等待在途 AI 调用完成
    memory.save();      // 落盘会话历史与长期记忆
    std::cout << "Qlume 已退出\n";
    return 0;
}
