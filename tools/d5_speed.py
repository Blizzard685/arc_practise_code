"""D5-1 慢速谱：.aff 变速变换 + 物量守恒验证。

变换口径（见 D5D6-规格.md §1）：
    t'   = t / s                （所有绝对时刻）
    bpm' = bpm * s              （timing 第 2 参）
    beats 不变                   （timing 第 3 参）
    AudioOffset / TimingPointDensityFactor 不变（非谱面音乐时间）
    其余（坐标/颜色/缓动/轨道）不变

物量守恒：物量 = ⌈L/I⌉-1，I = 30000/|BPM|；变速后 L'=L/s、I'=I/s ⇒ L'/I' 不变。

【原谱只读】只读输入，产物另存。

用法:
    python d5_speed.py --verify            # 全量验证物量守恒
    python d5_speed.py --make --song chainia --speed 0.75
"""
from __future__ import annotations

import argparse
import math
import pathlib
import re
import sys
import zipfile

# ---------------------------------------------------------------- AFF 解析

# 带时间的语句名（实测得出，见 D5D6-规格.md §2.2）
TIME_STMT = {"hold", "arc", "camera", "scenecontrol", "timing"}
# timing 的第 2 参是 BPM
TIMING_BPM_INDEX = 1

STMT_RE = re.compile(r"^(\s*)([A-Za-z_][A-Za-z0-9_]*)(\s*)\(")
BARE_RE = re.compile(r"^(\s*)\(")
ARCTAP_RE = re.compile(r"arctap\s*\(\s*(-?\d+)\s*\)")


def split_args(s: str) -> list[str]:
    """按顶层逗号切分参数（忽略括号/方括号内部）。"""
    out, depth, cur = [], 0, []
    for ch in s:
        if ch in "([{":
            depth += 1
            cur.append(ch)
        elif ch in ")]}":
            depth -= 1
            cur.append(ch)
        elif ch == "," and depth == 0:
            out.append("".join(cur))
            cur = []
        else:
            cur.append(ch)
    out.append("".join(cur))
    return out


def stmt_close(s: str, open_idx: int) -> int:
    """返回与 open_idx 处 '(' **配对**的 ')' 下标；找不到返回 -1。

    ⚠️ 不许用 str.rfind(")")：arc 语句形如
        arc(6596,7225,...,true)[arctap(6596),arctap(6910)];
    rfind 会命中**方括号里最后一个 arctap 的**右括号，导致
      · 语句体被截断（末尾 `];` 丢失，输出行不再是合法语句）
      · arctap 时刻被当成参数、得不到缩放
    全量实测：1842 张谱里 119619 行 arc 带 arctap（1284 个文件受影响）。
    """
    depth = 0
    for i in range(open_idx, len(s)):
        ch = s[i]
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                return i
    return -1


def scale_int_ms(text: str, s: float) -> str:
    """把整数毫秒按 1/s 缩放，保持整数（四舍五入到最近整数）。"""
    v = int(text)
    return str(int(round(v / s)))


