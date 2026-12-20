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

    qlume::AiClient ai(cfg->ai.api_base, key_env, cfg->ai.model, cfg->ai.enable_web_search);
    qlume::OnebotClient client(cfg->onebot.ws_url, cfg->onebot.access_token,
                               cfg->heartbeat_timeout_ms,
                               cfg->onebot.http_url, cfg->onebot.http_access_token);
    qlume::BotEngine bot(cfg->debounce_ms, cfg->debounce_max_ms, cfg->worker_threads);
    qlume::MemoryManager memory(cfg->data_dir, cfg->max_history);
    qlume::Persona persona;
    std::atomic<std::int64_t> self_id{0};   // 机器人自身 QQ，从事件里学到

    bot.set_merge_callback([&](const qlume::MergedMessage& msg) {
        const bool is_group = (msg.key.type == qlume::MessageType::kGroup);
        const std::int64_t user_id = is_group ? msg.sender_id : msg.key.peer_id;

        // 图片多模态：消息直接携带的 + 引用（回复）消息里的，统一下载转 base64 data URL
        std::vector<std::string> data_urls;
        for (const auto& u : msg.image_urls) {
            if (auto d = client.fetch_image_data_url(u)) data_urls.push_back(*d);
        }
        for (const auto& u : client.fetch_quoted_images(msg.quoted_message_id)) {
            data_urls.push_back(u);
        }

        // 群上下文：群主/管理员身份 + 最近消息（带身份标注）+ 当前提问者身份
        std::string gctx;
        if (is_group) {
            gctx += client.fetch_group_roles(msg.key.peer_id);
            gctx += client.fetch_group_history(msg.key.peer_id, cfg->group_context_limit, self_id);
            if (!msg.sender_name.empty()) {
                gctx += "当前提问者：" + msg.sender_name;
                if (msg.sender_role == "owner") gctx += "（群主）";
                else if (msg.sender_role == "admin") gctx += "（管理员）";
                gctx += "\n";
            }
        }

        const auto messages = memory.build_prompt(user_id, msg.key, persona.get(cfg->persona_path),
                                                  msg.text, data_urls, gctx);
        // 流式接收完整回复（底层 SSE，避免长回复整体等待超时）
        const auto reply = ai.chat_stream(messages);
        if (!reply || reply->empty()) return;

        // 静默：AI 明确请求不回（[[noreply]]）
        if (qlume::is_noreply(*reply)) return;

        const std::string mem_text = msg.text.empty() ? "[图片]" : msg.text;
        memory.record_and_consolidate(ai, msg.key, user_id, mem_text, *reply);
        memory.save();

        // 多气泡 [[split]] + 表情/分片 + 群聊引用回复
        bool first_msg = true;
        for (const auto& bubble : qlume::split_bubbles(*reply, 6)) {
            const auto reply_msgs = qlume::build_reply(bubble, cfg->split_chars);
            for (const auto& segs : reply_msgs) {
                auto parts = segs;
                if (is_group && first_msg && msg.message_id > 0) {
                    parts.insert(parts.begin(), {qlume::ReplySegment::Kind::kReply,
                                                 std::to_string(msg.message_id)});
                }
                first_msg = false;
                if (is_group) client.send_group_msg(msg.key.peer_id, parts);
                else client.send_private_msg(msg.key.peer_id, parts);
            }
        }
    });

    client.set_message_callback([&](const std::string& json_text) {
        auto msg = qlume::parse_message_event(json_text);
        if (msg) {
            self_id = msg->self_id;
            bot.on_message(*msg);
        }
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
