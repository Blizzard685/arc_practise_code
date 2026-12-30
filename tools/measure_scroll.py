# -*- coding: utf-8 -*-
"""音符下落速度的**客观测量**（从录屏里量出 px/s）。

为什么要它：A/B 对照（例如"同一张谱、只改 songlist 的 bpm_base"）不能只靠肉眼。
本工具把录屏解成灰度帧，对**相邻帧**做"竖向相位相关"，取位移中位数 ⇒ px/秒，
两张谱一比就是倍率。

用法：
    python tools/measure_scroll.py <a.mp4> [<b.mp4> ...]
    python tools/measure_scroll.py --record 10.208.106.51:37219 8 a.mp4     # 先录 8 秒
    python tools/measure_scroll.py --selftest                              # 合成视频自检

判读：
    · `px/s` 就是下落速度；两张谱的比值 = 流速倍率（例如 1.55 倍）。
    · `峰值`（相关峰 / 次峰）越接近 1 越可信；< 1.2 的帧会被丢掉。
    · `有效帧` 太少（< 20）说明录屏里音符太少或画面太糊，重录。

依赖：numpy（已装）、imageio-ffmpeg（自带 ffmpeg.exe）。
"""
from __future__ import annotations

import argparse
import os
import subprocess
import sys

import numpy as np

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

FFMPEG = None


def ffmpeg_exe() -> str:
    global FFMPEG
    if FFMPEG is None:
        import imageio_ffmpeg
        FFMPEG = imageio_ffmpeg.get_ffmpeg_exe()
    return FFMPEG


def probe_size(path: str):
    p = subprocess.run([ffmpeg_exe(), "-hide_banner", "-i", path],
                       capture_output=True, text=True, errors="replace")
    w = h = None
    for line in p.stderr.splitlines():
        if "Video:" in line and "x" in line:
            for tok in line.replace(",", " ").split():
                if "x" in tok and tok.replace("x", "").isdigit():
                    a, b = tok.split("x")
                    w, h = int(a), int(b)
                    break
        if w:
            break
    return w, h


def decode_gray(path: str, fps: int):
    """→ (frames[h,w] uint8 数组, fps)。用 ffmpeg 直接吐 rawvideo，不落盘。"""
    w, h = probe_size(path)
    if not w:
        raise SystemExit("读不出分辨率：%s" % path)
    cmd = [ffmpeg_exe(), "-v", "error", "-i", path,
           "-vf", "format=gray,fps=%d" % fps, "-f", "rawvideo", "-pix_fmt", "gray", "-"]
    raw = subprocess.run(cmd, capture_output=True).stdout
    n = len(raw) // (w * h)
    frames = np.frombuffer(raw[:n * w * h], np.uint8).reshape(n, h, w)
    return frames, fps


def vertical_shift(a: np.ndarray, b: np.ndarray, x0=0.30, x1=0.70, y0=0.10, y1=0.95):
    """两张灰度图的**竖向**位移（像素，正数=向下）。

    做法：取中央竖条的"逐行均值"剖面 → 去掉时间上的静态背景 → 1D 互相关找峰。
    音符是亮块、背景基本不动，所以剖面的变化主要来自音符。
    """
    h, w = a.shape
    rows = slice(int(h * y0), int(h * y1))
    cols = slice(int(w * x0), int(w * x1))
    pa = a[rows, cols].mean(axis=1).astype(np.float64)
    pb = b[rows, cols].mean(axis=1).astype(np.float64)
    pa -= pa.mean()
    pb -= pb.mean()
    if pa.std() < 1e-6 or pb.std() < 1e-6:
        return 0.0, 0.0
    n = len(pa)
    fa = np.fft.rfft(pa, 2 * n)
    fb = np.fft.rfft(pb, 2 * n)
    cc = np.fft.irfft(fa.conj() * fb, 2 * n)
    cc = np.concatenate([cc[-n:], cc[:n + 1]])          # lag ∈ [-n, n]
    lags = np.arange(-n, n + 1)
    k = int(np.argmax(cc))
    peak = cc[k]
    # 次峰（排除主峰 ±3 像素）用来判断可信度
    mask = np.abs(lags - lags[k]) > 3
    second = cc[mask].max() if mask.any() else 0.0
    ratio = float(peak / second) if second > 1e-9 else 99.0
    return float(lags[k]), ratio


