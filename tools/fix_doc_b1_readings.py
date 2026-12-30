# -*- coding: utf-8 -*-
"""把 B1 本轮的确证读数与地形图补进 计划B-需要反汇编.md。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\计划B-需要反汇编.md")

ADD = """
### 🔴 B1 实测读数（2026-10-04 晚，含一条被推翻的假结论）

| 读数 | 结论 |
|---|---|
| `注册表覆盖检查：自制曲 559 首，引擎注册表里查不到 0 首` | ✅ **新谱确实在引擎的曲目注册表里**。`FindRuntimeSong` 对全部 559 首都能查到记录。 |
| 同上，但在**装机时**问 | ❌ `559/559 全查不到` —— **假结论**。原因：装机发生在资产层初始化早期，那时 registry 还没被 `songs/songlist` 填好。**教训：探针要挂在"曲库已就绪"的时刻（难度筛选钩子），不要挂在装机点。** |
| 新包 `anokumene_FTR_t_0-114677_100.zip` 的 `songlist.json` | `id=anokumene_FTR_t_0-114677_100`、**`set=extend_4`**、`side=0` ⇒ 包元数据**正确**。 |
| 模块 `CustomChartImporter.cpp:1457` | 模块**确实会读** `set`；`CustomSongInfo.set` 为空串只表示"该包没写 set"（原版 `anokumene.zip` 就没写）。 |
| 16:53 那次生成后的资产请求 | 模块日志里**新谱的资产访问记录 = 0 条** ⇒ 选曲界面根本没画它。 |
| 16:53 那次生成后的列表重建 | `难度筛选第 18/21/22 次 difficulty=0 传入 25 首`，追加 109 首 ⇒ **追加成功了，但没用**。 |

### ⇒ B1 的症结（一句话）

**新谱登记在册，但引擎的曲库数据集在启动时解析完、之后不再更新。**
`难度筛选` 钩子拿到的是引擎**已经算好的列表**，我们往里追加条目不会让 UI 画出新曲
（实测：引擎重建了列表、追加了 109 首，却从未请求新谱资产）。

⇒ 要做的是**在生成后让引擎重新解析一次合并曲库**（而不是再往列表里塞条目）。

### 重载的着力点（已定位，未接线）

| 项 | 地址 | 依据 |
|---|---|---|
| **曲库装载器（幂等）** | **`0x1057FB0`** | 开头 `ldrb w8,[x0,#0x20]; cbz w8, load; mov w19,#-1` ⇒ **已加载就直接返回 -1**，即它自己设计上允许被再调一次 |
| 它调用解析器的位置 | `0x10582D0`（`bl 0xCCE050`） | 扫 `bl 0xcce050` 的两处之一 |
| 解析器 | `0xCCE050`（对象方法，`x0`=解析器对象） | 函数内 `FUN_01215AC4` + 读 `songs/songlist` |
| 解析器对象工厂（单例） | `0x1215AC4`，缓存 `0x1B5A4F8`，虚表 `0x1B36E98` | 懒构造 + 析构清空 |
| 读 `songs/songlist` 的返回点 | `0x105F0F8` | profile 的 `songlist_asset_loader_caller`；紧跟 `bl AAssetManager_open` |
| 曲目注册表 | `0x1BC28F0` → 对象；`+0x40`/`+0x78`/`+0x8F0` | profile 的 `song_registry_global`，与独立反汇编一致 |
| **未找到** | 装载器 `0x1057FB0` 的**持有者/调用者** | 它既无 `bl` 调用者、也无指针/重定位引用（`find_calls_to.py` + `find_pointer_to.py` 都是 0），所以要么由间接跳转进入，要么 `x0` 由调用方栈上构造 —— **这是接线前唯一还缺的一块** |

### 记录结构（从转储里读出来的字段名）

引擎的曲目记录里含 ASCII 字段名：`set`、`bg`、`source_id`、`end_pack`（长字符串片段）、
以及 `155/59`、`1.9`、`en`（本地化）等。记录以 `std::string` 开头（SSO 形态，首字节=长度<<1），
其后是若干指针与整数。⇒ 记录布局可用 `tools/decode_record_dump.py` 逐字段还原。

⚠️ **注意**：`0x105EEF8` 不是函数入口（无 `bl`、无指针引用），早先按序言猜边界时切错了；
真正的装载器是 `0x1057FB0`。
"""


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    marker = "### 下一步（B1 收尾只差这一问）"
    if marker not in text:
        print("找不到插入点")
        return 1
    if "B1 实测读数" in text:
        print("已存在，跳过")
        return 0
    PATH.write_text(text.replace(marker, ADD + "\n" + marker, 1), encoding="utf-8", newline="\n")
    print("已补入 B1 实测读数与重载着力点")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
