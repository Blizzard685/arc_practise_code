#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace arc_helper::cfg::ability {

// ---------------------------------------------------------------------------
//  自制技能（风暴流血 + 下限逐渐变高）用到的引擎布局。
//
//  这份文件只有**读出来的常数**，没有任何"改引擎字节"的东西：本特性一个指令都不 patch，
//  只在一处 inline hook 上换参数（血条装配函数的 `x3`/`w2`），之后写的全是引擎自己的
//  堆对象（`LifeBarState` / 血条容器 / 能力对象）。取证全部来自
//  `libcocos2dcpp.so` sha256 143e1c8bd6683a93ac02f895f500b3ff2a1143a528f1dab56788fa655d3cbb23
//  （= 需求方平板真正在跑的那份，profile 7.0.1f），逐条落在
//  `evidence/round26/Claude机制调研.md` §14 与 §15。
//
//  ⚠️ 下面所有偏移**只在那一份二进制上核过**。别的版本一律靠
//  `GameProfile.capabilities.custom_ability = false` 挡住，不在未取证的版本上动。
// ---------------------------------------------------------------------------

// ── 血条对象 `LifeBarState`（RTTI 名串 `12LifeBarState` @ 文件 0x47dacb）──────
// 大小 0xd8：工厂 `0x79cd18` 就是 `new 0xd8` + 全零，装配函数 `0x970574` 逐条写下面这些格。
inline constexpr size_t kLifeBar_size              = 0xd8;
inline constexpr size_t kLifeBar_vptr_off          = 0x00;
// `+0x0c` = "这一条血别掉"（伤害/掉血两处入口的第一条就是读它，`cbz` 直接返回）。
inline constexpr size_t kLifeBar_no_damage_u8_off  = 0x0c;
inline constexpr size_t kLifeBar_cur_f32_off       = 0x10;   // 当前血
inline constexpr size_t kLifeBar_max_f32_off       = 0x18;   // 上限（我们从不写它）
// 工厂 `strh #0x100,[x19,#0x1c]` ⇒ +0x1c=0、+0x1d=1；+0x1d 是"还活着"，kind-6 那段拿它当闸。
inline constexpr size_t kLifeBar_alive_u8_off      = 0x1d;
inline constexpr size_t kLifeBar_storm_r_f32_off   = 0x20;   // 风暴参数 r ∈ [0,1]
// kind-6 那一臂**每 tick 把算出来的 cur 夹在这一格之上**（`0x196c944 ldr s1,[x19,#0x24]` +
// `0x196c94c b.pl` 走"没跌破"、跌破则 `0x196c950..0x196c958` 把池子补回来、`0x196c978 str s1`
// 写进 cur ⇒ cur = max(池子算出来的值, 这一格)）。
// ⚠️ r46 起我们**一个字节都不写这一格**：r45 往这里写自己那条下限曲线，正是需求方看到的
//   「掉到 12 就不掉了」—— 血条被这一格夹住，掉不下去。官方宿命光那条臂也只写 `+0x40`。
inline constexpr size_t kLifeBar_pool_floor_f32_off = 0x24;
inline constexpr size_t kLifeBar_pool_scratch_f32_off = 0x28;
inline constexpr size_t kLifeBar_pool_loss_f32_off  = 0x2c;  // budget*(1−r)
inline constexpr size_t kLifeBar_pool_value_f32_off = 0x30;  // 池子当前值（kind-6 时 cur 就是它）
inline constexpr size_t kLifeBar_cum_heal_f32_off   = 0x34;
inline constexpr size_t kLifeBar_cum_loss_f32_off   = 0x38;
inline constexpr size_t kLifeBar_rate_f32_off       = 0x3c;
// ★ 死亡阈值。引擎自己的终结判定（`GameScene::update` 体 `0x198bed0`）：
//   `0198c728 ldr s0,[x10,#0x10]` / `0198c72c ldr s1,[x10,#0x40]` / `fcmp` / `b.hi 活着`
//   ⇒ cur <= 这一格 就算死。**下限变高只要写这一格，死亡判定由引擎自己做。**
inline constexpr size_t kLifeBar_death_threshold_f32_off = 0x40;
// 涓流预算：`0x196c990` 那段（**所有 kind 都走**）每次取 `min(Δ*3.0, 这一格)` 加进 cur，
// 余额回写这一格；`<= 0` 整段跳过。
// ⚠️ r46 起我们**不写这一格**：r45 往这里续预算 = 需求方看到的「回血极快」。只读它做日志对账。
inline constexpr size_t kLifeBar_heal_budget_f32_off = 0x44;
inline constexpr size_t kLifeBar_historic_min_f32_off = 0x48;  // 工厂把 100.0 写在 +0x4c
inline constexpr size_t kLifeBar_owned_ptr_off      = 0x50;   // 唯一由 D1(`0xab0370`) `operator delete` 的格
inline constexpr size_t kLifeBar_per_note_damage_f32_off = 0x8c;  // budget / 总音符数
// 每键结果处理 `0xba83b0` 的**总闸**：`0xba83c8 ldrb w8,[x0,#0xc]` + `cbz 0xba83e8` ⇒ 这一格
// 为 0 才往下走，非零直接 `ret`。也就是说：**这一格非零的血条，按键根本不进 `+0x8c`/`+0x88`
// 那条链**（我们的 FAR 扣回血 #142 就挂在那条链上）。所以困难条真机第一眼读的就是它 ——
// 日志里没有 `+0x88` 被调那一行，而这一格是非零 ⇒ 结论是"这条链对这种血条不成立"，
// 不是"我们的钩子没装上"。
inline constexpr size_t kLifeBar_perkey_skip_byte_off = 0xc;
// LOST（掉键）那一臂读的字节旗标：`0xba84e4 ldrb w23,[x19,#0x88]`。装配函数在
// `0x9705a8 and w10,w5,#1` / `0x9705c0 strb w10,[x0,#0x88]` 用入参 `w5` 的 bit0 写它，
// 而 `w23` 随后在 `0xba8604 cbz w23, 0xba8648` 当闸 —— 为 0 就直接跳到 `movi d9,#0`
// ⇒ **掉键一滴血都不掉**（101「掉血有延迟 / 和 grievous lady 有差距」的全部原因）。
// ⇒ r46 在装配返回之后把这一格置 1。
inline constexpr size_t kLifeBar_miss_flag_byte_off = 0x88;
inline constexpr size_t kLifeBar_w4_i32_off         = 0x9c;   // 装配时 `stp w4,w2,[x0,#0x9c]` 的前半
inline constexpr size_t kLifeBar_kind_i32_off       = 0xa0;   // ★ 血条 kind（一格 int，互斥）
inline constexpr size_t kLifeBar_host_ptr_off       = 0xa8;   // `str x1,[x0,#0xa8]`
inline constexpr size_t kLifeBar_notes_i32_off      = 0xb0;   // 装配时那条栈参数
// `0x196c6cc ldr w8,[x0,#0xb4]` / `0x196c6f8 str w20,[x19,#0xb4]` —— 每 tick 由调用方递进来的
// "到这一刻为止处理掉的音符数"，引擎用它算 Δ（`Δ = (新值 − 这一格旧值)/1000.0`，`0x196c6f0`）
// 也用它当进度分子（`0x196c898 scvtf s2,w20` / `0x196c8ac fdiv`）。⇒ 我们的"下限随进度爬"
// 就用这一格当分子：**引擎自己维护的单调计数器，不用我们另外估。**
inline constexpr size_t kLifeBar_processed_notes_i32_off = 0xb4;
inline constexpr size_t kLifeBar_flag_d0_u8_off     = 0xd0;   // 风暴装载那段最后 `strb #1,[x19,#0xd0]`
inline constexpr size_t kLifeBar_ability_ptr_off    = 0xc8;   // ★ 能力对象（全库唯一写点 = 装配函数）

