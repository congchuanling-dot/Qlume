#!/usr/bin/env python3
"""Qlume 媒体抽帧与文档文本抽取辅助脚本。

用法：
  python extract_tool.py frames <input_path> <out_dir> [max_frames]
  python extract_tool.py doc <input_path> [max_chars]
"""
from __future__ import annotations

import os
import sys


def _configure_stdio() -> None:
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
        sys.stderr.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass


def _pick_indices(total: int, max_frames: int):
    if total <= 0:
        return []
    n = min(total, max(1, max_frames))
    if n == 1:
        return [0]
    if n == total:
        return list(range(total))
    out = []
    for i in range(n):
        idx = int(round(i * (total - 1) / (n - 1)))
        if not out or out[-1] != idx:
            out.append(idx)
    return out


def cmd_frames(input_path: str, out_dir: str, max_frames: int) -> int:
    if not os.path.isfile(input_path):
        print(f"文件不存在: {input_path}", file=sys.stderr)
        return 2
    os.makedirs(out_dir, exist_ok=True)
    ext = os.path.splitext(input_path)[1].lower()
    saved = []

    if ext in (".gif", ".webp", ".png", ".jpg", ".jpeg", ".bmp"):
        try:
            from PIL import Image
        except Exception as exc:
            print(f"缺少 Pillow: {exc}", file=sys.stderr)
            return 3
        try:
            im = Image.open(input_path)
            total = getattr(im, "n_frames", 1)
            for seq, idx in enumerate(_pick_indices(total, max_frames)):
                im.seek(idx)
                frame = im.convert("RGB")
                out_path = os.path.join(out_dir, f"frame_{seq}.jpg")
                frame.save(out_path, "JPEG", quality=85)
                saved.append(out_path)
        except Exception as exc:
            print(f"图片抽帧失败: {exc}", file=sys.stderr)
            return 3
    else:
        try:
            import cv2
        except Exception as exc:
            print(f"缺少 opencv: {exc}", file=sys.stderr)
            return 3
        cap = cv2.VideoCapture(input_path)
        if not cap.isOpened():
            print("无法打开视频文件", file=sys.stderr)
            return 3
        try:
            total = int(cap.get(cv2.CAP_PROP_FRAME_COUNT) or 0)
            if total > 0:
                wanted = _pick_indices(total, max_frames)
                wanted_set = set(wanted)
                max_idx = max(wanted)
                idx = 0
                seq = 0
                while idx <= max_idx:
                    ok, frame = cap.read()
                    if not ok:
                        break
                    if idx in wanted_set:
                        out_path = os.path.join(out_dir, f"frame_{seq}.jpg")
                        cv2.imwrite(out_path, frame, [int(cv2.IMWRITE_JPEG_QUALITY), 85])
                        saved.append(out_path)
                        seq += 1
                    idx += 1
            else:
                # 不知道总帧数时顺序读，最多取 max_frames 帧
                while len(saved) < max_frames:
                    ok, frame = cap.read()
                    if not ok:
                        break
                    out_path = os.path.join(out_dir, f"frame_{len(saved)}.jpg")
                    cv2.imwrite(out_path, frame, [int(cv2.IMWRITE_JPEG_QUALITY), 85])
                    saved.append(out_path)
        finally:
            cap.release()

    if not saved:
        print("未抽取到任何帧", file=sys.stderr)
        return 4
    for p in saved:
        print(p)
    return 0


def _extract_pdf(path: str) -> str:
    try:
        import fitz  # PyMuPDF
        doc = fitz.open(path)
        try:
            parts = []
            for i, page in enumerate(doc):
                parts.append(f"--- 第 {i + 1} 页 ---\n" + (page.get_text() or ""))
            return "\n".join(parts)
        finally:
            doc.close()
    except Exception:
        pass
    try:
        from pypdf import PdfReader
        reader = PdfReader(path)
        parts = []
        for i, page in enumerate(reader.pages):
            parts.append(f"--- 第 {i + 1} 页 ---\n" + (page.extract_text() or ""))
        return "\n".join(parts)
    except Exception as exc:
        raise RuntimeError(f"PDF 解析失败: {exc}") from exc


