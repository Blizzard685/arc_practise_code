# -*- coding: utf-8 -*-
"""A7 · D6 无缝循环：3 次循环素材 + 客观接缝检测（v3 · 环差 + 电平/音色匹配）

## 这份工具的口径（C4）

"无缝循环"的可操作定义：**把这一段的末尾接到它自己的开头，接缝处不应该有
任何"这段音乐里本来不存在"的突变**。所以量的不是"接缝处有没有跳变"
（音乐自己到处都在跳，v1/v2 都栽在这里），而是：

| 指标 | 含义 | 无缝时应有的表现 |
|---|---|---|
| `Δlevel` | 尾部窗 RMS 与首部窗 RMS 之差 | 与段内随机位置的同类差**同分布** |
| `Δspec` | 尾部窗与首部窗的归一化幅度谱 L1 距离 | 与段内随机位置的同类距离**同分布** |
| `Δsample` | 接缝处相邻两样本的波形落差（咔哒声源） | 不超过段内同类差落的 p99.5 |

判定：三个指标都 ≤ `max(段内 p99.5, 段内最大)` ⇒ 客观无缝。

**v1/v2 为什么被废掉（留证，别再走一遍）**：
v1 量"接缝前后各 5ms 的 RMS 差"；v2 量"接缝处 w=46ms 的相邻 RMS 差"。
两者的负对照（接缝插 10ms 静音 / 加直流偏移）**都没被检出** ——
因为任意切割点上的音乐本身就有一个陡沿，接缝的跳变被淹没在
"音乐自己的最大跳变 0.339"（实测 sheriruth 0–30s）里。
⇒ 一个测不出人为缺陷的检测器，它的"通过"没有意义。**必须先过负对照。**

## 顺带给出的"接缝优化"信息

切割点是按毫秒选的，尾部与首部的波形相位几乎不可能刚好接上。
脚本会报告"在 ±20ms 内平移切割点能把 Δsample 降到多少"，
供面板/生成器决定要不要做微调（**默认不改产物**，只报告）。

用法：
  python tools/d6_loop_probe.py --song sheriruth --diff 2 --start 0 --end 30000
  python tools/d6_loop_probe.py --song sheriruth --diff 2 --start 0 --end 30000 --speed 0.75
"""
from __future__ import annotations

import argparse
import pathlib
import sys
import zipfile

import numpy as np

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools")

import d5_speed as D
import d6_audio as A
import d6_slice as S

WIN_MS = 50.0        # 尾部/首部比较窗
N_FFT = 2048


def _mono(x: np.ndarray) -> np.ndarray:
    return x.mean(axis=1) if x.ndim > 1 else x


def spec_norm(x: np.ndarray) -> np.ndarray:
    """归一化幅度谱（L1 归一 ⇒ 只比音色形状，不比响度）。"""
    m = _mono(x)
    if len(m) < N_FFT:
        m = np.pad(m, (0, N_FFT - len(m)))
    w = m[:N_FFT] * np.hanning(N_FFT)
    s = np.abs(np.fft.rfft(w))
    tot = s.sum()
    return s / tot if tot > 0 else s


def metrics_at(seg: np.ndarray, sr: int, cut_sample: int, win: int):
    """在"把 cut_sample 处接回开头"的假设下量三个指标。

    ⚠️ 口径修正（本轮实测踩到）：`cut_sample` 等于段长时，接缝的**回卷落差**是
    `|首样本 − 末样本|`；早先写成 `m[cut] − m[cut−1]`（本质是段内相邻样本差，
    而且 `m[cut]` 还是越界的），于是交叉淡化 1/5/8 ms 的读数会莫名变大 ——
    那是在量"淡化窗内的波形陡峭度"，不是接缝落差。
    `cut_sample < len(m)` 时仍用段内相邻差（用于"假想切在这里"的扫描）。
    """
    m = _mono(seg)
    tail = m[max(0, cut_sample - win):cut_sample]
    head = m[:win]
    if len(tail) < 8 or len(head) < 8:
        return None
    rms_t = float(np.sqrt((tail ** 2).mean()))
    rms_h = float(np.sqrt((head ** 2).mean()))
    d_spec = float(np.abs(spec_norm(tail) - spec_norm(head)).sum())
    if cut_sample >= len(m):
        # 接缝 = 段末尾接回段开头 ⇒ 回卷落差 = |首样本 − 末样本|
        step = float(abs(head[0] - m[-1]))
    else:
        step = float(abs(m[cut_sample] - m[cut_sample - 1]))
    return {"rms_tail": rms_t, "rms_head": rms_h,
            "d_level": abs(rms_t - rms_h), "d_spec": d_spec, "d_sample": step}


