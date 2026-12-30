# -*- coding: utf-8 -*-
"""把 B1 的本轮反汇编结论写进 计划B-需要反汇编.md（替换掉旧的那一节）。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\计划B-需要反汇编.md")

OLD_HEAD = "# 计划 B · **需要反汇编**才能解决的问题（材料已到）"
NEW_HEAD = "# 计划 B · **需要反汇编**才能解决的问题（材料已到）"

B1_NEW = """## B1 · 生成完**不重启**就能看到新谱（引擎侧真解）—— 当前最急

**现状**：模块侧热重载成功（`songs=557→567`），但**引擎启动时把曲库解析进内存，之后不再读资产**
（日志里重载后再无 `Serving merged songlist`）⇒ 不重启看不到新谱。

### 已钉死的结论（全部带地址，2026-10-04 本轮）

**① 曲库是"静态初始化时读一次"的** —— 这是"热重载看不到新谱"的直接原因：

```
0x009281b0  _INIT_390（模块 init_array 里的静态初始化函数）
  0x928664  bl  0x1215ac4            ; 取「资产读取器」单例
  0x928668  adrp/add x8, "songs/songlist"   ; 真实 VA = 0x00535615
  0x928678  mov  w10, #0x1c          ; std::string 长度 = 28
  0x92868c  ldr  x8, [x0]            ; x0 = 资产读取器
  0x928690  ldr  x9, [x8, #0x28]     ; ★ 虚表 +0x28 = 「打开资产」
  0x92869c  blr  x9
  0x9286b4  ...                      ; 同法读 "songs/packlist"（真实 VA = 0x0053c5a1）
  0x928700  ...                      ; 同法读 "songs/unlocks"（真实 VA = 0x005842e1）
```

**② 「打开资产」的槽位与单例**：

| 项 | 值 | 说明 |
|---|---|---|
| 资产读取器单例缓存 | **`0x01b5a4f8`**（`FUN_01215ac4` 里的 `[adrp 0x1b5a000 + 0x4f8]`） | 取用函数 `0x1215ac4`：`ldr x8,[x20]; cbnz …` 为空才 `new(0xd0)` 并写回 ⇒ **只构造一次** |
| 读取器的虚表 | 存于 `0x01b36e98`（`add x8,x8,#0xe98`） | 虚表指针写在对象头 |
| **打开资产的虚函数槽** | **虚表 `+0x28`** | 上面 `blr x9` 那一步。**这就是模块已经 hook 的资产打开点** |
| 调用约定 | `(this=资产读取器, arg1=&std::string 路径)` | 路径对象布局：`[+0]` = SSO/长度标志，`[+1]` = 长度，`[+2..]` = 字符 |

**③ 读三次的完整清单**（都是同一个虚槽）：`songs/songlist`(28) → `songs/packlist`(28) → `songs/unlocks`(26)。

### 下一步（B1 收尾只差这一问）

> **解析出来的曲库存到哪块内存？**
> 拿到它就只剩"在生成新谱后刷新那块内存"这一件事。

已经定位到"收下资产数据"的下游调用（`_INIT_390` 内、紧随三次读取之后）：

```
0x928650  bl  0xf81c80          ; 每次读取前的准备
0x928654  bl  0x1853ca0         ; 返回 bool
0x928658  tbz w0,#0, 0x928b64   ; 失败就跳过整个曲库初始化
0x92865c  sub x19, x29, #0xc0   ; ★ x19 = 局部结果区（后面被反复写）
0x928660  bl  0x11a7430         ; 「收下/解析」候选
0x928664  bl  0x1215ac4         ; 取资产读取器
0x928668  ...                   ; 读 songlist
0x9286b0  bl  0x1215ac4
0x9286b4  ...                   ; 读 packlist
```

⇒ **下一轮的靶子**：`0x1853ca0`、`0x11a7430`，以及 `0x928658` 那个条件之后
（`0x9286xx` 起）往 `x19` 与各全局量写的动作。目标：找出"曲库对象"的指针，并确认它的成员布局。

### ⚠️ 两个"别再用"的坑（本轮实测踩过，代价是几轮来回）

| 坑 | 现象 | 正确做法 |
|---|---|---|
| **Ghidra 的函数边界/名字不可信** | `functions.csv` 说 `_INIT_390` 只有 1280 字节，但三处资产引用在 +0x4b8/+0x504/+0x550，后两处**超出声明范围**；把 0x928668 交给 Ghidra 反编译，**得到的函数体里没有那三条字符串** | 用 `tools/ghidra/find_function.py`（原始反汇编找 `stp x29,x30` 序言 / `ret` 定边界） |
| **`symbols.csv` 里 `s_<内容>_<hex>` 标签的 hex 不是字符串地址** | 按它读内存得到乱码；据此做 xref 会指向完全无关的函数（实测把 `std::__time_get_storage` 报成曲库加载函数） | 用 `tools/ghidra/find_string_va.py` **按内容搜字节**拿真实 VA（`songs/songlist` = `0x00535615`） |
| Ghidra 反编译在这个库上整体不可用 | 多个不同地址反编译出来是**同一个 locale 函数**（`_INIT_390` / `_INIT_416` / `__time_get_storage` 内容一模一样） | 以 `llvm-objdump` 原始反汇编为准；Ghidra 只用它导出的 CSV |

> 结论：**这个 strip 过的静态库上，能用的是"机器码扫描 + objdump"这条线**
> （`find_string_va.py` → `find_addr_refs.py` → `find_function.py`），Ghidra 的价值只在
> `functions.csv` / `calls.csv` 的**大规模索引**，具体结论必须用 objdump 复核。

### 可用工具（本轮新建，都在 `tools/ghidra/`）

| 工具 | 用途 |
|---|---|
| `find_string_va.py` | 按内容搜字符串 → 真实虚拟地址（解析 ELF program header 建立偏移↔VA） |
| `find_addr_refs.py` | 纯字节扫 `ADRP+ADD` → 找出"谁引用了这个地址" |
| `find_function.py` | 按序言/`ret` 定函数边界 → 整段 objdump |
| `collect_string_labels.py` | 从 `symbols.csv` 的 `s_...` 标签批量取字符串（**注意地址不可信**，只用来拿文本） |
| `DecompAddrs.py` / `run-decomp.ps1` | 定点反编译（加 **`-noanalysis`**，否则 2G 堆 OOM） |
| `ExportXrefs.py` / `run-xrefs.ps1` | 按地址找引用者并反编译（**结果需 objdump 复核**） |
| `query_calls.py` | 把 `calls.csv`/`functions.csv` 当查询引擎 |

**DoD**：生成 → 不重启 → 返回选曲界面，新谱立刻出现；连点 3 次生成都正常，无崩溃。

**纪律**：结论必须写成"入口地址 + 结构偏移 + 调用方式"（C4）；拿不到就如实说（C3）；
**不许凭猜改代码**（A1 栽过一次）。
"""


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    start = text.find("## B1 · ")
    end = text.find("## B2 · ")
    if start < 0 or end < 0 or end <= start:
        print("找不到 B1/B2 段落边界（start=%d end=%d）" % (start, end))
        return 1
    new = text[:start] + B1_NEW + "\n" + text[end:]
    PATH.write_text(new, encoding="utf-8", newline="\n")
    print("已替换 B1 段落（%d 字符 -> %d 字符）" % (end - start, len(B1_NEW)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
