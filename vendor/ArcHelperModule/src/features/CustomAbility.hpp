#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "config/AbilityConfig.h"
#include "config/PartnerConfig.h"
#include "features/Feature.hpp"
#include "game/GameProfile.hpp"

namespace arc_helper {

// 血条技能：101「GPT」的困难收集条 + 104「克劳德小姐」的风暴条融宿命光下限。
//
// ── r46 的路线（他 2026-12-05 点头，取代 2026-10-29 的「全自研」）──────────────
// 官方能力对象由引擎自己造（`CustomPartners::AttachEngineAbilities` 按 `skill.id`
// 补挂 `gauge_hard` / `gauge_tempest`）；我们**只补官方没有的那两笔**，并且把
// r45 之前自造的三处写入全部删掉。三条症状各自的根因与落点：
//
//   ① 101「血条不是红色」
//      贴图是 `HPBar::init`（`0x17f94d8`）装配那一刻按入参 `w1` 挑的（`0x17f9514 mov w22,w1`
//      → 跳转表）。我们那一格落在默认分支。⇒ **第二个钩子**把它置成 2（`img/hp_bar_hard.png`）；
//      104 置成 9 = 风暴条 + 宿命光下限叠层（需求方要的「下限抬起来」在画面上看得见）。
//
//   ② 101「掉血有延迟」
//      `bar+0x88` 那一字节为 0。LOST 那一臂（`0xba83b0`）在 `0xba8604 cbz w23, 0xba8648`
//      直接跳到 `0xba8648 movi d9,#0` ⇒ **掉键一滴血都不掉**，整段伤害路径
//      （`0x1667504`）被跳过。⇒ 装配返回后我们把这一字节置 1（`0x9705a8 and w10,w5,#1`
//      / `0x9705c0 strb w10,[x0,#0x88]` 是引擎自己写它的那一条，我们写的是同一格）。
//
//   ③ 104「掉到 12 就不掉 / 回血极快 / 下限不上升」
//      前两条是我们自己写的：`+0x24`（kind-6 池子地板，把 cur 夹上来 = 血条不再往下掉）
//      与 `+0x44` + `+0x30`（涓流预算 + 回注 = 回血通道）。**三处全删。**
//      第三条是下限写错了曲线：官方宿命光（kind 9）那条臂在 `0x1453b4c..0x1453b74`
//      写的是 `bar+0x40 = 70p² + 70p`，`p = 命中数 / 总音符数`
//      （`0x1453b48 ldr s0,[x8,#0x24]` 容器身上的 PURE+FAR 计数 / `0x1453b54 ldr s1,[x9,#0xb8]`）。
//      我们照抄这一条，**只写 `+0x40`**（死亡阈值），不写 `+0x24`。
//
// ── 三处 inline hook ────────────────────────────────────────────────────────
//   1. `LifeBarState::init`（`0x970574`）：换 `x3` 能力对象、换 `w2` kind。
//   2. `HPBar::init`（`0x17f94d8`）：换 `w1` 贴图。
//   3. `PlaySession::init`（`0xa80f94`）：换 `w6` 会话 kind —— 它写进 `session+0x144`
//      （引擎死亡判定的掩码筛子 `0x198c6f4` + `0xbc4`），不换就**根本不跑**
//      `cur > bar+0x40` 那条比较：下限抬得起来但拦不住人，归零也判不了负。
// 每一处都只在「我们这一号被选中」之后动手，钩子本身常驻不撤（撤它要动引擎里已经铺好的
// 蹦床，风险比多走一次分支大得多；这一层从头到尾没往代码段写过任何一个字节）。
//
// ── 我们那颗能力对象 ────────────────────────────────────────────────────────
// 静态数组 + 我们自己的虚表。**没覆写的槽一律返回 0**，不能从官方基类整张拷过来
// （r45 试过又撤了）：官方槽里有几颗会拿 `+0x30`/`+0x40`/`+0x50`/`+0x58`/`+0x70`/`+0x88`
// 当指针解引用，而我们这颗没跑过官方基类构造、那些格子全是 0 ⇒ 引擎一旦调到就是闪退。
// 覆写的那几格逐条对过官方基类的实现：
//   `+0x48` 官方 `0x19ff100` = `ldr s0,[x0,#0x10]`；`+0xa0`/`+0xa8`/`+0xb0`/`+0xb8`/`+0xc0`
//   官方都是 `fmov s0,#1.0; ret`；`+0x88`/`+0x90` 官方都是 `movi d0,#0; ret`；
//   `+0x30`/`+0x38` 官方都是 `mov w0,wzr; ret`；`+0xc8` 官方是光 ret；`+0x98` 官方是光 ret。
// ⇒ 我们在这些格上的行为与官方基类**逐格等价**，只有真正要改的那三格不同：
//   `+0x58`（答 kind）、`+0x88`（困难条 FAR 不回血）、`+0xc8`（融合条抬下限）。
// `+0x28` 官方基类回 1、`CharacterAbilityTempestGauge` 回 0 ⇒ 按变体跟着走。
class CustomAbility : public Feature {
public:
    static CustomAbility &Instance();

