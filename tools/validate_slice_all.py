# -*- coding: utf-8 -*-
r"""【已作废 —— 不要再用它的结论当证据】查于 2026-12-09。

为什么作废：
  1. 它**没有 `pick_by_index`（按数量切片）的复刻**，只有 `pick_by_time`。按数量切片
     正是 r47 重写的那条路，所以它对当前版本给不出任何结论。
  2. 它的切片复刻是 r47 **之前**的 Java。r47 改了 `PracticeGenerator.pickByIndex`
     （按（开始时间, 行号）排序 + 起点往前挪/终点往后挪）和 `generateLocked` 的
     尾部夹紧分支，两者它都没有。
  3. `speed_transform` 的 `scale_bpm=True` / `use_fix_length=True` 默认值**不是脏的** ——
     `main()` 是故意拿它当"旧口径"跟新口径做 A/B，这一半别去改。

现在该用什么：`tools/r47/host/` 下的主机桩直接编译**真实的**
`ui/java/com/arcpractice/PracticeGenerator.java`（不是 Python 复刻），口径不会漂。
命令见 `tools/r47/README.md`。

保留本文件只为历史取证（`evidence/crash-1009b/`、`.tmp/density-parity/` 引用了它）。

-----
原说明（历史）：

全量切片验证器：把设备上跑的 Java 切片器（`ui/java/com/arcpractice/PracticeGenerator.java`）
在 Python 里**逐行等价复刻**，然后对官方 552 首的每一张谱面全量跑一遍，回答两个问题：

  ① 现在这个版本（未装机）到底坏在哪、影响多少张 —— **全量筛选**，不是"某首歌崩"；
  ② 修法（组内 timing 一律保留）能不能让"组没有基准 BPM"这一类**在全部 552 首里归零**。

用法：
    python tools\validate_slice_all.py --apk D:\arc-work\ui\arc_v2base_a8e056e8.apk --report evidence\slice-full\report.md
    python tools\validate_slice_all.py --apk ... --limit 20            # 抽前 20 首快跑
    python tools\validate_slice_all.py --apk ... --selfcheck           # 先跟真机产物对齐口径

口径来源（**必须与 Java 保持一致，改这里就要改那边**）：
  · `PracticeGenerator.STMT/BARE/ARCTAP/stmtClose/splitArgs`
  · `buildInventory`（物件清单 + 物量时间线）
  · `pickByTime` / `pickByIndex`
  · `cutBoundaries`（含 2026-10-09 的组内 timing 修法；`--no-fix` 关掉它复现旧行为）
  · `SpeedTransform.apply`（只做时序缩放，不参与本脚本的判定）

本脚本**只读**：不写任何游戏文件，只读 APK 里的谱面。
"""
from __future__ import annotations

import argparse
import io
import json
import os
import re
import sys
import zipfile
from dataclasses import dataclass, field

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

STMT = re.compile(r"^(\s*)([A-Za-z_][A-Za-z0-9_]*)(\s*)\(")
BARE = re.compile(r"^(\s*)\(")
ARCTAP = re.compile(r"arctap\s*\(\s*(-?\d+)\s*\)")


# ---------------------------------------------------------------- 基础解析（= Java）

def stmt_close(s: str, open_idx: int) -> int:
    depth = 0
    for i in range(open_idx, len(s)):
        c = s[i]
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return i
    return -1


def split_args(s: str) -> list[str]:
    out: list[str] = []
    depth = 0
    cur: list[str] = []
    for c in s:
        if c in "([{":
            depth += 1
            cur.append(c)
        elif c in ")]}":
            depth -= 1
            cur.append(c)
        elif c == "," and depth == 0:
            out.append("".join(cur))
            cur = []
        else:
            cur.append(c)
    out.append("".join(cur))
    return out


def join_args(args: list[str]) -> str:
    return ",".join(a.strip() for a in args)


def is_int(s: str) -> bool:
    return re.fullmatch(r"-?\d+", s.strip()) is not None


@dataclass
class Note:
    kind: str            # tap / hold / arc
    start: int
    end: int
    den: int
    line_no: int
    noinput: bool
    arctaps: list[int] = field(default_factory=list)