def _blocks(length: int, beat_ms: float, factor: float,
            bpm_for_cut: float | None = None) -> int:
    """按 游戏知识.md §8 算一个长物件的物量块数。

    间隔 I 取其一半（八分块），但 |BPM| >= 255 时改用四分块。

    ⚠️ cut 阈值与 I 必须由【同一个 BPM】推出，否则会与 chart_density 口径不一致
    （实测踩过：用两位小数 BPM 推 I、却用原始 BPM 判 cut，导致 hold 校正失效）。

    ⚠️ 边界口径（`L == I` 取 1 而不是 0）：
    §8 原文写「`L < I` → +1；`L ≥ I` → `⌈L/I⌉−1`」，在 `L == I` 处函数值是 0 ——
    即"恰好一个块的 hold 物量为 0"，既不连续，也与"每个 note 至少值 1"矛盾。
    实测：1842 张谱里有大量 `L == I` 的物件（blazingair/2 一个谱就 98 个：
    150 BPM、L=200ms），按字面口径变速后**无论怎么调时长都凑不出 0**
    （0 只在 `L ≤ 0` 时取得，而 I' = 30000/(150×0.75) = 266.666… 不是整数），
    即"物量守恒"在该读法下**数学上不可能**达成。
    故采用连续读法 `L ≤ I → 1`（等价于 `max(1, ⌈L/I⌉−1)`），它在两条分句各自的
    区间内取值与 §8 完全一致。**已列入待需求方确认项（D5D6-规格.md §7）。**
    """
    if not beat_ms or beat_ms <= 0:
        return 0
    b = abs(bpm_for_cut) if bpm_for_cut is not None else (60000.0 / beat_ms)
    if b <= 0:
        return 0
    I = (30000.0 / b) if b < 255.0 else (60000.0 / b)
    if factor and factor > 0:
        I = I / factor
    if length <= 0:
        return 0
    if length <= I:
        return 1
    return int(math.ceil(length / I)) - 1


def fix_length(len1: int, beat_ms1: float, factor: float,
               target: int, bpm1: float) -> tuple[int, bool]:
    """调整时长，使物量块数恰好等于 target；返回 (时长, 是否命中)。

    搜索窗口从 ±3ms 逐步扩到 ±2048ms，取**偏离最小**的可行解。

    为什么需要这么大：当 BPM 极大（官谱实测有 bpm=999999，间隔仅 0.03ms）时，
    整数毫秒根本无法表达目标块数，必须靠很长的时长才能凑出相同块数。
    优先小偏移可以保证绝大多数物件只动几毫秒 —— 相对判定窗（±100ms）无感。

    ⚠️ 已知局限：若间隔 I' < 1ms，则任意整数 L 都使 L > I'，物量恒为
    ⌈L/I'⌉-1，目标块数可能**根本无法表达**。这种情况如实返回失败，
    由调用方记录（不许假装成功）。
    """
    if _blocks(len1, beat_ms1, factor, bpm1) == target:
        return len1, True
    # 由近及远搜索：先小偏移，再逐步放宽
    for limit in (4, 16, 64, 256, 2048):
        for d in range(1, limit + 1):
            for cand in (len1 + d, len1 - d):
                if cand <= 0:
                    continue
                if _blocks(cand, beat_ms1, factor, bpm1) == target:
                    return cand, True
    return len1, False


class Stats:
    def __init__(self) -> None:
        self.lines = 0
        self.rewritten = 0
        self.unknown: dict[str, int] = {}
        self.audio_offset: str | None = None
        self.density_factor: str | None = None
        self.fixed_ok = 0
        self.fixed_fail = 0
        # A1：弧尾为容纳 arctap 而被处理的三种情形（对账/报告用）
        self.arctap_extended = 0   # 延长弧尾（块数复核通过）
        self.arctap_shifted = 0    # 整条弧平移（保块数）
        self.arctap_forced = 0     # 只能延长、块数因此变化（如实记账）


def build_bpm_timeline(text: str) -> list[tuple[int, float]]:
    """预扫全谱，取出所有 timing 点 (时刻, BPM)，供按起点查 BPM 用。

    只取 timinggroup 之外的 timing（组内 timing 只作用于组内物件，
    本验证器不把它混进全局时间线）。
    """
    out: list[tuple[int, float]] = []
    in_header = True
    depth = 0
    for raw in text.splitlines():
        line = raw.strip()
        if in_header:
            if line == "-":
                in_header = False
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
        m = STMT_RE.match(line)
        if not m or m.group(2) != "timing":
            continue
        close = stmt_close(line, m.end() - 1)
        if close < 0:
            continue
        args = split_args(line[m.end():close])
        try:
            out.append((int(args[0].strip()), float(args[1].strip())))
        except (ValueError, IndexError):
            continue
    return sorted(out)


