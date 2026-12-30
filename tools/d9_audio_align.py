# -*- coding: utf-8 -*-
r"""D9 音画对齐诊断：产物 vs"理想产物（原曲切片 + 直接变速）"，量出起始偏移与漂移。

方法：两边各算 100 帧/秒 的能量包络，先在整段上找全局最佳滞后，再分 6 段各找一次滞后，
线性拟合得到漂移（ms/s）。起始偏移/漂移都为 0 才说明"音频和谱面同一条时间轴"。

用法：
    python tools/d9_audio_align.py --zip <产物.zip> --apk <宿主 APK>
"""
from __future__ import annotations

import argparse
import io
import json
import pathlib
import re
import sys
import zipfile

import numpy as np
import soundfile as sf

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

SLICE_RE = re.compile(r"_t_(\d+)-(\d+)_([\d.]+)$")


def envelope(x: np.ndarray, rate: int, fps: int = 100) -> np.ndarray:
    """短时能量包络（fps 帧/秒），做过一阶差分以突出起音。"""
    x = np.asarray(x, dtype=np.float64).reshape(-1)
    hop = max(1, rate // fps)
    n = max(1, x.size // hop)
    e = np.array([np.sqrt(np.mean(x[i * hop : (i + 1) * hop] ** 2) + 1e-12)
                  for i in range(n)])
    e = np.diff(e, prepend=e[:1])
    e -= e.mean()
    return e / (e.std() + 1e-12)


def best_lag(a: np.ndarray, b: np.ndarray, max_lag: int) -> tuple[int, float]:
    """在 ±max_lag 帧内找 a 相对 b 的最佳滞后（正数表示 a 落后 b）。"""
    best, best_r = 0, -2.0
    for lag in range(-max_lag, max_lag + 1):
        if lag >= 0:
            x, y = a[lag:], b[: a.size - lag]
        else:
            x, y = a[: a.size + lag], b[-lag:]
        if x.size < 30:
            continue
        r = float(np.dot(x, y) / x.size)
        if r > best_r:
            best, best_r = lag, r
    return best, best_r


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--zip", required=True)
    ap.add_argument("--apk", required=True)
    ap.add_argument("--source-id", default=None)
    args = ap.parse_args()

    with zipfile.ZipFile(args.zip) as z:
        entry = json.loads(z.read("songlist.json").decode("utf-8"))["songs"][0]
        title = entry["title_localized"]["en"]
        dev, rate = sf.read(io.BytesIO(z.read("base.ogg")), always_2d=True)
    m = SLICE_RE.search(title)
    speed = float(m.group(3)) if m else 1.0
    start_ms, end_ms = (int(m.group(1)), int(m.group(2))) if m else (0, 0)
    with zipfile.ZipFile(args.apk) as az:
        src_id = args.source_id
        if not src_id:
            songs = json.loads(az.read("assets/songs/songlist").decode("utf-8", "replace"))["songs"]
            base = re.split(r"_(PST|PRS|FTR|ETR|BYD)", title)[0]
            for s in songs:
                if (s.get("title_localized") or {}).get("en") == base:
                    src_id = s["id"]
                    break
        src, srate = sf.read(io.BytesIO(az.read(f"assets/songs/{src_id}/base.ogg")),
                             always_2d=True)

    a = start_ms * srate // 1000
    b = (end_ms if end_ms > 0 else src.shape[0] * 1000 // srate) * srate // 1000
    seg = src[a:b, 0].astype(np.float64)
    n_out = int(round(seg.size / speed))
    idx = np.arange(n_out, dtype=np.float64) * speed
    i0 = np.floor(idx).astype(np.int64)
    i1 = np.minimum(i0 + 1, seg.size - 1)
    fr = idx - i0
    ideal = (seg[i0] * (1 - fr) + seg[i1] * fr).astype(np.float32)

    print(f"产物 {pathlib.Path(args.zip).name}: {dev.shape[0]/rate:.3f} s @ {rate} Hz，"
          f"切片 {start_ms}~{end_ms} ms ×{speed}")
    print(f"理想 {ideal.size/rate:.3f} s（原曲切片按 {speed} 直接变速）")

    ed = envelope(dev[:, 0], rate)
    ei = envelope(ideal, rate)
    L = min(ed.size, ei.size)
    ed, ei = ed[:L], ei[:L]
    lag, r = best_lag(ed, ei, max_lag=200)  # ±2 s
    print(f"全局最佳滞后 {lag * 10} ms（正=产物落后），相关 {r:.3f}")

    print("分段滞后（每段 3 s）：")
    lags = []
    step = 300
    for k in range(0, L - step, step):
        seg_d, seg_i = ed[k : k + step], ei[k : k + step]
        seg_d = seg_d - seg_d.mean()
        seg_i = seg_i - seg_i.mean()
        lg, rr = best_lag(seg_d, seg_i, max_lag=60)
        t = (k + step / 2) / 100.0
        lags.append((t, lg * 10, rr))
        print(f"   t={t:6.2f}s  滞后 {lg * 10:+5d} ms  相关 {rr:.3f}")
    if len(lags) > 3:
        ts = np.array([x[0] for x in lags])
        ys = np.array([x[1] for x in lags], dtype=float)
        slope = float(np.polyfit(ts, ys, 1)[0])
        print(f"线性拟合漂移 = {slope:+.2f} ms/s（0 附近为正常）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
