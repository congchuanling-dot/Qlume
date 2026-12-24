"""本机中文向量。只读本地模型，输入和结果通过匿名管道传递。"""
import json
from pathlib import Path
import sys


ROOT = Path(__file__).resolve().parents[1] / "build/embedding"
MODEL = ROOT / "bge-small-zh-v1.5"


def encode(texts):
    if not isinstance(texts, list) or not 1 <= len(texts) <= 33 or not all(
            isinstance(s, str) and 0 < len(s) <= 16000 for s in texts):
        raise ValueError("无效的输入")
    sys.path.insert(0, str(ROOT / "packages"))
    import numpy as np
    import onnxruntime as ort
    from tokenizers import Tokenizer

    tok = Tokenizer.from_file(str(MODEL / "tokenizer.json"))
    tok.enable_truncation(max_length=192)
    tok.enable_padding()
    opts = ort.SessionOptions()
    opts.intra_op_num_threads = 2
    opts.inter_op_num_threads = 1
    session = ort.InferenceSession(str(MODEL / "model_quantized.onnx"), sess_options=opts,
                                  providers=["CPUExecutionProvider"])
    out = []
    for start in range(0, len(texts), 8):
        tokens = tok.encode_batch(texts[start:start + 8])
        fields = {"input_ids": "ids", "token_type_ids": "type_ids", "attention_mask": "attention_mask"}
        args = {p.name: np.array([getattr(t, fields[p.name]) for t in tokens], dtype=np.int64)
                for p in session.get_inputs()}
        batch = session.run(None, args)[0][:, 0]
        batch /= np.maximum(np.linalg.norm(batch, axis=1, keepdims=True), 1e-12)
        out.extend(batch.tolist())
    return out


if __name__ == "__main__":
    vectors = encode(json.loads(sys.stdin.buffer.read(100_000)))
    json.dump({"data": [{"index": i, "embedding": v} for i, v in enumerate(vectors)]},
              sys.stdout, allow_nan=False, separators=(",", ":"))