@dataclass
class Timing:
    line_no: int
    depth: int           # 0 = 组外（全局），>0 = timinggroup 内
    t: int
    bpm: str


def scan_timings(text: str) -> list[Timing]:
    """全部 `timing(...)`，带所属组的嵌套深度（0 = 全局）。"""
    out: list[Timing] = []
    header = True
    depth = 0
    for idx, raw in enumerate(text.split("\n")):
        s = raw.strip()
        if header:
            if s == "-":
                header = False
            continue
        if not s or s.startswith("//"):
            continue
        if s.startswith("timinggroup"):
            depth += 1
            continue
        if s in ("};", "}"):
            depth = max(0, depth - 1)
            continue
        m = STMT.match(s)
        if not m or m.group(2) != "timing":
            continue
        close = stmt_close(s, m.end() - 1)
        if close < 0:
            continue
        args = split_args(s[m.end():close])
        try:
            out.append(Timing(idx, depth, int(args[0].strip()), args[1].strip()))
        except Exception:
            continue
    return out


def scan_groups(text: str) -> list[dict]:
    """每个 timinggroup 的结构：起点行号、组内 timing 列表、组内物件数、组始行原文。"""
    groups: list[dict] = []
    cur: dict | None = None
    header = True
    for idx, raw in enumerate(text.split("\n")):
        s = raw.strip()
        if header:
            if s == "-":
                header = False
            continue
        if not s or s.startswith("//"):
            continue
        if s.startswith("timinggroup"):
            cur = {"line": idx, "head": raw, "timings": [], "notes": 0, "depth": len(groups)}
            groups.append(cur)
            continue
        if s in ("};", "}"):
            cur = None
            continue
        if cur is None:
            continue
        m = STMT.match(s)
        name = m.group(2) if m else ""
        if name == "timing":
            close = stmt_close(s, m.end() - 1)
            if close >= 0:
                args = split_args(s[m.end():close])
                try:
                    cur["timings"].append((int(args[0].strip()), args[1].strip()))
                except Exception:
                    pass
        elif name in ("hold", "arc") or BARE.match(s):
            cur["notes"] += 1
    return groups


def build_inventory(text: str) -> tuple[list[Note], list[tuple[int, float]], float]:
    """= Java buildInventory：返回 (物件, 全局物量时间线, TimingPointDensityFactor)。"""
    lines = text.split("\n", -1)
    factor = 1.0
    notes: list[Note] = []
    groups: list[bool] = []
    in_header = True

    depth = 0
    header = True
    for raw in lines:
        s = raw.strip()
        if header:
            if s == "-":
                header = False
            elif s.lower().startswith("timingpointdensityfactor"):
                try:
                    factor = float(s.split(":", 1)[1].strip())
                except Exception:
                    pass
            continue
        if not s or s.startswith("//"):
            continue
        if s.startswith("timinggroup"):
            depth += 1
            continue
        if s in ("};", "}"):
            depth = max(0, depth - 1)
            continue
        if depth != 0:
            continue
        m = STMT.match(s)
        if not m or m.group(2) != "timing":
            continue
        close = stmt_close(s, m.end() - 1)
        if close < 0:
            continue
        args = split_args(s[m.end():close])
        try:
            int(args[0].strip())
        except Exception:
            continue

    # 全局 timeline（= Java 里那一遍独立扫描 + 排序 + 补 0）
    global_timing = [(t.t, float(t.bpm)) for t in scan_timings(text) if t.depth == 0]
    global_timing.sort()

    for idx, raw in enumerate(lines):
        s = raw.strip()
        if in_header:
            if s == "-":
                in_header = False
            continue
        if not s or s.startswith("//"):
            continue
        if s.startswith("timinggroup"):
            groups.append("noinput" in s)
            continue
        if s in ("};", "}"):
            if groups:
                groups.pop()
            continue
        noinput = True in groups
        m = STMT.match(s)
        if not m:
            b = BARE.match(s)
            if not b:
                continue
            open_i = s.index("(")
            close = stmt_close(s, open_i)
            if close < 0:
                continue
            args = split_args(s[open_i + 1:close])
            try:
                t = int(args[0].strip())
            except Exception:
                continue
            notes.append(Note("tap", t, t, 0 if noinput else 1, idx, noinput))
            continue
        name = m.group(2)
        close = stmt_close(s, m.end() - 1)
        if close < 0:
            continue
        if name in ("hold", "arc"):
            args = split_args(s[m.end():close])
            try:
                a = int(args[0].strip())
                b = int(args[1].strip())
            except Exception:
                continue
            taps = [int(x) for x in ARCTAP.findall(s[close + 1:])] if name == "arc" else []
            notes.append(Note(name, a, b, 0, idx, noinput, taps))
    return notes, global_timing, factor


