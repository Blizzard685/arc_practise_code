#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace arc_helper::cfg::partners {

// 名册资产在官方 APK 里的路径（实测发货包 arc_v2base_a8e056e8.apk：
// 顶层数组 99 条、id 0..99 且 98 是唯一空号 ⇒ 我们的角色用 98）。
inline constexpr std::string_view kRosterAssetPath = "char/characters.json";

// 引擎里"当前选中搭档"的服务端通道（静态定位，全部对回发货包的 libcocos2dcpp.so，
// sha256 143e1c8b…3bb23）：路径串 VA `0x53c15b`，两处发出点
// `0xc9a160`（POST 体 = "value=" + std::to_string(id)）与 `0x8c1a88`（内联 "value=-1"）。
inline constexpr std::string_view kFavoriteCharacterPathFragment =
    "user/me/setting/favorite_character";

// 响应体里同一-搭档的另一种写法（服务器回读当前设置时用）。
inline constexpr std::string_view kFavoriteCharacterKey = "favorite_character";

// 处理器优先级：必须高于 NetworkBlock（-100）—— 请求被拦掉之前就观测完；
// 低于 NetworkLogger（100）—— 日志仍然先记，两条线索不会互相遮蔽。
inline constexpr int kHandlerPriorityPartnerGate = 50;

// 单条 body 的扫描窗口（视图本身已被 kNetworkBodyCaptureMax 夹住，这里只防空转）。
inline constexpr std::size_t kMaxBodyScanBytes = 4096;

// 一个搭档 id 的合理定义域：名册实测 0..99，留出未来版本的增长空间；
// -1 是官方"不带搭档"的写法（`char/-1_mp.png` 存在、`value=-1` 有内联发出点）。
inline constexpr int kMinimumPartnerId = -1;
inline constexpr int kMaximumPartnerId = 10000;

// ── 引擎侧的"这个角色能不能被造出来"那道闸 ─────────────────────────────────
// 取证见 evidence/round25/闸门补丁.md（全部对回 sha256 143e1c8b…3bb23 的
// `libcocos2dcpp.so` —— 也就是真机日志里 `Resolved version 7.0.1f` 命中的那份原生
// 二进制 = profile k7001f；表基址与下面的偏移都只在 k7001f 的
// `capabilities.partner_gate` 为真时使用，其余版本一个字节都不写）。
//
// `Partner::Init` @ `0xe1a0bc` 体内：
//   `0xe1a0e4 str w1,[x0,#0xc]`        先写 id
//   `0xe1a0f8 strb wzr,[x19,#0x118]`   把标志清成 0（下面所有臂都在这之上改）
//   `0xe1a0ec add w9,w20,#0x1`         **表下标 = id + 1**
//   `0xe1a0f4 cmp w9,#0x64 / 0xe1a0fc b.hi`  越界 ⇒ 直接返回 false
//   `0xe1a10c ldrb w12,[x10,x9]`       取臂号；`0xe1a110 add x11,x11,x12,lsl #2`
//   `0xe1a11c br x11`                  跳到 `0xe1a120 + 4*臂号`
// 表基址由 `0xe1a100 adrp x10,0x4e9000` + `0xe1a104 add x10,x10,#0x741` 给出
// ⇒ VA `0x4e9741`，长度 101 字节（下标 0..100 = id −1..99）。运行时用的那份数值
// 来自 profile（`partners.partner_gate_table`），这里只留语义说明；整表 101 字节
// 已逐字节钉进 tests/verify_profile.py 的 "7.0.1f" 条目。
//
// 臂号 = `0xe1a120 + 4*字节`，实测这张表一共只用到 9 条臂，其中：
//   `0x08` ⇒ `0xe1a140`：`0xe1a0f0 mov w0,wzr` 之后**没有**再改 w0 ⇒ 返回 false，
//     且 `0xe1a0f8 strb wzr,[x19,#0x118]` 清掉的标志也不会被置回。构造被拒 ⇒ 工厂
//     `0x902648 tbz w0,#0` 立刻析构 ⇒ 进不了 `holder+0x18` 那份 Partner 数组
//     ⇒ 选人页根本看不见。**全表只有 `table[99]`（= id 98）一格是 0x08**。
//   `0x00` ⇒ `0xe1a120`：`[+0x118]=1`、跳到 `0xe1a138` ⇒ `w0=1`、`[+0xa8]=2`、返回
//     true —— 官方 **59 个**在售角色（id 6,7,9,…,96,**99**）走的就是这一条，是全表
//     人数最多的臂。所以"把 id 98 那格从 0x08 改成 0x00"之后，98 的构造结果与最新
//     那个官方角色 id 99 **逐字段相同**，不是我们发明的新组合。
//   `0x04` ⇒ 29 个 id：与 0x00 差在 `[+0xa8]=1`；`0x02` ⇒ id 2,3,4,5：`[+0x118]` 留 0、
//     `[+0xa8]=2`；`0x06` ⇒ id −1 与 id 1：两个标志都留 0、返回 true。
// `0xe1a0f4 cmp w9,#0x64` + `0xe1a0fc b.hi 0xe1a140` ⇒ 越界（id ≥ 100 或 id < −1）
// 走的正是 id 98 现在那一格 = 返回 false。所以写表只允许碰 id ∈ [0,99]，越界不写。
inline constexpr std::size_t kPartnerGateTableIndexBias = 1;
inline constexpr std::size_t kPartnerGateTableEntries = 101;
inline constexpr uint8_t kPartnerGateByteRejected = 0x08;
inline constexpr uint8_t kPartnerGateByteMajorityArm = 0x00;

