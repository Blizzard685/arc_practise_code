# -*- coding: utf-8 -*-
"""证据文档的 `文件:行号` 引用体检。

行号会漂：改一份计划/证据文档，引用它的所有报告里的锚点就跟着过期（多行宏/日志调用还要按**收尾行**报）。
本脚本只回答三件事：被引文件**存不存在**、行号**在不在界内**、只能按文件名命中时**有没有歧义**。
它不判断"那行讲的是不是那件事"——那仍然要人读。

2026-10-23 加了一条：仓库里现在同一个文件名可能有两份（工作树 + `归档/**/源码快照`），
按**引用方**收敛 —— `归档/` 下的文档是冻结记录，按它当时那一版代码判；
根目录与 `evidence/` 下在用的文档按今天的工作树判，只命中快照的行号算失败。

用法：
    python tools/evidence_cite_check.py 技术栈.md evidence/ai-kb/知识库.md ...
    python tools/evidence_cite_check.py            # 不带参数 = 查 evidence/** 与根目录 *.md

只读：不改任何文件，只往 stdout 打印。
"""
from __future__ import annotations

import os
import re
import sys

# 只在这些目录里建索引；全仓 os.walk 会因 .git/资源文件超时。
ROOTS = (
    "evidence",
    "vendor/ArcHelperModule/src",
    "vendor/ArcHelperModule/docs",
    "vendor/ArcHelperModule/tests",
    "vendor/ArcHelperModule/configs",
    "ui/java",
    "tools",
    "docs",
    # 2026-10-23 代码回退到 v1 之后，被摘掉的源码只有这一份副本。归档文档里那些
    # 指向"染色时代/ AI 按钮时代"行号的引用**必须继续能解析**，否则工具一报错，
    # 人就顺着把历史记录改错 —— 记录的是当时那版代码，不是今天这版。
    "归档",
)
# 归档目录 = 冻结记录：它引用的行号只对快照成立，不能按今天的树判死。
ARCHIVE_PREFIX = "归档/"
SKIP_DIRS = {".git", "build", "node_modules", "__pycache__", ".tmp"}
# 资源类后缀没有"行号"概念，跳过不判。
NO_LINE_SUFFIX = (".so", ".csb", ".png", ".jpg", ".jpeg", ".ogg", ".mp4", ".apk", ".zip", ".aff")

CITE_RE = re.compile(
    r"([A-Za-z0-9_./\-\u4e00-\u9fff]+"
    r"\.(?:md|cpp|hpp|h|java|py|json|txt|ps1|grad|gradle|xml|yaml|yml|properties|sql))"
    r"(?::(\d+)(?:-(\d+))?)?"
)

_line_cache: dict[str, int] = {}


def line_count(path: str) -> int:
    if path not in _line_cache:
        with open(path, "rb") as fh:
            data = fh.read()
        _line_cache[path] = data.count(b"\n") + (1 if data and not data.endswith(b"\n") else 0)
    return _line_cache[path]


def build_index() -> dict[str, list[str]]:
    index: dict[str, list[str]] = {}
    seen: set[str] = set()

    def add(rel: str) -> None:
        rel = rel.replace(os.sep, "/")
        if rel in seen:
            return
        seen.add(rel)
        index.setdefault(os.path.basename(rel), []).append(rel)

    for name in os.listdir("."):
        if os.path.isfile(name):
            add(name)
    for root in ROOTS:
        if not os.path.isdir(root):
            continue
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS]
            for name in filenames:
                add(os.path.relpath(os.path.join(dirpath, name), "."))
    return index


def candidates(raw: str, index: dict[str, list[str]], doc_is_archive: bool) -> list[str]:
    if os.path.isfile(raw):
        return [raw]
    hits = index.get(os.path.basename(raw), [])
    if len(hits) > 1:
        # 引用里带了目录片段（如 `research-ai-review/报告.md`）时按后缀收敛，
        # 免得把所有同名 `报告.md` 都算成歧义。
        suffix = [h for h in hits if h.endswith(raw)]
        if len(suffix) == 1:
            return suffix
    # 同一个文件名现在可能有两份：工作树里那份 + 归档快照里那份。
    # 按**引用方是谁**收敛：归档文档认快照，在用的文档认工作树。
    # 不收敛的话，回退一次代码就把 47 条引用全打成歧义，工具当场失去意义。
    want = (lambda p: p.startswith(ARCHIVE_PREFIX)) if doc_is_archive else (lambda p: not p.startswith(ARCHIVE_PREFIX))
    picked = [h for h in hits if want(h)]
    return picked or hits


def check(doc: str, index: dict[str, list[str]]) -> int:
    with open(doc, "rb") as fh:
        text = fh.read().decode("utf-8", "replace")
    # 冻结记录 = 引用的是回退前那一版代码，行号**照当时那版判**。
    # 靠文档自己声明（正文里出现 `[冻结记录]`），不靠目录猜：
    # `evidence/` 里既有 v1 那条线的报告，也有被停掉那条线的报告，目录分不出来。
    doc_is_archive = doc.replace(os.sep, "/").startswith(ARCHIVE_PREFIX) or "[冻结记录]" in text
    missing: list[str] = []
    out_of_range: list[str] = []
    ambiguous: list[str] = []
    checked = 0
    for match in CITE_RE.finditer(text):
        raw, first, last = match.group(1), match.group(2), match.group(3)
        if raw.endswith(NO_LINE_SUFFIX):
            continue
        hits = candidates(raw, index, doc_is_archive)
        if not hits:
            missing.append(raw if first is None else f"{raw}:{first}")
            continue
        if first is None:
            continue
        checked += 1
        if len(hits) > 1:
            hi = int(last or first)
            sizes = {h: line_count(h) for h in hits}
            if not any(hi <= n for n in sizes.values()):
                out_of_range.append(f"{raw}:{first}-{last} 候选 {sorted(sizes)}")
            else:
                ambiguous.append(f"{raw}:{first} 候选 {sorted(sizes)}")
            continue
        hi = int(last or first)
        if hi > line_count(hits[0]):
            out_of_range.append(f"{raw}:{first}-{last} > {hits[0]} 只有 {line_count(hits[0])} 行")
        elif not doc_is_archive and hits[0].startswith(ARCHIVE_PREFIX):
            # 在用的文档引用了一个**只有归档快照才有**的行号 ⇒ 这就是回退留下的腐烂，
            # 按失败计，逼着把它改回今天这版代码的行号。
            out_of_range.append(f"{raw}:{first}-{last} 只命中归档快照 {hits[0]}（在用的文档不许这样引）")
    print(f"### {doc}  带行号引用={checked}")
    for label, items in (("缺失", missing), ("越界", out_of_range), ("歧义", ambiguous)):
        print(f"  {label}: {len(items)}")
        for item in dict.fromkeys(items):
            print(f"    {item}")
    return len(out_of_range)


def main() -> int:
    docs = sys.argv[1:]
    if not docs:
        docs = sorted(
            os.path.join(dirpath, name)
            for dirpath, dirnames, filenames in os.walk("evidence")
            for name in filenames
            if name.endswith(".md") and ".tmp" not in dirpath
        ) + sorted(
            os.path.join(dirpath, name)
            for dirpath, dirnames, filenames in os.walk("归档")
            for name in filenames
            if name.endswith(".md") and ".tmp" not in dirpath
        ) + sorted(name for name in os.listdir(".") if name.endswith(".md"))
    index = build_index()
    bad = 0
    for doc in docs:
        bad += check(doc, index)
    print(f"=== 越界合计 {bad}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
