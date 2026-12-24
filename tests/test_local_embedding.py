"""可选的本机中文模型验收。只读本地权重，不下载文件或访问用户消息。"""
import json
import math
from pathlib import Path
import subprocess
import sys


def main():
    root = Path(__file__).resolve().parents[1]
    texts = ["还记得我喜欢哪种水下运动吗？", "我热爱潜水", "我爱喝手冲咖啡", "项目周五发布"]
    proc = subprocess.run([sys.executable, "-X", "utf8", "scripts/local_embedding.py"],
                          input=json.dumps(texts, ensure_ascii=False).encode(), cwd=root,
                          stdout=subprocess.PIPE, timeout=15, check=True)
    rows = json.loads(proc.stdout)["data"]
    assert [row["index"] for row in rows] == list(range(len(texts)))
    vectors = [row["embedding"] for row in rows]
    assert all(len(v) == 512 and abs(math.hypot(*v) - 1) < .0001 for v in vectors)
    scores = [sum(a * b for a, b in zip(vectors[0], v)) for v in vectors[1:]]
    assert scores[0] >= .46 > max(scores[1:]), scores
    print("PASS local semantic recall and unrelated inputs", [round(n, 3) for n in scores])


if __name__ == "__main__":
    main()
