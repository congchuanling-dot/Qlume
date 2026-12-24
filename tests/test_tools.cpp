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
#include "qlume/tools/search_planner.hpp"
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

    cfg.provider = "fusion";
    cfg.api_base = "";
    assert(WebSearchClient(cfg, "").available());   // api_base 为空时退化为内置多源

    cfg.provider = "unknown";
    assert(!WebSearchClient(cfg, "").available());

    // 问句拆解：去前缀、实体提取、评价/时效类扩写子查询
    {
        const auto news_qs = build_search_queries("查查openai最新的新闻");
        assert(news_qs.size() >= 1 && contains(news_qs[0], "openai"));
        assert(news_qs.size() >= 2 && contains(news_qs[1], "最新消息"));

        const auto eval_qs = build_search_queries("如何评价周杰伦");
        assert(eval_qs.size() >= 2);
        assert(eval_qs[0] == "周杰伦 评价");
        assert(contains(eval_qs[1], "知乎"));

        const auto plain = build_search_queries("DeepSeek R1 发布日期");
        assert(plain.size() == 1 && plain[0] == "DeepSeek R1 发布日期");
        assert(build_search_queries("   ").empty());
        assert(build_search_queries("openai 新闻")[0] == "openai 新闻");

        // 英文时效问句同样拆解（保留主查询并补充中文时效子查询）
        const auto en_qs = build_search_queries("OpenAI latest news");
        assert(en_qs.size() >= 2 && en_qs[0] == "OpenAI latest news");
        assert(contains(en_qs[1], "最新消息"));
    }

    // URL 归一化：协议/主机小写、去跟踪参数与 fragment、去末尾斜杠
    {
        assert(normalize_result_url("https://Example.com/news/?utm_source=x&id=2#top") ==
               "https://example.com/news?id=2");
        assert(normalize_result_url("http://example.com/a/") == "https://example.com/a");
        assert(normalize_result_url("").empty());
    }

    // 融合排序：跨来源去重合并摘要、新发布优先、按 limit 截断
    {
        std::vector<SearchResult> raw = {
            {"旧闻", "https://example.com/old?utm_source=a", "openai 旧闻摘要", "2020-01-01",
             "360搜索", ""},
            {"新讯", "https://example.com/new", "openai 最新动态摘要", "2026-12-20",
             "searxng-news/bing", ""},
            {"新讯重复", "https://example.com/new/?spm=1",
             "openai 最新动态摘要（更完整的版本，包含更多细节信息）", "", "360搜索", ""},
        };
        const auto ranked = merge_and_rank_results(raw, "openai 最新", 2);
        assert(ranked.size() == 2);
        assert(ranked[0].title == "新讯");
        assert(contains(ranked[0].snippet, "更完整的版本"));   // 同 URL 合并了更长摘要
        assert(ranked[1].url.find("old") != std::string::npos);
        assert(merge_and_rank_results({}, "x", 3).empty());

        // 中英混排问句应能切出 openai 关键词，命中标题的结果排在前面
        std::vector<SearchResult> mixed = {
            {"其他动态", "https://a.example/x", "今日无关资讯", "", "360搜索", ""},
            {"OpenAI 发布新模型", "https://b.example/y", "OpenAI latest news", "", "360搜索", ""},
        };
        const auto mixed_ranked = merge_and_rank_results(mixed, "查查openai最新的新闻", 2);
        assert(mixed_ranked.size() == 2);
        assert(mixed_ranked[0].title == "OpenAI 发布新模型");

        // 近似重复标题合并（Jaccard > 0.8）
        assert(title_jaccard_similarity("OpenAI 发布新模型",
                                        "OpenAI 发布新模型 - 知乎") > 0.8);
        assert(title_jaccard_similarity("OpenAI 发布新模型", "周杰伦演唱会") < 0.3);
        std::vector<SearchResult> near_dup = {
            {"OpenAI 发布新模型", "https://zhihu.com/q/1", "较短摘要", "2026-12-21",
             "360搜索", ""},
            {"OpenAI 发布新模型 - 知乎", "https://toutiao.com/a/2",
             "更长的摘要描述，包含更多细节信息", "2026-12-21", "360搜索", ""},
        };
        const auto dup_ranked = merge_and_rank_results(near_dup, "OpenAI 新模型", 5);
        assert(dup_ranked.size() == 1);
        assert(contains(dup_ranked[0].snippet, "更长"));

        // 同域名最多 2 条，避免单一站点占满结果
        std::vector<SearchResult> same_domain = {
            {"B1", "http://www.bilibili.com/video/1", "OpenAI 相关视频一", "2026-12-21",
             "searxng/bilibili", ""},
            {"B2", "http://www.bilibili.com/video/2", "OpenAI 相关视频二", "2026-12-21",
             "searxng/bilibili", ""},
            {"B3", "http://www.bilibili.com/video/3", "OpenAI 相关视频三", "2026-12-21",
             "searxng/bilibili", ""},
            {"其他来源", "https://news.example.com/a", "OpenAI 新闻", "", "searxng-news/bing news",
             ""},
        };
        const auto diversified = merge_and_rank_results(same_domain, "OpenAI latest news", 3);
        assert(diversified.size() == 3);
        int bili_count = 0;
        for (const auto& item : diversified) {
            if (item.url.find("bilibili.com") != std::string::npos) ++bili_count;
        }
        assert(bili_count == 2);
    }

    // 意图识别与检索计划
    {
        const auto news_plan = build_query_plan("查查openai最新的新闻");
        assert(news_plan.intent == SearchIntent::kNews);
        assert(news_plan.subject == "openai");
        assert(news_plan.wants_news);
        assert(news_plan.news_query == "openai");
        assert(!news_plan.deep_recommended);
        assert(!news_plan.queries.empty());

        const auto eval_plan = build_query_plan("如何评价周杰伦");
        assert(eval_plan.intent == SearchIntent::kEvaluation);
        assert(eval_plan.subject == "周杰伦");
        assert(eval_plan.wants_news);
        assert(eval_plan.wants_evaluation);
        assert(eval_plan.deep_recommended);
        assert(eval_plan.news_query == "周杰伦");
        assert(eval_plan.queries.size() >= 2);

        const auto en_plan = build_query_plan("OpenAI Latest News");
        assert(en_plan.intent == SearchIntent::kNews);
        assert(en_plan.subject == "OpenAI");
        assert(en_plan.wants_news);

        const auto tech_plan = build_query_plan("CMake 安装 报错");
        assert(tech_plan.intent == SearchIntent::kTechnical);
        const auto tech_plan2 = build_query_plan("Python traceback fix");
        assert(tech_plan2.intent == SearchIntent::kTechnical);
        const auto general_plan = build_query_plan("DeepSeek R1 发布日期");
        assert(general_plan.intent == SearchIntent::kGeneral);
        assert(build_query_plan("   ").queries.empty());
    }

    // 热榜词条匹配
    {
        assert(hot_entry_matches_subject("周杰伦演唱会门票秒罄", "周杰伦"));
        assert(hot_entry_matches_subject("OpenAI releases GPT-6", "openai"));
        assert(!hot_entry_matches_subject("某地天气转凉", "周杰伦"));
        assert(!hot_entry_matches_subject("任意词条", ""));
    }

    // 搜索结果缓存：命中 / 未命中 / 过期 / 清空与容量
    {
        SearchResultCache cache(10, 2);
        const auto base = std::chrono::steady_clock::now();
        std::vector<SearchResult> list = {{"标题", "https://example.com/a", "摘要"}};
        assert(!cache.get("k", base).has_value());
        cache.put("k", list, base);
        assert(cache.size() == 1);
        const auto hit = cache.get("k", base + std::chrono::seconds(5));
        assert(hit.has_value() && hit->size() == 1);
        assert(!cache.get("k", base + std::chrono::seconds(10)).has_value());   // 到期剔除
        assert(cache.size() == 0);
        cache.put("a", list, base);
        cache.put("b", list, base);
        cache.put("c", list, base);   // 超过容量 2 自动清空后写入
        assert(cache.size() == 1);
        cache.clear();
        assert(cache.size() == 0);
    }

    // 源熔断：连续失败到阈值进入冷却，冷却后放行，成功即恢复
    {
        SourceCircuitBreaker breaker(3, 10);
        assert(breaker.allow("so", 0));
        breaker.record("so", false, 0);
        breaker.record("so", false, 100);
        assert(breaker.allow("so", 200));
        breaker.record("so", false, 200);   // 第 3 次失败，冷却到 200 + 10000
        assert(!breaker.allow("so", 500));
        assert(!breaker.allow("so", 10199));
        assert(breaker.allow("so", 10200));
        breaker.record("so", true, 10250);   // 恢复
        assert(breaker.allow("so", 11000));
        breaker.record("so", false, 11000);
        breaker.record("so", false, 11001);
        assert(breaker.allow("so", 11002));   // 仅 2 次失败，未熔断
        breaker.reset();
        assert(breaker.allow("so", 0));
    }

    // 搜索结果格式化（预检索注入上下文用）
    const std::vector<SearchResult> sample = {
        {"标题A", "http://example.com/a", "摘要A", "2026-12-20", "searxng/bing", "正文节选A"},
        {"标题B", "", "摘要B"},
    };
    const auto formatted = WebSearchClient::format_results_for_prompt(sample);
    assert(contains(formatted, "[1] 标题A"));
    assert(contains(formatted, "URL: http://example.com/a"));
    assert(contains(formatted, "来源: searxng/bing | 时间: 2026-12-20"));
    assert(contains(formatted, "正文节选: 正文节选A"));
    assert(contains(formatted, "[2] 标题B"));
    assert(contains(WebSearchClient::format_results_for_prompt({}), "没有搜索到"));
}

