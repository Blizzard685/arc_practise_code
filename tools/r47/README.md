# tools/r47 —— r47 的主机侧验证桩与探针

这个目录**不进 APK**。它存在的理由：`tools/validate_slice_all.py` 那套是 Python 逐行复刻，
口径会随 Java 改动漂走；这里直接把**真实的** `ui/java/com/arcpractice/*.java` 编出来跑，
量的就是生产代码本身。

## 编译

    javac -encoding UTF-8 -d .tmp/r47/out2 \
          -sourcepath "tools/r47/host;ui/java" \
          tools/r47/host/com/arcpractice/*.java

`ui/java` 只有 5 个源文件（AudioTools / PracticeBridge / PracticeGenerator / PracticeUi /
SpeedTransform）。`tools/r47/host/` 里是 `android.content.Context`、`android.util.Log`、
`org.json` 与 `AudioTools` 的主机桩。

## 跑

    java -cp .tmp/r47/out2 com.arcpractice.<桩名> <参数>

各桩自己把 stdout 设成 UTF-8，不用另加 `-Dfile.encoding`。

## 输入在哪

| 路径 | 是什么 |
|---|---|
| `.tmp/r47/all/` | 1842 张官方 aff（`<歌id>_<档>.aff`），全量语料 |
| `.tmp/r47/aff/` | 30 张，手挑的一小批（含 `cyaegha_0/1/2`） |
| `.tmp/r47/assets/songs/` | 主机侧 assets，只有 `callimakarma` `ii` `ouverture` `songlist` `testify` |
| `evidence/r47/audio-durations.tsv` | 每只 ogg 的真实毫秒数，`python tools\r47\ogg_durations.py <apk> <out.tsv>` 产出 |

⚠️ 主机产物的 `base.ogg` 是占位文件，**不许装机**；`HostTail` 只验谱面侧。

## 桩清单

### A 项：节拍网格相位

| 桩 | 参数 | 干什么 |
|---|---|---|
| `HostBeatFixCheck` | `<aff文件\|aff目录> <i0> <i1>` | 产物级验证：调真实 `cutBoundaries`，比「音频上真正的拍线」与「产物画出来的拍线」。量的是**生产现状**；「改前」靠把锚点拍号减回去复现，只作对照。单张打明细，目录打汇总 |
| `HostBeatPhase` | `<aff目录> [谱名前缀…]` | 早期全量测量：相邻全局 timing 的最大空档 |
| `HostBeatPhaseStats` | `<aff目录>` | 每张谱的拍长中位数（只算 bpm>0 的小节）+ 语料四分位 |
| `HostBeatUnits` | `<aff目录>` | 核对 `beat` 的单位（相邻 timing 对的比值）、官方 `beat` 取值范围 |
| `HostBeatCheck` | `<aff文件> <i0> <i1>` | 单张早期驱动，打印产物与源谱的全局 timing |

### 切片正确性

| 桩 | 参数 | 干什么 |
|---|---|---|
| `HostVerify` | `<aff目录> <i0> <i1>` | 全量验收：多带几个物件 / 中间有没有洞 / 区间内丢件 / 产物本身合不合法 |
| `HostContig` | `<aff目录> <i0> <i1>` | 选中集合在源谱**时间序**里是不是连续的一段（连续就不可能缺键） |
| `HostCompare` | `<aff目录> <i0> <i1>` | 现行口径 vs 候选口径的批量对照（丢件 / 破洞 / 终点偏） |
| `HostBatch` | `<aff目录> <i0> <i1> <speed>` | 全官谱批量：开头空档、边界偏离、区间内丢件 |
| `HostSlice` | `<aff文件> <i0> <i1> [speed]` | 单张跑真实切片链，量「玩家实际拿到什么」 |
| `HostHead` | `<aff文件> <i0> <i1>` | 起点/终点各自往前/往后挪了哪几个物件 |
| `HostDrop` | `<aff文件> <i0> <i1>` | 落在 `[t0,t1]` 内却没进产物的物件在哪 |
| `HostMaxEnd` | `<assetsRoot> <affDir> <audio-durations.tsv>` | 找出「t1 会越过源音频时长」的官谱 —— E 项尾部夹紧分支唯一可能触发的输入 |
| `HostTail` | `<assetsRoot> <workRoot> <songId> <slot> <i0\|i1\|scout> [i1] [speed]` | E 项：反射调 private `generateLocked`，让尾部夹紧分支真跑一次并报读数 |

`HostVerify` / `HostContig` / `Chk` 都直接调 `pickByIndex`，**绕过** `generateLocked`；
E 项那段新逻辑在 `generateLocked` 里面，所以必须用 `HostTail`。

### 辅助

`Chk`（无参数）、`AudioTools` / `Context` / `Log` / `org.json` 的主机桩。

## 回滚点

| 目录 | 内容 |
|---|---|
| `.tmp/r47/rollback-20261209-145425/` | r47 前半段的源码快照（`ui/`、`vendor/`） |
| `.tmp/r47/rollback-20261209-beat/` | 改 A 项之前的 `PracticeGenerator.java`，sha256 `8bdfc78a80ddc577cb477777a2be163140aa3995fcb8975e4becd00cd8c9a288`（87629 B），已 `cmp` 核过与改前工作区逐字节一致 |

⚠️ 回滚必须用快照，不能用 `git show HEAD:<file>`：本仓 `core.autocrlf=true`，
HEAD blob 是 LF、工作区是 CRLF，`git show` 出来的字节与工作区**不一致**。

## 已知非结论（别当缺陷再查一遍）

- **`declaredDensity != actualDensity`（倍率 ≠ 1.0 时）是 N1 既定行为**，不是回归。
  变速只拉伸时间轴、BPM 不缩放 ⇒ 引擎判定块数按 `1/s` 变。口径写在
  `PracticeGenerator.densityText` 的注释里（0.50× 比值约 2.0116，0.50×–0.85× 区间没有一张谱完全吻合）。
- **A 项残留 13 张是边界归属假象，不是错位。** 线集合比对里它们差恰好一个网格周期
  （拍线落在切片边界或某条内部 timing 行上，取整后归属翻面）。连续相位量的最大值是 0.0010 ms。
- **`HostBeatPhase` 类注释里的「误差上界 = 相邻 timing 最大空档」是没取余的早期口径。**
  拍线网格以一拍为周期，整数拍的位移把线集合映到自身、**看不见**；可见误差是
  `(t0 − effT) mod 一拍`。取余这条的推导与验证在 `evidence/r47/beat-phase-20261209.txt`。
