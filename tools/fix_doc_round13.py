# -*- coding: utf-8 -*-
"""在 D5D6-实测记录.md 的 "## 5. 未达成项" 之前插入 §9.11（第十三轮）。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\D5D6-实测记录.md")

SECTION = """---

## 9.11 第十三轮：删除功能改成"删当前选中的那首" + Ghidra 失败定位 + 闪退证据

### 9.11.1 删除功能不可用（需求方反馈）—— 两个真原因

**① 列表是空的（最直接的原因）**：生成器写的 `songlist.json` 里**没有 `source_id`**，
而第一版过滤条件要求它非空 ⇒ 一条都列不出来。

**② 用法不对**：需求方要的是**像「添加练习曲」那样** —— 在选曲界面把光标停到要删的谱面上，
回面板点一下就行，而不是在一个长列表里翻。

**改法（按需求方口径重做）**：

```
「删除当前选中的练习谱面」按钮
  → currentSelection()（引擎报出的当前选曲，与「添加练习曲」同一个信号）
  → 不是自制曲 ⇒ 直接拒绝："当前选中的是官方谱面…官方曲目与资产一律不动"
  → 是自制曲   ⇒ 二次确认（显示**可读标题**）→ 删除 → 回报剩余曲目数
```

**顺手补的三处工程细节**：

| 问题 | 处理 |
|---|---|
| 引擎给的 id 是导入器派生的 `ah_<简称>_<hash8>`，人看不懂 | 新增 JNI `nativeSelectedSongInfo()`，由模块查快照返回 `<id>\\t<标题>\\t<来源官谱id>`，确认框显示标题 |
| id 形态可能不止一种（派生 id vs 包名） | `CustomChartManager::FindSong()`：先精确匹配，再按"包名 → 派生 id"匹配（比对"核心段"，天然容忍派生时的长度截断） |
| `SanitizeId` 只在 Importer.cpp 的匿名命名空间里 | 提到 `CustomChartPaths.hpp`（纯函数、可离线验证），与 Importer 里的实现**逐字等价** |

**仍然保留**逐条挑着删的列表入口（次要路径：选中的那首不好找时用）。

### 9.11.2 Ghidra 反汇编失败：**是我给的命令有问题**

需求方跑出的报错原文：

```
ERROR Abort due to Headless analyzer error: Directory not found: E:\\arc-work\\re\\proj
java.io.FileNotFoundException: Directory not found: E:\\arc-work\\re\\proj
        at ghidra.framework.project.DefaultProjectManager.createProject(DefaultProjectManager.java:99)
```

**根因**：`-deleteProject` **不能用在"还不存在的工程"上** —— Ghidra 只在**已存在的
工程目录**上接受它。而我上一条命令只建了 `out`、没建 `proj` ⇒ 它既要新建工程、
又被 `-deleteProject` 挡住 ⇒ 直接 abort。

**修好的命令**（先建目录、第一次不加 `-deleteProject`）：

```powershell
$env:JAVA_HOME='D:\\jdk17-temurin\\jdk-17.0.20.1+1'
New-Item -ItemType Directory -Force -Path E:\\arc-work\\re\\proj, E:\\arc-work\\re\\out | Out-Null
cd D:\\ghidra_10.4_PUBLIC\\support
.\\analyzeHeadless.bat --% E:\\arc-work\\re\\proj ArcEngine7 -import D:\\arc-work\\re\\libcocos2dcpp.so -scriptPath D:\\vscode-Programs\\ARC\\tools\\ghidra -postScript ExportReBatch.py
```

文档已同步（**含按报错原文排错的对照表**）：`工具\\Ghidra导出-你要做的一步.md`、
`tools\\ghidra\\反编译一次跑完.md`、`交接文档.md` 的 B 线小节。

### 9.11.3 闪退：**三天日志里 0 次崩溃（证据）**

| 检查 | 结果 |
|---|---|
| `/data/tombstones` 最新 | 仍是 **2026-10-01 15:34**（设备时间已是 10-04 11:1x）⇒ 这三天没有原生崩溃 |
| 设备侧常驻 `logcat`（10-01 23:16 起持续写入，累计 387 MB） | 搜 `FATAL EXCEPTION / signal 11 / SIGSEGV / ANR in moe.inf.arc` ⇒ **只命中 1 处，而且是我自己那条 grep 命令** |
| `logcat -b crash` | 空 |

⇒ **结论（C3/C4）**：这三天、这个构建上，**没有捕捉到任何一次崩溃**。
"偶尔闪退"要么发生在 10-01 22:00 之前的旧构建上（那时确实有两个真崩溃：
`OggEncoder` 栈溢出、坏 AFF 开局 GL 空指针），要么是我这边抓不到的现象
（被系统杀后台 / 回到桌面 / 黑屏这类不算 native crash）。

**下一步**：logger 已改成**分卷**（`-r 8192 -n 2`，最多约 24 MB）常驻，
下次出现时按时间点取对应文件即可定性。

"""


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    marker = "## 5. 未达成项（如实列出，C3）"
    if marker not in text:
        print("找不到 §5 标记")
        return 1
    if "## 9.11 " in text:
        print("§9.11 已存在，跳过")
        return 0
    PATH.write_text(text.replace(marker, SECTION + marker, 1), encoding="utf-8", newline="\n")
    print("已插入 §9.11")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
