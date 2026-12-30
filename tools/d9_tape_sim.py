# -*- coding: utf-8 -*-
r"""D9 直接变速算法离线复算：把 Java 里 renderTapeToOgg 的分窗逻辑在 PC 上照抄一遍，
与"整段一次算完"的参考实现逐帧比对。

只要两者逐帧相等，就证明分窗边界（a0 = round(pos*rate/1000)、j = i - a0、
末窗右侧夹取）没有引入接缝或长度误差 —— 上机前先把算法钉死。

用法：
    python tools/d9_tape_sim.py --apk <宿主 APK> --song clotho --start 20723 --end 58965 --speed 0.63
"""
from __future__ import annotations

import argparse
import io
import sys
import zipfile

import numpy as np
import soundfile as sf

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

WINDOW_MS = 20000


def cubic(y0: float, y1: float, y2: float, y3: float, t: float) -> float:
    return y1 + 0.5 * t * (y2 - y0 + t * (2.0 * y0 - 5.0 * y1 + 4.0 * y2 - y3
                                          + t * (3.0 * (y1 - y2) + y3 - y0)))


def reference(seg: np.ndarray, speed: float) -> np.ndarray:
    """整段一次算完：输出第 n 帧 = 源位置 n*speed 的三次插值。"""
    n_src = seg.shape[0]
    out_n = int(round(n_src / speed))
    out = np.zeros(out_n, dtype=np.float64)
    for n in range(out_n):
        a = n * speed
        i = int(np.floor(a))
        if i + 2 > n_src - 1:
            i = max(0, n_src - 3)
        jm1, j0, jp1, jp2 = max(0, i - 1), i, min(i + 1, n_src - 1), min(i + 2, n_src - 1)
        out[n] = cubic(seg[jm1], seg[j0], seg[jp1], seg[jp2], a - i)
    return out


MARGIN_MS = 4


def windowed(src_full: np.ndarray, rate: int, start_ms: int, end_ms: int,
             speed: float) -> tuple[np.ndarray, int, int]:
    """照抄 Java：按 20 s 源窗解码（前后各留 MARGIN_MS 余量给插值邻居），
    每窗只产出插值点落在本窗内的输出帧。"""
    s0 = int(round(start_ms * rate / 1000.0))
    s1 = int(round(end_ms * rate / 1000.0)) if end_ms > 0 else src_full.shape[0]
    src_frames = s1 - s0
    out_frames = int(round(src_frames / speed))
    out = np.zeros(out_frames, dtype=np.float64)
    produced = 0
    pos = start_ms
    windows = 0
    stalled = 0
    while produced < out_frames and windows < 8192:
        window_end = min(end_ms, pos + WINDOW_MS) if end_ms > 0 else pos + WINDOW_MS
        if window_end <= pos:
            break
        dec_from = max(0, pos - MARGIN_MS)
        dec_to = window_end + MARGIN_MS
        a0 = int(round(dec_from * rate / 1000.0))
        a_stop = min(src_full.shape[0], int(round(dec_to * rate / 1000.0)))
        win = src_full[a0:a_stop]
        win_frames = win.shape[0]
        if win_frames <= 0:
            break
        windows += 1
        requested = int((dec_to - dec_from) * rate / 1000)
        last = (end_ms > 0 and window_end >= end_ms) or (end_ms <= 0 and win_frames < requested - 2)
        before = produced
        while produced < out_frames:
            a = s0 + produced * speed
            i = int(np.floor(a))
            j = int(i - a0)
            if j < 0:
                break
            if j >= win_frames:
                break
            if j + 2 >= win_frames and not last:
                break
            jm1 = j - 1 if j > 0 else 0
            jp1 = min(j + 1, win_frames - 1)
            jp2 = min(j + 2, win_frames - 1)
            out[produced] = cubic(win[jm1], win[j], win[jp1], win[jp2], a - i)
            produced += 1
        if produced == before:
            stalled += 1
            if stalled > 3:
                break
        pos = window_end
    return out, produced, windows


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--apk", required=True)
    ap.add_argument("--song", default="clotho")
    ap.add_argument("--start", type=int, default=0)
    ap.add_argument("--end", type=int, default=0)
    ap.add_argument("--speed", type=float, default=0.63)
    args = ap.parse_args()

    with zipfile.ZipFile(args.apk) as az:
        src, rate = sf.read(io.BytesIO(az.read(f"assets/songs/{args.song}/base.ogg")),
                            always_2d=True)
    a = int(round(args.start * rate / 1000.0))
    b = int(round(args.end * rate / 1000.0)) if args.end > 0 else src.shape[0]
    seg = src[a:b, 0].astype(np.float64)
    print(f"源片段 {seg.shape[0]} 帧 = {seg.shape[0]/rate:.3f} s，倍率 {args.speed}，"
          f"率 {rate} Hz")

    ref = reference(seg, args.speed)
    win, produced, windows = windowed(src[:, 0].astype(np.float64), rate, args.start,
                                      args.end, args.speed)
    print(f"理想输出 {ref.shape[0]} 帧 = {ref.shape[0]/rate:.3f} s")
    print(f"分窗输出 {produced} 帧（窗数 {windows}）= {produced/rate:.3f} s")
    ok_len = produced == ref.shape[0]
    print(f"长度一致: {ok_len}")
    if ok_len:
        diff = np.abs(win - ref)
        bad = np.nonzero(diff > 1e-9)[0]
        print(f"逐帧最大差 {diff.max():.6f}（16bit 归一化），不一致帧数 {bad.size}"
              + (f"，位置 {bad[:8].tolist()}{' …' if bad.size > 8 else ''}"
                 f"（总长 {ref.shape[0]}）" if bad.size else ""))
    return 0 if ok_len else 1


if __name__ == "__main__":
    sys.exit(main())