// 合法 kind 位图（`0x9705d0..0x9705dc` 用 `1<<kind` 与它 `tst`）= {2,6,7,8,9,11,12,13,14}。
inline constexpr uint32_t kLifeBar_legal_kind_mask = 0x7bc4u;
// 引擎会**跑死亡判定**的 kind（`0x198c6f8 cmp w8,#0xb` + `0x198c708 mov w10,#0xbc4`）= {2,5,6,7,8,9,11}。
// 判定读的是**会话**那一格（`GameScene+0x144`），不是血条自己的 `+0xa0` ⇒ 只换血条 kind 不够，
// 会话那一格也得是这里面的值，否则"下限"拦不到人。
inline constexpr uint32_t kSession_fail_check_kind_mask = 0xbc4u;
inline constexpr int kSession_fail_check_kind_max = 0xb;

inline constexpr bool IsLifeBarKindLegal(int kind) {
    return kind >= 0 && kind <= 31 &&
           (kLifeBar_legal_kind_mask & (1u << static_cast<uint32_t>(kind))) != 0;
}
inline constexpr bool SessionKindRaisesFail(int kind) {
    return kind >= 0 && kind <= kSession_fail_check_kind_max &&
           (kSession_fail_check_kind_mask & (1u << static_cast<uint32_t>(kind))) != 0;
}

