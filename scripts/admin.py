"""Qlume 本机管理台。Python 标准库，无需安装框架或前端构建工具。"""
import argparse
from contextlib import closing
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import secrets
import sqlite3
import time
import webbrowser

ROOT = Path(__file__).resolve().parents[1]
WEB = ROOT / "web"
SWITCHES = {"intent", "embedding", "guest_tools", "tools", "fast", "mcp", "media", "reminders"}
ASSETS = {"/": ("index.html", "text/html"), "/app.js": ("app.js", "text/javascript"),
          "/app.css": ("app.css", "text/css"), "/mark.svg": ("mark.svg", "image/svg+xml")}


def snapshot(db, config):
    def rows(query):
        return [dict(r) for r in db.execute(query)]

    health = db.execute("SELECT updated,online FROM runtime_health WHERE id=1").fetchone()
    traces = rows("SELECT * FROM turn_traces ORDER BY id DESC LIMIT 200")
    decisions = {}
    if db.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name='intent_traces'").fetchone():
        decisions = {r["turn_id"]: r for r in rows(
            "SELECT * FROM intent_traces WHERE turn_id IN "
            "(SELECT id FROM turn_traces ORDER BY id DESC LIMIT 200)")}
    if decisions and db.execute("SELECT 1 FROM sqlite_master WHERE name='routing_detail'").fetchone():
        for extra in rows("SELECT * FROM routing_detail WHERE turn_id IN "
                          "(SELECT id FROM turn_traces ORDER BY id DESC LIMIT 200)"):
            if extra["turn_id"] in decisions:
                decisions[extra["turn_id"]].update(extra)
    for trace in traces:
        trace["tools"] = json.loads(trace["tools"])
        trace["decision"] = decisions.get(trace["id"])
    f = config.get("features", {})
    media = f.get("media", {})
    models = {"main": config["ai"]["model"], "embedding": f.get("embedding", {}).get("model"), "fast": f.get("fast", {}).get("model"),
              "vision": f.get("vision", {}).get("model"), "asr": media.get("asr_model"),
              "tts": media.get("tts_model"), "image": media.get("image_model")}
    if config.get("intent_router", {}).get("enabled"):
        models["intent"] = config.get("query_planner", {}).get("model")
        if config["intent_router"].get("local_embedding"):
            models["embedding"] = "本机 BGE 中文向量"
        if config["intent_router"].get("fast_chat") and not models["fast"]:
            models["fast"] = models["intent"]
    speech = media.get("speech_provider", "auto")
    if speech == "off":
        models["asr"] = models["tts"] = None
    elif speech == "volcengine" or (speech == "auto" and not models["asr"] and not models["tts"]):
        def enabled(name):
            return os.getenv(name, "true").strip().lower() not in {"false", "off", "no", "0"}

        asr = bool(os.getenv("VOLC_ASR_API_KEY"))
        tts = bool(os.getenv("VOLC_TTS_API_KEY")) or asr
        models["asr"] = "豆包语音识别" if enabled("ASR_ENABLED") and asr else None
        models["tts"] = "豆包语音合成" if enabled("TTS_ENABLED") and tts else None
    return {
        "online": bool(health and health["online"] and time.time() - health["updated"] < 15),
        "updated": health["updated"] if health else 0, "traces": traces, "models": models,
        "paused": [r[0] for r in db.execute("SELECT name FROM paused_features") if r[0] in SWITCHES],
        "tasks": rows("SELECT id,user_id,group_id,due,content,state FROM reminders "
                      "ORDER BY state='pending' DESC, CASE WHEN state='pending' THEN due ELSE -due END LIMIT 100"),
        "memory": db.execute("SELECT count(*) FROM memory_facts").fetchone()[0],
        "pending": db.execute("SELECT count(*) FROM reminders WHERE state='pending'").fetchone()[0],
        "mcp": f.get("mcp", {}).get("tools", []),
    }