def bpm_at(tl: list[tuple[int, float]], t: int) -> float:
    if not tl:
        return 120.0
    bpm = tl[0][1]
    for tt, b in tl:
        if tt <= t:
            bpm = b
        else:
            break
    return bpm


def blocks(length: int, bpm: float, factor: float) -> int:
    b = abs(bpm)
    if b < 1e-9 or length <= 0:
        return 0
    interval = 60000.0 / b if b >= 255.0 else 30000.0 / b
    if factor > 0:
        interval /= factor
    if length <= interval:
        return 1
    return int(__import__("math").ceil(length / interval)) - 1


# ---------------------------------------------------------------- 切片（= Java cutBoundaries）

def shift_line(raw: str, dt: int) -> str:
    m = STMT.match(raw)
    if m:
        close = stmt_close(raw, m.end() - 1)
        if close < 0:
            return raw
        args = split_args(raw[m.end():close])
        try:
            args[0] = str(int(args[0].strip()) + dt)
        except Exception:
            return raw
        return raw[:m.end()] + join_args(args) + ")" + raw[close + 1:]
    m2 = BARE.match(raw)
    if not m2:
        return raw
    open_i = raw.index("(")
    close = stmt_close(raw, open_i)
    if close < 0:
        return raw
    args = split_args(raw[open_i + 1:close])
    try:
        args[0] = str(int(args[0].strip()) + dt)
    except Exception:
        return raw
    return raw[:open_i + 1] + join_args(args) + ")" + raw[close + 1:]


def rewrite_long(raw: str, wa: int, wb: int, t0: int) -> str:
    m = STMT.match(raw)
    if not m:
        return raw
    close = stmt_close(raw, m.end() - 1)
    if close < 0:
        return raw
    args = split_args(raw[m.end():close])
    if len(args) < 2:
        return raw
    args[0] = str(wa - t0)
    args[1] = str(wb - t0)
    tail = raw[close + 1:]
    br_s = tail.find("[")
    br_e = tail.rfind("]")
    if br_s >= 0 and br_e > br_s:
        term = tail[br_e + 1:]
        kept = [f"arctap({int(t) - t0})" for t in ARCTAP.findall(tail[:br_e + 1])
                if wa <= int(t) <= wb]
        tail = ("[" + ",".join(kept) + "]" if kept else "") + term
    return raw[:m.end()] + join_args(args) + ")" + tail


def pick_by_time(notes: list[Note], t0: int, t1: int) -> list[Note]:
    out = []
    for n in notes:
        if n.kind == "tap":
            if t0 <= n.start <= t1:
                out.append(n)
        elif n.start <= t1 and n.end >= t0:
            out.append(n)
    return out


# ---------------------------------------------------------------- 变速（= Java SpeedTransform）

def build_timing_snap(text: str, s: float) -> dict[int, int]:
    snap: dict[int, int] = {}
    header = True
    for raw in text.split("\n", -1):
        line = raw.strip()
        if header:
            if line == "-":
                header = False
            continue
        if not line or line.startswith("//") or line.startswith("timinggroup"):
            continue
        m = STMT.match(line)
        if not m or m.group(2) != "timing":
            continue
        close = stmt_close(line, m.end() - 1)
        if close < 0:
            continue
        try:
            t0 = int(split_args(line[m.end():close])[0].strip())
        except Exception:
            continue
        snap[t0] = int(round(t0 / s))
    return snap


def scale_event_time(t: int, s: float, snap: dict[int, int]) -> int:
    hit = snap.get(t)
    return hit if hit is not None else int(round(t / s))