// ── 血条容器 = `LifeBarState::init` 的 x1（`ScoreState`，vptr `0x1a4aa50`）──────────
// 归属是静态钉死的（r43 那一轮的反汇编）：装配工厂 `0x79cd18` 在 `0x79cdd0 mov x1,x27` 把
// 调用方的 x19 原样递给 `init`，`init` 在 `0x9705b4 str x1,[x0,#0xa8]` 把它存成血条的反向指针；
// 引擎自己后来就是顺着这一格读模型的（`0x9706ec ldr x8,[x19,#0xa8]` → `0x9706f4 ldr x8,[x8,#0x60]`）。
// ⇒ 我们在钩子里拿到的 `host` **就是容器本身**。
inline constexpr size_t kBarContainer_kind_i32_off    = 0x94;  // 建血条时的查表键（`0x13170d4 stp w24,w2,[x0,#0x90]`）
inline constexpr size_t kBarContainer_active_i32_off  = 0x98;  // FAIL 判定用它挑"当前那条"（`0x198c71c`）
inline constexpr size_t kBarContainer_begin_ptr_off   = 0xa0;  // `vector<LifeBarState*>::begin`（`0x198c724`）
inline constexpr size_t kBarContainer_end_ptr_off     = 0xa8;
// `0x13170c8 str x3,[x0,#0xc8]` —— 容器身上那一颗能力指针。它和血条的 `+0xc8` 是**两格**
// （血条那格由 `init` 在 `0x9705bc` 写，容器这格在 `init` 之前就写好了）。
// 引擎没给我们这一号造能力 ⇒ 这一格是 0 ⇒ HUD 拿不到能力对象，只能画默认那条。
// 我们在血条装配返回之后把它对齐成我们那颗（见 `CustomAbility::AdoptBar`）。
inline constexpr size_t kBarContainer_ability_ptr_off = 0xc8;
inline constexpr size_t kBarContainer_model_ptr_off   = 0x60;  // `0x9706f4 ldr x8,[x8,#0x60]` → 谱面模型
// ★ 官方宿命光（kind 9）那条"下限爬"的**分子**：`0x1453b48 ldr s0,[x8,#0x24]`。
// 它不是"已处理音符数"，是**命中数** —— `0x9d5560..0x9d5594` 那三个计数器就在容器身上：
// `+0x20` 只在 PURE 时 ++、`+0x24` 在 PURE 或 FAR 时 ++、`+0x28` 只在 LOST 时 ++
// （`x19` 在那一段就是容器：`0x9d559c ldp x26,x27,[x19,#0xa0]` 读的是血条向量，
//  `0x9d55cc ldr w8,[x19,#0x94]` 读的是容器 kind）。
// ⇒ `p = 命中数 / 总音符数`，满连时 p → 1。
inline constexpr size_t kBarContainer_elapsed_i32_off = 0x24;
inline constexpr size_t kBarContainer_min_read_bytes  = kBarContainer_end_ptr_off + sizeof(uintptr_t);

// ── 会话那一格（`PlaySession::init` 写进 `session+0x144`）───────────────────────
// 引擎的死亡判定（`0x198c6f4 ldr w8,[x19,#0x144]` + `tst (1<<w8), #0xbc4`）先读这一格筛掩码，
// 过了才去 `[[+0x38]+0x98]` 挑当前那条血比 `cur > bar+0x40`（`0x198c72c`）。
// ⚠️ r45 之前是**反查**会话（顺着 `+0x38 == 容器` 扫场景对象）——r45 真机读数是"一局都反查不到"
//   （会话的 `+0x38` 是血条建完之后才填的），所以那一整套路子作废。
// ⇒ r46 改成在 `PlaySession::init`（`0xa80f94`）上直接换它的入参 `w6`，见下面那段。

// ── 谱面模型（`[host+0x60]`）───────────────────────────────────────────────
// `0xbf69dc ldr w9,[x8,#0xb8]` = 喂池子那条曲线读的分母；`0x1453b54 ldr s1,[x9,#0xb8]` +
// `scvtf` = 官方 kind-9 那条"下限爬"的分母 ⇒ 两颗都是**整数**音符数，只是用途不同。
inline constexpr size_t kModel_total_notes_i32_off = 0xb8;   // 预算曲线 + kind-9 的分母
// `0x196c8a4 ldr s0,[x8,#0xbc]` + `scvtf s0,s0`：kind-6 池衰减那臂的**进度分母**。
inline constexpr size_t kModel_progress_total_i32_off = 0xbc;
inline constexpr size_t kModel_child_ptr_off       = 0x18;   // `0xbf6a48 ldr x8,[x8,#0x18]`
inline constexpr size_t kModel_note_scale_flag_off = 0x54;   // 非 0 ⇒ 预算 *0.8

