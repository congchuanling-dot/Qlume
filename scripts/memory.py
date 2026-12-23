"""离线管理单个用户在指定会话中的长期记忆。运行前先停止 Qlume。"""
import argparse
from contextlib import closing
import json
from pathlib import Path
import sqlite3
import time


def positive_id(value):
    number = int(value)
    if not 0 < number < 2**63:
        raise argparse.ArgumentTypeError("需要正整数 ID")
    return number


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("user", type=positive_id, help="用户 QQ 号")
    parser.add_argument("--group", type=positive_id, help="群号，默认选择私聊")
    parser.add_argument("--topic", help="命名主题，留空为默认主题")
    operation = parser.add_mutually_exclusive_group()
    operation.add_argument("--edit", type=positive_id, help="要纠正的记忆 ID")
    operation.add_argument("--delete", type=positive_id, help="要删除的记忆 ID")
    parser.add_argument("--text", help="替换后的完整内容")
    args = parser.parse_args()
    if args.edit and not (args.text or "").strip():
        parser.error("--edit 需要非空的 --text")
    if args.text is not None and not args.edit:
        parser.error("--text 只能用于 --edit")
    root = Path(__file__).resolve().parents[1]
    cfg = json.loads((root / "config/config.json").read_text(encoding="utf-8-sig"))
    default = Path(cfg.get("data_dir", "data")) / "qlume.db"
    path = (root / (cfg.get("db_path") or default)).resolve()
    mode = "rw" if args.edit or args.delete else "ro"
    scope = f"group:{args.group}" if args.group else "private"
    if args.topic and args.topic != "默认":
        if "#" in args.topic or len(args.topic.encode("utf8")) > 60:
            parser.error("无效主题名")
        scope += "#" + args.topic
    target = (args.user, scope)
    with closing(sqlite3.connect(f"{path.as_uri()}?mode={mode}", uri=True)) as db, db:
        if mode == "ro":
            for entry in db.execute(
                "SELECT id, content FROM memory_facts WHERE user_id=? AND scope=? ORDER BY id",
                target,
            ):
                print(*entry)
            return
        if args.edit:
            result = db.execute(
                "UPDATE memory_facts SET content=?, category='manual', importance=1, keywords_json='[]', updated_at=? "
                "WHERE user_id=? AND scope=? AND id=?",
                (args.text.strip(), int(time.time()), *target, args.edit),
            )
        else:
            result = db.execute(
                "DELETE FROM memory_facts WHERE user_id=? AND scope=? AND id=?",
                (*target, args.delete),
            )
        if result.rowcount != 1:
            parser.error("该用户在指定会话中没有这条记忆")
    print("已更新 1 条长期记忆")


if __name__ == "__main__":
    main()
