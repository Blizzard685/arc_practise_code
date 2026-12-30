#!/usr/bin/env python3
"""新增角色的生成器：`configs/custom_partners.json` → 模块里的两个 `.inc`。

为什么要这张脚本（口径见 evidence/round25/新增角色工具链.md）：
「我给你图片和技能描述和名字，你创建新角色」要能重复，就不能靠人记住
「id 只能挑引擎会问的 0..199 里的空号」「PNG 必须是 895×873 / 170×170」「名册交付要等长」
这几条 —— 每条都在这里变成会拦下来的检查，而不是文档里的一句话。

产物（都在 vendor/ArcHelperModule/src/data/ 下，别手改）：
  PartnerArtBytes.inc      每个角色三张 PNG 的字节数组 `kChar<id>Mp` / `Icon` / `Big`
  CustomPartnerRoster.inc  内嵌名册记录 + 素材表 `kEmbeddedArt`

用法：
    python tools/gen_custom_partners.py                 # 按 manifest 重新生成并全检
    python tools/gen_custom_partners.py --check-only    # 只检查，不落盘
"""
from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import re
import struct
import sys
import tempfile
import zipfile
import zlib

REPO = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "tools"))

import check_roster_merge as crm  # noqa: E402  等长交付的复算与 C++ 同一套规则
import gen_partner_assets  # noqa: E402       字节数组的排版格式与单角色脚本一致

MANIFEST = REPO / "configs/custom_partners.json"
DATA_DIR = REPO / "vendor/ArcHelperModule/src/data"
ART_INC = DATA_DIR / "PartnerArtBytes.inc"
ROSTER_INC = DATA_DIR / "CustomPartnerRoster.inc"
# 原生二进制：跳板表就在这一份文件里（sha 由 verify_profile.py 的 7.0.1f 条目钉住）。
ENGINE_SO = REPO / "vendor/7.0.1f/libcocos2dcpp.so"

GATE_TABLE_VA = 0x4E9741
GATE_TABLE_ENTRIES = 101
GATE_ID_BIAS = 1
GATE_BYTE_REJECTED = 0x08
# 引擎装载循环问到的最大 id：`0x89cd80 cmp w21,#0xc8` ⇒ 0..199（25v 真机 `构造请求共 201 次`
# = −1 与 0..199 对上）。**这跟跳板表有几格是两件事**：表只到 id 99，id ≥ 100 在 `Init` 里
# `cmp w9,#0x64 / b.hi 0xe1a140` 连表都不读，落点与 98 那格 0x08 同一条臂。
ENGINE_ASK_ID_MAX = 0xC8 - 1
# 选人页筛选器里写死的排除 id（实测：在这些 id 上的角色即使造得出来也不进候选）。
SELECT_PAGE_EXCLUDED_IDS = {55, 5, 72, 78, 31, 32, 38, 51, 52, 60, 74, 91, 97}
# 官方资产尺寸（量自发货包 assets/char/ 全量：n=149 张 _mp、n=131 张 _icon、n=133 张 1080/）。
MP_CANVAS = (895, 873)
ICON_CANVAS = (170, 170)
BIG_CANVAS = (1800, 1800)
# 官方**落位**不变量（2026-10-26 逐张量出来的，不是抽样；2026-10-27 按 25p 真机补上 1080 的头顶行）：
#   _mp   脚底行 766 命中 146/149，中心 x 448，人物高众数 680；
#   1080/ 分两簇 —— 等身（高 .943、脚底 .973）与短身（83 号 .622/.811、92 号 .663/.832）。
# 但"贴短身那一簇的框"这件事 25p 真机否证了：83/92 是等身小人，不是 Q 版；把一张头占身高 45% 的
# Q 版图塞进它们脚底 .83 的框，头顶就沉到画布 .170 ⇒ 屏上"只剩上半身"。
# 引擎这一页是**固定倍率**画的（平板实测横 1.667 / 纵 1.669 = 0.75×屏高/960，两轴各自对上）
# ⇒ 画布第 1235 行 = 屏幕底边，与设备无关。等身档守的是官方中位那两行（高 .943 / 脚底 .973）；
# Q 版档守的是**脚底压在屏底折线**（整只含鞋都在屏内），头顶行由人物高决定：
# 官方 n=97 头顶中位 .022（p75 .049）是等身簇量出来的，一张要整只进屏的 Q 版不可能同时守住
# 那一行和屏底线 —— 那要求高 ≈ 1235−40 = 1195，正是 25s 被需求方判"太大了"的那一档（§16.23）。
# 所以 chibi 的 top 带按 `feet − height` 推出来的那一行放（1000 高 ⇒ .128），上限 .16 ≈ 高 940；
# 再往下就是真的沉底了，不是"缩了一点"。
MP_FEET_ROW = 766
MP_FEET_TOLERANCE = 12
BIG_STYLE_BANDS = {
    "full": {"height": (0.82, 1.00), "feet": (0.94, 1.00), "top": (0.00, 0.08), "coverage": (0.15, 0.48)},
    "chibi": {"height": (0.50, 0.70), "feet": (0.60, 0.72), "top": (0.00, 0.16), "coverage": (0.08, 0.28)},
}
# 素材槽位：与 CustomPartners.cpp 的 PartnerArtSlot 一一对应（生成物在命名空间之外
# 定义，引用不到那个 enum，所以表里写数字）。
SLOT_MP, SLOT_ICON, SLOT_BIG = 0, 1, 2
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"

NAME_PATTERN = re.compile(r"^[a-z0-9][a-z0-9_]*$")

# 引擎此刻的语言只有这几种取值（`assets/tl/` 那四个目录名 + 英文本体；读法与见证指令见
# `CustomPartners.cpp` 的 `EngineLanguage` 那段：`*(*(模块+0x1b595c0)+0xe8)`，兜底是就地拼的
# 短串 "en"）。manifest 里 `require_language` 写别的串 ⇒ 那条锁永远不会对上，所以拦下来。
ENGINE_LANGUAGES = ("en", "ja", "ko", "zh-Hans", "zh-Hant")