// ── 引擎会**问到**哪些 id（这和"跳板表里有没有这一格"是两件事）────────────────
// 装载循环 `0x89cd80 cmp w21,#0xc8` ⇒ 引擎开机把 id 0..199 挨个问一遍 `Init`
// （25v 真机数过：`构造请求共 201 次` = −1 与 0..199）。id ≥ 100 进到 `Init` 里
// 走的是 `cmp w9,#0x64 / b.hi 0xe1a140` —— **那一格跳板字节根本不会被读**，
// 而落点 `0xe1a140` 就是 id 98 现在那一格（0x08）指向的同一条臂 ⇒ 对象形状与 98
// 逐字段相同（`+0xa8`/`+0x118` 都停在 0），进不进 `holder+0x18` 那个数组同样只由
// `PartnerInitProbe` 的返回值决定（`feature_lift`，它按 `IsCustomId` 判、不看表）。
// 所以：**我们这侧的 id 定义域 = 0..199；写表的定义域仍然是 0..99**（上面那条不变，
// 越界不写表，也不需要写 —— 表读不到）。名字两张表仍是 100 格（`cmp w0,#0x63`），
// 越界共享 id 98 那条空串臂 ⇒ 100 号往后的显示名只能由我们的 `PartnerNameProbe` 给。
// 上限 199 是引擎自己划的（`#0xc8`），不是我们挑的。
inline constexpr int kPartnerAskIdMin = 0;
inline constexpr int kPartnerAskIdMax = 199;