    void Install(const cfg::GameProfile &profile);

    // 角色门观测到"选中了谁"时叫一声（网络那条 + 离线选中通知那条都汇在同一个漏斗里）。
    // 只有我们这一号被选中时，后面新建的血条才归我们管。
    void OnPartnerSelected(int partner_id, const char *source);

private:
    CustomAbility();

    struct BarEntry {
        uintptr_t bar = 0;
        uintptr_t host = 0;
        // 我们塞进去的那个 kind，`IsTrackedBar` 拿它对账（引擎之后把它改了 = 这条血已经不归我们了）。
        int32_t kind = 0;
        // 这一条血是按哪一种形状接管下来的（`kGaugeVariant_fused` / `_hard`）。
        // **随表存而不是现读 `gauge_variant_`**：换角色那一头只翻代号，表要等游玩线程下一次
        // 进钩子才清 —— 现读会让上一局那几条血被新角色的形状写一遍。
        int32_t variant = cfg::ability::kGaugeVariant_fused;
    };

    void PrepareBlob(const cfg::GameProfile &profile);
    // 装配返回之后跑：把掉键旗标置上、给融合变体喂风暴池子、登记。
    void AdoptBar(uintptr_t bar, uintptr_t host, int32_t applied_kind, int32_t variant,
                  uint32_t original_kind, uintptr_t original_ability);
    bool RegisterBar(uintptr_t bar, uintptr_t host, int32_t variant);
    // 逐格校验"这条血还活着、而且确实是我们那条"：vptr == LifeBarState、反指针 == host、
    // kind == 我们塞进去的那个。血条被引擎释放后这块内存会被复用，这一关就是防那一手的。
    bool IsTrackedBar(const BarEntry &entry) const;
    bool ValidateSessionHost(uintptr_t host, uintptr_t &out_container, uintptr_t &out_model,
                             const char **out_reason);
    // 官方风暴装载 `0x7f3e1c` 里逐条抄回来的那几笔（机制照搬，**不调用它**）。
    // 它逐条是：`bar+0xa0 = 6` / `bar+0x20 = r` / `bar+0x34,+0x38 = 0` / `0xbf69d4(bar)`
    // / `bar+0xd0 = 1`；`0xbf69d4` 的算法已逐条复算过，与 `StormBudgetRaw` 等价。
    void ApplyStormPools(uintptr_t bar, uintptr_t model);
    // 这一局要往血条里塞的那一个 kind：困难变体恒为 `kGaugeKind_hard`（= 官方 `gauge_hard`
    // 那条臂推出来的同一个数），融合变体用旋钮 `bar_kind`。**装配钩子和 `+0x58` 那一槽都走
    // 这一颗** ⇒ 不会出现"血上写的 kind 与能力对象答的 kind 两个值"那种自相矛盾的现场。
    int32_t InjectedBarKind() const;
    // 贴图那一格（`HPBar::init` 的 `w1`）。0 = 不改。
    int32_t InjectedPlayModifier() const;
    // 会话那一格（`PlaySession::init` 的 `w6`）。0 = 不改。
    int32_t InjectedSessionKind() const;
    // 能力槽收到的只有 `(ability, host)`，**没有血条自己** ⇒ 靠 host 反查登记表，
    // 把这一局归我们管的每条血都推一遍下限（`+0x88` 与 `+0xc8` 两条路都汇到这一颗）。
    void UpdateBarsForHost(uintptr_t host);
    // 换角色时网络线程只翻一个代号，真正清表由游玩线程在下一次进钩子时做（表只归游玩线程动）。
    void ResetIfGenerationChanged();
    void LogObservedBar(uintptr_t bar, uintptr_t host, uint32_t original_kind,
                        uint32_t applied_kind, uintptr_t original_ability);
    // 三处钩子共用的那道闸：这一号被选中、blob 备好、开关开着、不是只观测。
    bool WantsTakeover() const;