# 每只角色自己声明的「我们侧实现的能力」（#136）。键 = manifest 里 `abilities` 数组的取值，
# 值 = 生成表里的位，**必须与 `config/PartnerConfig.h` 的 kAbilityAutoplay / kAbilityCustomGauge
# 逐位对上**（生成物在命名空间之外，引用不到那两个常量，所以表里落数字；C++ 那边
# `AbilityFlags` 会把对不上的位 warn 出来并按"没有这个能力"处理）。
#
# 为什么需要这一张表：自动播放与自制技能原来各只认配置里的一颗 id（`target_id` = 98、
# `ability.partner_id` = 98）⇒ 一次只能服务一只角色。需求方的档案里"大肥鱼 = auto play"和
# "克劳德小姐 = 风暴流血 + 宿命光下限"是两只，光靠那两颗 id 装不下。
# 这两项都不是引擎的能力（引擎的字面量表里没有 autoplay；血条融合是我们自己写的），
# 所以不能塞进名册记录那 27 键，只能像英文名、语言锁一样另起一张表。
ABILITY_FLAGS = {"autoplay": 1 << 0, "custom_gauge": 1 << 1, "custom_gauge_hard": 1 << 2}

# 引擎那份简体中文子集字体（真机 2026-10-26：「大肥鱼」画成「大 鱼」，缺 U+80A5 ⇒
# 名字钩子交出去的字节是对的，是字体画不出来）。键 = 包内 assets/Fonts 的文件名，
# 值 = 从完整同源字体实例化时取的字重。
CJK_FONTS = {
    "NotoSansCJKsc-Light.otf": 300,
    "NotoSansCJKsc-Regular.otf": 400,
    "NotoSansCJKsc-Bold.otf": 700,
}
FONT_SOURCE_DEFAULT = pathlib.Path("C:/Windows/Fonts/NotoSansSC-VF.ttf")
# 补丁字体落在这里，tools/ui_build.ps1 重打包时按同名替换进 APK。
FONT_OVERRIDE_DIR = pathlib.Path("D:/arc-work/ui/font_override/assets/Fonts")
FONT_ASSET_PREFIX = "assets/Fonts/"


class Check:
    """检查收集器：FAIL 拦停（不落盘），WARN 只提示（可以继续发货）。"""

    def __init__(self) -> None:
        self.failures: list[str] = []
        self.warnings: list[str] = []

    def fail(self, message: str) -> None:
        self.failures.append(message)

    def warn(self, message: str) -> None:
        self.warnings.append(message)

    def report(self) -> int:
        for message in self.warnings:
            print(f"  WARN  {message}")
        for message in self.failures:
            print(f"  FAIL  {message}")
        return 1 if self.failures else 0


def png_alpha_rows(path: pathlib.Path) -> tuple[int, int, list[bytes]] | None:
    """解出 PNG 的 alpha 通道（每行一段 bytes）。只用 stdlib —— 与 `png_canvas` 同一个理由。

    支持位深 8、颜色类型 0/2/4/6、五种滤波；官方那 400 多张资产全是这一档。
    解不出来返回 None，调用方按"量不了"处理，不拿猜的值去拦人。
    """
    data = path.read_bytes()
    if not data.startswith(PNG_SIGNATURE):
        return None
    pos, idat, ihdr = 8, bytearray(), None
    while pos + 8 <= len(data):
        (length,) = struct.unpack(">I", data[pos:pos + 4])
        kind = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            ihdr = body
        elif kind == b"IDAT":
            idat += body
        elif kind == b"IEND":
            break
        pos += 12 + length
    if not ihdr or not idat:
        return None
    width, height, depth, color, _comp, _filt, interlace = struct.unpack(">IIBBBBB", ihdr[:13])
    if depth != 8 or interlace != 0 or color not in (0, 2, 4, 6):
        return None
    channels = {0: 1, 2: 3, 4: 2, 6: 4}[color]
    alpha_at = 3 if color == 6 else (1 if color == 4 else None)
    try:
        raw = zlib.decompress(bytes(idat))
    except zlib.error:
        return None
    stride = width * channels
    rows, previous = [], bytearray(stride)
    p = 0
    for _ in range(height):
        if p + 1 + stride > len(raw):
            return None
        filter_type = raw[p]
        line = bytearray(raw[p + 1:p + 1 + stride])
        p += 1 + stride
        if filter_type == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 0xFF
        elif filter_type == 2:
            for i in range(stride):
                line[i] = (line[i] + previous[i]) & 0xFF
        elif filter_type == 3:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + previous[i]) >> 1)) & 0xFF
        elif filter_type == 4:
            for i in range(stride):
                a = line[i - channels] if i >= channels else 0
                b = previous[i]
                c = previous[i - channels] if i >= channels else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 0xFF
        rows.append(bytes(line) if alpha_at is not None
                    else bytes([255]) * width)
        if alpha_at is None:
            rows[-1] = bytes([255]) * width
        else:
            rows[-1] = bytes(line[alpha_at::channels])
        previous = line
    return width, height, rows


def png_placement(path: pathlib.Path, threshold: int = 8) -> dict | None:
    """量一张资产的落位：不透明占比、包围盒高/脚底行/中心 x（都按画布归一）。"""
    decoded = png_alpha_rows(path)
    if decoded is None:
        return None
    width, height, rows = decoded
    min_row = max_row = -1
    min_col = width
    max_col = -1
    ink = 0
    for y, row in enumerate(rows):
        xs = [x for x, v in enumerate(row) if v >= threshold]
        if not xs:
            continue
        ink += len(xs)
        if min_row < 0:
            min_row = y
        max_row = y + 1
        min_col = min(min_col, xs[0])
        max_col = max(max_col, xs[-1] + 1)
    if max_row < 0:
        return None
    return {
        "coverage": ink / (width * height),
        "height": (max_row - min_row) / height,
        "top": min_row / height,
        "feet": max_row / height,
        "center_x": (min_col + max_col) / 2 / width,
    }


