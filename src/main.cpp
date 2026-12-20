#include <atomic>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

#include "qlume/config.hpp"
#include "qlume/core/bot.hpp"
#include "qlume/core/memory.hpp"
#include "qlume/core/onebot.hpp"
#include "qlume/net/ai.hpp"
#include "qlume/net/onebot_client.hpp"
#include "qlume/persona.hpp"

// Ctrl+C 优雅退出：控制台信号处理只置标志，由主线程完成收尾
std::atomic<bool> g_stop{false};

BOOL WINAPI ctrl_handler(DWORD) {
    g_stop = true;
    return TRUE;
}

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
    qlume::Persona persona;

    bot.set_merge_callback([&](const qlume::SessionKey& key, std::int64_t sender_id,
                               const std::string& text,
                               const std::vector<std::string>& image_urls) {
        const bool is_group = (key.type == qlume::MessageType::kGroup);
        const std::int64_t user_id = is_group ? sender_id : key.peer_id;

        // 下载图片并转 base64 data URL（多模态输入）
        std::vector<std::string> data_urls;
        for (const auto& u : image_urls) {
            if (auto d = ai.fetch_image_data_url(u)) data_urls.push_back(*d);
        }

        const auto messages =
            memory.build_prompt(user_id, key, persona.get(cfg->persona_path), text, data_urls);
        // 流式接收完整回复（底层 SSE，避免长回复整体等待超时）
        const auto reply = ai.chat_stream(messages);
        if (!reply || reply->empty()) return;

        const std::string mem_text = text.empty() ? "[图片]" : text;
        memory.record_and_consolidate(ai, key, user_id, mem_text, *reply);
        memory.save();

        for (const auto& segs : qlume::build_reply(*reply, cfg->split_chars)) {
            if (is_group) client.send_group_msg(key.peer_id, segs);
            else client.send_private_msg(key.peer_id, segs);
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
