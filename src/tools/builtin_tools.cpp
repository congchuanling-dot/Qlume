#include "qlume/tools/builtin_tools.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

#include "qlume/tools/biliscope_tool.hpp"
#include "qlume/tools/fetch_url_tool.hpp"
#include "qlume/tools/group_history_tool.hpp"
#include "qlume/tools/repo_tool.hpp"
#include "qlume/tools/web_search_tool.hpp"

namespace qlume {

void register_builtin_tools(ToolRegistry& registry, const AppConfig& cfg,
                            const GroupStore& store) {
    register_group_history_tool(registry, store, cfg.ignored_users);

    const FetchUrlClient fetch_url(cfg.fetch_url);
    fetch_url.register_tools(registry);

    const RepoScope repo_scope(cfg.reposcope);
    repo_scope.register_tools(registry);

    const BiliScope bili_scope(cfg.biliscope);
    bili_scope.register_tools(registry);

    std::string search_key;
    if (cfg.web_search.enabled) {
        const char* env = std::getenv(cfg.web_search.api_key_env.c_str());
        if (env != nullptr) search_key = env;
    }
    const WebSearchClient web_search(cfg.web_search, search_key);
    const std::size_t before_search = registry.specs().size();
    web_search.register_tools(registry, &cfg);
    if (cfg.web_search.enabled && registry.specs().size() == before_search) {
        std::cerr << "[tools] web_search 已启用但配置不完整（检查 provider / api_key_env）\n";
    }
}

}  // namespace qlume
