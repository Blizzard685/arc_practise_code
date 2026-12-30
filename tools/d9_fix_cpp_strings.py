# -*- coding: utf-8 -*-
"""按行号重写 C++ 源码里被 GBK 往返破坏的注释（AssetVirtualizer.cpp / CustomChartImporter.cpp）。

只动注释行，逐行整体替换；代码行不碰。用法：python tools/d9_fix_cpp_strings.py [--check]
"""
from __future__ import annotations

import pathlib
import re
import sys

FIXES = {
    r"D:\vscode-Programs\ARC\vendor\ArcHelperModule\src\features\AssetVirtualizer.cpp": {
        595: '// 最近一次被引擎请求的谱面（选曲界面选中哪首、哪个难度，引擎就会来问这个路径）。',
        596: '// 练习面板用它把"当前选中的曲子/难度"作为默认值 —— 需求方反馈过',
        597: '// "在 552 首的下拉里找歌太难找"。',
        1208: '// ---------------------------------------------------------------- JNI: 练习面板',
        1210: '// 练习面板（classes4.dex 里的 com.arcpractice.PracticeUi）用它把"游戏当前选中的',
        1211: '// 曲子/难度"作为默认值，省得在 552 首的下拉里翻。返回值形如 "arcahv|2"，',
        1212: '// 引擎还没问过任何谱面路径时返回 null。',
        1213: '// 放在 arc_helper 命名空间里，才能访问上面匿名命名空间里的那几个全局量；',
        1214: '// extern "C" 保证符号名仍是 Java_com_arcpractice_PracticeUi_nativeCurrentSelection。',
    },
    r"D:\vscode-Programs\ARC\vendor\ArcHelperModule\src\manager\custom_chart"
    r"\CustomChartImporter.cpp": {
        104: "// means the archive root, so only root-level entries qualify \u2014 never a",
        1288: "// ambiguous, so report it and pin the choice to `songlist` \u2014 otherwise the",
    },
}

BAD = re.compile("[\ue000-\uf8ff\ufffd]|[锛銆鐨涓鍑娴鐢鏄浣犳垜浠鍦ㄥ彲浠ュ彧閭ｄ釜缁撴灉]")


def main() -> int:
    check = "--check" in sys.argv
    for name, fixes in FIXES.items():
        p = pathlib.Path(name)
        lines = p.read_text(encoding="utf-8", errors="replace").split("\n")
        before = [i + 1 for i, l in enumerate(lines) if BAD.search(l)]
        for n, new in fixes.items():
            old = lines[n - 1]
            if old != new:
                print(f"  {p.name}:{n} 重写 {len(old)} -> {len(new)} 字符")
                lines[n - 1] = new
        out = "\n".join(lines)
        after = [i + 1 for i, l in enumerate(out.split("\n")) if BAD.search(l)]
        print(f"{p.name}: 修前 {before} 修后 {after}")
        if not check:
            p.write_text(out, encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
