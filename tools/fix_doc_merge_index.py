# -*- coding: utf-8 -*-
"""把"文件与技术索引"的全部内容合并进 交接文档.md（用户要求：写在交接文档里）。

插入两节：
  §5.5 全部文档清单（按用途分组，含大小与作用）
  §6.5 技术索引（9 项技术：是什么 / 用在哪 / 入口在哪个文件）
不新建独立文件。
"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\交接文档.md")

DOC_INVENTORY = """### 5.5 全部文档清单（根目录 24 份 .md，按用途分组）

> 查找更快的方式：**按"我现在想干什么"查** ——
> 项目是什么/红线 → §0 + `纪律.md`；现在该做什么 → §4 + `计划B-需要反汇编.md`；
> 某功能做没做完 → `总结-AB现状与遗留.md` / `进展说明.md` / `多D计划.md`；
> 改物量/变速/切片口径 → `D5D6-规格.md` + `游戏知识.md` §8 + `tools/d5_speed.py`；
> 查"这坑是不是踩过" → `D5D6-实测记录.md`；反汇编查地址 → `计划B-需要反汇编.md` + `tools/ghidra/`；
> 看真机证据 → `evidence/` + 平板 `…/ArcHelper/logs/`；构建装机 → §2。

| 文件 | 大小 | 作用 |
|---|---|---|
| `交接文档.md`（本文） | 16 KB | **总纲**：环境路径、构建部署、A/B 现状、§7 血泪清单 |
| `交接提示词.md` | 5 KB | 新对话开场提示词（整段粘贴） |
| `纪律.md` | 3 KB | 四条红线 C1–C4 + 汇报纪律 |
| `新项目需求.md` | 2 KB | 需求方最初的原始需求 |
| `README.md` / `README-给下一个对话.md` | 2 / 4 KB | 早期入口说明（内容已被本文覆盖，仅供追溯） |
| `计划B-需要反汇编.md` | 16 KB | **B 线任务书**：B1 实测读数、引擎地形图、重载着力点、待复核清单 |
| `计划A-无需反汇编.md` | 13 KB | A 线任务书（A1/A4/A5/A6/A7/A8/A9 的 DoD 与证据） |
| `多D计划.md` | 34 KB | D1~D9 总计划与状态表 |
| `进展说明.md` | 12 KB | 给需求方看的一页纸 |
| `总结-AB现状与遗留.md` | 12 KB | 两条线的现状与遗留 |
| `游戏知识.md` | 26 KB | **Arcaea 谱面/资产格式与实测知识**（§8 = 物量规则） |
| `D5D6-规格.md` | 19 KB | 切片/变速/物量/打包的规格 |
| `乐理知识.md` | 4 KB | BPM/小节/拍点相关（变速口径的依据） |
| `技术栈调研结论.md` | 11 KB | 宿主注入/资产虚拟化等技术选型结论 |
| `宿主兼容性验证记录.md` | 8 KB | 宿主 APK 兼容性实测 |
| `D5D6-实测记录.md` | **80 KB** | **踩坑与根因大全**（§1~§9.16）：输入回归、栈溢出闪退、音频口径、热重载、A1 根因、9 档对账、无缝循环检测器两版失败、删除三轮踩坑、Ghidra 导出真因、B1 读数 |
| `D1-工程规格.md` / `D1-实测记录.md` | 15 / 9 KB | 宿主注入（JNI + 资产虚拟化）的规格与实测 |
| `D2-实测记录.md` / `D2-全量导入记录.md` | 6 / 6 KB | 自制谱导入（arcpkg / zip） |
| `D3-红蓝谱可行性报告.md` | 7 KB | 红蓝谱（B4）反汇编研究结论 |
| `D5-物量对账报告.md` | 7 KB | 1842 张 × 3 档物量对账（C 类偏差 = 0） |
| `ANR调查报告.md` | 5 KB | 一次 ANR 的调查（结论并入实测记录） |
| `工具\\Ghidra导出-你要做的一步.md` | — | Ghidra 导出的操作说明（现由脚本接管） |

"""

TECH_INDEX = """### 6.5 技术索引（每项：是什么 / 用在哪 / 入口在哪个文件）

#### ① 宿主注入（不 root、不改官方 UI）

官方客户端 + JNI 注入 `libarc_helper.so` + **资产层虚拟化**（不是替换 APK 资源）：
引擎请求资产时模块在 `AAssetManager_open` 层拦截并回我们自己生成的数据。
**入口**：`vendor/ArcHelperModule/src/features/AssetVirtualizer.cpp`（`OpenHook`）。
**规格/理由**：`D1-工程规格.md`、`D1-实测记录.md`、`技术栈调研结论.md`、`宿主兼容性验证记录.md`。

#### ② 引擎 inline hook（当前 7 个）

按**函数签名**（`src/config/CustomChartConfig.h` 的 `kSig*`）在内存里定位引擎函数再 inline hook：

| 钩子 | 作用 |
|---|---|
| `AAssetManager_open` | 资产虚拟化（曲库合并、自制曲资产） |
| `AudioProviderFMODAndroid::loadBGM` | 试听/BGM 路径重映射 + **记录"当前选中哪首"** |
| `songlist difficulty filter` | 引擎每次按难度建列表时**追加自制曲** |
| `difficulty availability` / `song unlock mask check` / `content availability` | 解锁自制曲难度 |
| `play launcher` | 启动打歌（自制曲） |
| `chart path` | 谱面路径重映射（自制曲的 `.aff`） |