def _extract_docx(path: str) -> str:
    from docx import Document
    doc = Document(path)
    parts = [p.text for p in doc.paragraphs if p.text]
    for table in doc.tables:
        for row in table.rows:
            parts.append(" | ".join(cell.text.strip() for cell in row.cells))
    return "\n".join(parts)


def _extract_xlsx(path: str) -> str:
    from openpyxl import load_workbook
    wb = load_workbook(path, read_only=True, data_only=True)
    try:
        parts = []
        for ws in wb.worksheets:
            parts.append(f"--- 工作表: {ws.title} ---")
            for row in ws.iter_rows(values_only=True):
                vals = ["" if v is None else str(v) for v in row]
                if any(vals):
                    parts.append(" | ".join(vals))
        return "\n".join(parts)
    finally:
        wb.close()


def _extract_pptx(path: str) -> str:
    from pptx import Presentation
    prs = Presentation(path)
    parts = []
    for i, slide in enumerate(prs.slides):
        parts.append(f"--- 第 {i + 1} 页 ---")
        for shape in slide.shapes:
            if getattr(shape, "has_text_frame", False):
                txt = shape.text_frame.text.strip()
                if txt:
                    parts.append(txt)
    return "\n".join(parts)


def cmd_doc(input_path: str, max_chars: int) -> int:
    if not os.path.isfile(input_path):
        print(f"文件不存在: {input_path}", file=sys.stderr)
        return 2
    ext = os.path.splitext(input_path)[1].lower()
    try:
        if ext == ".pdf":
            text = _extract_pdf(input_path)
        elif ext == ".docx":
            text = _extract_docx(input_path)
        elif ext == ".xlsx":
            text = _extract_xlsx(input_path)
        elif ext == ".pptx":
            text = _extract_pptx(input_path)
        elif ext in (".txt", ".md", ".csv", ".json", ".log", ".xml", ".html", ".htm", ".yaml", ".yml"):
            with open(input_path, "r", encoding="utf-8", errors="replace") as f:
                text = f.read()
        else:
            # 未知类型先按文本尝试，含大量 NUL 则拒绝
            with open(input_path, "rb") as f:
                raw = f.read()
            if b"\x00" in raw[:2048]:
                raise RuntimeError(f"不支持的二进制文件类型: {ext or 'unknown'}")
            text = raw.decode("utf-8", errors="replace")
    except Exception as exc:
        print(f"文档解析失败: {exc}", file=sys.stderr)
        return 3

    text = text.replace("\r\n", "\n").replace("\r", "\n")
    lines = [line.rstrip() for line in text.split("\n")]
    text = "\n".join(lines).strip()
    if max_chars > 0 and len(text) > max_chars:
        text = text[:max_chars] + "\n...[内容过长已截断]"
    print(text)
    return 0


def main() -> int:
    _configure_stdio()
    if len(sys.argv) < 2:
        print("用法: extract_tool.py frames|doc ...", file=sys.stderr)
        return 1
    cmd = sys.argv[1]
    if cmd == "frames":
        if len(sys.argv) < 4:
            print("用法: extract_tool.py frames <input> <out_dir> [max_frames]", file=sys.stderr)
            return 1
        max_frames = int(sys.argv[4]) if len(sys.argv) >= 5 else 4
        return cmd_frames(sys.argv[2], sys.argv[3], max_frames)
    if cmd == "doc":
        if len(sys.argv) < 3:
            print("用法: extract_tool.py doc <input> [max_chars]", file=sys.stderr)
            return 1
        max_chars = int(sys.argv[3]) if len(sys.argv) >= 4 else 6000
        return cmd_doc(sys.argv[2], max_chars)
    print(f"未知子命令: {cmd}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
