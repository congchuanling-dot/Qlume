"""经过真实 QQ 协议解析、分类 HTTP 请求、工具、投递、数据库及后台的隔离回归。"""
from contextlib import closing
import json
import os
import sqlite3
import time

import admin
import reminder_flow


def classify(handler, body):
    assert "意图分类器" in body["messages"][0]["content"]
    assert body["thinking"]["type"] == "disabled" and body["response_format"]["type"] == "json_object"
    data = json.loads(body["messages"][-1]["content"])
    handler.server.classified.append(data)
    q = data["current"]
    assert set(data) <= {"current", "group", "media", "candidate", "history", "date",
                         "previous_type", "recent_images", "active", "quoted", "audio", "awaiting"}
    assert len(data["history"]) <= 4
    p = dict(intent="ask", search="none", reply="text", followup=False, confidence=.98,
             emotion="neutral", length="normal")
    if data["candidate"]:
        p.update(target="bot", followup=True)
    if data.get("active"):
        choice = {"你先歇一会，等我补充": "stop", "换成后面这个": "replace",
                  "再限定五百块": "append"}.get(q, "continue")
        p = dict(target="bot", control=choice, source=q, confidence=.97, followup=True)
    elif q in ("查成都天气，半个钟头后叫我喝水", "查成都天气，如果下雨，半个钟头后叫我喝水"):
        p.update(search="required", query="weather chengdu", reminder_source="半个钟头后叫我喝水")
    elif q == "帮我查一下为什么手机不能联网":
        p.update(search="required", query="mobile network", network_subject="手机不能联网",
                 source="帮我查一下")
    elif q == "右上角的红字是什么意思":
        assert data["recent_images"] == 1
        p.update(image_ref=1, followup=True)
    elif q == "别看上一张了，单聊这个概念":
        assert data["recent_images"] == 1
    elif q == "读懂这段引用":
        assert data["quoted"] and data["media"]
    elif q == "同事们我们先开会":
        p.update(target="other", followup=False)
    elif q == "帮我道声早安，台词是早上好":
        p.update(reply="read", quote="早上好", source="帮我道声早安")
    elif q == "念刚才那句":
        p.update(reply="replay", source=q, followup=True)
    elif q == "随口说点什么我听听":
        p.update(reply="voice", source=q)
    elif q == "想听一段测试":
        p.update(reply="voice", source=q)
    elif q == "这俩城市哪个更适合旅行":
        p.update(intent="plan", length="detailed", steps=["列出出行预算", "对比交通"])
    elif q == "后者这会儿冷不冷，讲给我听":
        assert data["candidate"] and "伦敦" in data["history"][-1]["content"]
        p.update(search="required", query="weather London", reply="voice", source="讲给我听",
                 followup=True)
    elif q == "离线限定，别联网":
        p.update(search="required", query="forbidden")
    elif q == "确认下当地实时预报":
        p.update(search="required", query="weather today")
    elif q == "你自己看要不要查":
        p.update(search="optional")
    elif q == "我错过了群里啥，念给我听":
        p.update(intent="digest", count=25, reply="voice", source="念给我听")
    elif q == "我想看一棵松树的插画":
        p.update(intent="draw", quote="一棵松树", source=q)
    elif q == "用 MCP 天气":
        p.update(intent="mcp", source=q)
    elif q == "半个钟头后叫我喝水":
        p.update(intent="reminder", source=q)
    elif q == "陪我坐坐好吗":
        p.update(intent="chat", emotion="sad", length="short")
    elif q == "模型拿不准":
        p.update(intent="reminder", source=q, confidence=.2)
    elif q in ("分类太慢", "取消这次识别"):
        handler.server.slow.set()
        time.sleep(1.55)
        p.update(search="required", query="late")
    elif q == "识别测试语音":
        p.update(intent="chat", length="short")
    elif q == "模型引用了历史":
        p.update(reply="read", source="不存在", quote="早上好")
    elif q == "请联网找一份报告":
        p.update(search="forbidden")
    content = "{" if q == "模型坏格式" else json.dumps(p, ensure_ascii=False)
    try:
        handler.send_response(200)
        handler.end_headers()
        handler.wfile.write(json.dumps({"choices": [{"message": {"content": content}}]}).encode())
    except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
        # 这两个用例会主动断开请求，可能在模拟服务写响应头时就已退出。
        if q not in ("分类太慢", "取消这次识别"):
            raise