**偏移表**：`src/game/GameProfile.hpp`（**每个游戏版本一份**，当前用 7.0.x 那份；`song_registry_global` 已双向验证 = `0x1BC28F0`）。
**Hook 实现**：`src/utils/`（HookManager 等）。

#### ③ 曲库合并与热重载

* 合并：`src/manager/custom_chart/CustomChartSnapshot.cpp` 把自制曲写进官方 songlist 的 JSON（`set` 缺省用 `base`）；
* 热重载：`CustomCharts::ReloadCharts()`（模块侧清缓存 + 重新导入）；
* **已知边界**：引擎**只在启动时**解析 `songs/songlist` ⇒ 这就是 B1 要解决的问题；
* 日志锚点：`Serving merged songlist (… bytes)`、`Import cache: N reused, M re-imported`。

#### ④ 变速与切片（产物生成）

* 变速：`t' = t/s`、`bpm' = bpm*s`（2 位小数），拍点不变；整毫秒舍入 ⇒ 需"绑定缩放 + 物量匹配微调"；
* 切片：按毫秒区间截取，音频与谱面同口径缩放；
* **物量规则（`游戏知识.md` §8）**：`I = 30000/|BPM|`（`|BPM| < 255`）否则 `60000/|BPM|`；
  `L <= I → 1` 否则 `ceil(L/I)-1`；tap/arctap 各 +1；
* PC 参考实现：`tools/d5_speed.py`、`tools/d6_slice.py`、`tools/d6_pack.py`；
  平板实现：`ui/java/com/arcpractice/SpeedTransform.java`、`PracticeGenerator.java`；
* 规格：`D5D6-规格.md`、`游戏知识.md` §8。

#### ⑤ 音频拉长

Signalsmith Stretch（**需求方明确要求不要碰**）。
**代码**：`src/features/StretchEngine.cpp`、`ui/java/com/arcpractice/AudioTools.java`。
**验证**：`tools/d9_audio_probe.py`（音高是否保持 α）、`tools/d9_quality_cmp.py`（听感退化量）。

#### ⑥ 两段式删除

运行期删曲目会让引擎持有已释放的音频引用 ⇒ `AudioProviderError` 闪退（tombstone_26）。
流程：**面板登记 → `pending-deletes.txt` → 下次启动、曲库建立之前才真删**。
**代码**：`src/manager/custom_chart/PendingDeletions.{hpp,cpp}`、`CustomCharts::DeleteSong/DeleteCurrentSelection`；
**UI**：`PracticeUi.deleteCurrentSelection` + 「重启游戏」按钮；
**判据**：`FindSong` 需要 `package_path` + `hash`（索引回填在 `CustomChartImporter::TryLoadIndex`）。

#### ⑦ 反汇编工作流（B 线）

1. **导入 + 分析 + 导出**：`tools/ghidra/run-import-export-e.ps1`（约 45 分钟分析 + 1 分钟导出）；
2. **查询优先用纯字节工具**（不依赖 Ghidra）：`find_string_va.py` → `find_addr_refs.py` / `find_calls_to.py`；
3. **定点反编译**：`run-decomp.ps1 -Addrs "…"`（**务必 `-noanalysis`**）；
4. **复核**：任何地址都要用 `llvm-objdump` 看真实指令确认。
   三个陷阱见 §7.3 / §7.4 / §7.5。

#### ⑧ 设备侧观测（"把未知行为变成读数"）

| 手段 | 说明 |
|---|---|
| 模块日志 | `ARC_LOGI/W/E` → `<根>/logs/`；含"慢资产/慢钩子"计时（A5 用） |
| **B1 账本** | `B1Proof` → `b1-proof.log`：记录"面板生成过"与"生成后引擎第 1 次重建列表" |
| **注册表覆盖探针** | `ReportRegistryCoverage()`（挂在难度筛选钩子里）：逐首查引擎注册表 |
| **记录转储/差异** | `DumpRuntimeRecord()` / `DiffRuntimeRecords()`：曲目记录原始字节 + 逐字节差异 |
| 崩溃取证 | 常驻 `logcat -b crash -b system -b main -f /sdcard/arc_crash.log`（分卷，≤ 约 24 MB）+ `/data/tombstones/` |
| 异常追踪 | `CxaThrowTracer`（把 `__cxa_throw` 的类型与调用栈写进日志） |

**纪律**：探针要挂在"被观测状态已就绪"的时刻（挂早了会得到假读数，已踩过，见 §7.2）。

#### ⑨ 一致性校验（防"改了没生效"）

`d9_check_deployed_so.py`（装机后核对 `.so` 哈希，必须 `MATCH`）、
`d9_check_apk_dex.py`（核对 `classes4.dex` 是新的）、
`verify_py_reference.py`（PC 参考实现与平板口径一致）、
`a1_fixture.py`（物量口径 35 组回归夹具）。

"""


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    if "### 5.5 全部文档清单" in text:
        print("已经合并过了，跳过")
        return 0

    # 插到 §6 标题之前（即 §5 末尾）
    anchor6 = "## 6. 工具速查"
    if text.count(anchor6) != 1:
        print("找不到 §6 标题")
        return 1
    text = text.replace(anchor6, DOC_INVENTORY + "---\n\n" + anchor6, 1)

    # 插到 §7 标题之前（即 §6 末尾）
    anchor7 = "## 7. 接手时最容易踩的坑（血泪清单）"
    if text.count(anchor7) != 1:
        print("找不到 §7 标题")
        return 1
    text = text.replace(anchor7, TECH_INDEX + "---\n\n" + anchor7, 1)

    PATH.write_text(text, encoding="utf-8", newline="\n")
    print("已把文档清单与技术索引合并进 交接文档.md")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
