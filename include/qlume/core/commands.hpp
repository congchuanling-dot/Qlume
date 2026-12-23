#pragma once

#include "qlume/core/activity.hpp"
#include "qlume/core/memory.hpp"

namespace qlume {

struct Command {
    std::string name, args;
};

Command parse_command(const std::string& text);

// 仅处理用户本人直接发送的命令，不向模型开放写接口。
std::optional<std::string> local_command(const Command& cmd, const SessionKey& key,
                                        Scope scope, MemoryManager& memory, ActivityStore& db,
                                        std::int64_t now, const std::set<std::string>& paused);

}  // namespace qlume
