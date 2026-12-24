"""由 test_pipeline.py 调用。所有模型、MCP、OneBot 与后台均走临时本机端口。"""
import base64
from http.client import HTTPConnection
import json
from pathlib import Path
import reminder_flow
import sys
from threading import Thread
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import admin
import voice_flow
import sqlite3
from contextlib import closing


def configure(cfg):
    cfg["owner_qq"] = [31]
    features = cfg["features"]
    features["embedding"]["model"] = "mock-embedding"
    features["fast"]["model"] = "mock-fast"
    features["vision"]["model"] = "mock-vision"
    features["media"].update(api_base=cfg["ai"]["api_base"], api_key_env="QLUME_TEST_MODEL",
                              asr_model="mock-asr", tts_model="mock-tts", image_model="mock-image")
    features["mcp"].update(url=cfg["ai"]["api_base"] + "/mcp", tools=["weather"],
                           api_key_env="QLUME_TEST_MODEL")


def mock_extension(handler, raw):
    path = handler.path
    if path == "/mock-tts":
        voice_flow.tts(handler, raw)
        return True
    if path not in {"/v1/audio/transcriptions", "/v1/audio/speech", "/v1/images/generations",
                    "/v1/mcp", "/get_record", "/v1/embeddings"}:
        return False
    data, session = {}, None
    if path == "/get_record":
        request = json.loads(raw)
        assert request["out_format"] == "wav"
        rate = 24000 if request["file"] == "voice" else 16000
        data = dict(data=dict(url=f"http://127.0.0.1:{handler.server.server_port}/old.silk",
                              base64=base64.b64encode(voice_flow.audio(rate)).decode()),
                    status="ok", retcode=0)
    else:
        assert handler.headers["Authorization"] == "Bearer fake"
        handler.server.extensions.append(path)
        if path.endswith("embeddings"):
            req = json.loads(raw)
            assert req["model"] == "mock-embedding"
            if "检查隔离" in req["input"]:
                assert "测试记忆" not in req["input"]
            values = [dict(index=i, embedding=[1.0, 2.0]) for i in range(len(req["input"]))]
            data = {"data": values[::-1]}
            if "向量回退" in req["input"]:
                data = {"data": [dict(index=999, embedding=[1])]}
        elif path.endswith("transcriptions"):
            assert voice_flow.audio() in raw and b"mock-asr" in raw
            assert handler.headers["Content-Type"].startswith("multipart/form-data")
            data = {"text": "识别测试语音"}
        elif path.endswith("speech"):
            body = json.loads(raw)
            assert body["model"] == "mock-tts"
            if getattr(handler.server, "routed", False):
                handler.server.spoken.append(body["input"])
            assert body["input"] in {"早上好", "这是语音测试", "模拟失败回退", "晚安", "聊了周末的安排。"}
            if "模拟失败" in body["input"]:
                handler.send_error(503)
                return True
            data = b"ID3voice"
        elif path.endswith("generations"):
            assert json.loads(raw)["prompt"] == "一棵松树"
            data = {"data": [{"b64_json": base64.b64encode(b"\x89PNG\r\n\x1a\n\x00\x00\x00").decode()}]}
        else:
            body = json.loads(raw)
            method = body["method"]
            assert body["jsonrpc"] == "2.0"
            if method == "initialize":
                session = "test-session"
                result = {"protocolVersion": "2025-06-18", "capabilities": {"tools": {}},
                          "serverInfo": {"name": "local", "version": "1"}}
            else:
                assert handler.headers["Mcp-Session-Id"] == "test-session"
                assert handler.headers["MCP-Protocol-Version"] == "2025-06-18"
                if method == "notifications/initialized":
                    assert "id" not in body
                    handler.send_response(202)
                    handler.end_headers()
                    return True
                if method == "tools/list":
                    result = {"tools": [{"name": n, "inputSchema": {"type": "object"}}
                                        for n in ("weather", "hidden")]}
                else:
                    assert method == "tools/call"
                    assert body["params"] == {"name": "weather", "arguments": {"city": "北京"}}
                    result = {"content": [{"type": "text", "text": "晴，24 度"}]}
            data = {"jsonrpc": "2.0", "result": result, "id": body["id"]}
    handler.send_response(200)
    if session:
        handler.send_header("Mcp-Session-Id", session)
    handler.end_headers()
    handler.wfile.write(data if isinstance(data, bytes) else json.dumps(data).encode())
    return True