def png_canvas(path: pathlib.Path) -> tuple[int, int] | None:
    """从 IHDR 直接量宽高（不依赖 PIL —— 装机的 PC 不一定有）。

    PNG 布局：8 字节签名 + 4 字节块长 + 4 字节块名 ⇒ `IHDR` 在 12..16，
    宽高是 IHDR 数据头 8 字节（16..24）。
    """
    data = path.read_bytes()
    if not data.startswith(PNG_SIGNATURE) or len(data) < 24:
        return None
    if data[12:16] != b"IHDR":
        return None
    width, height = struct.unpack(">II", data[16:24])
    return width, height


def load_manifest(path: pathlib.Path) -> dict:
    manifest = json.loads(path.read_text(encoding="utf-8"))
    characters = manifest.get("characters")
    if not isinstance(characters, list):
        raise SystemExit(f"{path.name} 里没有 characters 数组")
    return manifest


def official_records(apk: pathlib.Path) -> list[dict]:
    return json.loads(crm.official_roster(apk))


def gate_cells(so: pathlib.Path) -> bytes:
    data = so.read_bytes()
    return data[GATE_TABLE_VA : GATE_TABLE_VA + GATE_TABLE_ENTRIES]


def build_record(character: dict) -> dict:
    """manifest → 名册记录。键顺序照官方最省的那条（id 20），可选键跟在后面。"""
    stats = character["stats"]
    skill = character.get("skill", {})
    record = {
        "character_id": character["id"],
        "base_character": bool(character.get("base_character", False)),
        "name": character["name"],
        "is_available": False,
        "is_previewable": False,
        "base_frag": stats["base"][0],
        "base_prog": stats["base"][1],
        "base_over": stats["base"][2],
        "max_frag": stats["max"][0],
        "max_prog": stats["max"][1],
        "max_over": stats["max"][2],
        "char_type": int(character.get("char_type", 0)),
        "skill_unlock_level": int(skill.get("unlock_level", 0)),
        "skill_id": skill.get("id", ""),
        "uncap_cores": [],
        "uncap_version_from": character.get("uncap_version_from", "0.0.0"),
        "version_from": character.get("version_from", "0.0.0"),
        "search_strings": list(character["display_names"]),
    }
    if not record["base_character"]:
        record.pop("base_character")
    if character.get("pack_id"):
        record["pack_id"] = character["pack_id"]
    return record


