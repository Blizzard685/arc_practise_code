"""D6-1 切片谱：按时间 / 按物量切片 + 物量精确对账。

口径（见 D5D6-规格.md §3）：
  按时间  t: 区间 [start_ms, end_ms]      —— 保留起点落在区间内的物件
  按物量  n: 区间 [start_idx, end_idx]    —— 第几个物件（1 起）
  切片后时间轴平移到 0
  片段实际物量必须【精确等于】声明值，不许四舍五入

边界规则（需求方待确认项，此处采用建议方案）：
  按物量切：天然落在物件边界
  按时间切：跨界的长物件（hold/arc）在边界处【裁剪】

【原谱只读】只读输入，产物另存。
"""
from __future__ import annotations

import argparse
import math
import pathlib
import re
import sys
import zipfile

import d5_speed as D


class Note:
    """一个物件（用于物量清单）。line_no 指向原始行，便于切片时改写。"""

    __slots__ = ("kind", "start", "end", "den", "depth", "line_no", "arctaps",
                 "noinput")

    def __init__(self, kind: str, start: int, end: int, den: int,
                 depth: int, line_no: int, arctaps: list[int] | None = None,
                 noinput: bool = False) -> None:
        self.kind = kind       # "tap" / "hold" / "arc"
        self.start = start
        self.end = end         # tap 时等于 start
        self.den = den         # 该物件贡献的物量（未裁剪）
        self.depth = depth     # timinggroup 深度
        self.line_no = line_no
        self.arctaps = arctaps or []   # arc 行方括号里的 arctap 时刻
        self.noinput = noinput         # 落在 noinput 组内（物量恒 0）


def build_inventory(text: str) -> tuple[list[Note], list[str], float, int]:
    """扫描谱面，建立逐物件物量清单。

    返回 (notes, lines, density_factor, header_end_line_index)

    口径与 d5_speed.chart_density 必须完全一致（否则"声明物量"对不上"实际物量"）：
      · tap/arctap +1（arctap 在 arc 行末尾方括号里，按**配对**右括号之后取）
      · hold/arc 按起点 BPM 判定块
      · noinput 组内物量 0
    """
    lines = text.splitlines()
    tl = D.bpm_timeline(D.build_bpm_timeline(text))
    factor = 1.0
    header_end = 0
    notes: list[Note] = []
    groups: list[bool] = []
    in_header = True

    for idx, raw in enumerate(lines):
        s = raw.strip()
        if in_header:
            if s == "-":
                in_header = False
                header_end = idx
                continue
            if s.lower().startswith("timingpointdensityfactor"):
                try:
                    factor = float(s.split(":", 1)[1].strip())
                except Exception:
                    pass
            continue
        if not s or s.startswith("//"):
            continue
        if s.startswith("timinggroup"):
            m0 = D.STMT_RE.match(s)
            inner = ""
            if m0:
                c0 = D.stmt_close(s, m0.end() - 1)
                if c0 > m0.end() - 1:
                    inner = s[m0.end():c0]
            groups.append("noinput" in [a.strip() for a in D.split_args(inner)])
            continue
        if s in ("};", "}"):
            if groups:
                groups.pop()
            continue
        noinput = any(groups)

        m = D.STMT_RE.match(s)
        if not m:
            if D.BARE_RE.match(s):
                close = D.stmt_close(s, s.find("("))
                if close < 0:
                    continue
                args = D.split_args(s[s.find("(") + 1:close])
                try:
                    t = int(args[0].strip())
                except (ValueError, IndexError):
                    continue
                # 裸语句 = tap，物量 1（noinput 组内 0）
                notes.append(Note("tap", t, t, 0 if noinput else 1, 0, idx,
                                  None, noinput))
            continue

        name = m.group(2)
        close = D.stmt_close(s, m.end() - 1)
        if close < 0:
            continue
        args = D.split_args(s[m.end():close])

        try:
            if name == "timing":
                continue
            if name in ("hold", "arc"):
                a = int(args[0].strip())
                b = int(args[1].strip())
                ats: list[int] = []
                if name == "arc":
                    for mm in D.ARCTAP_RE.finditer(s[close + 1:]):
                        ats.append(int(mm.group(1)))
                if noinput:
                    den = 0
                else:
                    den = D.hold_density(a, b, D.bpm_at(tl, a), factor) + len(ats)
                notes.append(Note(name, a, b, den, 0, idx, ats, noinput))
        except (ValueError, IndexError):
            continue

    return notes, lines, factor, header_end


def total_density(notes: list[Note]) -> int:
    return sum(n.den for n in notes)


def accumulate(notes: list[Note]) -> list[int]:
    """前缀物量：cum[i] = 前 i 个物件的物量之和（cum[0]=0）。"""
    cum = [0]
    for n in notes:
        cum.append(cum[-1] + n.den)
    return cum