    // ── 钩子 ────────────────────────────────────────────────────────────────
    static uint32_t HandleLifeBarInit(void *self, void *host, int32_t kind, void *ability,
                                      int32_t w4, int32_t w5, int32_t w6, int32_t w7,
                                      int32_t stack_arg);
    // `HPBar::init` / `PlaySession::init` 的参数全是整数与指针（逐条核过调用点：没有一颗走
    // 浮点寄存器），所以统一按 `uint64_t` 收、按原样递回。栈参数必须一起收一起递 ——
    // `PlaySession::init` 的调用点 `0xd15f84` 压了 6 条；我们按 8 条收，多出来的两格落在
    // 调用方自己的栈帧里（一直是映射着的），原函数不读它们 ⇒ 不会把真值挤掉。
    // 返回类型用 `uintptr_t` 而不是 `uint32_t`：`init` 这一族有的返回 `bool`、有的返回指针，
    // 按 64 位原样把 x0 递回去两种都不会截断。
    static uintptr_t HandleHpBarInit(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                     uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                                     uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3,
                                     uint64_t s4, uint64_t s5, uint64_t s6, uint64_t s7);
    static uintptr_t HandlePlaySessionInit(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                           uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                                           uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3,
                                           uint64_t s4, uint64_t s5, uint64_t s6, uint64_t s7);

    // ── 我们自己那颗能力对象的槽位 ─────────────────────────────────────────
    static void Nop(void *self);
    static float SeedInitialHp(void *self);
    static int32_t AnswerKind(void *self);
    static int32_t AnswerFlag28(void *self);
    static float AdjustAmount(void *self, void *host, float amount, float scale, int32_t event);
    static float AmountScale(void *self, void *host);
    static float ReturnOne(void *self, void *host);
    // 没覆写的槽一律填这一颗。返回 `double` 是刻意的：`movi d0,#0` 同时把 w0 和 s0 清干净 ⇒
    // 无论调用方按 int 还是按 float 读，拿到的都是 0（与官方基类那几格的形状逐条一致）。
    static double ReturnZero(void *self, void *host);
    static void BeforeHpUpdate(void *self, void *host);

    bool installed_ = false;
    bool blob_ready_ = false;
    bool hpbar_hooked_ = false;
    bool session_hooked_ = false;
    uintptr_t lib_base_ = 0;
    uintptr_t lifebar_vptr_ = 0;
    uintptr_t object_addr_ = 0;
    const cfg::GameProfile *profile_ = nullptr;

    // vtable = 表头（offset_to_top / typeinfo*）+ 槽位；对象本体只放引擎会读的那几格。
    std::array<uintptr_t, cfg::ability::kAbility_vtable_header_words +
                              cfg::ability::kAbility_vtable_slot_count>
        vtable_{};
    alignas(16) std::array<uint8_t, cfg::ability::kAbility_object_size> object_{};

    // 本局归我们管的血条（引擎一次建几条是运行时才知道的）。
    // 只有游玩线程动这张表（装配钩子 + 槽位都在那一头），所以不加锁，但读写都过一遍校验。
    std::array<BarEntry, cfg::ability::kMaxTrackedBars> bars_{};
    uint32_t bar_count_ = 0;
    uint32_t logged_adoptions_ = 0;
    uint32_t logged_amount_calls_ = 0;
    uint32_t logged_floor_updates_ = 0;
    uint32_t logged_rejections_ = 0;
    uint32_t logged_art_ = 0;
    uint32_t logged_session_ = 0;
    // 游玩线程上一次清表时对应的代号（只在游玩线程读写，和 bars_ 同一条线程）。
    uint32_t applied_generation_ = 0;

