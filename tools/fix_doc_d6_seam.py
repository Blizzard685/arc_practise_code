# -*- coding: utf-8 -*-
"""按行号替换 D5D6-实测记录.md 里 §9.9.2 的结论段（用行号定位，避免空白字符匹配问题）。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\D5D6-实测记录.md")

NEW = """**修法：试过两条路，只有一条成立（都留证）**

| 方案 | 离线结果 | 判定 |
|---|---|---|
| **A. 平移切割点**（`find_aligned_cut`） | Δsample **0.52858 → 0.00049** | ✅ **物理上正确**，但**会改变段长** ⇒ 音频比谱面差 d 毫秒、连续循环每圈累积漂移，且要连带重算谱面平移量/物量对账 ⇒ **需需求方拍板** |
| **B. 保长度交叉淡化**（末尾 n 帧与开头 n 帧交叉淡化、末样本钉死为首样本） | 一度读数 Δsample → 0.00000 | ❌ **数学上不成立，已撤**（见下） |

**B 为什么是错的（离线逐帧验证逼出来的，`tools/XfadeVerify.java`，证据
`evidence/d6_xfade_verify.txt`）**：`w=k/(n−1)` 确实让「末样本 == 首样本」，
但**回卷落差随即变成「首样本 − 首样本自身邻域」**（实测又回到几千个量化单位），
而原本的落差只是「首样本 − 末样本」。
⇒ **落差没有消失，只是从「尾部邻域」转移到了「开头邻域」。**
一个只看「末样本 == 首样本」的检测器会被这个假修法骗过去 —— 所以那个 0.00000 的读数
**不能当作达成**；检测口径必须写成「回卷落差」，而不是「末样本相等」。

**过程中的两个实现 bug（都被 `XfadeVerify.java` 抓到，没有上机）**：
① 第一版「边写边混、用 `written`/`off` 当游标」在**小块（chunk=1/7/64）下逐帧不符**；
② `frameLimit` 的取整公式在**输入小于一个块**时退化成 `n+1`，会把 1000 帧的音频
砍成 **65 帧**（丢 93.5%）。两条都固化进了脚本的判定里。

**当前代码状态**：`AudioTools.java` 里**没有任何接缝处理代码**（回退干净、`javac` 通过、
装机后 `songs=568 assets=3551 hooks=OK`）；PC 侧 `tools/d6_loop_probe.py` 保留完整的
检测器与对齐实现，供拍板后落地。

**真机仍未做**：`D6 DoD 2「循环 ≥3 次真机听感无缝」` ❌ 未达成（需要需求方在平板上循环听一次）。
"""


def main() -> int:
    lines = PATH.read_text(encoding="utf-8").split("\n")
    # 找起始行：含 "修法为什么还没落地"
    start = None
    for i, ln in enumerate(lines):
        if "修法为什么还没落地" in ln:
            start = i
            break
    if start is None:
        print("找不到起始行")
        return 1
    # 找结束行：起始行之后第一条以 "### " 开头的行（下一个标题）
    end = None
    for j in range(start + 1, len(lines)):
        if lines[j].startswith("### "):
            end = j
            break
    if end is None:
        print("找不到结束行")
        return 1
    print("替换第 %d..%d 行（共 %d 行）" % (start + 1, end, end - start))
    print("  首行:", lines[start])
    print("  末行:", lines[end - 1] if end - 1 < len(lines) else "<EOF>")
    new_lines = lines[:start] + NEW.split("\n") + lines[end:]
    PATH.write_text("\n".join(new_lines), encoding="utf-8", newline="\n")
    print("已写出")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
