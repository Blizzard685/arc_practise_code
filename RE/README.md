# RE —— 我们逆向这个引擎拿到什么、怎么拿的

这一叠东西散在好几个地方，整理到这里，方便接手的人一眼找到。**这里只讲方法与结论的位置，
不复制具体偏移量** —— 逐版本的偏移量表才是权威，见下面 §3。

前提：本仓不含游戏本体。下面的脚本都要你自己提供一份引擎二进制，我们不分发它。

---

## 1. 一句话方法

这是 `arm64-v8a` 的 ELF，**`.text` 和 `.rodata` 的虚拟地址等于文件偏移**，所以想知道某条指令
或某个常量，直接按地址切片读文件就行，不用算 segment 映射。
例外：`.data.rel.ro`（虚表就在这段里）**文件偏移 = VA − 0x4000**。

## 2. 最大的一个坑：虚表在文件里全是 0

**在 `.data.rel.ro` 里直接读虚表槽，读到的是 0。** 那些指针是加载时由 `.rela.dyn` 里的
`R_AARCH64_RELATIVE`（type 1027）填进去的。所以我们全程从**重定位表**反推：

```
偏移 -> addend 建表  →  搜 addend == 某个函数地址，拿到槽地址
                       →  往前退到第一个没有重定位的格子 = offset_to_top
                       →  它的下一格就是 typeinfo，typeinfo+0x08 指向 RTTI 名字串
```

配套要知道的三件事：

- **typeinfo 的 `+0x00` 常常是 type 257（`GLOB_DAT`）而不是 1027**，只收 1027 会漏掉它。
- 基类的 typeinfo 在 typeinfo 的 **`+0x10`**（`__si_class_type_info`）。
- 名字按 Itanium ABI 写作 `<长度><类名>`（`34SpecialSceneTempestissimoChallenge` 这种），
  所以要先在 `.rodata` 里搜 `40PartnerSelectDialog` 这一串，再反查谁指向它。

> 这一条是一整轮踩出来的：当时直接 unpack 槽位得到 0，又在原始字节里搜"某个函数地址"，
> 命中了一条**完全无关的 `.rela.dyn` 记录**，误判成虚表。别再走同一条路。

## 3. 结论落在哪（按用途找）

| 你要什么 | 去哪 |
|---|---|
| **逐版本钉死的偏移量、签名、补丁点** | `vendor/ArcHelperModule/docs/offsets/`——已覆盖 6.12.11c、6.16.2c、6.16.8c、7.0.0c、7.0.1c（每份都有中英双版） |
| **这些偏移量当前还对不对** | `python vendor/ArcHelperModule/tests/verify_profile.py`：核 each 版本的二进制 sha256、`setAppVersion` / `__cxa_throw` 动态符号、函数序言、运行期补丁点 |
| **版本升级后怎么把偏移量搬过去** | `vendor/ArcHelperModule/scripts/port_match.py` + 同目录 `port_match_*.json` 规格 |
| **引擎侧的架构与模块划分** | `vendor/ArcHelperModule/docs/architecture/`、`docs/project-structure.md` |
| **真机取证（日志、截图、崩溃记录、逐轮调研）** | **不在本仓**，在维护者私有的 `text` 仓 `evidence/`。要哪一份请在 issue 里说明 |

## 4. 本目录的工具

```bash
# 类名 -> vptr 与虚表槽（全部从重定位表推，不读文件里的 0）
python RE/elf_rtti.py <你的>/libcocos2dcpp.so PartnerSelectDialog LifeBarState

# 从 objdump 清单里打一个函数窗口
python RE/disasm_window.py listing.txt 0x970574 60
```

清单自己生成（我们本机那份 225 MB 的缓存**不入库**，太大且可随时重建）：

```bash
objdump -d --no-show-raw-insn <你的>/libcocos2dcpp.so > listing.txt
```

⚠️ **在清单里 grep 一个绝对地址是搜不到的**：objdump 把 `adrp xN, 0x1b0b000` 和
`add xN, xN, #0x4e8` 打成两行，页和立即数要自己拼。
找函数边界同理：全量收集 `stp x29, x30, [sp, #−…]!` 出现的地址排序，再对目标做二分，
取它之前最近的那个 —— 那就是函数入口。

## 5. 几条会反复咬人的记录方式

- **不要把源码行号写进文档**。行号在下一轮编辑后就是错的（本项目已因此整轮返工两次）。
  只写「文件 + 符号名 / 函数名」。
- **设备日志里的 `[File.cpp:NN]` 是产出它那次构建的行号**，源码一改就指向无关行。只能用来做文本比对。
- **多行 `ARC_LOG*` 宏打印的是结尾 `);` 那一行**，不是语句起始行（clang 的 `__LINE__` 取最后一个 token）。
- **从字节序 hex dump 里读指针要用代码做小端解码**，不要眼看分组。我们曾经眼把
  `…fce58a2d 77000000` 读成一个非法值，错值同时进了文档和记忆里。
- **每个数字要带"怎么量出来的"**（哪条命令、哪个定义），否则下一轮会被读成另一种意思。

## 6. 版本边界

上面所有偏移量都只对**特定的那一个引擎二进制**成立。本项目当前钉在 Arcaea 7.0.1f，
对应 `libcocos2dcpp.so` 的 sha256 `143e1c8bd6683a93ac02f895f500b3ff2a1143a528f1dab56788fa655d3cbb23`
（28,969,280 B，**查于 2026-12-30**）。**先核 sha256 再谈偏移量**，对不上就全部作废。

补丁全部落在**运行期内存里**，不改磁盘上的文件字节。
