# code — Arcaea 离线练习工具（构建用代码仓）

给官方 **Arcaea 7.0.1f** 增加一个「练习」入口：把任意一段时间切片或整段放慢，重做成一张**只在本地生效**的
自制谱面，离线开打。原谱面文件全程只读，不联网、不上传任何东西。

本仓库是**公开**的代码仓：Java 侧生成器 + C++ 原生模块 + 构建/打包工具。
**它本身不含游戏本体**（官方 APK 不可再分发），也不含设计与取证文档 —— 见下面的两仓分工。

## 两个仓库的分工

| 仓 | 可见性 | 放什么 |
|---|---|---|
| **`code`（本仓）** | PUBLIC | 全部可构建的源码：`ui/java/`、`vendor/ArcHelperModule/`、`tools/`、`configs/`、`patches/` |
| **[`text`](https://github.com/Blizzard685/text)** | PRIVATE | 全部文档：工程纪律、口径、逐轮交接说明书、调研与真机取证、归档 |

## 想改进这个项目？来这里

| 你要做的事 | 去哪 |
|---|---|
| **提 issue / 报缺陷 / 提 PR / 改游戏行为** | **本仓（`Blizzard685/code`）** —— 这里是唯一的协作入口 |
| 想完整构建 | 本仓 [`BUILD.md`](BUILD.md)，自洽，不需要读任何私有文档 |
| **想知道我们逆向引擎拿到了什么、怎么拿的** | 本仓 [`RE/README.md`](RE/README.md) —— 方法与坑都整理在那儿，工具脚本可直接跑 |
| 想看设计与取证文档 | [`Blizzard685/text`](https://github.com/Blizzard685/text) 是维护者**私有且独立维护**的本地开发仓，**不对外开放、不接受 PR 或 issue**。需要哪几篇请在 issue 里说明，由维护者授权或摘取 |

⇒ **一切针对游戏的修改、补丁、偏移量调整，都以本仓的 PR 形式提**；不要在 `text` 里提。

## 目录

```
ui/java/com/arcpractice/     Java 侧：练习面板、谱面切片与音频变速生成器、JNI 桥（5 个源文件）
vendor/ArcHelperModule/      C++ 原生模块（已摊平进本仓，不再是独立子仓）
  ├── src/                   框架/资产虚拟化/曲库钩子/导入删除/自定义角色/设定页
  ├── third_party/           7 个公开依赖，以 git submodule 固定 commit 引用
  ├── tests/  scripts/       主机端测试、能力探针、偏移量核对
  ├── build.ps1  Android.mk  NDK 构建入口
configs/                     交付用的默认配置（不含任何密钥）
patches/                     针对 MIT 底座的适配补丁（d1–d3）
tools/                       构建、打包、部署与工具链发现脚本
RE/                          ★ 逆向工程成果索引：方法、坑、结论落在哪、可复用的 ELF 查询脚本
```

## 快速开始

```powershell
git clone --recursive https://github.com/Blizzard685/code.git
cd code
git submodule update --init --recursive
```

然后按 **[`BUILD.md`](BUILD.md)** 走六步。**必需的外部输入是一份完整的官方 Arcaea 7.0.1f 原版 APK**
（本仓不含，也不提供获取方式）和 Android NDK **r30 或更新**（r29 及更早会被 `build.ps1` 直接拒绝）。

## 本仓刻意不包含

| 不包含 | 原因 |
|---|---|
| 官方游戏 APK / `libcocos2dcpp.so` | 版权方素材，不可再分发 |
| 签名密钥 `practice.keystore` 与它的口令 | 密钥与口令都不入库。口令放本地未跟踪文件 `tools/keystore.local.ps1` |
| `config.json`（真机上的运行期配置） | 含使用者个人信息 |
| `evidence/`、交接说明书、纪律文档 | 在私有的 `text` 仓 |
| 成品发布包（APK + 装机脚本 + 说明） | 线下按版本文件夹交付，不走 GitHub |

## 边界与前提（读代码前先看）

- **运行期内存内打补丁**：官方 `libcocos2dcpp.so` 的**文件字节全程只读**（sha256
  `143e1c8bd6683a93ac02f895f500b3ff2a1143a528f1dab56788fa655d3cbb23`，28,969,280 B），
  所有改动落在进程内存里。
- **宿主包名是 `moe.inf.arc`**（重打包的壳），官方是 `moe.low.arc`，两者可共存。
- **本工具只做本地练习**。网络层的能力是**拦截与改写游戏自己发出的请求**，
  用来把官方在线数据挡在本地自制谱这一局之外，不是用来上传任何东西。
- 原生模块基于 **MIT 许可的 ArcHelper 底座**，`LICENSE` 与上游声明随模块目录一起保留。

## 许可

原生模块沿用其 `LICENSE`（MIT 底座 + 本仓改动）。除授权外，本仓不提供任何官方游戏素材。
