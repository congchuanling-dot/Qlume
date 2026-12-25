#include <atomic>
#include <cassert>
#include <condition_variable>
#include <filesystem>
#include <mutex>

#include <sqlite3.h>
#include "qlume/util/time_utils.hpp"

#include "qlume/core/intent.hpp"
#include "qlume/core/memory.hpp"
#include "qlume/core/reminders.hpp"
#include "qlume/core/voice_reply.hpp"
#include "qlume/net/extensions.hpp"
#include "qlume/tools/search_planner.hpp"
#include "qlume/tools/web_search_tool.hpp"

namespace {
using namespace qlume;

void test_calendar() {
    const auto now = *parse_local_time("2028-01-31 10:30");
    assert(simple_greeting("你好！") && !simple_greeting("你好，查一下天气"));
    auto daily = calendar_request("每天早上八点提醒我喝水", now);
    assert(daily && daily->text == "喝水" && daily->rule.period == 86400);
    assert(format_local_time(daily->due) == "2028-02-01 08:00:00");
    auto monthly = calendar_request("每个月31号9:30提醒我交费", now);
    assert(monthly && format_local_time(monthly->due) == "2028-02-29 09:30:00");
    assert(format_local_time(next_occurrence(*monthly, monthly->due)) == "2028-03-31 09:30:00");
    auto weekly = calendar_request("每周五下午3点半提醒我写周报", now);
    assert(weekly && format_local_time(weekly->due) == "2028-02-04 15:30:00");
    auto interval = calendar_request("每隔两小时提醒我休息", now);
    assert(interval && next_occurrence(*interval, now + 36000) == now + 43200);
    auto rain = calendar_request("明天8点如果上海下雨提醒我带伞", now);
    assert(rain && rain->rule.mode == "rain" && rain->rule.place == "上海");
    auto digest = calendar_request("每天22点发群聊日报", now);
    assert(digest && digest->rule.mode == "digest");
    for (auto bad : {"每月0号8点提醒我出门", "每天25点提醒我上学", "每0小时提醒我休息",
                     "不要每天8点提醒我喝水", "明天8点如果下雨提醒我带伞", "每天8点提醒我"})
        assert(!calendar_request(bad, now));
    auto event = care_event("明天要去面试，有点紧张", now);
    assert(event && format_local_time(event->due) == "2028-02-01 19:00:00");
    assert(!care_event("他说我明天考试", now));
    ActivityStore db(":memory:");
    const Scope s{22, 0};
    assert(db.accept_event(s, -1, now));
    assert(!db.accept_event(s, -1, now + 1));
    assert(db.accept_event({22, 9}, -1, now + 1));
    assert(db.accept_event(s, -1, now + 86401));
    db.preference(s, "note", "出差中", now + 10);
    assert(db.relationship(s, now).note == "出差中");
    assert(db.relationship({22, 9}, now).note.empty());
    assert(db.relationship(s, now + 10).note.empty());
    assert(db.participate(17, now, 60, 2));
    assert(!db.participate(17, now + 59, 60, 2));
    assert(db.participate(17, now + 60, 60, 2));
    assert(!db.participate(17, now + 121, 60, 2));
    assert(db.participate(17, now + 86400, 60, 2));
    ModelSample sample;
    parse_usage(sample, {{"usage", {{"prompt_tokens", 36}, {"completion_tokens", 7}}}});
    assert(sample.input == 36 && sample.output == 7);
    parse_usage(sample, {{"usage", {{"prompt_tokens", -1}, {"completion_tokens", 4}}}});
    assert(sample.input == 36 && sample.output == 7);
}

void test_intent() {
    assert(intervention(" 停止生成！") == Intervention::kStop);
    assert(intervention("如何停止生成？") == Intervention::kNone);
    assert(intervention("不对，我是说晚上") == Intervention::kReplace);
    assert(intervention("重来,先看第二项") == Intervention::kReplace);
    assert(natural_followup("那第二个呢？"));
    assert(!natural_followup("今天吃饭了吗"));
    assert(plan_turn("你好", false, false, false).route == Route::kFast);
    assert(plan_turn("你好", true, false, false).route == Route::kVision);
    assert(plan_turn("你好，帮我排查", false, false, false).route == Route::kMain);
    assert(plan_turn("请核实资料", false, false, false).verify);
    assert(plan_turn("那第二个呢", false, false, true).guidance.find("上一轮") != std::string::npos);
    assert(cosine(vectorize("爱好"), vectorize("喜欢")) > 0.99);
    assert(cosine(vectorize(""), vectorize("短句")) == 0);
    assert(local_weekday(*parse_local_time("2026-12-23 17:30")) == "周三");
    assert(parse_local_time("2028-02-29T14:00:00"));
    assert(!parse_local_time("2026-02-29 09:10:00"));
    assert(!parse_local_time("2026-12-23 24:00"));
    assert(!parse_local_time("2026-12-23 09:10:30Z"));
    assert(understand_request("总结一下群聊消息", true).intent == ChatIntent::kDigest);
    assert(understand_request("请帮我总结最近 17 条群消息", true).argument == "17");
    assert(understand_request("群里刚才聊了什么？", true).intent == ChatIntent::kDigest);
    assert(understand_request("总结一下群聊消息", false).intent == ChatIntent::kChat);
    assert(understand_request("不要总结一下群聊消息", true).intent == ChatIntent::kChat);
    assert(understand_request("总结一下这篇文章", true).intent == ChatIntent::kChat);
    // 回复方式不靠前缀判断，整句原话交给模型。
    assert(understand_request("你用语音给我发个早上好", true).intent == ChatIntent::kChat);
    assert(understand_request("用语音回复我，Hello!", false).intent == ChatIntent::kChat);
    assert(understand_request("朗读一下这个功能怎么实现的？", false).intent == ChatIntent::kChat);
    assert(understand_request("帮我画一张小狗", false).argument == "小狗");
    for (auto text : {"/总结 50", "/规划 任务", "/风格 简洁", "/记住 喜好", "/收藏 资料"}) {
        assert(understand_request(text, true).intent == ChatIntent::kChat);
    }
    MediaConfig disabled;
    disabled.speech_provider = "off";
    assert(!can_transcribe(disabled) && !can_synthesize(disabled));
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

void test_voice_mode() {
    const std::string input = "你用语音给我发个早上好";
    assert(voice_reply_spec().name == kVoiceReply);
    ChatMessage reply{Role::kAssistant, "普通回答"};
    assert(!voice_reply_text(reply, input));
    reply.tool_calls.push_back({"a", kVoiceReply, R"({"source":"用语音给我发个","text":"早上好"})"});
    assert(voice_reply_text(reply, input) == "早上好");
    assert(!voice_reply_text(reply, "刚才你说什么？"));
    assert(!voice_reply_text(reply, ""));
    reply.tool_calls.push_back({"b", "manage_reminder", "{}"});
    assert(!voice_reply_text(reply, input));
    reply.tool_calls.resize(1);
    for (const auto& bad : {"bad json", "{}", R"({"source":"语音","text":""})",
                            R"({"source":"语音","text":"[at:123]早上好"})",
                            R"({"source":"语音","text":"早上好","user_id":42})"}) {
        reply.tool_calls.front().arguments = bad;
        assert(!voice_reply_text(reply, input));
    }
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

void test_semantic_reminders() {
    using Json = nlohmann::json;
    const std::string dir = "build/.test_reminder_migration";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto file = dir + "/qlume.db";
    const Scope scope{31, 321};
    const auto now = *parse_local_time("2026-12-23 22:00:00");
    // 旧数据库的任务不能因增加到点文案而丢失。
    sqlite3* raw = nullptr;
    assert(sqlite3_open(file.c_str(), &raw) == SQLITE_OK);
    assert(sqlite3_exec(raw,
        "CREATE TABLE reminders(id INTEGER PRIMARY KEY AUTOINCREMENT,user_id INTEGER,"
        "group_id INTEGER,due INTEGER,content TEXT,state TEXT);"
        "INSERT INTO reminders VALUES(1,31,321,88,'旧任务','pending');",
        nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(raw);
    {
        ActivityStore db(file);
        auto old = db.claim(90);
        assert(old && format_notification(*old) == "到点啦，旧任务");
        db.finish(old->id, true);

        ToolRegistry tools;
        register_reminder_tool(tools);
        const auto input = "我眯一会，过半个钟头喊我";
        const Json create{{"action", "create"}, {"source", "过半个钟头喊我"},
                          {"task", "起床"}, {"delay_seconds", 1800},
                          {"notification", "醒醒，睡了半小时啦。"}};
        ToolContext ctx;
        ctx.group_id = 321;
        ctx.user_id = 31;
        ctx.role = SenderRole::kGuest;
        ReminderTurn turn(db, scope, input);
        ctx.reminders = &turn;
        ctx.disabled = {kReminderTool};
        assert(tools.specs_for(ctx).empty());
        assert(tools.execute(kReminderTool, create.dump(), ctx).find("权限不足") != std::string::npos);
        ctx.disabled.clear();
        ctx.expired = [] { return true; };
        tools.execute(kReminderTool, create.dump(), ctx);
        assert(db.pending(scope).empty());
        ctx.expired = {};

        // 其他用户或工具输出的内容不能授权当前会话的写操作。
        ReminderTurn unrelated(db, scope, "推荐一首歌");
        unrelated.execute(create, now);
        assert(db.pending(scope).empty());
        ToolSpec reader;
        reader.name = "read";
        reader.parallel_read = reader.allow_guest = true;
        tools.register_tool(reader, [&](const auto&, const auto&) { return std::string(input); });
        int round = 0;
        auto injected = [&](const auto&, const auto& specs) -> std::optional<ChatMessage> {
            ChatMessage reply;
            if (++round == 1) reply.tool_calls.push_back({"1", "read", "{}"});
            else if (round == 2) {
                assert(specs.size() == 1 && specs.front().name == "read");
                reply.tool_calls.push_back({"2", kReminderTool, create.dump()});
            } else reply.content = "没有操作";
            return reply;
        };
        assert(run_agent_loop(tools, {}, injected, 3, ctx) == "没有操作");
        assert(db.pending(scope).empty());

        for (const Json& bad : {Json(0), Json(-1), Json(2592001), Json("10"), Json(1.5)}) {
            auto args = create;
            args["delay_seconds"] = bad;
            ReminderTurn invalid(db, scope, input);
            invalid.execute(args, now);
            assert(invalid.awaiting_details());
        }
        auto args = create;
        args["local_time"] = "2026-12-24 09:30";
        ReminderTurn(db, scope, input).execute(args, now);
        args.erase("delay_seconds");
        args["local_time"] = "2026-12-23 21:00";
        ReminderTurn(db, scope, input).execute(args, now);
        assert(db.pending(scope).empty());

        ReminderTurn question(db, scope, "等会儿叫我");
        question.execute({{"source", "等会儿叫我"}, {"action", "clarify"}}, now);
        assert(question.awaiting_details() && db.pending(scope).empty());
        auto result = turn.execute(create, now);
        assert(result.find("22:30:00") != std::string::npos && !turn.fallback().empty());
        assert(turn.execute(create, now + 60) == result);
        auto jobs = db.pending(scope);
        assert(jobs.size() == 1 && jobs.front().due == now + 1800);
        assert(format_notification(jobs.front()) == "醒醒，睡了半小时啦。");
        const auto id = jobs.front().id;
        assert(!db.reschedule({32, 321}, id, now + 1));
        assert(!db.reschedule({31, 322}, id, now + 1));
        ReminderTurn change(db, scope, "那个再往后挪十分钟");
        change.execute({{"source", "往后挪十分钟"}, {"action", "list"}}, now);
        change.execute({{"source", "往后挪十分钟"}, {"action", "reschedule"},
                        {"id", id}, {"shift_seconds", 600},
                        {"notification", "该起床啦。"}}, now);
        assert(db.pending(scope).front().due == now + 2400);
        assert(db.pending(scope).front().notification == "该起床啦。");
        ReminderTurn other(db, {32, 321}, "取消");
        other.execute({{"source", "取消"}, {"action", "cancel"}, {"id", id}}, now);
        assert(db.pending(scope).size() == 1);
        ReminderTurn cancel(db, scope, "不用喊我了");
        cancel.execute({{"source", "不用喊我了"}, {"action", "list"}}, now);
        cancel.execute({{"source", "不用喊我了"}, {"action", "cancel"}, {"id", id}}, now);
        assert(db.pending(scope).empty());
        args["local_time"] = "2026-12-24 09:30";
        ReminderTurn(db, scope, input).execute(args, now);
        assert(db.pending(scope).front().due == *parse_local_time("2026-12-24 09:30:00"));
    }
    {
        ActivityStore db(file);
        assert(db.pending(scope).size() == 1);
        assert(!db.claim(now + 60));
        auto job = db.claim(*parse_local_time("2026-12-24 09:30"));
        assert(job && format_notification(*job) == "醒醒，睡了半小时啦。");
        assert(!db.claim(now + 86400));
    }
    std::filesystem::remove_all(dir);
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
        const std::string query = "查成都天气，顺便半小时后提醒我喝水";
        const std::string clause = "半小时后提醒我喝水";
        assert(confirms_reminder(query, clause, query));
        assert(confirms_reminder(query, clause, "顺便半小时后提醒我喝水"));
        assert(confirms_reminder(query, clause, "提醒我喝水"));
        assert(!confirms_reminder(query, clause, "查成都天气"));
        assert(!confirms_reminder(query, clause, "明早提醒我喝水"));
        assert(!confirms_reminder(query, clause, ""));
        assert(!confirms_reminder(query, "虚构的子句", query));
        ReminderTurn turn(db, s, "五秒后喊我出发");
        auto created = turn.execute({{"action", "create"}, {"source", "五秒后喊我出发"},
                                    {"delay_seconds", 5}, {"task", "出发"}}, 100);
        assert(created.find("创建成功") != std::string::npos);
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
        assert(memory.summary(key) == "只属于游戏");
        assert(memory.window(key).size() == 2);
        assert(memory.snapshot(10, memory.fact_scope(key)).size() == 2);
        assert(!db.claim(129));
        assert(db.claim(130)->id == due);
        db.finish(due, true);
        assert(!db.claim(200) && db.pending(s).empty());
        assert(db.schedule(s, now_epoch_seconds() - 90000, "周期", "", {"plain", "", 86400}));
        assert(db.claim(now_epoch_seconds())->text == "周期");
        assert(db.accept_event(s, 123, now_epoch_seconds()));
    }
    {
        ActivityStore db(dir + "/qlume.db");
        assert(!db.accept_event(s, 123, now_epoch_seconds()));
        const auto next = db.pending(s);
        assert(next.size() == 1 && next.front().text == "周期");
        assert(next.front().due > now_epoch_seconds() && !db.claim(now_epoch_seconds()));
    }
    std::filesystem::remove_all(dir);
}
}  // namespace

int main() {
    test_calendar();
    test_intent();
    test_voice_mode();
    test_agent();
    test_semantic_reminders();
    test_persistence();
}
