# -*- coding: utf-8 -*-
"""D6-2 切片产物：命名函数 + 专门曲包 + 打包（裸 ZIP 契约）。

产物契约（出处：`D2-全量导入记录.md` §3 实测钉死）：
    <包名>.zip
    ├── songlist.json      ← 必须在压缩包【根目录】
    ├── <slot>.aff         ← 0=PST 1=PRS 2=FTR 3=BYD 4=ETR
    ├── base.ogg           ← 音频（必须 OGG Vorbis）
    └── base.jpg           ← 曲绘
    · 一个 ZIP 只能装一首歌（根目录资源名写死，会互相覆盖）
    · 标题取 songlist.json 的 title_localized.en（超过 256 字节会被丢弃 → 回落包名）

命名（需求方指定）：`歌名_难度_切片(t/n_start_end)_速度`
    例：BrandNewWorld_FTR_t_0-35000_0.75
解析规则采用规格 §4.1 的建议：**从后往前切 4 段**（速度 / 区间 / 方式 / 难度），
剩下的全部归歌名 —— 这样歌名里含 `_` 也不会歧义。
"""
from __future__ import annotations

import argparse
import json
import pathlib
import zipfile

import d5_speed as D
import d6_audio as A
import d6_slice as S

DIFF_LETTERS = ("PST", "PRS", "FTR", "BYD", "ETR")

GENERATED_PACK_ID = "generated"
GENERATED_PACK_NAME = "Generated"
GENERATED_PACK_DESC = "Practice slices generated offline"
# 元数据字符串上限（模块 CustomChartImporter.cpp:313 kMaxMetadataStringBytes）
MAX_METADATA_BYTES = 256


# ---------------------------------------------------------------- 命名

def fmt_speed(speed: float) -> str:
    return "%.2f" % speed


def slice_name(title: str, diff_letter: str, mode: str, start: int, end: int,
               speed: float) -> str:
    """按需求方口径生成名字：`歌名_难度_切片(t/n_start_end)_速度`。"""
    return "%s_%s_%s_%d-%d_%s" % (title, diff_letter, mode, start, end,
                                  fmt_speed(speed))


def parse_slice_name(name: str) -> dict:
    """从后往前切 4 段解析名字；解析不出来抛 ValueError。"""
    parts = name.split("_")
    if len(parts) < 5:
        raise ValueError("名字段数不足：%r" % name)
    speed_txt, rng, mode, diff = parts[-1], parts[-2], parts[-3], parts[-4]
    title = "_".join(parts[:-4])
    if mode not in ("t", "n"):
        raise ValueError("切片方式必须是 t/n：%r" % mode)
    if diff not in DIFF_LETTERS:
        raise ValueError("难度必须是 %s：%r" % ("/".join(DIFF_LETTERS), diff))
    if "-" not in rng:
        raise ValueError("区间必须是 start-end：%r" % rng)
    start_txt, end_txt = rng.split("-", 1)
    return {
        "title": title,
        "diff": diff,
        "diff_slot": DIFF_LETTERS.index(diff),
        "mode": mode,
        "start": int(start_txt),
        "end": int(end_txt),
        "speed": float(speed_txt),
    }


def package_stem(source_id: str, slot: int, mode: str, start: int, end: int,
                 speed: float) -> str:
    """ZIP 文件名/元数据 id：全 ASCII、可读、唯一。

    不含歌名（歌名可能有非 ASCII 与空格），但可由「源曲 id + 难度 + 区间 + 速度」
    唯一确定；人类可读的名字走 title_localized。
    """
    return "%s_%d_%s_%d-%d_%s" % (source_id, slot, mode, start, end,
                                   fmt_speed(speed).replace(".", ""))


# ---------------------------------------------------------------- 曲包定义

def pack_definition(pack_id: str = GENERATED_PACK_ID,
                    name: str = GENERATED_PACK_NAME,
                    description: str = GENERATED_PACK_DESC) -> dict:
    """我们自己的曲包定义（与宿主既有包同构，见 D7.1 的实测结论）。

    宿主会接受 packlist 之外的 `set` 值（134 首官曲的 `set="single"` 就不在
    packlist 里），但那样不显示独立分组；要独立分组就得把本定义并进 packlist。
    """
    return {
        "id": pack_id,
        "section": "arcaea",
        "plus_character": -1,
        "is_extend_pack": True,
        "name_localized": {"en": name},
        "description_localized": {"en": description},
    }