def measure(path: str, fps: int = 60, min_ratio: float = 1.2, max_lag: int = 4):
    """量一段录屏的竖向速度（px/s）。

    ⚠️ 只对**相邻帧**求位移精度不够：60 fps 下 1 像素/帧 = 60 px/s 的量化误差，
    慢速谱（150 px/s 上下）会偏 10%+。这里改成对 **k = 1..max_lag 帧**都求一次，
    再用"过原点的最小二乘"拟合出每帧位移（斜率）⇒ 基线拉长 k 倍，误差降到 1/k。
    """
    frames, fps = decode_gray(path, fps)
    if len(frames) < 6:
        raise SystemExit("帧太少：%s（%d 帧）" % (path, len(frames)))
    num = den = 0.0
    ratios = []
    used = 0
    for i in range(len(frames) - max_lag):
        for k in range(1, max_lag + 1):
            d, r = vertical_shift(frames[i], frames[i + k])
            if r < min_ratio:
                continue
            num += k * d
            den += k * k
            ratios.append(r)
            used += 1
    if den <= 0 or used < 5:
        return dict(path=path, frames=len(frames), fps=fps, valid=used,
                    px_per_s=None, px_per_frame=None, median_ratio=None)
    slope = num / den                                     # px / 帧
    return dict(path=path, frames=len(frames), fps=fps, valid=used,
                px_per_s=abs(slope) * fps, px_per_frame=abs(slope),
                median_ratio=float(np.median(ratios)))


def record(serial: str, seconds: int, out: str, bitrate: str = "12000000"):
    adb = r"D:\android-sdk\platform-tools\adb.exe"
    subprocess.run([adb, "connect", serial], capture_output=True)
    remote = "/sdcard/_measure_scroll.mp4"
    print("录制 %d 秒（请在游戏里正常游玩）..." % seconds)
    subprocess.run([adb, "-s", serial, "shell",
                    "screenrecord --time-limit %d --bit-rate %s %s" % (seconds, bitrate, remote)])
    subprocess.run([adb, "-s", serial, "pull", remote, out])
    print("已保存", out)


def selftest(speed_px_s: float = 300.0, fps: int = 60, w: int = 480, h: int = 800,
             frames_n: int = 120):
    """合成一段"已知速度"的视频，编解码跑一遍，看量出来的对不对。"""
    rng = np.random.default_rng(7)
    base = rng.integers(20, 60, size=(h, w)).astype(np.uint8)
    tmp = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".tmp", "_selftest.mp4")
    tmp = os.path.abspath(tmp)
    os.makedirs(os.path.dirname(tmp), exist_ok=True)
    step = speed_px_s / fps
    p = subprocess.Popen([ffmpeg_exe(), "-v", "error", "-y",
                          "-f", "rawvideo", "-pix_fmt", "gray", "-s", "%dx%d" % (w, h),
                          "-r", str(fps), "-i", "-",
                          "-c:v", "libx264", "-preset", "veryfast", "-pix_fmt", "yuv420p", tmp],
                         stdin=subprocess.PIPE)
    for i in range(frames_n):
        shift = int(round(i * step))
        img = base.copy()
        ys = np.arange(h)
        bars = ((ys + shift) % 120 < 10)                  # 每 120 px 一条亮带 ⇒ 匀速下移
        img[bars, :] = 235
        p.stdin.write(img.tobytes())
    p.stdin.close()
    p.wait()
    res = measure(tmp, fps=fps)
    got = res["px_per_s"]
    print("自检：合成速度 %.1f px/s，量得 %s px/s（有效帧 %d，峰值 %.2f）"
          % (speed_px_s, ("%.1f" % got) if got else "None", res["valid"], res["median_ratio"] or 0))
    if got is None:
        print("自检失败：量不出速度")
        return 1
    err = abs(got - speed_px_s) / speed_px_s
    print("误差 %.1f%% ⇒ %s" % (err * 100, "通过" if err < 0.10 else "不通过"))
    return 0 if err < 0.10 else 1


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("videos", nargs="*", help="要测量的 mp4")
    ap.add_argument("--fps", type=int, default=60, help="解码帧率（默认 60）")
    ap.add_argument("--record", metavar="SERIAL", help="先用 adb screenrecord 录一段")
    ap.add_argument("--seconds", type=int, default=8)
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--speed", type=float, default=300.0, help="自检用的合成速度 px/s")
    args = ap.parse_args()

    if args.selftest:
        return selftest(args.speed)

    if args.record:
        if not args.videos:
            raise SystemExit("--record 需要给一个输出文件名")
        record(args.record, args.seconds, args.videos[0])

    if not args.videos:
        raise SystemExit("给至少一个 mp4（或用 --selftest）")

    rows = [measure(v, fps=args.fps) for v in args.videos]
    print("%-34s %8s %10s %8s %10s" % ("文件", "帧数", "有效帧", "px/帧", "px/s"))
    for r in rows:
        print("%-34s %8d %10d %8s %10s" % (
            os.path.basename(r["path"])[:34], r["frames"], r["valid"],
            ("%.2f" % r["px_per_frame"]) if r["px_per_frame"] else "-",
            ("%.0f" % r["px_per_s"]) if r["px_per_s"] else "-"))
    vals = [r["px_per_s"] for r in rows if r["px_per_s"]]
    if len(vals) >= 2:
        base = vals[0]
        print()
        print("相对第一段的倍率：", "  ".join("%s = %.3f×" % (os.path.basename(r["path"])[:24], v / base)
                                              for r, v in zip(rows, vals)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
