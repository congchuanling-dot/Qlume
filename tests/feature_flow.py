"""由 test_pipeline.py 调用。所有模型、MCP、OneBot 与后台均走临时本机端口。"""
import base64
from http.client import HTTPConnection
import json
from pathlib import Path
import re
import sys
from threading import Thread
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import admin
import knowledge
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
    if path not in {"/v1/audio/transcriptions", "/v1/audio/speech", "/v1/images/generations",
                    "/v1/mcp", "/get_record", "/v1/embeddings"}:
        return False
    data, session = {}, None
    if path == "/get_record":
        assert json.loads(raw)["out_format"] == "mp3"
        data = dict(data=dict(url=f"http://127.0.0.1:{handler.server.server_port}/voice.mp3"),
                    status="ok", retcode=0)
    else:
        assert handler.headers["Authorization"] == "Bearer fake"
        handler.server.extensions.append(path)
        if path.endswith("embeddings"):
            req = json.loads(raw)
            assert req["model"] == "mock-embedding"
            if "检查隔离" in req["input"]:
                assert "新的偏好" not in req["input"]
            values = [dict(index=i, embedding=[1.0, 2.0]) for i in range(len(req["input"]))]
            data = {"data": values[::-1]}
            if "向量回退" in req["input"]:
                data = {"data": [dict(index=999, embedding=[1])]}
        elif path.endswith("transcriptions"):
            assert b"ID3record" in raw and b"mock-asr" in raw
            assert handler.headers["Content-Type"].startswith("multipart/form-data")
            data = {"text": "识别测试语音"}
        elif path.endswith("speech"):
            body = json.loads(raw)
            assert body["model"] == "mock-tts"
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
    if any("候选子目标" in str(m["content"]) for m in messages):
        assert last["role"] == "tool" and last["tool_call_id"] == "plan_1"
        assert "来源检查" in question
        delta(content="规划检索完成")
    elif "向量回退" in question:
        assert "偏好简洁" in messages[0]["content"]
        assert "新的偏好" in last["content"]
        delta(content="本地向量回退")
    elif "群聊总结助手" in messages[0]["content"]:
        assert not names and "测试群消息" in question and "知识库暗号" not in question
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
        delta(content="语音已收到")
    elif "语音测试" in question:
        delta(content="这是语音测试")
    elif "模拟失败" in question:
        delta(content="模拟失败回退")
    elif "知识库暗号是什么" in question:
        assert "橘子汽水" in last["content"] and "个人知识" in last["content"]
        delta(content="橘子汽水")
    elif "测试群消息" in question:
        assert "橘子汽水" not in last["content"]
        delta(content="收到")
    elif "那第二个呢" in question:
        assert "追问" in messages[0]["content"]
        delta(content="第二个")
    elif "检查主题" in question:
        assert "偏好简洁" in messages[0]["content"]
        assert "新的偏好" in last["content"] and "旧的偏好" not in last["content"]
        delta(content="主题正确")
    elif "检查隔离" in question:
        assert "新的偏好" not in str(messages) and "橘子汽水" not in str(messages)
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
    check("/记住 旧的偏好", "已记住")
    fact = re.search(r"#(\d+)", check("/记忆", "旧的偏好")).group(1)
    check(f"/纠正 {fact} 新的偏好", "已记住")
    check(f"/忘记 {fact}", "没有对应", user=32)
    # 连续命令要独立排队，不能在同一防抖窗口把第二条合并进名称。
    ask("/主题 旅行")
    ask("/主题")
    receive("已切换")
    receive("当前主题「旅行」")
    check("检查隔离", "已隔离")
    check("/主题 默认", "已切换")
    check("/风格 简洁", "简洁")
    check("检查主题", "主题正确")
    assert "/v1/embeddings" in model.extensions
    check("向量回退", "本地向量回退")
    check("/规划 比较天气数据", "规划检索完成")
    doc = root / "档案.md"
    doc.write_text("火星项目纪要\n\n" + "这是供测试的内容。" * 40, encoding="utf8")
    with closing(sqlite3.connect(root / "data/qlume.db")) as db:
        assert knowledge.ingest(db, 32, doc) == 2
        assert knowledge.ingest(db, 32, doc) == 0
    match = check("/知识 火星", "档案", user=32)
    note_id = re.search(r"#\d+", match).group()
    check("/知识 " + note_id, "火星项目纪要", user=32)
    check("/知识 " + note_id, "没有匹配")
    check("/知识 火星", "没有匹配")
    check("/收藏 知识库暗号是橘子汽水", "已存入")
    check("/知识 暗号", "橘子汽水")
    check("/知识 暗号", "没有匹配", user=32)
    check("/知识 暗号", "只在私聊", group=True)
    check("知识库暗号是什么", "橘子汽水")
    check("测试群消息", "收到", group=True)
    time.sleep(0.1)
    check("那第二个呢？", "第二个", group=True, at=False)
    check("/总结 10", "测试群聊总结", group=True)
    check("请核实 weather", "证据不足")
    check("/mcp 天气", "仅在启用", user=32)
    check("/mcp 天气", "仅在启用", group=True)
    check("/mcp 天气", "MCP 查询成功")
    check("", "语音已收到", record=True)
    ask("/语音 语音测试")
    receive("base64://", "record")
    check("/语音 模拟失败", "模拟失败回退")
    check("/画图 一棵松树", "没有媒体服务权限", user=32)
    ask("/画图 一棵松树")
    receive("base64://iVBOR", "image")
    assert model.extensions.count("/v1/images/generations") == 1
    assert model.extensions.count("/v1/mcp") == 6
    model.slow.clear()
    model.release.clear()
    ask("慢请求")
    assert model.slow.wait(3)
    ask("/停止")
    time.sleep(0.12)
    model.release.set()
    check("/任务", "没有待办")
    model.slow.clear()
    model.release.clear()
    ask("慢请求")
    assert model.slow.wait(3)
    ask("/重来 检查主题")
    time.sleep(0.12)
    model.release.set()
    receive("主题正确")
    check("1秒后提醒我喝水", "已安排")
    receive("提醒：喝水")
    task = re.search(r"#(\d+)", check("/提醒 1h 出发", "已安排")).group(1)
    check("/取消 " + task, "未找到", user=32)
    check("/取消 " + task, "已取消")
    check("/提醒 1h 重启后检查", "已安排")
    check("/主题 旅行", "已切换")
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
            assert state["pending"] == 1 and state["notes"]
            assert not any(x in json.dumps(state["traces"]) for x in ("mock-asr", "Bearer", "fake"))
            assert any(t["status"] == "cancelled" for t in state["traces"])
            assert any(t["route"] == "fast->main" for t in state["traces"])
            called = {tool for t in state["traces"] for tool, _ in t["tools"]}
            assert {"plan", "web_search", "embedding", "embedding_fallback", "mcp_call", "asr", "tts"} <= called
            api(dict(action="switch", name="owner_qq", paused=True), status=409)
            api(dict(action="switch", name="media", paused=True))
            check("/画图 一棵松树", "已暂停")
            assert model.extensions.count("/v1/images/generations") == 1
            api(dict(action="switch", name="media", paused=False))
            check("/提醒 2h 临时任务", "已安排")
            item = next(t for t in api()["tasks"] if t["content"] == "临时任务")
            api(dict(action="cancel", id=item["id"]))
            assert api()["pending"] == 1
        finally:
            server.shutdown()
            thread.join()
    print("PASS routes, topics, memory, reminders, knowledge, digest, interruption, MCP, media, admin")


def after_restart(ws):
    for msg_id, text, expected in [(500, "/任务", "重启后检查"), (501, "/主题", "当前主题「旅行」")]:
        ws.send(json.dumps(dict(post_type="message", message_type="private", self_id=99,
                                user_id=31, message_id=msg_id, time=int(time.time()),
                                message=[dict(type="text", data=dict(text=text))])))
        action = json.loads(ws.recv(timeout=5))
        assert expected in action["params"]["message"][0]["data"]["text"]
        ws.send(json.dumps(dict(status="ok", retcode=0, echo=action["echo"])))
