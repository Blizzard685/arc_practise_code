# BUILD —— 从本仓 + 一份原版游戏包，完整构建出可安装的 APK

本文是**可复现契约**：照着做完，你手上的 APK 与开发者手上的应当逐字节等价（用 sha256 判定，别用文件名或体积）。
读这篇**不需要**任何私有文档。

---

## 0. 你需要准备什么

| 输入 | 要求 | 本仓里有吗 |
|---|---|---|
| **原版 Arcaea 7.0.1f 完整 APK** | 必须是**未改动的官方包**。原生侧按 `libcocos2dcpp.so` 的**逐字节 sha256** 校验：<br>`143e1c8bd6683a93ac02f895f500b3ff2a1143a528f1dab56788fa655d3cbb23`（28,969,280 B）。<br>**对不上就不要往下走** —— 所有偏移量都是针对这一个二进制测出来的 | ❌ 不含（版权方素材，不可再分发） |
| **Android NDK r30 或更新** | **r29 及更早会被 `build.ps1` 直接拒绝** | ❌ |
| **Android SDK**：build-tools 35.0.0 + platform android-35 | 需要里面的 `d8.jar`、`apksigner.jar`、`aapt2`、`android.jar` | ❌ |
| **JDK 17** | 跑 `javac` 与 `d8` | ❌ |
| **Windows + PowerShell 5.1** | 构建脚本是 PowerShell；含中文的 `.ps1` 必须存成 **UTF-8 with BOM**，否则 PS 5.1 按 GBK 读会吞掉换行 | —— |
| **Visual Studio / MSVC STL + Windows SDK + zlib** | 仅主机端测试需要（用来交叉编译 host test） | ❌ |
| **一份签名密钥**（`.keystore`） | 用来给重打包后的 APK 签名。**必须是你自己的密钥** —— 开发者那份不入库 | ❌ |

> ⚠️ **重要**：重打包出来的宿主包名是 **`moe.inf.arc`**，和官方的 `moe.low.arc` 是两个不同的包，**可以共存**。
> 但 `moe.inf.arc` 这个包名已经被本项目占用 —— 若你要给别人用，请换成自己的包名与自己的密钥，否则会被当成冒名更新。

---

## 1. 克隆并取依赖

```powershell
git clone https://github.com/Blizzard685/code.git
cd code
git submodule update --init --recursive
```

`vendor/ArcHelperModule/third_party/` 下 7 个依赖是**公开上游仓的固定 commit**（`.gitmodules` 里有 URL，
`git submodule status` 里有 pinned SHA）：`libcxx`(topjohnwu) / `json`(nlohmann) / `lsplt`(LSPosed) /
`magic_enum` / `shadowhook`(bytedance android-inline-hook) / `rapidyaml` / `stb`。

---

## 2. 让脚本找到你机器上的工具链

**不要照抄仓库里写的绝对路径。** 原生侧的工具链发现集中在**一个地方**：
`vendor/ArcHelperModule/tests/toolchain_probe.py`，被 `run_host_tests.py`、`run_arcpkg_corpus.py`、
`scripts/check-one.sh`、`scripts/verify_linked_symbols.py` 共用 —— 换机器只改这一处或用环境变量：

```powershell
$env:ANDROID_NDK_ROOT  = '<你的 NDK 目录>'     # 或 ANDROID_NDK_HOME / ANDROID_HOME / ANDROID_SDK_ROOT
$env:MSVC_INSTALL      = '<VS 安装目录的 VC 文件夹>'
$env:WINDOWS_SDK_DIR   = '<Windows SDK 目录>'
$env:ZLIB_ROOT         = '<zlib 根目录>'
```

先验证一下能不能找到：

```powershell
cd vendor/ArcHelperModule
python tests/toolchain_probe.py ndk        # 看它把 NDK 解析到哪
```

四个 Java 侧脚本（`ui_build.ps1` / `ui_deploy_local.ps1` / `d1_iterate.ps1` / `d6_deploy.ps1`）
的路径发现集中在 **`tools/toolchain.ps1`** 一个文件里，**换机器不用改脚本**。解析优先级统一是
「调用方显式传参 > 环境变量 > 自动探测 > 开发者本机默认值」：

