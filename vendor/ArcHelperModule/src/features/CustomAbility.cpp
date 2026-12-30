#include "features/CustomAbility.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include "config/CustomChartConfig.h"
#include "config/ModuleConfig.h"
#include "config/PartnerConfig.h"
#include "features/CustomPartners.hpp"
#include "manager/HookManager.hpp"
#include "utils/Log.h"
#include "utils/MemoryUtils.hpp"

namespace arc_helper {
namespace {

constexpr size_t kVtableHeader = cfg::ability::kAbility_vtable_header_words;
constexpr size_t kPointerSize = sizeof(uintptr_t);

// 把"能力对象虚表槽偏移"翻译成我们自己那张表的下标：`vtable_[kVtableHeader + off/8]`。
// 引擎侧的形状是 `ldr x8,[x0]; ldr x8,[x8,#off]; blr x8` ⇒ 读的就是这一格。
bool SlotIndex(size_t vcall_off, size_t &out_index) {
    if (vcall_off % kPointerSize != 0) return false;
    out_index = kVtableHeader + vcall_off / kPointerSize;
    return out_index < kVtableHeader + cfg::ability::kAbility_vtable_slot_count;
}

bool ReadWordAt(uintptr_t address, uint32_t &out) {
    if (address == 0 || !mem::ProcMaps::IsReadable(address, sizeof(uint32_t))) return false;
    out = *reinterpret_cast<const volatile uint32_t *>(address);
    return true;
}

// 下面这些读数每一颗都先过一次 `/proc/self/maps` 再 deref。
// 理由不是洁癖：血条是引擎 new 出来又 free 掉的对象，free 之后那块地址可能已经不可读；
// 未判读就 deref 正是本轮之前那种"日志全绿、人没了"的形状（`报告.md` §16.22 同类）。
uintptr_t ReadPtrAt(uintptr_t address) {
    if (address == 0 || (address % kPointerSize) != 0) return 0;
    if (!mem::ProcMaps::IsReadable(address, kPointerSize)) return 0;
    return mem::Read<uintptr_t>(address);
}

int32_t ReadInt32At(uintptr_t address) {
    if (address == 0 || (address % sizeof(int32_t)) != 0) return 0;
    if (!mem::ProcMaps::IsReadable(address, sizeof(int32_t))) return 0;
    return mem::Read<int32_t>(address);
}

float ReadFloatAt(uintptr_t address) {
    if (address == 0 || (address % sizeof(float)) != 0) return 0.0f;
    if (!mem::ProcMaps::IsReadable(address, sizeof(float))) return 0.0f;
    return mem::Read<float>(address);
}

uint32_t ReadByteAt(uintptr_t address) {
    if (address == 0 || !mem::ProcMaps::IsReadable(address, 1)) return UINT32_MAX;
    return mem::Read<uint8_t>(address);
}

// 写之前必须过 `IsWritable`：目标页一旦被回收/重映射，直接写 = SIGSEGV。
// 写不成只返回 false，调用方继续跑 —— 宁可技能差一格效果，也不带着半个状态往下走。
bool WriteFloatAt(uintptr_t address, float value) {
    if (address == 0 || (address % sizeof(float)) != 0) return false;
    if (!mem::ProcMaps::IsWritable(address, sizeof(float))) return false;
    mem::Write<float>(address, value);
    return ReadFloatAt(address) == value;
}

bool WriteByteAt(uintptr_t address, uint8_t value) {
    if (address == 0 || !mem::ProcMaps::IsWritable(address, 1)) return false;
    mem::Write<uint8_t>(address, value);
    return ReadByteAt(address) == value;
}

bool WritePtrAt(uintptr_t address, uintptr_t value) {
    if (address == 0 || (address % kPointerSize) != 0) return false;
    if (!mem::ProcMaps::IsWritable(address, kPointerSize)) return false;
    mem::Write<uintptr_t>(address, value);
    return ReadPtrAt(address) == value;
}

// 「这一条血原本挂在哪个能力对象上」在日志里的说法。逐等比较的是**取证到的那颗基类 vptr**，
// 不是猜库的边界（`GetLibBase()` 只给起点，长度不在这一层的证据里）。
const char *DescribeAbility(uintptr_t ability, uintptr_t base_vptr) {
    if (ability == 0) return "没有能力对象（引擎原本就没给这一格）";
    if (base_vptr != 0 && ReadPtrAt(ability) == base_vptr) return "官方基类 CharacterAbility 那套";
    if (base_vptr != 0) return "某个官方派生能力类（覆写过虚表）";
    return "未取证的能力对象";
}

} // namespace

CustomAbility &CustomAbility::Instance() {
    static CustomAbility feature;
    return feature;
}

CustomAbility::CustomAbility() : Feature("CustomAbility") {}

void CustomAbility::Install(const cfg::GameProfile &profile) {
    if (installed_) return;
    installed_ = true;
    profile_ = &profile;

    if (!enabled_) {
        ARC_LOGI("自制技能：开关关闭 ⇒ 血条一个字节都不动（流血/下限都不生效）");
        return;
    }
    // 这一族偏移只在逐条取过证的版本上填 ⇒ 未取证的版本一律不动。
    // 判据走 `capabilities`（和 Autoplay/CustomCharts/角色门同一口径），不新加一套开关。
    if (!profile.capabilities.custom_ability) {
        ARC_LOGI("自制技能：这一版（%s）没取证血条那一族偏移 ⇒ 不装（技能不生效，其余照旧）",
                 profile.version_name ? profile.version_name : "?");
        return;
    }
    if (profile.ability.lifebar_init == 0 || profile.ability.character_ability_typeinfo == 0 ||
        profile.ability.lifebar_state_vptr == 0) {
        ARC_LOGW("自制技能：`ability` 那几格有 0（init=%zx typeinfo=%zx lifebar_vptr=%zx）⇒ 不装",
                 static_cast<size_t>(profile.ability.lifebar_init),
                 static_cast<size_t>(profile.ability.character_ability_typeinfo),
                 static_cast<size_t>(profile.ability.lifebar_state_vptr));
        return;
    }

    auto &hook_manager = HookManager::Instance();
    if (!hook_manager.EnsureReady()) {
        ARC_LOGW("自制技能：钩子层没就绪 ⇒ 不装");
        return;
    }
    lib_base_ = hook_manager.GetLibBase();
    if (lib_base_ == 0) {
        ARC_LOGW("自制技能：库基址没拿到 ⇒ 不装");
        return;
    }
    lifebar_vptr_ = lib_base_ + profile.ability.lifebar_state_vptr;
    PrepareBlob(profile);

    // 空签名 + 按偏移定位：入口指纹已经在下面逐条核过了。和角色门/解锁名单同一做法 ——
    // 再让 HookManager 拿这 16 字节去全库扫一遍只会多一种"匹配到别处"的失败模式。
    // （`IsReadable(addr, 0)` 直接是 false，所以这 16 字节的空签名不能省。）
    static constexpr std::array<uint8_t, 16> kNoSignature{};

    // 逐条核入口头 4 条指令。核不上就是"内存里跑的不是取证那个入口" ⇒ 那一处一个字节都不动。
    const auto verify_entry = [this](uintptr_t offset,
                                     const std::array<uint32_t, 4> &expected,
                                     const char *what) -> bool {
        std::array<uint32_t, 4> live{};
        for (size_t i = 0; i < live.size(); ++i) {
            if (!ReadWordAt(lib_base_ + offset + i * sizeof(uint32_t), live[i]) ||
                live[i] != expected[i]) {
                ARC_LOGW("自制技能：%s 模块+0x%x 的头 4 条 = %08x %08x %08x %08x ｜ 期望 "
                         "%08x %08x %08x %08x ⇒ 对不上 ⇒ 这一处不挂",
                         what, static_cast<unsigned>(offset), live[0], live[1], live[2], live[3],
                         expected[0], expected[1], expected[2], expected[3]);
                return false;
            }
        }
        return true;
    };

    // ① 血条装配 `LifeBarState::init`：换能力对象 + 换 kind。**这一处是主件**，挂不上就整个不装。
    if (!verify_entry(profile.ability.lifebar_init, cfg::ability::kLifeBarInitSignatureWords,
                      "血条装配入口")) {
        return;
    }
    uintptr_t lifebar_target = 0;
    auto lifebar_registration = hook_manager.RegisterInlineHook(
        lifebar_target, profile.ability.lifebar_init, std::span<const uint8_t>(kNoSignature),
        HandleLifeBarInit, "lifebar init",
        /*allow_offset_if_sig_empty=*/true);
    if (!lifebar_registration || !hook_manager.CommitInlineHook(lifebar_registration)) {
        ARC_LOGW("自制技能：入口指纹对得上但钩子挂不上 ⇒ 技能不生效（血条回到引擎原本的形状）");
        return;
    }

    // ② HUD 贴图 `HPBar::init`：换 `w1`（2 = 困难那张红条 / 9 = 风暴条 + 宿命光下限叠层）。
    // 挂不上只丢"血条颜色"，不丢技能本身 ⇒ 记一行继续。
    if (profile.ability.hpbar_init != 0 &&
        verify_entry(profile.ability.hpbar_init, cfg::ability::kHpBarInitSignatureWords,
                     "HUD 血条贴图入口")) {
        uintptr_t hpbar_target = 0;
        auto hpbar_registration = hook_manager.RegisterInlineHook(
            hpbar_target, profile.ability.hpbar_init, std::span<const uint8_t>(kNoSignature),
            HandleHpBarInit, "hpbar art init",
            /*allow_offset_if_sig_empty=*/true);
        hpbar_hooked_ = hpbar_registration &&
                        hook_manager.CommitInlineHook(hpbar_registration);
        if (!hpbar_hooked_) {
            ARC_LOGW("自制技能：HUD 血条贴图钩子挂不上 ⇒ 血条颜色仍是引擎默认那一张"
                     "（技能数值照常生效）");
        }
    }

    // ③ 会话 `PlaySession::init`：换 `w6`（写进 `session+0x144` = 死亡判定的掩码筛子）。
    // 挂不上 ⇒ 「下限」抬得起来但拦不住人、「归零即判负」也只剩观感 ⇒ 记一行继续。
    if (profile.ability.play_session_init != 0 &&
        verify_entry(profile.ability.play_session_init,
                     cfg::ability::kPlaySessionInitSignatureWords, "会话入口")) {
        uintptr_t session_target = 0;
        auto session_registration = hook_manager.RegisterInlineHook(
            session_target, profile.ability.play_session_init,
            std::span<const uint8_t>(kNoSignature), HandlePlaySessionInit, "play session init",
            /*allow_offset_if_sig_empty=*/true);
        session_hooked_ = session_registration &&
                          hook_manager.CommitInlineHook(session_registration);
        if (!session_hooked_) {
            ARC_LOGW("自制技能：会话钩子挂不上 ⇒ 引擎不跑死亡判定：下限抬得起来但拦不住人，"
                     "「归零即判负」也只剩观感");
        }
    }

    if (bar_kind_ != 0 && !cfg::ability::IsLifeBarKindLegal(bar_kind_)) {
        ARC_LOGW("自制技能：bar_kind=%d 不在引擎允许的集合（位图 %x）里 ⇒ 这一格按 0 处理"
                 "（只换能力对象，不改 kind）", bar_kind_, cfg::ability::kLifeBar_legal_kind_mask);
    }
    // 三颗旋钮各管一种形状 ⇒ 装机的这一行把两边都说清楚，别让人以为改 `bar_kind`
    // 就能把克劳德小姐换成困难条（真那样池子就没人读了）。
    ARC_LOGI("自制技能：装配钩子 模块+0x%x｜贴图钩子=%s（模块+0x%x）｜会话钩子=%s（模块+0x%x）｜"
             "配置里的目标 id=%d；融合形状（名册标 custom_gauge）= kind %d、初始血 %.1f、"
             "风暴 r=%.2f、下限 = 官方 %.0f·(p+p²)×%.2f、贴图 %d｜困难形状（标 custom_gauge_hard）"
             "= kind %d、FAR 回血扣 %.0f%%、贴图 %d、接管=%s；%s",
             static_cast<unsigned>(profile.ability.lifebar_init),
             hpbar_hooked_ ? "已挂" : "没挂", static_cast<unsigned>(profile.ability.hpbar_init),
             session_hooked_ ? "已挂" : "没挂",
             static_cast<unsigned>(profile.ability.play_session_init), partner_id_, bar_kind_,
             initial_hp_, storm_r_, cfg::ability::kOfficialFloorScale, floor_scale_,
             fused_art_modifier_, cfg::ability::kGaugeKind_hard, far_heal_cut_ * 100.0f,
             cfg::ability::kGaugePlayModifier_hard,
             hard_gauge_takeover_ ? "开" : "关（这一号整个不接管，血条交回引擎）",
             observe_only_ ? "只观测不动手" : "动手");
}

void CustomAbility::PrepareBlob(const cfg::GameProfile &profile) {
    vtable_.fill(0);
    object_.fill(0);

    // 表头两格是 Itanium ABI 的虚表前置：
    //   [vptr-0x10] = offset_to_top（单继承 = 0）
    //   [vptr-0x8]  = **真** typeinfo —— 这里复用官方 `CharacterAbility` 那一颗。
    // 为什么不能留空：血条层每次写 HP 的开头会连做两次 `__dynamic_cast`（`0x1453ab4` 起，
    // 源类型 = `[GOT 0x1b59b00]` = 这颗 typeinfo，目标 = `ClearBasedOnScore`/`BestGrade`，
    // 转中就 `str s0,[bar,#0x10]` **直接覆盖当前血**）。
    // 指到真 typeinfo ⇒ 走"比名字串指针"那条不崩的路，两次都转不中 ⇒ 血条数值由我们说了算；
    // 指到垃圾 ⇒ 转换函数自己读越界 ⇒ 崩。这是 §14.7 第 3 点的硬要求。
    vtable_[0] = 0;
    vtable_[1] = lib_base_ + profile.ability.character_ability_typeinfo;

    // ★ 虚表**不能**从官方基类整张拷过来 —— r45 试过又撤了，理由是硬的：
    //   我们这颗对象是静态数组、没跑过官方基类构造，`+0x30`/`+0x40`/`+0x50`/`+0x58`/`+0x70`/
    //   `+0x88` 全是 0；而官方槽里有几颗会拿这些格子当指针解引用（`+0x028` 读 `+0x40`、
    //   `+0x078` 读 `+0x50`、`+0x100` 把 `+0x10` 当指针、`+0x0f0` 读 `+0x30`/`+0x40`）。
    //   拷过来 = 引擎一旦调到那几格就是往 0 或往 0x42c80000 上跳 ⇒ 闪退。
    //   反过来，官方那几颗**我们真用得上**的倍率槽实现只有 `fmov s0,#1.0; ret`
    //   （`0x161e5a8` / `0x176bfb8` / `0x195c7fc` / `0xf4d90c`），和我们的 `ReturnOne` 一模一样
    //   ⇒ 显式覆写就够，拷整张表一分不多换、风险却无界。
    //   所以：没实现的槽一律返回 0（r44 跑了一整轮没崩，实证可用），实现的槽逐个覆写。
    const uintptr_t zero_fn = reinterpret_cast<uintptr_t>(&ReturnZero);
    for (size_t slot = 0; slot < cfg::ability::kAbility_vtable_slot_count; ++slot) {
        vtable_[kVtableHeader + slot] = zero_fn;
    }

    // 槽位收的是**已经换算成整数的函数地址**：C++ 里函数指针不能隐式转成 `void *`
    // （C 可以），而这张表本来就是 `uintptr_t` 数组 ⇒ 换算留在调用点，一眼看得出投进去的是谁。
    const auto set_slot = [this](size_t vcall_off, uintptr_t fn, const char *name) {
        size_t index = 0;
        if (!SlotIndex(vcall_off, index) || index >= vtable_.size()) {
            ARC_LOGE("自制技能：槽位 %s（+%#x）算不进我们的表 ⇒ 该槽保持返回 0", name,
                     static_cast<unsigned>(vcall_off));
            return;
        }
        vtable_[index] = fn;
    };
    // 析构两颗必须是光 ret：官方基类 D1（`0xd0ce28`）真会 `operator delete`
    // `[x0+0x88]/[x0+0x70]/[x0+0x58]`，而我们这颗是静态数组 —— 被 free 一次就是坏内存。
    set_slot(cfg::ability::kAbility_vcall_d0_off, reinterpret_cast<uintptr_t>(&Nop), "D0");
    set_slot(cfg::ability::kAbility_vcall_d1_off, reinterpret_cast<uintptr_t>(&Nop), "D1");
    set_slot(cfg::ability::kAbility_vcall_flag28_off, reinterpret_cast<uintptr_t>(&AnswerFlag28),
             "+0x28 旗标");
    set_slot(cfg::ability::kAbility_vcall_seed_hp_off, reinterpret_cast<uintptr_t>(&SeedInitialHp),
             "+0x48 初始血");
    set_slot(cfg::ability::kAbility_vcall_kind_off, reinterpret_cast<uintptr_t>(&AnswerKind),
             "+0x58 kind");
    set_slot(cfg::ability::kAbility_vcall_amount_off, reinterpret_cast<uintptr_t>(&AdjustAmount),
             "+0x88 追加量");
    // ★ `+0x90`（追加掉血）官方基类是 `movi d0,#0; ret` ⇒ 用 `ReturnZero` 逐格等价。
    //   r45 在这里自己造了一条"连续掉键线性加速"，那正是需求方看到的「和 tempistissimo
    //   对立的机制差得很远」—— 官方那条臂没有任何加速，我们也不加。
    set_slot(cfg::ability::kAbility_vcall_loss_off, reinterpret_cast<uintptr_t>(&ReturnZero),
             "+0x90 掉血");
    set_slot(cfg::ability::kAbility_vcall_scale_off, reinterpret_cast<uintptr_t>(&AmountScale),
             "+0xa0 倍率");
    set_slot(cfg::ability::kAbility_vcall_before_hp_off,
             reinterpret_cast<uintptr_t>(&BeforeHpUpdate), "+0xc8 更新头");
    // ★ 这四格的官方基类实现**逐条核过**：`0x161e5a8` / `0x176bfb8` / `0x195c7fc` / `0xf4d90c`
    //   都是 `fmov s0,#1.0; ret` ⇒ 我们的 `ReturnOne` 与官方等价。
    //   `+0xb8`/`+0xb0` 是掉血那条路真正要乘的两格（`0x166753c` / `0x1667624`）—— r44 把它们
    //   留在"返回 0"那一档 ⇒ LOST 的量被乘成 0 ⇒ 101「血条不会掉」。
    set_slot(cfg::ability::kAbility_vcall_one_a8_off, reinterpret_cast<uintptr_t>(&ReturnOne),
             "+0xa8");
    set_slot(cfg::ability::kAbility_vcall_one_c0_off, reinterpret_cast<uintptr_t>(&ReturnOne),
             "+0xc0");
    set_slot(cfg::ability::kAbility_vcall_loss_mul_b8_off, reinterpret_cast<uintptr_t>(&ReturnOne),
             "+0xb8 掉血倍率");
    set_slot(cfg::ability::kAbility_vcall_loss_mul_b0_off, reinterpret_cast<uintptr_t>(&ReturnOne),
             "+0xb0 掉血倍率");

    const uintptr_t vptr = reinterpret_cast<uintptr_t>(vtable_.data() + kVtableHeader);
    std::memcpy(object_.data() + cfg::ability::kAbility_vptr_off, &vptr, sizeof(vptr));
    // 引用计数：官方基类构造 `0x1575034` 写的是 1（`str w9,[x0,#0x8]`）。我们这颗会被容器
    // `+0xc8` 那一格指上（见 `AdoptBar`），引擎任何一处 `retain/release` 都会动这一格。
    // 从 1 起步 ⇒ 一次 release 落到 0 会走 `delete this` ⇒ 打的是我们换成光 ret 的 D0，
    // 不会真 free；从 0 起步则是 -1、永远到不了 0，也不会 free。两条都不会坏内存，
    // 但从 1 起步更接近官方形状（万一有代码断言"引用计数 > 0"）。
    const int32_t refcount = 1;
    std::memcpy(object_.data() + cfg::ability::kAbility_refcount_i32_off, &refcount,
                sizeof(refcount));
    // 引擎装配时读 `ability->+0x48()` 播种初始血，我们那一颗直接返回旋钮值；
    // `+0x10` 照样填上 —— 基类实现就是 `ldr s0,[x0,#0x10]`，别给以后留一颗 0。
    std::memcpy(object_.data() + cfg::ability::kAbility_initial_hp_f32_off, &initial_hp_,
                sizeof(initial_hp_));
    object_addr_ = reinterpret_cast<uintptr_t>(object_.data());
    blob_ready_ = true;

    ARC_LOGI("自制技能：能力对象已备好 = %p（虚表 %p，typeinfo=%p=模块+0x%x，"
             "官方基类 vptr=%p，表长 %zu 格）",
             reinterpret_cast<void *>(object_addr_), reinterpret_cast<void *>(vptr),
             reinterpret_cast<void *>(vtable_[1]),
             static_cast<unsigned>(vtable_[1] - lib_base_),
             reinterpret_cast<void *>(lib_base_ + profile.ability.ability_base_vptr),
             vtable_.size());
}

bool CustomAbility::WantsTakeover() const {
    return armed_.load(std::memory_order_relaxed) && blob_ready_ && enabled_ && !observe_only_;
}

// ── 钩子①：`LifeBarState::init`（`0x970574`）──────────────────────────────

uint32_t CustomAbility::HandleLifeBarInit(void *self, void *host, int32_t kind, void *ability,
                                          int32_t w4, int32_t w5, int32_t w6, int32_t w7,
                                          int32_t stack_arg) {
    auto &feature = Instance();
    const uintptr_t bar = reinterpret_cast<uintptr_t>(self);
    const uintptr_t host_addr = reinterpret_cast<uintptr_t>(host);
    const uintptr_t original_ability = reinterpret_cast<uintptr_t>(ability);

    const bool armed = feature.armed_.load(std::memory_order_relaxed);
    // 这一局按哪一种形状接管。装配钩子和 `+0x58` 那一槽**都**从这里取数，所以不会出现
    // "血上写的 kind 与能力对象答的 kind 不一致"那种现场（那种不一致会直接反映到贴图与臂）。
    const int32_t variant = feature.gauge_variant_.load(std::memory_order_relaxed);
    const int32_t want_kind = feature.InjectedBarKind();
    // ★ 动手之前先把"这一局的容器形状"过一遍 —— 这一步必须在 `CALL_ORIG` **前面**做，
    //   因为 `w2` 一旦换成 6，引擎就走池子那一臂：没喂过池子的 kind-6 血条每帧算出来的是
    //   `clamp(0+0+0, 地板, 上限)`，血条会直接躺平。所以"改 kind"和"喂池子"必须一起成立，
    //   对不上就整条交回引擎（官方的 kind、官方的能力对象，一个字节都不写）。
    uintptr_t pre_container = 0;
    uintptr_t pre_model = 0;
    const char *pre_reason = nullptr;
    const bool host_shape_ok =
        armed && feature.blob_ready_ &&
        feature.ValidateSessionHost(host_addr, pre_container, pre_model, &pre_reason);
    // 只在"我们这一号被选中"之后新建的血条上动手。钩子本身常驻不撤：撤它要动引擎里已经铺好的
    // 蹦床，那条路的风险比多走一次分支大得多 —— 和自动播放"补丁必须成对撤"不一样，
    // 这一层从头到尾没往代码段写过任何一个字节。
    const bool takeover = feature.WantsTakeover() && host_shape_ok;
    const bool take_kind = want_kind != 0 && cfg::ability::IsLifeBarKindLegal(want_kind);

    if (armed && feature.blob_ready_ && !feature.observe_only_ && !host_shape_ok &&
        feature.logged_rejections_ < 3) {
        ++feature.logged_rejections_;
        ARC_LOGW("自制技能：host=%p 的形状自检没过（%s）⇒ 这一条血整条交回引擎"
                 "（不改 kind、不换能力对象、不喂池子，流血/下限都不生效）",
                 reinterpret_cast<void *>(host_addr), pre_reason ? pre_reason : "未说明");
    }

    const int32_t applied_kind = (takeover && take_kind) ? want_kind : kind;
    void *const applied_ability =
        takeover ? reinterpret_cast<void *>(feature.object_addr_) : ability;

    // ★ 贴图那一头读的是**能力对象身上的原始字节**，不是虚表 `+0x58`（我们早就覆写过那一槽，
    //   r44 仍然是蓝的）。官方 `gauge_hard` 就是在基类构造里 `strb w22,[x21,#0xc]`
    //   （`0x188d7cc`），基类 kind getter `0x19de9b8` 从那一格推出 kind 2（`+0xd→1 / +0xc→2 /
    //   +0xe→5`）。所以困难变体必须在 `CALL_ORIG` **之前**把这一格置上 —— 引擎建血条时就要读它。
    //   融合形状（kind 6）这三个字节表达不出来，保持 0（官方那两颗也没有置）。
    feature.object_[cfg::ability::kAbility_kind_hard_byte_off] =
        (takeover && variant == cfg::ability::kGaugeVariant_hard) ? 1 : 0;

    // 9 个参数**原样**递回：栈上那一条（`init` 里读进 `bar+0xb0` 的 `[x29,#0x38]`）也必须带上，
    // 否则原函数读到的是我们帧里的垃圾。剩下的装配（池子以外的字段、标志位、返回值）全由
    // 引擎自己做 —— 我们只是"换了它要用的那颗对象"和"要哪一条血"。
    const uint32_t result =
        CALL_ORIG(HandleLifeBarInit, self, host, applied_kind, applied_ability, w4, w5, w6, w7,
                  stack_arg);

    if (takeover) {
        feature.AdoptBar(bar, host_addr, applied_kind, variant, static_cast<uint32_t>(kind),
                         original_ability);
    } else if (armed && feature.observe_only_) {
        // 只观测那一轮也把"这一局建了几条血、原本是什么 kind、能力指针原本是谁"抄回来（#129）。
        feature.LogObservedBar(bar, host_addr, static_cast<uint32_t>(kind),
                               static_cast<uint32_t>(kind), original_ability);
    }
    return result;
}

// ── 钩子②：`HPBar::init`（`0x17f94d8`）—— 只换 `w1` 贴图 ────────────────────
// 需求方看到的「血条不是红色的」就在这一格：贴图是装配那一刻按 `w1` 挑的（`0x17f9514
// mov w22,w1` → 跳转表），我们那一格落在默认分支。`+0x398` 存的就是这个数，建成之后全库只在
// `0x17faacc` 被再读一次（守 `== 11` 那颗 konzetsu 对象）⇒ 改它是安全的。
// 钩子本身常驻不撤（同 ①）；不归我们管的那些血条原样透传。

uintptr_t CustomAbility::HandleHpBarInit(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                         uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                                         uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3,
                                         uint64_t s4, uint64_t s5, uint64_t s6, uint64_t s7) {
    CustomAbility &feature = Instance();
    uint64_t art = a1;
    if (feature.WantsTakeover()) {
        const int32_t want = feature.InjectedPlayModifier();
        if (want != 0) {
            art = static_cast<uint64_t>(static_cast<uint32_t>(want));
            if (feature.logged_art_ < 4) {
                ++feature.logged_art_;
                ARC_LOGI("自制技能：HUD 血条贴图 —— 原 w1=%llu ⇒ 换成 %d（2 = hp_bar_hard 那张红条；"
                         "9 = 风暴条 + 宿命光下限叠层）",
                         static_cast<unsigned long long>(a1), want);
            }
        }
    }
    return CALL_ORIG(HandleHpBarInit, a0, art, a2, a3, a4, a5, a6, a7, s0, s1, s2, s3, s4, s5, s6,
                     s7);
}

// ── 钩子③：`PlaySession::init`（`0xa80f94`）—— 只换 `w6` 会话 kind ───────────
// `w6` 在 `0xa80fec str w6,[x0,#0x144]` 写进会话那一格，也就是引擎死亡判定的掩码筛子
// （`0x198c6f4 ldr w8,[x19,#0x144]` + `tst (1<<w8), #0xbc4`）。官方只在认出特定搭档时才填它，
// 我们这一号是 0 ⇒ 不在掩码里 ⇒ 引擎**根本不跑** `cur > bar+0x40` 那条比较：
// 「下限」抬得起来但拦不住人、「归零即判负」也只剩观感。
// 同一个 `w23` 还在 `0xa81214` 被当作 `w1` 递给血条容器建造器 ⇒ 一处改动两件事一起成立。
// ⚠ 调用点 `0xd15f84` 压了 6 条栈参数 ⇒ 必须一起收、一起递回去，否则原函数读到的是我们帧里的垃圾。

uintptr_t CustomAbility::HandlePlaySessionInit(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                               uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                                               uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3,
                                               uint64_t s4, uint64_t s5, uint64_t s6, uint64_t s7) {
    CustomAbility &feature = Instance();
    uint64_t session_kind = a6;
    if (feature.WantsTakeover()) {
        const int32_t want = feature.InjectedSessionKind();
        if (want != 0) {
            session_kind = static_cast<uint64_t>(static_cast<uint32_t>(want));
            if (feature.logged_session_ < 4) {
                ++feature.logged_session_;
                ARC_LOGI("自制技能：会话 kind —— 原 w6=%llu ⇒ 换成 %d（写进 session+0x144，"
                         "引擎死亡判定的掩码筛子；不在掩码 0x%x 里就不跑 cur>阈值 那条比较）",
                         static_cast<unsigned long long>(a6), want,
                         cfg::ability::kSession_fail_check_kind_mask);
            }
        }
    }
    return CALL_ORIG(HandlePlaySessionInit, a0, a1, a2, a3, a4, a5, session_kind, a7, s0, s1, s2,
                     s3, s4, s5, s6, s7);
}

void CustomAbility::AdoptBar(uintptr_t bar, uintptr_t host, int32_t applied_kind, int32_t variant,
                             uint32_t original_kind, uintptr_t original_ability) {
    ResetIfGenerationChanged();

    if (ReadPtrAt(bar + cfg::ability::kLifeBar_vptr_off) != lifebar_vptr_) {
        ARC_LOGW("自制技能：装配返回后 self=%p 的 vptr 不是 LifeBarState（读到 %p，期望 %p）"
                 "⇒ 这条不认，一格都不写",
                 reinterpret_cast<void *>(bar),
                 reinterpret_cast<void *>(ReadPtrAt(bar + cfg::ability::kLifeBar_vptr_off)),
                 reinterpret_cast<void *>(lifebar_vptr_));
        return;
    }

    uintptr_t container = 0;
    uintptr_t model = 0;
    const char *reason = nullptr;
    const bool host_ok = ValidateSessionHost(host, container, model, &reason);

    // ⚠ 这里**不能**再要求"容器里已经找得到我们手里这条血"：血条是在工厂返回**之后**才 push
    //   进向量的（`0x13171a4 mov x26,x0` → `0x13171a8 bl 0xf810ec` → `0x13171ac ldp x8,x9,[x19,#0xa8]`
    //   → `0x1317170` 那一段 push_back），`init` 这一刻向量里还没有它。上一版拿这一条当闸
    //   ⇒ 池子永远不喂、kind 6 的血条第一帧就躺平。改成只看容器形状。
    if (host_ok) {
        // 容器身上那一颗能力指针（`0x13170c8 str x3,[x0,#0xc8]`）。r44 的读数是"引擎原本就
        // 没给这一格"（原能力 0x0），而我们是把能力对象**换进** `init` 的参数里 ⇒ 工厂存进去的
        // 本来就该是我们那颗；这里再对一遍是幂等的兜底：万一工厂那条臂压根不存，这一格就是
        // "容器自己知不知道它挂着谁"的唯一出处。
        // 容器 `+0x94`（建血条时的查表键）**一个字节都不写**：建成之后全库没有读者，写它只增加
        // "证据错一处就坏一处"的面，不换来任何已证实的效果。
        if (ReadPtrAt(container + cfg::ability::kBarContainer_ability_ptr_off) != object_addr_) {
            WritePtrAt(container + cfg::ability::kBarContainer_ability_ptr_off, object_addr_);
        }
        // ★ 掉键旗标：引擎用入参 `w5` 的 bit0 写 `bar+0x88`（`0x9705a8 and w10,w5,#1` /
        //   `0x9705c0 strb`），我们这一号那一格是 0 ⇒ LOST 那一臂 `0xba8604 cbz w23, 0xba8648`
        //   直接跳到 `movi d9,#0` ⇒ **掉键一滴血都不掉**（需求方说的「掉血有点延迟、和 grievous
        //   lady 有差距」）。装配返回后把它置 1。
        if (force_miss_flag_) {
            WriteByteAt(bar + cfg::ability::kLifeBar_miss_flag_byte_off, 1);
        }
        // 池子只有**融合形状**要喂：kind 6 那一臂的 cur 就是池子算出来的（`0x196c978 str s1,[x19,#0x10]`），
        // 不喂 = 第一帧归零 = 当场判死。反过来，困难形状（kind 2）走的是引擎按键累加那一臂
        // （`0xba83b0`：`+0x8c` 每键量 + 我们 `+0x88` 的返回值，`0x1453a50 fadd s2,s2,s0`），
        // 我们喂进去的那几格没有读者 ⇒ 只会把 `+0x8c`（那一键的量）盖成我们算的数，
        // 而 FAR 那一笔正是按 `+0x8c` 算的 —— 喂池子会把"归零即判负"的口径一起改掉。
        // ⚠ 那条累加臂自己有一颗总闸：`0xba83c8 ldrb w8,[x0,#0xc]` + `cbz` ⇒ 血条 +0xc 非零
        //   时整个函数直接 ret。这一格的真值由下面的日志抄回来（#142 中午那一轮的第一读数）。
        if (variant == cfg::ability::kGaugeVariant_fused) {
            ApplyStormPools(bar, model);
        }
    }

    if (RegisterBar(bar, host, variant)) {
        bars_[bar_count_ - 1].kind = applied_kind;
    }
    LogObservedBar(bar, host, original_kind, static_cast<uint32_t>(applied_kind),
                   original_ability);
}

bool CustomAbility::RegisterBar(uintptr_t bar, uintptr_t host, int32_t variant) {
    for (uint32_t i = 0; i < bar_count_; ++i) {
        if (bars_[i].bar == bar) return false;  // 同一条血被重新装配：不重复登记
    }
    if (bar_count_ >= cfg::ability::kMaxTrackedBars) {
        ARC_LOGW("自制技能：登记表满了（%d 条）⇒ 这条血不再管（引擎一局建几条是运行时才知道的）",
                 cfg::ability::kMaxTrackedBars);
        return false;
    }
    bars_[bar_count_] = BarEntry{bar, host, 0, variant};
    ++bar_count_;
    return true;
}

bool CustomAbility::IsTrackedBar(const BarEntry &entry) const {
    if (entry.bar == 0 || (entry.bar % kPointerSize) != 0) return false;
    if (!mem::ProcMaps::IsReadable(entry.bar, cfg::ability::kLifeBar_size)) return false;
    // 三格全对上才认：还是 LifeBarState、反向指针还是那个 host、kind 还是我们塞进去的。
    // 血条被引擎 free 之后这块地址会被分配器复用 ⇒ 这一关就是防"往复用内存里写"那一手。
    if (ReadPtrAt(entry.bar + cfg::ability::kLifeBar_vptr_off) != lifebar_vptr_) return false;
    if (ReadPtrAt(entry.bar + cfg::ability::kLifeBar_host_ptr_off) != entry.host) return false;
    return ReadInt32At(entry.bar + cfg::ability::kLifeBar_kind_i32_off) == entry.kind;
}

bool CustomAbility::ValidateSessionHost(uintptr_t host, uintptr_t &out_container,
                                        uintptr_t &out_model, const char **out_reason) {
    out_container = 0;
    out_model = 0;
    if (out_reason) *out_reason = nullptr;
    const auto fail = [&](const char *why) {
        if (out_reason) *out_reason = why;
        return false;
    };

    if (host == 0 || (host % kPointerSize) != 0) return fail("host 是 0 或没对齐");
    // `host` 就是容器本身（`ScoreState`）：装配工厂 `0x79cd18` 在 `0x79cdd0 mov x1,x27` 把它
    // 原样递给 `init`，`init` 在 `0x9705b4 str x1,[x0,#0xa8]` 存成血条的反向指针。血条向量就在
    // 它自己身上 `+0xa0/+0xa8`（`0x13171ac ldp x8,x9,[x19,#0xa8]`），模型在它自己身上 `+0x60`
    // （`0x9706f4 ldr x8,[x8,#0x60]`）。⇒ 窗口只需要盖到向量末尾那一格。
    if (!mem::ProcMaps::IsReadable(host, cfg::ability::kBarContainer_min_read_bytes)) {
        return fail("容器读不到 +0xb0");
    }
    const uintptr_t begin = ReadPtrAt(host + cfg::ability::kBarContainer_begin_ptr_off);
    const uintptr_t end = ReadPtrAt(host + cfg::ability::kBarContainer_end_ptr_off);
    if (end < begin || (end - begin) % kPointerSize != 0) return fail("血条向量 begin/end 不成形");
    if (end - begin > static_cast<uintptr_t>(cfg::ability::kMaxTrackedBars) * kPointerSize) {
        return fail("血条向量比我们能管的还长");
    }
    // ⚠ `IsReadable(addr, 0)` 直接是 false（`CachedRangePermitted` 头一行 `len == 0` 就退），
    //   而 `init` 这一刻向量多半还是空的 ⇒ 只在真有元素时才核那一段。
    if (end > begin && !mem::ProcMaps::IsReadable(begin, end - begin)) {
        return fail("血条向量的数据段读不到");
    }
    const uintptr_t model = ReadPtrAt(host + cfg::ability::kBarContainer_model_ptr_off);
    if (model == 0) return fail("容器+0x60（谱面模型）是 0");
    if (!mem::ProcMaps::IsReadable(model,
                                   cfg::ability::kModel_progress_total_i32_off +
                                       sizeof(int32_t))) {
        return fail("谱面模型读不到 +0xc0");
    }

    out_container = host;
    out_model = model;
    return true;
}

void CustomAbility::ApplyStormPools(uintptr_t bar, uintptr_t model) {
    // 照 `0xbf69d4` 的算法自己算一遍，**不调用它** —— 需求方的原话：
    // 「所以我不要你调用他们两个角色的函数，而是解析他们函数，用他们函数的实现机制」
    // （这一句 r46 依然成立：我们补的是"喂池子"这一件事，而官方风暴装载 `0x7f3e1c` 全库只有
    //   `0x91a9f4`（风暴挑战场景）一个调用点 ⇒ 正常游玩没人喂 kind-6 的池子，必须由我们喂。）
    const int32_t total_notes = ReadInt32At(model + cfg::ability::kModel_total_notes_i32_off);
    const uintptr_t child = ReadPtrAt(model + cfg::ability::kModel_child_ptr_off);
    bool scaled = false;
    if (child != 0 &&
        mem::ProcMaps::IsReadable(child, cfg::ability::kModel_note_scale_flag_off + 1)) {
        scaled = mem::Read<uint8_t>(child + cfg::ability::kModel_note_scale_flag_off) != 0;
    }

    const float budget = cfg::ability::StormBudget(total_notes, scaled);
    const float loss_pool = cfg::ability::StormLossPool(budget, storm_r_);

    WriteFloatAt(bar + cfg::ability::kLifeBar_storm_r_f32_off, storm_r_);
    WriteFloatAt(bar + cfg::ability::kLifeBar_pool_loss_f32_off, loss_pool);
    // `+0x2c >= 100` 时引擎自己就**不写** `+0x30`（`0xbf6aa0 fcmp s2,#100.0` + `0xbf6aac b.pl`）
    // ⇒ 我们照搬这一条，不做"保险起见夹一下"：夹了就不是风暴对立的口径了。
    if (cfg::ability::StormWritesValuePool(loss_pool)) {
        WriteFloatAt(bar + cfg::ability::kLifeBar_pool_value_f32_off,
                     cfg::ability::StormValuePool(loss_pool));
    }
    WriteFloatAt(bar + cfg::ability::kLifeBar_per_note_damage_f32_off,
                 cfg::ability::StormPerNoteDamage(budget, storm_r_, total_notes));
    // 累计量清零 + 风暴那一格标志：官方装载段就是这么带的（`0x7f3e68 stp wzr,wzr,[x19,#0x34]`
    // / `0x7f3e74 strb #1,[x19,#0xd0]`）。
    WriteFloatAt(bar + cfg::ability::kLifeBar_cum_heal_f32_off, 0.0f);
    WriteFloatAt(bar + cfg::ability::kLifeBar_cum_loss_f32_off, 0.0f);
    if (mem::ProcMaps::IsWritable(bar + cfg::ability::kLifeBar_flag_d0_u8_off, 1)) {
        mem::Write<uint8_t>(bar + cfg::ability::kLifeBar_flag_d0_u8_off, 1);
    }
}

// ── 三颗"往引擎里塞什么"的取数口（装配钩子 / 贴图钩子 / 会话钩子 / `+0x58` 槽共用）──

int32_t CustomAbility::InjectedBarKind() const {
    // 困难形状的那一个数不是旋钮，是**取证来的等式**：官方 `gauge_hard` 那条臂造的是基类能力
    // + `+0xc` 一个字节（`0x188d7cc strb w22,[x21,#0xc]`），kind 由基类 getter `0x19de9b8`
    // 从那个字节推出来 = 2。我们走同一颗数，才有同一条死亡判定（`0xbc4` 里含 2）。
    // 旋钮 `bar_kind` 只管融合那一半 —— 把它改成 2 会让 104 的池子没人读、血条躺平。
    if (gauge_variant_.load(std::memory_order_relaxed) == cfg::ability::kGaugeVariant_hard) {
        return cfg::ability::kGaugeKind_hard;
    }
    return bar_kind_;
}

int32_t CustomAbility::InjectedPlayModifier() const {
    if (gauge_variant_.load(std::memory_order_relaxed) == cfg::ability::kGaugeVariant_hard) {
        return cfg::ability::kGaugePlayModifier_hard;  // 2 = img/hp_bar_hard.png
    }
    return fused_art_modifier_;  // 默认 9 = 风暴条 + 宿命光下限叠层；0 = 不改贴图
}

int32_t CustomAbility::InjectedSessionKind() const {
    if (!force_session_kind_) return 0;
    const int32_t want = InjectedBarKind();
    // 不在死亡判定掩码里的数塞进去等于白塞（引擎照样不跑那条比较），所以当场拦下并说清楚。
    if (!cfg::ability::SessionKindRaisesFail(want)) return 0;
    return want;
}

void CustomAbility::UpdateBarsForHost(uintptr_t host) {
    ResetIfGenerationChanged();
    if (bar_count_ == 0 || host == 0) return;

    uintptr_t container = 0;
    uintptr_t model = 0;
    const char *reason = nullptr;
    if (!ValidateSessionHost(host, container, model, &reason)) return;

    // ★ 官方宿命光（kind 9）那条臂 `0x1453b4c..0x1453b74` 的原样复算：
    //   `p = 容器+0x24（PURE+FAR 命中数）/ 模型+0xb8（总音符数）`，`+0x40 = 70p² + 70p`。
    //   r45 之前写的是自己发明的 `FloorAt` 曲线（落点 `+0x24` + `+0x40`），那正是需求方看到的
    //   「下限似乎没有上升」+「掉到 12 就不掉了」—— 曲线本身是错的，格子也写错了一半。
    const int32_t hits = ReadInt32At(container + cfg::ability::kBarContainer_elapsed_i32_off);
    const int32_t total = ReadInt32At(model + cfg::ability::kModel_total_notes_i32_off);
    if (total <= 0) return;
    float progress = hits > 0 ? static_cast<float>(hits) / static_cast<float>(total) : 0.0f;
    if (progress > 1.0f) progress = 1.0f;
    const float floor = cfg::ability::kOfficialFloorScale * floor_scale_ *
                        (progress + progress * progress);

    uint32_t kept = 0;
    for (uint32_t i = 0; i < bar_count_; ++i) {
        const BarEntry entry = bars_[i];
        if (!IsTrackedBar(entry)) continue;  // 认不出来 = 引擎已经处理掉这条血 ⇒ 摘登记
        bars_[kept++] = entry;
        if (entry.host != host) continue;
        // ★ 困难形状在这一格上**一个字节都不写**，而且是硬要求：`+0x40` 是死亡阈值
        //   （`0x198c72c ldr s1,[x10,#0x40]`），官方困难条从工厂拿到的是全零 ⇒ "血掉光才输"。
        //   把下限写进同一格，写进去的就是"到下限就判负"—— 那正好把这一号要的那一句
        //   （「回忆率归零后直接判定为乐曲失败」）改掉了。
        if (entry.variant != cfg::ability::kGaugeVariant_fused) continue;
        WriteFloatAt(entry.bar + cfg::ability::kLifeBar_death_threshold_f32_off, floor);
        if (logged_floor_updates_ < 8) {
            ++logged_floor_updates_;
            ARC_LOGI("自制技能：下限 —— 命中 %d/%d ⇒ p=%.3f ⇒ +0x40=%.2f（官方 70p²+70p ×%.2f）｜"
                     "cur=%.2f 上限=%.2f 池子=%.2f 损失池=%.2f｜引擎已处理音符=%d 进度分母=%d",
                     hits, total, progress, floor, floor_scale_,
                     ReadFloatAt(entry.bar + cfg::ability::kLifeBar_cur_f32_off),
                     ReadFloatAt(entry.bar + cfg::ability::kLifeBar_max_f32_off),
                     ReadFloatAt(entry.bar + cfg::ability::kLifeBar_pool_value_f32_off),
                     ReadFloatAt(entry.bar + cfg::ability::kLifeBar_pool_loss_f32_off),
                     ReadInt32At(entry.bar + cfg::ability::kLifeBar_processed_notes_i32_off),
                     ReadInt32At(model + cfg::ability::kModel_progress_total_i32_off));
        }
    }
    bar_count_ = kept;
}

void CustomAbility::ResetIfGenerationChanged() {
    const uint32_t want = generation_.load(std::memory_order_relaxed);
    if (want == applied_generation_) return;
    applied_generation_ = want;
    bars_ = {};
    bar_count_ = 0;
    logged_rejections_ = 0;
}

void CustomAbility::LogObservedBar(uintptr_t bar, uintptr_t host, uint32_t original_kind,
                                   uint32_t applied_kind, uintptr_t original_ability) {
    if (logged_adoptions_ >= 6) return;
    ++logged_adoptions_;
    uintptr_t base_vptr = 0;
    if (profile_ != nullptr && lib_base_ != 0) {
        base_vptr = lib_base_ + profile_->ability.ability_base_vptr;
    }
    // 这一行就是欠账 #129 要抄的东西：一局建了几条血、原本什么 kind、能力指针原本是谁，
    // 外加 `+0x24`/`+0x40`/`+0x44` 这三颗"写者还没挖到"的字段现值。
    // 末尾那两颗字节是 #142 的关键对账：`+0xc` 是每键处理 `0xba83b0` 的**总闸**
    // （`0xba83c8 ldrb w8,[x0,#0xc]` + `cbz`，非零 ⇒ 整个函数直接 ret，`+0x88` 一次都不会被调），
    // `+0x88` 是 LOST 那一臂读的字节（`0xba84e4`）。困难条的 FAR 扣回血到底跑不跑，
    // 就看"这一行里的 +0xc"和"`+0x88` 被调"那几行日志对不对劲。
    ARC_LOGI("自制技能：血条 %p（host=%p）装配 —— 原 kind=%u ⇒ 塞进去 kind=%d｜"
             "原能力 %p = %s｜装配后 cur=%.2f 上限=%.2f 地板(+0x24)=%.2f 损失池=%.2f 池子=%.2f "
             "死亡阈值(+0x40)=%.2f 涓流预算(+0x44)=%.2f 每键伤害=%.3f 音符数=%d "
             "每键总闸(+0xc)=%d 掉键旗标(+0x88)=%d",
             reinterpret_cast<void *>(bar), reinterpret_cast<void *>(host), original_kind,
             static_cast<int>(applied_kind), reinterpret_cast<void *>(original_ability),
             DescribeAbility(original_ability, base_vptr),
             ReadFloatAt(bar + cfg::ability::kLifeBar_cur_f32_off),
             ReadFloatAt(bar + cfg::ability::kLifeBar_max_f32_off),
             ReadFloatAt(bar + cfg::ability::kLifeBar_pool_floor_f32_off),
             ReadFloatAt(bar + cfg::ability::kLifeBar_pool_loss_f32_off),
             ReadFloatAt(bar + cfg::ability::kLifeBar_pool_value_f32_off),
             ReadFloatAt(bar + cfg::ability::kLifeBar_death_threshold_f32_off),
             ReadFloatAt(bar + cfg::ability::kLifeBar_heal_budget_f32_off),
             ReadFloatAt(bar + cfg::ability::kLifeBar_per_note_damage_f32_off),
             ReadInt32At(bar + cfg::ability::kLifeBar_notes_i32_off),
             ReadByteAt(bar + cfg::ability::kLifeBar_perkey_skip_byte_off),
             ReadByteAt(bar + cfg::ability::kLifeBar_miss_flag_byte_off));
}

// ── 我们自己那颗能力对象的槽位 ─────────────────────────────────────────────
// ⚠️ 这些函数跑在引擎的调用约定里：不分配堆、不加锁、日志限量、不碰没校验过的指针。

void CustomAbility::Nop(void *self) { (void)self; }

float CustomAbility::SeedInitialHp(void *self) {
    (void)self;
    const CustomAbility &feature = Instance();
    if (!feature.blob_ready_) return cfg::ability::kDefaultInitialHp;
    // 引擎那一头：`fcmp s0,#0.0 / b.le ⇒ 走默认 100`，且只在"装配时那条数值参数 == -1"
    // （`0x970600 cmn w21,#0x1`）时才认我们的返回值。旋钮给的正数 ⇒ 直接生效。
    return feature.initial_hp_;
}

int32_t CustomAbility::AnswerKind(void *self) {
    (void)self;
    const CustomAbility &feature = Instance();
    const int32_t want = feature.InjectedBarKind();
    // 这一槽答的是**这一条血该是哪一条**（引擎拿它挑贴图、也拿它选每帧那一臂）。
    // 与装配钩子里的 `w2` 走同一颗 `InjectedBarKind()` ⇒ 两边永远不会各说一个数。
    if (cfg::ability::IsLifeBarKindLegal(want)) return want;
    return cfg::ability::kGaugeKind_fused;  // 兜底：这一条血要的是风暴那条（kind 6）
}

int32_t CustomAbility::AnswerFlag28(void *self) {
    (void)self;
    // 这颗槽的语义没挖到（按 `bar+0xc8` → `ability+0x28` → `blr` 那条链扫全库 0 命中），
    // 所以按"顶替谁就跟谁"处理：官方 `gauge_hard` 造的是**基类**对象（`0x7c6fd8` = `mov w0,#1`），
    // `CharacterAbilityTempestGauge` 覆写成 `0x19a6bd8` = `mov w0,wzr`。
    // ⚠️ 这是一条**未验证的等价性假设**，不是取证结论 —— r45 真机跑的是"两变体都回 0"且无异常。
    const CustomAbility &feature = Instance();
    return feature.gauge_variant_.load(std::memory_order_relaxed) ==
                   cfg::ability::kGaugeVariant_hard
               ? 1
               : 0;
}

float CustomAbility::AdjustAmount(void *self, void *host, float amount, float scale,
                                  int32_t event) {
    (void)self;
    CustomAbility &feature = Instance();
    // 下限也从这一条路推一遍：`+0xc8` 与 `+0x88` 两条路的 host 未必是同一颗，两条都推一遍
    // 是幂等的（写的是同一个值），哪一条真的带着容器，哪一条才推得动。
    feature.UpdateBarsForHost(reinterpret_cast<uintptr_t>(host));
    // 这一槽**每次写 HP 都会被调**（`0xba8454` 伤害那条 / `0x196c9d0` 涓流那条，
    // 返回值在 `0xba8460 fadd` 加进金额）。事件号 0/1/2 = PURE/FAR/LOST 由上游那三个计数器
    // 定案（`0x9d5560..0x9d5570`，见 `kAmountEvent_*`），3 = 每 tick 那点回血（§14.3）。
    // ★ 困难形状（#142）在这一格里做它的第二颗效果：FAR 那一键一滴不吃。
    //   引擎把我们的返回值**原样加到**那一键的量上（`0xba8460 fadd s8,s8,s0`），所以
    //   回 `-amount*比例` 就等于把那一笔按比例抹掉；比例钉在 0..1 ⇒ 抹完不会是负数
    //   （负数在 `0x1453a50 fadd s2,s2,s0` 那一格就是额外掉血，档案里没有这一条）。
    //   形状抄的是引擎自己在 kind 12 上那一条（`0xba840c cmp w8,#0xc` + `0xba8418 movi d8,#0`
    //   把 FAR 那一键的量清成 0）—— 用它的机制，不调它的函数。
    //   只在这一格上做，不碰 LOSE 那一臂（`0xba84e0`，掉血走 `+0x90`/`+0xa8`）⇒
    //   PURE 照旧、掉键照旧，改的只有 FAR 那一档。
    if (event == cfg::ability::kAmountEvent_far &&
        feature.gauge_variant_.load(std::memory_order_relaxed) ==
            cfg::ability::kGaugeVariant_hard &&
        feature.far_heal_cut_ > 0.0f) {
        const float cut = amount * std::clamp(feature.far_heal_cut_, 0.0f, 1.0f);
        if (feature.logged_amount_calls_ < 8) {
            ++feature.logged_amount_calls_;
            ARC_LOGI("自制技能：`+0x88` 被调 —— 事件=%d(FAR) 量=%.4f 倍率=%.4f host=%p ⇒ "
                     "我们回 -%.4f（这一键回血扣掉 %.0f%%）", event, amount, scale,
                     reinterpret_cast<void *>(host), cut, feature.far_heal_cut_ * 100.0f);
        }
        return -cut;
    }
    if (feature.logged_amount_calls_ < 8) {
        ++feature.logged_amount_calls_;
        ARC_LOGI("自制技能：`+0x88` 被调 —— 事件=%d 量=%.4f 倍率=%.4f host=%p ⇒ 我们回 0", event,
                 amount, scale, reinterpret_cast<void *>(host));
    }
    return 0.0f;
}

float CustomAbility::AmountScale(void *self, void *host) {
    (void)self;
    (void)host;
    return 1.0f;  // 和基类一致：不额外放大/缩小（`0xba8480 fmul` 拿的就是这颗）
}

float CustomAbility::ReturnOne(void *self, void *host) {
    (void)self;
    (void)host;
    return 1.0f;
}

double CustomAbility::ReturnZero(void *self, void *host) {
    (void)self;
    (void)host;
    return 0.0;  // `movi d0,#0` 同形状：调用方按 int 读是 0，按 float 读也是 0.0
}

void CustomAbility::BeforeHpUpdate(void *self, void *host) {
    (void)self;
    CustomAbility &feature = Instance();
    if (!feature.WantsTakeover()) return;
    // 每次 HP 更新的**开头**（`0x1453a90..0x1453aa4`，紧跟着两次 `__dynamic_cast`；
    // 基类实现是光 ret ⇒ 这一格本来就空着）。下限在这里抬，紧接着引擎自己比
    // `cur <= bar+0x40`（`0x198c72c`）⇒ 死亡判定不用我们写。
    feature.UpdateBarsForHost(reinterpret_cast<uintptr_t>(host));
}

void CustomAbility::OnPartnerSelected(int partner_id, const char *source) {
    CustomAbility &feature = Instance();
    if (!feature.installed_) return;
    if (partner_id < cfg::partners::kMinimumPartnerId ||
        partner_id > cfg::partners::kMaximumPartnerId) {
        return;  // 不在名册定义域里的观测，角色门自己已经 warn 过
    }

    // 这一号要不要把血条交给我们，两条路各答一半，与角色门那侧同一口径（#136）：
    //   ① **名册标记** `kEmbeddedAbilities` —— 生成器从 manifest 的 `abilities` 落成，
    //      多只角色各自声明，装上就有效果（需求方一格配置都不用碰）。血条这一位有**两种形状**：
    //      `custom_gauge` = 融合（104：风暴条 + 官方宿命光下限），
    //      `custom_gauge_hard` = 困难（101：归零即判负 + FAR 不回血）；
    //   ② 配置里那颗单 id 开关 `partner_id` —— 只在①**一条都没标**时接管
    //      （= 只有 98 那一只时的行为，也是"临时手动指定"的退路）。
    // 为什么不用一颗 `custom_gauge` 加一个"变体"字段：这两种形状对同一格的要求正好相反
    // （困难要求 `+0x40` 保持 0 才能"归零才输"，融合要求把下限写进同一格），
    // 分位之后 manifest 里读到的就是"这一号要哪一条"，不需要再去别处配一个开关。
    // 血条融合这一路要挂在**克劳德小姐**身上，而需求方的机器上 config 已经落盘 ⇒ 把默认值
    // 从 98 改成 104 追不上那份文件；按名册走则装完即生效，也允许以后再多一只带血条的角色。
    // 与角色门各管各的，两条路互不牵制。
    auto &partners = CustomPartners::Instance();
    const bool marked = partners.HasAbility(partner_id, cfg::partners::kAbilityCustomGauge);
    // 困难条那一位（#142）：与融合那一位**互斥**，两位都标 = 生成表写错了，
    // 按融合走并把现场说出来 —— 猜错方向的后果是"该判负的时候不判负"，那种账不能记在引擎头上。
    const bool marked_hard =
        partners.HasAbility(partner_id, cfg::partners::kAbilityCustomGaugeHard);
    const bool by_config = !partners.AbilityDeclared(cfg::partners::kAbilityCustomGauge) &&
                           !partners.AbilityDeclared(cfg::partners::kAbilityCustomGaugeHard) &&
                           partner_id == feature.partner_id_;
    const bool wants_hard = marked_hard && !marked;
    // 困难这一号的总闸（退路）：关掉 ⇒ 整个不接管，血条交回引擎。官方 `gauge_hard` 那条
    // 自己还在跑（r46 起技能串真的挂在名册上），所以"归零即判负"照旧，只是少了 FAR 那一半。
    const bool ours = by_config || marked || (wants_hard && feature.hard_gauge_takeover_);
    const int32_t variant = wants_hard ? cfg::ability::kGaugeVariant_hard
                                       : cfg::ability::kGaugeVariant_fused;
    const char *route = marked ? "名册标记（融合）"
                               : (wants_hard ? (feature.hard_gauge_takeover_
                                                    ? "名册标记（困难）"
                                                    : "名册标了困难，但 hard_gauge_takeover=false")
                                             : (by_config ? "配置里的 partner_id" : "都没认"));
    const bool was_armed = feature.armed_.exchange(ours, std::memory_order_relaxed);
    feature.last_observed_partner_.store(partner_id, std::memory_order_relaxed);
    feature.gauge_variant_.store(variant, std::memory_order_relaxed);
    if (ours != was_armed) {
        // 换角色 = 上一局那几条血的地址全部作废。表本体由**游玩线程**在下一次进钩子时清
        // （`ResetIfGenerationChanged`），这一头只翻代号 —— 两边同时动那张表就是数据竞争。
        feature.generation_.fetch_add(1, std::memory_order_relaxed);
    }
    ARC_LOGI("自制技能：观测到选中 %d（%s）%s（%s；配置 partner_id=%d 只在名册没标任何一号时才看）"
             " ⇒ %s",
             partner_id, source, ours ? "归我们" : "不归我们", route, feature.partner_id_,
             ours ? (wants_hard
                         ? "这一局的血条按**困难**形状接管（kind 2 + 红条 + 掉键旗标置上 + "
                           "FAR 不回血；池子/下限一个字节都不写）"
                         : "这一局的血条按**融合**形状接管（kind 6 风暴池子 + 官方 70p²+70p 下限）")
                  : "血条交回引擎，我们一格都不写");
}

} // namespace arc_helper