def check_character(
    character: dict,
    official: list[dict],
    cells: bytes,
    apk: pathlib.Path,
    check: Check,
) -> dict:
    cid = character["id"]
    taken = {record["character_id"] for record in official}

    # 1) id 的定义域 = **引擎会问到的那些 id**：装载循环 `0x89cd80 cmp w21,#0xc8` ⇒ 0..199
    #    （25v 真机数过 `构造请求共 201 次` = −1 与 0..199）。跳板表只有 101 格是**另一件事**：
    #    id ≥ 100 在 `Partner::Init` 里 `cmp w9,#0x64 / b.hi 0xe1a140` 连表都不读，
    #    落点与 id 98 那一格（0x08）同一条臂 ⇒ 对象形状与 98 逐字段相同，
    #    进不进数组同样只由我们那层包装的返回值抬升决定（`IsCustomId` 那条，不看表）。
    if not 0 <= cid <= ENGINE_ASK_ID_MAX:
        check.fail(f"id {cid} 不在引擎会问的定义域（0..{ENGINE_ASK_ID_MAX}）里 ⇒ 装载循环根本不会问它")
    if cid in taken:
        check.fail(f"id {cid} 官方名册已经有 ⇒ 不与官方争（会改变别人账号里的画面）")
    if cid in SELECT_PAGE_EXCLUDED_IDS:
        check.fail(f"id {cid} 是选人页写死的排除 id ⇒ 造得出来也不会出现在候选里")

    # 2) 那一格跳板字节：0x08 是"返回 false"（我们靠运行时补丁改 0x00），
    #    其余值官方本来就能造 ⇒ 不需要补丁，也就不会碰引擎一个字节。
    #    id ≥ 100 没有格子 ⇒ 不读、也不需要闸门补丁（越界写表本来就是我们要防的那件事）。
    if 0 <= cid <= GATE_TABLE_ENTRIES - GATE_ID_BIAS - 1:
        cell = cells[cid + GATE_ID_BIAS]
        if cell == GATE_BYTE_REJECTED:
            print(f"  id {cid}：跳板格 = 0x08（全表唯一那一格）⇒ 需要运行时闸门补丁")
        elif cell == 0x00:
            print(f"  id {cid}：跳板格 = 0x00（官方多数角色同一条臂）⇒ 不需要补丁")
        else:
            check.warn(
                f"id {cid}：跳板格 = 0x{cell:02x} ⇒ 走的是官方另一条构造臂"
                f"（0x{0xE1A120 + 4 * cell:x}），标志位组合与 id 99 不同，先确认再上真机"
            )
    elif cid >= GATE_TABLE_ENTRIES - GATE_ID_BIAS:
        print(f"  id {cid}：跳板表没有这一格（引擎问到 {ENGINE_ASK_ID_MAX}，但 id≥"
              f"{GATE_TABLE_ENTRIES - GATE_ID_BIAS} 走 `b.hi` 不读表）⇒ 不需要闸门补丁，"
              f"由构造抬升决定进不进数组；显示名两张表也只有 100 格 ⇒ 名字必须走我们的钩子")

    # 3) 命名：官方约定小写、下划线、无空格。
    name = character["name"]
    if not NAME_PATTERN.match(name):
        check.fail(f"name {name!r} 不符合官方命名（小写字母/数字/下划线）")
    if name in {record["name"] for record in official}:
        check.fail(f"name {name!r} 与官方某条记录重名")

    # 4) 三围：官方 99 条的取值范围，越界说明 manifest 填错了。
    for label, values in (("base", character["stats"]["base"]), ("max", character["stats"]["max"])):
        if len(values) != 3:
            check.fail(f"stats.{label} 必须是 [frag, prog, over] 三个数")
            continue
        for key, value in zip(("frag", "prog", "over"), values):
            low = min(record[f"{label}_{key}"] for record in official)
            high = max(record[f"{label}_{key}"] for record in official)
            if not low <= value <= high:
                check.warn(f"stats.{label}.{key} = {value} 超出官方范围 [{low}, {high}]")

    # 5) search_strings：官方 1..14 项，且第一项是界面显示的中文名。
    strings = character["display_names"]
    if not strings:
        check.fail("search_strings 不能为空（官方 99 条全都有）")
    if len(strings) > max(len(record["search_strings"]) for record in official):
        check.warn(f"display_names 有 {len(strings)} 项，比官方最多的还多")
    # 5b) 英文档：官方把英文名写死在名字分派表的臂体里（`Hikari` 这种 msgid），
    #     我们不改 `.mo` ⇒ 英文只能由显示名钩子自带。缺了它，切英文就是空名字。
    if not character.get("display_name_en"):
        check.fail(
            "缺 display_name_en ⇒ 界面语言是 en（或 `.mo` 没加载）时这个名字会交回空串。"
            "官方英文名不在 search_strings 里，必须单独给。"
        )

    # 5c) 语言锁（#132）：`require_language` = "只有引擎此刻是这一份语言，才把这颗 id
    #     注进解锁名单"。对不上 ⇒ 不注、并把引擎名单里已有的那颗摘掉 ⇒ **引擎自己上锁**
    #     （这条不注的样子有档：`allow_unlock_list=false` = 带锁、点不动）。
    #     空/缺 = 不锁（今天的行为）。串必须在引擎真会给出的那几个取值里，否则这条锁
    #     永远对不上 = 角色永久带锁，那是配置错误，不是功能。
    required = character.get("require_language", "")
    if required and required not in ENGINE_LANGUAGES:
        check.fail(
            f"require_language {required!r} 不是引擎会给出的语言取值（{list(ENGINE_LANGUAGES)}）"
            f"⇒ 这颗锁永远对不上，角色会一直带锁"
        )

    # 5d) 能力标记（#136）：`abilities` = 这只角色自己声明"选中我时要跑哪几项**我们实现的**能力"。
    #     认的取值只有 ABILITY_FLAGS 里那几个；写错（`AutoPlay` / `auto play`）不猜 ——
    #     猜错的后果是"这个角色在选人页被选中时什么也没发生"，那要到真机才看得出来。
    #     空/缺 = 不声明任何能力（与今天只有 98 那一版逐字节一致）。
    abilities = character.get("abilities", [])
    if not isinstance(abilities, list):
        check.fail(f"abilities 必须是数组（现在是 {type(abilities).__name__}）")
        abilities = []
    unknown = [a for a in abilities if a not in ABILITY_FLAGS]
    if unknown:
        check.fail(
            f"id {cid} 的 abilities 里 {unknown} 不是认得的能力"
            f"（只认 {sorted(ABILITY_FLAGS)}）⇒ 这一格不能猜：猜错就是选中时什么也不发生"
        )
    if len(set(abilities)) != len(abilities):
        check.warn(f"id {cid} 的 abilities 有重复项（{abilities}）⇒ 生成时按去重后的那份落表")
    # 血条那两位是**互斥**的两种形状：融合要求把下限写进 `bar+0x40`（死亡阈值），困难要求的
    # 恰恰是那一格保持 0（"归零才判负"）。同时标 = 同一格要两个相反的值，
    # CustomAbility 会按融合走并 warn 出来，所以这里只提醒、不 FAIL（不挡装机）。
    if "custom_gauge" in abilities and "custom_gauge_hard" in abilities:
        check.warn(
            f"id {cid} 同时标了 custom_gauge 与 custom_gauge_hard —— 这两种形状对 "
            f"`bar+0x40` 的要求相反，运行时会按融合那一条走 ⇒ 去掉你不想要的那一位"
        )

    # 6) 三张 PNG 的画布尺寸与格式（引擎按官方尺寸排版，改了会糊/会裁）。
    #    big 可以缺（老 manifest 只有两张）⇒ 只警告，缺的那一槽由 C++ 回落到立绘卡。
    art = character["art"]
    for kind, expected in (("mp", MP_CANVAS), ("icon", ICON_CANVAS), ("big", BIG_CANVAS)):
        if kind not in art:
            if kind != "big":
                check.fail(f"id {cid} 缺 art.{kind} —— 立绘卡与头像两槽是必需的")
                continue
            check.warn(
                f"id {cid} 没有 art.big ⇒ 详情立绘（char/1080/）只能拿 _mp 的字节顶，"
                f"真机上就是「角色偏左上角」（evidence/round25/报告.md §16.4）"
            )
            continue
        path = REPO / art[kind]
        if not path.is_file():
            check.fail(f"{kind} 素材不存在：{art[kind]}")
            continue
        canvas = png_canvas(path)
        if canvas is None:
            check.fail(f"{kind} 不是合法 PNG：{path.name}")
            continue
        if canvas != expected:
            check.fail(
                f"{kind} 画布 {canvas[0]}×{canvas[1]}，官方是 {expected[0]}×{expected[1]}"
                f"（{path.name}）⇒ 先跑 tools/char_assets.py 出规格图"
            )
            continue
        if kind == "big":
            _check_big_placement(check, cid, path, character.get("art_style", "full"))
        elif kind == "mp":
            _check_mp_placement(check, cid, path)
    return build_record(character)