def write_packs_json(out_dir: pathlib.Path,
                     packs: list[dict] | None = None) -> pathlib.Path:
    """写出曲包定义文件（供模块读入并并进 songs/packlist）。"""
    out_dir.mkdir(parents=True, exist_ok=True)
    path = out_dir / "packs.json"
    path.write_text(json.dumps({"packs": packs or [pack_definition()]},
                               ensure_ascii=False, indent=2) + "\n",
                    encoding="utf-8")
    return path


# ---------------------------------------------------------------- 元数据

def load_official_songlist(apk: pathlib.Path) -> dict[str, dict]:
    z = zipfile.ZipFile(apk)
    raw = z.read("assets/songs/songlist").decode("utf-8", "replace")
    data = json.loads(raw)
    return {s["id"]: s for s in data["songs"]}


def songlist_entry(*, pkg_stem: str, title: str, source: dict, slot: int,
                   set_id: str = GENERATED_PACK_ID) -> dict:
    """按源曲元数据造一条 songlist 记录（只保留模块会读的字段）。"""
    diffs = {d.get("ratingClass"): d for d in source.get("difficulties", [])}
    src_diff = diffs.get(slot, {})
    entry = {
        "id": pkg_stem,
        "title_localized": {"en": title},
        "artist": source.get("artist", ""),
        "bpm": source.get("bpm", ""),
        "bpm_base": source.get("bpm_base", 0),
        "set": set_id,
        "side": source.get("side", 0),
        "bg": source.get("bg", "base_light"),
        "audioPreview": source.get("audioPreview", 0),
        "audioPreviewEnd": source.get("audioPreviewEnd", 30000),
        "difficulties": [{
            "ratingClass": slot,
            "rating": src_diff.get("rating", 0),
            "chartDesigner": src_diff.get("chartDesigner", ""),
            "jacketDesigner": src_diff.get("jacketDesigner", ""),
        }],
    }
    if src_diff.get("ratingPlus"):
        entry["difficulties"][0]["ratingPlus"] = True
    return entry


