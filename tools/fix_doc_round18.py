# -*- coding: utf-8 -*-
"""在 D5D6-实测记录.md 的 "## 5. 未达成项" 之前插入 §9.16（导出终于成功 + 两个脚本缺陷）。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\D5D6-实测记录.md")

SECTION = """---

## 9.16 第十八轮：Ghidra 导出**终于成功** —— 真因是 Jython 2 的 ASCII 限制

### 9.16.1 导出失败的真因（这次抓到了 stderr）

前三次尝试都"分析成功、导出没产物"。这次把 `analyzeHeadless` 的 **stderr 单独抓出来**，
真因一眼可见：

```
SyntaxError: Non-ASCII character in file
  'D:\\vscode-Programs\\ARC\\tools\\ghidra\\ExportReBatch.py', but no encoding declared
```

* **Ghidra 10.4 用 Jython 2.7（Python 2）**，Python 2 默认按 **ASCII** 解码源文件；
* 我的 `ExportReBatch.py` 带**中文注释** ⇒ 解析阶段直接 SyntaxError
  ⇒ **整个导出脚本一行都不执行**；
* 而 Ghidra 的应用日志只写 `Post-analysis succeeded`（它认为"后置脚本阶段结束了"），
  **真正的报错只在 stderr** ⇒ 前两次白跑了两轮分析（2695 s + 1932 s）。

**修法**：在 `ExportReBatch.py` 的**第 1 行**加 PEP 263 声明
`# -*- coding: utf-8 -*-`（声明只在第 1/2 行生效，放第 7 行无效 —— 我第一次就放错了）。

**顺带修好的两个"抓错"**（都写进 `tools\\ghidra\\run-export.ps1`）：

| 坑 | 现象 | 规避 |
|---|---|---|
| 在 PowerShell 里给 `--%` 传参时带 `2>&1` | cmd 报 `2>&1 was unexpected at this time.` | 用 `Start-Process -RedirectStandardOutput/-RedirectStandardError`，**不往命令行塞 `2>&1`** |
| 含中文的 `.bat` 包装 | cmd 按 GBK 解析 ⇒ `'锟斤拷涔堢敤' is not recognized` | 用 `.ps1`，且**文件保持纯 ASCII**（`powershell -File` 按 ANSI 读脚本） |

### 9.16.2 导出结果（第一版产物，有缺陷但可用）

```
[re-export] symbols: 626709          ← 但在 symbols.csv 里 Label 占 368k、Function 只有 31.7k
[re-export] functions: 54471
[re-export] keyword-named functions: 11
[re-export] string-referencing functions of interest: 0
[re-export] decompile targets: 32 (cap 20000)
[re-export] decompiled files: 32 (failed 0)
[re-export] elapsed: 59.3 s
```

产物：`functions.csv`（3.4 MB / 54471 个函数）、`symbols.csv`（18.2 MB / 626709 条）、
`calls.csv`（5.9 MB 调用边）、`decomp\\*.c`（32 个）、`summary.txt`。
**`strings_xrefs.csv` 只有表头** —— 见下面的缺陷 ②。

### 9.16.3 第一版脚本的两个缺陷（都在导出脚本里，已定位）

**缺陷 ①：函数名匹配不到 C++ 类名。**
`functions.csv` 里搜 `songlist|packlist` ⇒ **0 条**。原因不是"符号被剥光了"，而是：

* 引擎是静态链接 + strip，但**RTTI 的类型名字符串还在 `.rodata` 里**，形态是
  `15SongSelectScene`、`17SongSelectionCell`（长度前缀 + 类名）；
* Ghidra 的 `fm.getFunctions(True)` 给出的是 `FUN_00a0bbf0` 这类自动名，
  **不会**把 RTTI 名字当成函数名；
* ⇒ 我原来那套"在**函数名**里搜 `PackListLayer`"的思路，对**剥了符号的静态二进制无效**。

**缺陷 ②：`strings_xrefs.csv` 走了 `listing.getDefinedData()`，在 strip 过的 .so 上返回空。**
实测该文件只有表头一行。但字符串**并没有丢** —— 它们在 `symbols.csv` 里以
Ghidra 自动标签的形式存在：

```
00635615,Label,s_songs/songlist_00635615      ← 地址 00635615，内容 "songs/songlist"
0063c5a1,Label,s_songs/packlist_0063c5a1
0063544d,Label,s_[PACKLIST]_0063544d
```

⇒ 即 `s_<内容>_<8 位十六进制地址>`（内容被截到 32 字符）。**从标签就能还原"内容 + 地址"**。

### 9.16.4 补的两件工具（替代有缺陷的那两段）

| 工具 | 作用 |
|---|---|
| `tools/ghidra/collect_string_labels.py` | 从 `symbols.csv` 的 `s_...` 标签里还原"字符串内容 + 地址"，可按正则过滤（实测：`s_` 标签总数 **17998**，`songlist/packlist/songselect` 类命中 **187** 条） |
| `tools/ghidra/ExportXrefs.py` + `run-xrefs.ps1` | 对**已分析好的工程**做定点查询：给若干字符串地址 → 找**引用它们的函数** → 把这些函数（+ 一层调用者）反编译出来。**这才是 B1 要的"入口点"** |

### 9.16.5 B1 的入口候选（已定位到字符串，正在查引用者）

```
00635615  "songs/songlist"      ← 引擎读曲库资产的字符串
0063561b  "songlist"
0063c5a1  "songs/packlist"
0063c5a7  "packlist"
0063544d  "[PACKLIST]"
0061f939  "Variety[PACKLIST]"
```

下一步：`run-xrefs.ps1` 把这些地址的**引用函数**拉出来，再从 `calls.csv` 往上追"谁解析、
谁存储"，最后写成"**入口地址 + 结构偏移 + 调用方式**"（B1 的 DoD 要求）。

> **纪律提醒（写给自己）**：拿到引用者之后要先确认它确实是"读资产 → 解析 → 存储"这条链，
> **不许**看到函数名像就改代码（A1 已经栽过一次）。

"""


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    marker = "## 5. 未达成项（如实列出，C3）"
    if marker not in text:
        print("找不到 §5 标记")
        return 1
    if "## 9.16 " in text:
        print("§9.16 已存在，跳过")
        return 0
    PATH.write_text(text.replace(marker, SECTION + marker, 1), encoding="utf-8", newline="\n")
    print("已插入 §9.16")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
