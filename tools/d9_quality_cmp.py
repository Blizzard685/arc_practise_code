# -*- coding: utf-8 -*-
r"""D9 音质对比：把"我们的减速音频"和"参考视频的减速音频"各自与**自己的原速源**比，
量出算法带来的退化（谐噪比 HNR、谱质心、>8 kHz 占比、起音锐度）。

这样才能公平比较不同歌曲：
    退化量 = 减速版指标 − 原速版指标（同一首歌、同一音乐位置）
参考视频与我们的产物用同一个口径算，谁的退化小谁的算法干净。

用法：
    python tools/d9_quality_cmp.py --fast <原速.mp4> --slow <0.6倍速.mp4> \
        --apk <宿主APK> --zip <我们的产物.zip> --song clotho --ours-start 20723
"""
from __future__ import annotations

import argparse
import io
import json
import pathlib
import re
import subprocess
import sys
import zipfile

import numpy as np
import soundfile as sf

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

SLICE_RE = re.compile(r"_t_(\d+)-(\d+)_([\d.]+)$")


def decode_mp4(path: pathlib.Path, rate: int = 44100) -> np.ndarray:
    import imageio_ffmpeg
    exe = imageio_ffmpeg.get_ffmpeg_exe()
    raw = subprocess.run([exe, "-v", "error", "-i", str(path), "-vn", "-ac", "1",
                          "-ar", str(rate), "-f", "s16le", "-"],
                         capture_output=True, check=True).stdout
    return np.frombuffer(raw, dtype="<i2").astype(np.float32) / 32768.0


def metrics(x: np.ndarray, rate: int) -> dict:
    x = np.asarray(x, dtype=np.float64).reshape(-1)
    x = x - x.mean()
    if x.size < 8192 or np.max(np.abs(x)) < 1e-5:
        return {"hnr": 0.0, "centroid": 0.0, "hf": 0.0, "onset": 0.0, "rms": 0.0}
    win = x[:8192] * np.hanning(8192)
    spec = np.abs(np.fft.rfft(win))
    freqs = np.fft.rfftfreq(8192, 1.0 / rate)
    total = float(np.sum(spec**2)) + 1e-12
    seg = x[:16384]
    ac = np.correlate(seg, seg, mode="full")[seg.size - 1 :]
    ac /= (ac[0] + 1e-12)
    lo, hi = int(rate / 1000), min(ac.size - 1, int(rate / 50))
    hnr = float(np.max(ac[lo:hi])) if hi > lo else 0.0
    # 起音锐度：短时能量包络的一阶差分的最大值（越大越"脆"）
    hop = rate // 100
    e = np.array([np.sqrt(np.mean(x[i * hop : (i + 1) * hop] ** 2) + 1e-12)
                  for i in range(max(1, x.size // hop))])
    onset = float(np.max(np.diff(e))) if e.size > 2 else 0.0
    return {"hnr": hnr,
            "centroid": float(np.sum(freqs * spec) / (np.sum(spec) + 1e-12)),
            "hf": float(np.sum(spec[freqs > 8000] ** 2) / total),
            "onset": onset,
            "rms": float(np.sqrt(np.mean(win**2)))}


def sample_series(x: np.ndarray, rate: int, spans=((0.15, 2.0), (0.35, 2.0), (0.55, 2.0),
                                                   (0.75, 2.0))) -> dict:
    """在若干比例位置各取 2 秒，指标取中位，避免单点偶然。"""
    keys = ("hnr", "centroid", "hf", "onset", "rms")
    acc = {k: [] for k in keys}
    dur = x.size / rate
    for frac, span in spans:
        i = int(dur * frac * rate)
        seg = x[i : i + int(span * rate)]
        if seg.size < 8192:
            continue
        m = metrics(seg, rate)
        for k in keys:
            acc[k].append(m[k])
    return {k: (float(np.median(v)) if v else 0.0) for k, v in acc.items()}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--fast", required=True)
    ap.add_argument("--slow", required=True)
    ap.add_argument("--apk", required=True)
    ap.add_argument("--zip", required=True)
    ap.add_argument("--song", default="clotho")
    args = ap.parse_args()

    rate = 44100
    fast = decode_mp4(pathlib.Path(args.fast), rate)
    slow = decode_mp4(pathlib.Path(args.slow), rate)
    ratio = slow.size / fast.size
    speed = 1.0 / ratio
    print(f"参考视频：原速 {fast.size/rate:.3f} s，0.6 倍速 {slow.size/rate:.3f} s，"
          f"倍率 ≈ {speed:.4f}")

    m_fast = sample_series(fast, rate)
    m_slow = sample_series(slow, rate)
    print("\n参考视频（Pr/剪映/ffmpeg 那种「保持音调」减速）")
    print(f"  原速 : {fmt(m_fast)}")
    print(f"  减速 : {fmt(m_slow)}")
    print(f"  退化 : {fmt(diff(m_slow, m_fast))}")

    with zipfile.ZipFile(args.zip) as z:
        entry = json.loads(z.read("songlist.json").decode("utf-8"))["songs"][0]
        title = entry["title_localized"]["en"]
        ours, orate = sf.read(io.BytesIO(z.read("base.ogg")), always_2d=True)
    m_ = SLICE_RE.search(title)
    start_ms = int(m_.group(1)) if m_ else 0
    ospeed = float(m_.group(3)) if m_ else 1.0
    with zipfile.ZipFile(args.apk) as az:
        src, srate = sf.read(io.BytesIO(az.read(f"assets/songs/{args.song}/base.ogg")),
                             always_2d=True)
    a = int(start_ms * srate / 1000)
    b = a + int(ours.shape[0] / orate * ospeed * srate)
    m_src = sample_series(src[a:b, 0].astype(np.float64), srate)
    m_ours = sample_series(ours[:, 0].astype(np.float64), orate)
    print(f"\n我们的产物 {pathlib.Path(args.zip).name}（{title}，倍率 {ospeed}）")
    print(f"  原速源: {fmt(m_src)}")
    print(f"  减速版: {fmt(m_ours)}")
    print(f"  退化  : {fmt(diff(m_ours, m_src))}")
    print("\n口径：HNR 越大越干净；谱质心/高频占比变大说明有调制噪声；"
          "起音锐度下降说明瞬态被抹。两边的「退化」列直接可比。")
    return 0


def fmt(m: dict) -> str:
    return (f"HNR {m['hnr']:.3f}  质心 {m['centroid']:7.0f} Hz  >8kHz {m['hf']:.4f}  "
            f"起音 {m['onset']:.4f}  RMS {m['rms']:.4f}")


def diff(a: dict, b: dict) -> dict:
    return {k: a[k] - b[k] for k in a}


if __name__ == "__main__":
    raise SystemExit(main())
