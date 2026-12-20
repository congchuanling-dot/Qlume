#include "qlume/core/policy.hpp"

#include <algorithm>

namespace qlume {

namespace {

bool contains_id(const std::vector<std::int64_t>& ids, std::int64_t id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

}  // namespace

SenderRole resolve_sender_role(const AppConfig& cfg, MessageType type, std::int64_t peer_id,
                               std::int64_t user_id) {
    if (contains_id(cfg.ignored_users, user_id)) return SenderRole::kBlocked;
    if (type != MessageType::kPrivate && type != MessageType::kGroup) {
        return SenderRole::kBlocked;
    }
    if (type == MessageType::kGroup && !cfg.allowed_groups.empty() &&
        !contains_id(cfg.allowed_groups, peer_id)) {
        return SenderRole::kBlocked;
    }
    const bool is_owner = contains_id(cfg.owner_qq, user_id);
    const bool is_full = contains_id(cfg.full_access_qq, user_id);
    if (type == MessageType::kPrivate && !cfg.allowed_users.empty() && !is_owner && !is_full &&
        !contains_id(cfg.allowed_users, user_id)) {
        return SenderRole::kBlocked;
    }
    if (is_owner) return SenderRole::kOwner;
    if (is_full) return SenderRole::kFullAccess;
    return SenderRole::kGuest;
}

bool tool_allowed_for_role(SenderRole role, bool allow_guest) {
    if (role == SenderRole::kBlocked) return false;
    if (role == SenderRole::kOwner || role == SenderRole::kFullAccess) return true;
    return allow_guest;
}

}  // namespace qlume
