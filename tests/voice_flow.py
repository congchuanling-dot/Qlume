"""本地模拟豆包 ASR 二进制协议及 TTS SSE，禁止测试使用真实账号。"""
import base64
import gzip
import io
import json
import os
import struct
import time
import wave


def environment(ws_port, http_port):
    env = {k: v for k, v in os.environ.items() if not k.startswith(("VOLC_", "ASR_", "TTS_"))}
    return dict(env, QLUME_TEST_MODEL="fake", VOLC_ASR_API_KEY="offline-key",
                VOLC_ASR_ENDPOINT=f"ws://127.0.0.1:{ws_port}/mock-asr",
                VOLC_TTS_ENDPOINT=f"http://127.0.0.1:{http_port}/mock-tts")


def audio(rate=16000):
    buf = io.BytesIO()
    with wave.open(buf, "wb") as f:
        f.setparams((1, 2, rate, 0, "NONE", ""))
        f.writeframes(b"\0\1" * (rate // 2))
    return buf.getvalue()


def asr(ws):
    assert ws.request.path == "/mock-asr"
    auth = ws.request.headers
    assert auth["X-Api-Key"] == "offline-key"
    assert auth["X-Api-Resource-Id"] == "volc.seedasr.sauc.duration"
    assert auth["X-Api-Sequence"] == "-1" and auth["X-Api-Connect-Id"]
    config = ws.recv(timeout=5)
    assert config[:4] == b"\x11\x10\x11\0"
    assert struct.unpack_from(">I", config, 4)[0] == len(config) - 8
    body = json.loads(gzip.decompress(config[8:]))
    assert body["audio"] == dict(format="pcm", codec="raw", rate=16000, bits=16, channel=1)
    assert body["request"]["model_name"] == "bigmodel"
    seq, pcm = 2, bytearray()
    while True:
        frame = ws.recv(timeout=5)
        if frame == b"\x11\x22" + bytes(6):
            break
        assert frame[:4] == b"\x11\x21\0\0"
        assert struct.unpack_from(">II", frame, 4) == (seq, len(frame) - 12)
        pcm.extend(frame[12:])
        seq += 1
    assert pcm == audio()[44:] and seq == 5
    partial = gzip.compress(json.dumps({"result": {"text": "识别测试语音"}}).encode())
    ws.send(b"\x11\x91\x11\0" + struct.pack(">II", 1, len(partial)) + partial)
    ws.send(b"\x11\x93\x10\0" + struct.pack(">iI", -2, 2) + b"{}")


def tts(handler, raw):
    handler.server.extensions.append(handler.path)
    assert handler.headers["X-Api-Key"] == "offline-key"
    assert handler.headers["X-Api-Resource-Id"] == "seed-tts-2.0"
    assert handler.headers["Accept"] == "text/event-stream"
    req = json.loads(raw)["req_params"]
    assert req["speaker"] == "zh_female_vv_uranus_bigtts"
    assert req["audio_params"] == dict(format="pcm", sample_rate=24000)
    assert req["text"] in {"早上好", "模拟失败回退", "晚安"}
    handler.send_response(200)
    handler.send_header("Content-Type", "text/event-stream")
    handler.end_headers()
    for part in (b"\0\1" * 8000, b"\0\1" * 4000):
        data = dict(code=0, data=base64.b64encode(part).decode())
        handler.wfile.write(("data: " + json.dumps(data) + "\n\n").encode())
    if "失败" not in req["text"]:
        handler.wfile.write(b'data: {"code":20000000}\r\n\r\n')


def test_protocol():
    import volc_voice
    from unittest.mock import patch

    def rejected(fn, arg):
        try:
            fn(arg)
        except ValueError:
            return
        raise AssertionError("应拒绝损坏或不完整的数据")

    rejected(volc_voice.parse_response, b"\x11\xf0\x10\0" + bytes(8))
    rejected(volc_voice.parse_response, b"\x11\x90\x10\0\0\0\0\xff{}")
    large = gzip.compress(b" " * (volc_voice.MAX_PACKET + 1))
    rejected(volc_voice.parse_response, b"\x11\x92\x11\0" + struct.pack(">I", len(large)) + large)
    rejected(volc_voice.read_audio, io.BytesIO(b'data: {"code":0,"data":"AAE="}\n'))
    rejected(volc_voice.read_audio, io.BytesIO(b'data: {"code":400,"data":"AAE="}\n'))
    rejected(volc_voice.read_audio, io.BytesIO(b'data: {"code":20000000}\n'))
    rejected(volc_voice.synthesize, "好" * 501)
    with patch.dict(os.environ, {"VOLC_ASR_API_KEY": "fallback", "VOLC_TTS_API_KEY": "dedicated"}):
        assert volc_voice.headers("TTS", "r")["X-Api-Key"] == "dedicated"
    with patch.dict(os.environ, {"TEST_URL": "ws://example.invalid/"}):
        rejected(lambda url: volc_voice.endpoint("TEST_URL", url), volc_voice.ASR_URL)
    print("PASS voice protocol limits, incomplete audio, credential selection")


def after_restart(ws, model):
    def turn(mid, text, record=False, user=31):
        msg = [dict(type="text", data=dict(text=text))]
        if record:
            # 先单独 @，过了普通补充等待时间后发一条没有 @ 的语音。
            ws.send(json.dumps(dict(post_type="message", message_type="group",
                                    self_id=99, user_id=user, group_id=321, message_id=499,
                                    time=int(time.time()), message=[
                                        dict(type="at", data=dict(qq="99")),
                                        dict(type="text", data=dict(text=" "))])))
            time.sleep(1.25)
            msg = [dict(type="record", data=dict(file_id="voice"))]
        ws.send(json.dumps(dict(post_type="message", message_type="group" if record else "private",
                                self_id=99, user_id=user, group_id=321, message_id=mid,
                                time=int(time.time()), message=msg)))
        result = json.loads(ws.recv(timeout=12))
        ws.send(json.dumps(dict(status="ok", retcode=0, echo=result["echo"])))
        parts = result["params"]["message"]
        if record:
            assert len(parts) == 2 and parts[0] == dict(type="at", data=dict(qq=str(user)))
            return parts[1]
        assert len(parts) == 1
        return parts[0]

    assert "重启后检查" in turn(500, "我的提醒")["data"]["text"]
    assert turn(501, "", record=True, user=42)["data"]["text"] == "语音已收到"
    assert model.extensions.count("/mock-tts") == 0
    for segment in (turn(502, "朗读一下晚安"), turn(504, "你用语音给我发个早上好", user=42)):
        assert segment["type"] == "record", str(segment)[:120]
        value = segment["data"]["file"]
        assert value.startswith("base64://") and base64.b64decode(value[9:]) == audio(24000)
    assert "模拟失败回退" == turn(503, "用语音回答我，模拟失败")["data"]["text"]
    assert model.extensions.count("/mock-tts") == 3
    print("PASS restart, SnowLuma WAV, Volcengine ASR WebSocket, TTS SSE, text fallback")