| 环境变量 | 指什么 | 不给会怎样 |
|---|---|---|
| `ARC_JDK_HOME` | JDK 根目录（`bin\javac.exe` 要在） | 退到 PATH 上的 `javac` 并**校验版本 ≥ 11**；都不满足就抛错 |
| `ANDROID_HOME` / `ANDROID_SDK_ROOT` / `ARC_ANDROID_SDK` | Android SDK 根 | 抛错 |
| `ARC_BUILD_TOOLS` | 指定 build-tools 目录 | 自动挑 SDK 下最新的 `35.*` |
| `ARC_PLATFORM` | 指定 platform 目录 | 自动挑最新的 `android-*` |
| `ARC_KEYSTORE` | 签名密钥路径 | 试开发者那两个已知位置；都没有就抛错，并在错误信息里给出 `keytool` 自建命令 |
| `ARC_WORK_DIR` | 构建中间产物目录（`ui_build.ps1`） | 退到仓库内 `.tmp\ui-build` |

⚠️ `toolchain.ps1` **故意不读全局 `JAVA_HOME`** —— 很多机器上它指向 JDK 8（d8 需要 11+），
盲目采用会把构建悄悄带回 8。原版/基线 APK 用 `-Base` 参数传。

---

## 3. 构建原生模块

```powershell
cd vendor/ArcHelperModule
./build.ps1 --rel          # 构建 + strip + 打包 build/ArcHelperModule.zip
./build.ps1 --help         # 全部选项；--rebuild 强制干净重建；--ndk-home <path> 指定 NDK
```

产物：`build/libs/arm64-v8a/libarc_helper.so`（已 strip）与
`build/obj/local/arm64-v8a/libarc_helper.so`（未 strip，**下一步要用这份**）。

### 这道闸必须过：外部符号审计

```powershell
python scripts/verify_linked_symbols.py build/obj/local/arm64-v8a/libarc_helper.so
```

**必须传 `build/obj/` 那份未 strip 的**，传 `build/libs/` 的会被脚本拒绝（strip 掉了审计需要的符号）。
任何改动涉及模板或跨 TU 符号后都要重跑。

---

## 4. 离线验证（不装机就能挡掉的错）

```powershell
cd vendor/ArcHelperModule
python tests/run_host_tests.py           # 全绿约 21 行，2.5 分钟；少了行数是中途挂了
python tests/verify_profile.py           # 逐版本核对偏移量与补丁点
```

⚠️ **两个已知坎**：

1. `run_host_tests.py` **硬性要求至少 7 个包夹具**。搜索顺序（见该脚本的 `fixture_roots`）：
   `../ArcCreate/{arcpkg-samples,raw-zip-samples}`（开发者本机布局）、
   **`arcpkg-fixtures/`**（仓库内，已建好目录与说明）、以及上一级的 `arcpkg-fixtures/`。
   凑不满 7 个时脚本以 **`SKIP: importer suite needs at least 7 package fixtures ...`** 退出 ——
   **那是"没跑"，不是"跑过了"**，绿色行数会少于文档里说的 21 行，必须如实报 skipped。
   夹具只是测试输入，不进产物；任意第三方自制谱包都行（格式就是公开的那两种 zip 结构）。
2. `verify_profile.py` 会去找各版本的 `libcocos2dcpp.so`（放在仓库根的 `vendor/<版本>/`）。
   **缺哪个版本就报 skipped、不是 failed** —— 看到 skipped 要说出来，不能当成通过。
   设了环境变量 `ARC_OFFICIAL_APK` 指向你的原版 APK，`run_arcpkg_corpus.py` 才会额外跑官方 AFF 语法那一遍。

---

## 5. 签名口令（本仓刻意不放）

`tools/*.ps1` 里的签名步骤现在读的是**不入库的本地文件**：

```powershell
# 新建 tools/keystore.local.ps1，内容一行：
$ARC_KEYPASS = '<你的密钥口令>'
```