def _check_mp_placement(check: Check, cid: int, path: pathlib.Path) -> None:
    """`_mp` 的脚底行是一条硬不变量（官方 146/149 压在 766），不是"中位参考值"。

    这一条是 2026-10-26 补的：老脚本按"内容高 578"倒推出脚底 703，比官方高 63 px，
    真机上就是需求方说的「位置偏左上角」。
    """
    placed = png_placement(path)
    if placed is None:
        check.warn(f"id {cid} 的 _mp 解不出 alpha ⇒ 落位量不了，只报不猜")
        return
    feet_row = placed["feet"] * MP_CANVAS[1]
    if abs(feet_row - MP_FEET_ROW) > MP_FEET_TOLERANCE:
        check.fail(
            f"id {cid} 的 _mp 脚底行 {feet_row:.0f}，官方 146/149 张压在 {MP_FEET_ROW}"
            f"（差 {feet_row - MP_FEET_ROW:+.0f} px）⇒ 人物在卡里偏上/偏下，"
            f"跑 tools/char_assets.py 重出"
        )


def _check_big_placement(check: Check, cid: int, path: pathlib.Path, style: str) -> None:
    """详情立绘按 manifest 声明的那一簇官方中位验收；对不上簇就是"头大压屏"。"""
    if style not in BIG_STYLE_BANDS:
        check.fail(f"id {cid} 的 art_style={style!r} 不是 {sorted(BIG_STYLE_BANDS)} 之一")
        return
    placed = png_placement(path)
    if placed is None:
        check.warn(f"id {cid} 的立绘解不出 alpha ⇒ 落位量不了，只报不猜")
        return
    band = BIG_STYLE_BANDS[style]
    for key, label in (("height", "人物高占画布"), ("top", "头顶行比"),
                       ("feet", "脚底行比"), ("coverage", "不透明占比")):
        low, high = band[key]
        value = placed[key]
        if not low <= value <= high:
            check.fail(
                f"id {cid} 立绘的{label} {value:.3f} 不在官方 {style} 簇 [{low}, {high}] 内"
                f"（{path.name}）⇒ 换 art_style 或重出图，别手调系数"
            )


def displayed_chars(characters: list[dict]) -> str:
    """真正会上屏的那些字。

    显示名钩子交回的是名册记录自己的 `search_strings[0]`（`CustomPartners.cpp:268-283`），
    所以只有 `display_names[0]` 需要字体供得上；后面几项是搜索词，不上屏。
    """
    out = []
    for character in characters:
        names = character.get("display_names") or []
        if names:
            out.extend(names[0])
    return "".join(dict.fromkeys(ch for ch in out if ch.strip()))


def patch_fonts(apk: pathlib.Path, characters: list[dict], out_dir: pathlib.Path,
                source: pathlib.Path, check: Check, write: bool) -> list[pathlib.Path]:
    """把 `display_names[0]` 里缺的字形补进那三份中文字体，产出替换用的补丁件。

    三条硬口径：① 只增不改（原有字形的轮廓逐条比对必须 0 处不同）；② 补完必须真的能取到那个
    码点；③ 任何一条不满足 = FAIL 拦停 —— 宁可不出包，也不发一个名字显示不出来的角色。
    """
    try:
        import font_patch_glyphs as fpg
    except ImportError as exc:  # fontTools / cu2qu 不在
        check.fail(f"字体这一关没跑（{exc}）—— 装 fontTools 或用 --skip-fonts 明确跳过")
        return []

    required = displayed_chars(characters)
    if not required:
        return []
    if not source.is_file():
        check.fail(f"补字形要用的完整字体不在：{source}（换 --font-source 指一份 Noto Sans SC VF）")
        return []

    written: list[pathlib.Path] = []
    with zipfile.ZipFile(apk) as zip_file:
        names_in_apk = set(zip_file.namelist())
        for font_name, weight in CJK_FONTS.items():
            asset = FONT_ASSET_PREFIX + font_name
            if asset not in names_in_apk:
                check.fail(f"参照包里没有 {asset}，字体检查无从下手")
                continue
            original = zip_file.read(asset)
            with tempfile.TemporaryDirectory() as tmp:
                src = pathlib.Path(tmp) / font_name
                src.write_bytes(original)
                missing = fpg.missing_chars([src], required)
                if not missing:
                    print(f"  字体 {font_name}：「{required}」全在子集里，不动")
                    continue
                print(f"  字体 {font_name}：缺 {''.join(missing)} ⇒ 按字重 {weight} 补")
                if not write:
                    continue
                dst = out_dir / font_name
                added = fpg.patch(src, dst, "".join(missing), source, weight)
                changed = fpg.count_changed_existing(src, dst)
                still = fpg.missing_chars([dst], required)
                if changed:
                    check.fail(f"{font_name}：补丁把 {changed} 个原有字形改动了 ⇒ 丢弃补丁件")
                    dst.unlink(missing_ok=True)
                    continue
                if still:
                    check.fail(f"{font_name}：补完仍缺「{''.join(still)}」（源字体 {source.name} 里也没有）"
                               "⇒ 这个名字造不出来，换一个")
                    dst.unlink(missing_ok=True)
                    continue
                if len(added) != len(missing):
                    check.fail(f"{font_name}：该补 {''.join(missing)}，实际只补进 {''.join(added)}")
                written.append(dst)
    # 其余语种的名字只提示不拦：包内根本没有韩文字体覆盖那几个谚文（实测 18 份全不覆盖）。
    font_cmaps = []
    with zipfile.ZipFile(apk) as zip_file:
        for name in zip_file.namelist():
            if not name.startswith(FONT_ASSET_PREFIX):
                continue
            with tempfile.TemporaryDirectory() as tmp:
                probe = pathlib.Path(tmp) / "probe"
                probe.write_bytes(zip_file.read(name))
                try:
                    font_cmaps.append(fpg.codepoints(probe))
                except Exception:  # 不是 fontTools 读得动的（位图字体之类）⇒ 不参与覆盖判断
                    continue
    for character in characters:
        for extra in (character.get("display_names") or [])[1:]:
            needed = {ord(ch) for ch in extra if ch.strip()}
            if needed and not any(needed <= cps for cps in font_cmaps):
                check.warn(f"id {character['id']} 的备用名「{extra}」包内没有任何一份字体全覆盖"
                           "（只当搜索词，别指望上屏）")
    return written