// ── 能力对象（`CharacterAbility`）——我们自己造的那一颗 ──────────────────────
// 引擎侧的形状（vptr 用的就是 `_ZTV16CharacterAbility + 0x10`）：
//   +0x00 vptr / +0x08 引用计数（`0x1575034` 那个基类构造写 1）
//   / +0x0c..+0x0e 三个字节（基类 +0x58 拿它们推 kind）/ +0x10 f32 初始血
// D1(`0xd0ce28`) 真会 `operator delete` `[x0+0x88]/[x0+0x70]/[x0+0x58]` ⇒ 我们的对象
// 全程静态、且 +0x00/+0x08 换成空析构，绝不交给引擎释放。
inline constexpr size_t kAbility_object_size       = 0x120;   // ≥ 官方对象最大字段偏移，余量给将来的槽
inline constexpr size_t kAbility_vptr_off          = 0x00;
inline constexpr size_t kAbility_refcount_i32_off  = 0x08;   // `0x1575040 str w9,[x0,#0x8]`（=1）
inline constexpr size_t kAbility_kind_bytes_off    = 0x0c;    // u8 ×3
inline constexpr size_t kAbility_initial_hp_f32_off = 0x10;   // 基类 +0x48 就是 `ldr s0,[x0,#0x10]`
// ★ 困难条那一个字节：`0x188d7cc strb w22,[x21,#0xc]`（官方 `gauge_hard` 就写这一格），
// 基类 kind getter `0x19de9b8` 读 `+0xd→1 / +0xc→2 / +0xe→5` ⇒ 置 `+0xc` = kind 2。
// 贴图那一头读的是**这一格原始字节**，不是虚表 `+0x58`（我们早就覆写过 `+0x58`，r44 仍然是蓝的）。
// 融合形状（kind 6）这三个字节表达不出来，所以只在困难变体上置。
inline constexpr size_t kAbility_kind_hard_byte_off = 0x0c;

// 引擎会在血条上调到的能力槽位（两跳普查定下来的集合，见 §14.3）。
inline constexpr size_t kAbility_vcall_d0_off       = 0x00;   // .complete-in-charge 析构
inline constexpr size_t kAbility_vcall_d1_off       = 0x08;   // 析构本体（基类会 free 三个字段）
// `() -> int`。官方基类 `0x7c6fd8` = `mov w0,#1; ret`；`CharacterAbilityTempestGauge`
// 覆写成 `0x19a6bd8` = `mov w0,wzr; ret`。**没找到调用点**（按 `bar+0xc8` → `ability+0x28`
// → `blr` 那条链扫全库 0 命中），所以这颗的语义未知。
// ⇒ 我们按"顶替谁就跟谁"处理：困难变体顶的是官方 `gauge_hard` 造出来的**基类**对象 ⇒ 回 1；
//   融合变体顶的是 `CharacterAbilityTempestGauge` ⇒ 回 0。见 `CustomAbility::AnswerFlag28`。
inline constexpr size_t kAbility_vcall_flag28_off   = 0x28;
inline constexpr size_t kAbility_vcall_seed_hp_off  = 0x48;   // `() -> float`，装配时播种初始血
inline constexpr size_t kAbility_vcall_kind_off     = 0x58;   // `() -> int`，这一条血要哪个 kind
inline constexpr size_t kAbility_vcall_amount_off   = 0x88;   // `(host, s0=量, s1=倍率, w2=事件) -> float 追加`
inline constexpr size_t kAbility_vcall_loss_off     = 0x90;   // `(host, s0=掉血量) -> float 追加`
inline constexpr size_t kAbility_vcall_notify_off   = 0x98;   // `(host) -> void`
inline constexpr size_t kAbility_vcall_scale_off    = 0xa0;   // `(host) -> float 倍率`（基类恒 1.0）
inline constexpr size_t kAbility_vcall_before_hp_off = 0xc8;  // `(host) -> void`，每次写 HP 的开头
// 这两条本轮没找到调用点，但**基类实现是 `fmov s0,#1.0`（恒 ×1）**。
// 我们不拷官方虚表（见 `CustomAbility.hpp` 顶部），所以这两格要**显式**覆写成 `ReturnOne`
// —— 留在"返回 0"那一档会把倍率乘成 0。
inline constexpr size_t kAbility_vcall_one_a8_off   = 0xa8;
inline constexpr size_t kAbility_vcall_one_c0_off   = 0xc0;
// ★ 掉血那条路真正要乘的两格（`0x1667504`）：
//   `166753c ldr x8,[x8,#0xb8]; blr` → `fmov s9,s0`
//   `1667624 ldr x8,[x8,#0xb0]; blr` → `166762c fmul s9,s9,s0`
//   官方基类两格都是 `fmov s0,#1.0`（`0x195c7fc` / `0x176bfb8`）。
//   r44 把它们填成"返回 0" ⇒ s9 = 0 ⇒ **LOST 一滴血都不掉**（101「血条不会掉」的全部原因）。
inline constexpr size_t kAbility_vcall_loss_mul_b8_off = 0xb8;
inline constexpr size_t kAbility_vcall_loss_mul_b0_off = 0xb0;

