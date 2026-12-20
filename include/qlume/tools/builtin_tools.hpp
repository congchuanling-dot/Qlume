#pragma once

#include "qlume/config.hpp"
#include "qlume/core/agent.hpp"
#include "qlume/core/group_store.hpp"

namespace qlume {

// 按配置一次性注册所有内置 Agent 工具：
// search_group_history / fetch_url / reposcope（可选）/ biliscope（可选）/ web_search（可选）
void register_builtin_tools(ToolRegistry& registry, const AppConfig& cfg,
                            const GroupStore& store);

}  // namespace qlume