def model_reply(body, delta, question):
    messages = body["messages"]
    last = messages[-1]
    names = [tool["function"]["name"] for tool in body.get("tools", [])]
    if reminder_flow.model_reply(messages, names, delta, question):
        return True

    def speak(text):
        assert "reply_with_voice" in names
        args = json.dumps({"source": question.strip(), "text": text}, ensure_ascii=False)
        # 模拟模型将语音工具参数拆到多块，同时输出多余文字。不能提前发文字。
        delta(content="不应显示这一句。[[split]]")
        delta(tool_calls=[dict(index=0, id="voice-choice",
                               function=dict(name="reply_with_voice", arguments=args[:12]))])
        delta(tool_calls=[dict(index=0, function=dict(arguments=args[12:]))])

    if any("候选子目标" in str(m["content"]) for m in messages):
        assert last["role"] == "tool" and last["tool_call_id"] == "plan_1"
        assert "来源检查" in question
        delta(content="规划检索完成")
    elif "向量回退" in question:
        assert "偏好简洁" not in messages[0]["content"]
        delta(content="本地向量回退")
    elif "群聊总结助手" in messages[0]["content"]:
        assert names == ["reply_with_voice"]
        history = last["content"].split("【当前问题】")[0]
        assert "测试群消息" in history and "测试记忆" not in history
        assert "总结一下群聊消息" not in history
        if "用语音" in question:
            speak("聊了周末的安排。")
        else:
            delta(content="测试群聊总结")
    elif "mcp_list" in names:
        if last["role"] != "tool":
            delta(tool_calls=[dict(index=0, id="list", function=dict(name="mcp_list", arguments="{}"))])
        elif last["tool_call_id"] == "list":
            assert "weather" in question and "hidden" not in question, question
            args = json.dumps({"name": "weather", "arguments": {"city": "北京"}})
            delta(tool_calls=[dict(index=0, id="call", function=dict(name="mcp_call", arguments=args))])
        else:
            assert "晴，24 度" in question
            delta(content="MCP 查询成功")
    elif "请核实" in question:
        assert "web_search" not in names and "来源检查" in last["content"], last["content"]
        delta(content="证据不足")
    elif "识别测试语音" in question:
        assert "reply_with_voice" in names
        delta(content="语音已收到")
    elif question.strip() == "你用语音给我发个早上好":
        if "reply_with_voice" in names:
            speak("早上好")
        else:
            delta(content="早上好")
    elif question.strip() in {"早上好", "你能发语音吗", "不要发语音，打字说早上好",
                              "把「用语音说早上好」翻译一下"}:
        delta(content="正常文字")
    elif question.strip() in {"朗读一下晚安", "想听你亲口跟我道个晚安"}:
        speak("晚安")
    elif question.strip() == "用语音念一段长文":
        speak("好" * 501)
    elif "语音测试" in question:
        speak("这是语音测试")
    elif "模拟失败" in question:
        speak("模拟失败回退")
    elif "测试群消息" in question:
        delta(content="@tester，收到")
    elif "检查默认" in question:
        assert "偏好简洁" not in messages[0]["content"]
        delta(content="默认对话")
    elif "那第二个呢" in question:
        assert "追问" in messages[0]["content"]
        delta(content="第二个")
    elif "检查隔离" in question:
        assert "测试记忆" not in str(messages)
        delta(content="已隔离")
    elif "路由回退" in question:
        delta(content="主模型兜底")
    else:
        return False
    return True