// 我们填的槽 = 表头 2 格（offset_to_top / typeinfo*）+ 官方基类那 34 格函数槽。
// ★ 34 是**数出来的**：`_ZTV16CharacterAbility` 的函数槽是 `0x1AFF508..0x1AFF610`（重定位全是
//   `R_AARCH64_RELATIVE`、指向 `.text`），紧接着的 `0x1AFF618` 已经是**下一颗 typeinfo 对象**
//   （`+0x00` = `GLOB_DAT addend 0x10` 那颗 vptr、`+0x08` = 指向 `.rodata` 的名字串）。
//   早先按 `0x118/8` = 35 留的那一格"余量"落在 typeinfo 头上；现在表里填的是我们自己的
//   `ReturnZero`，多一格也只是多一颗返回 0 的槽，但下标和官方对齐更好对账。
inline constexpr size_t kAbility_vtable_header_words = 2;
inline constexpr size_t kAbility_vtable_slot_count = 0x110 / sizeof(uintptr_t);

// ── 两种形状各自要往血条里塞的那一个 kind ───────────────────────────────────
// 融合（#130，角色 104）= kind 6 = 风暴那条（`hp_bar_tempest_up/down.png`），旋钮 `bar_kind`；
// 困难（#142，角色 101）= kind 2，**不是旋钮**，是取证来的等式：
// 官方 `gauge_hard` 那条臂（`0x908560..0x90858c`）做的事只有两件 —— 造一颗**基类**
// `16CharacterAbility`（`0x176dc18 mov w0,#0xa0` = `new 0xa0`）+ 把它的 `+0xc` 那个字节
// 置起来（`0x188d7cc strb w22,[x21,#0xc]`）。kind 不是它直接写的 —— 基类那颗 kind getter
// （`+0x58` = `0x19de9b8`）读 `+0xd→1 / +0xc→2 / +0xe→5`，所以"+0xc 有值"推出来的就是 2。
// ⇒ 我们做同一件事的形状：塞 kind 2，**不去调它那条臂**。
inline constexpr int kGaugeKind_fused = 6;
inline constexpr int kGaugeKind_hard = 2;
// 「归零即判负」为什么不需要任何专用开关：`bar+0x40`（死亡阈值）全库只有官方 kind-9 那条臂
// 写（`0x1453b74 str s0,[x19,#0x40]`），困难条从工厂拿到的是全零 ⇒ 阈值恒为 0.0，
// 引擎那条比较（`0x198c728` cur 对 +0x40）就是"血掉光就输"。我们只要**别去写那一格**。
//
// 血条变体：同一条接管通道上的两种形状，由名册里那两位能力标记各自点亮一颗。
//   fused（104 克劳德小姐）= kind 6 + 风暴池子 + 下限爬 + 掉键加速 + 接住止血；
//   hard （101 GPT）       = kind 2 + 池子/地板/止血/加速一笔都不写 + FAR 不回血。
// 为什么按变体分叉而不是"全开然后夹一下"：kind 6 的 cur 每帧由池子重算，池子必须喂；
// kind 2 的 cur 由引擎按键累加，喂了池子、抬了地板反而会把"归零即判负"变成"到 70 就输"。
inline constexpr int kGaugeVariant_fused = 0;
inline constexpr int kGaugeVariant_hard = 1;

// `+0x88` 那个槽的事件类型（现场读到的 `mov w2,#…`）：
//   掉血路径 = 调用方给 0/1/2（`0xba83f8..0xba8408` 逐条比较），每 tick 涓流 = 3（`0x196c9dc`），
//   回血路径 = 0 且 s0=5.0（`0xfead4c..0xfead54`）⇒ 只有 3 是"每 tick 那点回血"的可靠标识。
// 0/1/2 各自是谁由**上游**定：`0x9d5560..0x9d5570` 按同一个数分派三个计数器
// （`[x19+0x20]` 只在 ==0 时加、`+0x24` 在 ==0 或 ==1 时加、`+0x28` 只在 ==2 时加）
// = 「PURE 计一次、PURE+FAR 合计算命中、LOST 单独计」⇒ 0=PURE、1=FAR、2=LOST。
// 紧接着 `0x9d55c0 bl 0xba83b0` 把同一个数原样递进 `+0x88` 的 `w2`。
inline constexpr int kAmountEvent_pure = 0;
inline constexpr int kAmountEvent_far = 1;
inline constexpr int kAmountEvent_lost = 2;
inline constexpr int kAmountEvent_trickle = 3;

