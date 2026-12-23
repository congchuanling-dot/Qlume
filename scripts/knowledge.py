"""把一份本机 UTF-8 Markdown 或纯文本按段导入个人知识库。"""
import argparse
from contextlib import closing
import json
from pathlib import Path
import sqlite3
import time


def chunks(text, title):
    # 优先在段落或句子末尾切分，让单块能完整进入模型参考资料。
    text = text.strip()
    while text:
        end = min(len(text), 320)
        if end < len(text):
            for mark in ("\n\n", "\n", "。", ". ", "！", "？", " "):
                cut = text.rfind(mark, 140, end)
                if cut != -1:
                    end = cut + len(mark)
                    break
        yield f"《{title[:40]}》\n{text[:end].strip()}"
        text = text[end:].lstrip()


def ingest(db, user, path):
    if path.suffix.lower() not in {".md", ".txt"} or path.stat().st_size > 1024 * 1024:
        raise ValueError("请使用 1 MiB 以内的 UTF-8 .md 或 .txt 文件")
    text = path.read_text(encoding="utf-8-sig")
    if not text.strip() or "\0" in text:
        raise ValueError("空文档或含二进制数据")
    notes = dict.fromkeys(chunks(text, path.stem))
    with db:
        db.execute("BEGIN IMMEDIATE")
        if db.execute("SELECT 1 FROM paused_features WHERE name='knowledge'").fetchone():
            raise ValueError("知识库已暂停")
        existing = {r[0] for r in db.execute("SELECT content FROM personal_notes WHERE user_id=?", (user,))}
        items = [content for content in notes if content not in existing]
        if len(existing) + len(items) > 200:
            raise ValueError("导入后会超过每人 200 条的上限，未写入任何内容")
        now = int(time.time())
        db.executemany("INSERT INTO personal_notes(user_id,content,created) VALUES(?,?,?)",
                       ((user, text, now) for text in items))
    return len(items)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("user", type=int, help="个人知识库所属 QQ 号")
    parser.add_argument("file", type=Path)
    args = parser.parse_args()
    if not 0 < args.user < 2**63:
        parser.error("QQ 号无效")
    root = Path(__file__).resolve().parents[1]
    config = json.loads((root / "config/config.json").read_text(encoding="utf-8-sig"))
    path = root / (config.get("db_path") or Path(config.get("data_dir", "data")) / "qlume.db")
    try:
        with closing(sqlite3.connect(path.resolve().as_uri() + "?mode=rw", uri=True)) as db:
            added = ingest(db, args.user, args.file)
    except (ValueError, OSError, sqlite3.Error) as error:
        parser.error(str(error))
    print(f"新增 {added} 条个人知识，重复内容已跳过。")


if __name__ == "__main__":
    main()
