# -*- coding: utf-8 -*-
r"""D9 音画同步诊断：把"谱面音符时间"和"音频起音时间"对齐，量出两者的固定偏移 δ。

做法：谱面音符时间 → 冲激串（高斯核展宽）；音频 → 谱通量起音包络（100 帧/秒）；
在 ±2 s 内找使两者相关最大的 δ（正=音符晚于音频起音）。

用它对比 **原谱+原曲** 与 **产物谱+产物曲**：两者的 δ 若一致，说明切片/变速没有破坏同步；
若有系统性差值，就是切片时音频切点没对上谱面时间轴。

用法：
    python tools/d9_sync_probe.py --apk <宿主 APK> --zip <产物.zip>
"""
from __future__ import annotations

import argparse
import io
import json
import re
import sys
import zipfile

import numpy as np
import soundfile as sf

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

FPS = 100
SLICE_RE = re.compile(r"_t_(\d+)-(\d+)_([\d.]+)$")
NOTE_RE = re.compile(r"^(?:(hold|arc|arctap)\((\d+)|\((\d+))")


def note_times(aff: str) -> list[int]:
    out = []
    body = False
    for raw in aff.splitlines():
        s = raw.strip()
        if not body:
            if s == "-":
                body = True
            continue
        m = NOTE_RE.match(s)
        if m:
            out.append(int(m.group(2) or m.group(3)))
    return sorted(out)


def onset_env(x: np.ndarray, rate: int) -> np.ndarray:
    x = np.asarray(x, dtype=np.float64).reshape(-1)
    hop = max(1, rate // FPS)
    nfft = 2048
    frames = max(1, (x.size - nfft) // hop + 1)
    prev = None
    flux = np.zeros(frames)
    for i in range(frames):
        seg = x[i * hop : i * hop + nfft]
        mag = np.abs(np.fft.rfft(seg * np.hanning(nfft)))
        if prev is not None:
            d = mag - prev
            flux[i] = np.sum(d[d > 0])
        prev = mag
    flux = np.log1p(flux)
    return (flux - flux.mean()) / (flux.std() + 1e-12)


def impulse_train(times_ms: list[int], n: int, sigma_frames: float = 2.0) -> np.ndarray:
    imp = np.zeros(n)
    for t in times_ms:
        k = int(round(t / 1000.0 * FPS))
        if 0 <= k < n:
            imp[k] += 1.0
    r = int(sigma_frames * 4)
    g = np.exp(-0.5 * (np.arange(-r, r + 1) / sigma_frames) ** 2)
    g /= g.sum()
    return np.convolve(imp, g, mode="same")


def measure(times_ms: list[int], env: np.ndarray, max_lag_ms: int = 2000) -> tuple[int, float]:
    n = env.size
    imp = impulse_train(times_ms, n)
    if imp.std() < 1e-9:
        return 0, 0.0
    imp = (imp - imp.mean()) / imp.std()
    best, best_r = 0, -2.0
    for lag in range(-max_lag_ms // 10, max_lag_ms // 10 + 1):
        if lag >= 0:
            a, b = imp[lag:], env[: n - lag]
        else:
            a, b = imp[: n + lag], env[-lag:]
        if a.size < 100:
            continue
        r = float(np.dot(a, b) / a.size)
        if r > best_r:
            best, best_r = lag, r
    return best * 10, best_r


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--apk", required=True)
    ap.add_argument("--zip", required=True)
    ap.add_argument("--source-id", default="clotho")
    ap.add_argument("--source-slot", type=int, default=2)
    args = ap.parse_args()

    with zipfile.ZipFile(args.apk) as az:
        src_aff = az.read(f"assets/songs/{args.source_id}/{args.source_slot}.aff") \
            .decode("utf-8", "replace")
        src, srate = sf.read(io.BytesIO(az.read(f"assets/songs/{args.source_id}/base.ogg")),
                             always_2d=True)
    with zipfile.ZipFile(args.zip) as z:
        dev_aff = z.read("0.aff").decode("utf-8", "replace")
        dev, drate = sf.read(io.BytesIO(z.read("base.ogg")), always_2d=True)
        entry = json.loads(z.read("songlist.json").decode("utf-8"))["songs"][0]
    title = entry["title_localized"]["en"]
    m = SLICE_RE.search(title)
    start_ms = int(m.group(1)) if m else 0
    speed = float(m.group(3)) if m else 1.0

    nt_src = note_times(src_aff)
    nt_dev = note_times(dev_aff)
    print(f"原谱音符 {len(nt_src)} 个（{min(nt_src)}~{max(nt_src)} ms），"
          f"原曲 {src.shape[0]/srate:.2f} s")
    print(f"产物音符 {len(nt_dev)} 个（{min(nt_dev)}~{max(nt_dev)} ms），"
          f"产物曲 {dev.shape[0]/drate:.2f} s，切片起点 {start_ms} ms ×{speed}")

    env_src = onset_env(src[:, 0], srate)
    env_dev = onset_env(dev[:, 0], drate)

    # 产物谱面时间轴 → 原曲音频时间轴：t_src = (start + t_dev*speed)/1000
    nt_dev_in_src = [int(start_ms + t * speed) for t in nt_dev]
    d_src, r_src = measure(nt_src, env_src)
    d_dev_mapped, r_map = measure(nt_dev_in_src, env_src)
    d_dev, r_dev = measure(nt_dev, env_dev)
    print(f"\n原谱 ⊕ 原曲      δ = {d_src:+6d} ms (相关 {r_src:.3f})")
    print(f"产物谱 → 原曲轴  δ = {d_dev_mapped:+6d} ms (相关 {r_map:.3f})")
    print(f"产物谱 ⊕ 产物曲  δ = {d_dev:+6d} ms (相关 {r_dev:.3f})")
    print(f"\n切片前/后同步差 = {d_dev_mapped - d_src:+d} ms"
          f"（应为 0 附近的常数；非 0 且等于 AudioOffset 就是切点没算 offset）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