def change(db, body):
    action = body.get("action")
    if action == "switch":
        name, paused = body.get("name"), body.get("paused")
        if not isinstance(name, str) or name not in SWITCHES or type(paused) is not bool:
            return False
        db.execute("INSERT OR IGNORE INTO paused_features(name) VALUES(?)" if paused else
                   "DELETE FROM paused_features WHERE name=?", (name,))
        return True
    key = body.get("id")
    if type(key) is not int or not 0 < key < 2**63:
        return False
    if action == "flag_intent" and type(body.get("flagged")) is bool:
        return db.execute("UPDATE intent_traces SET flagged=? WHERE turn_id=?",
                          (int(body["flagged"]), key)).rowcount == 1
    if action == "cancel":
        return db.execute("UPDATE reminders SET state='cancelled' WHERE id=? AND state='pending'",
                          (key,)).rowcount == 1
    return False


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def reply(self, status, data, mime="application/json"):
        if not isinstance(data, bytes):
            data = json.dumps(data, ensure_ascii=False).encode("utf8")
        self.send_response(status)
        self.send_header("Content-Type", mime + "; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("Content-Security-Policy", "default-src 'self'; object-src 'none'; "
                         "frame-ancestors 'none'; base-uri 'none'; form-action 'none'")
        self.end_headers()
        self.wfile.write(data)

    def handle_api(self, write=False):
        host = f"127.0.0.1:{self.server.server_port}"
        origin = self.headers.get("Origin")
        if self.headers.get("Host") != host or (origin and origin != "http://" + host):
            return self.reply(403, {})
        if not write and self.path in ASSETS:
            name, mime = ASSETS[self.path]
            return self.reply(200, (WEB / name).read_bytes(), mime)
        expected = "Bearer " + self.server.token
        if not hmac.compare_digest(self.headers.get("Authorization", "").encode(), expected.encode()):
            return self.reply(401, {})
        if self.path != ("/api/change" if write else "/api/state"):
            return self.reply(404, {})
        try:
            with closing(sqlite3.connect(self.server.db_uri, uri=True, timeout=2)) as db, db:
                db.row_factory = sqlite3.Row
                if not write:
                    db.execute("BEGIN")
                    result = snapshot(db, self.server.config)
                else:
                    length = int(self.headers.get("Content-Length", "0"))
                    if self.headers.get_content_type() != "application/json" or not 0 < length <= 2048:
                        return self.reply(400, {})
                    data = json.loads(self.rfile.read(length))
                    if not isinstance(data, dict) or not change(db, data):
                        return self.reply(409, {})
                    result = {"ok": True}
            return self.reply(200, result)
        except (ValueError, UnicodeError):
            return self.reply(400, {})
        except sqlite3.Error:
            return self.reply(503, {"error": "数据库不可用，请先启动新版 Qlume"})

    def do_GET(self):
        self.handle_api()

    def do_POST(self):
        self.handle_api(True)


def make_server(config, path, port=0):
    server = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    server.token = secrets.token_urlsafe(32)
    server.db_uri = path.resolve().as_uri() + "?mode=rw"
    server.config = config
    return server


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", default=0, type=int)
    parser.add_argument("--no-open", action="store_true")
    args = parser.parse_args()
    config = json.loads((ROOT / "config/config.json").read_text(encoding="utf-8-sig"))
    local = ROOT / "config/intent.local.json"
    if local.is_file():
        config.setdefault("intent_router", {}).update(json.loads(local.read_text(encoding="utf8")))
    path = ROOT / (config.get("db_path") or str(Path(config.get("data_dir", "data")) / "qlume.db"))
    if not path.is_file():
        raise SystemExit("请先运行 start.cmd start 初始化数据库。")
    with make_server(config, path, args.port) as server:
        url = f"http://127.0.0.1:{server.server_port}/#{server.token}"
        print("仅限本机，请勿分享访问链接。关闭窗口或按 Ctrl+C 停止管理台。", flush=True)
        if args.no_open or not webbrowser.open(url):
            print(url, flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