def check_equal_length(official_bytes: bytes, records: list[dict], check: Check) -> None:
    """等长交付：引擎全库只有一个 AAsset_read 调用点，交付长度不等于申报长度就整份判失败。"""
    official = json.loads(official_bytes)
    existing = {record["character_id"] for record in official}
    merged, appended, _, freed = crm.merge(official_bytes, records, existing)
    if appended == 0:
        check.fail("一条都没并进去（id 撞官方 / 空白腾不出来）")
        return
    if len(merged) != len(official_bytes):
        check.fail(
            f"不是等长交付：合并 {len(merged)} ≠ 官方 {len(official_bytes)} 字节"
        )
    for index, record in enumerate(official):
        if json.loads(merged)[index] != record:
            check.fail(f"官方第 {index} 条（id {record['character_id']}）内容被改动")
            break
    print(
        f"  等长交付：追加 {appended} 条 ⇒ {len(merged)} 字节，"
        f"从字符串外的排版空白里腾出 {freed} 字节"
    )


def emit_art_inc(entries: list[tuple[int, pathlib.Path, pathlib.Path, pathlib.Path | None]]) -> str:
    header = (
        "// 生成文件，别手改 —— 生成器 tools/gen_custom_partners.py"
        "（来源 configs/custom_partners.json）\n"
        "// 重新生成：python tools/gen_custom_partners.py\n"
        "// 为什么要内嵌字节：C1 规定官方资产只读、发货产物字节不能变，"
        "新角色的图只能进我们自己的 libarc_helper.so，\n"
        "// 在 AAssetManager_open 钩子里就地供给（D11：装上就能用）。\n"
        "#pragma once\n\n"
    )
    blocks = []
    for cid, mp, icon, big in entries:
        arrays = [gen_partner_assets.emit_array(f"kChar{cid}Mp", mp.read_bytes(), mp),
                  gen_partner_assets.emit_array(f"kChar{cid}Icon", icon.read_bytes(), icon)]
        if big is not None:
            arrays.append(gen_partner_assets.emit_array(f"kChar{cid}Big", big.read_bytes(), big))
        blocks.append("\n".join(arrays))
    return header + "\n".join(blocks)


def roster_text(records: list[dict]) -> str:
    """内嵌记录的可读形式：数组两空格缩进，标量数组压成一行。

    交付给引擎的是**紧凑**形式（MergeRoster 重新序列化），这里的排版只影响源码可读性，
    不影响字节数 —— 但为了和历史产物对齐，输出保持与旧手写文本逐字节相同。
    """

    def render(value: object, indent: int) -> str:
        pad = " " * indent
        if isinstance(value, dict):
            lines = [
                f'{pad}  "{key}": {render(item, indent + 2)}' for key, item in value.items()
            ]
            return "{\n" + ",\n".join(lines) + f"\n{pad}}}"
        if isinstance(value, list):
            if all(not isinstance(item, (dict, list)) for item in value):
                rendered = ", ".join(json.dumps(item, ensure_ascii=False) for item in value)
                return f"[{rendered}]"
            lines = [f"{pad}  {render(item, indent + 2)}" for item in value]
            return "[\n" + ",\n".join(lines) + f"\n{pad}]"
        return json.dumps(value, ensure_ascii=False)

    return "[\n" + ",\n".join(render(record, 0) for record in records) + "\n]"


def emit_roster_inc(
    records: list[dict],
    entries: list[tuple[int, pathlib.Path, pathlib.Path, pathlib.Path | None]],
    characters: list[dict],
) -> str:
    header = (
        "// 生成文件，别手改 —— 生成器 tools/gen_custom_partners.py"
        "（来源 configs/custom_partners.json）\n"
        "// 每个键为什么是这个值：见 configs/custom_partners.json 里逐角色的 skill.description\n"
        "// 与 evidence/round25/闸门补丁.md；检查由生成器做（id 定义域、跳板格、画布尺寸、"
        "等长交付）。\n"
        "#pragma once\n\n"
        "struct EmbeddedArt {\n"
        "    int character_id;\n"
        "    // 槽位：0=立绘卡 char/NN_mp.png、1=头像 char/NN_icon.png、"
        "2=详情立绘 char/1080/NN.png。\n"
        "    // 取值必须与 CustomPartners.cpp 的 PartnerArtSlot 一致"
        "（这份生成物在命名空间之外，引用不到那个 enum）。\n"
        "    int slot;\n"
        "    const unsigned char *data;\n"
        "    std::size_t size;\n"
        "};\n\n"
        f'inline constexpr std::string_view kExtraPartnerRecords = R"json('
        f"{roster_text(records)}"
        ')json";\n\n'
    )
    rows = []
    for cid, _mp, _icon, _big in entries:
        rows.append(f"    EmbeddedArt{{{cid}, {SLOT_MP}, kChar{cid}Mp, sizeof(kChar{cid}Mp)}},")
        rows.append(f"    EmbeddedArt{{{cid}, {SLOT_ICON}, kChar{cid}Icon, "
                    f"sizeof(kChar{cid}Icon)}},")
        if _big is not None:
            rows.append(f"    EmbeddedArt{{{cid}, {SLOT_BIG}, kChar{cid}Big, "
                        f"sizeof(kChar{cid}Big)}},")
    body = (
        f"inline constexpr std::array<EmbeddedArt, {len(rows)}> kEmbeddedArt = {{\n"
        + "\n".join(rows)
        + "\n};\n\n"
        + emit_display_names_en(characters)
        + emit_language_locks(characters)
        + emit_abilities(characters)
        + emit_skill_texts(characters)
    )
    return header + body