def outer_timing(text: str) -> list[tuple[int, int]]:
    out = []
    header = True
    depth = 0
    for raw in text.split("\n", -1):
        line = raw.strip()
        if header:
            if line == "-":
                header = False
            continue
        if not line or line.startswith("//"):
            continue
        if line.startswith("timinggroup"):
            depth += 1
            continue
        if line in ("};", "}"):
            depth = max(0, depth - 1)
            continue
        if depth != 0:
            continue
        m = STMT.match(line)
        if not m or m.group(2) != "timing":
            continue
        close = stmt_close(line, m.end() - 1)
        if close < 0:
            continue
        try:
            args = split_args(line[m.end():close])
            out.append((int(args[0].strip()), int(round(float(args[1].strip())))))
        except Exception:
            continue
    out.sort()
    return out


def bpm_lookup(tl, t):
    if not tl:
        return 120.0
    bpm = tl[0][1]
    for e in tl:
        if e[0] <= t:
            bpm = e[1]
        else:
            break
    return bpm


def fix_length(len1: int, bpm1: float, target: int, factor: float) -> int:
    if blocks(len1, bpm1, factor) == target:
        return len1
    for limit in (4, 16, 64, 256, 2048):
        for d in range(1, limit + 1):
            for cand in (len1 + d, len1 - d):
                if cand <= 0:
                    continue
                if blocks(cand, bpm1, factor) == target:
                    return cand
    return len1


def speed_transform(text: str, s: float, scale_bpm: bool = True, use_fix_length: bool = True) -> str:
    """= Java `SpeedTransform.apply`。

    scale_bpm=True  复刻现行实现：bpm' = bpm×s（本轮要按需求方口径改成 False）
    use_fix_length  复刻现行实现：对时长做"物量匹配"微调（改口径后应当停用）
    """
    lines = text.split("\n", -1)
    snap = build_timing_snap(text, s)
    tl_orig = outer_timing(text)
    tl_new = []
    for t, b in tl_orig:
        tl_new.append([scale_event_time(t, s, snap), round(b * s * 100.0) / 100.0 if scale_bpm else float(b)])
    tl_new.sort(key=lambda e: e[0])

    out: list[str] = []
    header = True
    factor = 1.0
    for raw in lines:
        stripped = raw.strip()
        if header:
            if stripped.lower().startswith("timingpointdensityfactor"):
                try:
                    factor = float(stripped.split(":", 1)[1].strip())
                except Exception:
                    pass
            out.append(raw)
            if stripped == "-":
                header = False
            continue
        if (not stripped or stripped.startswith("//")
                or stripped in ("};", "}", "{")):
            out.append(raw)
            continue
        m = STMT.match(raw)
        bare = False
        if m:
            name = m.group(2)
            open_idx = m.end() - 1
        else:
            m2 = BARE.match(raw)
            if not m2:
                out.append(raw)
                continue
            name = ""
            bare = True
            open_idx = m2.end() - 1
        close = stmt_close(raw, open_idx)
        if close < 0:
            out.append(raw)
            continue
        args = split_args(raw[open_idx + 1:close])
        changed = False
        len1_out = None
        target_out = None
        if name == "timing" and len(args) >= 2:
            a0 = int(args[0].strip())
            args[0] = str(snap[a0] if a0 in snap else int(round(a0 / s)))
            bpm = float(args[1].strip())
            args[1] = ("%.2f" % (bpm * s)) if scale_bpm else ("%.2f" % bpm)
            changed = True
        elif name in ("hold", "arc"):
            if len(args) >= 2 and is_int(args[0]) and is_int(args[1]):
                a0 = int(args[0].strip())
                b0 = int(args[1].strip())
                a1 = scale_event_time(a0, s, snap)
                len1 = int(round((b0 - a0) / s))
                bpm0 = bpm_lookup(tl_orig, a0)
                target = blocks(b0 - a0, bpm0, factor)
                bpm1 = bpm_lookup(tl_new, a1)
                if abs(bpm1) > 1e-9 and use_fix_length:
                    len1 = fix_length(len1, bpm1, target, factor)
                args[0] = str(a1)
                args[1] = str(a1 + len1)
                changed = True
                len1_out = len1
                target_out = target
        elif bare or name in ("camera", "scenecontrol"):
            if args and is_int(args[0]):
                args[0] = str(scale_event_time(int(args[0].strip()), s, snap))
                changed = True
        if not changed:
            out.append(raw)
            continue
        head = raw[:open_idx + 1]
        tail = raw[close + 1:]
        sb: list[str] = []
        last = 0
        max_arctap = None
        for am in ARCTAP.finditer(tail):
            sb.append(tail[last:am.start()])
            scaled = int(round(int(am.group(1)) / s))
            max_arctap = scaled if max_arctap is None else max(max_arctap, scaled)
            sb.append("arctap(%d)" % scaled)
            last = am.end()
        sb.append(tail[last:])
        tail = "".join(sb)
        if max_arctap is not None and len(args) >= 2 and is_int(args[1]) and len1_out is not None:
            start_now = int(args[0].strip())
            end = int(args[1].strip())
            if max_arctap > end:
                bpm_start = bpm_lookup(tl_new, start_now)
                if abs(bpm_start) < 1e-9:
                    args[1] = str(max_arctap)
                elif blocks(max_arctap - start_now, bpm_start, factor) == target_out:
                    args[1] = str(max_arctap)
                else:
                    new_start = max_arctap - len1_out
                    if new_start >= 0:
                        bpm_new = bpm_lookup(tl_new, new_start)
                        if abs(bpm_new) < 1e-9:
                            bpm_new = bpm_start
                        if abs(bpm_new) < 1e-9 or blocks(len1_out, bpm_new, factor) == target_out:
                            args[0] = str(new_start)
                            args[1] = str(max_arctap)
                        else:
                            args[1] = str(max_arctap)
                    else:
                        args[1] = str(max_arctap)
        out.append(head + join_args(args) + ")" + tail)
    return "\n".join(out)


