# -*- coding: utf-8 -*-
"""D5/D6 音频处理：切片（裁剪）+ 慢速（变速不变调）。

**首选 ffmpeg（Rubber Band）**，理由（需求方实测反馈 + 复核）：
  · 需求方反馈："音频被拉长之后有回声" —— 那是**朴素相位声码器**的固有失真
    （相位不锁定 ⇒ 瞬态被抹开，听感像混响/回声）。
  · ffmpeg 7.1 自带 `rubberband` 滤镜（Rubber Band 库：相位声码器 + 相位锁定 +
    瞬态检测），音乐上明显更干净。实测 15s→19.99s 只花 2.0 秒。
  · 同时它还能直接读写 Ogg Vorbis（`libvorbis`），省掉 libsndfile 那条链。
  ffmpeg 二进制来自 `imageio-ffmpeg`（`pip install imageio-ffmpeg`，自带静态 exe）。

**兜底路径**（找不到 ffmpeg 时）：
  · numpy 相位声码器 `time_stretch()` + libsndfile 编解码。
  · libsndfile 的坑：一次 `sf.write` 写 >11 秒会**栈溢出崩溃**（退出码 0xC00000FD），
    故 `encode()` 必须每 5 秒分块写。
"""

from __future__ import annotations

import io
import math
import os
import pathlib
import shutil
import subprocess
import tempfile

import numpy as np
import soundfile as sf

FRAME = 2048
OVERLAP = 4          # 分析/合成 hop = FRAME // OVERLAP


def find_ffmpeg() -> str | None:
    """找 ffmpeg：环境变量 → PATH → imageio-ffmpeg 自带的静态 exe。"""
    env = os.environ.get("ARC_FFMPEG")
    if env and pathlib.Path(env).is_file():
        return env
    found = shutil.which("ffmpeg")
    if found:
        return found
    try:
        import imageio_ffmpeg  # type: ignore
    except Exception:
        return None
    try:
        exe = imageio_ffmpeg.get_ffmpeg_exe()
    except Exception:
        return None
    return exe if exe and pathlib.Path(exe).is_file() else None


def _run(cmd: list[str]) -> tuple[int, str]:
    proc = subprocess.run(cmd, capture_output=True, text=True)
    return proc.returncode, (proc.stderr or "")[-2000:]


def _duration_ms(path: pathlib.Path, ffmpeg: str) -> int | None:
    """用 ffmpeg 读时长（毫秒）。"""
    code, err = _run([ffmpeg, "-hide_banner", "-i", str(path)])
    for line in err.splitlines():
        line = line.strip()
        if line.startswith("Duration:"):
            stamp = line.split("Duration:")[1].split(",")[0].strip()
            try:
                h, m, s = stamp.split(":")
                return int(round((int(h) * 3600 + int(m) * 60 + float(s)) * 1000))
            except ValueError:
                return None
    return None


def render_ffmpeg(ogg_bytes: bytes, start_ms: int, end_ms: int | None,
                  speed: float, engine: str = "rubberband") -> tuple[bytes, dict]:
    """用 ffmpeg 解码 → 裁剪 → 变速不变调 → 精确长度 → 编码 Ogg Vorbis。"""
    ffmpeg = find_ffmpeg()
    if not ffmpeg:
        raise RuntimeError("ffmpeg not found")
    with tempfile.TemporaryDirectory() as td:
        src = pathlib.Path(td) / "in.ogg"
        dst = pathlib.Path(td) / "out.ogg"
        src.write_bytes(ogg_bytes)
        total_ms = _duration_ms(src, ffmpeg)
        a = max(0, int(start_ms))
        b = total_ms if end_ms is None else min(int(end_ms), total_ms or int(end_ms))
        seg_ms = max(1, b - a)
        out_ms = int(round(seg_ms / speed))
        stretch = ("rubberband=tempo=%.8f" % speed) if engine == "rubberband" \
            else ("atempo=%.8f" % speed)
        cmd = [
            ffmpeg, "-hide_banner", "-loglevel", "error", "-y",
            "-i", str(src),
            "-ss", "%.3f" % (a / 1000.0),
            "-t", "%.3f" % (seg_ms / 1000.0),
            "-filter:a", "%s,apad" % stretch,
            "-t", "%.3f" % (out_ms / 1000.0),
            "-c:a", "libvorbis", "-q:a", "6",
            str(dst),
        ]
        code, err = _run(cmd)
        if code != 0 or not dst.is_file():
            raise RuntimeError("ffmpeg failed: %s" % err)
        data = dst.read_bytes()
    info = {
        "engine": "ffmpeg/" + engine,
        "source_ms": total_ms,
        "trimmed_ms": seg_ms,
        "expected_out_ms": out_ms,
        "out_ms": _duration_ms_after(data, ffmpeg),
        "bytes": len(data),
    }
    return data, info