def baseline(seg: np.ndarray, sr: int, win: int, n: int = 4000, seed: int = 20261001):
    """段内随机位置的同类指标分布 —— "这段音乐自己的正常波动"。

    对每个随机位置 c：把 [c-win, c) 当作"尾"、[0, win) 当作"首"是不对的
    （首端固定会带来偏置）。所以基线用**段内相邻两窗**：
    [c-win, c) 与 [c, c+win) 的 level/spec 差，代表"音乐内部的正常变化幅度"。
    """
    m = _mono(seg)
    rng = np.random.default_rng(seed)
    lo, hi = win, len(m) - win
    if hi <= lo:
        return None
    idx = rng.integers(lo, hi, size=min(n, hi - lo))
    lv, sp = [], []
    for c in idx:
        a = m[c - win:c]
        b = m[c:c + win]
        lv.append(abs(float(np.sqrt((b ** 2).mean())) - float(np.sqrt((a ** 2).mean()))))
        sp.append(float(np.abs(spec_norm(a) - spec_norm(b)).sum()))
    lv = np.array(lv)
    sp = np.array(sp)
    return {
        "level": {"p50": float(np.percentile(lv, 50)), "p95": float(np.percentile(lv, 95)),
                  "p995": float(np.percentile(lv, 99.5)), "max": float(lv.max())},
        "spec": {"p50": float(np.percentile(sp, 50)), "p95": float(np.percentile(sp, 95)),
                 "p995": float(np.percentile(sp, 99.5)), "max": float(sp.max())},
        "n": int(len(lv)),
    }


def find_signal_segment(m: np.ndarray, sr: int, want_ms: int, win: int,
                        thresh: float = 0.02):
    """在整曲里找一个"首尾两端都有真实信号"的长度 want_ms 的窗口。

    为什么需要（实测踩坑）：sheriruth 的 [0, 30000) 段**开头是淡入的近静音**
    （首 50ms RMS ≈ 0.00000）⇒ "尾部接回首部"这件事根本听不出来，
    拿它判"无缝"是**无效证据**。循环练习的片段必须两端都有声音才有意义。

    返回 (start_ms, end_ms, 首窗RMS, 尾窗RMS) 或 None。
    """
    want = int(round(want_ms / 1000.0 * sr))
    if want >= len(m) - 2 * win:
        return None
    hop = max(win, int(round(0.25 * sr)))
    best = None
    for a in range(0, len(m) - want, hop):
        h = m[a:a + win]
        t = m[a + want - win:a + want]
        rh = float(np.sqrt((h ** 2).mean()))
        rt = float(np.sqrt((t ** 2).mean()))
        score = min(rh, rt)
        if best is None or score > best[0]:
            best = (score, a, rh, rt)
    if best is None or best[0] < thresh:
        return None
    _s, a, rh, rt = best
    return (int(round(a / sr * 1000)), int(round((a + want) / sr * 1000)), rh, rt)


