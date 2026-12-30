# -*- coding: utf-8 -*-
"""在 D5D6-实测记录.md 的 "## 5. 未达成项" 之前插入 §9.14（删除全部报失败的真因）。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\D5D6-实测记录.md")

SECTION = """---

## 9.14 第十六轮：删除"全部显示失败"的真因 —— 索引读取没回填 `package_path`

需求方反馈：**「没有删除成功，没有闪退但是都显示删除失败」**（延迟删除那版）。

### 真因（模块日志 + 把 index.json 拉到 PC 上解析，两步定死）

**① 日志里每一条失败都给了同一句原因**：
```
12:16:07 删除当前选中「ah_cyaegha_f_73c9c94c」：FAILED（剩余 569 首）
         这首歌没有记下源包信息（老索引）id=...：请重启一次游戏让它补全，再删。
12:16:27 删除当前选中「ah_cyaegha_f_4afd793f」：FAILED（剩余 569 首）  （同上）
```

**② 把设备上的 `cache/index.json` 拉到 PC 解析**：
```
包数=569  歌曲数=569
ah_cyaegha_f* 命中: 6
 包=cyaegha_FTR_n_1-120_090.zip  id=ah_cyaegha_f_73c9c94c
   package_path=''  ← 空
   audio_path=.../cache/73c9c94c.../ah_cyaegha_f_73c9c94c/base.ogg
缺 package_path 的歌曲数: 569        ← **全部**都缺
```

⇒ **`WriteIndex` 从来没有把 `package_path` 写进歌曲条目**（我上一轮只加了字段与
`SongFromJson` 的读取，忘了写入侧），所以"缓存命中的启动"（走索引）拿到的
`package_path` 永远是空 ⇒ 删除一律被自己那道"没有源包信息"的检查挡下。

**这也解释了 §9.12 的现象**：那时 `package_path` 同样为空，删除退化成了"只清缓存"，
于是删掉的是孤儿缓存、曲目数不变。

### 修法：索引读取时**回填**（而不是只写索引）

在 `TryLoadIndex` 里，把从索引还原的每首歌补齐定位信息：

```cpp
if (song.package_path.empty()) {
    song.package_path = (charts_dir / name).string();   // 包名就是索引条目自己的 name
}
song.hash = hash;    // 索引的歌条目不存 hash（包级才存）⇒ 无条件回填
```

**为什么回填比"改写索引"更好**：`WriteIndex` 是按 `audio_path` 里的 hash 把歌归到包上的，
而索引条目**本来就同时有 `name` 与 `sha256`** ⇒ 这两项可以精确还原，
不需要磁盘格式变更，**老索引（已经写坏的）也能立刻修好**，不用等下一次全新导入。

### 验证（我自己做的，不需要需求方动手）

装了带该修复的构建、重启游戏后：

| 检查 | 结果 |
|---|---|
| 把设备上的 `index.json` 重新拉下来解析 | **歌曲数 569 / 缺 `package_path` = 0**（修前是 569） |
| 启动 | `songs=569 assets=3555 state=READY`、`hooks=OK` |
| 崩溃 | 无新增（`logcat -b crash` 里只有 §9.13 那条 11:37 的历史记录） |

### 同步加固的两处

* `CustomChartManager::DeleteSong` 的注释升级为**硬约束**：它直接删文件，
  **只允许在"引擎还没有引用这些资源"时调用**（当前唯一调用者是启动阶段的延迟删除）；
  运行期删除必须走"登记 → 下次启动"。
* 失败路径新增**定位诊断日志**（`待删定位：id=… hash=… package_path=… audio_path=…`）——
  这次就是靠"把字段打出来"才在两分钟内定位，而不是靠猜。

"""


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    marker = "## 5. 未达成项（如实列出，C3）"
    if marker not in text:
        print("找不到 §5 标记")
        return 1
    if "## 9.14 " in text:
        print("§9.14 已存在，跳过")
        return 0
    PATH.write_text(text.replace(marker, SECTION + marker, 1), encoding="utf-8", newline="\n")
    print("已插入 §9.14")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