// ── 钩子目标：血条装配函数 `LifeBarState::init` ────────────────────────────
// `0x970574` 的头 16 字节（逐字节取自取证文件）：
//   `sub sp,sp,#0xc0` / `str d8,[sp,#0x80]` / `stp x29,x30,[sp,#0x88]` / `str x23,[sp,#0x98]`
// 序言里**没有 SIMD 预索引写**（`stp x29,x30,[sp,#-0x30]!` 那种真机崩过两次），
// 所以 shadowhook 的蹦床可以安全重定位 —— 与 `GameProfile.hpp` 里 `scene_frame` 那条同口径。
inline constexpr std::array<uint32_t, 4> kLifeBarInitSignatureWords = {
    0xd10303ff,  // sub sp, sp, #0xc0
    0xfd0043e8,  // str d8, [sp, #0x80]
    0xa908fbfd,  // stp x29, x30, [sp, #0x88]
    0xf9004ff7,  // str x23, [sp, #0x98]
};

// 装配函数的 C 侧形状（x0..x7 + 一条栈参数；栈参数就是 `init` 里 `[x29,#0x38]` 读进 `+0xb0` 的那个）。
// 我们必须在 hook 里把它一起收、一起原样递回去，否则原函数会读到我们帧里的垃圾。
struct LifeBarInitArgs {
    void *self;
    void *host;
    int32_t kind;
    void *ability;
    int32_t w4;
    int32_t w5;
    int32_t w6;
    int32_t w7;
    int32_t stack_arg;
};

// ── 钩子目标二：HUD 血条贴图 `HPBar::init`（`0x17f94d8`）─────────────────────
// 贴图是**装配那一刻**挑的：入参 `w1` 被搬到 `w22`（`0x17f9514 mov w22,w1`），进一张跳转表。
// 官方困难条 = 2（`img/hp_bar_hard.png`）、官方风暴条 = 6（`img/hp_bar_tempest_up/down.png`）、
// 风暴条 + 宿命光下限叠层 = 9。`+0x398` 存的就是这个数，建成之后全库只在 `0x17faacc`
// 被再读一次（守 `== 11` 那颗 konzetsu 对象）⇒ 把它改成 2 / 9 是安全的。
// 头 16 字节逐条取自取证文件；序言里没有 SIMD 预索引写（`stp q?,[sp,#-0x..]!`），
// 与 `LifeBarState::init` 同一口径，shadowhook 的蹦床可以安全重定位。
inline constexpr std::array<uint32_t, 4> kHpBarInitSignatureWords = {
    0xd10503ff,  // sub sp, sp, #0x140
    0xfd006be8,  // str d8, [sp, #0xd0]
    0xa90e7bfd,  // stp x29, x30, [sp, #0xe0]
    0xa90f6ffc,  // stp x28, x27, [sp, #0xf0]
};
inline constexpr int kGaugePlayModifier_hard = 2;
// 融合那一只（104）要的是 **9** 而不是 6：9 那张图 = 风暴条 + 宿命光的下限叠层，
// 也就是需求方要的那句「下限随游玩逐渐抬高」在画面上看得见。6 只有风暴条、没有下限线。
inline constexpr int kGaugePlayModifier_fused = 9;

// ── 钩子目标三：会话 `PlaySession::init`（`0xa80f94`）────────────────────────
// 入参 `w6` 被搬到 `w23`（`0xa80fc8 mov w23,w6`），它在 `0xa80fec str w6,[x0,#0x144]`
// 写进**会话那一格** —— 引擎死亡判定的掩码筛子（`0x198c6f4 ldr w8,[x19,#0x144]` +
// `tst (1<<w8), #0xbc4`），不在掩码里就**根本不跑** `cur > bar+0x40` 那条比较。
// 同一个 `w23` 还在 `0xa81214` 被当作 `w1` 递给血条容器建造器 `0xb77120` ⇒ 一处改动，
// 「拦不拦得住人」和「容器按哪一条建血条」两件事一起成立。
// 它来自 `0xd15e58` 的第 5 个参数（`0xd15e88 mov w21,w5` → `0xd15f28 mov w6,w21`），
// 而那一位又是 `playSetup+0x324`；官方只在认出特定搭档时才填它，我们这一号是 0。
// ⚠️ 调用点 `0xd15f84` 压了 **6 条栈参数**（`[sp]=w24 [sp+8]=w9 [sp+0x10]=w13 [sp+0x18]=w8
//   [sp+0x20]=w11 [sp+0x28]=w10`）⇒ 钩子的签名必须把它们一起收、一起原样递回去，
//   否则原函数读到的是我们帧里的垃圾。8 个寄存器参数全是整数/指针（`x7` 在 `0xa80fb4`
//   被存进 `[sp,#0x28]`），没有一个走浮点寄存器。
inline constexpr std::array<uint32_t, 4> kPlaySessionInitSignatureWords = {
    0xd10543ff,  // sub sp, sp, #0x150
    0xa90f7bfd,  // stp x29, x30, [sp, #0xf0]
    0xa9106ffc,  // stp x28, x27, [sp, #0x100]
    0xa91167fa,  // stp x26, x25, [sp, #0x110]
};
inline constexpr int kPlaySessionInitStackArgs = 6;