def pick_by_time(notes: list[Note], t0: int, t1: int) -> list[Note]:
    """按时间切片：保留与 [t0, t1] **有交集**的物件。

    · tap：起点落在区间内
    · hold/arc：`start <= t1 and end >= t0`（跨左边界仍在持续的也算，
      规格 §3.2 要求"边界物件不能丢"；跨界部分由 §3.3 方案 A 裁剪）
    """
    out = []
    for n in notes:
        if n.kind == "tap":
            if t0 <= n.start <= t1:
                out.append(n)
        elif n.start <= t1 and n.end >= t0:
            out.append(n)
    return out


def pick_by_index(notes: list[Note], i0: int, i1: int) -> list[Note]:
    """按物量序号切片：保留第 i0..i1 个物件（1 起，含两端）。"""
    return notes[max(0, i0 - 1): i1]


def timeline_of(text: str):
    """切片对账用的 BPM 时间线（只取 timinggroup 之外，口径同 d5_speed）。"""
    return D.bpm_timeline(D.build_bpm_timeline(text))


def scaled_ms(ms: int, t0: int, speed: float) -> int:
    """与 `d5_speed.transform_aff` 写出谱面文本时**完全相同**的时间取整。"""
    if abs(speed - 1.0) < 1e-9:
        return ms - t0
    return int(round((ms - t0) / speed))


def scaled_bpm(bpm: float, speed: float) -> float:
    """与 transform_aff 一致：BPM 也乘 s（两位小数）。"""
    if abs(speed - 1.0) < 1e-9:
        return bpm
    return round(bpm * speed, 2)


def clipped_density(picked: list[Note], t0: int, t1: int, tl, factor: float,
                    speed: float = 1.0) -> int:
    """**独立复算**：把物件裁到 [t0,t1] 后按 §8 重新算物量。

    这条路径不经过生成的文本，用来与 `d5_speed.chart_density(切片文本)` 对账 ——
    两条独立路径算出同一个数，才算"声明 == 实际"。
    口径要点：
      · tap/arctap 各 +1（arctap 取裁剪窗口内的，窗口外的随裁剪一起消失）
      · hold/arc 用**裁剪后起点**所在段的 BPM（与游戏读到的谱面一致）

    ✅ A1 已解决（2026-10-01，35/35 夹具全绿）——
    根因**不在本函数**，而在 `d5_speed.transform_aff` 的"弧尾延长"：
    变速后若最后一个 arctap 被舍入到**恰好等于**弧尾，旧代码仍走"延长"分支，
    把弧尾 +1ms 写进谱面 ⇒ 长度 +1ms 让 `⌈L/I⌉−1` 跨过块边界。
    实测 cyaegha/FTR 0.9×：弧 19333~19999（len 666 ⇒ 3 块）被"延长"成 20000
    （len 667 ⇒ 4 块）⇒ 声明 251 / 实际 252 的那 1 块（全谱仅此一处）。
    修法：延长后复核块数，跨边界就改用"整条弧平移"（长度不变 ⇒ 块数不变）。
    ⇒ **声明侧（本函数）不用改，也不许再改**：它算的是对的。
    历史教训：曾试图"声明侧也先缩放再算块数"，误差从 4/35 放大到 18/35。
    `speed` 参数保留仅供 `d6_pack` 传参，本函数不使用。
    """
    total = 0
    for n in picked:
        if n.noinput:
            continue
        if n.kind == "tap":
            total += 1
            continue
        wa = max(n.start, t0)
        wb = min(n.end, t1)
        if wb < wa:
            wb = wa
        total += D.hold_density(wa, wb, D.bpm_at(tl, wa), factor)
        total += sum(1 for t in n.arctaps if wa <= t <= wb)
    return total


