"""一次进程处理一条语音。沿用 Grindset 的豆包参数，标准输入输出只传音频和文本。"""
import asyncio
import base64
import gzip
import http.client
import io
import json
import os
import shutil
import struct
import subprocess
import sys
from urllib.parse import urlsplit
from uuid import uuid4
import wave

ASR_URL = "wss://openspeech.bytedance.com/api/v3/sauc/bigmodel_async"
TTS_URL = "https://openspeech.bytedance.com/api/v3/tts/unidirectional/sse"
MAX_PACKET = 1024 * 1024
MAX_TTS = 6 * 1024 * 1024


def limit(name, default):
    return min(default, max(1, int(os.getenv(name, default))))


def endpoint(name, default):
    url = os.getenv(name) or default
    parsed = urlsplit(url)
    secure = urlsplit(default).scheme
    local = parsed.hostname in {"127.0.0.1", "localhost", "::1"}
    if not parsed.hostname or parsed.username is not None or parsed.fragment:
        raise ValueError("地址无效")
    if parsed.scheme != secure and not (local and parsed.scheme == secure[:-1]):
        raise ValueError("仅允许加密连接或本地测试")
    return url


def headers(service, resource):
    key = os.getenv(f"VOLC_{service}_API_KEY")
    if service == "TTS" and not key:
        key = os.getenv("VOLC_ASR_API_KEY")
    if not key:
        raise ValueError("未配置语音密钥")
    return {"X-Api-Key": key, "X-Api-Resource-Id": os.getenv(f"VOLC_{service}_RESOURCE_ID") or resource,
            "X-Api-Request-Id": str(uuid4())}


def pcm16(audio):
    """网关有时输出 24k/48k WAV，统一为 16k 单声道有符号小端 PCM。"""
    seconds = limit("ASR_HARD_MAX_SECONDS", 300)
    if audio.startswith(b"RIFF"):
        with wave.open(io.BytesIO(audio)) as src:
            if (src.getframerate(), src.getnchannels(), src.getsampwidth()) == (16000, 1, 2):
                data = src.readframes(seconds * 16000 + 1)
                if data and len(data) == src.getnframes() * 2 and len(data) <= seconds * 32000:
                    return data
                raise ValueError("语音时长或格式异常")
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        from imageio_ffmpeg import get_ffmpeg_exe
        ffmpeg = get_ffmpeg_exe()
    # 只从管道解码。多读一秒判断超长，不能静默截断用户问题。
    proc = subprocess.run(
        [ffmpeg, "-nostdin", "-v", "error", "-protocol_whitelist", "pipe", "-i", "pipe:0",
         "-t", str(seconds + 1), "-vn", "-ac", "1", "-ar", "16000", "-f", "s16le", "pipe:1"],
        input=audio, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=12,
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0), check=True)
    if not proc.stdout or len(proc.stdout) > seconds * 32000:
        raise ValueError("转码失败或录音过长")
    return proc.stdout


def parse_response(frame):
    """火山 v3 的响应包可能带序号，最后一包也可能只含结束标记。"""
    if not isinstance(frame, bytes) or len(frame) < 8 or frame[0] >> 4 != 1:
        raise ValueError("无效语音响应")
    flags = frame[1] & 15
    start = (frame[0] & 15) * 4
    if start < 4 or frame[1] >> 4 != 9 or flags > 3:
        raise ValueError("识别服务拒绝请求")
    if flags & 1:
        start += 4
    size, = struct.unpack_from(">I", frame, start)
    payload = frame[start + 4:]
    if len(payload) != size or size > MAX_PACKET:
        raise ValueError("无效语音包长度")
    compression = frame[2] & 15
    if compression == 1 and payload:
        with gzip.GzipFile(fileobj=io.BytesIO(payload)) as stream:
            payload = stream.read(MAX_PACKET + 1)
    if compression > 1 or len(payload) > MAX_PACKET:
        raise ValueError("无效压缩包")
    body = json.loads(payload) if payload else {}
    if body.get("code", 0) not in (0, 20000000):
        raise ValueError("识别失败")
    text = (body.get("result") or {}).get("text", "").strip()
    return text, bool(flags & 2) or body.get("is_last_package") is True