def respond(body, delta, question):
    names = [x["function"]["name"] for x in body.get("tools", [])]
    assert "reply_with_voice" not in names
    messages = body["messages"]
    if "manage_reminder" in names and "【完整原话】" in str(messages):
        assert "查成都天气" in str(messages) and "核查资料" not in str(messages)
        assert question == "半个钟头后叫我喝水"
        if "如果下雨" in str(messages):
            delta(content="这是条件提醒，不要执行")
            return
        # 主模型有时会逐字摘录整句，仍须与分类器定位的提醒子句吻合。
        source = "查成都天气，半个钟头后叫我喝水"
        params = body["tools"][0]["function"]["parameters"]["properties"]
        assert params["action"]["enum"] == ["create"]
        args = dict(action="create", source=source, task="喝水", delay_seconds=1800)
        delta(tool_calls=[dict(index=0, id="timer-mixed",
                               function=dict(name="manage_reminder", arguments=json.dumps(args)))])
        return
    if "manage_reminder" in names and reminder_flow.model_reply(messages, names, delta, question):
        return
    prompt = messages[0]["content"]
    if messages[-1]["role"] == "tool":
        delta(content="可选搜索完成")
        return
    q = question.strip()
    if q == "先给我一份完整方案":
        time.sleep(.65)
        delta(content="这是被取消的旧回答")
    elif q == "换成后面这个":
        delta(content="替换成功")
    elif q.endswith("再限定五百块"):
        assert "先给我一份完整方案" in q
        delta(content="补充成功")
    elif q in ("查成都天气，半个钟头后叫我喝水", "查成都天气，如果下雨，半个钟头后叫我喝水"):
        assert not names
        if "无法联网核实" in prompt:
            delta(content="天气暂时查不到")
        else:
            assert "核查资料" in str(messages)
            delta(content="成都天气已查")
    elif q == "帮我查一下为什么手机不能联网":
        assert "核查资料" in str(messages) and not names
        delta(content="查过了")
    elif q == "读懂这段引用":
        assert "引用内容44" in str(messages)
        delta(content="读懂了")
    elif q in ("这是刚才的截图", "右上角的红字是什么意思"):
        assert messages[-1]["content"][-1]["type"] == "image_url"
        delta(content="有图")
    elif q == "别看上一张了，单聊这个概念":
        assert isinstance(messages[-1]["content"], str)
        delta(content="没有图")
    elif q == "陪我坐坐好吗":
        assert "感受" in prompt and "一两句" in prompt and body["model"] == "mock-fast"
        delta(content="在呢")
    elif q == "这俩城市哪个更适合旅行":
        assert "列出出行预算" in str(messages) and "依赖" in prompt and "具体依据" in prompt
        delta(content="巴黎和伦敦")
    elif q == "后者这会儿冷不冷，讲给我听":
        assert "核查资料" in str(messages) and "web_search" not in names
        delta(content="这是语音")
        delta(content="测试")
    elif q == "随口说点什么我听听":
        delta(content="晚安")
    elif q == "想听一段测试":
        delta(content="模拟失败回退")
    elif q == "我错过了群里啥，念给我听":
        assert "【群记录】" in messages[-1]["content"] and not names
        delta(content="聊了周末的安排。")
    elif q == "你自己看要不要查":
        assert names == ["web_search"], names
        delta(tool_calls=[dict(index=0, id="search", function=dict(name="web_search",
                                       arguments='{"query":"weather rain"}'))])
    elif q == "确认下当地实时预报":
        assert "无法联网核实" in prompt and not names
        delta(content="暂时查不到")
    else:
        assert not names, (q, names)
        delta(content="正常文字")