def cut_boundaries(text: str, picked: list[Note], t0: int, t1: int) -> tuple[str, int]:
    """按区间裁剪谱面：只保留选中物件，长物件在边界处截断，时间轴平移到 0。

    返回 (新谱面文本, 被截断的长物件数)。

    边界规则采用规格 §3.3 的建议方案 A：
      跨界的长物件（hold/arc）在边界处【裁剪】而非整条保留，
      以保证片段物量 = 声明物量（需求方硬要求"不许四舍五入"）。

    ⚠️ **BPM 结构必须跟着一起平移**（实测踩坑）：
    片段的时间轴整体 -t0，若 `timing(...)` 保持原时刻不平移，物件与 BPM 段
    的相对位置就全错了 —— 物量会变（实测 arcahv 按物量切片 529 → 539），
    游戏里听到的节奏也是错的。
    处理办法：
      · `t > t0` 的 timing 点 → 平移到 `t - t0`；
      · `t0` 处**生效**的那一条（最后一个 `t ≤ t0`，只算 timinggroup 之外）
        → 挪到 `0`（时刻不允许为负，见 `游戏知识.md` §7）；
      · 更早的 timing 点 → 丢弃（对片段无影响）。
      · `scenecontrol` / `camera` 同样平移；`t < t0` 的直接丢弃（否则会出现负时刻）。
    """
    lines = text.splitlines()
    keep_lines = {n.line_no for n in picked}
    # 物件行号 -> 该物件
    by_line = {n.line_no: n for n in picked}
    truncated = 0

    # --- 预扫：(行号 -> 是否"t0 处生效"的 timing 点)
    eff_line: int | None = None
    eff_t = -1
    group_depth = 0
    in_header2 = True
    for idx, raw in enumerate(lines):
        s = raw.strip()
        if in_header2:
            if s == "-":
                in_header2 = False
            continue
        if not s or s.startswith("//"):
            continue
        if s.startswith("timinggroup"):
            group_depth += 1
            continue
        if s in ("};", "}"):
            group_depth = max(0, group_depth - 1)
            continue
        if group_depth != 0:
            continue
        m0 = D.STMT_RE.match(s)
        if not m0 or m0.group(2) != "timing":
            continue
        c0 = D.stmt_close(s, m0.end() - 1)
        if c0 < 0:
            continue
        try:
            t = int(D.split_args(s[m0.end():c0])[0].strip())
        except (ValueError, IndexError):
            continue
        if t <= t0 and t > eff_t:
            eff_t, eff_line = t, idx

    out: list[str] = []
    in_header = True
    for idx, raw in enumerate(lines):
        s = raw.strip()
        if in_header:
            out.append(raw)
            if s == "-":
                in_header = False
            continue
        if not s or s.startswith("//"):
            out.append(raw)
            continue
        if s.startswith("timinggroup") or s in ("};", "}"):
            out.append(raw)
            continue

        if idx not in keep_lines:
            m = D.STMT_RE.match(s)
            name = m.group(2) if m else ""
            if D.BARE_RE.match(s):
                continue                     # 未选中的裸 tap -> 丢弃
            if name == "timing":
                if idx == eff_line:
                    out.append(_shift_line(raw, -eff_t))   # 挪到 0
                    continue
                t = _time_of(s, m)
                if t is not None and t > t0:
                    out.append(_shift_line(raw, -t0))
                # 更早的 timing 点：丢弃
                continue
            if name in ("scenecontrol", "camera"):
                t = _time_of(s, m)
                if t is None or t < t0:
                    continue                 # 片段之前的事件：丢弃（不能出现负时刻）
                out.append(_shift_line(raw, -t0))
                continue
            if name in ("hold", "arc"):
                continue                     # 未选中的长物件 -> 丢弃
            out.append(raw)                  # 其它（未知语句）原样保留
            continue

        n = by_line[idx]
        m = D.STMT_RE.match(raw)      # 用 raw 匹配：下标要能对回原文
        if not m or n.kind == "tap":
            # tap / 裸语句：整体平移 -t0。
            # ⚠️ 这里**只能传 -t0**：`_shift_line` 做的是"在当前时刻上再加 dt"，
            # 而当前时刻本身就等于 n.start；早先传 n.start - t0 相当于平移了两倍
            # （实测：30 秒切片里冒出 (59684,3) 这种双倍时刻的 tap，
            #  听感就是"鼓点和键对不上"）。
            out.append(_shift_line(raw, -t0, n))
            continue

        # hold / arc：裁剪到 [t0, t1] 并平移
        wa = max(n.start, t0)
        wb = min(n.end, t1)
        if wb < wa:
            wb = wa
        if n.start < t0 or n.end > t1:
            truncated += 1
        out.append(_rewrite_long(raw, m, n, wa, wb, t0))

    return "\n".join(out) + "\n", truncated


def _time_of(s: str, m) -> int | None:
    """取一条语句的首参时刻（不是整数则返回 None）。"""
    if not m:
        return None
    close = D.stmt_close(s, m.end() - 1)
    if close < 0:
        return None
    try:
        return int(D.split_args(s[m.end():close])[0].strip())
    except (ValueError, IndexError):
        return None


def _shift_line(raw: str, dt: int, n: Note | None = None) -> str:
    """平移一条以时刻为首参的语句（tap / 裸语句 / timing / scenecontrol / camera）。"""
    m = D.STMT_RE.match(raw)
    if m:
        close = D.stmt_close(raw, m.end() - 1)
        if close < 0:
            return raw
        args = D.split_args(raw[m.end():close])
        try:
            args[0] = str(int(args[0].strip()) + dt)
        except (ValueError, IndexError):
            return raw
        # raw[:m.end()] 含那个 '('；不能写成 m.end()-1，否则括号被吃掉
        return raw[:m.end()] + ",".join(a.strip() for a in args) + ")" + raw[close + 1:]
    # 裸语句 (t, lane);
    m2 = D.BARE_RE.match(raw)
    if not m2:
        return raw
    open_idx = raw.find("(")
    close = D.stmt_close(raw, open_idx)
    if close < 0:
        return raw
    args = D.split_args(raw[open_idx + 1:close])
    try:
        args[0] = str(int(args[0].strip()) + dt)
    except (ValueError, IndexError):
        return raw
    return raw[:open_idx + 1] + ",".join(a.strip() for a in args) + ")" + raw[close + 1:]


