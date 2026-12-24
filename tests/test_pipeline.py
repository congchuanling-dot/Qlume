"""本机端到端测试，使用临时配置和数据库。依赖见 scripts/requirements-voice.txt。"""
import json
import os
from pathlib import Path
from queue import Queue
import shutil
import sqlite3
import subprocess
import tempfile
import sys
from threading import Event, Thread
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from websockets.sync.server import serve

import feature_flow
import intent_flow
import eval_intent
import voice_flow


ROOT = Path(__file__).resolve().parents[1]


class Model(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        self.send_response(200)
        self.end_headers()
        if self.path == "/voice.mp3":
            self.wfile.write(b"ID3record")
            return
        if self.path == "/photo.png":
            self.wfile.write(b"fake photo")
            return
        if getattr(self.server, "routed", False):
            self.server.requests_seen.append(self.path)
        result = dict(title="weather forecast", url="https://example.org/forecast",
                      content="weather forecast fixture", engine="test")
        self.wfile.write(json.dumps(dict(results=[result])).encode())

    def do_POST(self):
        raw = self.rfile.read(int(self.headers["Content-Length"]))
        if feature_flow.mock_extension(self, raw):
            return
        body = json.loads(raw)
        if self.path == "/get_msg":
            mid = body["message_id"]
            self.server.quotes.append(mid)
            message = [{"type": "text", "data": {"text": f"引用内容{mid}"}}]
            self.send_response(200)
            self.end_headers()
            self.wfile.write(json.dumps(dict(status="ok", data=dict(message=message))).encode())
            return
        if self.path != "/v1/chat/completions":
            self.send_response(200)
            self.end_headers()
            self.wfile.write(b'{"status":"ok","data":{}}')
            return
        messages = body["messages"]
        self.server.calls.append(body)
        last = messages[-1]
        question = last["content"]
        if isinstance(question, list):
            question = question[0]["text"]
        question = question.split("【当前问题】\n")[-1]
        if getattr(self.server, "routed", False) and body["model"] == "mock-planner":
            intent_flow.classify(self, body)
            return
        if "任务规划器" in messages[0]["content"]:
            assert question == "帮我规划一下比较天气数据"
            plan = {"steps": [{"goal": "检索天气", "tool": "web_search", "query": "weather"},
                              {"goal": "比较结论", "tool": "mcp_call", "query": "禁止执行"}]}
            self.send_response(200)
            self.end_headers()
            response = {"choices": [{"message": {"content": json.dumps(plan)}}]}
            self.wfile.write(json.dumps(response).encode())
            return
        if body["model"] == "mock-planner":
            plan = {"need_search": True, "intent": "fact", "subject": "weather",
                    "queries": [{"q": "weather", "purpose": "main", "lang": "en"}]}
            self.send_response(200)
            self.end_headers()
            response = {"choices": [{"message": {"content": json.dumps(plan)}}]}
            self.wfile.write(json.dumps(response).encode())
            return
        if "摘要助手" in messages[0]["content"] or "长期记忆管理助手" in messages[0]["content"]:
            content = "摘要"
            if "长期记忆" in messages[0]["content"]:
                content = json.dumps({"add": [{"content": "测试记忆"}], "delete": [], "update": []})
            self.send_response(200)
            self.end_headers()
            self.wfile.write(json.dumps({"choices": [{"message": {"content": content}}]}).encode())
            return
        if body["model"] == "mock-fast" and "路由回退" in question:
            self.send_error(503)
            return
        if not body.get("stream"):
            self.send_response(503)
            self.end_headers()
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()

        def delta(**data):
            obj = {"choices": [{"delta": data}]}
            self.wfile.write(("data:" + json.dumps(obj) + "\r\n\r\n").encode())
            self.wfile.flush()

        if getattr(self.server, "routed", False):
            intent_flow.respond(body, delta, question)
        elif feature_flow.model_reply(body, delta, question):
            pass
        elif last["role"] == "tool":
            delta(content="已查到")
        elif "查天气" in question:
            delta(tool_calls=[{"index": 0, "id": "web", "function": {
                "name": "web_search", "arguments": '{"query":"weather"}'}}])
        elif "昨天谁说过" in question:
            delta(content="这句超过二十个字的工具调用前言不能直接发布给用户。")
            delta(tool_calls=[{"index": 0, "id": "lookup", "function": {
                "name": "search_group_history", "arguments": '{"query":'}}])
            delta(tool_calls=[{"index": 0, "function": {"arguments": '"昨天"}'}}])
        elif "长句测试" in question:
            delta(content="这句话需要超过二十个字才能触发自动提前发送的逻辑。")
            delta(content="这里是最后一句。")
        elif "中断" in question:
            delta(content="残缺答案")
            return
        elif "慢请求" in question:
            self.server.slow.set()
            self.server.release.wait(5)
            delta(content="已撤回的回答")
        else:
            delta(content="第一条[[spl")
            delta(content="it]]第二条")
        self.wfile.write(b"data: [DONE]\r\n\r\n")


def exercise(ws, model):
    def ask(mid, text, user=11, group=False):
        parts = [{"type": "text", "data": {"text": text}}]
        if mid == 11:
            url = f"http://127.0.0.1:{model.server_port}/photo.png"
            parts.append({"type": "image", "data": {"url": url}})
        if mid == 8:
            parts.extend({"type": "reply", "data": {"id": str(i)}} for i in (44, 45))
        if group:
            parts.insert(0, {"type": "at", "data": {"qq": "99"}})
        event = dict(post_type="message", message_type="group" if group else "private",
                     self_id=99, user_id=user, group_id=123, message_id=mid,
                     time=int(time.time()), sender=dict(nickname="tester", role="member"),
                     message=parts)
        payload = json.dumps(event)
        ws.send([payload[:20], payload[20:]])

    def receive(expected, ok=True, mention=None):
        action = json.loads(ws.recv(timeout=7))
        text = "".join(part["data"]["text"] for part in action["params"]["message"]
                       if part["type"] == "text")
        assert text == expected, (text, expected)
        parts = action["params"]["message"]
        at = [p["data"]["qq"] for p in parts if p["type"] == "at"]
        if mention is not None:
            assert at == [str(mention)] and parts[0]["type"] == "at", parts
            assert not any(p["type"] == "reply" for p in parts)
        elif expected == "第二条" or action["action"] == "send_private_msg":
            assert not at and not any(p["type"] == "reply" for p in parts), parts
        if ok:
            ws.send(json.dumps(dict(status="ok", retcode=0, echo=action["echo"])))

    ask(1, "你好")
    receive("第一条")
    receive("第二条")
    ask(2, "昨天谁说过", group=True)
    receive("已查到", mention=11)
    assert model.calls[-1]["messages"][-1]["role"] == "tool"
    assert model.calls[-2]["messages"][-1]["content"].count("昨天谁说过") == 1
    assert "search_group_history" in [t["function"]["name"] for t in model.calls[-2]["tools"]]
    ask(3, "超时测试", user=12)
    receive("第一条")
    receive("第二条", ok=False)
    time.sleep(1.3)
    ask(4, "中断", user=13)
    receive("刚才没连上，等会儿再试试吧。")
    ask(5, "慢请求", user=14, group=True)
    assert model.slow.wait(4)
    ws.send(json.dumps(dict(post_type="notice", notice_type="group_recall",
                            group_id=123, user_id=14, message_id=5)))
    ask(6, "并发", user=15, group=True)
    receive("第一条", mention=15)
    receive("第二条")
    model.release.set()
    time.sleep(0.3)
    ask(7, "确认", user=16)
    receive("第一条")
    receive("第二条")
    ask(8, "引用测试", user=17)
    receive("第一条")
    receive("第二条")
    assert model.quotes == [44, 45]
    question = model.calls[-1]["messages"][-1]["content"]
    assert "引用内容44" in question and "引用内容45" in question
    assert not any(call["model"] == "mock-planner" for call in model.calls)
    ask(10, "查天气", user=18, group=True)
    receive("已查到", mention=18)
    planner = [call for call in model.calls if call["model"] == "mock-planner"]
    assert len(planner) == 1 and planner[0]["messages"][-1]["content"] == "weather"
    assert "fixture" in model.calls[-1]["messages"][-1]["content"]
    ask(11, "看一下", user=19)
    receive("第一条")
    receive("第二条")
    ask(12, "这张图还有什么", user=19)
    receive("第一条")
    receive("第二条")
    requests = [call for call in model.calls if call.get("stream")]
    for request in requests[-2:]:
        assert request["messages"][-1]["content"][-1]["type"] == "image_url"
    ask(13, "长句测试", user=20)
    receive("这句话需要超过二十个字才能触发自动提前发送的逻辑。")
    receive("这里是最后一句。")
    ask(9, "第二轮", user=15, group=True)
    receive("第一条")
    receive("第二条")
    for _ in range(50):
        if sum("长期记忆管理助手" in call["messages"][0]["content"] for call in model.calls) >= 2:
            break
        time.sleep(0.05)


def main():
    voice_flow.test_protocol()
    eval_intent.cases()
    connections = Queue()

    def accept(ws):
        connections.put(ws)
        while ws.close_code is None:
            time.sleep(0.05)

    with tempfile.TemporaryDirectory(prefix="qlume test ") as path, \
            ThreadingHTTPServer(("127.0.0.1", 0), Model) as model, \
            serve(voice_flow.asr, "127.0.0.1", 0, compression=None) as asr, \
            serve(accept, "127.0.0.1", 0, compression=None) as gateway:
        root = Path(path)
        (root / "config").mkdir()
        (root / "build").mkdir()
        for name in ("start.cmd", "start.ps1", "build/qlume.exe", "config/persona.md", "config/intent_prompt.md"):
            source = os.getenv("QLUME_TEST_EXE") if name == "build/qlume.exe" else None
            shutil.copy(source or ROOT / name, root / name)
        cfg = json.loads((ROOT / "config/config.example.json").read_text(encoding="utf8"))
        cfg["onebot"].update(ws_url=f"ws://127.0.0.1:{gateway.socket.getsockname()[1]}/",
                             http_url=f"http://127.0.0.1:{model.server_port}", access_token="offline")
        cfg["ai"].update(api_base=f"http://127.0.0.1:{model.server_port}/v1",
                         api_key_env="QLUME_TEST_MODEL", max_retries=0, timeout_ms=3000)
        cfg["web_search"].update(enabled=True, provider="searxng", enable_hot_lists=False,
                                 deep_fetch_pages=0, api_base=f"http://127.0.0.1:{model.server_port}")
        cfg["query_planner"].update(enabled=True, api_base=cfg["ai"]["api_base"],
                                    api_key_env="QLUME_TEST_MODEL", model="mock-planner")
        cfg.update(max_history=2, debounce_ms=40, incomplete_wait_ms=40, group_history_backfill_count=0,
                   bubble_interval_ms=0, send_timeout_ms=1000)
        feature_flow.configure(cfg)
        (root / "config/config.json").write_text(json.dumps(cfg), encoding="utf8")
        model.calls = []
        model.quotes = []
        model.extensions = []
        (root / "scripts").mkdir()
        shutil.copy(ROOT / "scripts/memory.py", root / "scripts")
        model.slow = Event()
        model.release = Event()
        shutil.copy(ROOT / "scripts/volc_voice.py", root / "scripts")
        env = voice_flow.environment(asr.socket.getsockname()[1], model.server_port)
        for server in (gateway, model, asr):
            Thread(target=server.serve_forever, daemon=True).start()

        def launch(action):
            # Windows 隐藏启动的进程可能继承测试管道；只在停止时收集输出。
            result = subprocess.run(["cmd.exe", "/d", "/c", "start.cmd", action], cwd=root,
                                    stdout=subprocess.PIPE if action == "stop" else None,
                                    env=env,
                                    check=True, timeout=20, creationflags=subprocess.CREATE_NO_WINDOW)
            if action == "stop":
                assert b"pending work may have been interrupted" not in result.stdout, result.stdout

        try:
            launch("start")
            first = connections.get(timeout=5)
            exercise(first, model)
            feature_flow.exercise(first, model, cfg, root)
            config_path = root / "config/config.json"
            original = config_path.read_bytes()
            config_path.write_text("{bad", encoding="ascii")
            try:
                launch("restart")
                raise AssertionError("invalid configuration accepted")
            except subprocess.CalledProcessError:
                assert first.close_code is None
            finally:
                config_path.write_bytes(original)
            media = cfg["features"]["media"]
            cfg["features"]["media"] = {}
            config_path.write_text(json.dumps(cfg), encoding="utf8")
            # 老配置单独启用访客语音，覆盖豆包和前置意图分流两条链路。
            (root / "config/media.local.json").write_text(
                json.dumps({"allow_guest_voice": True}), encoding="utf8")
            launch("restart")
            assert first.close_code is not None
            voice_flow.after_restart(connections.get(timeout=5), model)
            cfg["features"]["media"] = media
            cfg["features"]["group_denied"]["889"] = ["reply_with_voice"]
            cfg["intent_router"].update(enabled=True, timeout_ms=1000, disable_thinking=True)
            cfg["max_history"] = 8
            config_path.write_text(json.dumps(cfg), encoding="utf8")
            model.routed = True
            model.requests_seen = []
            model.classified = []
            launch("restart")
            intent_flow.exercise(connections.get(timeout=5), model, cfg, root)
        finally:
            model.release.set()
            launch("stop")
            model.shutdown()
            gateway.shutdown()
            asr.shutdown()
            print((root / "build/qlume.stderr.log").read_text(encoding="utf8"))
        db = sqlite3.connect(root / "data/qlume.db")
        try:
            records = dict(db.execute(
                "SELECT scope_key,content FROM memory_turns WHERE role='assistant'"))
            assert records["private:11"] == "第一条\n第二条", records
            assert records["private:12"] == "第一条", records
            assert "private:13" not in records and "group:123:14" not in records
            assert records["group:123:11"] == "已查到"
            assert records["group:123:15"] == "第一条\n第二条"
        finally:
            db.close()
        command = [sys.executable, "-X", "utf8", "scripts/memory.py", "15", "--group", "123"]

        def memory(*args):
            return subprocess.check_output(command + list(args), cwd=root, encoding="utf8")

        assert "测试记忆" in memory()
        fact_id = memory().split()[0]
        memory("--edit", fact_id, "--text", "更新内容")
        assert "更新内容" in memory()
        memory("--delete", fact_id)
        assert not memory()
        print("PASS Qlume offline pipeline")


if __name__ == "__main__":
    main()
