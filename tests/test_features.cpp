#include <atomic>
#include <cassert>
#include <condition_variable>
#include <filesystem>
#include <mutex>

#include "qlume/core/commands.hpp"
#include "qlume/net/extensions.hpp"
#include "qlume/tools/search_planner.hpp"
#include "qlume/tools/web_search_tool.hpp"

namespace {
using namespace qlume;

void test_intent() {
    assert(intervention(" 停止生成！") == Intervention::kStop);
    assert(intervention("如何停止生成？") == Intervention::kNone);
    assert(intervention("不对，我是说晚上") == Intervention::kReplace);
    assert(natural_followup("那第二个呢？"));
    assert(!natural_followup("今天吃饭了吗"));
    assert(plan_turn("你好", false, false, false).route == Route::kFast);
    assert(plan_turn("你好", true, false, false).route == Route::kVision);
    assert(plan_turn("你好，帮我排查", false, false, false).route == Route::kMain);
    assert(plan_turn("请核实资料", false, false, false).verify);
    assert(plan_turn("那第二个呢", false, false, true).guidance.find("上一轮") != std::string::npos);
    assert(cosine(vectorize("爱好"), vectorize("喜欢")) > 0.99);
    assert(cosine(vectorize(""), vectorize("短句")) == 0);
    assert(parse_command("10分钟后提醒我喝水").args == "10分钟 喝水");
    assert(parse_command("他说10分钟后提醒我").name.empty());
    assert(parse_command("/提醒 1h 回家").name == "/提醒");
    AppConfig cfg;
    cfg.onebot.ws_url = "ws://localhost";
    cfg.onebot.access_token = "test";
    cfg.ai.api_base = "https://example.invalid";
    cfg.ai.model = "test";
    assert(validate_config(cfg).empty());
    cfg.features.parallel_tools = 9;
    assert(!validate_config(cfg).empty());
    cfg.features.parallel_tools = 1;
    cfg.features.mcp.tools = {"example"};
    cfg.features.mcp.url = "http://example.invalid/";
    assert(!validate_config(cfg).empty());
    cfg.features.mcp.url = "http://127.0.0.1:1/";
    assert(validate_config(cfg).empty());
}

void test_agent() {
    ToolRegistry tools;
    std::mutex mutex;
    std::condition_variable condition;
    int launched = 0;
    ToolSpec read;
    read.name = "read";
    read.allow_guest = true;
    read.parallel_read = true;
    tools.register_tool(read, [&](const auto& args, const auto&) {
        std::unique_lock<std::mutex> lock(mutex);
        ++launched;
        condition.notify_all();
        // 不依赖微秒级耗时判断并行度，两调用必须能一起进入临界区。
        assert(condition.wait_for(lock, std::chrono::seconds(2), [&] { return launched == 2; }));
        return args.at("n").dump();
    });
    FeatureConfig f;
    f.group_denied["9"] = {"read"};
    auto ctx = make_tool_context(f, 9, 2, SenderRole::kOwner);
    assert(tools.specs_for(ctx).empty());
    assert(tools.execute("read", "{}", ctx).find("权限不足") != std::string::npos);
    f.owner_only = {"read"};
    assert(tools.specs_for(make_tool_context(f, 1, 2, SenderRole::kFullAccess)).empty());
    ctx = make_tool_context(f, 1, 2, SenderRole::kOwner);
    int observations = 0;
    ctx.parallel_tools = 2;
    ctx.observe = [&](const auto&, auto) { ++observations; };
    auto complete = [](const std::vector<ChatMessage>& conversation, const auto&) {
        ChatMessage reply;
        if (conversation.empty()) {
            reply.tool_calls = {{"a","read",R"({"n":1})"}, {"b","read",R"({"n":2})"},
                                {"c","read",R"({ "n" : 1 })"}};
        } else {
            assert(conversation.size() == 4);
            assert(conversation[1].content == "1" && conversation[1].tool_call_id == "a");
            assert(conversation[2].content == "2" && conversation[2].tool_call_id == "b");
            assert(conversation[3].content == "1" && conversation[3].tool_call_id == "c");
            reply.content = "结果";
        }
        return reply;
    };
    assert(run_agent_loop(tools, {}, complete, 2, ctx) == "结果");
    assert(launched == 2 && observations == 2);
    ctx.expired = [] { return true; };
    assert(!run_agent_loop(tools, {}, complete, 2, ctx));
    auto spec = read;
    spec.name = "web_search";
    const std::string json = R"({"steps":[{"goal":"查资料","tool":"web_search","query":"今天"},
        {"goal":"未授权","tool":"reposcope","query":"不允许"}]})";
    assert(parse_agent_plan(json, {}).reads.empty());
    assert(parse_agent_plan(json, {spec}).reads.size() == 1);
    assert(parse_agent_plan("错误", {spec}).objectives.empty());
    McpConfig mcp;
    mcp.tools = {"weather"};
    mcp.url = "http://127.0.0.1:1";
    register_mcp(tools, mcp);
    assert(tools.execute("mcp_call", "{}", {0, 9, SenderRole::kFullAccess}).find("权限不足") != std::string::npos);
    assert(tools.execute("mcp_call", "{}", {}).find("未授权") != std::string::npos);
    // 即便模型对参数重新排版，可能有外部副作用的调用也不重复执行。
    ctx.expired = {};
    int external = 0;
    ToolSpec external_spec;
    external_spec.name = "mcp_call";
    tools.register_tool(external_spec, [&](const auto&, const auto&) {
        ++external;
        return "仅执行一次";
    });
    auto repeated = [](const auto& messages, const auto&) {
        ChatMessage reply;
        if (messages.empty()) {
            reply.tool_calls = {{"a", "mcp_call", R"({"name":"A","arguments":{}})"},
                                {"b", "mcp_call", R"({"arguments":{},"name":"A"})"}};
        } else {
            assert(messages.back().content.find("不再重复") != std::string::npos);
            reply.content = "调用完毕";
        }
        return reply;
    };
    assert(run_agent_loop(tools, {}, repeated, 2, ctx) == "调用完毕" && external == 1);
    SearchResult a, b;
    a.url = "https://www.example.org/info";
    a.snippet = "一份原文";
    b.url = "https://example.org/two";
    b.snippet = "另外一份";
    assert(build_evidence_pack({a, b}, 1500).find("不足以交叉验证") != std::string::npos);
    b.url = "https://example.com/";
    assert(build_evidence_pack({a, b}, 1500).find("有效主机 2") != std::string::npos);
    b.url = "javascript:bad";
    assert(build_evidence_pack({a, b}, 1500).find("javascript") == std::string::npos);
}

