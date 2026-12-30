#!/usr/bin/env python3
"""给游戏自带的中文子集字体补字形（只增不改）。

游戏字体是被裁过的子集（简体中文那份只有 4064 个字形），角色名里只要有一个字
不在这份子集里，引擎就把那一格画成空白 —— 2026-10-26 实测「大肥鱼」显示成「大 鱼」
就是这个原因（肥 U+80A5 不在子集里，大/鱼 在）。

这里做的事：把缺的字形从一份完整同源字体（Noto Sans SC，OFL 授权）里取出来，
转成 CFF 的三次曲线轮廓，追加进游戏那份字体。原有字形的字节、cmap、宽度一概不动
—— 所以屏幕上已有的文字不会有任何变化，只有原来画不出来的那几个字多出来。

用法：
  检查名字能不能显示：  python tools/font_patch_glyphs.py --check 大肥鱼
  补字形并另存：        python tools/font_patch_glyphs.py in.otf out.otf --chars 肥 --weight 400
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

from fontTools.pens.qu2cuPen import Qu2CuPen
from fontTools.pens.t2CharStringPen import T2CharStringPen
from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont

# 游戏包内简体中文三字重 ← Noto Sans SC VF 的字重值
WEIGHT_TO_NAME = {300: "Light", 400: "Regular", 700: "Bold"}


def _cmap_tables(font):
    return [t for t in font["cmap"].tables if t.isUnicode()]


def codepoints(path: Path) -> set[int]:
    """这份字体覆盖的 Unicode 码点集合（合并所有 Unicode 子表）。"""
    font = TTFont(path)
    covered: set[int] = set()
    for table in _cmap_tables(font):
        covered |= set(table.cmap)
    return covered


def missing_chars(fonts: list[Path], text: str) -> list[str]:
    """返回这批字体里『至少有一份没有』的字符（引擎取字重时会换文件，所以按交集判不安全，
    按并集判太乐观）—— 这里取严格口径：每一份都得有。"""
    cmaps = [codepoints(p) for p in fonts]
    return [ch for ch in dict.fromkeys(text) if ch.strip() and any(ord(ch) not in c for c in cmaps)]


def _next_cid(names: list[str]) -> int:
    used = set()
    for n in names:
        if n.startswith("cid") and n[3:].isdigit():
            used.add(int(n[3:]))
    cid = 1
    while cid in used or cid > 65535:
        cid += 1
    return cid


def _anchor(font, order, tables, hint: str) -> tuple[int, int]:
    """新字形要挂到哪个 FD、给多宽 —— 从字体里**已经存在**的一个汉字抄，别写死。

    FD 决定共用哪套 Private 子程序（HintMask/StemSnap 与偏置都跟着它，挂错会画歪），
    宽度抄同一个字的，字面才和邻居一样占满一格。
    """
    fdselect = font["CFF "].cff.topDictIndex[0].FDSelect
    covered = set()
    for t in tables:
        covered |= set(t.cmap)
    for cp in [ord(hint)] + [c for c in sorted(covered) if 0x4E00 <= c <= 0x9FFF]:
        gid = next((t.cmap[cp] for t in tables if cp in t.cmap), None)
        if gid and gid in order:
            return int(fdselect[order.index(gid)]), font["hmtx"].metrics[gid][0]
    return 0, 1000


def patch(src: Path, dst: Path, chars: str, source_font: Path, weight: int) -> list[str]:
    font = TTFont(src)
    cff = font["CFF "].cff
    top = cff.topDictIndex[0]
    charstrings = top.CharStrings
    order = font.getGlyphOrder()
    tables = _cmap_tables(font)
    covered = set()
    for t in tables:
        covered |= set(t.cmap)

    todo = [ch for ch in dict.fromkeys(chars) if ch.strip() and ord(ch) not in covered]
    if not todo:
        dst.parent.mkdir(parents=True, exist_ok=True)
        font.save(dst)
        return []

    if weight not in WEIGHT_TO_NAME:
        raise SystemExit(f"字重 {weight} 不在映射里（可选 {sorted(WEIGHT_TO_NAME)}）")
    vf = instantiateVariableFont(TTFont(source_font), {"wght": weight}, inplace=False)
    vf_cmap = vf.getBestCmap()
    vf_glyphs = vf.getGlyphSet()
    anchor_fd, advance = _anchor(font, order, tables, next(iter(todo), "一"))
    fdselect = top.FDSelect
    fdarray = top.FDArray

    added = []
    for ch in todo:
        cp = ord(ch)
        if cp not in vf_cmap:
            print(f"  跳过「{ch}」：源字体 {source_font.name} 里也没有", file=sys.stderr)
            continue
        gname = f"cid{_next_cid(order):05d}"
        private = fdarray[anchor_fd].Private
        pen = T2CharStringPen(advance, None)
        qp = Qu2CuPen(pen, max_err=1.0, reverse_direction=True)
        vf_glyphs[vf_cmap[cp]].draw(qp)
        ts = pen.getCharString(gname)
        ts.private = private
        ts.globalSubrs = cff.GlobalSubrs
        # CID 字体的 CharStrings 是"名字→索引 + 索引表"两份，必须一起补
        idx = len(order)
        if getattr(charstrings, "charStringsAreIndexed", False):
            charstrings.charStrings[gname] = idx
            charstrings.charStringsIndex.append(ts)
        else:
            charstrings[gname] = ts
        order.append(gname)
        fdselect.append(anchor_fd)
        font["hmtx"].metrics[gname] = (advance, 0)
        for t in tables:
            t.cmap[cp] = gname
        added.append(ch)

    top.charset = list(order)
    font.setGlyphOrder(order)
    font["maxp"].numGlyphs = len(order)
    dst.parent.mkdir(parents=True, exist_ok=True)
    font.save(dst)
    return added


def count_changed_existing(src: Path, dst: Path) -> int:
    """补丁前后**原有**字形的轮廓逐条比对，返回被改动的个数（必须恒等于 0）。

    这是"只增不改"这条口径的唯一证据：cmap 与 charset 都动了，光比文件大小或比
    字形数看不出来，必须把每个原有字形的 CharString 反编译成指令序列再比。
    """
    def programs(path: Path) -> dict[str, list]:
        font = TTFont(path)
        cs = font["CFF "].cff.topDictIndex[0].CharStrings
        out = {}
        for name in font.getGlyphOrder():
            ts = cs[name]
            # `decompile()` 返回 None，指令序列落在对象自己的 `.program` 上（踩过一次）。
            ts.decompile()
            out[name] = list(ts.program)
        return out

    before, after = programs(src), programs(dst)
    return sum(1 for name, prog in before.items() if after.get(name) != prog)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("src", nargs="?", type=Path)
    ap.add_argument("dst", nargs="?", type=Path)
    ap.add_argument("--chars", default="")
    ap.add_argument("--check", metavar="文本", help="只报哪些字显示不出来")
    ap.add_argument("--fonts", nargs="*", type=Path, default=[], help="--check 用的字体文件")
    ap.add_argument("--source", type=Path,
                    default=Path("C:/Windows/Fonts/NotoSansSC-VF.ttf"))
    ap.add_argument("--weight", type=int, default=400)
    a = ap.parse_args()

    if a.check:
        if not a.fonts:
            print("--check 需要 --fonts 指定至少一份字体文件", file=sys.stderr)
            return 2
        miss = missing_chars(a.fonts, a.check)
        print(f"「{a.check}」→ " + ("全部可显示" if not miss else "显示不出来的字：" + " ".join(miss)))
        return 0 if not miss else 1

    if not a.src or not a.dst or not a.chars:
        ap.error("补字形需要 src dst --chars")
    added = patch(a.src, a.dst, a.chars, a.source, a.weight)
    changed = count_changed_existing(a.src, a.dst)
    print(f"{a.src.name} → {a.dst.name}｜新增字形：{''.join(added) or '（无需新增）'}"
          f"｜原有字形被改动 {changed} 个")
    return 0 if changed == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