def find_aligned_cut(seg: np.ndarray, sr: int, max_shift_ms: int = 30,
                     search_ms: int = 8) -> tuple[int, dict]:
    """找"切开后尾↔首波形落差最小"的切割点（**会改变段长**，只用于报告）。

    为什么会有落差（本轮实测发现）：切割点是按**毫秒**选的，尾部最后一个样本与
    首部第一个样本的波形相位几乎不可能刚好接上 ⇒ 循环回卷那一下是一个"阶跃"
    （咔哒声）。实测 sheriruth [99000,129000)：Δsample = 0.52858，
    而段内相邻样本落差的 p99.5 只有 0.39996 ⇒ 接缝比音乐自己的最陡沿还陡。

    ⚠️ 但它**会改变段长**（音频与谱面差 d 毫秒、连续循环每圈累积漂移），
    所以只用来报告/参考；正式修法用 `loop_crossfade()`（保长度）。

    做法：在 `cut ± max_shift_ms` 内逐样本搜索使"尾部末样本 → 首部首样本"
    落差最小的点。返回 (最优切割样本下标, 评估字典)。
    """
    m = _mono(seg)
    mono_seg = m
    base = int(round(search_ms / 1000.0 * sr))
    span = int(round(max_shift_ms / 1000.0 * sr))
    head = mono_seg[0]
    best = None
    for d in range(-span, span + 1):
        c = len(mono_seg) + d
        if c <= 0 or c > len(mono_seg):
            continue
        step = abs(head - mono_seg[c - 1])
        # 优先整体更靠后（少砍音频），同分时取落差更小
        key = (round(step, 6), -c)
        if best is None or key < best[0]:
            best = (key, c, float(step))
    _k, c, step = best
    return c, {"cut": c, "shift_samples": c - len(mono_seg),
               "shift_ms": (c - len(mono_seg)) / sr * 1000.0, "step": step}


