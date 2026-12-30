# -*- coding: utf-8 -*-
r"""D9 谱面诊断：按语句种类统计时间范围，判断切片/变速后的谱面时间轴对不对。

用法：
    python tools/d9_chart_probe.py <a.aff|a.zip> [<b.aff|b.zip> ...]

对每份谱面打印：每种语句（timing / tap / hold / arc / arctap / camera / scenecontrol / …）
的条数与时间范围，便于直接和源谱、和音频长度对账。
"""
from __future__ import annotations

import collections
import pathlib
import re
import sys
import zipfile

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

STMT = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)?\((-?\d+)")


def load(path: pathlib.Path) -> tuple[str, str]:
    if path.suffix.lower() == ".zip":
        with zipfile.ZipFile(path) as z:
            names = sorted(n for n in z.namelist() if n.lower().endswith(".aff"))
            if not names:
                raise SystemExit(f"{path} 里没有 .aff")
            return names[0], z.read(names[0]).decode("utf-8", "replace")
    return path.name, path.read_text(encoding="utf-8", errors="replace")


def probe(text: str) -> tuple[dict, list[int]]:
    stats: dict[str, list[int]] = collections.defaultdict(list)
    timings: list[int] = []
    body = False
    for raw in text.splitlines():
        s = raw.strip()
        if not body:
            if s == "-":
                body = True
            continue
        if not s or s.startswith("//"):
            continue
        m = STMT.match(s)
        if not m:
            continue
        kind = m.group(1) or "tap"
        t = int(m.group(2))
        stats[kind].append(t)
        if kind == "timing":
            timings.append(t)
    return stats, timings


def main() -> int:
    for arg in sys.argv[1:]:
        p = pathlib.Path(arg)
        name, text = load(p)
        stats, timings = probe(text)
        print(f"===== {p}  [{name}]")
        for kind in sorted(stats, key=lambda k: -len(stats[k])):
            ts = stats[kind]
            print(f"   {kind:14} {len(ts):5} 条   时间 {min(ts):8} ~ {max(ts):8} ms")
        print(f"   timing 列表: {timings[:12]}{' …' if len(timings) > 12 else ''}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