async def recognize(pcm):
    from websockets.asyncio.client import connect

    class FixedEndpoint(connect):
        # 禁止握手重定向将语音密钥转发给其他主机。
        def process_redirect(self, exc):
            return exc

    url = endpoint("VOLC_ASR_ENDPOINT", ASR_URL)
    auth = headers("ASR", "volc.seedasr.sauc.duration")
    auth.update({"X-Api-Sequence": "-1", "X-Api-Connect-Id": str(uuid4())})
    settings = {"user": {"uid": "qlume"},
                "audio": {"format": "pcm", "codec": "raw", "rate": 16000, "bits": 16, "channel": 1},
                "request": {"model_name": "bigmodel", "enable_itn": True, "enable_punc": True,
                            "enable_ddc": True, "enable_nonstream": True, "result_type": "full"}}
    async with FixedEndpoint(
            url, additional_headers=auth, proxy=None, compression=None, close_timeout=1,
            open_timeout=limit("VOLC_ASR_CONNECT_TIMEOUT_SECONDS", 10), max_size=MAX_PACKET) as ws:
        payload = gzip.compress(json.dumps(settings).encode())
        await ws.send(b"\x11\x10\x11\x00" + struct.pack(">I", len(payload)) + payload)

        async def send_audio():
            for seq, pos in enumerate(range(0, len(pcm), 6400), 2):
                chunk = pcm[pos:pos + 6400]
                await ws.send(b"\x11\x21\x00\x00" + struct.pack(">II", seq, len(chunk)) + chunk)
                await asyncio.sleep(0)
            await ws.send(b"\x11\x22\x00\x00" + bytes(4))

        async def receive():
            last = ""
            async for frame in ws:
                text, final = parse_response(frame)
                last = text or last
                if final and last:
                    return last.encode("utf-8")
                if final:
                    break
            raise ValueError("未获得完整识别结果")

        _, transcript = await asyncio.gather(send_audio(), receive())
        return transcript


def read_audio(stream):
    pcm = bytearray()
    remaining = MAX_TTS * 2
    while remaining:
        line = stream.readline(min(remaining, MAX_PACKET) + 1)
        if not line or len(line) > min(remaining, MAX_PACKET):
            break
        remaining -= len(line)
        if not line.startswith(b"data:"):
            continue
        payload = line[5:].strip()
        if not payload:
            continue
        body = json.loads(payload)
        code = int(body.get("code", 0))
        if code not in (0, 20000000):
            break
        if body.get("data"):
            pcm.extend(base64.b64decode(body["data"], validate=True))
        if len(pcm) > MAX_TTS:
            break
        if code == 20000000:
            if not pcm or len(pcm) % 2:
                break
            # SnowLuma 的 record 需要可识别的音频容器。
            buf = io.BytesIO()
            with wave.open(buf, "wb") as wav:
                wav.setparams((1, 2, 24000, 0, "NONE", ""))
                wav.writeframes(pcm)
            return buf.getvalue()
    raise ValueError("合成未完成")


def synthesize(text):
    if not text.strip() or len(text) > 500:
        raise ValueError("不适合朗读")
    url = urlsplit(endpoint("VOLC_TTS_ENDPOINT", TTS_URL))
    client = http.client.HTTPSConnection if url.scheme == "https" else http.client.HTTPConnection
    auth = headers("TTS", "seed-tts-2.0")
    auth.update({"Content-Type": "application/json", "Accept": "text/event-stream"})
    params = {"text": text, "speaker": os.getenv("VOLC_TTS_SPEAKER") or "zh_female_vv_uranus_bigtts",
              "audio_params": {"format": "pcm", "sample_rate": 24000}}
    body = json.dumps({"user": {"uid": "qlume"}, "req_params": params}, ensure_ascii=False).encode()
    conn = client(url.hostname, url.port, timeout=limit("VOLC_TTS_TIMEOUT_SECONDS", 60))
    try:
        path = url.path + ("?" + url.query if url.query else "")
        conn.request("POST", path, body, auth)
        with conn.getresponse() as response:
            if response.status != 200:
                raise ValueError("语音合成失败")
            return read_audio(response)
    finally:
        conn.close()


def main(mode):
    if mode == "asr":
        maximum = limit("ASR_MAX_AUDIO_BYTES", 10 * 1024 * 1024)
        audio = sys.stdin.buffer.read(maximum + 1)
        if not audio or len(audio) > maximum:
            raise ValueError("语音大小异常")
        return asyncio.run(asyncio.wait_for(recognize(pcm16(audio)), 50))
    if mode == "tts":
        return synthesize(sys.stdin.buffer.read(6001).decode("utf-8"))
    raise ValueError("未知语音操作")


if __name__ == "__main__":
    try:
        sys.stdout.buffer.write(main(sys.argv[1]))
    except Exception:
        # 不把服务返回体、录音、用户原文或密钥写进日志。
        sys.exit(1)
