#pragma once

#include "qlume/core/agent.hpp"
#include "qlume/core/group_store.hpp"
// 工具实现统一放在 tools/ 包，依赖 core 领域模型与 util 通用工具。

namespace qlume {

// 注册 search_group_history 工具：只在当前群范围内检索 SQLite 群消息历史
void register_group_history_tool(ToolRegistry& registry, const GroupStore& store,
                                 const std::vector<std::int64_t>& ignored = {});

}  // namespace qlume
