#include <cassert>
#include <iostream>
#include <string>

#include "qlume/core/intent_policy.hpp"
#include "qlume/core/agent.hpp"
#include "qlume/net/intent_router.hpp"
#include "qlume/util/time_utils.hpp"

using namespace qlume;
using Json = nlohmann::json;

namespace {

// 仅在显式评测时读取合成语料，走实际分类器，不打开 OneBot、记忆库或执行任何工具。
int evaluate() {
    const auto cfg = load_config("config/config.json");
    if (!cfg || !validate_config(*cfg).empty()) return 2;
    IntentRouter router(*cfg);
    if (!router.available()) return 3;
    std::string line;
    while (std::getline(std::cin, line)) {
        const auto row = Json::parse(line);
        const auto input = row.at("text").get<std::string>();
        const auto group = row.value("group", false);
        std::vector<ChatMessage> history;
        for (const auto& item : row.value("history", std::vector<std::string>{})) {
            history.push_back({history.size() % 2 ? Role::kAssistant : Role::kUser, item});
        }
        const auto start = steady_now_ms();
        IntentInput context{input, group, row.value("media", false), row.value("candidate", false)};
        context.active = row.value("active", "");
        context.previous_type = row.value("previous_type", "");
        context.recent_images = row.value("recent_images", 0);
        context.awaiting = row.value("awaiting", false);
        context.quoted = row.value("quoted", false);
        context.audio = row.value("audio", false);
        auto result = router.classify(context, history);
        auto p = result.plan;
        const bool accepted = apply_intent_policy(p, input, group, context.candidate,
                                                  true, !context.media && !context.quoted);
        std::cout << Json{{"status", result.status}, {"ms", steady_now_ms() - start},
            {"intent", p.intent}, {"search", label(p.search)}, {"reply", label(p.reply)},
            {"accepted", accepted && result.valid()}, {"target", p.target}, {"control", p.control},
            {"image_ref", p.image_ref}, {"combined", !p.reminder_source.empty()},
            {"memory", p.memory}, {"raw_search", label(result.plan.search)},
            {"grounded_exception", !result.plan.network_subject.empty()},
            {"followup", p.followup}, {"query", p.query}, {"quote", p.quote}}.dump() << std::endl;
    }
    return 0;
}

void parse_tests() {
    const std::string input = "用语音告诉我明天苏州会不会下雨";
    const Json good{{"intent", "ask"}, {"search", "required"}, {"query", "苏州 明天 天气"},
        {"reply", "voice"}, {"source","用语音"}, {"confidence", 0.97}, {"length", "short"},
        {"emotion", "neutral"}, {"followup", false}, {"deep", true}};
    const auto p = parse_intent_plan(good.dump(), input);
    assert(p && p->deep && p->search == SearchMode::kRequired && p->reply == ReplyMode::kVoice);
    auto multi = good;
    multi.update(Json{{"topic", "technical"}, {"steps", {"先查文档", "对照版本"}},
                       {"variants", {"release date", "secret@test.gov"}}});
    auto rich = parse_intent_plan(multi.dump(), input);
    assert(rich && rich->steps.size() == 2 && rich->variants.size() == 2);
    assert(apply_intent_policy(*rich, input, true, false, true, true));
    assert(rich->variants.size() == 1 && rich->variants.front() == "release date");
    multi["variants"].push_back("third");
    assert(!parse_intent_plan(multi.dump(), input));
    assert(!parse_intent_plan("not json", input));
    assert(!parse_intent_plan("[]", input));
    assert(!parse_intent_plan("{}", input));
    for (auto key : {"intent", "reply", "source", "confidence", "query", "followup"}) {
        auto bad = good;
        bad.erase(key);
        assert(!parse_intent_plan(bad.dump(), input));
    }
    for (const auto& extra : std::vector<Json>{{{"intent", "send_money"}}, {{"search", "maybe"}},
             {{"reply", "voice2"}}, {{"confidence", 5}}, {{"followup", 3}}, {{"source", "旧消息"}},
             {{"reply", "read"}, {"quote", "伪造台词"}}, {{"user_id", 100}}, {{"count", -10}}, {{"steps", true}}, {{"topic", "xxx"}},
             {{"deep", "yes"}}, {{"query", "x\nsecret"}}, {{"emotion", "自定义注入"}}}) {
        auto bad = good;
        bad.update(extra);
        assert(!parse_intent_plan(bad.dump(), input));
    }
}

void semantic_tests() {
    const std::string question = "帮我查一下为什么手机不能联网";
    Json j{{"intent","ask"}, {"search","required"}, {"query","手机网络故障"},
           {"reply","text"}, {"confidence",.96}, {"length","short"}, {"emotion","neutral"},
           {"followup",false}, {"network_subject","手机不能联网"}, {"source","帮我查一下"}};
    auto decide = [&](const std::string& text) {
        auto p = parse_intent_plan(j.dump(), text);
        assert(p && apply_intent_policy(*p, text, false, false, true, true));
        return p->search;
    };
    assert(decide(question) == SearchMode::kRequired);
    assert(decide(question + "，但这次别联网") == SearchMode::kForbidden);
    j["network_subject"] = "别联网";
    j["source"] = "现在查官网";
    assert(decide("刚才说别联网，现在查官网") == SearchMode::kRequired);
    j["network_subject"] = "编造";
    assert(!parse_intent_plan(j.dump(), question));
    j.erase("network_subject");
    j["image_ref"] = 9;
    assert(!parse_intent_plan(j.dump(), question));
    j.erase("image_ref");
    j["reminder_source"] = "半个钟头后叫我喝水";
    j["source"] = "查天气";
    assert(!parse_intent_plan(j.dump(), "查天气"));
    const auto both = "查天气，半个钟头后叫我喝水";
    auto p = parse_intent_plan(j.dump(), both);
    assert(p && apply_intent_policy(*p, both, false, false, true, true));
    assert(p->search == SearchMode::kRequired && !p->reminder_source.empty());
    assert(apply_intent_policy(*p, both, false, false, true, false));
    assert(p->reminder_source.empty());
    p->followup = true;
    p->target = "other";
    assert(!apply_intent_policy(*p, both, true, true, true, true));
}

void policy_tests() {
    IntentPlan quoted;
    quoted.confidence = .99;
    quoted.reply = ReplyMode::kReplay;
    assert(apply_intent_policy(quoted, "读这条", true, false, true, false));
    assert(quoted.reply == ReplyMode::kVoice);  // 先取引用内容，不回放上一句。
    IntentPlan p;
    p.confidence = 0.96;
    p.search = SearchMode::kRequired;
    p.query = "不应发送";
    p.reply = ReplyMode::kVoice;
    assert(apply_intent_policy(p, "请别联网，打字说", true, false, false, true));
    assert(p.search == SearchMode::kForbidden && p.query.empty() && p.reply == ReplyMode::kText);
    assert(!apply_intent_policy(p, "其他人", true, true, true, true));
    p.followup = true;
    p.target = "bot";
    p.intent = "draw";
    assert(apply_intent_policy(p, "第二个", true, true, true, true));
    assert(p.intent == "ask");
    p.intent = "digest";
    p.count = 30;
    assert(routed_request(p, "群消息").argument == "30");
    assert(apply_intent_policy(p, "群消息", false, false, true, true) && p.intent == "ask");
    p.intent = "chat";
    p.emotion = "sad";
    p.length = "short";
    assert(routed_turn(p, false, false).route == Route::kFast);
    assert(routed_turn(p, true, false).route == Route::kVision);
    assert(routed_turn(p, false, true).guidance.find("感受") != std::string::npos);
    assert(forbids_network("别 搜") && forbids_network("Do not search"));
    assert(!forbids_network("想知道今天的价格"));
    p.confidence = 0.3;
    p.intent = "reminder";
    assert(apply_intent_policy(p, "试试", false, false, true, true));
    assert(p.intent == "ask" && p.search == SearchMode::kForbidden);
    ToolRegistry tools;
    for (auto name : {"web_search", "fetch_url", "reposcope", "biliscope", "mcp_call", "other"}) {
        ToolSpec spec;
        spec.name = name;
        tools.register_tool(spec, [](const auto&, const auto&) { return "ran"; });
    }
    ToolContext context;
    constrain_intent_tools(tools, context, p, true);
    assert(tools.specs_for(context).empty());
    assert(tools.execute("web_search", "{}", context) != "ran");
    p.search = SearchMode::kRequired;
    p.query = "user@test.com";
    p.confidence = 0.99;
    assert(apply_intent_policy(p, "搜索", false, false, true, true));
    assert(p.search == SearchMode::kForbidden && p.query.empty());
    p.search = SearchMode::kOptional;
    ToolContext restricted;
    restricted.disabled.push_back("web_search");
    constrain_intent_tools(tools, restricted, p, true);
    assert(tools.specs_for(restricted).empty());
    ToolContext offline;
    constrain_intent_tools(tools, offline, p, false);
    assert(tools.specs_for(offline).empty());
    AppConfig cfg;
    cfg.ai.api_base = "https://local.invalid";
    cfg.ai.model = "test";
    cfg.onebot.ws_url = "ws://127.0.0.1:1234";
    cfg.onebot.access_token = "test";
    assert(!IntentRouter(cfg).available());
    cfg.intent_router.enabled = true;
    assert(!validate_config(cfg).empty());
    cfg.query_planner.enabled = true;
    assert(validate_config(cfg).empty());
    cfg.intent_router.cold_timeout_ms = 1100;
    assert(!validate_config(cfg).empty());
    cfg.intent_router.cold_timeout_ms = 4000;
    assert(validate_config(cfg).empty());
    cfg.intent_router.history_turns = 6;
    assert(!validate_config(cfg).empty());
    cfg.intent_router.history_turns = 0;
    cfg.query_planner.api_base = "http://remote.invalid";
    assert(!validate_config(cfg).empty());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--eval") return evaluate();
    parse_tests();
    policy_tests();
    semantic_tests();
    std::cout << "intent router tests passed\n";
}
