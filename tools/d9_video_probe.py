# -*- coding: utf-8 -*-
r"""D9 参考视频分析：量出 B 站减速视频到底做了什么效果（直接变速降调？还是变速不变调？）。

做法：用 imageio-ffmpeg 自带的 ffmpeg 把两个 mp4 的音轨解成 44.1 kHz 单声道 PCM，
然后
  · 时长比 = 时间缩放因子；
  · 对数频谱整体平移法估 α：把"减速版频谱"与"原速频谱"对齐求最佳频率缩放
    α≈时间缩放因子 ⇒ 音调跟着降（直接变速 / varispeed）；
    α≈1.00        ⇒ 音调保持（SoundTouch/相位声码器一类）。

用法：
    python tools/d9_video_probe.py <a.mp4> <b.mp4> [--ours <产物.zip>]
"""
from __future__ import annotations

import argparse
import io
import json
import pathlib
import subprocess
import sys
import zipfile

import numpy as np
import soundfile as sf

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass


def ffmpeg_exe() -> str:
    import imageio_ffmpeg
    return imageio_ffmpeg.get_ffmpeg_exe()


def decode(path: pathlib.Path, rate: int = 44100) -> np.ndarray:
    """解成单声道 float32（-1..1）。"""
    exe = ffmpeg_exe()
    cmd = [exe, "-v", "error", "-i", str(path), "-vn", "-ac", "1", "-ar", str(rate),
           "-f", "s16le", "-"]
    raw = subprocess.run(cmd, capture_output=True, check=True).stdout
    return np.frombuffer(raw, dtype="<i2").astype(np.float32) / 32768.0


def logspec(x: np.ndarray, rate: int, f_lo: float = 50.0, f_hi: float = 12000.0,
            bins: int = 512) -> np.ndarray:
    nfft, hop = 4096, 4096
    frames = max(1, (x.size - nfft) // hop + 1)
    acc = np.zeros(nfft // 2 + 1)
    for i in range(frames):
        seg = x[i * hop : i * hop + nfft]
        acc += np.abs(np.fft.rfft(seg * np.hanning(nfft)))
    acc /= frames
    freqs = np.fft.rfftfreq(nfft, 1.0 / rate)
    grid = np.geomspace(f_lo, f_hi, bins)
    return np.interp(grid, freqs, 20.0 * np.log10(acc + 1e-9))


def alpha_between(prod: np.ndarray, src: np.ndarray, rate: int) -> tuple[float, float]:
    """产物 f ≈ 原曲 f×α 的最佳 α（对数频谱平移）。"""
    p = logspec(prod, rate)
    s = logspec(src, rate)
    n = p.size
    step = np.log(np.geomspace(50.0, 12000.0, n))[1] - np.log(np.geomspace(50.0, 12000.0, n))[0]
    best, best_r = 1.0, -2.0
    for alpha in np.arange(0.3, 1.9, 0.005):
        idx = np.arange(n) - np.log(alpha) / step
        valid = (idx >= 0) & (idx <= n - 1)
        if valid.sum() < n * 0.6:
            continue
        s_shift = np.interp(idx[valid], np.arange(n), s)
        a, b = p[valid], s_shift
        if a.std() < 1e-6 or b.std() < 1e-6:
            continue
        r = float(np.corrcoef(a, b)[0, 1])
        if r > best_r:
            best, best_r = float(alpha), r
    return best, best_r


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("videos", nargs="+")
    ap.add_argument("--ours", default=None, help="我们生成的曲包 zip（可选，一起比）")
    args = ap.parse_args()

    print("ffmpeg:", ffmpeg_exe())
    rate = 44100
    audios = {}
    for v in args.videos:
        p = pathlib.Path(v)
        x = decode(p, rate)
        audios[p.name] = x
        print(f"{p.name}: {x.size/rate:.3f} s  ({x.size} 采样)  RMS "
              f"{float(np.sqrt((x**2).mean())):.4f}")

    names = list(audios)
    if len(names) >= 2:
        a, b = names[0], names[1]
        la, lb = audios[a].size / rate, audios[b].size / rate
        slow, fast = (a, b) if la > lb else (b, a)
        ratio = (audios[slow].size / audios[fast].size)
        print(f"\n时长比（{slow} / {fast}）= {ratio:.4f} ⇒ 时间缩放因子 ≈ 1/{ratio:.4f}")
        alpha, r = alpha_between(audios[slow], audios[fast], rate)
        print(f"频率缩放 α（慢/快）= {alpha:.3f} (r={r:.3f})")
        if abs(alpha - 1.0) < 0.05:
            verdict = "变速不变调（音高保持）"
        elif abs(alpha - 1.0 / ratio) < 0.05:
            verdict = "直接变速（音调跟着降，varispeed/磁带式）"
        else:
            verdict = "两者都不完全像，需要细看"
        print(f"判定：{verdict}")

    if args.ours:
        with zipfile.ZipFile(args.ours) as z:
            entry = json.loads(z.read("songlist.json").decode("utf-8"))["songs"][0]
            title = entry["title_localized"]["en"]
            ours, orate = sf.read(io.BytesIO(z.read("base.ogg")), always_2d=True)
        print(f"\n我们的产物 {pathlib.Path(args.ours).name}: {ours.shape[0]/orate:.3f} s "
              f"({title})")
        for name in names:
            if abs(audios[name].size / rate - ours.shape[0] / orate) < 3.0:
                al, rr = alpha_between(ours[:, 0].astype(np.float32), audios[name], orate)
                print(f"  我们的产物 vs {name}: α = {al:.3f} (r={rr:.3f})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
