#pragma once

#include "qlume/config.hpp"
#include "qlume/core/agent.hpp"

namespace qlume {

// biliscope：像 Madoka 一样包装外部 bili CLI 的只读查询工具。
// 只允许 video / search / user / user-videos / hot / rank，不提供登录/写操作命令。
class BiliScope {
public:
    explicit BiliScope(BiliscopeConfig config);

    void register_tools(ToolRegistry& registry) const;

private:
    BiliscopeConfig config_;
};

}  // namespace qlume