def _bpm_lookup(tl: list[tuple[int, float]], t: int, snap=None) -> float:
    """按 <= 语义取物件起点所在段的 BPM。

    实测依据（arcahv/0.aff）：hold 起点 t=92983 与 timing 点 t=92983 重合，
    只有 <= 语义能得出与该谱自洽的物量。
    """
    if not tl:
        return 120.0
    bpm = tl[0][1]
    for (tt, bb) in tl:
        if tt <= t:
            bpm = bb
        else:
            break
    return bpm


def build_timing_snap(text: str, s: float) -> dict[int, int]:
    """建立 timing 点的"原时刻 -> 缩放后时刻"映射。

    为什么需要：实测发现物件起点**常常正好落在某个 timing 点上**
    （例：arcahv/0.aff 的 hold 起点 t=92983 与 timing 点 t=92983 重合）。
    这种重合决定了该物件用哪一段 BPM（引擎用 <= 语义，取"起点所在段"）。

    若允许事件起点与 timing 点各自独立取整，0.33ms 的舍入就可能把两者错开 1ms，
    使物件掉进上一段 BPM —— 物量随之改变（实测 arcahv 从 7 变 6）。

    所以：**凡是与 timing 点重合的起点，一律改用该 timing 点的缩放值**，
    保证"重合"这一关系在缩放后依然成立。
    """
    snap: dict[int, int] = {}
    in_header = True
    for raw in text.splitlines():
        line = raw.strip()
        if in_header:
            if line == "-":
                in_header = False
            continue
        if not line or line.startswith("//") or line.startswith("timinggroup"):
            continue
        m = STMT_RE.match(line)
        if not m or m.group(2) != "timing":
            continue
        close = stmt_close(line, m.end() - 1)
        if close < 0:
            continue
        args = split_args(line[m.end():close])
        try:
            t0 = int(args[0].strip())
        except (ValueError, IndexError):
            continue
        snap[t0] = int(round(t0 / s))
    return snap


def scale_event_time(t: int, s: float, snap: dict[int, int]) -> int:
    """缩放一个事件时刻；与 timing 点重合时优先采用其缩放值。"""
    if t in snap:
        return snap[t]
    return int(round(t / s))


