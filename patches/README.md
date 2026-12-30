# patches —— 我们对第三方底座的源码改动（**历史留档**）

> **2026-10-20 起，原生模块改由我们自己的私有仓承载**：<https://github.com/Blizzard685/ArcHelperModule>
> （MIT 底座 + 我们自己的提交），本仓库以 **git 子模块** 的形式在 `vendor/ArcHelperModule` 引用它，
> 见 `.gitmodules`。搭建开发环境请走仓库根 README 的「拉取代码」一节，**不要**再用下面的 patch 流程。
>
> 这些 patch 只记到 `d3`，**其后的原生工作（练习页文字改造、生成进度遮罩、资产虚拟化告警、
> 批量删除登记等）都不在里面** —— 完整历史只在私有仓里。保留本目录是为了留下当时逐条论证过的
> 结论（尤其 §d2 的「钩子必须打在函数真入口」那一段），不是为了复现构建。

## 底座

| 项 | 值 |
|---|---|
| 仓库 | <https://github.com/RinOfficial0615/ArcHelperModule> |
| 许可证 | MIT |
| 锁定 commit | `01c9dfd990f582c570875f58b1b6728ef6d8f286`（2026-09-25，`feat: support Arcaea 7.0.260c`） |
| 子模块 | `git submodule update --init --recursive`（7 个，其中 `libcxx` 必须是 `d5117df3ba7704aab06c3a30b97c7529c931662b`） |

## 历史复现步骤（仅供回看当时的二分过程）

```powershell
# 1) 拉底座到 vendor/
git clone https://github.com/RinOfficial0615/ArcHelperModule.git vendor\ArcHelperModule
git -C vendor\ArcHelperModule checkout 01c9dfd990f582c570875f58b1b6728ef6d8f286
git -C vendor\ArcHelperModule submodule update --init --recursive

# 2) 应用我们的改动
git -C vendor\ArcHelperModule apply ..\..\patches\d1-arc-helper-adaptations.patch

# 3) 编译（需 Android NDK r30+）
$env:ANDROID_NDK_HOME = '<你的 NDK r30 路径>'
vendor\ArcHelperModule\build.ps1 --rel
# 产物: build/libs/arm64-v8a/{libarc_helper.so, libshadowhook_nothing.so}
```

## patch 清单

### `d1-arc-helper-adaptations.patch`（D1 + D2）

让底座能在**重打包的官方宿主**（包名 `moe.inf.arc`，manifest 报 `7.0.1f`，
原生库实为官方 **7.0.0c**）上工作。共 6 处改动：

| # | 文件 | 改动 | 为什么 |
|---|---|---|---|
| 1 | `src/features/AssetVirtualizer.cpp` | 新增 `IsDigestGuardSatisfied()`；`ValidateInstallTargets()` 与 `PatchSonglistDigestGuards()` 接受「期望值**或** NOP」 | 宿主把两处谱面完整性校验改成了 NOP，原版会因此拒绝安装 |
| 2 | `src/game/GameProfile.hpp` | 新增 enum 值 `k7001f` 与对应 profile（偏移量逐字照抄 7.0.0c）；数组 9 → 10 | `GameVersionMatches()` 是精确字符串相等，`7.0.1f` 不在支持列表 → 模块停在 "detected, not armed" |
| 3 | `src/utils/memory/ProcMaps.cpp` | 新增 `ConsiderOffsetZeroBase()`；两个 `FindLibraryBase*` 在找不到可执行段时回退到**文件偏移 0 的那一段** | ARM 翻译层（houdini）下 arm64 库被当数据映射，**整个进程没有可执行段**，原逻辑恒返回 0 |
| 4 | `src/manager/HookManager.cpp` | `ValidateHookTarget()` 的首道判断由 `IsExecutable(addr)` 放宽为 `IsReadable(addr, sig.size())`；**签名逐字节比对保持严格** | 同一根因；原逻辑因无可执行段而把 7 个钩子全挡掉 |
| 5 | `src/features/AssetVirtualizer.cpp` | **新增合并曲库表缓存**（校验官方字节后复用；`Install()` 时重置） | 全量导入后每次打开曲库表都要重新解析 106 万字节 JSON + 追加 552 首 + 重新序列化；首次导入时足以触发 ANR |
| 6 | `src/manager/GameManager.cpp` | 临时诊断（查完后已还原为原样） | 用于证明「进程确实没有可执行映射」 |

