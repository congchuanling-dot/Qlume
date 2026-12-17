#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "qlume/config.hpp"
#include "qlume/core/bot.hpp"
#include "qlume/core/onebot.hpp"
#include "qlume/net/ai.hpp"
#include "qlume/net/onebot_client.hpp"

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
    qlume::OnebotClient client(cfg->onebot.ws_url, cfg->onebot.access_token);
    qlume::BotEngine bot(cfg->debounce_ms, cfg->debounce_max_ms);

    // 防抖到期后的处理：调 AI → 分片 → 发送
    //todo：这个text，后续可能会有图片或者url，语音视频等，功能待补充
    bot.set_merge_callback([&](const qlume::SessionKey& key, const std::string& text) {
        const bool is_group = (key.type == qlume::MessageType::kGroup);
        //todo：上下文问题待解决
        std::vector<qlume::ChatMessage> messages;
        //todo：role改成枚举类型
        //todo：系统提示词需要包括人格等各种东西
        messages.push_back({"system", "你是一个友好的 QQ 聊天助手，回答简洁、自然。"});
        messages.push_back({"user", text});
        
        //todo：ai模型的reply需要校验敏感词等的情况
        //todo：要求ai可以回复表情包兄弟
        //todo：要求ai可以回复语音？
        const auto reply = ai.chat(messages);
        if (!reply || reply->empty()) {
            return;
        }
        //todo:分片太粗糙，让ai自己分片
        for (const auto& part : qlume::BotEngine::split_reply(*reply, cfg->split_chars)) {
            if (is_group) {
                client.send_group_msg(key.peer_id, part);
            } else {
                client.send_private_msg(key.peer_id, part);
            }
        }
    });

    // 收到消息 → 解析 → 交给业务引擎
    client.set_message_callback([&](const std::string& json_text) {
        auto msg = qlume::parse_message_event(json_text);
        if (msg) {
            bot.on_message(*msg);
        }
    });

    std::cout << "Qlume 启动，连接 " << cfg->onebot.ws_url << " ...\n";
    client.run();   // 阻塞运行，直到 stop()
    bot.stop();
    return 0;
}
