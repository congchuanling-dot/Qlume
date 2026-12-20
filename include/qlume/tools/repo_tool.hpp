#pragma once

#include "qlume/config.hpp"
#include "qlume/core/agent.hpp"

namespace qlume {

// reposcope：只读 Git 仓库查询工具（配置白名单内的仓库）
// 支持 status / tree / find / search / read / log，禁止路径穿越与写操作。
class RepoScope {
public:
    explicit RepoScope(ReposcopeConfig config);

    void register_tools(ToolRegistry& registry) const;

private:
    ReposcopeConfig config_;
};

}  // namespace qlume
