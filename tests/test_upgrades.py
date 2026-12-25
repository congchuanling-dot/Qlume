"""阶段十四至十九离线回归，所有收发和账单只用临时数据。"""
import contextlib
import json
import sqlite3
import time

import test_pipeline as test


class ReviewComplete(Exception):
    pass


def event(mid, text, group=True, mention=True, user=31):
    parts = [{"type": "text", "data": {"text": text}}]
    if group and mention:
        parts.insert(0, {"type": "at", "data": {"qq": "99"}})
    return json.dumps(dict(post_type="message", message_type="group" if group else "private",
                           self_id=99, user_id=user, group_id=321, message_id=mid,
                           time=int(time.time()), sender=dict(nickname="tester", role="member"),
                           message=parts))


def ack(ws, action):
    ws.send(json.dumps(dict(status="ok", retcode=0, echo=action["echo"])))


def duplicate(ws, db):
    raw = event(813, "半个钟头后叫我喝水")
    replies = 0
    for n in range(2):
        ws.send(raw)
        try:
            action = json.loads(ws.recv(timeout=2))
        except TimeoutError:
            if n == 0:
                raise
            break
        ack(ws, action)
        replies += 1
        time.sleep(.25)
    history = db.execute("SELECT count(*) FROM group_messages WHERE message_id=813").fetchone()[0]
    jobs = db.execute("SELECT count(*) FROM reminders WHERE state='pending'").fetchone()[0]
    assert (history, replies, jobs) == (1, 1, 1)
    print(f"事件重放  群记录 {history}  回复 {replies}  待发提醒 {jobs}  预期各 1")


def contention(ws, db):
    for n, delay in enumerate((0, 1.6)):
        ws.send(event(830+n, "普通测试", group=False, user=32+n))
        first = json.loads(ws.recv(timeout=5))
        db.execute("BEGIN IMMEDIATE")
        try:
            ws.send(event(820+n, "普通测试", mention=False))
            ack(ws, first)
            ack(ws, json.loads(ws.recv(timeout=1.2)))
            count = 2
            time.sleep(delay)
        finally:
            db.rollback()
        time.sleep(.4)
        print(f"写锁 {delay} 秒  气泡 {count}  预期 2  回执超时 1 秒")
    assert db.execute("SELECT status FROM turn_traces").fetchall() == [("ok",), ("ok",)]
    print("投递状态", db.execute("SELECT status,send FROM turn_traces").fetchall())


requests = []
original = test.Model.do_POST
configure = test.feature_flow.configure


def history(self):
    if self.path != "/get_group_msg_history":
        return original(self)
    req = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
    requests.append(req)
    if len(requests) == 2:
        body = dict(status="failed", retcode=1)
    else:
        top = req.get("message_id", 100)
        messages = [dict(group_id=321, user_id=31, message_id=i, time=10000+i, raw_message="hello")
                    for i in range(top, max(0, top-req["count"]), -1)]
        body = dict(status="ok", data=dict(messages=messages))
    self.send_response(200)
    self.end_headers()
    self.wfile.write(json.dumps(body).encode())


def enable_history(cfg):
    configure(cfg)
    cfg["group_history_backfill_count"] = 100


def partial(ws, db):
    for n in range(2):
        ws.send(event(850+n, "测试群消息"))
        ack(ws, json.loads(ws.recv(timeout=5)))
        time.sleep(.6)
        rows = db.execute("SELECT count(*) FROM group_messages WHERE message_id<=100").fetchone()[0]
        print(f"第 {n+1} 次群提问  累计回填请求 {len(requests)}  历史 {rows}/100")
    assert rows == 100 and len(requests) >= 3


def run(case):
    def check(ws, model, cfg, root):
        with contextlib.closing(sqlite3.connect(root / "data/qlume.db")) as db:
            if case is upgrades:
                case(ws, db, model, cfg)
            else:
                case(ws, db)
        raise ReviewComplete()

    test.exercise = lambda *_: None
    test.feature_flow.exercise = check
    try:
        test.main()
    except ReviewComplete:
        pass


def enable_upgrades(cfg):
    configure(cfg)
    cfg.update(max_history=20, report_usage=True)
    cfg["intent_router"].update(enabled=True, fast_chat=True)
    cfg["features"]["fast"]["model"] = ""
    cfg["groups"]["321"] = {"chat_alias": "月月", "chat_topics": ["代码"], "chat_daily_limit": 1}