void test_extract_main_text_offline() {
    std::cout << "\n########## readability-lite 正文抽取 ##########\n";
    const std::string html =
        "<html><head><title>测试页</title><style>body{color:red}</style>"
        "<script>var secret = 1;</script></head><body>"
        "<header><div class='logo'>站点Logo 登录 注册</div></header>"
        "<nav><a href='/'>首页</a> <a href='/news'>新闻</a> <a href='/sports'>体育</a></nav>"
        "<article><h1>OpenAI 发布新模型</h1>"
        "<p>第一段正文内容，介绍了新模型的发布时间、主要能力和使用方式。"
        "这一段包含足够多的中文标点，帮助识别为正文段落。</p>"
        "<p>第二段正文内容，讨论了模型评测结果、价格变化以及开发者反馈，"
        "并引用了多个来源的详细数据。</p>"
        "<p><a href='https://example.com/more'>更多信息</a></p></article>"
        "<footer>版权所有 © 2026 示例网站</footer>"
        "</body></html>";
    const std::string text = extract_main_text(html);
    show("extract_main_text 示例", text + "\n");
    assert(contains(text, "OpenAI 发布新模型"));
    assert(contains(text, "第一段正文内容"));
    assert(contains(text, "第二段正文内容"));
    assert(!contains(text, "站点Logo"));
    assert(!contains(text, "首页"));
    assert(!contains(text, "版权所有"));
    assert(!contains(text, "secret"));

    // 实体解码与无结构文本兜底
    const std::string simple = "<div>Hello &amp; World &lt;3</div>";
    assert(contains(extract_main_text(simple), "Hello & World <3"));
    assert(extract_main_text("").empty());
}

