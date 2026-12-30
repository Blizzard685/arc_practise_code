# -*- coding: utf-8 -*-
"""修复被 PowerShell 回写吃掉的换行（中文注释与后面的代码挤到同一行）。

现象：UTF-8 的中文注释在本机 GBK 控制台里往返一次后，最后一个汉字的一个字节
把行尾的 \\n 一起吃掉了，于是 `// 注释` 和下一行代码合并 —— javac 报
"cannot find symbol"（声明被注释掉了）。

做法：找"含 // 且 // 之后还出现代码关键字"的行，在最后一个 4 空格以上的
空白处断开，缩进沿用下一行的缩进。
"""
from __future__ import annotations

import pathlib
import re

FILES = [
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeGenerator.java",
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeUi.java",
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\AudioTools.java",
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\SpeedTransform.java",
]

CODE = (r"(?:int|long|short|double|float|boolean|char|byte|String|List<|Map<|File|"
        r"final|if|for|while|return|new|Note|Result|PracticeGenerator|SpeedTransform|"
        r"AudioTools|Matcher|StringBuilder|JSONObject|JSONArray)\b")
SPLIT = re.compile(r"^(?P<comment>\s*//.*?[^\s])\s{4,}(?P<code>" + CODE + r".*)$")


def main() -> int:
    total = 0
    for name in FILES:
        p = pathlib.Path(name)
        if not p.is_file():
            continue
        lines = p.read_text(encoding="utf-8-sig", errors="replace").split("\n")
        out = []
        fixed = 0
        for i, line in enumerate(lines):
            m = SPLIT.match(line)
            if m and "//" in m.group("comment"):
                indent = " " * 8
                if i + 1 < len(lines):
                    nxt = lines[i + 1]
                    indent = nxt[:len(nxt) - len(nxt.lstrip())] or indent
                out.append(m.group("comment"))
                out.append(indent + m.group("code"))
                fixed += 1
                print("  %s:%d 已断开" % (p.name, i + 1))
            else:
                out.append(line)
        if fixed:
            p.write_text("\n".join(out), encoding="utf-8", newline="\n")
            total += fixed
        print("%s: 修 %d 处" % (p.name, fixed))
    print("合计 %d 处" % total)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