def emit_display_names_en(characters: list[dict]) -> str:
    """英文名单独一张表 —— 它**不能**进名册记录。

    官方的英文显示名不在 `search_strings` 里：那条数组是 [zh-Hans, ja, ko]，英文是
    写死在名字分派表臂体里的一条 msgid 字面量（`Hikari` 这种），再由 `0x144B09C`
    查 `assets/tl/*.mo` 翻成界面语言。我们不改 `.mo`（四份、要重建偏移表 + 重签名），
    所以英文这一档只能由显示名钩子自己带 —— 但绝不进名册记录：记录必须停在官方
    那 27 键之内，否则等长交付与 `--check-only` 都会破。
    """
    rows = []
    for character in characters:
        en = character.get("display_name_en")
        if not en:
            continue
        rows.append(f"    DisplayNameEn{{{character['id']}, "
                    f'{json.dumps(en, ensure_ascii=False)}}},')
    if not rows:
        return ""
    return (
        "struct DisplayNameEn {\n"
        "    int character_id;\n"
        "    const char *text;\n"
        "};\n\n"
        f"inline constexpr std::array<DisplayNameEn, {len(rows)}> kEmbeddedDisplayNamesEn = {{\n"
        + "\n".join(rows)
        + "\n};\n"
    )


def emit_language_locks(characters: list[dict]) -> str:
    """语言锁单独一张表（#132）—— 理由与英文名同一份：**不能进名册记录**。

    `require_language` 不是官方那 27 键之一，塞进 `kExtraPartnerRecords` 会同时破
    "等长交付"与"用了官方没有的键"那条 FAIL。而这一条根本不该让引擎看见：它是**我们**
    在往解锁名单里注 id 的那一刻要用的判据 —— 语言对不上就不注、并把引擎名单里已有的
    那颗摘掉，剩下"带锁、点不动"那一格画面是引擎自己的（`allow_unlock_list=false`
    那一版就是这个样子，取证见 evidence/round25/报告.md §16.15）。

    与英文名那张表不同，这里**一条没标也要生成空表**：C++ 无条件引用 `kEmbeddedLanguageLocks`，
    表不在就是编不过 —— 而"没有角色标语言锁"是完全正常的配置。
    """
    rows = []
    for character in characters:
        required = character.get("require_language", "")
        if not required:
            continue
        rows.append(f"    LanguageLock{{{character['id']}, "
                    f'{json.dumps(required, ensure_ascii=False)}}},')
    return (
        "\nstruct LanguageLock {\n"
        "    int character_id;\n"
        "    // 只有引擎此刻的语言 == 这一串时，才把这颗 id 注进解锁名单；对不上 ⇒ 不注，\n"
        "    // 并把引擎名单里已有的那颗摘掉 ⇒ 角色带锁、点不动（锁的画法是引擎的）。\n"
        '    const char *require_language;\n'
        "};\n\n"
        f"inline constexpr std::array<LanguageLock, {len(rows)}> kEmbeddedLanguageLocks = {{\n"
        + ("\n".join(rows) + "\n" if rows else "")
        + "};\n"
    )


def emit_skill_texts(characters: list[dict]) -> str:
    """技能描述那一格的**我们自己那句中文**（#137）—— 同样不能进名册记录。

    为什么要有这张表：名册那条 `skill_id` 走的是引擎 `.text` 里写死的两条整串链
    （分派 `0x908268` 造能力对象、文案 `0x13E0C04` 出模板），99 个键之外一个都不认
    —— 留空或自造串 ⇒ 能力对象为 null ⇒ 选人页那一格是**一个短横**（需求方报的
    "我们的角色都没有技能描述"就是这一格）。而我们自己的机制（自动播放、融合血条、
    困难 + FAR 不回血）在引擎那 99 把键里**根本没有对应项** ⇒ 想让那一格说出真话，
    只能我们自己把句子交给界面（`PartnerGate::HandleSkillDescUI` 在原函数写完之后
    用引擎自己的 `ui::Text::setString` 覆盖）。
    规矩与 `abilities` 一致：只服务标了的那几号，官方那 99 个 id 不在表里 ⇒ 它们那
    一格仍是引擎自己从 `.mo` 取来的句子；没标的我们的号也不覆盖（引擎给什么看什么）。
    """
    rows = []
    for character in characters:
        skill = character.get("skill") or {}
        text = skill.get("text", "")
        if not text:
            continue
        rows.append(f'    EmbeddedSkillText{{{character["id"]}, "{text}", '
                    f'"{skill.get("text_en", "")}"}},')
    return (
        "\nstruct EmbeddedSkillText {\n"
        "    int character_id;\n"
        "    // 选人页「技能描述」那一格要显示的整句。`text_zh` 一定有；`text_en` 空 ⇒\n"
        "    // 引擎此刻是英文时也交这句（宁可看到中文，也不要看到「-」）。\n"
        '    const char *text_zh;\n'
        '    const char *text_en;\n'
        "};\n\n"
        f"inline constexpr std::array<EmbeddedSkillText, {len(rows)}> kEmbeddedSkillTexts = {{\n"
        + ("\n".join(rows) + "\n" if rows else "")
        + "};\n"
    )