void test_search_planner_offline() {
    std::cout << "\n########## search_planner 离线校验 ##########\n";
    // 规划 JSON 解析：完整字段、query 对象/字符串、去重、数量上限、非法输入
    {
        SearchPlan plan;
        const std::string good = R"({
            "need_search": true,
            "confidence": 0.93,
            "intent": "evaluation",
            "subject": "周杰伦",
            "language": "zh",
            "freshness_required": true,
            "deep": true,
            "queries": [
                {"q": "周杰伦 评价 口碑", "purpose": "opinion", "lang": "zh"},
                {"q": "周杰伦 知乎 如何评价", "purpose": "main", "lang": "zh"},
                {"q": "周杰伦 评价 口碑", "purpose": "opinion", "lang": "zh"},
                {"q": "Jay Chou reception", "purpose": "global", "lang": "en"},
                {"q": "第五条应被上限截断", "purpose": "main", "lang": "zh"}
            ],
            "keywords": ["周杰伦", "评价", "口碑", "周杰伦"]
        })";
        assert(parse_search_plan_json(good, 3, plan));
        assert(plan.need_search);
        assert(plan.confidence > 0.9 && plan.confidence <= 1.0);
        assert(plan.intent == "evaluation");
        assert(plan.subject == "周杰伦");
        assert(plan.freshness_required && plan.deep);
        assert(plan.queries.size() == 3);   // 一条重复 + max_queries 截断
        assert(plan.queries[0].purpose == "opinion");
        assert(plan.keywords.size() == 3);  // 去重

        SearchPlan fenced;
        assert(parse_search_plan_json(
            "```json\n{\"need_search\": false, \"intent\": \"chat\", \"queries\": []}\n```", 4,
            fenced));
        assert(!fenced.need_search);
        assert(fenced.intent == "chat");

        SearchPlan bad;
        assert(!parse_search_plan_json("not json", 4, bad));
        assert(!parse_search_plan_json("[]", 4, bad));
        assert(!parse_search_plan_json("{\"queries\": [\"abc\"]", 4, bad));

        SearchPlan string_queries;
        assert(parse_search_plan_json(
            "{\"need_search\":true,\"intent\":\"news\",\"queries\":[\"openai 最新消息\",\"\"]}",
            4, string_queries));
        assert(string_queries.queries.size() == 1);
        assert(string_queries.queries[0].q == "openai 最新消息");
    }

    // 计划 -> 检索输入映射
    {
        SearchPlan plan;
        plan.need_search = true;
        plan.intent = "evaluation";
        plan.subject = "周杰伦";
        plan.freshness_required = true;
        plan.deep = true;
        plan.queries = {{"周杰伦 评价 口碑", "opinion", "zh"},
                        {"周杰伦 最新动态", "news", "zh"},
                        {"周杰伦 知乎", "main", "zh"}};
        plan.keywords = {"周杰伦", "评价"};
        const auto input = make_planned_search_input(plan, "如何评价周杰伦");
        assert(input.original_query == "如何评价周杰伦");
        assert(input.queries.size() == 3);
        assert(input.primary_query == "周杰伦 知乎");       // main 优先
        assert(input.news_query == "周杰伦 最新动态");       // news purpose 优先
        assert(input.intent == SearchIntent::kEvaluation);
        assert(input.wants_news && input.deep_hint);
        assert(input.rank_query == "周杰伦");   // 泛词“评价”不参与排序词

        SearchPlan empty_queries;
        empty_queries.subject = "OpenAI";
        const auto fallback = make_planned_search_input(empty_queries, "OpenAI 新闻");
        assert(fallback.queries.size() == 1);
        assert(fallback.primary_query == "OpenAI 新闻");
        assert(fallback.news_query == "OpenAI");
        assert(fallback.rank_query == "OpenAI");
    }

    // 重排评分解析与融合排序（缺失评分用原排序分兜底）
    {
        std::vector<int> ids;
        std::vector<double> scores;
        assert(parse_rerank_scores_json(
            "{\"scores\":[{\"id\":1,\"score\":4},{\"id\":2,\"score\":9.5},{\"id\":\"3\",\"score\":12}]}",
            ids, scores));
        assert(ids.size() == 3);
        assert(scores[1] > 9.0 && scores[2] <= 10.0);   // 越界分数裁剪到 10
        assert(!parse_rerank_scores_json("oops", ids, scores));
        assert(!parse_rerank_scores_json("{\"scores\":[]}", ids, scores));

        std::vector<SearchResult> cand = {
            {"A", "https://a.example/1", "摘要A", "", "360搜索", "", 0.9},
            {"B", "https://b.example/2", "摘要B", "", "360搜索", "", 0.6},
            {"C", "https://c.example/3", "摘要C", "", "360搜索", "", 0.4},
        };
        const auto reordered = apply_rerank_scores(cand, {1, 2, 3}, {2.0, 9.0, 5.0});
        assert(reordered.size() == 3);
        assert(reordered[0].title == "B");   // 重排模型把 B 提到第一
        assert(reordered[1].title == "C");
        const auto unchanged = apply_rerank_scores(cand, {}, {});
        assert(unchanged[0].title == "A");
    }

    // 证据包：编号、来源/时间/链接、相似摘要去重、长度上限
    {
        const std::string same_snippet =
            "OpenAI 发布了新一代模型，提升了推理能力和上下文窗口，并公布了接口价格。";
        std::vector<SearchResult> results = {
            {"OpenAI 发布新模型 - 媒体A", "https://news.a.example/1", same_snippet,
             "2026-12-21", "360资讯", "发布了新一代模型，提升了推理能力。"},
            {"OpenAI 发布新模型 - 媒体B", "https://news.b.example/2", same_snippet,
             "2026-12-21", "360资讯", ""},
            {"OpenAI 新模型评测", "https://news.c.example/3",
             "评测显示新模型在代码与数学基准上明显提升，但价格也同步上涨。", "2026-12-20",
             "searxng/brave", ""},
        };
        const std::string pack = build_evidence_pack(results, 4500);
        show("evidence pack", pack + "\n");
        assert(pack.find("[1]") != std::string::npos);
        assert(pack.find("[2]") != std::string::npos);
        assert(pack.find("https://news.a.example/1") != std::string::npos);
        assert(pack.find("来源: 360资讯 | 时间: 2026-12-21") != std::string::npos);
        assert(pack.find("媒体B") == std::string::npos);   // 相似摘要去重
        assert(pack.find("OpenAI 新模型评测") != std::string::npos);
        const std::string tiny = build_evidence_pack(results, 120);
        assert(tiny.size() <= 200u);   // 截断但仍保留至少第一条
        assert(build_evidence_pack({}, 4500).empty());
    }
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
            "features": {"media": {"allow_guest_voice": true}},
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
            },
            "query_planner": {
                "enabled": true,
                "api_base": "https://planner.example/v1",
                "api_key_env": "PLANNER_KEY",
                "model": "fast-model",
                "timeout_ms": 2222,
                "max_tokens": 333,
                "max_queries": 3,
                "cache_ttl_seconds": 45
            },
            "rerank": {
                "enabled": true,
                "api_base": "https://rerank.example/v1",
                "api_key_env": "RERANK_KEY",
                "model": "rerank-model",
                "timeout_ms": 1111,
                "max_candidates": 8
            },
            "evidence": {
                "max_chars": 3000
            },
            "web_search": {
                "enabled": true,
                "provider": "fusion",
                "api_base": "http://127.0.0.1:8080",
                "max_results": 7,
                "timeout_ms": 4321,
                "search_deadline_ms": 900,
                "search_extend_ms": 300,
                "deep_fetch_pages": 3,
                "deep_fetch_timeout_ms": 2500,
                "deep_fetch_max_chars": 800,
                "cache_ttl_seconds": 60,
                "source_failure_threshold": 5,
                "source_cooldown_seconds": 30,
                "enable_bilibili": false,
                "enable_hot_lists": false,
                "hot_list_timeout_ms": 400
            }
        })";
    }
    {
        const auto cfg = load_config(base + "/config.json");
        assert(cfg.has_value());
        assert(cfg->ai.timeout_ms == 12345);
        assert(cfg->ai.max_retries == 4);
        assert(cfg->owner_qq.size() == 2 && cfg->owner_qq[0] == 1001 && cfg->owner_qq[1] == -2);
        assert(cfg->features.media.guest_voice_enabled() && !cfg->features.media.allow_guest);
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
        assert(cfg->web_search.enabled);
        assert(cfg->web_search.provider == "fusion");
        assert(cfg->web_search.api_base == "http://127.0.0.1:8080");
        assert(cfg->web_search.max_results == 7);
        assert(cfg->web_search.timeout_ms == 4321);
        assert(cfg->web_search.deep_fetch_pages == 3);
        assert(cfg->web_search.deep_fetch_timeout_ms == 2500);
        assert(cfg->web_search.search_deadline_ms == 900);
        assert(cfg->web_search.search_extend_ms == 300);
        assert(cfg->web_search.deep_fetch_max_chars == 800);
        assert(cfg->web_search.cache_ttl_seconds == 60);
        assert(cfg->web_search.source_failure_threshold == 5);
        assert(cfg->web_search.source_cooldown_seconds == 30);
        assert(!cfg->web_search.enable_bilibili);
        assert(!cfg->web_search.enable_hot_lists);
        assert(cfg->web_search.hot_list_timeout_ms == 400);
        assert(cfg->query_planner.enabled);
        assert(cfg->query_planner.api_base == "https://planner.example/v1");
        assert(cfg->query_planner.api_key_env == "PLANNER_KEY");
        assert(cfg->query_planner.model == "fast-model");
        assert(cfg->query_planner.timeout_ms == 2222);
        assert(cfg->query_planner.max_tokens == 333);
        assert(cfg->query_planner.max_queries == 3);
        assert(cfg->query_planner.cache_ttl_seconds == 45);
        assert(cfg->rerank.enabled);
        assert(cfg->rerank.api_base == "https://rerank.example/v1");
        assert(cfg->rerank.api_key_env == "RERANK_KEY");
        assert(cfg->rerank.model == "rerank-model");
        assert(cfg->rerank.timeout_ms == 1111);
        assert(cfg->rerank.max_candidates == 8);
        assert(cfg->evidence.max_chars == 3000);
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
        assert(cfg->web_search.search_deadline_ms == 1100);
        assert(cfg->web_search.search_extend_ms == 500);
        assert(cfg->web_search.deep_fetch_pages == 2);
        assert(cfg->web_search.deep_fetch_timeout_ms == 800);
        assert(cfg->web_search.deep_fetch_max_chars == 1000);
        assert(cfg->web_search.cache_ttl_seconds == 300);
        assert(cfg->web_search.source_failure_threshold == 3);
        assert(cfg->web_search.source_cooldown_seconds == 120);
        assert(cfg->web_search.enable_bilibili);
        assert(cfg->web_search.enable_hot_lists);
        assert(cfg->web_search.hot_list_timeout_ms == 500);
        assert(!cfg->query_planner.enabled);
        assert(cfg->query_planner.api_base == "https://api.deepseek.com/v1");
        assert(cfg->query_planner.api_key_env == "DEEPSEEK_API_KEY");
        assert(cfg->query_planner.model == "deepseek-flash");
        assert(cfg->query_planner.timeout_ms == 3000);
        assert(cfg->query_planner.max_tokens == 500);
        assert(cfg->query_planner.max_queries == 3);
        assert(cfg->query_planner.cache_ttl_seconds == 300);
        assert(!cfg->rerank.enabled);
        assert(cfg->rerank.model == "deepseek-flash");
        assert(cfg->rerank.timeout_ms == 1200);
        assert(cfg->rerank.max_candidates == 8);
        assert(cfg->evidence.max_chars == 4500);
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
        assert(!cfg->features.media.guest_voice_enabled());
    }
    // 语音单独放行不会授予绘图、主人或完整授权身份，旧版的总开关继续有效。
    {
        MediaConfig legacy;
        legacy.allow_guest = true;
        assert(legacy.guest_voice_enabled());
        const auto local = base + "/media.local.json";
        std::ofstream(local) << R"({"allow_guest_voice":true})";
        const auto cfg = load_config(base + "/minimal.json");
        assert(cfg && cfg->features.media.guest_voice_enabled());
        assert(!cfg->features.media.allow_guest);
        assert(resolve_sender_role(*cfg, MessageType::kPrivate, 42, 42) == SenderRole::kGuest);
        assert(resolve_sender_role(*cfg, MessageType::kGroup, 9, 42) == SenderRole::kGuest);
        std::ofstream(local) << R"({"allow_guest_voice":false})";
        const auto off = load_config(base + "/config.json");
        assert(off && !off->features.media.guest_voice_enabled());
        for (const auto* invalid : {R"({"allow_guest_voice":"true"})",
                                    R"({"allow_guest_voice":1})",
                                    R"({"allow_guest_voice":true,"allow_guest":true})",
                                    R"({"owner_qq":[42]})", "{}", "{bad"}) {
            std::ofstream(local) << invalid;
            assert(!load_config(base + "/minimal.json"));
        }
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

    // 访客不能调用本地仓库和登录态工具
    ToolContext guest;
    guest.group_id = 1001;
    guest.user_id = 3003;
    guest.role = SenderRole::kGuest;
    assert(reg.specs_for(guest).size() == 3);
    assert(contains(reg.execute("reposcope", R"({"command":"push"})", guest), "权限不足"));
    assert(!contains(reg.execute("fetch_url", R"({"url":"http://127.0.0.1:3000/"})", guest),
                    "权限不足"));
    assert(!contains(reg.execute("web_search", R"({"query":""})", guest), "权限不足"));
    assert(contains(reg.execute("biliscope", R"({"command":"login"})", guest), "权限不足"));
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

    // web_search：fusion 多源融合 + 深度正文抓取（本地 SearXNG 若已启动则一并参与）
    {
        std::cout << "\n########## web_search live (provider=fusion) ##########\n";
        WebSearchConfig cfg;
        cfg.enabled = true;
        cfg.provider = "fusion";
        cfg.api_base = "http://127.0.0.1:8888";
        cfg.max_results = 5;
        cfg.timeout_ms = 9000;
        cfg.deep_fetch_pages = 2;
        cfg.deep_fetch_timeout_ms = 6000;
        WebSearchClient client(cfg, "");
        ToolRegistry reg;
        client.register_tools(reg);
        const auto r1 = reg.execute(
            "web_search", R"({"query":"查查openai最新的新闻","max_results":5})");
        show("web_search fusion openai 最新新闻", r1 + "\n");
        assert(contains(r1, "openai") || contains(r1, "OpenAI"));
        const auto r2 =
            reg.execute("web_search", R"({"query":"如何评价周杰伦","max_results":3})");
        show("web_search fusion 如何评价周杰伦", r2 + "\n");
        assert(contains(r2, "周杰伦"));
        assert(contains(r2, "来源:"));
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
    test_extract_main_text_offline();
    test_search_planner_offline();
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
