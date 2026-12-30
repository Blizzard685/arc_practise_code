"""D2 单曲实验（契约修正版）：按 CustomChartImporter 的裸 ZIP 契约打包。

契约依据：
  CustomChartImporter.cpp:829-831  songlist.json 必须在压缩包【根目录】
                                   （FindCaseInsensitive 是整路径全等比较）
  CustomChartImporter.cpp:906,912  元数据 "id" + "/" 就是资源前缀
  CustomChartImporter.cpp:992-994  难度槽位 = <prefix><slot>.aff （0=PST..4=ETR）
  CustomChartImporter.cpp:971-989  difficulties[].ratingClass 决定该槽位的评分

产物：E:\\arc-work\\d2\\bnw-v2.zip
      songlist.json      （根目录，元数据）
      0.aff              （PST）
      2.aff              （FTR）
      base.ogg
      base.jpg

【原谱只读】本脚本只读源 .aff，不修改任何输入文件。
"""
from __future__ import annotations

import json
import pathlib
import re
import zipfile

SRC = pathlib.Path(r"D:\arc-reference\charts\BrandNewWorld_FTR")
OUT_DIR = pathlib.Path(r"E:\arc-work\d2")
OUT = OUT_DIR / "bnw-v2.zip"

PST_CUTOFF_MS = 35_000
SONG_ID = "bnwtest"


def split_header(text: str) -> tuple[list[str], list[str]]:
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if line.strip() == "-":
            return lines[: i + 1], lines[i + 1 :]
    raise SystemExit("找不到分隔用的独立 '-' 行")


def event_time_ms(line: str) -> int | None:
    m = re.match(r"^\s*(?:[a-z]+\()?\s*(\d+)\s*,", line)
    return int(m.group(1)) if m else None


def count_notes(text: str) -> int:
    _, ev = split_header(text)
    return sum(1 for l in ev if event_time_ms(l) is not None)


def main() -> int:
    OUT_DIR.mkdir(parents=True, exist_ok=True)

    ftr_text = (SRC / "chart.aff").read_text(encoding="utf-8", errors="replace")
    header, events = split_header(ftr_text)

    pst_events = [l for l in events if (t := event_time_ms(l)) is None or t <= PST_CUTOFF_MS]
    pst_text = "\n".join(header + pst_events) + "\n"
    ftr_out = "\n".join(header + events) + "\n"

    print(f"PST 物件数 = {count_notes(pst_text)}")
    print(f"FTR 物件数 = {count_notes(ftr_out)}")

    # 元数据：id 必须与资源目录名一致；difficulties 决定各槽位评分
    songlist = {
        "songs": [
            {
                "id": SONG_ID,
                "title_localized": {"en": "Brand New World (D2 test)"},
                "artist": "local test",
                "bpm_base": 160,
                "bpm": "160",
                "side": 0,
                "bg": "base_light",
                "audioPreview": 0,
                "audioPreviewEnd": 30000,
                "difficulties": [
                    {"ratingClass": 0, "rating": 1, "chartDesigner": "D2 PST"},
                    {"ratingClass": 2, "rating": 9, "chartDesigner": "D2 FTR"},
                ],
            }
        ]
    }

    audio = (SRC / "audio.ogg").read_bytes()
    jacket = (SRC / "background.jpg").read_bytes()

    with zipfile.ZipFile(OUT, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("songlist.json", json.dumps(songlist, ensure_ascii=False, indent=1))
        z.writestr("0.aff", pst_text)
        z.writestr("2.aff", ftr_out)
        z.writestr("base.ogg", audio)
        z.writestr("base.jpg", jacket)

    print(f"\n写出: {OUT}  ({OUT.stat().st_size:,} bytes)")
    with zipfile.ZipFile(OUT) as z:
        for info in z.infolist():
            print(f"   {info.file_size:>10,}  {info.filename}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
