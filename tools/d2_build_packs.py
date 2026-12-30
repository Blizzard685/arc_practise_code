"""D2 全量注入器：把宿主自带曲目打成模块可吃的裸 ZIP，供四个功能使用。

契约出处（vendor/ArcHelperModule/src/manager/custom_chart/CustomChartImporter.cpp）：
  L829-831   songlist.json 必须在压缩包【根目录】（FindCaseInsensitive 整路径全等比较）
  L845-848   根对象下必须有 songs[] 数组
  L906,912   元数据 id + "/" 即资源前缀
  L971-989   difficulties[].ratingClass -> 该难度槽位的评分
  L992-994   难度槽位 = <prefix><slot>.aff   (0=PST 1=PRS 2=FTR 3=BYD 4=ETR)
  音频必须 OGG Vorbis，否则 L807 报 NON_OGG_AUDIO

⚠️ 硬约束（实测得出）：**一个 ZIP 只能装一首歌**。
   契约把资源名写死在根目录（base.ogg / base.jpg / <slot>.aff），
   所以两首歌的 base.ogg 会重名覆盖；靠元数据 songs[] 放多条也无效，
   因为资源前缀解析是 song.source_id + "/"，扁平 ZIP 里不存在该子目录。
   => 552 首 = 552 个独立 ZIP。

数据来源（只读，绝不修改）：
  谱面 : 宿主 APK  assets/songs/<id>/<slot>.aff
  音频 : 宿主 APK  assets/songs/<id>/base.ogg
  曲绘 : 宿主 APK  assets/songs/<id>/1080_base.jpg （回退 base.jpg）
  元数据: 宿主 APK  assets/songs/songlist

【原谱只读】本脚本只读输入，产物写到 E:\\arc-work\\d2\\packs\\

用法:
  python d2_build_packs.py --songs sayonarahatsukoi,testify   # 指定曲目（冒烟测试）
  python d2_build_packs.py --limit 20                         # 只做前 20 首
  python d2_build_packs.py --all                              # 全部 552 首（每首一个 ZIP）
"""
from __future__ import annotations

import argparse
import io
import json
import pathlib
import re
import sys
import zipfile
from collections import defaultdict

APK = pathlib.Path(r"E:\ArcCoach-旧项目备份\Arcaea-Infinity-7.0.1f.base.apk")
OUT_DIR = pathlib.Path(r"E:\arc-work\d2\packs")

# 我们自己曲包的名字（曲库里的分组标签）
OUR_PACK = "practice"

SLOT_NAMES = {0: "PST", 1: "PRS", 2: "FTR", 3: "BYD", 4: "ETR"}

AFF_RE = re.compile(r"^assets/songs/([^/]+)/([0-4])\.aff$")


def open_apk_song_index(zf: zipfile.ZipFile):
    """扫描 APK，返回 {song_id: {"aff": {slot: entry}, "audio": entry, "jacket": entry}}"""
    songs: dict[str, dict] = defaultdict(lambda: {"aff": {}, "audio": None, "jacket": None})
    for name in zf.namelist():
        m = AFF_RE.match(name)
        if m:
            songs[m.group(1)]["aff"][int(m.group(2))] = name
            continue
        m = re.match(r"^assets/songs/([^/]+)/(.+)$", name)
        if not m:
            continue
        sid, leaf = m.group(1), m.group(2)
        low = leaf.lower()
        if low == "base.ogg" or low == "base.wav":
            songs[sid]["audio"] = name
        elif low in ("1080_base.jpg", "base.jpg", "1080_base.png", "base.png"):
            # 优先 1080 版本
            cur = songs[sid]["jacket"]
            if cur is None or leaf.startswith("1080_"):
                songs[sid]["jacket"] = name
    return songs


def load_official_metadata(zf: zipfile.ZipFile):
    """读宿主 songlist，返回 {id: song_obj}"""
    raw = zf.read("assets/songs/songlist")
    data = json.loads(raw.decode("utf-8"))
    return {s["id"]: s for s in data["songs"]}


