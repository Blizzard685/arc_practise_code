# -*- coding: utf-8 -*-
"""在 D5D6-实测记录.md 的 "## 5. 未达成项" 之前插入 §9.12（删除功能真因 + 重启按钮）。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\D5D6-实测记录.md")

SECTION = """---

## 9.12 第十四轮：删除"显示删了其实没删"的真因 + 重启按钮

需求方反馈：**「只是显示删除，但其实完全没有删除，然后数字也没更新」**。

### 真因（设备日志直接定死，不靠猜）

那次操作留下四行日志：

```
11:20:15 删除当前选中「ah_cyaegha_f_73c9c94c」：OK（剩余 569 首）
11:20:19 删除自制曲 ah_cyaegha_f_0ad9e908：清掉 4 个文件/目录
         （cache/0ad9e908.../ah_cyaegha_f_0ad9e908）
11:20:19 包目录已空，一并删除：cache/0ad9e908...
11:20:19 songs=569 assets=3555 state=READY      ← 数字一点没变
```

⇒ **删除动作本身是成功的**（真删了 4 个条目），但删掉的是**孤儿缓存**：
这个包早被移出 `charts/`（设备上有 `charts_off` / `charts_off2` 两个停用目录），
缓存却还留在 `cache/<hash>/` 里 —— 只有重扫时的清理步骤才会顺带删它。
**删这种条目，曲目数本来就不会变**，用户看到的就是"显示删除、其实没删"。

**为什么会选中孤儿而不是曲库里那首**：两条记录同属一个包（同一段 0-139350 的
Cyaegha），一条带 hash8（`73c9c94c`）、一条不带（`0ad9e908`）。
选择信号给出的 id 不一定正好是快照里那一条 ⇒ `FindSong` 的"核心段前缀匹配"
命中了同一包里的另一条记录。

### 修法：删除必须落到**源包文件**上

| 改动 | 内容 |
|---|---|
| 新增 `ImportedSong::package_path` | 导入时由 `ImportPackage()` 记下 `<charts_dir>/<name>.zip`；**并写进 `index.json` 持久化**（否则缓存命中的启动拿不到它） |
| `DeleteSong` 改为删两样 | ① **源包文件**（这一步才真正让曲目少一首）② `cache/<hash>/` 整目录 |
| `CustomCharts::DeleteSong` 改为**重扫 → 删 → 重扫** | 第一步重扫是必须的：`package_path` 要重扫后才最新；否则可能拿着旧路径去删孤儿（就是上一版踩的坑） |
| 如实报告 | 删完比较 `SongCount()` 前后；**如果数字没变**，就明说"这条是旧包留下的缓存，清掉资源但曲目数不变，请重开面板再删一次"（不再假装删掉了） |
| 列表标出孤儿 | 列表第 5 段返回源包路径；为空 = 孤儿，界面标"（旧缓存，删它曲目数不变）" |

### 顺带：重启按钮（需求方要求）

需求方问"要不要重启你也没说" ⇒ 两处补齐：

- 面板新增 **「重启游戏（让曲库变化生效）」** 按钮（二次确认后走既有的 `restartGame`）；
- 删除结果弹框里写明：**要让曲库/曲包列表也变，需要重启一次**（引擎只在启动时构建曲库），
  并指向那个按钮。原来的"生成后自动重启"开关保持不变。

### 这一轮的另一件事：`CacheDirOf` 也进了可离线验证的头

`CustomChartPaths.hpp` 现在有三个纯函数：`SanitizeId` / `SongCacheDirOf` / `CacheDirOf`
（`CacheDirOf` 带防御：解析不出"像缓存目录"的路径就返回空串，
调用方**不许**拿空串当路径删，否则会误删 `cache/` 本身）。

"""


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    marker = "## 5. 未达成项（如实列出，C3）"
    if marker not in text:
        print("找不到 §5 标记")
        return 1
    if "## 9.12 " in text:
        print("§9.12 已存在，跳过")
        return 0
    PATH.write_text(text.replace(marker, SECTION + marker, 1), encoding="utf-8", newline="\n")
    print("已插入 §9.12")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