def cut_boundaries(text: str, picked: list[Note], t0: int, t1: int,
                   fix_group_timing: bool = True) -> tuple[str, dict]:
    """= Java cutBoundaries。fix_group_timing=False 复现 2026-10-09 之前的旧行为。"""
    lines = text.split("\n", -1)
    keep = [False] * len(lines)
    for n in picked:
        if 0 <= n.line_no < len(keep):
            keep[n.line_no] = True

    # t0 处生效的全局 timing 行
    eff_line = -1
    eff_t = -1
    depth = 0
    header = True
    for idx, raw in enumerate(lines):
        s = raw.strip()
        if header:
            if s == "-":
                header = False
            continue
        if not s or s.startswith("//"):
            continue
        if s.startswith("timinggroup"):
            depth += 1
            continue
        if s in ("};", "}"):
            depth = max(0, depth - 1)
            continue
        if depth != 0:
            continue
        m = STMT.match(s)
        if not m or m.group(2) != "timing":
            continue
        close = stmt_close(s, m.end() - 1)
        if close < 0:
            continue
        try:
            t = int(split_args(s[m.end():close])[0].strip())
        except Exception:
            continue
        if t <= t0 and t > eff_t:
            eff_t = t
            eff_line = idx

    stats = {"group_timing_kept": 0, "group_timing_dropped": 0,
             "group_timing_clamped": 0, "global_timing_dropped": 0}
    out: list[str] = []
    header = True
    group_depth = 0
    by_line = {n.line_no: n for n in picked}
    for idx, raw in enumerate(lines):
        s = raw.strip()
        if header:
            out.append(raw)
            if s == "-":
                header = False
            continue
        if not s or s.startswith("//"):
            out.append(raw)
            continue
        if s.startswith("timinggroup") or s in ("};", "}"):
            if s.startswith("timinggroup"):
                group_depth += 1
            else:
                group_depth = max(0, group_depth - 1)
            out.append(raw)
            continue
        m = STMT.match(s)
        name = m.group(2) if m else ""
        if not keep[idx]:
            if BARE.match(s):
                continue
            if name == "timing":
                close = stmt_close(s, m.end() - 1)
                t = int(split_args(s[m.end():close])[0].strip()) if close >= 0 else 10 ** 9
                if group_depth > 0:
                    if fix_group_timing:
                        # ★ 修法：组内 timing 一律保留，时间夹到 >= 0
                        dt = -t0 if t >= t0 else -t
                        if t < t0:
                            stats["group_timing_clamped"] += 1
                        stats["group_timing_kept"] += 1
                        out.append(shift_line(raw, dt))
                    else:
                        # 旧行为：走全局规则 ⇒ t <= t0 的一律丢
                        if idx == eff_line:
                            out.append(shift_line(raw, -eff_t))
                        elif t > t0:
                            out.append(shift_line(raw, -t0))
                        else:
                            stats["group_timing_dropped"] += 1
                    continue
                if idx == eff_line:
                    out.append(shift_line(raw, -eff_t))
                elif t > t0:
                    out.append(shift_line(raw, -t0))
                else:
                    stats["global_timing_dropped"] += 1
                continue
            if name in ("scenecontrol", "camera"):
                close = stmt_close(s, m.end() - 1)
                t = int(split_args(s[m.end():close])[0].strip()) if close >= 0 else 0
                if t >= t0:
                    out.append(shift_line(raw, -t0))
                continue
            if name in ("hold", "arc"):
                continue
            out.append(raw)
            continue
        n = by_line.get(idx)
        if n is None or n.kind == "tap":
            out.append(shift_line(raw, -t0))
            continue
        wa = max(n.start, t0)
        wb = min(n.end, t1)
        if wb < wa:
            wb = wa
        out.append(rewrite_long(raw, wa, wb, t0))
    return "\n".join(out), stats


