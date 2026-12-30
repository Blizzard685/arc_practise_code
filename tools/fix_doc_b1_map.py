# -*- coding: utf-8 -*-
"""把 B1 的"引擎侧地形图 + 自证机制"补进 计划B-需要反汇编.md。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\计划B-需要反汇编.md")

ADD = """
### 引擎侧地形图（本轮继续钉，全部带地址）

| 地址 | 是什么 | 怎么定位的 |
|---|---|---|
| `0x0085a6b8` | **难度筛选函数**（模块已 hook 的那个） | 按模块签名 `kSigSonglistDifficultyFilter` 扫字节命中 |
| `0x015ce120` | **唯一调用难度筛选的地方**（引擎正是在这里"按难度建曲目列表"） | 扫全代码段的 `bl 0x85a6b8`，只此一处 |
| `0x007771ec` | **按 id 取曲目对象**的函数（`kSigFindSongById`） | 按模块签名扫字节命中；`bl` 调用者 0 处 ⇒ 走函数指针/vtable |
| `0x00535615` | 字符串 `songs/songlist`（真实 VA） | 按内容搜字节 |
| `0x0053c5a1` | 字符串 `songs/packlist` | 同上 |
| `0x005842e1` | 字符串 `songs/unlocks` | 同上 |
| `0x00928590` | 静态初始化函数：**启动时读这三份资产** | `ADRP+ADD` 引用扫描 + 原始反汇编定边界 |
| `0x01b5a4f8` | 资产读取器单例缓存（只构造一次） | `0x1215ac4` 里懒构造 |
| 虚表 `+0x28` | **打开资产**的虚函数槽（模块已 hook） | `_INIT_390` 里 `ldr x9,[x8,#0x28]; blr x9` |

**读曲库的完整序列**（`0x00928590`，都是同一个虚槽）：

```
0x928664 bl 0x1215ac4                        ; 取资产读取器
0x928668 adrp/add "songs/songlist"           ; VA 0x535615，长度 28
0x928680~0x928688 把路径写进局部 std::string
0x92868c ldr x8,[x0] ; ldr x9,[x8,#0x28] ; blr x9   ; ★ 读
0x9286b0 bl 0x1215ac4 ; 0x9286b4 … "songs/packlist"
0x9286fc bl 0x1215ac4 ; 0x928700 … "songs/unlocks"
```

### B1 的自证机制（本轮新增，用来"不靠感觉"判定）

观测到的事实 + 新增的账本，使得 B1 可以被**客观判定**而不是靠"我好像看到了"：

* **事实**：`难度筛选` 钩子在本次进程里、进游戏到标题界面为止**触发 0 次**
  ⇒ 它**只在选曲界面构建列表时**被调用（不是每帧）。
* **新增账本** `src/features/B1Proof.{hpp,cpp}` → 写 `<root>/b1-proof.log`：
  * 面板点「生成」成功 → `面板登记：生成+热重载 第 N 次（模块曲目数=…）`；
  * 之后引擎**第一次**按难度建列表 → `引擎重建：生成后第 1 次按难度建列表 → difficulty=… 传入 … 追加 … 首自制曲`。
* **判定**：账本里出现第二行 ⇒ 生成后引擎**确实重建了列表**、新谱已被追加
  ⇒ 不重启就能看到；只有第一行 ⇒ 引擎没有重建，需要主动触发（继续找
  `0x015ce120` 的调用者）。

> ⚠️ **以前为什么看不出来**：面板的「生成后自动重启游戏」**默认是开的**，
> 生成完必然重启一次 ⇒ "不重启能不能看到"从来没被单独验证过。
> 面板提示已改：要验证 B1 请**先关掉自动重启**，生成后回选曲界面
> **切一次难度或进出一次曲包界面**（引擎只在重建列表时才画我们追加的曲子）。
"""


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    marker = "### 下一步（B1 收尾只差这一问）"
    if marker not in text:
        print("找不到插入点")
        return 1
    if "### 引擎侧地形图" in text:
        print("已存在，跳过")
        return 0
    PATH.write_text(text.replace(marker, ADD + "\n" + marker, 1), encoding="utf-8", newline="\n")
    print("已插入引擎侧地形图与自证机制")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
