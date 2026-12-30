# -*- coding: utf-8 -*-
"""同一处修复，落到 Python 参考实现（tools/d5_speed.py）。

变速会给弧长做物量匹配微调，而 arctap 是独立四舍五入的 ⇒ 弧尾的 arctap
可能落到 arc 终点之外（实测平板生成的谱 6 处、源谱 0 处），
引擎对这些"没有载体的 arctap"会空指针闪退。修法：把弧的终点延长到最后一个 arctap。
"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\tools\d5_speed.py")

OLD = """        # 语句尾部（配对右括号之后的一切）：可能是 `;`，也可能是
        # `[arctap(t1),arctap(t2)];`。**必须原样保留**，只把方括号里的
        # arctap 时刻按 1/s 缩放。"""
NEW = """        # 语句尾部（配对右括号之后的一切）：可能是 `;`，也可能是
        # `[arctap(t1),arctap(t2)];`。**必须原样保留**，只把方括号里的
        # arctap 时刻按 1/s 缩放。
        #
        # ⚠️ 缩放完还要保证 arctap 落在 arc 的 [start,end] 内：弧长做过"物量匹配"
        # 微调（可能缩短几 ms），arctap 却是独立四舍五入的，于是弧尾的 arctap
        # 可能掉到终点之外。实测平板生成的谱出现 6 处（源谱 0 处），
        # 引擎遇到这种"没有载体的 arctap"会直接空指针闪退。
        # 处理：把弧的终点延长到最后一个 arctap。"""


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    if OLD not in text:
        print("!! 未找到注释锚点")
        return 1
    text = text.replace(OLD, NEW, 1)

    # 在 arctap 替换之后延长弧尾
    anchor = """            new_tail = ARCTAP_RE.sub(repl, tail)
            if new_tail != tail:
                changed = True
            suffix = new_tail"""
    patched = """            new_tail = ARCTAP_RE.sub(repl, tail)
            if new_tail != tail:
                changed = True
            suffix = new_tail
            # arctap 必须落在弧内：必要时把弧尾延到最后一个 arctap
            if name == "arc" and len(args) >= 2:
                try:
                    end_now = int(args[1].strip())
                    taps = [int(mo.group(1)) for mo in ARCTAP_RE.finditer(suffix)]
                    if taps and max(taps) > end_now:
                        args[1] = str(max(taps))
                except (ValueError, IndexError):
                    pass"""
    if anchor not in text:
        print("!! 未找到 arctap 替换锚点")
        return 1
    text = text.replace(anchor, patched, 1)
    PATH.write_text(text, encoding="utf-8", newline="\n")
    print("d5_speed.py 已修复")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