> **偏移量出处**：`tools/verify_host_profile.py` 与 `tools/profile_boundary.py` 对宿主
> `libcocos2dcpp.so`（sha256 `143e1c8bd6683a93ac02f895f500b3ff2a1143a528f1dab56788fa655d3cbb23`）
> 的逐字节比对：7 个 hook 挂载点 7/7 命中，挂载点偏离数 = 0。

> **宿主的性质**：官方 7.0.0c 逐字节 + **仅改了 2 条指令**（两处 digest 守卫改 NOP）。
> 其余 7 个挂载点、loader 调用点、scenecontrol 门控全部原样。

### `d2-b3-ui-and-settings-page.patch`（B3-UI / B3-SPD / B3-SETTINGS）

在 D1 补丁**之上**叠加。基于 vendor commit `2d76d77`，含 3 个提交（细粒度便于二分回退）：

| 提交 | 内容 |
|---|---|
| `56942fe` | **基础设施**：`HookManager` 的签名参数 `std::array<uint8_t,16>` → `std::span<const uint8_t>`（支持 >16 字节唯一签名）；`GameProfile` 的 B3 偏移字段与 7.0.0c 取值；`Android.mk` 登记新文件 |
| `a3f411f` | **B3-UI 显示层**：`B3Dialog`（游戏内原生 UI 节点）+ `RuntimeSpeed`（局内倍率，默认关）；`AssetVirtualizer` 三处已有钩子顺带触发 `OnUiTick` |
| `b9516ac` | **B3-SETTINGS（本轮主线）**：`SettingsPage` 把练习页插进游戏"设定"对话框；`UiNodeApi` 节点访问共享封装 |

**★ 这个补丁修掉了一类系统性闪退（重要，别丢）**

`AddressResolver::ResolveBySignature` 的语义是"`hint` 处字节等于签名就**直接返回 hint**"
⇒ 只要把"签名所在偏移"填成**函数体内**某个好认的位置，钩子就会被**打在函数中间**；
ShadowHook 的 `backup_len=4` 搬走体内一条指令、原地写跳转，
**函数自己的栈帧布局**被打乱 ⇒ 真机表现为 `SIGBUS BUS_ADRALN`、
`pc`/`lr` 全是垃圾值、backtrace 只有 2~3 帧、`x29=0`（栈帧链已断）。

本仓库同类错误共 **4 处**（逐条用 `tools/ghidra/func_index.py` 复核）：

| 钩子 | 下钩地址 | 真入口 | 体内偏移 |
|---|---|---|---|
| `Timer::update`（B3-SPD 用） | `0xD6FA70` | `0xD6FA64` | **+0xC** |
| `PauseLayer::init` | `0xAB6180` | `0xAB60F8` | **+0x88** |
| `GameScene::frame` | `0xA0AB60` | `0xA0AB4C` | **+0x14** |
| `top_bar_init` | `0x15A6840` | `0x15A6814` | **+0x2C** |

后两处正是历史文档里记的"新增 inline hook 必崩"的那两个 ——
**根因不是 ShadowHook 不可用，而是这个偏移语义被误用。**

新写钩子一律遵守三条：**hint == 真入口** / 签名取**入口起**到全库唯一为止
（`SettingsLayerV2::create` 需 40 字节：16 字节在全库重复 9 次、32 字节仍重复 4 次）/
`Install()` 里加 **"解析结果 ≠ 真入口就拒绝下钩"** 的自检。

**复现**（接在 D1 的步骤 2 之后）：

```powershell
git -C vendor\ArcHelperModule apply ..\..\patches\d2-b3-ui-and-settings-page.patch
```

**当前进度（如实标注）**

| 项 | 状态 |
|---|---|
| 能在游戏"设定"对话框里插入并**渲染**自定义节点 | ✅ 真机截图 + 模块日志双证 |
| 页面根节点尺寸/位置对齐到引擎自己的内容区 | ❌ **未达成**（尺寸/位置还是我方估值，位置明显不对） |
| 页签（可点、与原页签栏一致） | ❌ 未达成 |
| 面板控件（源曲/难度/切片模式/区间/生成/删除/会话记忆） | ❌ 未达成 |
| Java 悬浮窗默认隐藏 | ❌ 未达成 |