def emit_abilities(characters: list[dict]) -> str:
    """能力表（#136）—— 与英文名、语言锁同一处境：**不能进名册记录**。

    `abilities` 不是官方那 27 键之一，塞进 `kExtraPartnerRecords` 会同时破"等长交付"与
    "用了官方没有的键"那条 FAIL。而这一格本来也不该让引擎看见：它是**我们**在"选中了谁"
    那一刻的判据 —— 自动播放（`PartnerGate`）与自制血条（`CustomAbility`）各自去查这张表，
    查到才动手；官方那 99 个 id 一条都不在表里 ⇒ 它们的行为与今天逐字节一致。

    与语言锁同一规矩：一条没标**也要生成空表**（C++ 无条件引用 `kEmbeddedAbilities`，
    表不在就是编不过）。数字 = `config/PartnerConfig.h` 里那三个 `kAbility…` 常量的位，
    注释里把能力名也写出来，方便人眼对表。
    """
    rows = []
    for character in characters:
        names = sorted({a for a in character.get("abilities", []) if a in ABILITY_FLAGS})
        if not names:
            continue
        flags = sum(ABILITY_FLAGS[name] for name in names)
        rows.append(f"    EmbeddedAbility{{{character['id']}, {flags}}},  "
                    f"// {' + '.join(names)}")
    return (
        "\nstruct EmbeddedAbility {\n"
        "    int character_id;\n"
        "    // 位：1=自动播放（kAbilityAutoplay）、2=自制血条·融合（kAbilityCustomGauge）、\n"
        "    // 4=自制血条·困难（kAbilityCustomGaugeHard）。\n"
        "    // 取值必须与 config/PartnerConfig.h 那三个常量逐位对上（这份生成物在命名空间之外，\n"
        "    // 引用不到它们）；对不上的位由 CustomPartners.cpp 的 AbilityFlags warn 出来并按\n"
        '    // 『没有这个能力』处理。\n'
        "    unsigned int flags;\n"
        "};\n\n"
        f"inline constexpr std::array<EmbeddedAbility, {len(rows)}> kEmbeddedAbilities = {{\n"
        + ("\n".join(rows) + "\n" if rows else "")
        + "};\n"
    )


def main(argv=None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--manifest", type=pathlib.Path, default=MANIFEST)
    parser.add_argument("--check-only", action="store_true", help="只跑检查，不写生成物")
    parser.add_argument("--font-out", type=pathlib.Path, default=FONT_OVERRIDE_DIR,
                        help="补丁字体落到这里，ui_build.ps1 再替换进 APK")
    parser.add_argument("--font-source", type=pathlib.Path, default=FONT_SOURCE_DEFAULT,
                        help="取字形用的完整同源字体（Noto Sans SC VF）")
    parser.add_argument("--skip-fonts", action="store_true",
                        help="明确跳过字体缺字这一关（跳过 = 可能发一个显示不出来的名字）")
    args = parser.parse_args(argv)

    manifest = load_manifest(args.manifest)
    apk = pathlib.Path(manifest["reference_apk"])
    so = REPO / manifest.get("engine_so", "vendor/7.0.1f/libcocos2dcpp.so")
    if not apk.is_file():
        raise SystemExit(f"找不到参照包：{apk}（官方名册与素材尺寸都以它为准）")
    if not so.is_file():
        raise SystemExit(f"找不到原生二进制：{so}（跳板表要逐字节核对）")

    official = official_records(apk)
    cells = gate_cells(so)
    if len(cells) != GATE_TABLE_ENTRIES:
        raise SystemExit("跳板表读不全，检查放弃")

    check = Check()
    records: list[dict] = []
    entries: list[tuple[int, pathlib.Path, pathlib.Path, pathlib.Path | None]] = []
    seen_ids: set[int] = set()
    for character in manifest["characters"]:
        records.append(check_character(character, official, cells, apk, check))
        cid = character["id"]
        if cid in seen_ids:
            check.fail(f"manifest 里 id {cid} 出现两次")
        seen_ids.add(cid)
        big = character["art"].get("big")
        if not character["art"].get("mp") or not character["art"].get("icon"):
            continue  # check_character 已经 FAIL（缺必需槽位），这里不再收集素材
        entries.append(
            (
                cid,
                REPO / character["art"]["mp"],
                REPO / character["art"]["icon"],
                REPO / big if big else None,
            )
        )

    # 记录本身的形状必须落在官方 27 键之内、16 个必填键全齐。
    mandatory = set(official[0])
    for record in official[1:]:
        mandatory &= set(record)
    union: set[str] = set()
    for record in official:
        union |= set(record)
    for record in records:
        missing = mandatory - set(record)
        extra = set(record) - union
        if missing:
            check.fail(f"id {record['character_id']} 缺官方必填键：{sorted(missing)}")
        if extra:
            check.fail(f"id {record['character_id']} 用了官方没有的键：{sorted(extra)}")

    check_equal_length(apk_roster_bytes(apk), records, check)

    if args.skip_fonts:
        check.warn("--skip-fonts：字体缺字这一关没跑 ⇒ 名字可能上屏成空白（本轮实测就是这样）")
    else:
        if not args.check_only:
            args.font_out.mkdir(parents=True, exist_ok=True)
        patch_fonts(apk, manifest["characters"], args.font_out, args.font_source,
                    check, write=not args.check_only)

    print(f"检查：{len(records)} 个自定义角色 ｜ 官方 {len(official)} 条 ｜ "
          f"闸门表 {len(cells)} 格（{so.name} sha256 "
          f"{hashlib.sha256(so.read_bytes()).hexdigest()[:8]}…）")
    status = check.report()
    if status or args.check_only:
        return status

    ART_INC.parent.mkdir(parents=True, exist_ok=True)
    ART_INC.write_text(emit_art_inc(entries), encoding="utf-8", newline="\n")
    ROSTER_INC.write_text(
        emit_roster_inc(records, entries, manifest["characters"]), encoding="utf-8", newline="\n"
    )
    print(f"wrote {ART_INC.relative_to(REPO)} ({ART_INC.stat().st_size} B)")
    print(f"wrote {ROSTER_INC.relative_to(REPO)} ({ROSTER_INC.stat().st_size} B)")
    return 0


def apk_roster_bytes(apk: pathlib.Path) -> bytes:
    return crm.official_roster(apk)


if __name__ == "__main__":
    raise SystemExit(main())