def _duration_ms_after(ogg_bytes: bytes, ffmpeg: str) -> int | None:
    with tempfile.TemporaryDirectory() as td:
        p = pathlib.Path(td) / "d.ogg"
        p.write_bytes(ogg_bytes)
        return _duration_ms(p, ffmpeg)


def decode(ogg_bytes: bytes) -> tuple[np.ndarray, int]:
    """解码 Ogg Vorbis 为 float32 (samples, channels)（兜底路径用）。"""
    x, sr = sf.read(io.BytesIO(ogg_bytes), dtype="float32", always_2d=True)
    return x, int(sr)


def encode(x: np.ndarray, sr: int) -> bytes:
    """编码为 Ogg Vorbis（**分块写入**）。

    ⚠️ 实测坑（必须分块）：一次 `sf.write` 写超过 ~11 秒的音频会让
    libsndfile 1.2.2（soundfile 0.14.0 / Anaconda Python 3.13）**栈溢出崩溃**
    （Windows 退出码 0xC00000FD，无任何 Python 异常）。
    实测边界：5s / 10s / 11s 通过，12s / 15s 崩溃；
    改成 `SoundFile.write` 每 5 秒一块后，整曲 165.86s 一次通过
    （见 evidence/d6_audio_run6.txt）。
    """
    buf = io.BytesIO()
    step = sr * 5
    with sf.SoundFile(buf, mode="w", samplerate=sr, channels=x.shape[1],
                      format="OGG", subtype="VORBIS") as f:
        for i in range(0, x.shape[0], step):
            f.write(x[i:i + step])
    return buf.getvalue()


def trim(x: np.ndarray, sr: int, start_ms: int, end_ms: int | None) -> np.ndarray:
    """按毫秒裁剪（采样级），返回新数组。

    ⚠️ 边界按"包含终点"处理：末样本 = end_ms/1000*sr（不含）。
    """
    n = x.shape[0]
    a = max(0, min(n, int(round(start_ms / 1000.0 * sr))))
    b = n if end_ms is None else max(a, min(n, int(round(end_ms / 1000.0 * sr))))
    return np.ascontiguousarray(x[a:b])


def _hann(n: int) -> np.ndarray:
    return np.hanning(n).astype(np.float32)