def transform_aff(text: str, s: float, report: dict | None = None) -> tuple[str, Stats]:
    """把整份 .aff 按速度 s 变速（s=1.0 时原样返回）。

    两处关键处理（都是实测逼出来的）：
      1) **绑定缩放**：与 timing 点重合的事件起点改用该 timing 点的缩放值，
         避免 1ms 级舍入把"起点所在 BPM 段"挪错（见 build_timing_snap）。
      2) **物量匹配校正**：时长在其 1/s 缩放值附近 ±3ms 内微调，
         使 ceil(L/I) 与原谱完全一致。±3ms 远小于判定窗（±100ms），玩法无感知。
    """
    st = Stats()
    out_lines: list[str] = []
    in_header = True

    snap = build_timing_snap(text, s)
    tl_orig = build_bpm_timeline(text)
    # 缩放后的 BPM 时间线（用于查"新起点实际所在段"的 BPM）
    tl_new = sorted((scale_event_time(t0, s, snap), round(bpm * s, 2))
                    for (t0, bpm) in tl_orig)
    factor = 1.0
    cur_bpm_orig = 120.0
    cur_bpm_new = 120.0 * s
    fixed_ok = 0
    fixed_fail = 0

    for raw in text.splitlines():
        st.lines += 1
        stripped = raw.strip()

        if in_header:
            if stripped == "-":
                in_header = False
                out_lines.append(raw)
                continue
            # 头部：记录但不缩放
            if ":" in stripped:
                k = stripped.split(":", 1)[0].strip()
                v = stripped.split(":", 1)[1].strip()
                if k == "AudioOffset":
                    st.audio_offset = v
                elif k == "TimingPointDensityFactor":
                    st.density_factor = v
                    try:
                        factor = float(v)
                    except ValueError:
                        factor = 1.0
            out_lines.append(raw)
            continue

        if not stripped or stripped.startswith("//"):
            out_lines.append(raw)
            continue

        # timinggroup 块与其它语句统一处理（块内语句逐行处理即可）
        if stripped in ("};", "}", "{"):
            out_lines.append(raw)
            continue

        m = STMT_RE.match(raw)
        bare = False
        if m:
            name = m.group(2)
            open_idx = m.end() - 1
        else:
            m2 = BARE_RE.match(raw)
            if not m2:
                # 无法识别 —— 原样保留并计数（不许静默丢弃）
                st.unknown[stripped[:40]] = st.unknown.get(stripped[:40], 0) + 1
                out_lines.append(raw)
                continue
            name = ""
            bare = True
            open_idx = m2.end() - 1

        # 找到该语句**配对**的右括号（同一行内），确保它确实是一条完整语句
        # （必须配对：arc 的方括号 arctap 里还有括号，rfind 会取错）
        close_idx = stmt_close(raw, open_idx)
        if close_idx < 0:
            out_lines.append(raw)
            continue

        # 主体参数
        body = raw[open_idx + 1: close_idx]
        args = split_args(body)
        changed = False
        # 本次循环里 hold/arc 分支算出的量与目标块数（tail 处理要用；
        # 参数不合法时该分支会被跳过，故先置 None 以免 NameError）
        len1 = None
        target = None

        if name == "timing":
            if len(args) >= 2:
                a0 = int(args[0].strip())
                a1 = snap.get(a0, int(round(a0 / s)))
                args[0] = str(a1)
                bpm = float(args[TIMING_BPM_INDEX].strip())
                cur_bpm_orig = bpm
                cur_bpm_new = bpm * s
                # 保持两位小数（与官方写法一致）
                args[TIMING_BPM_INDEX] = "%.2f" % cur_bpm_new
                changed = True
        elif name in ("hold", "arc"):
            # 先按 1/s 缩放，再用"物量匹配"校正时长。
            # 理由：L'=round(L/s) 只保证 L'≈L/s，而 ceil(L/I) 是阶梯函数，
            # 当 L/I 逼近整数时（实测有 L/I=7.9992 与 8.0028 两种情形），
            # ±0.5ms 的舍入就足以翻转它 —— 任何"更好的舍入"都无法避免。
            # 因此直接以原谱物量为目标，在 ±3ms 内挑一个使物量相等的时长。
            if len(args) >= 2 and re.fullmatch(r"-?\d+", args[0].strip()) \
                    and re.fullmatch(r"-?\d+", args[1].strip()):
                a0 = int(args[0].strip())
                b0 = int(args[1].strip())
                # 起点用绑定缩放（与 timing 点重合时跟随该点）
                a1 = scale_event_time(a0, s, snap)
                len1 = int(round((b0 - a0) / s))
                # 原谱目标物量：BPM 取物件起点所在段（<= 语义，与引擎一致）
                bpm0_at = _bpm_lookup(tl_orig, a0, snap)
                beat0 = 60000.0 / abs(bpm0_at) if abs(bpm0_at) > 1e-9 else 0.0
                target = _blocks(b0 - a0, beat0, factor, bpm0_at)
                # 新谱实际物量：必须用【新起点实际所在段】的 BPM 算，
                # 而不是文件顺序上的"当前段" —— 1ms 的取整可能让起点掉进上一段。
                bpm1_at = _bpm_lookup(tl_new, a1, snap)
                if abs(bpm1_at) < 1e-9:
                    bpm1_at = cur_bpm_new
                if abs(bpm1_at) < 1e-9:
                    # BPM = 0 ⇒ 物量 0（游戏知识.md §8），无需校正。
                    # ⚠️ 这里**不能 continue** —— 那会跳过下面的 out_lines.append，
                    # 把整条语句从产物里弄丢（实测：ember/2 丢了 53 条 arc，
                    # 物量正好差 -53，而"守恒检查"只看到数字、看不出行没了）。
                    args[0] = str(a1)
                    args[1] = str(a1 + len1)
                    changed = True
                else:
                    beat1 = 60000.0 / abs(bpm1_at)
                    len1, ok = fix_length(len1, beat1, factor, target, bpm1_at)
                    if ok:
                        fixed_ok += 1
                    else:
                        fixed_fail += 1
                    args[0] = str(a1)
                    args[1] = str(a1 + len1)
                    changed = True
        elif name in TIME_STMT or bare:
            # 其余语句：首参是时刻（camera / scenecontrol / 裸 tap）
            for i in range(min(1, len(args))):
                a = args[i].strip()
                if re.fullmatch(r"-?\d+", a):
                    args[i] = str(scale_event_time(int(a), s, snap))
                    changed = True
        else:
            # 未在清单里的语句：若首参是整数，保守起见不擅自缩放，仅记录
            st.unknown[name] = st.unknown.get(name, 0) + 1

        # 语句尾部（配对右括号之后的一切）：可能是 `;`，也可能是
        # `[arctap(t1),arctap(t2)];`。**必须原样保留**，只把方括号里的
        # arctap 时刻按 1/s 缩放。
        #
        # ⚠️ 缩放完还要保证 arctap 落在 arc 的 [start,end] 内：弧长做过"物量匹配"
        # 微调（可能缩短几 ms），arctap 却是独立四舍五入的，于是弧尾的 arctap
        # 可能掉到终点之外。实测平板生成的谱出现 6 处（源谱 0 处），
        # 引擎遇到这种"没有载体的 arctap"会直接空指针闪退。
        # 处理：把弧的终点延长到最后一个 arctap。
        # ⚠️ 实测踩坑：早先版本只在尾部以 `[` 开头时才保留它，于是
        # `timing(...)`、`hold(...)` 这些行的 `;` 被整个吃掉 —— 产物不再是
        # 合法语句，而"物量守恒"照样通过（解析器不看分号）。见 validate_aff。
        tail = raw[close_idx + 1:]
        if tail:
            def repl(mo: re.Match) -> str:
                return "arctap(%s)" % scale_int_ms(mo.group(1), s)
            new_tail = ARCTAP_RE.sub(repl, tail)
            if new_tail != tail:
                changed = True
            suffix = new_tail
            # arctap 必须落在弧内：必要时延长弧尾到最后一个 arctap。
            #
            # ⚠️ A1 根因（2026-10-01 实测钉死）：**延长会改变物量块数**。
            # 仅当最后一个 arctap **严格晚于**弧尾时才需要延长（`>=` 语义）：
            # 若 arctap 恰好等于弧尾，延长是恒等操作，却会把 `len1+1`
            # 写进谱面 —— 实测 cyaegha/FTR 0.9×：弧 19333~19999（len 666，
            # ⌈666/166.667⌉−1 = 3）被"延长"到 20000（len 667，
            # ⌈667/166.667⌉−1 = 4）⇒ 声明 251 / 实际 252 的那 1 块。
            # 所以延长之后必须复核块数，必要时用"整条弧平移"换回来
            # （平移不改变长度 ⇒ 块数不变，且起点更早 ⇒ arctap 必然在弧内）。
            if name == "arc" and len(args) >= 2 and len1 is not None and target is not None:
                try:
                    start_now = int(args[0].strip())
                    end_now = int(args[1].strip())
                    taps = [int(mo.group(1)) for mo in ARCTAP_RE.finditer(suffix)]
                    if taps and max(taps) > end_now:
                        tap_max = max(taps)
                        # 目标：弧内必须含 arctap，且块数不变
                        cand_end = tap_max
                        cand_len = cand_end - start_now
                        tgt_now = target
                        # 用弧起点所在段的 BPM 复核块数（与 fix_length 同口径）
                        bpm_at_start = _bpm_lookup(tl_new, start_now, snap)
                        if abs(bpm_at_start) < 1e-9:
                            bpm_at_start = cur_bpm_new
                        if abs(bpm_at_start) < 1e-9:
                            # BPM=0 ⇒ 块数恒 0，延长不影响物量
                            args[1] = str(cand_end)
                            st.arctap_extended += 1
                        else:
                            beat_s = 60000.0 / abs(bpm_at_start)
                            if _blocks(cand_len, beat_s, factor, bpm_at_start) == tgt_now:
                                # 延长后块数仍然正确（罕见：延长没跨过边界）
                                args[1] = str(cand_end)
                                st.arctap_extended += 1
                            else:
                                # 延长跨过了块边界 ⇒ 放弃"延长"，改为整条弧平移：
                                # 终点锚在最后一个 arctap 上，长度维持 len1 不变。
                                new_start = tap_max - len1
                                if new_start >= 0:
                                    bpm_at_new = _bpm_lookup(tl_new, new_start, snap)
                                    if abs(bpm_at_new) < 1e-9:
                                        bpm_at_new = bpm_at_start
                                    beat_n = 60000.0 / abs(bpm_at_new)
                                    if abs(bpm_at_new) < 1e-9 or \
                                            _blocks(len1, beat_n, factor, bpm_at_new) == tgt_now:
                                        args[0] = str(new_start)
                                        args[1] = str(tap_max)
                                        st.arctap_shifted += 1
                                    else:
                                        # 平移后落进了别的 BPM 段 ⇒ 只能延长，如实记账
                                        args[1] = str(cand_end)
                                        st.arctap_forced += 1
                                else:
                                    # 平移会把起点推到负数（片段开头）⇒ 只能延长
                                    args[1] = str(cand_end)
                                    st.arctap_forced += 1
                except (ValueError, IndexError):
                    pass
        else:
            suffix = ""

        if changed:
            st.rewritten += 1
            head = raw[:open_idx + 1]
            out_lines.append(head + ",".join(a.strip() for a in args) + ")" + suffix)
        else:
            out_lines.append(raw)

    st.fixed_ok = fixed_ok
    st.fixed_fail = fixed_fail
    return "\n".join(out_lines) + "\n", st