def loop_crossfade(seg: np.ndarray, sr: int, ms: float = 3.0) -> np.ndarray:
    """**保长度**的循环接缝平滑：把末尾 ms 毫秒与开头 ms 毫秒交叉淡化。

    为什么用这个而不是"平移切割点"（C4，两条实测理由）：

    1. **段长必须严格保持不变**。平移切割点会让音频长度与谱面 span 差 d 毫秒
       （`D5D6-实测记录.md` §2.3 定的"音频长度 == 谱面长度"被破坏），
       而且连续循环时**每一圈都累积 d 的漂移**，练习场景循环几十次就明显偏了。
       交叉淡化：`新尾[i] = 尾[i]·(1−w) + 首[i]·w`，**长度一个采样都不变**。
    2. **不需要动谱面**。切割点一变，谱面平移量、t0 处生效的 timing 点、
       边界裁剪切点全都要跟着重算并重跑物量对账；交叉淡化只动音频。

    代价（如实说）：末尾 ms 毫秒内的**原始波形**被改变（与开头那段叠加），
    3 ms 对音乐几乎无感，但严格来说那 3 ms 不再是原曲 —— 属于取舍，写在这里备查。
    """
    n = int(round(ms / 1000.0 * sr))
    if n <= 1 or n * 2 >= len(seg):
        return seg
    out = seg.copy()
    head = seg[:n].astype(np.float64)
    # ⚠️ 用 (n−1) 而不是 n 做分母：这样 w 的第 0 项 = 0、第 n−1 项 = **严格 1.0**，
    # 于是 `out[-1]` 恒等于 `seg[0]`，接缝回卷落差**恰好为 0**。
    # 实测踩过：用 linspace(0,1,n) 时末样本的真值虽然也是 head，但整体
    # 混合权重被压扁一档（首样本残留在末尾），Δsample 反而变大。
    w = (np.arange(n, dtype=np.float64) / float(n - 1)).reshape(-1, 1)
    tail = seg[len(seg) - n:].astype(np.float64)
    out[len(seg) - n:] = (tail * (1.0 - w) + head * w).astype(seg.dtype)
    # 收尾钉死（消除 float32 往返的最后一比特误差）
    out[-1] = seg[0]
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--song", default="sheriruth")
    ap.add_argument("--diff", type=int, default=2)
    ap.add_argument("--start", type=int, default=0)
    ap.add_argument("--end", type=int, default=30000)
    ap.add_argument("--speed", type=float, default=1.0)
    ap.add_argument("--times", type=int, default=3)
    ap.add_argument("--out-dir", default=r"D:\arc-work\d6\loop")
    ap.add_argument("--auto-seg", action="store_true",
                    help="自动在整曲里找一段'首尾两端都有信号'的窗口（避免近静音的无效证据）")
    args = ap.parse_args()

    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    aff = z.read("assets/songs/%s/%d.aff" % (args.song, args.diff)).decode("utf-8", "replace")

    # ---------------- 自动选段（可选）：整曲里找首尾都有信号的窗口
    if args.auto_seg:
        ogg0 = z.read("assets/songs/%s/base.ogg" % args.song)
        x0, sr0 = A.decode(ogg0)
        win0 = int(round(WIN_MS / 1000.0 * sr0))
        got = find_signal_segment(_mono(x0), sr0, args.end - args.start, win0)
        if got is None:
            print("自动选段失败：整曲里找不到首尾都有信号的 %.1f s 窗口"
                  % ((args.end - args.start) / 1000.0))
            return 2
        args.start, args.end, rh, rt = got
        print("自动选段 ⇒ [%d, %d) ms（首窗 RMS %.5f / 尾窗 RMS %.5f）\n"
              % (args.start, args.end, rh, rt))

    # ---------------- 谱面侧
    notes, _l, factor, _he = S.build_inventory(aff)
    picked = S.pick_by_time(notes, args.start, args.end)
    span = (args.start, args.end)
    sliced, truncated = S.cut_boundaries(aff, picked, span[0], span[1])
    sliced2, st = (D.transform_aff(sliced, args.speed)
                   if abs(args.speed - 1.0) > 1e-9 else (sliced, None))
    dens_decl = S.clipped_density(picked, span[0], span[1], S.timeline_of(aff), factor)
    dens_act = D.chart_density(sliced2)
    out_notes = [n for n in S.build_inventory(sliced2)[0] if not n.noinput]

    print("=" * 78)
    print("D6 无缝循环检测 v3（环差 + 电平/音色匹配）  %s/%d  [%d, %d) ms  速度 %.2f"
          % (args.song, args.diff, span[0], span[1], args.speed))
    print("=" * 78)
    print("谱面：物件 %d 个（边界裁剪 %d 个）  物量 声明 %d / 实际 %d  %s"
          % (len(picked), truncated, dens_decl, dens_act,
             "OK" if dens_decl == dens_act else "DIFF"))
    if st is not None:
        print("      变速校正 命中 %d / 失败 %d；弧尾 平移 %d / 延长 %d / 被迫 %d"
              % (st.fixed_ok, st.fixed_fail,
                 st.arctap_shifted, st.arctap_extended, st.arctap_forced))
    seg_ms = span[1] - span[0]
    if out_notes:
        last_end = max(n.end for n in out_notes)
        first_start = min(n.start for n in out_notes)
        print("      产物内音符：首 %d ms，末 %d ms，段长 %d ms ⇒ 首部空档 %d ms / 尾部空档 %d ms"
              % (first_start, last_end, seg_ms, first_start, seg_ms - last_end))

    # ---------------- 音频侧
    ogg = z.read("assets/songs/%s/base.ogg" % args.song)
    x, sr = A.decode(ogg)
    seg = A.trim(x, sr, span[0], span[1])
    if abs(args.speed - 1.0) > 1e-9:
        seg = A.time_stretch(seg, sr, args.speed)
    want = int(round(seg_ms / 1000.0 * sr))
    if len(seg) < want:
        seg = np.pad(seg, ((0, want - len(seg)), (0, 0)))
    elif len(seg) > want:
        seg = seg[:want]
    win = int(round(WIN_MS / 1000.0 * sr))
    print("音频：%d 采样 @ %d Hz = %.4f s（目标 %.4f s，差 %+d 采样）"
          % (len(seg), sr, len(seg) / sr, want / sr, len(seg) - want))

    base = baseline(seg, sr, win)
    if base is None:
        print("段太短，无法建立基线 —— 如实标未达成")
        return 2
    thr_lv = max(base["level"]["p995"], base["level"]["max"])
    thr_sp = max(base["spec"]["p995"], base["spec"]["max"])
    print()
    print("段内基线（%d 个随机位置，比较两个相邻 %.0f ms 窗）：" % (base["n"], WIN_MS))
    print("  电平差 Δlevel：中位 %.5f  p95 %.5f  p99.5 %.5f  最大 %.5f ⇒ 阈值 %.5f"
          % (base["level"]["p50"], base["level"]["p95"], base["level"]["p995"],
             base["level"]["max"], thr_lv))
    print("  音色距 Δspec ：中位 %.5f  p95 %.5f  p99.5 %.5f  最大 %.5f ⇒ 阈值 %.5f"
          % (base["spec"]["p50"], base["spec"]["p95"], base["spec"]["p995"],
             base["spec"]["max"], thr_sp))

    # 接缝处波形落差基线：段内所有相邻样本落差的 p99.5
    m = _mono(seg)
    step_all = np.abs(np.diff(m))
    thr_step = float(np.percentile(step_all, 99.5))
    print("  样本落差 Δsample：段内 p99.5 = %.5f  最大 = %.5f ⇒ 阈值 %.5f"
          % (thr_step, float(step_all.max()), thr_step))

    # ---------------- 判定
    print()
    print("接缝 = 段末尾接回段开头（%d 次循环里出现 %d 次）" % (args.times, args.times - 1))
    res = metrics_at(seg, sr, len(seg), win)
    checks = [
        ("Δlevel", res["d_level"], thr_lv, res["d_level"] / thr_lv if thr_lv else float("inf")),
        ("Δspec ", res["d_spec"], thr_sp, res["d_spec"] / thr_sp if thr_sp else float("inf")),
        ("Δsample", res["d_sample"], thr_step,
         res["d_sample"] / thr_step if thr_step else float("inf")),
    ]
    print("  尾部 RMS %.5f / 首部 RMS %.5f" % (res["rms_tail"], res["rms_head"]))
    for nm, v, t, ratio in checks:
        print("  %-8s = %-10.5f 阈值 %-10.5f （%.2f×）⇒ %s"
              % (nm, v, t, ratio, "OK" if v <= t else "FAIL"))
    seamless = all(v <= t for (_n, v, t, _r) in checks)

    # ---------------- 负对照（必须与"环差指标"同口径）
    print()
    print("负对照（自证检测器有效；没被检出就说明这份报告不能用来判'无缝'）：")
    g = int(round(0.010 * sr))
    ctl = []
    # ① 尾部窗内加电平跳变：把最后 10ms 乘 0.25（同一位置突然变轻）
    a1 = seg.copy()
    a1[-g:] = a1[-g:] * 0.25
    ctl.append(("尾部最后 10ms 变轻 12dB", metrics_at(a1, sr, len(a1), win)))
    # ② 尾部加直流偏移（咔哒）
    a2 = seg.copy()
    a2[-g:] = a2[-g:] + 0.05
    ctl.append(("尾部最后 10ms 加 0.05 直流", metrics_at(a2, sr, len(a2), win)))
    # ③ 后半段整体降 6dB（应被 Δlevel 抓到；若整段本来就静音则抓不到——如实标注）
    a3 = seg.copy()
    a3[len(a3) // 2:] = a3[len(a3) // 2:] * 0.5
    ctl.append(("后半段整体降 6dB", metrics_at(a3, sr, len(a3), win)))
    # ④ 尾部换成首部（人为造一个"完美"接缝，应通过 —— 反向对照）
    perfect = np.concatenate([seg[:-win], seg[:win]])
    ctl.append(("尾部换成首部（人为完美接缝）", metrics_at(perfect, sr, len(perfect), win)))
    ctl_ok = True
    for nm, r in ctl:
        caught = (r["d_level"] > thr_lv) or (r["d_spec"] > thr_sp) or (r["d_sample"] > thr_step)
        print("  · %-24s Δlevel %.5f（%.2f×） Δspec %.5f（%.2f×） Δsample %.5f（%.2f×） ⇒ %s"
              % (nm, r["d_level"], r["d_level"] / thr_lv if thr_lv else 0,
                 r["d_spec"], r["d_spec"] / thr_sp if thr_sp else 0,
                 r["d_sample"], r["d_sample"] / thr_step if thr_step else 0,
                 "被检出 ✅" if caught else "未被检出"))
        # 前三条是"必须被检出"的负对照；第四条是反向对照（人为完美接缝，应通过）
        if "人为完美" not in nm:
            ctl_ok = ctl_ok and caught

    # ---------------- 推荐修法：保长度的交叉淡化（不动切割点、不动谱面）
    print()
    print("推荐修法（保长度）：末尾与开头交叉淡化")
    print("  理由：平移切割点会让音频与谱面差 d 毫秒且**连续循环每圈累积漂移**；")
    print("        交叉淡化一个采样都不改长度，也不用动谱面。")
    best_cf = None
    for cf_ms in (1.0, 2.0, 3.0, 5.0, 8.0):
        cf = loop_crossfade(seg, sr, cf_ms)
        r = metrics_at(cf, sr, len(cf), win)
        okc = (r["d_level"] <= thr_lv and r["d_spec"] <= thr_sp and r["d_sample"] <= thr_step)
        print("  %4.1f ms：Δlevel %.5f（%.2f×） Δspec %.5f（%.2f×） Δsample %.5f（%.2f×） ⇒ %s"
              % (cf_ms, r["d_level"], r["d_level"] / thr_lv if thr_lv else 0,
                 r["d_spec"], r["d_spec"] / thr_sp if thr_sp else 0,
                 r["d_sample"], r["d_sample"] / thr_step if thr_step else 0,
                 "OK ✅" if okc else "仍超阈值"))
        if okc and best_cf is None:
            best_cf = (cf_ms, cf)
    if best_cf:
        cf_ms, cf_seg = best_cf
        print("  ⇒ 最小可用交叉淡化 = **%.1f ms**（段长 %d 采样，与原段完全相同）"
              % (cf_ms, len(cf_seg)))
    else:
        cf_seg = seg
        print("  ⇒ 1~8 ms 内都没能压到阈值以下，如实标未达成")

    # ---------------- 切割点对齐（会改变段长，仅作参考）
    print()
    cut, info = find_aligned_cut(seg, sr)
    print("参考（会改变段长，**不建议单独使用**）：切割点平移 %+.1f ms 可把 Δsample 降到 %.5f"
          % (info["shift_ms"], info["step"]))

    # ---------------- 落盘
    out_dir = pathlib.Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    tag = "%s_%d_%d-%d_%03d" % (args.song, args.diff, span[0], span[1],
                                int(round(args.speed * 100)))
    loop3 = np.concatenate([seg] * args.times, axis=0)
    loop3cf = np.concatenate([cf_seg] * args.times, axis=0)
    print()
    print("写出：")
    for nm, data in (("_seg.ogg", seg), ("_loop%d.ogg" % args.times, loop3),
                     ("_seg_cf.ogg", cf_seg), ("_loop%d_cf.ogg" % args.times, loop3cf),
                     ("_bad.ogg", a2)):
        p = out_dir / (tag + nm)
        p.write_bytes(A.encode(data, sr))
        print("  %s（%d B，%d 采样）" % (p, p.stat().st_size, len(data)))

    print()
    if not ctl_ok:
        print("结论：**检测器无效**（负对照没被检出）⇒ 本报告不能判'无缝'。退出码 3。")
        return 3
    if best_cf:
        print("结论：交叉淡化 %.1f ms 后三指标均 ≤ 段内 p99.5/最大值 ⇒ **客观无缝 ✅**"
              % best_cf[0])
        print("      对齐前 Δsample %.5f（超阈值）；交叉淡化后 %.5f。"
              % (res["d_sample"], metrics_at(cf_seg, sr, len(cf_seg), win)["d_sample"]))
        print("      代价：末尾 %.1f ms 的波形被改动（与开头叠加）；**段长与谱面完全不动**。"
              % best_cf[0])
        print("      注：这只证明「接缝不引入额外突变」；真机「循环 ≥3 次听感无缝」"
              "仍需需求方实测（C3）。")
        return 0
    print("结论：保长度修法没能压到阈值以下 ⇒ **未达成**（如实记录）。")
    return 2


if __name__ == "__main__":
    sys.exit(main())
