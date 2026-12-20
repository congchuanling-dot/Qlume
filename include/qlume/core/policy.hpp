#pragma once

#include <cstdint>

#include "qlume/config.hpp"
#include "qlume/core/onebot.hpp"

namespace qlume {

// 消息发送者权限等级：当前内置工具对 guest 也开放，owner/full_access 区分保留给后续敏感功能
enum class SenderRole { kOwner, kFullAccess, kGuest, kBlocked };

// 根据配置判定一条消息发送者的权限：
// - ignored_users 始终拦截；
// - allowed_groups 非空时，未列出的群一律拦截（包括 owner）；
// - allowed_users 非空时，非 owner/full 的私聊发送者需在白名单内；
// - 其余可交互用户为 guest。
SenderRole resolve_sender_role(const AppConfig& cfg, MessageType type, std::int64_t peer_id,
                               std::int64_t user_id);

// 工具是否允许当前权限使用（allow_guest 为工具自身的游客可用标记）
bool tool_allowed_for_role(SenderRole role, bool allow_guest);

}  // namespace qlume
