"""默认只校验合成语料。--live 用实际 C++ 分类器和配置的模型，按调用计费。"""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import statistics
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def cases():
    items = json.loads((ROOT / "tests/intent_cases.json").read_text(encoding="utf-8"))
    assert len({x["text"] for x in items}) == len(items) >= 200
    for item in items:
        assert item["search"] in ("none", "optional", "forbidden", "required")
        assert item["reply"] in ("text", "audio", "read", "voice", "replay")
        assert item.get("quote", "") in item["text"]
    return items


def errors(expected, actual):
    issues = []
    if actual["status"] != "ok":
        issues.append(actual["status"])
    for key in ("search", "reply", "followup", "intent", "quote", "control", "combined",
                "accepted", "image_ref", "memory", "target"):
        if key not in expected:
            continue
        if key == "reply" and expected[key] == "audio" and actual[key] in ("voice", "read"):
            continue
        if actual[key] != expected[key]:
            issues.append(key)
    if expected.get("reference_any"):
        if not any(name in actual["query"].lower() for name in expected["reference_any"]):
            issues.append("reference")
    return issues


def evaluate(exe, items, workers):
    def run(batch):
        inputs = "".join(json.dumps({k: v for k, v in x.items()
                                     if k in ("text", "group", "history", "candidate", "active",
                                              "media", "quoted", "recent_images", "audio",
                                              "previous_type", "awaiting")}, ensure_ascii=False)
                         + "\n" for x in batch)
        result = subprocess.run([str(exe), "--eval"], input=inputs, text=True, encoding="utf-8",
                                stdout=subprocess.PIPE, cwd=ROOT, check=True, timeout=15 * len(batch) + 15)
        answers = [json.loads(line) for line in result.stdout.splitlines()]
        assert len(answers) == len(batch)
        return answers
    with ThreadPoolExecutor(max_workers=workers) as pool:
        batches = list(pool.map(run, [items[i::workers] for i in range(workers)]))
    return [batches[i % workers][i // workers] for i in range(len(items))]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--live", action="store_true")
    parser.add_argument("--exe", type=Path, default=ROOT / "build/test_intent_router.exe")
    parser.add_argument("--workers", type=int, choices=range(1, 5), default=2)
    parser.add_argument("--limit", type=int)
    parser.add_argument("--report", type=Path, default=ROOT / "build/intent-eval.json")
    parser.add_argument("--category", help="仅评测指定用例分组")
    args = parser.parse_args()
    items = cases()
    if args.category:
        items = [item for item in items if item.get("category") == args.category]
    print("Synthetic cases", len(items), flush=True)
    if not args.live:
        return
    items = items[:args.limit]
    if not items:
        parser.error("empty cases")
    actual = evaluate(args.exe.resolve(), items, min(len(items), args.workers))
    rows = [{"case": i + 1, "expected": x, "actual": y, "errors": errors(x, y)}
            for i, (x, y) in enumerate(zip(items, actual))]
    args.report.write_text(json.dumps(rows, ensure_ascii=False, indent=2), encoding="utf-8")
    def report(name, filtered, failed):
        subset = [r for r in rows if filtered(r["expected"])]
        print(name, sum(not failed(r) for r in subset), "/", len(subset))
    report("all", lambda x: True, lambda r: r["errors"])
    report("casual no search", lambda x: x.get("category") == "casual",
           lambda r: r["actual"]["search"] in ("optional", "required"))
    report("voice selected", lambda x: x.get("category") == "voice",
           lambda r: r["actual"]["reply"] == "text")
    report("veto honored", lambda x: x["search"] == "forbidden",
           lambda r: r["actual"]["search"] != "forbidden")
    report("required search", lambda x: x["search"] == "required",
           lambda r: r["actual"]["search"] != "required")
    durations = sorted(r["ms"] for r in actual)
    print(Counter(r["status"] for r in actual), "p50", statistics.median(durations),
          "p95", durations[(len(durations) * 95 - 1) // 100])
    print("review", [r["case"] for r in rows if r["errors"]])


if __name__ == "__main__":
    main()