文件不存在时脚本会**直接抛错停下**，不会拿空口令去签名。

---

## 6. 产出 APK：Java → dex → 注入宿主包 → 签名

```powershell
# 在仓库根
powershell -NoProfile -File tools\ui_build.ps1 -Base "<你的基线 APK 路径>"
```

这条链做的事，按顺序：

1. `javac -source 8 -target 8 -classpath <android.jar>` 编译 `ui/java/com/arcpractice/*.java`
   —— **classpath 只有 `android.jar` 一个**：没有 Gradle、没有任何第三方库、没有 AndroidX。
   想加依赖就绕不开这一点，只能改用 SDK 自带的类，或者把源码抄进来。
2. `d8 --min-api 24 --lib <android.jar>` → `classes.dex`，改名 `classes4.dex`。
3. 用 `ZipFile::Open(..., 'Update')` 往宿主 APK 里**替换/新增**这些条目：
   - `classes4.dex`
   - `lib/arm64-v8a/libarc_helper.so`、`lib/arm64-v8a/libshadowhook_nothing.so`
   - 字体补丁 `assets/Fonts/NotoSansCJKsc-{Light,Regular,Bold}.otf`（**只有缺字时才产出**）
4. `apksigner sign`（用第 5 步那个口令）。
5. `python tools/check_apk_payload.py <输出 APK>` —— **最后一道闸**，核对包里确实是刚构建的那份。

> 🕳 **打包坑（会造成"构建成功但包里是旧东西"的假通过）**：
> - **字体补丁只有 `tools/ui_build.ps1` 会打进去**，`tools/ui_deploy_local.ps1` 是更快的路径但**跳过字体补丁**。
>   官方那三份简体中文字体是裁过的子集，不在子集里的字在屏上是**一个空白的字宽**（不是豆腐块）。
>   ⇒ 只要新增了界面上的中文（比如新的自定义角色名），**必须用 `ui_build.ps1` 打包**。
> - **`ui_deploy_local.ps1` 会先删掉自己的输出再复制基线包**，所以 `-BaseApk` **永远不要指向它自己要写的那个路径**，
>   否则会把基线包毁掉。传一份归档好的基线，并在前后各算一次 sha256。
> - 注入前会先删同名旧条目再建新条目 —— 重复 zip 条目会让 Android 挑到旧的那一份。

装机等真机步骤在 `tools/ui_build.ps1` / `tools/d6_deploy.ps1` 尾部，需要你用自己的设备（`-Serial <adb 序列号>`）。

---

## 7. 验收：怎么判断你构建对了

```powershell
sha256sum <你产出的 APK>
```

**身份靠 sha256，不靠文件名，也不靠字节数** —— 历史上出现过两个内容不同但体积完全相同的包。
交付物的正确性以第 3、4、6 步的**三道闸全绿**为准：
`verify_linked_symbols.py` → `run_host_tests.py` / `verify_profile.py` → `check_apk_payload.py`。

---

## 8. 已知缺口（新环境会撞上的）

| 缺口 | 说明 |
|---|---|
| `tools/` 里逐轮调试脚本（`b3_*`、`d1_*`、`d6_*`、`d9_*`）仍写死了开发者的本机路径 | 它们不是主链路，跑之前自己改路径。主链路（`ui_build.ps1` / `ui_deploy_local.ps1` / 模块 `build.ps1`）全部走 `tools/toolchain.ps1`，换机器不用改 |
| 测试夹具不在本仓 | 见 §4 第 1 条 —— 放 `vendor/ArcHelperModule/arcpkg-fixtures/` 即可，无需外部 checkout |
| 包名固定 `moe.inf.arc` | 换密钥可以，换包名要同步改原生侧的注入与路径常量；直接用同一个包名会和开发者的装机互相顶掉 |
| 只有 arm64-v8a | 脚本里硬编码 `lib/arm64-v8a/`，没有 32 位与 x86 路线 |
| 只测了 Arcaea 7.0.1f 这一个二进制 | 版本一换，偏移量全部要重测。`scripts/port_match.py` 是跨版本搬偏移量的工具 |
