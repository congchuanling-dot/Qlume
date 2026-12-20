#include <cassert>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "qlume/config.hpp"
#include "qlume/core/agent.hpp"
#include "qlume/core/extractor.hpp"
#include "qlume/core/group_store.hpp"
#include "qlume/tools/biliscope_tool.hpp"
#include "qlume/tools/builtin_tools.hpp"
#include "qlume/tools/fetch_url_tool.hpp"
#include "qlume/tools/group_history_tool.hpp"
#include "qlume/tools/repo_tool.hpp"
#include "qlume/tools/web_search_tool.hpp"
#include "qlume/util/file_utils.hpp"
#include "qlume/util/time_utils.hpp"

namespace {

using namespace qlume;

// 打印工具输出，便于人工观察实际效果（Assert 仍负责判定对错）
void show(const std::string& label, const std::string& out) {
    std::cout << "\n===== " << label << " =====\n" << out;
    if (out.empty() || out.back() != '\n') std::cout << "\n";
}

GroupMessage make_msg(std::int64_t group_id, std::int64_t message_id, std::int64_t user_id,
                      std::int64_t time, const std::string& content) {
    GroupMessage m;
    m.group_id = group_id;
    m.message_id = message_id;
    m.user_id = user_id;
    m.time = time;
    m.message_seq = message_id;
    m.nickname = "用户" + std::to_string(user_id);
    m.card = "";
    m.role = "member";
    m.content = content;
    m.segments_json = "[]";
    return m;
}

bool contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

void test_fetch_url_offline() {
    std::cout << "\n########## fetch_url 离线校验 ##########\n";
    ToolRegistry reg;
    FetchUrlClient client(FetchUrlConfig{});
    client.register_tools(reg);
    assert(!reg.empty() && reg.specs()[0].name == "fetch_url");

    const std::vector<std::string> blocked_urls = {
        R"(http://127.0.0.1:3000/)",
        R"(http://localhost:3000/)",
        R"(http://169.254.169.254/latest/meta-data)",
        R"(http://[::1]/)",
        R"(http://10.0.0.1/)",
        R"(http://192.168.1.1/)",
        R"(http://172.16.0.1/)",
        R"(http://service.internal/)",
        R"(http://user@example.com/)",
    };
    for (const auto& url : blocked_urls) {
        const auto r = reg.execute("fetch_url", R"({"url":")" + url + R"("})");
        show("fetch_url 拦截 " + url, r + "\n");
        assert(contains(r, "失败"));
    }

    auto r = reg.execute("fetch_url", R"({"url":"ftp://example.com/a"})");
    assert(contains(r, "只支持"));
    r = reg.execute("fetch_url", R"({})");
    assert(contains(r, "缺少 url"));
    r = reg.execute("fetch_url", R"({"url":"http://example.com:99999/"})");
    assert(contains(r, "超出范围"));
    r = reg.execute("fetch_url", R"({"url":"http://example.com:abc/"})");
    assert(contains(r, "端口非法"));
    r = reg.execute("fetch_url", R"({"url":"http://example.com:0/"})");
    assert(contains(r, "超出范围"));

    // 这些是合法 URL，但配置了超短超时之外不做真实请求；只验证解析阶段没被判非法
    // （通过把 host 指向不存在域名触发 DNS 失败而不是格式错误）
    r = reg.execute("fetch_url", R"({"url":"https://qlume-no-such-host.example.invalid/"})");
    assert(contains(r, "失败"));
}

void test_reposcope_offline() {
    std::cout << "\n########## reposcope 离线查询 ##########\n";
    const std::string base = "build/.test_tools";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    ensure_directory(base + "/repo/src");
    ensure_directory(base + "/repo/docs");
    ensure_directory(base + "/repo/.git");
    {
        std::ofstream(base + "/repo/src/main.cpp")
            << "int main() {\n  return 42; // needle\n}\n";
        std::ofstream(base + "/repo/src/lines.txt")
            << "line1\nline2\nline3\nline4\nline5\n";
        std::ofstream(base + "/repo/src/blob.bin") << std::string("ab\0cd", 5);
        std::ofstream(base + "/repo/README.md") << "hello needle world\n";
        std::ofstream(base + "/repo/docs/guide.md") << "needle guide\n";
        std::ofstream(base + "/repo/.git/secret.txt") << "needle should not leak\n";
    }

    ReposcopeConfig cfg;
    cfg.enabled = true;
    cfg.default_repo = "demo";
    cfg.repos["demo"] = base + "/repo";
    RepoScope scope(cfg);
    ToolRegistry reg;
    scope.register_tools(reg);
    assert(!reg.empty() && reg.specs()[0].name == "reposcope");

    auto r = reg.execute("reposcope", R"({"command":"read","path":"src/main.cpp"})");
    show("reposcope read src/main.cpp", r + "\n");
    assert(contains(r, "needle"));
    assert(contains(r, "2:"));
    assert(contains(r, "3:"));

    // start/end 行号范围
    r = reg.execute("reposcope", R"({"command":"read","path":"src/lines.txt","start":2,"end":4})");
    show("reposcope read lines.txt 2-4", r + "\n");
    assert(contains(r, "2: line2"));
    assert(contains(r, "4: line4"));
    assert(!contains(r, "1: line1"));
    assert(!contains(r, "5: line5"));

    r = reg.execute("reposcope", R"({"command":"read","path":"../outside.txt"})");
    assert(contains(r, "失败"));
    r = reg.execute("reposcope", R"({"command":"read","path":".git/secret.txt"})");
    assert(contains(r, "失败"));
    r = reg.execute("reposcope", R"({"command":"read","path":"C:/Windows/win.ini"})");
    assert(contains(r, "失败"));
    r = reg.execute("reposcope", R"({"command":"read","path":"src/blob.bin"})");
    assert(contains(r, "二进制"));
    r = reg.execute("reposcope", R"({"command":"read","path":"src"})");
    assert(contains(r, "失败"));
    r = reg.execute("reposcope", R"({"command":"read","path":"no_such_file.txt"})");
    assert(contains(r, "失败"));

    r = reg.execute("reposcope", R"({"command":"tree"})");
    show("reposcope tree (depth=2)", r + "\n");
    assert(contains(r, "src/"));
    assert(!contains(r, ".git"));
    r = reg.execute("reposcope", R"({"command":"tree","path":"src","depth":1})");
    assert(contains(r, "lines.txt"));
    assert(!contains(r, "repo/README.md"));

    r = reg.execute("reposcope", R"({"command":"find","query":"MAIN"})");
    show("reposcope find MAIN", r + "\n");
    assert(contains(r, "src/main.cpp"));
    r = reg.execute("reposcope", R"({"command":"find","query":"no-such-name"})");
    assert(contains(r, "没有找到"));

    r = reg.execute("reposcope", R"({"command":"search","query":"needle"})");
    show("reposcope search needle", r + "\n");
    assert(contains(r, "src/main.cpp"));
    assert(contains(r, "README.md"));
    assert(contains(r, "docs/guide.md"));
    assert(!contains(r, ".git"));
    r = reg.execute("reposcope", R"({"command":"search","query":"needle","path":"src","limit":1})");
    show("reposcope search needle src limit=1", r + "\n");
    assert(contains(r, "已截断"));
    r = reg.execute("reposcope", R"({"command":"search","query":"no-such-content"})");
    assert(contains(r, "没有找到"));
    r = reg.execute("reposcope", R"({"command":"search","query":"needle","path":"../"})");
    assert(contains(r, "失败"));

    r = reg.execute("reposcope", R"({"command":"status","repository":"unknown"})");
    assert(contains(r, "未知仓库"));
    r = reg.execute("reposcope", R"({"command":"push"})");
    assert(contains(r, "不允许"));
    r = reg.execute("reposcope", R"({})");
    assert(contains(r, "缺少 command"));
    r = reg.execute("reposcope", R"({"command":"read"})");
    assert(contains(r, "需要 path"));

    // 未启用时不注册任何工具
    ReposcopeConfig disabled;
    disabled.enabled = false;
    RepoScope disabled_scope(disabled);
    ToolRegistry empty_reg;
    disabled_scope.register_tools(empty_reg);
    assert(empty_reg.empty());

    std::filesystem::remove_all(base, ec);
}

void test_biliscope_offline() {
    std::cout << "\n########## biliscope 离线校验 ##########\n";
    BiliscopeConfig cfg;
    cfg.enabled = true;
    cfg.bili_bin = "qlume_no_such_bili_binary";
    BiliScope scope(cfg);
    ToolRegistry reg;
    scope.register_tools(reg);
    assert(!reg.empty() && reg.specs()[0].name == "biliscope");

    auto r = reg.execute("biliscope", R"({"command":"video","target":"not-a-bvid"})");
    assert(contains(r, "target"));
    r = reg.execute("biliscope", R"({"command":"video","target":"BV1"})");
    assert(contains(r, "target"));
    r = reg.execute("biliscope", R"({"command":"video","target":"-BV1GJ411x7h7"})");
    assert(contains(r, "target"));
    r = reg.execute("biliscope", R"({"command":"search","target":""})");
    assert(contains(r, "target"));
    r = reg.execute("biliscope", R"({"command":"login"})");
    assert(contains(r, "不允许"));
    r = reg.execute("biliscope", R"({})");
    assert(contains(r, "缺少 command"));
    r = reg.execute("biliscope", R"({"command":"user-videos","target":"123"})");
    assert(contains(r, "未安装 bili CLI"));
    r = reg.execute("biliscope", R"({"command":"rank","day":3})");
    assert(contains(r, "未安装 bili CLI"));
    r = reg.execute("biliscope", R"({"command":"user","target":""})");
    assert(contains(r, "target"));

    BiliscopeConfig disabled;
    disabled.enabled = false;
    BiliScope disabled_scope(disabled);
    ToolRegistry empty_reg;
    disabled_scope.register_tools(empty_reg);
    assert(empty_reg.empty());
}

void test_web_search_offline() {
    std::cout << "\n########## web_search 离线校验 ##########\n";
    WebSearchConfig cfg;
    cfg.enabled = false;
    WebSearchClient disabled(cfg, "");
    assert(!disabled.available());
    ToolRegistry reg;
    disabled.register_tools(reg);
    assert(reg.empty());
    assert(!disabled.search("test", 5).has_value());

    cfg.enabled = true;
    cfg.provider = "tavily";
    assert(!WebSearchClient(cfg, "").available());
    assert(WebSearchClient(cfg, "key").available());

    cfg.provider = "brave";
    assert(!WebSearchClient(cfg, "").available());
    assert(WebSearchClient(cfg, "key").available());

    cfg.provider = "searxng";
    cfg.api_base = "";
    assert(!WebSearchClient(cfg, "").available());
    cfg.api_base = "http://127.0.0.1:8080";
    assert(WebSearchClient(cfg, "").available());

    cfg.provider = "bing";
    cfg.api_base = "";
    WebSearchClient bing(cfg, "");
    assert(bing.available());
    bing.register_tools(reg);
    assert(!reg.empty() && reg.specs()[0].name == "web_search");
    auto r = reg.execute("web_search", R"({"query":""})");
    assert(contains(r, "缺少 query"));

    cfg.provider = "so";
    cfg.api_base = "";
    WebSearchClient so(cfg, "");
    assert(so.available());

    cfg.provider = "unknown";
    assert(!WebSearchClient(cfg, "").available());

    // 搜索结果格式化（预检索注入上下文用）
    const std::vector<SearchResult> sample = {
        {"标题A", "http://example.com/a", "摘要A"},
        {"标题B", "", "摘要B"},
    };
    const auto formatted = WebSearchClient::format_results_for_prompt(sample);
    assert(contains(formatted, "[1] 标题A"));
    assert(contains(formatted, "URL: http://example.com/a"));
    assert(contains(formatted, "[2] 标题B"));
    assert(contains(WebSearchClient::format_results_for_prompt({}), "没有搜索到"));
}

void test_group_history_offline() {
    std::cout << "\n########## search_group_history 离线查询 ##########\n";
    const std::string base = "build/.test_tools";
    std::error_code ec;
    std::filesystem::create_directories(base, ec);
    std::filesystem::remove(base + "/group.db", ec);
    std::filesystem::remove(base + "/group.db-wal", ec);
    std::filesystem::remove(base + "/group.db-shm", ec);

    const std::int64_t now = now_epoch_seconds();
    {
        GroupStore store(base + "/group.db");
        assert(store.ok());
        assert(store.append(make_msg(1001, 1, 11, now - 2000, "今天天气很好")));
        assert(store.append(make_msg(1001, 2, 22, now - 1500, "天气转凉注意保暖")));
        assert(store.append(make_msg(1001, 3, 11, now - 1000, "明天要去爬山")));
        assert(store.append(make_msg(1001, 4, 11, now - 10 * 86400, "十天后天气")));
        assert(store.append(make_msg(2002, 5, 11, now - 1000, "另一个群的天气")));

        ToolRegistry reg;
        register_group_history_tool(reg, store);
        assert(!reg.empty() && reg.specs()[0].name == "search_group_history");

        ToolContext ctx;
        ctx.group_id = 1001;
        ctx.user_id = 11;

        auto r = reg.execute("search_group_history", R"({"query":"天气"})", ctx);
        show("search_group_history 群1001 关键词=天气", r + "\n");
        assert(contains(r, "共 3 条"));
        assert(contains(r, "天气转凉注意保暖"));
        assert(contains(r, "十天后天气"));
        assert(!contains(r, "另一个群"));
        // 最新在前
        assert(r.find("天气转凉注意保暖") < r.find("今天天气很好"));
        assert(r.find("今天天气很好") < r.find("十天后天气"));

        r = reg.execute("search_group_history", R"({"query":"天气","days":3})", ctx);
        show("search_group_history 群1001 关键词=天气 days=3", r + "\n");
        assert(contains(r, "共 2 条"));
        assert(!contains(r, "十天后天气"));

        r = reg.execute("search_group_history", R"({"query":"天气","user_id":22,"days":0})", ctx);
        show("search_group_history 群1001 关键词=天气 user_id=22", r + "\n");
        assert(contains(r, "共 1 条"));
        assert(contains(r, "天气转凉注意保暖"));

        r = reg.execute("search_group_history", R"({"query":"天气","limit":1})", ctx);
        assert(contains(r, "共 1 条"));

        r = reg.execute("search_group_history", R"({"query":"不存在的词"})", ctx);
        assert(contains(r, "没有在当前群历史中找到"));

        r = reg.execute("search_group_history", R"({"query":"天气"})");
        assert(contains(r, "只能在群聊中使用"));
        r = reg.execute("search_group_history", R"({"query":"天气","limit":999})", ctx);
        assert(contains(r, "共 3 条"));
        r = reg.execute("search_group_history", R"({})", ctx);
        assert(contains(r, "缺少 query"));
    }
    std::filesystem::remove(base + "/group.db", ec);
    std::filesystem::remove(base + "/group.db-wal", ec);
    std::filesystem::remove(base + "/group.db-shm", ec);
}

void test_config_loading_new_fields() {
    std::cout << "\n########## 配置加载：权限/超时/气泡间隔 ##########\n";
    const std::string base = "build/.test_config_cfg";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    {
        std::ofstream(base + "/config.json") << R"({
            "onebot": {"ws_url": "ws://127.0.0.1:3001/", "access_token": "t"},
            "ai": {
                "api_base": "https://example.com/v1",
                "api_key_env": "TEST_KEY",
                "model": "test-model",
                "timeout_ms": 12345,
                "max_retries": 4
            },
            "owner_qq": [1001, -2],
            "full_access_qq": [1002],
            "allowed_groups": [500],
            "allowed_users": [3003],
            "ignored_users": [9999],
            "bubble_interval_ms": 350,
            "shutdown_wait_ms": 15000,
            "max_bubbles": 4,
            "bubble_soft_chars": 120,
            "group_context_max_chars": 1234,
            "debounce_typing_extend_ms": 3333,
            "debounce_typing_max_ms": 9999,
            "loop_guard_enabled": false,
            "loop_guard_window_secs": 111,
            "loop_guard_max_triggers": 5,
            "loop_guard_max_quote_only": 2,
            "loop_guard_cooldown_secs": 77,
            "stickers_dir": "custom/stickers",
            "local_image_dirs": ["custom/images", "another"],
            "max_image_bytes": 123456,
            "groups": {
                "12345": {
                    "context_enabled": false,
                    "context_limit": 12,
                    "context_max_chars": 900,
                    "persona_path": "config/g.md"
                },
                "bad": {}
            },
            "extract": {
                "enabled": false,
                "python_bin": "py",
                "script_path": "s.py",
                "timeout_ms": 4567,
                "max_doc_chars": 789,
                "max_frames": 2,
                "max_media_bytes": 1000
            }
        })";
    }
    {
        const auto cfg = load_config(base + "/config.json");
        assert(cfg.has_value());
        assert(cfg->ai.timeout_ms == 12345);
        assert(cfg->ai.max_retries == 4);
        assert(cfg->owner_qq.size() == 2 && cfg->owner_qq[0] == 1001 && cfg->owner_qq[1] == -2);
        assert(cfg->full_access_qq.size() == 1 && cfg->full_access_qq[0] == 1002);
        assert(cfg->allowed_groups.size() == 1 && cfg->allowed_groups[0] == 500);
        assert(cfg->allowed_users.size() == 1 && cfg->allowed_users[0] == 3003);
        assert(cfg->ignored_users.size() == 1 && cfg->ignored_users[0] == 9999);
        assert(cfg->bubble_interval_ms == 350);
        assert(cfg->shutdown_wait_ms == 15000);
        assert(cfg->max_bubbles == 4);
        assert(cfg->bubble_soft_chars == 120);
        assert(cfg->group_context_max_chars == 1234);
        assert(cfg->debounce_typing_extend_ms == 3333);
        assert(cfg->debounce_typing_max_ms == 9999);
        assert(!cfg->loop_guard_enabled);
        assert(cfg->loop_guard_window_secs == 111);
        assert(cfg->loop_guard_max_triggers == 5);
        assert(cfg->loop_guard_max_quote_only == 2);
        assert(cfg->loop_guard_cooldown_secs == 77);
        assert(cfg->stickers_dir == "custom/stickers");
        assert(cfg->local_image_dirs.size() == 2 && cfg->local_image_dirs[0] == "custom/images");
        assert(cfg->max_image_bytes == 123456);
        const auto git = cfg->groups.find(12345);
        assert(git != cfg->groups.end());
        assert(!git->second.context_enabled);
        assert(git->second.context_limit == 12);
        assert(git->second.context_max_chars == 900);
        assert(git->second.persona_path == "config/g.md");
        assert(cfg->groups.size() == 1);   // 非数字群号忽略
        assert(!cfg->extract.enabled);
        assert(cfg->extract.python_bin == "py");
        assert(cfg->extract.script_path == "s.py");
        assert(cfg->extract.timeout_ms == 4567);
        assert(cfg->extract.max_doc_chars == 789);
        assert(cfg->extract.max_frames == 2);
        assert(cfg->extract.max_media_bytes == 1000);
    }
    // 缺省配置：新字段全部有安全默认值，旧配置文件可直接兼容
    {
        std::ofstream(base + "/minimal.json") << R"({
            "onebot": {"ws_url": "ws://127.0.0.1:3001/", "access_token": "t"},
            "ai": {"api_base": "https://example.com/v1", "api_key_env": "K", "model": "m"}
        })";
        const auto cfg = load_config(base + "/minimal.json");
        assert(cfg.has_value());
        assert(cfg->ai.timeout_ms == 60000);
        assert(cfg->ai.max_retries == 2);
        assert(cfg->bubble_interval_ms == 180);
        assert(cfg->debounce_ms == 1000);
        assert(cfg->debounce_max_ms == 4000);
        assert(cfg->incomplete_wait_ms == 1000);
        assert(cfg->incomplete_max_wait_ms == 4000);
        assert(cfg->web_search.timeout_ms == 6000);
        assert(cfg->shutdown_wait_ms == 30000);
        assert(cfg->max_bubbles == 6);
        assert(cfg->bubble_soft_chars == 140);
        assert(cfg->group_context_max_chars == 3000);
        assert(cfg->debounce_typing_extend_ms == 5500);
        assert(cfg->debounce_typing_max_ms == 20000);
        assert(cfg->loop_guard_enabled);
        assert(cfg->stickers_dir == "data/stickers");
        assert(cfg->local_image_dirs.empty());
        assert(cfg->max_image_bytes == 4 * 1024 * 1024);
        assert(cfg->groups.empty());
        assert(cfg->extract.enabled);
        assert(cfg->extract.python_bin == "python");
        assert(cfg->extract.script_path == "scripts/extract_tool.py");
        assert(cfg->extract.max_frames == 4);
        assert(cfg->owner_qq.empty() && cfg->full_access_qq.empty());
        assert(cfg->allowed_groups.empty() && cfg->allowed_users.empty());
        assert(cfg->ignored_users.empty());
    }
    std::filesystem::remove_all(base, ec);
}

void test_extractor_script() {
    std::cout << "\n########## 媒体抽帧 / 文档解析脚本 ##########\n";
    const std::string base = "build/.test_tools_extract";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);

    ExtractToolConfig cfg;
    cfg.script_path = "scripts/extract_tool.py";

    // 纯文本文档抽取
    {
        std::ofstream(base + "/sample.txt") << "你好，这是测试文档内容。\n第二行。";
        const auto doc = extract_document_text(base + "/sample.txt", cfg);
        if (!doc.ok && doc.error.find("无法启动 python") != std::string::npos) {
            std::cout << "[skip] 未找到 python，跳过脚本测试\n";
            std::filesystem::remove_all(base, ec);
            return;
        }
        show("doc sample.txt", doc.text + "\n");
        assert(doc.ok);
        assert(contains(doc.text, "测试文档内容"));
        const auto bad = extract_document_text(base + "/no_such_file.pdf", cfg);
        assert(!bad.ok);
    }

    // 1x1 GIF 抽帧（Pillow）
    {
        static const char kGif[] =
            "GIF89a\x01\x00\x01\x00\x80\x00\x00\x00\x00\x00\xff\xff\xff"
            "\x21\xf9\x04\x01\x00\x00\x00\x00\x2c\x00\x00\x00\x00\x01\x00\x01\x00\x00"
            "\x02\x02\x44\x01\x00\x3b";
        {
            std::ofstream out(base + "/test.gif", std::ios::binary);
            out.write(kGif, sizeof(kGif) - 1);
        }
        const auto frames = extract_media_frames(base + "/test.gif", base + "/frames", cfg);
        show("frames test.gif", std::to_string(frames.frames.size()) + " frames\n");
        assert(frames.ok);
        assert(!frames.frames.empty());
        assert(contains(frames.frames[0], "frame_0"));
        assert(std::filesystem::is_regular_file(frames.frames[0], ec));

        // 不存在的输入应返回失败
        const auto missing = extract_media_frames(base + "/missing.gif", base + "/frames2", cfg);
        assert(!missing.ok);
    }
    std::filesystem::remove_all(base, ec);
}

void test_builtin_registration() {
    std::cout << "\n########## register_builtin_tools 注册 ##########\n";
    const std::string base = "build/.test_tools";
    std::error_code ec;
    std::filesystem::create_directories(base + "/repo", ec);

    AppConfig cfg;
    cfg.web_search.enabled = true;
    cfg.web_search.provider = "bing";
    cfg.web_search.api_key_env = "";
    cfg.reposcope.enabled = true;
    cfg.reposcope.default_repo = "demo";
    cfg.reposcope.repos["demo"] = base + "/repo";
    cfg.biliscope.enabled = true;
    cfg.biliscope.bili_bin = "qlume_no_such_bili_binary";

    GroupStore store(base + "/builtin.db");
    assert(store.ok());
    ToolRegistry reg;
    register_builtin_tools(reg, cfg, store);

    std::string names;
    for (const auto& s : reg.specs()) {
        if (!names.empty()) names += ", ";
        names += s.name;
    }
    show("register_builtin_tools 已注册工具", names + "\n");
    assert(reg.specs().size() == 5);
    assert(contains(names, "search_group_history"));
    assert(contains(names, "fetch_url"));
    assert(contains(names, "web_search"));
    assert(contains(names, "reposcope"));
    assert(contains(names, "biliscope"));

    // 当前内置工具对所有可交互用户（含 guest）开放，不按 owner 身份限制
    ToolContext guest;
    guest.group_id = 1001;
    guest.user_id = 3003;
    guest.role = SenderRole::kGuest;
    assert(reg.specs_for(guest).size() == 5);
    // 用离线可判定的错误输入确认这些工具对 guest 不再返回“权限不足”
    assert(!contains(reg.execute("reposcope", R"({"command":"push"})", guest), "权限不足"));
    assert(!contains(reg.execute("fetch_url", R"({"url":"http://127.0.0.1:3000/"})", guest),
                    "权限不足"));
    assert(!contains(reg.execute("web_search", R"({"query":""})", guest), "权限不足"));
    assert(!contains(reg.execute("biliscope", R"({"command":"login"})", guest), "权限不足"));
    const auto hist = reg.execute("search_group_history", R"({"query":"天气"})", guest);
    assert(!contains(hist, "权限不足"));

    // 被拉黑的用户仍然不能使用任何工具
    ToolContext blocked;
    blocked.role = SenderRole::kBlocked;
    assert(reg.specs_for(blocked).empty());
    assert(contains(reg.execute("web_search", R"({"query":"test"})", blocked), "权限不足"));

    // owner/full_access 可以看到全部工具并可执行
    ToolContext owner;
    owner.group_id = 1001;
    owner.user_id = 1001;
    owner.role = SenderRole::kOwner;
    assert(reg.specs_for(owner).size() == 5);
    ToolContext full;
    full.role = SenderRole::kFullAccess;
    assert(reg.specs_for(full).size() == 5);

    std::filesystem::remove_all(base, ec);
}

// ---- 真实网络/真实仓库探测：仅在 --live 时执行，输出用于人工观察工具效果 ----
void test_live() {
    std::cout << "\n################ --live 真实工具输出 ################\n";

    // fetch_url：抓取公网页面
    {
        std::cout << "\n########## fetch_url live ##########\n";
        ToolRegistry reg;
        FetchUrlConfig cfg;
        cfg.timeout_ms = 15000;
        cfg.max_chars = 1200;
        FetchUrlClient client(cfg);
        client.register_tools(reg);
        const auto r = reg.execute("fetch_url", R"({"url":"https://example.com/"})");
        show("fetch_url https://example.com/", r + "\n");
        assert(contains(r, "Example Domain"));
        assert(!contains(r, "\n\n\n"));   // 段落压缩后不应出现三个以上连续换行

        const auto r2 = reg.execute("fetch_url", R"({"url":"https://www.iana.org/help/example-domains"})");
        show("fetch_url https://www.iana.org/help/example-domains", r2 + "\n");
    }

    // web_search：bing 无密钥 HTML 兜底
    {
        std::cout << "\n########## web_search live (provider=bing) ##########\n";
        WebSearchConfig cfg;
        cfg.enabled = true;
        cfg.provider = "bing";
        cfg.api_base = "";
        cfg.max_results = 3;
        cfg.timeout_ms = 15000;
        WebSearchClient client(cfg, "");
        ToolRegistry reg;
        client.register_tools(reg);
        const auto r = reg.execute("web_search", R"({"query":"DeepSeek R1 发布日期","max_results":3})");
        show("web_search DeepSeek R1 发布日期", r + "\n");
        const auto r2 = reg.execute("web_search", R"({"query":"Qt 6.8 release notes","max_results":3})");
        show("web_search Qt 6.8 release notes", r2 + "\n");
        const auto r3 = reg.execute("web_search", R"({"query":"openai 新闻","max_results":3})");
        show("web_search openai 新闻（中文查询走 360 兜底）", r3 + "\n");
    }

    // reposcope：对当前 Qlume 仓库做真实只读查询
    {
        std::cout << "\n########## reposcope live (Qlume 仓库) ##########\n";
        ReposcopeConfig cfg;
        cfg.enabled = true;
        cfg.default_repo = "qlume";
#ifdef _WIN32
        cfg.repos["qlume"] = std::filesystem::current_path().generic_u8string();
#else
        cfg.repos["qlume"] = std::filesystem::current_path().generic_string();
#endif
        RepoScope scope(cfg);
        ToolRegistry reg;
        scope.register_tools(reg);
        show("reposcope status",
             reg.execute("reposcope", R"({"command":"status"})") + "\n");
        show("reposcope log limit=3",
             reg.execute("reposcope", R"({"command":"log","limit":3})") + "\n");
        show("reposcope tree depth=1 limit=15",
             reg.execute("reposcope", R"({"command":"tree","depth":1,"limit":15})") + "\n");
        show("reposcope search register_builtin_tools",
             reg.execute("reposcope",
                         R"({"command":"search","query":"register_builtin_tools","limit":10})") +
                 "\n");
        show("reposcope read include/qlume/config.hpp 1-20",
             reg.execute("reposcope",
                         R"({"command":"read","path":"include/qlume/config.hpp","start":1,"end":20})") +
                 "\n");
    }

    // biliscope：未安装 bili CLI 时的直连 API 回退
    {
        std::cout << "\n########## biliscope live (无 bili CLI，直连 Bilibili API) ##########\n";
        BiliscopeConfig cfg;
        cfg.enabled = true;
        cfg.bili_bin = "qlume_no_such_bili_binary";
        cfg.timeout_ms = 15000;
        BiliScope scope(cfg);
        ToolRegistry reg;
        scope.register_tools(reg);
        show("biliscope video BV1GJ411x7h7 comments=true",
             reg.execute("biliscope",
                         R"({"command":"video","target":"BV1GJ411x7h7","comments":true})") +
                 "\n");
        show("biliscope search 影视飓风 max=3",
             reg.execute("biliscope",
                         R"({"command":"search","target":"影视飓风","max":3})") +
                 "\n");
        show("biliscope user 影视飓风",
             reg.execute("biliscope", R"({"command":"user","target":"影视飓风"})") + "\n");
        show("biliscope hot max=3",
             reg.execute("biliscope", R"({"command":"hot","max":3})") + "\n");
        show("biliscope video url",
             reg.execute("biliscope",
                         R"({"command":"video","target":"https://www.bilibili.com/video/BV1GJ411x7h7/"})") +
                 "\n");
    }

    // 使用真实 config/config.json 与 bot 相同的注册路径做端到端探测
    {
        std::cout << "\n########## 真实 config/config.json 工具注册与调用 ##########\n";
        const auto cfg_opt = load_config("config/config.json");
        if (!cfg_opt) {
            std::cout << "[skip] 未找到 config/config.json（请在 Qlume 目录下运行）\n";
            return;
        }
        const AppConfig& cfg = *cfg_opt;
        const std::string db_path = "build/.test_tools/live_group.db";
        GroupStore store(db_path);
        assert(store.ok());
        ToolRegistry reg;
        register_builtin_tools(reg, cfg, store);
        std::string names;
        for (const auto& s : reg.specs()) {
            if (!names.empty()) names += ", ";
            names += s.name;
        }
        show("真实配置注册工具", names + "\n");
        show("reposcope status（真实配置）",
             reg.execute("reposcope", R"({"command":"status"})") + "\n");
        show("fetch_url https://www.baidu.com/（真实配置）",
             reg.execute("fetch_url", R"({"url":"https://www.baidu.com/"})") + "\n");
        show("web_search openai 新闻（真实配置）",
             reg.execute("web_search", R"({"query":"openai 新闻","max_results":3})") + "\n");
        show("biliscope hot max=3（真实配置）",
             reg.execute("biliscope", R"({"command":"hot","max":3})") + "\n");

        std::error_code ec;
        std::filesystem::remove(db_path, ec);
        std::filesystem::remove(db_path + "-wal", ec);
        std::filesystem::remove(db_path + "-shm", ec);
    }
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    bool live = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--live") live = true;
    }
    test_fetch_url_offline();
    test_reposcope_offline();
    test_biliscope_offline();
    test_web_search_offline();
    test_group_history_offline();
    test_config_loading_new_fields();
    test_extractor_script();
    test_builtin_registration();

    if (live) {
        test_live();
    }

    std::cout << "\n全部离线用例通过" << (live ? "（含 --live 探测）" : "") << "\n";
    return 0;
}