void test_persistence() {
    const std::string dir = "build/.test_features";
    std::filesystem::remove_all(dir);
    const Scope s{10, 42};
    SessionKey key{MessageType::kGroup, 42, 10, "游戏"};
    std::int64_t due = 0;
    {
        MemoryManager memory(dir, 2);
        ActivityStore db(dir + "/qlume.db");
        const auto scope = memory.fact_scope(key);
        assert(scope == "group:42#游戏");
        assert(db.set_style(s, "简洁") && !db.set_style(s, "未知"));
        assert(db.style({11, 42}) == "默认");
        assert(db.switch_topic(s, "游戏"));
        assert(!db.switch_topic(s, "游戏#默认"));
        assert(db.topic({11,42}).empty() && db.topic({10,43}).empty());
        assert(memory.edit_fact(10, scope, 0, "平时喜欢滑雪"));
        assert(memory.edit_fact(10, scope, 0, "住在广州"));
        auto hit = memory.retrieve(10, "爱好", 1, scope);
        assert(hit.front().content.find("滑雪") != std::string::npos);
        auto id = hit.front().id;
        assert(!memory.edit_fact(11, scope, id, "越权"));
        assert(!memory.edit_fact(10, "private", id, ""));
        assert(memory.edit_fact(10, scope, id, "更喜欢潜水"));
        assert(memory.retrieve(10, "潜水", 1, scope).front().content == "更喜欢潜水");
        memory.record_turns(key, "新话题", "回复");
        memory.set_summary(key, "只属于游戏");
        assert(memory.window({MessageType::kGroup, 42, 10}).empty());
        int batch = 0;
        auto embed = [&](const std::vector<std::string>& input) {
            ++batch;
            assert(input.size() == (batch == 1 ? 3 : batch == 2 ? 1 : 2));
            std::vector<std::vector<float>> vectors;
            for (const auto& t : input) {
                vectors.push_back(t == "住在广州" ? std::vector<float>{0, 1} : std::vector<float>{1, 0});
            }
            return vectors;
        };
        assert(memory.retrieve(10, "水下运动", 1, scope, embed).front().id == id);
        assert(memory.retrieve(10, "水下运动", 1, scope, embed).front().id == id);
        assert(memory.edit_fact(10, scope, id, "改成游泳"));
        assert(memory.retrieve(10, "水下运动", 1, scope, embed).front().id == id);
        assert(batch == 3);
        assert(db.save_note(10, "计算机硬件"));
        assert(db.notes(10, "电脑", 1).size() == 1);
        assert(db.notes(11, "电脑", 1).empty());
        assert(!db.delete_note(11, 1));
        auto run = [&](const std::string& text) {
            return local_command(parse_command(text), key, s, memory, db, 100, {}).value();
        };
        assert(run("/知识").find("私聊") != std::string::npos);
        assert(run("/提醒 -1s bad").find("例如") != std::string::npos);
        assert(run("5秒后提醒我出发").find("已安排") != std::string::npos);
        auto task = db.pending(s).at(0);
        assert(task.due == 105 && task.text == "出发");
        assert(!db.cancel({10, 43}, task.id));
        assert(!db.cancel({11, 42}, task.id));
        assert(!db.claim(104));
        assert(db.cancel(s, task.id));
        due = db.schedule(s, 130, "到期");
        db.schedule(s, 120, "回执丢失");
        assert(db.claim(120)->text == "回执丢失");
        db.record(TurnTrace{});
        db.heartbeat(120, true);
    }
    {
        MemoryManager memory(dir, 2);
        ActivityStore db(dir + "/qlume.db");
        assert(db.topic(s) == "游戏" && db.style(s) == "简洁");
        assert(memory.summary(key) == "只属于游戏");
        assert(memory.window(key).size() == 2);
        assert(memory.snapshot(10, memory.fact_scope(key)).size() == 2);
        assert(!db.claim(129));
        assert(db.claim(130)->id == due);
        db.finish(due, true);
        assert(!db.claim(200) && db.pending(s).empty());
        assert(db.switch_topic(s, ""));
        assert(db.topics(s).size() == 1 && db.topic(s).empty());
    }
    std::filesystem::remove_all(dir);
}
}  // namespace

int main() {
    test_intent();
    test_agent();
    test_persistence();
}