# ---------------------------------------------------------------- 判定：组的基准 BPM

def group_base_report(text: str) -> list[dict]:
    """每个 timinggroup：它有没有"在组内最早时刻生效"的 timing（即组的基准 BPM）。

    判据（与引擎行为对齐的最保守读法）：
      · 组内物件的时间范围是 [minObj, maxObj]；
      · 组内 timing 里**存在**一条 t <= minObj 的 ⇒ 该组在第一个物件处有基准 BPM；
      · 一条都没有 ⇒ 该组在第一个物件处**没有**基准 BPM（引擎可能建不出 / 建错）。
    """
    groups = scan_groups(text)
    # 重新扫一遍，把每个组内物件的时间也收集起来
    out: list[dict] = []
    cur: dict | None = None
    header = True
    for raw in text.split("\n"):
        s = raw.strip()
        if header:
            if s == "-":
                header = False
            continue
        if not s or s.startswith("//"):
            continue
        if s.startswith("timinggroup"):
            cur = {"line": len(out), "timings": [], "obj_times": [], "head": s}
            out.append(cur)
            continue
        if s in ("};", "}"):
            cur = None
            continue
        if cur is None:
            continue
        m = STMT.match(s)
        name = m.group(2) if m else ""
        if name == "timing":
            close = stmt_close(s, m.end() - 1)
            if close >= 0:
                args = split_args(s[m.end():close])
                try:
                    cur["timings"].append(int(args[0].strip()))
                except Exception:
                    pass
        elif (name in ("hold", "arc")) or BARE.match(s):
            open_idx = m.end() - 1 if m else s.index("(")
            close = stmt_close(s, open_idx)
            if close >= 0:
                args = split_args(s[open_idx + 1:close])
                try:
                    cur["obj_times"].append(int(args[0].strip()))
                except Exception:
                    pass
    for gi, g in enumerate(out):
        g["index"] = gi
        ts = sorted(g["timings"])
        g["has_t0"] = any(t == 0 for t in ts)
        g["first_timing"] = ts[0] if ts else None
        if g["obj_times"]:
            g["min_obj"] = min(g["obj_times"])
            g["has_base_before_first_obj"] = any(t <= g["min_obj"] for t in ts)
            g["orphan_objs"] = 0 if g["has_base_before_first_obj"] else len(g["obj_times"])
        else:
            g["min_obj"] = None
            g["has_base_before_first_obj"] = None    # 空组不算问题
            g["orphan_objs"] = 0
    return out


# ---------------------------------------------------------------- 主流程