def time_stretch(x: np.ndarray, sr: int, speed: float) -> np.ndarray:
    """变速不变调：speed=0.75 ⇒ 时长 ×(1/0.75)，音高不变。

    相位声码器（分析 hop 固定、合成 hop = hop_a/speed）。
    """
    if abs(speed - 1.0) < 1e-9:
        return x
    if speed <= 0:
        raise ValueError("speed must be > 0")
    ratio = 1.0 / speed                       # 时长倍数 > 1 表示变长
    hop_a = FRAME // OVERLAP
    hop_s = int(round(hop_a * ratio))
    win = _hann(FRAME)
    n = x.shape[0]
    # 补零，保证最后一帧完整
    pad = FRAME - (n % hop_a if n % hop_a else hop_a) + FRAME
    xp = np.pad(x, ((0, pad), (0, 0)))
    n_frames = 1 + (xp.shape[0] - FRAME) // hop_a
    out_len = hop_s * (n_frames - 1) + FRAME
    out = np.zeros((out_len, x.shape[1]), dtype=np.float32)
    wsum = np.zeros(out_len, dtype=np.float32)

    omega = 2.0 * np.pi * np.arange(FRAME // 2 + 1) / FRAME
    prev_phase = np.zeros((x.shape[1], FRAME // 2 + 1), dtype=np.float64)
    acc_phase = np.zeros_like(prev_phase)
    first = True

    for i in range(n_frames):
        seg = xp[i * hop_a: i * hop_a + FRAME] * win[:, None]
        spec = np.fft.rfft(seg, axis=0)
        mag = np.abs(spec)
        phase = np.angle(spec)
        if first:
            acc_phase = phase.copy()
            first = False
        else:
            dphi = phase - prev_phase - omega[:, None] * hop_a
            dphi = np.mod(dphi + np.pi, 2.0 * np.pi) - np.pi
            acc_phase = acc_phase + omega[:, None] * hop_s + dphi
        prev_phase = phase
        frame = np.fft.irfft(mag * np.exp(1j * acc_phase), n=FRAME, axis=0).astype(np.float32)
        s0 = i * hop_s
        out[s0: s0 + FRAME] += frame * win[:, None]
        wsum[s0: s0 + FRAME] += win ** 2

    nz = wsum > 1e-8
    out[nz] /= wsum[nz, None]
    return out


def render(ogg_bytes: bytes, start_ms: int = 0, end_ms: int | None = None,
           speed: float = 1.0, engine: str = "auto") -> tuple[bytes, dict]:
    """一步到位：解码 → 裁剪 → 变速 → **对齐到精确长度** → 编码。

    末长度对齐是硬要求：D6 要求"相邻片段无缝循环"，若音频比谱面长/短，
    循环点就会漂。ffmpeg 路径用 `apad` + `-t` 精确截断到位。

    engine:
      · "auto"（默认）→ 有 ffmpeg 就用 rubberband，没有就退回 numpy 相位声码器
      · "rubberband" / "atempo" / "numpy"
    返回 (ogg 字节, 报告)。
    """
    if engine == "auto":
        engine = "rubberband" if find_ffmpeg() else "numpy"
    if engine in ("rubberband", "atempo"):
        try:
            return render_ffmpeg(ogg_bytes, start_ms, end_ms, speed, engine)
        except Exception as exc:  # noqa: BLE001
            fallback = dict(fallback_reason=str(exc)[:200])
            data, info = _render_numpy(ogg_bytes, start_ms, end_ms, speed)
            info.update(fallback)
            return data, info
    return _render_numpy(ogg_bytes, start_ms, end_ms, speed)


def _render_numpy(ogg_bytes: bytes, start_ms: int, end_ms: int | None,
                  speed: float) -> tuple[bytes, dict]:
    """兜底：numpy 相位声码器（听感偏"回声"，仅在没有 ffmpeg 时用）。"""
    x, sr = decode(ogg_bytes)
    info = {"engine": "numpy-phase-vocoder", "sample_rate": sr,
            "source_samples": int(x.shape[0]),
            "source_ms": int(round(x.shape[0] / sr * 1000))}
    y = trim(x, sr, start_ms, end_ms)
    trimmed_frames = y.shape[0]
    info["trimmed_ms"] = int(trimmed_frames / sr * 1000)
    target = int(round(trimmed_frames / speed))
    if abs(speed - 1.0) > 1e-9:
        y = time_stretch(y, sr, speed)
    raw_out = y.shape[0]
    if raw_out > target:
        y = y[:target]
    elif raw_out < target:
        y = np.pad(y, ((0, target - raw_out), (0, 0)))
    info["stretch_raw_ms"] = int(round(raw_out / sr * 1000))
    info["out_ms"] = int(round(y.shape[0] / sr * 1000))
    info["expected_out_ms"] = int(round(trimmed_frames / speed / sr * 1000))
    info["adjusted_ms"] = int(round((target - raw_out) / sr * 1000))
    return encode(y, sr), info


def main() -> int:
    import argparse
    import pathlib
    import zipfile

    import d5_speed as D

    ap = argparse.ArgumentParser()
    ap.add_argument("--song", default="arcahv")
    ap.add_argument("--start", type=int, default=0)
    ap.add_argument("--end", type=int, default=0)
    ap.add_argument("--speed", type=float, default=1.0)
    ap.add_argument("--engine", default="auto",
                    choices=["auto", "rubberband", "atempo", "numpy"],
                    help="变速引擎；rubberband=ffmpeg 高质量，numpy=兜底相位声码器")
    ap.add_argument("--out", default="")
    args = ap.parse_args()

    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    src = z.read("assets/songs/%s/base.ogg" % args.song)
    data, info = render(src, args.start, args.end or None, args.speed, args.engine)
    for k, v in info.items():
        print("  %-20s %s" % (k, v))
    print("  输出字节            %d" % len(data))
    if args.out:
        p = pathlib.Path(args.out)
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        print("  写出 %s" % p)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