// ── 官方宿命光（kind 9）那条"下限爬"曲线 ───────────────────────────────────
// `0x1453b34 ldr w8,[x19,#0xa0]` / `cmp w8,#9` / `b.ne` ⇒ 只有 kind 9 走。
// `0x1453b40 ldr x8,[x19,#0xa8]`（容器）→ `0x1453b44 ldr x9,[x8,#0x60]`（模型）
// `0x1453b48 ldr s0,[x8,#0x24]`（命中数）`0x1453b54 ldr s1,[x9,#0xb8]`（总音符数）
// `scvtf` ×2 → `fdiv`（p）→ `0x1453b64 fmul s1,s0,s2`（70p）→ `0x1453b68 fmul s0,s0,s1`（70p²）
// → `0x1453b70 fadd`（70p² + 70p）→ `0x1453b74 str s0,[x19,#0x40]`。
// ⚠️ 它**没有封顶**：p=1 时是 140，而血条上限是 100 ⇒ 满连也活不过 p≈0.8。
//    这是官方那条臂原样的形状，我们照搬；`floor_scale` 旋钮（默认 1.0 = 官方）留给人调。
inline constexpr float kOfficialFloorScale = 70.0f;

// ── 风暴预算曲线（`0xbf69d4` 里逐条抄回来的**机制**，不是调用它）────────────
//   total < 1        ⇒ 0
//   total <= 399     ⇒ total*0.5 + 200
//   total <= 599     ⇒ (total-400)*0.5 + 280
//   其余             ⇒ (total-600)/5.0 + 360
// 再 `/2.5`；`[[model+0x18]+0x54] != 0` 时再 `*0.8`（0x413030 那颗 double 实测 = 0.8）。
inline constexpr float kStormBudgetBaseSmall = 200.0f;
inline constexpr float kStormBudgetBaseMid = 280.0f;
inline constexpr float kStormBudgetBaseLarge = 360.0f;
inline constexpr int kStormBudgetSplitMid = 400;
inline constexpr int kStormBudgetSplitLarge = 600;
inline constexpr float kStormBudgetDivisor = 2.5f;
inline constexpr float kStormBudgetScale = 0.8f;
inline constexpr float kStormPoolTotal = 100.0f;  // `0xbf6a88 mov w8,#0x42c80000` = 100.0
// 每调用一次的涓流上限：`0x196c99c mov x8,#0x404e000000000000`（**double 60.0**），
// 乘的是 `s8` —— 而 `s8` 不是时间，是**这次和上次之间处理的音符数 / 1000**
// （`0x196c6e0 sub w8,w20,w8` → `0x196c6e4 mov w9,#0x447a0000` → `0x196c6e8 scvtf s0,w8`
//  → `0x196c6ec fmov s1,w9` → `0x196c6f0 fdiv s8,s0,s1`；`0x447a0000` = float 1000.0）。
//  ⇒ 每 1000 个音符才流满 60 点，且受 `+0x44` 封顶。
// ⚠️ 同一颗 s8 也是上面两个 `exp2f` 的参数 ⇒ 累计回血/掉血队列（`+0x34/+0x38`）
//   按音符进度慢慢转移，不是按秒 —— 这就是"接一串键才慢慢止血"的量化口径。
inline constexpr float kStormTrickleRate = 60.0f;
inline constexpr float kStormNoteDeltaDivisor = 1000.0f;  // `0x196c6e4 mov w9,#0x447a0000`

inline constexpr float StormBudgetRaw(int total_notes) {
    if (total_notes < 1) return 0.0f;
    if (total_notes <= 399) return static_cast<float>(total_notes) * 0.5f + kStormBudgetBaseSmall;
    if (total_notes <= 599) {
        return static_cast<float>(total_notes - kStormBudgetSplitMid) * 0.5f + kStormBudgetBaseMid;
    }
    return static_cast<float>(total_notes - kStormBudgetSplitLarge) / 5.0f + kStormBudgetBaseLarge;
}