# ---------------------------------------------------------------- 物量计算

def bpm_timeline(events: list[tuple[int, float]]) -> list[tuple[int, float]]:
    """events = [(time, bpm)] 按时间排序，返回可直接查询的时间线。"""
    ev = sorted(events)
    if not ev or ev[0][0] > 0:
        ev.insert(0, (0, ev[0][1] if ev else 120.0))
    return ev


def bpm_at(tl: list[tuple[int, float]], t: int) -> float:
    bpm = tl[0][1]
    for (tt, bb) in tl:
        if tt <= t:
            bpm = bb
        else:
            break
    return bpm


def hold_density(start: int, end: int, bpm: float, factor: float) -> int:
    """按 游戏知识.md §8 的 hold/arc 物量公式（边界口径见 _blocks 的说明）。"""
    if abs(bpm) < 1e-9:
        return 0
    b = abs(bpm)
    interval = (60000.0 / b) if b >= 255 else (30000.0 / b)
    if factor and factor > 0:
        interval = interval / factor
    L = end - start
    if L <= 0:
        return 0
    if L <= interval:
        return 1
    return int(math.ceil(L / interval)) - 1


def chart_density(text: str) -> int:
    """按 §8 口径算整谱物量。

    BPM 时间线用 build_bpm_timeline（只取 timinggroup 之外的 timing），
    保证与变换时的口径完全一致。

    §8 已写明的规则都落进来了：
      · tap / arctap 各 +1（arctap 在 arc 行末尾的方括号里，必须按配对括号取）
      · hold / arc 按起点 BPM 的判定块
      · noinput 组内所有物件物量 0
    """
    tl = bpm_timeline(build_bpm_timeline(text))
    holds: list[tuple[int, int]] = []
    arcs: list[tuple[int, int]] = []
    taps = 0
    factor = 1.0
    in_header = True
    # 每层 timinggroup 是否 noinput（§8：noinput 组内物量全 0）
    groups: list[bool] = []
    skipped_noinput = 0

    for raw in text.splitlines():
        s = raw.strip()
        if in_header:
            if s == "-":
                in_header = False
            elif s.lower().startswith("timingpointdensityfactor"):
                try:
                    factor = float(s.split(":", 1)[1].strip())
                except Exception:
                    pass
            continue
        if not s or s.startswith("//"):
            continue
        if s.startswith("timinggroup"):
            m0 = STMT_RE.match(s)
            inner = ""
            if m0:
                c0 = stmt_close(s, m0.end() - 1)
                if c0 > m0.end() - 1:
                    inner = s[m0.end():c0]
            groups.append("noinput" in [a.strip() for a in split_args(inner)])
            continue
        if s in ("};", "}"):
            if groups:
                groups.pop()
            continue
        noinput = any(groups)
        m = STMT_RE.match(s)
        if not m:
            m2 = BARE_RE.match(s)
            if m2:
                # 裸语句 = tap，物量 1；noinput 组内为 0
                if noinput:
                    skipped_noinput += 1
                else:
                    taps += 1
            continue
        name = m.group(2)
        close = stmt_close(s, m.end() - 1)
        if close < 0:
            continue
        if noinput:
            # 组内物件物量 0；仅统计，便于对账时说明
            if name in ("hold", "arc"):
                skipped_noinput += 1
            continue
        args = split_args(s[m.end():close])
        try:
            if name == "hold" and len(args) >= 2:
                holds.append((int(args[0]), int(args[1])))
            elif name == "arc" and len(args) >= 2:
                arcs.append((int(args[0]), int(args[1])))
                # arctap 各 +1（方括号里的，按配对括号之后的部分取）
                taps += len(ARCTAP_RE.findall(s[close + 1:]))
        except (ValueError, IndexError):
            continue

    total = taps
    for (a, b) in holds:
        total += hold_density(a, b, bpm_at(tl, a), factor)
    for (a, b) in arcs:
        total += hold_density(a, b, bpm_at(tl, a), factor)
    LAST_NOINPUT_SKIPPED[0] = skipped_noinput
    return total


