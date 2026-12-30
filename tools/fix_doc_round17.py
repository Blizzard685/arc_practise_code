# -*- coding: utf-8 -*-
"""在 D5D6-实测记录.md 的 "## 5. 未达成项" 之前插入 §9.15（导出藏在哪里 + 官谱误判的加固）。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\D5D6-实测记录.md")

SECTION = """---

## 9.15 第十七轮：导出"跑成功却找不到文件" + 官谱误判的加固

### 9.15.1 删除：**确认已修好**（真机数据）

修复后需求方实测，日志给出生效证据：

```
13:49:12 [CustomChartImporter.cpp:641] 启动清理：待删清单 1 条（坏行 0）
13:49:12 [PendingDeletions.cpp:109] 启动清理：已删除源包 .../charts/cyaegha_FTR_n_1-120_100.zip
13:49:12 [PendingDeletions.cpp:124] 启动清理：已清包缓存 .../cache/0ad9e908...（5 项）
13:49:12 [CustomChartImporter.cpp:644] 启动清理完成：处理 1 条
```

| 指标 | 值 |
|---|---|
| 模块曲目数 | **569 → 567**（两首各删一次） |
| `charts/` 目录 | **569 → 567** |
| 崩溃 | 无（`logcat -b crash` 里仍只有 §9.13 那条 11:37 的历史记录） |

⇒ 两段式删除（登记 → 下次启动执行）**按设计工作**。

### 9.15.2 Ghidra：分析成功了，但**导出脚本一个文件都没写**

Ghidra 自己的日志明确是成功：

```
12:25:47 INFO (HeadlessAnalyzer) REPORT: Analysis succeeded for file: ...libcocos2dcpp.so
12:25:47 INFO (HeadlessAnalyzer) SCRIPT: D:\\vscode-Programs\\ARC\\tools\\ghidra\\ExportReBatch.py
12:25:58 INFO (HeadlessAnalyzer) REPORT: Post-analysis succeeded
12:26:27 INFO (HeadlessAnalyzer) REPORT: Import succeeded
```

**总分析耗时 2695 秒**（`Basic Constant Reference Analyzer` 534 s、`Shared Return Calls` 686 s、
`Stack` 529 s 是大头）。但是 `E:\\arc-work\\re\\out\\` 里**空的**，
且全盘（C:/D:/E: 限深度）找不到 `functions.csv` / `summary.txt`。

⇒ 结论：**分析（最慢那步）已经完成并存在工程里**，只是导出脚本那一次没有产出。
重跑导出不需要重新分析——用 `-process` 即可，几十分钟内完成。

**为此新增了 `tools/ghidra/run-export.ps1`**（只重跑导出、自动设 `JAVA_HOME`/`RE_OUT`、
抓完整输出、并按产物自检，而不是看退出码）。它顺手绕开两个实测踩到的坑：

| 坑 | 现象 | 规避 |
|---|---|---|
| 在 PowerShell 里给 `--%` 传参时带 `2>&1` | cmd 报 **`2>&1 was unexpected at this time.`**（重定向被当字面量传给了批处理） | 用 `Start-Process -RedirectStandardOutput/-RedirectStandardError` 做重定向，**不往命令行里塞 `2>&1`** |
| 写一个含中文注释/`>` 的 `.bat` 包装 | cmd 按 GBK 解析批处理 ⇒ `'锟斤拷涔堢敤' is not recognized` / `'>' was unexpected` | 改用 `.ps1`（按 UTF-8 读），**且文件保持纯 ASCII**（`powershell -File` 会按 ANSI 读脚本，含中文会撕坏字符串） |

### 9.15.3 "好几首 cyaegha 练习谱被标成官谱"—— 模块侧没误判，是**面板读了两次**

**先把模块侧排除掉**：把设备上所有日志扫一遍，找"查询 `ah_...` 却判为否"的组合：

```
（结果为空）
```

即 **模块从来没有把自制曲判成官谱**。日志里能找到的都是正确的：

```
13:49:09 面板查询「ah_cyaegha_f_0ad9e908」是否自制谱：是
```

**面板侧的原因（结构性竞态）**：面板原来**分两次**问模块——

```java
final String[] sel = currentSelection();   // 第 1 次 JNI：拿 id
...
if (!selectionIsCustom()) { ... }          // 第 2 次 JNI：判断是不是自制曲
```

两次调用之间，模块记录的"当前选中"**可能已经被改写**（选曲界面会预加载曲绘、试听 BGM，
`RememberSelectedSong` / `RememberSelectedSongFromAudio` 都会被别的曲子触发）
⇒ 面板拿着 A 的 id、用 B 的判定 ⇒ **自制谱被判成官谱**。

**修法：只问一次、把两件事一起问回来**（原子化，从结构上消除竞态）：

```cpp
// nativeSelectedSongInfo() 现在返回：
//   <可删?0|1> \\t <id> \\t <标题> \\t <来源官谱id> \\t <包文件名>
// 同一次调用里读同一个 id 并当场判断 —— 两者无法分叉
```

面板据此重写：`SongInfo` 一次性拿到"能不能删 + 显示名"；
拒绝时**把模块当时认到的曲目写进弹框**（用户一眼能看出认错没有，而不是以为按钮坏了）。

**另外两处加固**：

* `CustomCharts::DeleteCurrentSelection` 的拒绝日志改成写明"模块认到的是哪首"——
  这是排查此类问题的唯一证据；
* 保留 `nativeSelectionIsCustom()` 给"生成练习谱"那条既有路径用（不改动可用流程）。

**如实说明（C3）**：我**没能从日志里复现**用户看到的那几次"被标成官谱"
（模块日志里 0 条误判），所以这次修的是**已确认存在的竞态 + 把拒绝原因显示出来**。
若再出现，弹框会直接写出模块认到的 id，模块日志也会写明，两边一对即可定性。

"""


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    marker = "## 5. 未达成项（如实列出，C3）"
    if marker not in text:
        print("找不到 §5 标记")
        return 1
    if "## 9.15 " in text:
        print("§9.15 已存在，跳过")
        return 0
    PATH.write_text(text.replace(marker, SECTION + marker, 1), encoding="utf-8", newline="\n")
    print("已插入 §9.15")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