def exercise(ws, model, cfg, root):
    model.spoken = []
    db_path = root / "data/qlume.db"
    seq = 1000

    def ask(text, group=0, user=31, at=True, record=False, photo=False, quote=False):
        nonlocal seq
        seq += 1
        parts = [dict(type="record", data=dict(file="voice.silk"))] if record else [
            dict(type="text", data=dict(text=text))]
        if photo:
            parts.append(dict(type="image", data=dict(url=f"http://127.0.0.1:{model.server_port}/photo.png")))
        if quote:
            parts.insert(0, dict(type="reply", data=dict(id="44")))
        if at and group:
            parts.insert(0, dict(type="at", data=dict(qq="99")))
        ws.send(json.dumps(dict(post_type="message", message_type="group" if group else "private",
                                self_id=99, user_id=user, group_id=group, message_id=seq,
                                time=int(time.time()), sender=dict(nickname="tester"), message=parts)))

    def receive(expected, user=31, group=0):
        action = json.loads(ws.recv(timeout=8))
        if group:
            assert action["action"] == "send_group_msg" and int(action["params"]["group_id"]) == group
        else:
            assert action["action"] == "send_private_msg" and int(action["params"]["user_id"]) == user
        parts = action["params"]["message"]
        if expected in ("record", "image"):
            assert [p["type"] for p in parts] == [expected], str(parts)[:120]
        else:
            if group:
                assert parts[0] == dict(type="at", data=dict(qq=str(user)))
            for fragment in expected if isinstance(expected, tuple) else [expected]:
                assert fragment in parts[-1]["data"]["text"], parts
        ws.send(json.dumps(dict(status="ok", retcode=0, echo=action["echo"])))
        time.sleep(.08)

    def check(text, expected, **kw):
        n = len(model.classified)
        ask(text, **kw)
        receive(expected, kw.get("user", 31), kw.get("group", 0))
        assert len(model.classified) == n + 1, text

    def silent():
        try:
            result = ws.recv(timeout=.35)
        except TimeoutError:
            return
        raise AssertionError(str(result)[:90])

    check("陪我坐坐好吗", "在呢")
    n = len(model.calls)
    check("帮我道声早安，台词是早上好", "record")
    check("念刚才那句", "record")
    assert model.spoken == ["早上好", "早上好"]
    assert not any(c.get("stream") for c in model.calls[n:])
    check("随口说点什么我听听", "record")
    check("想听一段测试", "模拟失败回退")
    # 普通用户能直接朗读和回听本人上一句，换个人或换群时没有上一句。
    check("帮我道声早安，台词是早上好", "record", user=42)
    check("念刚才那句", "record", user=42)
    n = len(model.spoken)
    check("念刚才那句", "你想听哪一句", user=43)
    check("念刚才那句", "你想听哪一句", user=42, group=888)
    check("帮我道声早安，台词是早上好", "正常文字", user=42, group=889)
    assert len(model.spoken) == n
    check("随口说点什么我听听", "record", user=42, group=888)
    check("", "正常文字", user=42, record=True, group=888)
    assert model.classified[-1]["current"] == "识别测试语音"
    check("我想看一棵松树的插画", "这边暂时用不了画图", user=42)
    check("用 MCP 天气", "这边用不了 MCP", user=42)
    check("", "正常文字", record=True)
    assert model.classified[-1]["current"] == "识别测试语音"
    check("这俩城市哪个更适合旅行", "巴黎和伦敦", group=789)
    n = len(model.classified)
    ask("不是同一个人", group=789, user=32, at=False)
    ask("不是同一个群", group=790, at=False)
    silent()
    assert len(model.classified) == n
    check("后者这会儿冷不冷，讲给我听", "record", group=789, at=False)
    assert model.spoken[-1] == "这是语音测试" and model.requests_seen
    assert sum("London" in path for path in model.requests_seen) == 1, model.requests_seen
    ask("同事们我们先开会", group=789, at=False)
    silent()
    assert model.classified[-1]["candidate"]
    # 第一次插话判断为发给同事，随后无 @ 的追问仍送入模型。
    check("念刚才那句", "record", group=789, at=False)
    assert model.spoken[-1] == "这是语音测试"
    check("我错过了群里啥，念给我听", "record", group=789)
    check("念刚才那句", "record", group=789, at=False)
    assert model.spoken[-1] == "聊了周末的安排。"
    assert model.classified[-1]["previous_type"] == "digest"
    check("我错过了群里啥，念给我听", "record", group=789, user=42)
    check("我想看一棵松树的插画", "image")
    check("半个钟头后叫我喝水", "半小时")
    check("半个钟头后叫我喝水", "半小时", user=42)
    check("你自己看要不要查", "可选搜索完成", user=42)
    check("这是刚才的截图", "有图", user=66, photo=True)
    check("右上角的红字是什么意思", "有图", user=66)
    check("别看上一张了，单聊这个概念", "没有图", user=66)
    check("读懂这段引用", "读懂了", user=67, quote=True)
    check("帮我查一下为什么手机不能联网", "查过了", user=68)
    combined = "查成都天气，半个钟头后叫我喝水"
    check(combined, ("成都天气已查", "喝水这事我记下了"), user=69)
    check("查成都天气，如果下雨，半个钟头后叫我喝水", ("成都天气已查", "还没设上"), user=71)
    with closing(sqlite3.connect(db_path)) as db:
        assert admin.change(db, dict(action="switch", name="reminders", paused=True))
        db.commit()
        check(combined, ("成都天气已查", "提醒这会儿关着"), user=72)
        assert admin.change(db, dict(action="switch", name="reminders", paused=False))
        assert admin.change(db, dict(action="switch", name="tools", paused=True))
        db.commit()
        check(combined, ("天气暂时查不到", "没法设置提醒"), user=73)
        assert admin.change(db, dict(action="switch", name="tools", paused=False))
        db.commit()
        assert db.execute("SELECT user_id,content FROM reminders WHERE user_id IN (69,71,72,73)").fetchall() == [(69, "喝水")]
    for control, expected in [("你先歇一会，等我补充", None), ("换成后面这个", "替换成功"),
                              ("再限定五百块", "补充成功")]:
        previous = len(model.classified)
        ask("先给我一份完整方案", user=70)
        for _ in range(80):
            if len(model.classified) > previous:
                break
            time.sleep(.02)
        time.sleep(.07)
        ask(control, user=70)
        if expected:
            receive(expected, user=70)
        else:
            time.sleep(.6)
            silent()
    print("PASS semantic interruption, digest replay, unrelated chat, image context and mixed jobs")
    before = len(model.requests_seen)
    check("离线限定，别联网", "正常文字")
    check("请联网找一份报告", "正常文字")
    check("模型坏格式", "正常文字")
    check("模型引用了历史", "正常文字")
    check("模型拿不准", "正常文字")
    model.slow.clear()
    check("分类太慢", "正常文字")
    model.slow.clear()
    ask("取消这次识别")
    assert model.slow.wait(2)
    ask("别回了")
    silent()
    with closing(sqlite3.connect(db_path)) as db:
        db.row_factory = sqlite3.Row
        assert admin.change(db, dict(action="switch", name="media", paused=True))
        db.commit()
        before_pause = len(model.spoken), model.extensions.count("/v1/audio/transcriptions")
        check("帮我道声早安，台词是早上好", "正常文字", user=42)
        ask("", user=42, record=True)
        receive("我这边还听不了语音", user=42)
        assert before_pause == (len(model.spoken), model.extensions.count("/v1/audio/transcriptions"))
        assert admin.change(db, dict(action="switch", name="media", paused=False))
        assert admin.change(db, dict(action="switch", name="tools", paused=True))
        db.commit()
        check("确认下当地实时预报", "暂时查不到")
        assert admin.change(db, dict(action="switch", name="tools", paused=False))
        assert admin.change(db, dict(action="switch", name="intent", paused=True))
        db.commit()
        n = len(model.classified)
        ask("半个钟头后叫我喝水")
        receive("正常文字")
        assert len(model.classified) == n and len(model.requests_seen) == before
        snapshot = admin.snapshot(db, cfg)
        rows = [x["decision"] for x in snapshot["traces"] if x["decision"]]
        assert {"invalid", "timeout", "cancelled", "paused", "uncertain", "ok"} <= {r["status"] for r in rows}
        assert {"tts_fallback", "ignored", "voice", "image", "text"} <= {r["outcome"] for r in rows}
        assert any(r.get("combined") and r["first_delivery"] >= 0 for r in rows)
        assert any(r.get("reason") == "not_addressed" for r in rows)
        assert any(r.get("proposed_search") == "required" and r["search"] == "forbidden" for r in rows)
        assert all(term not in json.dumps(rows, ensure_ascii=False) for term in ("台词", "London", "喝水"))
        action = dict(action="flag_intent", id=rows[0]["turn_id"], flagged=True)
        assert admin.change(db, action)
        assert admin.snapshot(db, cfg)["traces"][0]["decision"]["flagged"] == 1
        assert not admin.change(db, {**action, "flagged": "yes"})
        assert admin.change(db, {**action, "flagged": False})
        assert admin.change(db, dict(action="switch", name="intent", paused=False))
        db.commit()
        if os.environ.get("QLUME_TEST_SNAPSHOT"):
            with closing(sqlite3.connect(os.environ["QLUME_TEST_SNAPSHOT"])) as dest:
                db.backup(dest)
    print("PASS guest voice, group controls, replay isolation, media pause, image and MCP restrictions")
    print("PASS routed intent, follow-ups, search, voice, reminders, image, fallback and review")