def build_package(out_zip: pathlib.Path, *, entry: dict, slot: int,
                  aff_text: str, audio: bytes, jacket: bytes) -> dict:
    """写裸 ZIP：根目录 songlist.json + <slot>.aff + base.ogg + base.jpg。"""
    out_zip.parent.mkdir(parents=True, exist_ok=True)
    payload = json.dumps({"songs": [entry]}, ensure_ascii=False, indent=2)
    title_bytes = len(entry["title_localized"]["en"].encode("utf-8"))
    with zipfile.ZipFile(out_zip, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("songlist.json", payload)
        z.writestr("%d.aff" % slot, aff_text)
        z.writestr("base.ogg", audio)
        z.writestr("base.jpg", jacket)
    return {
        "zip": str(out_zip),
        "zip_bytes": out_zip.stat().st_size,
        "aff_bytes": len(aff_text.encode("utf-8")),
        "audio_bytes": len(audio),
        "jacket_bytes": len(jacket),
        "title_bytes": title_bytes,
        "title_within_limit": title_bytes <= MAX_METADATA_BYTES,
    }


# ---------------------------------------------------------------- 主流程

def build_one(*, apk: pathlib.Path, source_id: str, slot: int, mode: str,
              start: int, end: int, speed: float, out_dir: pathlib.Path,
              audio_mode: str = "trim",
              set_id: str = GENERATED_PACK_ID) -> dict:
    """造一个切片包，返回报告（含物量对账结果）。"""
    official = load_official_songlist(apk)
    if source_id not in official:
        raise SystemExit("宿主管方曲库里没有 %s" % source_id)
    src_meta = official[source_id]
    z = zipfile.ZipFile(apk)
    aff_src = z.read("assets/songs/%s/%d.aff" % (source_id, slot)).decode("utf-8", "replace")

    notes, lines, factor, header_end = S.build_inventory(aff_src)
    tl = S.timeline_of(aff_src)
    # ---- 切片
    if mode == "t":
        t1 = end if end > 0 else max((n.end for n in notes), default=0)
        picked = S.pick_by_time(notes, start, t1)
        span = (start, t1)
    else:
        i1 = end if end > 0 else len(notes)
        picked = S.pick_by_index(notes, max(1, start), i1)
        if not picked:
            raise SystemExit("按物量切片没选中任何物件")
        span = (min(n.start for n in picked), max(n.end for n in picked))
    if not picked:
        raise SystemExit("切片没选中任何物件")
    # 声明物量走"物件清单 + 裁剪"路径；实际物量走"切片文本"路径，两者必须相等。
    # 变速时用同一取整规则算声明，否则 ceil 阶梯函数会在边界差 1 块（A1）。
    declared = S.clipped_density(picked, span[0], span[1], tl, factor, speed)
    sliced, truncated = S.cut_boundaries(aff_src, picked, span[0], span[1])
    actual = D.chart_density(sliced)

    # ---- 再变速
    stats = None
    if abs(speed - 1.0) > 1e-9:
        sliced, stats = D.transform_aff(sliced, speed)
    actual_after = D.chart_density(sliced)

    # ---- 音频
    src_audio = z.read("assets/songs/%s/base.ogg" % source_id)
    if audio_mode == "trim":
        audio, ainfo = A.render(src_audio, span[0], span[1], speed)
        audio_offset_new = None
    else:
        # 实验模式：不裁音频，改用 AFF 头部的 AudioOffset 让音乐从切片起点开始。
        # AudioOffset 的语义（是"延迟校正"还是"音频起点"）官方资料没写死，
        # 所以 +/- 两种都产出，由真机听感判定哪一种对 —— 结果写进 D5D6-实测记录.md。
        audio, ainfo = A.render(src_audio, 0, None, speed)
        m = D.re.search(r"(?mi)^AudioOffset\s*:\s*(-?\d+)\s*$", sliced)
        if not m:
            raise SystemExit("谱面里没有 AudioOffset 头，无法做 offset 实验")
        base = int(m.group(1))
        new_value = base + (span[0] if audio_mode == "offset-plus" else -span[0])
        sliced = sliced[:m.start()] + ("AudioOffset:%d" % new_value) + sliced[m.end():]
        audio_offset_new = new_value
    # ---- 曲绘
    jacket = None
    for cand in ("1080_base.jpg", "base.jpg", "base_256.jpg"):
        try:
            jacket = z.read("assets/songs/%s/%s" % (source_id, cand))
            break
        except KeyError:
            continue
    if jacket is None:
        raise SystemExit("找不到曲绘")

    title = slice_name(src_meta["title_localized"]["en"], DIFF_LETTERS[slot],
                       mode, start, end, speed)
    pkg = package_stem(source_id, slot, mode, start, end, speed)
    entry = songlist_entry(pkg_stem=pkg, title=title, source=src_meta, slot=slot,
                           set_id=set_id)
    info = build_package(out_dir / ("%s.zip" % pkg), entry=entry, slot=slot,
                         aff_text=sliced, audio=audio, jacket=jacket)
    info.update({
        "source": source_id,
        "source_aff": "assets/songs/%s/%d.aff" % (source_id, slot),
        "name": title,
        "pack_id": set_id,
        "slice_mode": mode,
        "slice_span_ms": list(span),
        "speed": speed,
        "declared_density": declared,
        "actual_density": actual_after,
        "density_exact": declared == actual_after,
        "truncated_objects": truncated,
        "audio": ainfo,
        "audio_mode": audio_mode,
        "audio_offset_override": audio_offset_new,
        "aff_lines": len(sliced.splitlines()),
        "aff_valid": not D.validate_aff(sliced),
        "fixed_ok": (stats.fixed_ok if stats else 0),
        "fixed_fail": (stats.fixed_fail if stats else 0),
    })
    return info


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--song", default="arcahv")
    ap.add_argument("--diff", default="2", help="0..4")
    ap.add_argument("--mode", choices=["t", "n"], default="t")
    ap.add_argument("--start", type=int, default=0)
    ap.add_argument("--end", type=int, default=0)
    ap.add_argument("--speed", type=float, default=1.0)
    ap.add_argument("--out", default=r"D:\arc-work\d6\gen")
    ap.add_argument("--audio-mode", choices=["trim", "offset-plus", "offset-minus"],
                    default="trim")
    ap.add_argument("--pack", default=GENERATED_PACK_ID,
                    help="目标曲包 set 值；generated=我们自己的包（引擎暂不显示，"
                         "见 D5D6-实测记录.md）；临时可用 base/single 等官方已有包")
    args = ap.parse_args()

    apk = D.find_apk()
    out_dir = pathlib.Path(args.out)
    info = build_one(apk=apk, source_id=args.song, slot=int(args.diff),
                     mode=args.mode, start=args.start, end=args.end,
                     speed=args.speed, out_dir=out_dir,
                     audio_mode=args.audio_mode, set_id=args.pack)
    packs = write_packs_json(out_dir)
    print(json.dumps(info, ensure_ascii=False, indent=2))
    print("曲包定义 = %s" % packs)
    print()
    print("[%s] 物量对账：声明 %d  实际 %d"
          % ("OK" if info["density_exact"] else "FAIL",
             info["declared_density"], info["actual_density"]))
    print("[%s] 谱面结构：%s"
          % ("OK" if info["aff_valid"] else "FAIL", info["zip"]))
    return 0 if info["density_exact"] and info["aff_valid"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
