# -*- coding: utf-8 -*-
"""按行号重写 PracticeGenerator.java 里被 GBK 往返破坏的 13 行（含 2 处用户可见字符串）。

为什么不能只靠 tools/fix_java_mojibake.py：这些行里混进了 GBK 私用区字符
（如 U+E100），`line.encode('gbk')` 会直接失败，往返还原不了，只能按原意重写。

代码部分逐字保留（从 repr 抄下来），只重写被破坏的注释/字符串。
用法：python tools/d9_fix_gen_strings.py [--check]
"""
from __future__ import annotations

import pathlib
import re
import sys

P = pathlib.Path(r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeGenerator.java")

FIXED = {
    64: "    // ------------------------------------------------------------ 括号 / 参数",
    66: "    /** 与 openIdx 处的 '(' 配对的 ')' 下标；找不到返回 -1。不能用 lastIndexOf(')')："
        "arc 行末尾的方括号里还有 arctap(...)，会取错。 */",
    80: "    /** 按顶层逗号切参数（忽略括号/方括号内部）。 */",
    115: "    /** §8 的判定块数（边界读法：L ≤ I 记 1）。 */",
    135: "        // 先扫 timing（只认 timinggroup 之外）",
    171: "        // 时间线要按时间排序，并在开头补一个",
    263: "    /** 独立复算：物件裁到 [t0,t1] 后按 §8 重算物量（与生成文本对账用）。 */",
    390: "    /** 切片 + 时间轴平移到 0（timing 点跟着平移）。 */",
    396: "        // t0 处生效的 timing 行（只算 timinggroup 之外）",
    453: "                if (BARE.matcher(s).find()) continue;                 // 未选中的 tap",
    539: '        if (notes.isEmpty()) throw new IOException("这张谱面没有可切片的物件");',
    636: '                title, t0, t1, speed, declared, actual, r.densityExact ? "(精确相等)" : "(不一致)");',
    688: '            entry.put("set", "extend_4");          // 需求方指定：切片等改动曲目放 extend4',
}

GHOST = re.compile("[锛銆鐨涓鍑娴鐢鏄浣犳垜浠鍦ㄥ彲浠ュ彧閭ｄ釜缁撴灉瑗胯矾鐐瑰嚮鐢熸垚鍒犻櫎鏂囦欢璇锋眰]")


def main() -> int:
    check = "--check" in sys.argv
    text = P.read_text(encoding="utf-8", errors="replace")
    lines = text.split("\n")
    print(f"总行数 {len(lines)}")
    bad_before = [i + 1 for i, l in enumerate(lines)
                  if GHOST.search(l) or re.search("[\ue000-\uf8ff\ufffd]", l)
                  or re.search("[\u4e00-\u9fff]\\?", l)]
    print("修复前可疑行:", bad_before)
    for n, new in FIXED.items():
        old = lines[n - 1]
        if old == new:
            continue
        print(f"  {n}: 重写 {len(old)} 字符 -> {len(new)} 字符")
        lines[n - 1] = new
    out = "\n".join(lines)
    bad_after = [i + 1 for i, l in enumerate(out.split("\n"))
                 if GHOST.search(l) or re.search("[\ue000-\uf8ff\ufffd]", l)
                 or re.search("[\u4e00-\u9fff]\\?", l)]
    print("修复后可疑行:", bad_after)
    if check:
        return 0
    P.write_text(out, encoding="utf-8", newline="\n")
    print("已写回", P)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