def exercise(ws, model, cfg, root):
    sequence = 100
    def ask(text, *, group=False, at=True, user=31, record=False):
        nonlocal sequence
        sequence += 1
        parts = [{"type": "text", "data": {"text": text}}]
        if record:
            parts.append({"type": "record", "data": {"file": "voice.silk"}})
        if group and at:
            parts.insert(0, {"type": "at", "data": {"qq": "99"}})
        ws.send(json.dumps(dict(post_type="message", message_type="group" if group else "private",
                                self_id=99, user_id=user, group_id=321, message_id=sequence,
                                time=int(time.time()), sender=dict(nickname="tester", role="member"),
                                message=parts)))

    def receive(expected, kind="text"):
        action = json.loads(ws.recv(timeout=8))
        parts = action["params"]["message"]
        mentions = [p["data"]["qq"] for p in parts if p["type"] == "at"]
        if action["action"] == "send_group_msg" and kind == "text":
            assert mentions == ["31"] and parts[0]["type"] == "at", parts
            assert not any(p["type"] == "reply" for p in parts)
        else:
            assert not mentions
        if kind == "record":
            assert [p["type"] for p in parts] == ["record"]
        part = next(p["data"] for p in parts if p["type"] == kind)
        value = part["text"] if kind == "text" else part["file"]
        assert expected in value, (expected, value[:160])
        ws.send(json.dumps(dict(status="ok", retcode=0, echo=action["echo"])))
        return value

    def check(text, expected, **kwargs):
        ask(text, **kwargs)
        return receive(expected)

    check("你好路由回退", "主模型兜底")
    assert any(c["model"] == "mock-fast" for c in model.calls)
    assert any(c["model"] == "mock-vision" for c in model.calls)
    # 历史自动淘汰后，后台产生长期记忆。无需聊天命令手工录入。
    check("检查默认", "默认对话")
    check("检查默认", "默认对话")
    with closing(sqlite3.connect(root / "data/qlume.db")) as db:
        tables = {row[0] for row in db.execute("SELECT name FROM sqlite_master WHERE type='table'")}
        assert not {"personal_notes", "conversation_styles", "conversation_topics"} & tables
        for _ in range(80):
            if db.execute("SELECT count(*) FROM memory_facts WHERE user_id=31").fetchone()[0]:
                break
            time.sleep(0.05)
        else:
            raise AssertionError("自动记忆未落库")
    check("检查隔离", "已隔离", user=32)
    check("向量回退", "本地向量回退")
    assert "/v1/embeddings" in model.extensions
    check("帮我规划一下比较天气数据", "规划检索完成")
    assert check("测试群消息", "收到", group=True) == "收到"
    time.sleep(0.1)
    check("那第二个呢？", "第二个", group=True, at=False)
    check("总结一下群聊消息", "测试群聊总结", group=True)
    check("请帮我概括最近 10 条群消息", "测试群聊总结", group=True)
    check("总结最近201条群消息", "1 到 200", group=True)
    check("请核实 weather", "证据不足")
    check("用 MCP 天气", "这边用不了 MCP", user=32)
    check("用 MCP 天气", "这边用不了 MCP", group=True)
    check("用 MCP 天气", "MCP 查询成功")
    check("", "语音已收到", record=True)
    check("你用语音给我发个早上好", "早上好", user=32)
    assert model.extensions.count("/v1/audio/speech") == 0
    ask("你用语音给我发个早上好", group=True)
    receive("base64://", "record")
    for text in ["早上好", "你能发语音吗", "不要发语音，打字说早上好", "把「用语音说早上好」翻译一下"]:
        check(text, "正常文字")
    assert model.extensions.count("/v1/audio/speech") == 1
    ask("用语音念一段长文")
    long_reply = ""
    for _ in range(cfg["max_bubbles"]):
        long_reply += receive("好")
        if len(long_reply) >= 501:
            break
    assert long_reply == "好" * 501
    assert model.extensions.count("/v1/audio/speech") == 1
    ask("想听你亲口跟我道个晚安")
    receive("base64://", "record")
    ask("总结一下群聊消息，用语音讲给我听", group=True)
    receive("base64://", "record")
    check("", "我这边还听不了语音", user=32, record=True)
    ask("用语音回答我，语音测试")
    receive("base64://", "record")
    check("用语音回答我，模拟失败", "模拟失败回退")
    check("帮我画一张一棵松树", "这边暂时用不了", user=32)
    ask("帮我画一张一棵松树")
    receive("base64://iVBOR", "image")
    assert model.extensions.count("/v1/images/generations") == 1
    assert model.extensions.count("/v1/mcp") == 6
    model.slow.clear()
    model.release.clear()
    ask("慢请求")
    assert model.slow.wait(3)
    ask("别回了")
    time.sleep(0.12)
    model.release.set()
    check("我的提醒", "还没要叫你的事")
    model.slow.clear()
    model.release.clear()
    ask("慢请求")
    assert model.slow.wait(3)
    ask("重来，检查默认")
    time.sleep(0.12)
    model.release.set()
    receive("默认对话")
    reminder_flow.exercise(check, receive, root / "data/qlume.db")
    with admin.make_server(cfg, root / "data/qlume.db") as server:
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        def api(body=None, auth=True, status=200, **extra):
            conn = HTTPConnection("127.0.0.1", server.server_port, timeout=4)
            headers = {"Content-Type": "application/json", **extra}
            if auth:
                headers["Authorization"] = "Bearer " + server.token
            try:
                conn.request("POST" if body else "GET", "/api/change" if body else "/api/state",
                             json.dumps(body) if body else None, headers)
                resp = conn.getresponse()
                assert resp.status == status, resp.status
                return json.loads(resp.read())
            finally:
                conn.close()
        try:
            api(auth=False, status=401)
            api(Origin="http://example.org", status=403)
            api(Host="example.org", status=403)
            state = api()
            assert state["pending"] == 1 and "notes" not in state and "topics" not in state
            assert not any(x in json.dumps(state["traces"]) for x in ("mock-asr", "Bearer", "fake"))
            assert any(t["status"] == "cancelled" for t in state["traces"])
            assert any(t["route"] == "fast->main" for t in state["traces"])
            called = {tool for t in state["traces"] for tool, _ in t["tools"]}
            assert {"plan", "web_search", "embedding", "embedding_fallback", "mcp_call", "asr", "tts"} <= called
            api(dict(action="switch", name="knowledge", paused=False), status=409)
            api(dict(action="switch", name="owner_qq", paused=True), status=409)
            api(dict(action="switch", name="media", paused=True))
            check("帮我画一张一棵松树", "这边暂时用不了")
            before = model.extensions.count("/v1/audio/speech")
            check("你用语音给我发个早上好", "早上好")
            assert before == model.extensions.count("/v1/audio/speech")
            assert model.extensions.count("/v1/images/generations") == 1
            api(dict(action="switch", name="media", paused=False))
            assert "manage_reminder" in called
            api(dict(action="switch", name="reminders", paused=True))
            check("半个钟头后叫我喝水", "关着，没设上")
            assert api()["pending"] == 1
            api(dict(action="switch", name="reminders", paused=False))
            check("俩小时以后喊我做临时任务", "俩小时后叫你")
            item = next(t for t in api()["tasks"] if t["content"] == "临时任务")
            api(dict(action="cancel", id=item["id"]))
            assert api()["pending"] == 1
        finally:
            server.shutdown()
            thread.join()
    print("PASS routes, automatic memory, reminders, group mentions, digest, interruption, MCP, media, admin")
