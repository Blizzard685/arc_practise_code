# -*- coding: utf-8 -*-
r"""D9 音频诊断：把平板生成的减速谱音频与"原曲 / 直接变速基准"逐段对比，给出可复核的数字。

回答两个问题：
  1. 产物**音高有没有保持**：产物 f0 / 原曲同位置 f0 ≈ 1.00 ⇒ 变速不变调（WSOLA/SoundTouch 一类）；
     ≈ speed（本例 0.63）⇒ 直接变速降调（磁带式）。
  2. 产物**有没有算法杂音**：谐噪比 HNR、8 kHz 以上能量占比、谱质心，与"直接变速基准"
     （线性插值重采样，无算法失真但有插值低通）对比。

用法：
    python tools/d9_audio_probe.py --zip <产物.zip> --apk <宿主 APK>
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

APK_SONGLIST = "assets/songs/songlist"
SLICE_RE = re.compile(r"_t_(\d+)-(\d+)_([\d.]+)$")


def metrics(x: np.ndarray, rate: int) -> dict:
    """f0（自相关）、HNR（归一化自相关峰）、>8 kHz 能量占比、谱质心、RMS。"""
    x = np.asarray(x, dtype=np.float64).reshape(-1)
    x = x - x.mean()
    if x.size < 4096 or np.max(np.abs(x)) < 1e-5:
        return {"f0": 0.0, "hnr": 0.0, "hf": 0.0, "centroid": 0.0, "rms": 0.0}
    win = x[:4096] * np.hanning(4096)
    spec = np.abs(np.fft.rfft(win))
    freqs = np.fft.rfftfreq(4096, 1.0 / rate)
    total = float(np.sum(spec**2)) + 1e-12
    rms = float(np.sqrt(np.mean(win**2)))
    hf = float(np.sum(spec[freqs > 8000] ** 2) / total)
    centroid = float(np.sum(freqs * spec) / (np.sum(spec) + 1e-12))
    seg = x[:8192]
    ac = np.correlate(seg, seg, mode="full")[seg.size - 1 :]
    ac = ac / (ac[0] + 1e-12)
    lo, hi = int(rate / 1000), min(ac.size - 1, int(rate / 50))
    if hi <= lo:
        return {"f0": 0.0, "hnr": 0.0, "hf": hf, "centroid": centroid, "rms": rms}
    band = ac[lo:hi]
    k = int(np.argmax(band)) + lo
    peak = float(ac[k])
    return {"f0": rate / k, "hnr": peak, "hf": hf, "centroid": centroid, "rms": rms}


def tape(seg: np.ndarray, speed: float) -> np.ndarray:
    """直接变速（磁带式）：线性插值重采样，时长 ×1/speed、音高 ×speed。"""
    seg = np.asarray(seg, dtype=np.float64).reshape(-1)
    n_out = max(2, int(round(seg.size / speed)))
    idx = np.arange(n_out, dtype=np.float64) * speed
    i0 = np.floor(idx).astype(np.int64)
    i1 = np.minimum(i0 + 1, seg.size - 1)
    frac = idx - i0
    return (seg[i0] * (1.0 - frac) + seg[i1] * frac).astype(np.float32)


def logspec(x: np.ndarray, rate: int, f_lo: float = 50.0, f_hi: float = 12000.0,
            bins: int = 512) -> np.ndarray:
    """平均幅度谱，重采样到对数频率轴（dB）。用于估计整体频率缩放系数。"""
    x = np.asarray(x, dtype=np.float64).reshape(-1)
    nfft, hop = 4096, 2048
    frames = max(1, (x.size - nfft) // hop + 1)
    acc = np.zeros(nfft // 2 + 1)
    for i in range(frames):
        seg = x[i * hop : i * hop + nfft]
        acc += np.abs(np.fft.rfft(seg * np.hanning(nfft)))
    acc /= frames
    freqs = np.fft.rfftfreq(nfft, 1.0 / rate)
    grid = np.geomspace(f_lo, f_hi, bins)
    return np.interp(grid, freqs, 20.0 * np.log10(acc + 1e-9))


def pitch_ratio(prod: np.ndarray, src: np.ndarray, rate: int) -> tuple[float, float]:
    """用"对数频谱整体平移"估计频率缩放系数 α：产物 f ≈ 原曲 f×α。

    α≈1 ⇒ 音高保持；α≈speed ⇒ 直接变速降调。返回 (α, 相关系数)。
    """
    p = logspec(prod, rate)
    s = logspec(src, rate)
    n = p.size
    log_grid = np.log(np.geomspace(50.0, 12000.0, n))
    step = log_grid[1] - log_grid[0]
    best, best_r = 1.0, -2.0
    for alpha in np.arange(0.45, 1.8, 0.005):
        shift = np.log(alpha) / step
        idx = np.arange(n) - shift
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
    start_ms = int(m.group(1)) if m else 0
    duration = dev.shape[0] / rate
    print(f"产物: {pathlib.Path(args.zip).name}")
    print(f"      title={title!r}")
    print(f"      切片 {start_ms} ms 起，倍率 {speed}，音频 {rate} Hz {dev.shape[1]}ch "
          f"{duration:.3f} s")

    with zipfile.ZipFile(args.apk) as az:
        src_id = args.source_id
        if not src_id:
            songs = json.loads(az.read(APK_SONGLIST).decode("utf-8", "replace"))["songs"]
            base = re.split(r"_(PST|PRS|FTR|ETR|BYD)", title)[0]
            for s in songs:
                if (s.get("title_localized") or {}).get("en") == base:
                    src_id = s["id"]
                    break
        print(f"原曲 id = {src_id}")
        if not src_id:
            return 2
        src, srate = sf.read(io.BytesIO(az.read(f"assets/songs/{src_id}/base.ogg")),
                             always_2d=True)
    print(f"原曲音频 {srate} Hz，{src.shape[0]/srate:.3f} s\n")

    print("段落对比（产物 t  ↔  原曲 t*speed+切片起点  ↔  直接变速基准）")
    rows = []
    alphas = []
    for frac in (0.15, 0.35, 0.55, 0.75, 0.9):
        t_dev = duration * frac
        t_src = (start_ms + t_dev * speed * 1000.0) / 1000.0
        i_dev, i_src = int(t_dev * rate), int(t_src * srate)
        span = int(2.0 * rate)  # 2 秒长段，够做频谱统计
        if i_dev + span >= dev.shape[0] or i_src + span >= src.shape[0]:
            continue
        d_seg = dev[i_dev : i_dev + span, 0]
        s_seg = src[i_src : i_src + span, 0]
        d = metrics(d_seg[:8192], rate)
        s = metrics(s_seg[:8192], srate)
        t = metrics(tape(s_seg, speed), rate)
        alpha, r = pitch_ratio(d_seg, s_seg, rate)
        alphas.append(alpha)
        rows.append((t_dev, s, d, t, alpha, r))
        print(f"  t={t_dev:6.2f}s (原曲 {t_src:6.2f}s)  频率缩放 α={alpha:5.3f} (r={r:.3f}) | "
              f"HNR 原{s['hnr']:.2f}/产{d['hnr']:.2f}/基{t['hnr']:.2f} | "
              f">8kHz 原{s['hf']:.3f}/产{d['hf']:.3f}/基{t['hf']:.3f} | "
              f"质心 原{s['centroid']:6.0f}/产{d['centroid']:6.0f}/基{t['centroid']:6.0f}")

    if alphas:
        med = float(np.median(alphas))
        print(f"\n频率缩放 α 中位数 = {med:.3f}（1.00=变速不变调；{speed:.2f}=直接变速降调）")
        if abs(med - 1.0) < 0.06:
            verdict = "变速不变调（WSOLA 一类）"
        elif abs(med - speed) < 0.06:
            verdict = f"直接变速降调（≈{speed}）"
        else:
            verdict = "两者都不是，需查"
        print(f"判定：{verdict}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
