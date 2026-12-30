# -*- coding: utf-8 -*-
r"""D9 音频内容对齐：逐帧把产物音频对准"理想产物（原曲切片按同倍率直接变速）"。

对每一帧产物算对数频谱，在理想音频里找最相似的一帧，得到映射 j(i)：
  · j(i) ≈ i + β 且斜率 ≈1  ⇒ 产物确实就是"该切片、该倍率"，只有固定偏移 β；
  · 斜率 ≠1                 ⇒ 实际变速倍率与标称不符；
  · j(i) 抖动大              ⇒ 时间轴不稳（WSOLA 对齐失败/颤音）。

用法：
    python tools/d9_audio_dtw.py --zip <产物.zip> --apk <宿主 APK>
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

FPS = 50
NFFT = 2048
BANDS = 48
SLICE_RE = re.compile(r"_t_(\d+)-(\d+)_([\d.]+)$")


def feats(x: np.ndarray, rate: int) -> np.ndarray:
    """对数频带能量（帧率 FPS），行归一化后便于余弦相似度。"""
    x = np.asarray(x, dtype=np.float64).reshape(-1)
    hop = max(1, rate // FPS)
    frames = max(1, (x.size - NFFT) // hop + 1)
    freqs = np.fft.rfftfreq(NFFT, 1.0 / rate)
    edges = np.geomspace(60.0, min(12000.0, rate / 2.2), BANDS + 1)
    out = np.zeros((frames, BANDS))
    for i in range(frames):
        mag = np.abs(np.fft.rfft(x[i * hop : i * hop + NFFT] * np.hanning(NFFT)))
        for b in range(BANDS):
            sel = (freqs >= edges[b]) & (freqs < edges[b + 1])
            out[i, b] = np.log1p(mag[sel].mean() if sel.any() else 0.0)
    out -= out.mean(axis=1, keepdims=True)
    norm = np.linalg.norm(out, axis=1, keepdims=True) + 1e-9
    return out / norm


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--zip", required=True)
    ap.add_argument("--apk", required=True)
    ap.add_argument("--source-id", default=None)
    args = ap.parse_args()

    with zipfile.ZipFile(args.zip) as z:
        entry = json.loads(z.read("songlist.json").decode("utf-8"))["songs"][0]
        title = entry["title_localized"]["en"]
        dev, drate = sf.read(io.BytesIO(z.read("base.ogg")), always_2d=True)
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

    print(f"产物 {dev.shape[0]/drate:.3f} s @ {drate} Hz；理想 {ideal.size/drate:.3f} s "
          f"（切片 {start_ms}~{end_ms} ms ×{speed}）")
    P = feats(dev[:, 0], drate)
    T = feats(ideal, drate)
    print(f"特征帧：产物 {P.shape[0]}，理想 {T.shape[0]}（{FPS} 帧/秒）")

    sims = P @ T.T                      # (n_p, n_t) 余弦相似度
    best = np.argmax(sims, axis=1)
    score = sims[np.arange(P.shape[0]), best]
    ii = np.arange(P.shape[0])
    keep = score > 0.5
    slope, intercept = np.polyfit(ii[keep], best[keep], 1) if keep.sum() > 10 else (0.0, 0.0)
    resid = best[keep] - (slope * ii[keep] + intercept)
    print(f"帧映射 j(i)：斜率 {slope:.4f}（1.000 = 倍率正确）  截距 {intercept:+.1f} 帧 "
          f"= {intercept / FPS * 1000:+.0f} ms")
    print(f"相似度：中位 {np.median(score):.3f}，>0.5 的帧占 {keep.mean() * 100:.1f}%")
    print(f"残差：标准差 {resid.std():.1f} 帧 = {resid.std() / FPS * 1000:.0f} ms，"
          f"最大 {np.abs(resid).max():.0f} 帧")
    q = np.percentile(best, [0, 10, 25, 50, 75, 90, 100])
    print("j(i) 分位（帧）:", " ".join(f"{v:.0f}" for v in q))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