def chat(self):
    if self.path != "/v1/chat/completions":
        return original(self)
    body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
    self.server.calls.append(body)
    prompt = body["messages"][0]["content"]
    if body["model"] == "mock-planner" and not body.get("stream"):
        result = dict(intent="ask", search="none", reply="text", followup=False,
                      emotion="neutral", length="normal", confidence=.97, memory=True)
        if "吹吹风吧" in str(body["messages"]):
            result.update(intent="chat", memory=False, length="short", draft="走，去河边！")
        self.send_response(200)
        self.end_headers()
        self.wfile.write(json.dumps(dict(choices=[dict(message=dict(content=json.dumps(result)))] )).encode())
        return
    assert body.get("stream_options") == {"include_usage": True}, body
    if "天气资料" in prompt:
        reply = "RAIN" if "上海" in prompt else "DRY"
    elif "当天群记录" in prompt:
        reply = "今天讨论了新版本。"
    elif "群聊可选接话" in prompt:
        reply = "我来看看。"
    else:
        reply = "收到。"
    self.send_response(200)
    self.send_header("Content-Type", "text/event-stream")
    self.end_headers()
    for item in [dict(choices=[dict(delta=dict(content=reply), finish_reason="stop")]),
                 dict(choices=[], usage=dict(prompt_tokens=100, completion_tokens=10))]:
        self.wfile.write(("data: " + json.dumps(item) + "\n\n").encode())
        self.wfile.flush()
        time.sleep(.04)
    self.wfile.write(b"data: [DONE]\n\n")


def upgrades(ws, db, model, cfg):
    from feature_flow import admin
    seq = 2000

    def receive(expected):
        action = json.loads(ws.recv(timeout=8))
        text = action["params"]["message"][-1]["data"]["text"]
        assert expected in text, (expected, text)
        ack(ws, action)
        time.sleep(.12)
        return text

    def check(question, expected, group=False, user=31, mention=True):
        nonlocal seq
        seq += 1
        ws.send(event(seq, question, group=group, user=user, mention=mention))
        return receive(expected)

    def fire(mode, expected=None):
        with db:
            assert db.execute("UPDATE reminders SET due=? WHERE mode=? AND state='pending'",
                              (int(time.time()), mode)).rowcount == 1
        if expected:
            receive(expected)
        else:
            time.sleep(.9)

    check("你好！", "收到")
    assert len(model.calls) == 1 and model.calls[0]["model"] == "mock-planner"
    check("吹吹风吧", "走，去河边", user=40)
    assert len(model.calls) == 2 and "draft" in str(model.calls[-1])
    check("每天8点提醒我喝水", "已设置")
    fire("plain", "喝水")
    job, due = db.execute("SELECT id,due FROM reminders WHERE state='pending'").fetchone()
    assert due > time.time()
    check(f"取消任务 {job}", "没有可取消", user=32)
    check(f"取消任务 {job}", "已取消")
    check("明天8点如果上海下雨提醒我带伞", "已设置")
    fire("rain", "带伞")
    check("明天8点如果北京下雨提醒我带伞", "已设置")
    fire("rain")
    assert db.execute("SELECT state FROM reminders WHERE place='北京'").fetchone()[0] == "skipped"
    check("每天22点发群聊日报", "只有机器人主人", group=True, user=32)
    check("测试群消息", "收到", group=True)
    check("每天22点发群聊日报", "已设置", group=True)
    fire("digest", "今天讨论了新版本")
    check("开启主动关心", "好")
    check("明天要去面试，有点紧张", "收到")
    check("我的任务", "回访")
    check("关闭主动关心", "取消了")
    assert db.execute("SELECT state FROM reminders WHERE mode='care'").fetchone()[0] == "cancelled"
    check("以后叫我小林", "小林")
    check("以后回答简短点", "记住")
    check("记住一天 今天出差", "临时记忆")
    check("记得我吗", "收到")
    assert "今天出差" in str(model.calls[-1]) and "小林" in str(model.calls[-1])
    check("忘记临时记忆", "已清除")
    check("月月在吗", "我来看看", group=True, user=35, mention=False)
    assert "小林" not in str(model.calls[-1])
    db.row_factory = sqlite3.Row
    cfg["prices_per_million_cny"] = {"mock-planner": [1, 2]}
    snapshot = admin.snapshot(db, cfg)
    fast = next(r for r in snapshot["usage"] if r["model"] == "mock-planner")
    assert fast["input_tokens"] >= 100 and abs(fast["cost"] - fast["measured"] * .00012) < 1e-8, fast
    assert snapshot["traces"][0]["first_delivery"] >= 0
    with db:
        db.execute("INSERT INTO memory_facts(id,user_id,scope,content) VALUES(500,31,'private','爱潜水')")
        db.execute("UPDATE memory_revision SET version=version+1")
    row = dict(action="edit_fact", id=500, user_id=31, scope="private", original="爱潜水", content="喜欢手冲咖啡")
    with db:
        assert not admin.change(db, dict(row, user_id=32))
        assert admin.change(db, row)
        assert not admin.change(db, row)
    check("喜欢手冲咖啡", "收到")
    assert "用户确认" in str(model.calls[-1]), model.calls[-1]
    with db:
        assert admin.change(db, dict(row, action="delete_fact", original=row["content"]))
    check("喜欢手冲咖啡", "收到")
    assert "用户确认" not in str(model.calls[-1])
    print("PASS calendar, conditions, digest, care, participation, usage, online fact edits")


if __name__ == "__main__":
    run(duplicate)
    run(contention)
    test.Model.do_POST = history
    test.feature_flow.configure = enable_history
    run(partial)
    test.Model.do_POST = chat
    test.feature_flow.configure = enable_upgrades
    run(upgrades)

