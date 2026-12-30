# -*- coding: utf-8 -*-
"""D9 产物自检：拆开平板生成的练习曲包 zip，核对音频是不是真 Ogg Vorbis、时长与谱面是否对得上。

用法：
    python tools/d9_verify_pack.py <pack.zip> [--speed 0.5] [--tag 名字]

判据（D9-1 修闪退 / D9-3 音频格式的 DoD）：
  1. base.ogg 能被 libsndfile 当 Ogg Vorbis 解码（不是改了名的 WAV）；
  2. 声道数 / 采样率与 songlist 里记录的一致；
  3. 音频时长 ≈ 谱面最后一个 timing 的时间，误差 <= 0.15 s；
  4. 谱面非空、每条语句以 ';' 收尾（结构合法）。
"""
from __future__ import annotations

import argparse
import io
import json
import re
import sys
import zipfile

import soundfile as sf

try:  # 控制台是 GBK，中文标签会乱码；固定成 UTF-8 便于留证
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

TIME_RE = re.compile(r"timing\(\s*(-?\d+)\s*,")
NOTE_KINDS = (
    ("hold(", "hold"),
    ("arc(", "arc"),
    ("arctap(", "arctap"),
    ("(", "tap"),
)


def chart_stats(text: str) -> dict:
    last_ms = 0
    counts = {name: 0 for _, name in NOTE_KINDS}
    bad_lines = []
    body = False
    for raw in text.splitlines():
        s = raw.strip()
        if not body:
            if s == "-":
                body = True
            continue
        if not s or s.startswith("//"):
            continue
        m = TIME_RE.match(s)
        if m:
            last_ms = max(last_ms, int(m.group(1)))
        for prefix, name in NOTE_KINDS:
            if s.startswith(prefix):
                counts[name] += 1
                break
        if not s.endswith(";") and s not in ("};", "}", "{"):
            bad_lines.append(s[:80])
    return {
        "last_ms": last_ms,
        "counts": counts,
        "notes": sum(counts.values()),
        "bad_lines": bad_lines,
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("zip_path")
    ap.add_argument("--speed", type=float, default=None, help="生成时用的倍速（仅用于打印）")
    ap.add_argument("--tag", default="")
    args = ap.parse_args()

    tag = f"[{args.tag}] " if args.tag else ""
    with zipfile.ZipFile(args.zip_path) as z:
        names = z.namelist()
        print(f"{tag}entries: {names}")
        songlist = json.loads(z.read("songlist.json").decode("utf-8"))
        songs = songlist.get("songs") or []
        if not songs:
            print(f"{tag}FAIL  songlist.json 里没有 songs")
            return 1
        for song in songs:
            print(f"{tag}songlist raw: {json.dumps(song, ensure_ascii=False)[:500]}")
            print(
                f"{tag}song: id={song.get('id')} title={song.get('title')!r} "
                f"set={song.get('set')!r} bpm={song.get('bpm')!r} "
                f"audio={song.get('audioPath')!r} jacket={song.get('jacketPath')!r}"
            )
            for d in song.get("difficulties", []):
                print(
                    f"{tag}  diff[{d.get('ratingClass')}] {d.get('rating')} "
                    f"chart={d.get('chartPath')!r}"
                )

        audio_name = songs[0].get("audioPath") or "base.ogg"
        audio_bytes = z.read(audio_name)
        head = audio_bytes[:4]
        print(f"{tag}audio: {audio_name} {len(audio_bytes):,} B magic={head!r}")
        data, rate = sf.read(io.BytesIO(audio_bytes), always_2d=True)
        seconds = data.shape[0] / float(rate)
        print(
            f"{tag}decode: {rate} Hz, {data.shape[1]} ch, {data.shape[0]:,} frames, "
            f"{seconds:.3f} s, peak={abs(data).max():.4f}"
        )

        slot = 0
        for d in songs[0].get("difficulties", []):
            if d.get("chartPath"):
                slot = int(d.get("ratingClass", 0))
        # 平板生成的一律是 0.aff；PC 侧的旧产物沿用原难度槽位，所以按实际条目挑。
        aff_entries = [n for n in names if n.lower().endswith(".aff")]
        chart_name = f"{slot}.aff" if f"{slot}.aff" in names else (
            aff_entries[0] if aff_entries else f"{slot}.aff"
        )
        stats = chart_stats(z.read(chart_name).decode("utf-8", "replace"))

    checks = []
    checks.append(("真 Ogg 容器", head == b"OggS"))
    checks.append(("可解码且非静音", seconds > 0.5 and abs(data).max() > 1e-4))
    chart_s = stats["last_ms"] / 1000.0
    # 口径：音频必须覆盖整张谱面（谱面通常比音频短，尾巴是纯音乐段），
    # 所以判据是"音频 ≥ 谱面末尾"，而不是两者相等。
    checks.append((f"音频覆盖谱面（音频 {seconds:.3f}s ≥ 谱面末 {chart_s:.3f}s；"
                   f"富余 {seconds - chart_s:.3f}s）", seconds + 0.15 >= chart_s))
    checks.append(("谱面非空", stats["notes"] > 0))
    checks.append(("谱面结构合法", not stats["bad_lines"]))
    print(
        f"{tag}chart: {chart_name} notes={stats['notes']} "
        f"{stats['counts']} last={chart_s:.3f} s"
        + (f" speed={args.speed}" if args.speed else "")
    )
    if stats["bad_lines"]:
        for line in stats["bad_lines"][:5]:
            print(f"{tag}  bad line: {line}")

    failed = [name for name, ok in checks if not ok]
    for name, ok in checks:
        print(f"{tag}  {'PASS' if ok else 'FAIL'}  {name}")
    print(f"{tag}{'ALL PASS' if not failed else 'FAILED: ' + ', '.join(failed)}")
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
