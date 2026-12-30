#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""设定页行文案的字形覆盖闸门（缺陷 d：游戏切成英文后 practice 页糊成豆腐块）。

行文案给两份（zh/en），两份的字体来源不同，失败法也不同：
  · zh 那份由引擎**按语言挑**的 CJK 字体画（`zh-Hans` → NotoSansCJKsc-*）；
  · en 那份只要混进一个非 ASCII 字，英文下就踩回没有中文字形的 L2-*。
所以两份都要对着**发货包里真实的字体**量，不靠人眼 —— 这一条就是那个量法。

它只认一种写法：行文案一律走 `{"中文", "English"}`（`L10n` / `PickLang`）。
所以另外钉一条**条数**（`EXPECT_PAIRS`）：绕过这个写法的行不会进样本，但会让条数对不上 ⇒
这条闸门自己失效的时候会说出来了，而不是安静地绿。

用法：
  python tools/check_row_text_fonts.py [--src 路径] [--fonts 目录] [--apk 发货包] [--dump]
"""
import io
import os
import re
import sys
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEF_SRC = os.path.join(REPO, "vendor", "ArcHelperModule", "src", "features", "SettingsPage.cpp")
DEF_FONTS = "D:/arc-work/_agent_tmp/fonts"

# 每种语言下引擎实际会用的字体（`0xDB56CC` 的四个分支；mode 0/1/2 = Regular/Light/Bold 系）。
EXPECT = {
    "zh": ["NotoSansCJKsc-Regular.otf", "NotoSansCJKsc-Light.otf", "NotoSansCJKsc-Bold.otf"],
    "en": ["L2-Semibold.ttf", "L2-Light.ttf", "L2-Regular.ttf"],
    # 这一行是**缺陷本体的量化**：若不按语言门控，英文下引擎会拿 L2 画我们那份中文文案。
    "en(若不门控)": ["L2-Semibold.ttf", "L2-Light.ttf"],
    # 另外两份只当对照：它们就是"为什么只有 zh-Hans 留中文"的那半边证据。
    "zh-Hant(对照)": ["NotoSansCJKtc-Regular.otf", "NotoSansCJKtc-Light.otf"],
    "ko(对照)": ["NanumBarunGothic-Regular.otf", "NanumBarunGothic-Light.otf"],
}

# 只有这两行是**判据**；带 (对照)/若不门控 字样的几行只负责把缺口打出来，不参与失败判定。
MUST_ZERO = ("zh", "en")

# 抓到的条数也要钉住：这一条抓的**只有** `{"中文", "English"}` 这一种形状，
# 所以"某行文案绕过这个写法"在别处是看不见的 —— 条数一变就是它在提醒。
# 数的是 `pages` 里 10 行的 33 条（标题/说明/取值）+ 建页循环里 5 条动态取值 = 38。
# 增删行时**必须**连这一格一起改，否则这条闸门就变成"永远绿"。
EXPECT_PAIRS = 38

PAIR = re.compile(r"\{\s*\"((?:[^\"\\]|\\.)*)\"\s*,\s*\"((?:[^\"\\]|\\.)*)\"\s*\}")
REGION_START = "const std::vector<std::vector<RowPlan>> pages"
REGION_END = "if (values.empty()) values.emplace_back"


def unescape(s):
    return s.encode("utf-8").decode("unicode_escape").encode("latin-1").decode("utf-8")


def region(src_text):
    if REGION_START not in src_text or REGION_END not in src_text:
        raise SystemExit("[闸门自身失败] 源文件里找不到行文案区间的两个锚点，"
                         "改名或挪位置了 ⇒ 这条闸门已经失效，别信它的绿色")
    a = src_text.index(REGION_START)
    b = src_text.index(REGION_END, a)
    # 注释行要**整行扔掉**：区间里有注释掉的死行（`//   {RowKind::Toggle, "红蓝谱", …}`），
    # 它的 `{"a", "b"}` 形状与真行一模一样，混进样本会把覆盖量算虚（样本变大、缺口虚高）。
    kept = []
    for line in src_text[a:b].split("\n"):
        if line.strip().startswith("//"):
            continue
        kept.append(line)
    return "\n".join(kept)


def collect(src_text):
    return [(unescape(z), unescape(e)) for z, e in PAIR.findall(region(src_text))]


def load_cmaps(fonts_dir):
    from fontTools.ttLib import TTFont
    out = {}
    for name in {f for names in EXPECT.values() for f in names}:
        p = os.path.join(fonts_dir, name)
        if not os.path.exists(p):
            raise SystemExit("[闸门自身失败] 字体不在 %s：%s ⇒ 先从发货 APK 解出 assets/Fonts"
                             % (fonts_dir, name))
        f = TTFont(p)
        out[name] = f.getBestCmap()
        f.close()
    return out


def main():
    src = DEF_SRC
    if "--src" in sys.argv:
        src = sys.argv[sys.argv.index("--src") + 1]
    fonts_dir = DEF_FONTS
    if "--fonts" in sys.argv:
        fonts_dir = sys.argv[sys.argv.index("--fonts") + 1]
    if "--apk" in sys.argv:  # 直接以发货包为唯一字体来源，避免"盘上的副本过期"
        apk = sys.argv[sys.argv.index("--apk") + 1]
        fonts_dir = _extract_from_apk(apk)
        print("[字体来源] %s 内 assets/Fonts" % apk)
    else:
        print("[字体来源] %s" % fonts_dir)

    pairs = collect(io.open(src, encoding="utf-8").read())
    if not pairs:
        raise SystemExit("[闸门自身失败] 一条行文案都没抓到 ⇒ 判据没跑起来，不是通过")
    if len(pairs) != EXPECT_PAIRS:
        raise SystemExit("[失败] 抓到 %d 条行文案，预期 %d 条 ⇒ 有行绕开了「中文/英文」成对写法，"
                         "或者增删了行没同步 EXPECT_PAIRS（哪种都得先弄清楚，别改数字交差）"
                         % (len(pairs), EXPECT_PAIRS))
    if "--dump" in sys.argv:  # 自查用：闸门到底抓了哪些串，一眼看完
        for z, e in pairs:
            print("  <<%s>> | <<%s>>" % (z, e))
        return 0
    zh = {c for z, _ in pairs for c in z}
    en = {c for _, e in pairs for c in e}
    print("行文案 %d 条 ｜ 中文那份 %d 个非 ASCII 字 ｜ 英文那份 %d 个非 ASCII 字"
          % (len(pairs), len([c for c in zh if ord(c) > 0x7E]),
             len([c for c in en if ord(c) > 0x7E])))

    cmaps = load_cmaps(fonts_dir)
    problems = []
    non_ascii_en = sorted({c for c in en if ord(c) > 0x7E})
    if non_ascii_en:
        problems.append("英文那份含非 ASCII 字：%s" % "".join(non_ascii_en))

    for lang, names in EXPECT.items():
        chars = en if lang == "en" else zh
        for name in names:
            miss = sorted({c for c in chars if ord(c) not in cmaps[name]})
            note = "  ← 必须为 0" if lang in MUST_ZERO else ""
            print("%-16s %-30s 样本 %3d 缺 %2d  %s%s"
                  % (lang, name, len(chars), len(miss), "".join(miss), note))
            if miss and lang in MUST_ZERO:
                problems.append("%s 字体 %s 缺 %d 字：%s" % (lang, name, len(miss), "".join(miss)))

    if problems:
        print("\n[失败] %d 条" % len(problems))
        for p in problems:
            print("  - " + p)
        return 1
    print("\n[通过] 两份文案在各自语言实际用到的字体下都画得出来")
    return 0


def _extract_from_apk(apk):
    import tempfile
    tmp = tempfile.mkdtemp(prefix="row_fonts_")
    with zipfile.ZipFile(apk) as z:
        for n in z.namelist():
            if n.startswith("assets/Fonts/") and n.endswith((".otf", ".ttf")):
                with z.open(n) as f, open(os.path.join(tmp, os.path.basename(n)), "wb") as o:
                    o.write(f.read())
    return tmp


if __name__ == "__main__":
    sys.exit(main())