// ── 每只角色自己带哪几项**我们侧实现**的能力（生成表 `kEmbeddedAbilities` 的位）──────
// 为什么要有这张表：自动播放与自制技能原来各只认配置里的一颗 id（`partners.gate.target_id`
// = 98、`ability.partner_id` = 98）⇒ 一次只能服务一只角色。需求方那份档案里"大肥鱼 auto play"
// 与"克劳德小姐 = 风暴流血 + 宿命光下限"是两只不同的角色，所以取值改由
// `configs/custom_partners.json` 逐角色声明、生成器落成一张表 ⇒ **装上就有效果，
// 不用谁去改机上配置**（D11）。
// 这两位与生成器的 `ABILITY_FLAGS` 必须一致（生成物在命名空间之外、引用不到这里的常量，
// 所以表里写的是数字；对不上的位在 `AbilityFlags` 里会被 warn 出来并按"没有这个能力"处理）。
inline constexpr uint32_t kAbilityAutoplay = 1u << 0;     // manifest 里写 "autoplay"
inline constexpr uint32_t kAbilityCustomGauge = 1u << 1;  // manifest 里写 "custom_gauge"
// 自制**困难条**（#101）：同一条血条通道上的另一种玩法 —— 不换 kind 到 6、不喂池子、
// 不抬下限，而是把这一条血变成 kind 2（困难），再取消 FAR 那一键的回血。
// 为什么要单独一位而不是复用 `custom_gauge`：那一位的含义已经是"风暴流血 + 下限抬高"，
// 两者对同一格（`bar+0x24/+0x40/+0x2c/+0x30`）的要求正好相反，混用等于让一只角色同时
// 要"下限爬"和"归零即判负"。分位之后各只声明自己那一半，选中谁就跑谁的形状。
inline constexpr uint32_t kAbilityCustomGaugeHard = 1u << 2;  // manifest 里写 "custom_gauge_hard"
// 表头自检：`table[0]`（id −1）在这份二进制里是 `0x06`，`table[100]`（id 99）是
// `0x00`。这两格 + 目标格一起对上，才认为"这张表就是它那 101 字节"；
// 任何一格不合 ⇒ 一个字节都不写（版本对不上时的正常出路）。
inline constexpr uint8_t kPartnerGateFingerprintIdMinusOne = 0x06;
inline constexpr uint8_t kPartnerGateFingerprintId99 = 0x00;

// ── 这一格可以写成哪些字节（诊断开关 `gate_byte` 的白名单）───────────────────
// 默认 0x00（人数最多的那条臂，官方 59 个在售角色走它）。其余每一个值都是这张
// 101 字节表里**真实出现过**的另一条臂，语义逐条拆到 `ret` 为止（见 `ArmOfByte`）：
//   0x04 ⇒ 29 个 id 用的：`[+0x118]=1`、`[+0xa8]=1`、true
//   0x11 ⇒ id 72/78/97 用的：`[+0x118]=0`、`[+0xa8]=2`、true
//   0x02 ⇒ id 2,3,4,5 用的：`[+0x118]=0`、`[+0xa8]=2`、true
//   0x06 ⇒ id −1 与 id 1：两字段都 0、true      0x13 ⇒ id 0：额外取一份素材
//   0x29 ⇒ id 91、0x2c ⇒ id 90：两字段 0/1 与 true
// 白名单只收"返回 true 且不改内存里别的字节"的这些，`0x08`（拒绝）不在里面 ——
// 把 98 写成 0x08 等于不写，测不出新东西，反而会让闸门看起来开着却没开。
// 用途：round25e 实测「写成 0x00 之后，问前问后都读到 0x00，引擎照旧拒绝」，
// 而派发区 96 字节（除钩子那 16 字节）与整张 101 字节表都已逐字节对回文件 ⇒
// 剩下的唯一没验过的环节是**臂体在内存里是不是那几条指令**。这一轮用别的臂字节
// 再走一次，配合臂区转储一起定案；白名单外/未列出的字节一律不写（退路不变）。
inline constexpr std::array<uint8_t, 7> kPartnerGateByteChoices{
    static_cast<uint8_t>(kPartnerGateByteMajorityArm), 0x04, 0x11, 0x02, 0x06, 0x13, 0x29};

// 臂区/被调函数的**覆盖范围是版本相关的数值**，一律放在 profile（`partners` 那几格，
// 由 tests/verify_profile.py 逐字节钉住），这里只留语义说明，避免同一个数字出现两份
// 出处：`0xe1a11c br x11` 是派发本身，`0xe1a120 + 4*臂号` 是被跳进来的臂，最后一条臂
// （0x2c ⇒ `0xe1a1d0`）以 `0xe1a1dc b #0xe1a138` 收尾 ⇒ profile 里那 196 字节正好盖住
// `br x11` + 全部臂体 + 函数尾部（`0xe1a140` 的 canary 检查与 `ret`）。

} // namespace arc_helper::cfg::partners
