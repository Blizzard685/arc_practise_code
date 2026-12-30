# -*- coding: utf-8 -*-
"""把 B1 的当前状态（实现完成、待解锁验证）写进 计划B 顶部与 总结 文档。"""
from __future__ import annotations

import pathlib

PLAN = pathlib.Path(r"D:\vscode-Programs\ARC\计划B-需要反汇编.md")
SUM = pathlib.Path(r"D:\vscode-Programs\ARC\总结-AB现状与遗留.md")

STATUS = """> ## 🔵 B1 当前状态（2026-10-04 晚）
>
> **引擎侧分析：已完成**（入口地址、资产读取槽、重建列表的调用点，全部带地址，见下）。
> **自证机制：已实现并装机**（`b1-proof.log` 账本 + 钩子触发计数）。
> **唯一还剩的一件事：解锁平板做一次 30 秒验证** ——
> 平板现在锁着屏（截图全黑），引擎侧实时信号只能等解锁后才有。
>
> 验证步骤（面板提示里也写了）：
> 1. 面板上**关掉「生成后自动重启游戏」**（它默认是开的 —— 这正是以前看不出 B1 效果的原因）；
> 2. 生成一条练习谱（任意曲子，切片或变速都行）；
> 3. 回选曲界面，**切一次难度**（或在曲包之间进出一次）；
> 4. 看 World Extend 4 的 PST 里有没有新谱。
>
> 无论结果如何，`<模块根>/b1-proof.log` 都会留下客观记录：
> * 只有 `面板登记：…` ⇒ 引擎**没有**重建列表（要继续找 `0x015ce120` 的调用者并主动触发）；
> * 出现 `引擎重建：生成后第 1 次…追加 N 首自制曲` ⇒ **引擎确实重建了**、新谱已被追加
>   ⇒ B1 达成（再补"连点 3 次都正常、无崩溃"即可收尾）。

"""


def main() -> int:
    t = PLAN.read_text(encoding="utf-8")
    marker = "# 计划 B · **需要反汇编**才能解决的问题（材料已到）"
    if marker not in t:
        print("找不到 计划B 标题")
        return 1
    if "B1 当前状态" not in t:
        t = t.replace(marker, marker + "\n\n" + STATUS.rstrip() + "\n", 1)
        PLAN.write_text(t, encoding="utf-8", newline="\n")
        print("计划B 已更新状态块")

    s = SUM.read_text(encoding="utf-8")
    old = "### 材料状态 —— 🔄 重做中（位置已按你的要求放回 E: 盘）"
    if old in s and "B1 已开工" not in s:
        s = s.replace(old, "### 材料状态 —— ✅ 已到齐；B1 已开工（引擎侧分析完成，待解锁验证）\n\n"
                           "（历史：前两次分别因命令坑与 E: 掉盘丢失，第三次在 E: 跑通。）\n\n"
                           "#### 占位标题（下面表格保留）\n" + old, 1)
        SUM.write_text(s, encoding="utf-8", newline="\n")
        print("总结 已更新")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