def _rewrite_long(raw: str, m: re.Match, n: Note, wa: int, wb: int, t0: int) -> str:
    """改写 hold/arc：起止裁到 [wa, wb]（原谱时刻），方括号 arctap 同步裁剪并平移。

    ⚠️ 结束时间写成 wb - t0 而不是 wb：切片后时间轴整体 -t0。
    ⚠️ 必须用配对右括号：arc 行末尾方括号里还有 arctap(...)，rfind 会取错。
    """
    open_idx = m.end() - 1
    close = D.stmt_close(raw, open_idx)
    if close < 0:
        return raw
    args = D.split_args(raw[m.end():close])
    if len(args) < 2:
        return raw
    args[0] = str(wa - t0)
    args[1] = str(wb - t0)

    suffix = raw[close + 1:]
    br_start = suffix.find("[")
    br_end = suffix.rfind("]")
    if br_start >= 0 and br_end > br_start:
        term = suffix[br_end + 1:]        # 通常是 ";"，原样保留
        kept = []
        for mm in D.ARCTAP_RE.finditer(suffix[:br_end + 1]):
            t_old = int(mm.group(1))
            if wa <= t_old <= wb:
                kept.append("arctap(%d)" % (t_old - t0))
        suffix = (("[" + ",".join(kept) + "]") if kept else "") + term
    return raw[:m.end()] + ",".join(x.strip() for x in args) + ")" + suffix


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--song", default="arcahv")
    ap.add_argument("--diff", default="2")
    ap.add_argument("--mode", choices=["t", "n"], default="t")
    ap.add_argument("--start", type=int, default=0)
    ap.add_argument("--end", type=int, default=0, help="0 = max")
    ap.add_argument("--speed", type=float, default=1.0)
    args = ap.parse_args()

    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    name = "assets/songs/%s/%s.aff" % (args.song, args.diff)
    text = z.read(name).decode("utf-8", "replace")

    notes, lines, factor, header_end = build_inventory(text)
    tl = timeline_of(text)
    total = total_density(notes)
    print("谱面 = %s" % name)
    print("物量 = %d   物件记录数 = %d   DensityFactor = %s" % (total, len(notes), factor))
    print()

    if args.mode == "t":
        t0 = args.start
        t1 = args.end if args.end > 0 else max((n.end for n in notes), default=0)
        picked = pick_by_time(notes, t0, t1)
        print("按时间切片: [%d, %d] ms" % (t0, t1))
    else:
        i0 = max(1, args.start)
        i1 = args.end if args.end > 0 else len(notes)
        picked = pick_by_index(notes, i0, i1)
        print("按物量切片: 第 %d..%d 个物件" % (i0, i1))

    print("  选中物件数 = %d" % len(picked))
    print()

    # 裁剪 + 时间轴平移，生成片段
    dt0 = min((n.start for n in picked), default=0)
    dt1 = max((n.end for n in picked), default=0)
    sliced, truncated = cut_boundaries(text, picked, dt0, dt1)

    print()
    print("=== 切片结果 ===")
    print("  区间 [%d, %d] ms  平移量 -%d" % (dt0, dt1, dt0))
    print("  选中物件 %d 个，其中边界处被裁剪的长物件 %d 个" % (len(picked), truncated))

    # 对账（核心）：声明值走"物件清单 + 裁剪"这条路径，
    # 实际值走"切片后文本"这条路径，两者必须精确相等。
    declared = clipped_density(picked, dt0, dt1, tl, factor)
    actual = D.chart_density(sliced)
    print("  声明物量 = %d  (物件清单裁剪后复算)" % declared)
    print("  实际物量 = %d  (从切片后文本复算)" % actual)
    if actual == declared:
        print("  [OK] 对账通过，误差 = 0")
    else:
        print("  [FAIL] 对账失败，差 %+d" % (actual - declared))

    # 可再变速
    if args.speed < 1.0:
        sped, st = D.transform_aff(sliced, args.speed)
        print()
        print("=== 再变速 %.2f ===" % args.speed)
        print("  物量 %d -> %d" % (D.chart_density(sliced), D.chart_density(sped)))
        print("  校正命中 %d 失败 %d" % (st.fixed_ok, st.fixed_fail))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