// `/2.5` 与那条件 `*0.8` 都在这一层；调用方只需要给"总音符数 + 那个字节"。
inline constexpr float StormBudget(int total_notes, bool scaled) {
    const float value = StormBudgetRaw(total_notes) / kStormBudgetDivisor;
    return scaled ? value * kStormBudgetScale : value;
}

// 池子两格：`+0x2c = budget*(1−r)`（`0xbf6a9c`），`+0x30 = 100 − +0x2c`（`0xbf6ab8`）。
// ⚠️ 后一条**只在 `+0x2c < 100` 时写**（`0xbf6aa0 fcmp / 0xbf6aac b.pl 0xbf6ac0` 跳过）——
// 这是引擎自己的规则，我们照搬，不做"保险起见夹一下"，否则曲末那一段的口径就不是风暴的口径了。
inline constexpr float StormLossPool(float budget, float r) {
    return budget * (1.0f - r);
}
// `+0x2c >= 100` ⇒ `0xbf69d4` **不写** `+0x30`（那一格留在工厂给的 0）⇒ 引擎返回 true，调用方跟着不写。
inline constexpr bool StormWritesValuePool(float loss_pool) { return loss_pool < kStormPoolTotal; }
inline constexpr float StormValuePool(float loss_pool) {
    return loss_pool >= kStormPoolTotal ? 0.0f : kStormPoolTotal - loss_pool;
}

// 曲子里"每一键该掉多少"：`0xbf6aa4 fmul s1,s1,s4`（s4 = 2−r，`0xbf6a8c`）之后
// `0xbf6ac0 fdiv s0,s1,s0` ⇒ **`+0x8c = budget*(2−r)/总音符数`**，不是 budget/总数。
inline constexpr float StormPerNoteDamage(float budget, float r, int total_notes) {
    return total_notes < 1 ? 0.0f
                           : budget * (2.0f - r) / static_cast<float>(total_notes);
}

// kind-6 那一臂每 tick 算出来的"当前血"（本轮逐条复算，见 §15.2）：
//   cur = clamp( +0x30 + 转移量 + (+0x2c)*(1−进度),  +0x24,  +0x18 )
// ⇒ 开局进度 0 时正好是 `+0x30 + +0x2c = 100`（满血），**随进度把 `+0x2c` 那一份扣干净**
//   = "慢慢扣血"的机制载体。r46 起我们**不再写 `+0x24`**（r45 写它 = 「掉到 12 就不掉」）。

// ── 数值旋钮的默认值（都在 `CustomAbility` 的 AH_CFG 里被引用）───────────────
// ⚠️ 这一族**没有 host 测试**：这些是纯算式、本该钉住（`*_host_test.cpp`），但写期望值
//   得先把 `+0x2c/+0x30/+0x8c` 三颗池子的真机读数对回来（#129），否则钉的是我算的数、
//   不是引擎的数。取证过的地址那一头由 `tests/verify_profile.py` 的字节钉兜着。
inline constexpr int kMaxTrackedBars = 8;
inline constexpr float kDefaultInitialHp = 100.0f;
// r 的取值不是拍的：`+0x2c = budget*(1−r)` 就是"整曲要流血掉的那一摞"，
//   r = 1 ⇒ 那一摞 = 0 ⇒ **完全不掉血**（只剩每键伤害），不是"从满血开始掉"；
//   r = 0 ⇒ 那一摞 = budget（长曲普遍 > 100）⇒ 引擎跳过 `+0x30`，进度到 1 时 cur 归 0，
//          等于"曲末必死"，太狠。
// ⇒ 0.5 是"长曲(预算 ~176)流到 88、短曲(~120)流到 60"这一档，配 100 的血正好是
//   "一路往下掉但掉不到底"，也就是需求方记的那句"血条会慢慢扣血"。可调。
inline constexpr float kDefaultStormR = 0.5f;
// FAR 那一键的原始回血被我们扣掉的比例：1.0 = 一滴都不给（技能原文「判定为模糊时不会获取
// 任何回忆率」），0.0 = 交回引擎原本的形状。引擎在 `0xba8460 fadd s8,s8,s0` 把我们 `+0x88`
// 的返回值**原样加到**那一键的量上，所以"扣多少"就是一个比例，不是一条新路径。
// 上限钉在 1.0 是刻意的：>1 会让 `s8` 变成负数，而负数在 `0x1453a50 fadd s2,s2,s0` 那一格
// 就是**额外掉血** —— 那是档案里没写过的行为，不留这个口。
inline constexpr float kDefaultFarHealCut = 1.0f;

} // namespace arc_helper::cfg::ability