def build_metadata_entry(official: dict, song_id: str) -> dict:
    """按官方条目派生我们自己的元数据条目。

    - id 保持官方 id（模块会自行加 ah_ 前缀，保证与官方不撞 id）
    - 保留 title/artist/bpm/side/bg/difficulties，让曲库显示与官方一致
    - set 由调用方替换成我们自己的曲包
    """
    entry = {
        "id": song_id,
        "title_localized": official.get("title_localized") or {"en": song_id},
        "artist": official.get("artist") or "Unknown",
        "bpm_base": official.get("bpm_base") or 120,
        "bpm": official.get("bpm") or str(official.get("bpm_base") or 120),
        "side": official.get("side") or 0,
        "bg": official.get("bg") or "base_light",
        "audioPreview": official.get("audioPreview") or 0,
        "audioPreviewEnd": official.get("audioPreviewEnd") or 30000,
        "difficulties": [],
    }
    for d in official.get("difficulties") or []:
        item = {"ratingClass": d.get("ratingClass")}
        for k in ("rating", "ratingPlus", "chartDesigner", "jacketDesigner", "ratingClassAlias"):
            if k in d:
                item[k] = d[k]
        entry["difficulties"].append(item)
    return entry


def make_song_pack(zf: zipfile.ZipFile, sid: str, info: dict,
                   official: dict, out_path: pathlib.Path) -> bool:
    """把单首歌写成一个裸 ZIP（一个 ZIP 一首，见模块契约）。

    根目录布局: songlist.json / base.ogg / base.jpg / <slot>.aff
    """
    entry = build_metadata_entry(official, sid)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out_path, "w", zipfile.ZIP_DEFLATED) as out:
        out.writestr("songlist.json",
                     json.dumps({"songs": [entry]}, ensure_ascii=False, indent=1))
        out.writestr("base.ogg", zf.read(info["audio"]))
        if info["jacket"]:
            leaf = pathlib.Path(info["jacket"]).suffix.lower()
            if leaf not in (".jpg", ".jpeg", ".png"):
                leaf = ".jpg"
            out.writestr(f"base{leaf}", zf.read(info["jacket"]))
        for slot, name in sorted(info["aff"].items()):
            out.writestr(f"{slot}.aff", zf.read(name))
    return True


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--songs", help="逗号分隔的曲目 id（冒烟测试）")
    ap.add_argument("--limit", type=int, help="只做前 N 首")
    ap.add_argument("--all", action="store_true", help="全部曲目")
    args = ap.parse_args()

    if not APK.exists():
        print(f"找不到宿主 APK: {APK}", file=sys.stderr)
        return 1

    zf = zipfile.ZipFile(APK)
    songs_index = open_apk_song_index(zf)
    meta = load_official_metadata(zf)
    print(f"APK 内曲目 {len(songs_index)} 个；songlist 注册 {len(meta)} 首")

    # 只取 songlist 注册且资源齐备的曲目
    usable = [sid for sid in meta
              if songs_index.get(sid, {}).get("audio") and songs_index.get(sid, {}).get("aff")]
    usable.sort()
    print(f"资源齐备且在 songlist 的曲目 = {len(usable)} 首")

    if args.songs:
        want = [x.strip() for x in args.songs.split(",") if x.strip()]
        missing = [x for x in want if x not in usable]
        if missing:
            print(f"警告：这些请求的曲目不可用 -> {missing}", file=sys.stderr)
        selected = [x for x in want if x in usable]
    elif args.limit:
        selected = usable[: args.limit]
    elif args.all:
        selected = usable
    else:
        print("请指定 --songs / --limit / --all", file=sys.stderr)
        return 1

    print(f"本次导出 {len(selected)} 首（每首一个 ZIP）\n")

    written = 0
    total_bytes = 0
    for sid in selected:
        out = OUT_DIR / f"{sid}.zip"
        try:
            make_song_pack(zf, sid, songs_index[sid], meta[sid], out)
            written += 1
            total_bytes += out.stat().st_size
        except Exception as exc:  # 单首失败不影响整批
            print(f"  失败 {sid}: {exc}", file=sys.stderr)

    print(f"合计写入 {written} 个 ZIP，共 {total_bytes / 1024 / 1024:.1f} MB")
    if written:
        biggest = max((OUT_DIR / f"{s}.zip").stat().st_size for s in selected
                      if (OUT_DIR / f"{s}.zip").exists())
        print(f"单个最大 {biggest / 1024 / 1024:.1f} MB")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