    std::atomic<bool> armed_{false};
    std::atomic<int> last_observed_partner_{-1};
    // 这一局按哪一种形状接管（`kGaugeVariant_fused` / `_hard`）。与 `armed_` 同一线程写
    // （角色门观测）、同一线程读（槽位都在游玩那一头），所以同样只走 relaxed。
    std::atomic<int32_t> gauge_variant_{cfg::ability::kGaugeVariant_fused};
    // 换角色 ⇒ 代号 +1。血条表由游玩线程在下一次进钩子时清，网络线程绝不碰表。
    std::atomic<uint32_t> generation_{0};

    // ── 旋钮（默认值全在 `config/AbilityConfig.h`，测试钉那一头）─────────────
    AH_CFG(enabled, true);
    // 我们这一号角色的 partner id。现在这一颗**只是退路**：名册里只要有任何一号标了
    // `custom_gauge` / `custom_gauge_hard`（#136 的 `kEmbeddedAbilities`，从 manifest 的
    // `abilities` 生成），接管血条就完全按那张表走，这一格不看；一条没标才回到这里。
    AH_CFG(partner_id, 98, cfg::partners::kMinimumPartnerId, cfg::partners::kMaximumPartnerId);
    // 只观测、不动手：真机第一轮就靠它把"这一局到底建了几条血、kind 是多少、
    // 能力指针原本是谁"抄回来，抄完再关掉它。
    AH_CFG(observe_only, false);
    // 塞进 `w2` 的血条 kind；0 = 不改 kind（只换能力对象）。合法集合见 kLifeBar_legal_kind_mask。
    // ⚠️ 这一颗只管**融合变体**（`custom_gauge`）那一只；困难变体塞的是它自己那一个数
    // （`kGaugeKind_hard`，见 `InjectedBarKind`）。
    AH_CFG(bar_kind, 6, 0, 31);
    // 困难变体（角色 101）总闸。关掉 ⇒ 标了 `custom_gauge_hard` 的那一号**整个不接管**：
    // 血条交回引擎、官方 `gauge_hard` 那条自己就在跑（r46 起技能串也真的挂在名册上）。
    AH_CFG(hard_gauge_takeover, true);
    // FAR 那一键的原始回血扣掉多少：1.0 = 一滴都不给（档案原文「不会获取任何回忆率」），
    // 0.0 = 引擎原本的形状（= 只保留「归零即判负」这一半）。上限 1.0 的理由见
    // `kDefaultFarHealCut` 那段 —— 越过 1.0 这一键会变成额外掉血，档案里没有这一条。
    AH_CFG(far_heal_cut, cfg::ability::kDefaultFarHealCut, 0.0f, 1.0f);
    AH_CFG(initial_hp, cfg::ability::kDefaultInitialHp, 1.0f, 1000.0f);
    AH_CFG(storm_r, cfg::ability::kDefaultStormR, 0.0f, 2.0f);
    // 下限曲线的整体倍率：1.0 = 官方宿命光那条 `70p² + 70p` 原样；调小 = 抬得慢一点。
    // 官方那条**没有封顶**（p=1 时是 140，而血条上限是 100）⇒ 满连也活不过 p≈0.8。
    // 这是引擎自己的形状，我们照搬；嫌狠就调这一颗。
    AH_CFG(floor_scale, 1.0f, 0.0f, 2.0f);
    // 融合变体要的贴图：9 = 风暴条 + 宿命光下限叠层；6 = 只有风暴条；0 = 不改贴图。
    AH_CFG(fused_art_modifier, cfg::ability::kGaugePlayModifier_fused, 0, 31);
    // 会话那一格换不换：不换 ⇒ 引擎不跑死亡判定 ⇒ 「下限」看得见但拦不住人、
    // 「归零即判负」也只剩观感。
    AH_CFG(force_session_kind, true);
    // `bar+0x88`（掉键旗标）置不置：不置 ⇒ LOST 那一臂 `0xba8604 cbz w23` 直接跳到
    // `movi d9,#0` ⇒ 掉键一滴血都不掉。
    AH_CFG(force_miss_flag, true);
};

} // namespace arc_helper