# 上一次 chart_density 因 noinput 组跳过的物件数（对账/报告用）
LAST_NOINPUT_SKIPPED = [0]


# ---------------------------------------------------------------- 主流程

def find_apk() -> pathlib.Path:
    for root in (pathlib.Path("E:/"), pathlib.Path("D:/")):
        if not root.exists():
            continue
        try:
            for a in root.iterdir():
                if not a.is_dir():
                    continue
                try:
                    for b in a.iterdir():
                        if b.is_file() and "Arcaea-Infinity" in b.name and b.suffix.lower() == ".apk":
                            return b
                        if b.is_dir():
                            for c in b.iterdir():
                                if c.is_file() and "Arcaea-Infinity" in c.name and c.suffix.lower() == ".apk":
                                    return c
                except (PermissionError, OSError):
                    continue
        except (PermissionError, OSError):
            continue
    raise SystemExit("找不到 APK")


def validate_aff(text: str) -> list[str]:
    """结构体检：产物必须是**合法语句**，不能只看物量数字好看。

    起因（实测踩坑）：arc 行的方括号 arctap 让 rfind(")") 取错右括号，
    变速产物把行尾 `];` 丢了、arctap 也没缩放 —— 而"物量守恒"照样通过。
    所以守恒检查必须配一个结构检查。

    返回问题描述列表（空 = 通过）。
    """
    problems: list[str] = []
    in_header = True
    for i, raw in enumerate(text.splitlines(), 1):
        s = raw.strip()
        if in_header:
            if s == "-":
                in_header = False
            continue
        if not s or s.startswith("//"):
            continue
        # 块结构行不以 ';' 结尾：`timinggroup(...){` 与 `};`
        if s.startswith("timinggroup") or s in ("};", "}"):
            continue
        if s.count("(") != s.count(")"):
            problems.append("L%d 圆括号不配平: %s" % (i, s[:60]))
            continue
        if s.count("[") != s.count("]"):
            problems.append("L%d 方括号不配平: %s" % (i, s[:60]))
            continue
        if not s.endswith(";"):
            problems.append("L%d 缺行尾分号: %s" % (i, s[:60]))
            continue
        m = STMT_RE.match(s)
        if not m:
            if BARE_RE.match(s):
                continue
            problems.append("L%d 不是合法语句: %s" % (i, s[:60]))
            continue
        name = m.group(2)
        close = stmt_close(s, m.end() - 1)
        if close < 0:
            problems.append("L%d 找不到配对右括号: %s" % (i, s[:60]))
            continue
        if name in TIME_STMT or name in ("hold", "arc"):
            args = split_args(s[m.end():close])
            if args and not re.fullmatch(r"-?\d+", args[0].strip()):
                problems.append("L%d %s 首参不是整数时刻: %s"
                                % (i, name, args[0][:20]))
        if len(problems) >= 8:
            break
    return problems


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--verify", action="store_true", help="全量验证物量守恒")
    ap.add_argument("--limit", type=int, default=0, help="只处理前 N 张（0=全部）")
    ap.add_argument("--speed", type=float, default=0.75)
    args = ap.parse_args()

    apk = find_apk()
    z = zipfile.ZipFile(apk)
    affs = sorted(n for n in z.namelist()
                  if re.match(r"^assets/songs/[^/]+/[0-4]\.aff$", n))
    if args.limit:
        affs = affs[: args.limit]
    print("APK   =", apk)
    print("谱面数 =", len(affs), " 速度 =", args.speed)
    print()

    bad = []
    broken: list[tuple[str, list[str]]] = []
    unknown_agg: dict[str, int] = {}
    checked = 0
    for i, name in enumerate(affs, 1):
        text = z.read(name).decode("utf-8", "replace")
        before = chart_density(text)
        new, st = transform_aff(text, args.speed)
        after = chart_density(new)
        checked += 1
        for k, v in st.unknown.items():
            unknown_agg[k] = unknown_agg.get(k, 0) + v
        if before != after:
            bad.append((name, before, after, st.fixed_fail, st.fixed_ok))
        probs = validate_aff(new)
        # 行数守恒：产物必须一行不多一行不少（丢语句是最隐蔽的失败）
        n_in = len(text.splitlines())
        n_out = len(new.splitlines())
        if n_in != n_out:
            probs = ["行数 %d -> %d（产物丢行/多行）" % (n_in, n_out)] + probs
        if probs:
            broken.append((name, probs))
        if i % 200 == 0:
            print("  已处理 %d/%d  物量不一致 %d  结构不合法 %d"
                  % (i, len(affs), len(bad), len(broken)))

    print()
    print("=" * 60)
    print("验证结果：%d 张谱面，速度 %.2f" % (checked, args.speed))
    print("物量不一致 = %d" % len(bad))
    if bad:
        print("   %-34s %9s %9s %6s %s" % ("谱面", "原", "新", "差", "校正失败/成功"))
        for n, b, a, ff, fo in bad[:25]:
            print("   %-34s %9d %9d %+6d %d/%d" % (n, b, a, a - b, ff, fo))
    print("结构不合法 = %d" % len(broken))
    if broken:
        for n, probs in broken[:10]:
            print("   %s" % n)
            for p in probs[:3]:
                print("      %s" % p)
    if unknown_agg:
        print()
        print("未识别语句（原样保留，未缩放）：")
        for k, v in sorted(unknown_agg.items(), key=lambda x: -x[1])[:15]:
            print("   x%-6d %s" % (v, k))
    return 0 if not bad and not broken else 2


if __name__ == "__main__":
    raise SystemExit(main())
