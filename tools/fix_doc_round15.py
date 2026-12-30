# -*- coding: utf-8 -*-
"""在 D5D6-实测记录.md 的 "## 5. 未达成项" 之前插入 §9.13（删除崩机真因 + 延迟删除 + Ghidra PNG 噪音）。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\D5D6-实测记录.md")

SECTION = """---

## 9.13 第十五轮：删除功能**把游戏搞崩了**（真因 + 修法）+ Ghidra"PNG 报错"其实是噪音

### 9.13.1 删除导致闪退 —— 决定性证据（tombstone + 模块日志 + 符号）

需求方反馈："你写的删除现在问题大了，使用之后闪退了"。三样证据拼起来，因果链完整：

**① tombstone_26（2026-10-04 11:37:56）**
```
signal 6 (SIGABRT), code -1 (SI_QUEUE)
#00 libc.so (abort+160)
#05 libcocos2dcpp.so (__cxa_throw+124)
#06 libarc_helper.so +0x116814      ← **我们的 .so**
```

**② 用未 strip 的 .so 反查那个地址**
```
$ llvm-addr2line -f -C -e build/obj/local/arm64-v8a/libarc_helper.so 0x116814
arc_helper::CxaThrowTracer::CxaThrowHook(void*, void const*, void (*)(void*))
  src/features/CxaThrowTracer.cpp:121
```
⇒ 崩在 `libarc_helper` 里**是我们自己的 `__cxa_throw` 追踪钩子**（它只负责记录再转交原函数）。
**结论：这个崩溃不是"我们的代码算错了"，而是"游戏里有个 C++ 异常没人接"**，
我们的钩子只是恰好站在那一步上。

**③ 那个异常是什么 + 谁引起的（模块日志，同一进程 pid 26491）**
```
11:37:54.893 删除自制曲 ah_cyaegha_f_ee64c8ca 完成：源包=<未记录> 清理 0 项
11:37:55.057 throw type=19AudioProvider_error            ← 引擎找不到音频
11:37:55.059 throw type=St9exception → 未捕获 ⇒ abort
11:37:55.198 删除完成：ah_cyaegha_f_ee64c8ca ⇒ 曲目数 569 → 569（+0）
```
`AudioProvider_error` 是引擎"音频打开失败"时抛的类型。**我们刚把这首歌的缓存目录
（`cache/<hash>/<id>/base.ogg`）删掉了**，而**引擎在选曲界面就已经持有那首歌的资源引用**
（试听 BGM 已加载）⇒ 下一次要用它就没有了 ⇒ 抛异常 ⇒ 没人接 ⇒ SIGABRT。

**⇒ 根因：游戏跑着的时候，不能删它已经引用的资源。**（我在 §9.12 里只想到"删对文件"，
没想到"删的时机"，这是本轮的教训。）

### 9.13.2 修法：**两段式删除（登记 → 下次启动时真删）**

| 阶段 | 做什么 | 为什么不这样不行 |
|---|---|---|
| ① 点删除（游戏运行中） | **只登记**：往 `<cache_dir>/pending-deletes.txt` 追加一行 `<包文件名>\\t<包hash>`，**一个文件都不删** | 此时引擎持有引用；且这样做也不必立刻重扫（重扫本身也有风险） |
| ② **启动阶段**（`CustomChartImporter::Import()` 开头，曲库建立之前） | 读清单 → 删源包 + 清包缓存 → 删清单 | 此刻引擎**还没有任何引用**，删掉之后本次导入根本不会看到那些包 ⇒ 不可能再被引用 |

配套设计：

* 清单解析带**防误删**：包名/hash 必须是 `[A-Za-z0-9_.-]` 且不等于 `.`/`..`，
  否则整行丢弃并计数（坏行数会打进日志）；最多 512 行。
* 面板文案改成 **「删除当前选中的练习谱面（重启后生效）」**，
  确认框里直接写明"为什么不是立刻删"，结果弹框给「现在重启 / 稍后重启」两个按钮。
* 新增文件：`src/manager/custom_chart/PendingDeletions.{hpp,cpp}`（纯文件操作，独立可测）。

### 9.13.3 Ghidra 的 `ERROR Invalid PNG data` —— **是噪音，分析没失败**

需求方看到这一行以为失败了：

```
ERROR Invalid PNG data at 00512720 (PngDataType)
```

**实测确认它无害**（我查了当时的真实状态）：

| 检查 | 结果 |
|---|---|
| `java` 进程 | 还活着（11:40 启动，占用约 3.8 GB） |
| CPU 推进 | **20 秒内 CPU 时间涨 20.6 秒**（跑满一个核）⇒ 正在分析 |
| 工程锁 | `E:\\arc-work\\re\\proj\\ArcEngine7.lock` 存在（工程被占用） |
| `E:\\arc-work\\re\\out` | 空 —— **正常**：导出脚本是分析全部结束之后才跑 |
| `application.log` | 只有两行 `PngDataType` ERROR，**没有任何 Java 异常栈** |

`PngDataType` 是 Ghidra 自动分析里的"图像数据"分析器：它会把二进制里可疑的块当 PNG
试一下，不是就记一行 ERROR。**它不中断分析** —— 用户贴的输出里紧接着就是
`INFO ANALYZING all memory and code`，说明已经进到最慢的那一步。

⇒ 文档已更新（`工具\\Ghidra导出-你要做的一步.md`、`tools\\ghidra\\反编译一次跑完.md`）：
**"长久没输出 + 这行 PNG ERROR" = 正常等待**；用 `Get-Process java` 看 CPU 是否在涨；
**只有 `Abort due to Headless analyzer error` / Java 异常栈才是真失败**。

"""


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    marker = "## 5. 未达成项（如实列出，C3）"
    if marker not in text:
        print("找不到 §5 标记")
        return 1
    if "## 9.13 " in text:
        print("§9.13 已存在，跳过")
        return 0
    PATH.write_text(text.replace(marker, SECTION + marker, 1), encoding="utf-8", newline="\n")
    print("已插入 §9.13")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