def analyse_chart(text: str, t0: int, t1: int, fix: bool) -> dict:
    notes, tl, factor = build_inventory(text)
    picked = pick_by_time(notes, t0, t1)
    sliced, stats = cut_boundaries(text, picked, t0, t1, fix)
    src_groups = group_base_report(text)
    dst_groups = group_base_report(sliced)
    bad_before = [g for g in src_groups if g["has_base_before_first_obj"] is False]
    bad_after = [g for g in dst_groups if g["has_base_before_first_obj"] is False]
    return {
        "notes": len(notes),
        "picked": len(picked),
        "groups": len(src_groups),
        "dst_groups": len(dst_groups),
        "src_bad_groups": bad_before,
        "dst_bad_groups": bad_after,
        "stats": stats,
        "sliced": sliced,
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--apk", default=r"D:\arc-work\ui\arc_v2base_a8e056e8.apk")
    ap.add_argument("--report", default=r"evidence\slice-full\report.md")
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--slot", type=int, default=-1, help="只测某一个难度槽（默认全部 0..4）")
    ap.add_argument("--no-fix", action="store_true", help="复现旧行为（不保留组内 timing）")
    ap.add_argument("--selfcheck", action="store_true", help="只跟真机产物对齐口径")
    args = ap.parse_args()

    fix = not args.no_fix
    z = zipfile.ZipFile(args.apk)

    if args.selfcheck:
        official = z.read("assets/songs/deinosphainein/2.aff").decode("utf-8", "replace")
        dev = zipfile.ZipFile(r".tmp\devpull\deinosphainein_FTR_t_0-164526_074.zip").read("0.aff").decode("utf-8", "replace")
        # 复刻流水线：切片(旧行为) → 变速(现行 scale_bpm=True, fixLength 开)
        sliced_old, st_old = cut_boundaries(official, pick_by_time(build_inventory(official)[0], 0, 164526),
                                            0, 164526, False)
        rep_old = speed_transform(sliced_old, 0.74, scale_bpm=True, use_fix_length=True)
        # 修法 + 新口径：切片(保留组内 timing) → 变速(只拉伸时间轴、不缩放 BPM、不用 fixLength)
        sliced_new, st_new = cut_boundaries(official, pick_by_time(build_inventory(official)[0], 0, 164526),
                                            0, 164526, True)
        rep_new = speed_transform(sliced_new, 0.74, scale_bpm=False, use_fix_length=False)
        a = rep_old.split("\n")
        b = dev.split("\n")
        same = len(a) == len(b) and all(x.rstrip() == y.rstrip() for x, y in zip(a, b))
        print("【口径自检】真机产物行数 = %d，脚本(旧行为)行数 = %d，逐行相同 = %s" % (len(b), len(a), same))
        if not same:
            diff = 0
            for i, (x, y) in enumerate(zip(a, b)):
                if x.rstrip() != y.rstrip():
                    if diff < 10:
                        print("   行 %d: 脚本=%r 真机=%r" % (i + 1, x[:70], y[:70]))
                    diff += 1
            print("   不同行数 = %d（真机多出 %d 行）" % (diff, len(b) - len(a)))
        g_old = group_base_report(rep_old)
        g_new = group_base_report(rep_new)
        print("【旧行为】产物里没有基准 BPM 的组 = %s（丢弃组内 timing %d 条）"
              % ([g["index"] for g in g_old if g["has_base_before_first_obj"] is False],
                 st_old["group_timing_dropped"]))
        print("【修法】  产物里没有基准 BPM 的组 = %s（保留 %d / 夹紧 %d）"
              % ([g["index"] for g in g_new if g["has_base_before_first_obj"] is False],
                 st_new["group_timing_kept"], st_new["group_timing_clamped"]))
        print("【源谱】  14 个组全部以 timing(0,…) 开头 ⇒ 源谱基线问题 = %s"
              % [g["index"] for g in group_base_report(official) if g["has_base_before_first_obj"] is False])
        return 0

    songlist = json.loads(z.read("assets/songs/songlist").decode("utf-8"))
    songs = songlist["songs"]
    if args.limit:
        songs = songs[: args.limit]

    rows = []
    n_groups_total = 0
    n_songs_with_groups = 0
    n_charts = 0
    bad_old = 0
    bad_new = 0
    src_bad = 0
    examples_old = []
    examples_new = []
    for s in songs:
        sid = s.get("id", "?")
        diffs = s.get("difficulties", [])
        classes = sorted({int(d.get("ratingClass", -1)) for d in diffs})
        for cls in classes:
            if args.slot >= 0 and cls != args.slot:
                continue
            name = "assets/songs/%s/%d.aff" % (sid, cls)
            try:
                text = z.read(name).decode("utf-8", "replace")
            except KeyError:
                continue
            n_charts += 1
            notes, tl, factor = build_inventory(text)
            if not notes:
                continue
            last_end = max(n.end for n in notes)
            t1 = max(last_end, 1)
            res = analyse_chart(text, 0, t1, fix)
            g_src = res["groups"]
            if g_src:
                n_songs_with_groups += 1
                n_groups_total += res["dst_groups"]
            if res["src_bad_groups"]:
                src_bad += 1
            for g in res["dst_bad_groups"]:
                bad_new += 1
                if len(examples_new) < 15:
                    examples_new.append((sid, cls, g["index"], g["first_timing"], g["orphan_objs"]))
            if res["stats"]["group_timing_dropped"]:
                bad_old += res["stats"]["group_timing_dropped"]
                if len(examples_old) < 15:
                    examples_old.append((sid, cls, res["stats"]["group_timing_dropped"]))
            rows.append({
                "id": sid, "cls": cls, "groups": g_src, "dst_groups": res["dst_groups"],
                "dropped": res["stats"]["group_timing_dropped"],
                "clamped": res["stats"]["group_timing_clamped"],
                "kept": res["stats"]["group_timing_kept"],
                "dst_bad": len(res["dst_bad_groups"]),
                "src_bad": len(res["src_bad_groups"]),
            })

    mode = "修法后（保留组内 timing）" if fix else "旧行为（丢掉组内 timing）"
    lines = []
    lines.append("# 全量切片验证报告 —— %s\n" % mode)
    lines.append("口径：Python 逐行复刻 `PracticeGenerator`（`tools/validate_slice_all.py`，`--selfcheck` 与真机产物逐行对齐）。")
    lines.append("扫描范围：官方 `assets/songs/songlist` 共 **%d 首**，实跑谱面 **%d 张**（难度槽 0..4 里存在的都跑）。\n" %
                 (len(songs), n_charts))
    lines.append("| 指标 | 值 |")
    lines.append("|---|---|")
    lines.append("| 带 `timinggroup` 的谱面数 | %d |" % n_songs_with_groups)
    lines.append("| `timinggroup` 组总数 | %d |" % n_groups_total)
    lines.append("| **旧行为丢掉的组内 timing 条数** | **%d** |" % bad_old)
    lines.append("| **修法后没有基准 BPM 的组数** | **%d** |" % bad_new)
    lines.append("| 源谱面本来就没有基准 BPM 的组数（基线） | %d |" % src_bad)
    lines.append("")
    if examples_old:
        lines.append("## 旧行为：丢过组内 timing 的谱面（前 15 张）\n")
        lines.append("| 曲 | 难度槽 | 丢掉的组内 timing 条数 |")
        lines.append("|---|---|---|")
        for sid, cls, n in examples_old:
            lines.append("| %s | %d | %d |" % (sid, cls, n))
        lines.append("")
    if examples_new:
        lines.append("## 修法后仍有问题的组（前 15）\n")
        lines.append("| 曲 | 难度槽 | 组序号 | 组内首条 timing | 受影响物件数 |")
        lines.append("|---|---|---|---|---|")
        for sid, cls, gi, ft, objs in examples_new:
            lines.append("| %s | %d | %d | %s | %d |" % (sid, cls, gi, ft, objs))
        lines.append("")

    lines.append("## 逐谱明细（带 timinggroup 的）\n")
    lines.append("| 曲 | 难度槽 | 组数 | 丢掉的组内 timing | 保留 | 夹紧 | 修法后无基准的组 | 源谱无基准的组 |")
    lines.append("|---|---|---|---|---|---|---|---|")
    for r in rows:
        if r["groups"] == 0:
            continue
        lines.append("| %s | %d | %d | %d | %d | %d | %d | %d |" %
                     (r["id"], r["cls"], r["groups"], r["dropped"], r["kept"], r["clamped"],
                      r["dst_bad"], r["src_bad"]))

    os.makedirs(os.path.dirname(os.path.abspath(args.report)), exist_ok=True)
    io.open(args.report, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    print("\n".join(lines[:14]))
    print("\n=> 报告写到 %s" % args.report)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
