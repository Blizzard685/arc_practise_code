#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "config/PartnerConfig.h"
#include "features/Feature.hpp"
#include "game/GameProfile.hpp"
#include "utils/memory/PatchTransaction.hpp"

namespace arc_helper {

// 新增角色（计划I 阶段2）。只做两件事，且都在**读的时候换字节**
// （由 AssetVirtualizer 的 OpenHook 调用），不写官方落盘资产 ⇒ C1 合规；
// 名册记录与图片素材都编进模块 ⇒ 用户什么都不用做（D11）。
//
//   1. `char/characters.json`：把我们的角色追加到官方名册尾部，并**等长交付** ——
//      多出来的字节从官方文本里字符串外的排版空白腾出来，官方那 99 条解析出来的
//      内容一条都不改（只做尾部插入 + 腾空白，不做整体重排）；
//   2. `char/<id>[变体]_mp.png` / `..._icon.png`：官方包里没有我们角色的图，
//      直接 open 会得到 nullptr ⇒ 借一张**真实存在**的官方资产当载体，
//      内容换成模块内嵌的字节（与曲包瓦片、曲库合并同一手法）。
class CustomPartners : public Feature {
public:
    struct ArtMatch {
        int character_id = 0;
        std::shared_ptr<std::vector<uint8_t>> bytes;

        explicit operator bool() const { return static_cast<bool>(bytes); }
    };

    static CustomPartners &Instance();

    void Install(const cfg::GameProfile &profile);
    bool Enabled() const { return enabled_; }

    // 追加我们的角色。无事可并（开关关掉、或官方已经有这个 id）时返回**与官方
    // 逐字节相同**的文本，调用方按"合并结果 == 官方"把原资产交回（与曲库那条一致）。
    // 返回空串 = 失败，错误原因写进 `error`。
    std::string MergeRoster(std::string_view official_json, std::string &error) const;

    // 引擎来要角色图时的匹配；不是我们内嵌的那些 ⇒ 返回空 ArtMatch。
    ArtMatch MatchArt(std::string_view game_path) const;

    // 一次性只读诊断（round-23 复盘加）：名册交进去之后，引擎自己那份容器里
    // 究竟有没有我们的 id。这条链是本轮静态量出来的，取证见
    // evidence/round23/报告.md §7；每一步都先过 `IsReadable`，取不到就只写一行
    // "取不到"，不猜、不写、不重试。
    void ProbeRosterContainer(uintptr_t module_base, const char *reason) const;

    // 只读诊断（round-25o 加、round-25q 收窄）：选人页那枚锁头的判定式写作
    // `orr w9,w25,w24`，但 `w25` 那一半在指令级是恒 0 的死输入（证明见
    // evidence/round25/报告.md §16.15）⇒ 活着的只有 `w24` = "这个 id 在不在引擎那条
    // int32 向量里"。这一条把**整条向量逐格抄下来**（元素数、容量、重复、定义域外的值），
    // 因为注入成没成、有没有搅乱引擎那一份，只看"98 在不在"是分不出来的。
    // **一个字节都不写**，只打日志。
    void ProbeLockSources(uintptr_t module_base, const char *reason) const;

    // 引擎侧那道闸：把名册里我们那条记录的 id 从"造不出来"改成"造得出来"。
    //
    // **必须在引擎建立搭档数组之前打开**：数组由 `0x19956ac`（数据装载里，一次锁
    // `0x1ba8880`）遍历 id 0..99 逐个构造，跳板表判定造不造；而 `char/characters.json`
    // 是选人页懒读（`0x14a094c` → `0x185207c` → `0x875b5c`）⇒ 等名册送到再开闸，
    // 数组早就建完了，98 永远进不了候选（round-23 真机就是这个现象）。
    // 所以调用点是**本进程第一次资产打开**：那时我们已经有 AAssetManager，
    // 而数据装载还没开始。
    //
    // `official_json` = 引擎那份官方名册的原始字节。合并成功 ⇒ 记缓存 + 开闸，
    // 并返回 true；任何一步不对 ⇒ 一个字节都不写，返回 false。
    bool ArmGateFromOfficial(std::string_view official_json, uintptr_t module_base,
                             const char *reason) const;

    // 预检那份合并结果，只在"引擎此刻读到的官方字节与预检时逐字节相同"时才给。
    // 用于交付路径的兜底：实时合并万一失败，也绝不能交回官方名册 ——
    // 闸门已经开、数组里已经有 98，名册却没有 98 就是 `0x14a0a8c` 那次空指针
    // （tombstone_25）。没有预检过（= 闸门没开）时返回 false，那条兜底自然关掉。
    bool CachedRoster(std::string_view official_json, std::string &out) const;

    // 只给诊断探针用：闸门事务此刻是否生效、跳板表在模块里的 VA、以及 25h 那两条
    // "临时改派发指令"的开关取值（-1 = 不动）。探针跑在引擎线程上，不能复制任何
    // 状态，所以这里只回答"现在是什么"。
    bool GateApplied() const;
    uintptr_t GateTableVa() const { return gate_table_va_; }
    int32_t ProbeForceArmByte() const { return probe_force_arm_byte_; }
    int32_t ProbeForceIndex() const { return probe_force_index_; }
    int32_t ProbePatchMode() const { return probe_patch_mode_; }
    int32_t ProbeWindowId() const { return probe_window_id_; }
    int32_t ProbeForceReturn() const { return probe_force_return_; }
    // round31：`Partner::Init` 真身里「按 id 拼六条立绘路径」那个构建器的 VA（7.0.1f = 0x19eefc8，
    // 就是 `Init` 里 `bl` 的那一条）。真机执行的那份旧实现，对 id≥100 先查范围、直接返回 ⇒
    // 既没写 `+0xc` 也没跑过它；包装层把 id 抬进数组后，由它来把这两件事补做到对象上。
    uint32_t PartnerResetVa() const { return partner_reset_va_; }

    // 只给解锁名单钩子用：名册预检（合并过我们那条记录）此刻是否已经成功。
    // 钩子跑在引擎线程上，不能复制状态、也不能去碰 `arm_mutex_`（同一线程可能正
    // 持有它），所以这里只回答"现在是什么"——一个 relaxed 读。
    //
    // 为什么必须是这一条：**闸门那一格已经开了** ⇒ 引擎的搭档数组里有 id 98 这颗
    // 候选；但如果名册里没有 98 那条记录，选人页去取名册就会踩 `0x14a0a8c` 那次
    // 不判空的取值（tombstone_25，同一个事故的两个面）。所以"名单里有 98"这件事
    // 的前提与"闸格里有 98"完全一样：名册必须先有。预检没过 ⇒ 一个 id 都不注。
    bool RosterPreflightOk() const {
        return roster_preflight_ok_.load(std::memory_order_relaxed);
    }

    // 只给构造探针用：功能路径（引擎答 false ⇒ 我们这层抬成 true）此刻开不开着。
    // 与其余开关同一口径：只在装钩子那一刻读一次 ⇒ 改完要重启本进程才生效。
    bool AllowForceConstruct() const { return allow_force_construct_; }

    // 语言锁总闸（#132）：关掉 ⇒ 生成物里那张 `kEmbeddedLanguageLocks` 整个不看，
    // 标了 `require_language` 的角色也照常注进解锁名单 = 今天的行为。
    // 开着也只动**标了那一条的记录**：没标的（含现在的 id 98）一格都不变。
    // 判断在每次注入时现做，所以改这一颗要重启本进程才见效（与其余开关同口径）。
    bool AllowLanguageLock() const { return allow_language_lock_; }

    // 这一号此刻**是否被那份语言锁扣在解锁名单外**（判据 = 注名单那一处用的同一个函数，
    // 所以不会出现"这里说没锁、那里却扣下了"）。给角色门用：被我们自己扣下的号，引擎会在
    // 点下去之后自己弹回，但弹回之前那次"选中变了"的通知已经跑过一遍 —— 跟着它把血条接管
    // 与自动播放装上，等于给一个玩家实际上没拿到的角色动了引擎状态。
    // `allow_language_lock=false`、没标 `require_language` 的号、以及"语言读不到"那一种
    // （fail-open）都返回 false ⇒ 这一段自动让路，与不装这一层逐字节一致。
    // 调用点在钩子里：它现读引擎那格语言（`+0xe8` 那条 std::string），不复制状态、不取锁。
    bool ExcludedByLanguageLock(int id) const;

    // 只给日志用的一行快照：这一号**此刻**引擎读到的语言与档案要求，两个串都原样抄、不归一。
    // 现读口径与上面那颗一模一样（同一个 `EngineLanguage()`），所以它是证据而不是行为 ——
    // 语言锁那条判据本体仍然只在 `ExcludedByLanguageLock` 里，两处不会各说一套。
    std::string LanguageLockSnapshot(int id) const;

    // 这一号是不是我们内嵌的那几条记录之一 —— 判据与"抬构造返回值 / 注解锁名单"用的是
    // **同一个函数**，官方那 99 个 id 恒 false。描述那一层的门改用它，而不是"id ≥ 100"：
    // 我们自己的 98（大肥鱼）就在 100 以下，按号段挡会把它的句子一起挡掉。
    bool IsOurId(int id) const;

    // 这一号在名册里有没有标 `require_language`。只看名册：不读引擎语言、不看 `allow_language_lock`
    // 总开关，所以它答的是"这一号该不该被锁"，不是"这一刻锁没锁"。
    bool HasLanguageRequirement(int id) const;

    // 按 id 从名册哈希表里取**记录指针**（只读）。0 = 这一号现在拿不到（表没建好 / 没有这一号 /
    // `+0xc` 与键对不上）。给"把选中切到别的角色"用：引擎换选中那条函数要的正是这颗指针。
    uintptr_t RosterRecordForId(int id) const;

    // 语言切过之后，把引擎的解锁名单同步成「按此刻语言该有的样子」。判据、退路与日志在 .cpp
    // 的 `SyncUnlockListForLanguage`。格子点击那一层在派发之前调一次，保证引擎自己那把锁
    // 看到的是新名单 —— 否则「点得动但选中不落定」这一截会一直在。
    void SyncUnlockListWithLanguage();

    // ── 能力标记（#136）：这一号自己声明"选中我时要跑哪几项我们实现的能力"──────────
    // 表由生成器从 manifest 的 `abilities` 落成（`data/CustomPartnerRoster.inc` 里的
    // `kEmbeddedAbilities`），取值 = `cfg::partners::kAbilityAutoplay` / `kAbilityCustomGauge`
    // / `kAbilityCustomGaugeHard`（后两位是血条的两种形状：融合 = 流血+下限，
    // 困难 = 归零即判负+FAR 不回血；同一只两个都标由 CustomAbility 说出冲突并按融合走）。
    // 为什么要有它：自动播放与自制血条原来各只认配置里的一颗 id（`target_id` / `partner_id`
    // = 98）⇒ 一次只能服务一只角色，而需求方的档案里 auto play 与血条融合是两只。
    // 只查我们内嵌的那几号：官方那 99 个 id 不在表里，也不在 `CustomIds()` 里 ⇒ 恒为 false，
    // 它们的行为与今天逐字节一致。被 `disabled_ids` 摘掉的那一号同样为 false
    // （角色整个不出现，能力也就没有可谈的落点）。
    // 调用点在钩子里（引擎线程），所以照其余判据的规矩：不复制状态、不取锁，只查两张
    // 编译期就定下来的小表。
    bool HasAbility(int id, uint32_t flag) const;
    // 这张表里**有没有任何一号**声明了这一项能力。用来决定配置里那两颗单 id 的退路
    // （`partners.gate.target_id` / `ability.partner_id`）还作不作数：
    // 表里标过 ⇒ 完全按表走（需求方什么都不用配）；一条没标 ⇒ 回到那两颗旧开关，
    // 也就是这一版之前的行为。
    bool AbilityDeclared(uint32_t flag) const;

    // 选人页「技能描述」那一格的**我们那份句子**（#137）。空 = 这一号不在表里 ⇒ 调用方
    // 不要覆盖，引擎写什么看什么。
    // 为什么要有它：名册那格 `skill_id` 只能填引擎 `.text` 里那 99 把现成键（分派链
    // `0x908268` 与文案链 `0x13E0C04` 都是写死的整串比较，自造串两边都不认 ⇒ 能力对象
    // 为 null ⇒ 屏幕上是一个短横）。而我们自己的机制（自动播放、融合血条、困难 + FAR
    // 不回血）在那 99 把里**没有对应键** ⇒ 只能自己把句子交给界面：`PartnerGate` 的描述
    // 界面钩子在原函数跑完之后，用引擎自己的 `ui::Text::setString` 覆盖那一格。
    // 表由生成器从 manifest 的 `skill.text` / `skill.text_en` 落成（`kEmbeddedSkillTexts`），
    // 句子只说**已经真落地**的效果 —— 机制还没实现的号（103 换场景、106 每局固定残片）
    // 一律不进表，那两格继续显示引擎自己的样子，不写假文案。
    std::string SkillTextFor(int id) const;

    // 逐只暂停那串原文（`disabled_ids`），只给本模块 `.cpp` 里那份一次性解析用：
    // 判据都在文件作用域的 `DisabledIds()` 里做（`CustomIds()` 与能力表都从那里筛），
    // 所以这里只交字符串，不交解析结果 —— 结果由那边缓存。
    std::string_view DisabledIdsConfig() const { return disabled_ids_; }

    // 这一号在**交给引擎的那份名册**里带的 `skill_id`（空串 = 这一号没有引擎技能）。
    // 与 `MergeRoster` 走的是同一份判据：配置里 `skill_id` 显式填了 ⇒ 所有号都顶成那一把；
    // 留空 ⇒ 各号用生成物里自己带的那把。给「补挂引擎技能对象」用。
    std::string SkillKeyFor(int id) const;

    // 给名册里带着引擎技能键的那几号补挂技能对象（round42）。判据、退路与日志在 .cpp 的
    // `AttachEngineAbilities`。返回 false = 这一版没取证/被开关关掉 ⇒ 一个字节都没动。
    bool EnsureEngineAbilities(const char *reason) const;

    // 语言**真的切了**那一刻的回调（切完、名单同步完之后打一次）。`PartnerGate` 用它做语言锁
    // 收尾 —— 切语言不经过任何点格子的钩子，不在这里接就只能等玩家下一次点击才收尾。
    using LanguageChangeObserver = void (*)(const char *reason);
    static void SetLanguageChangeObserver(LanguageChangeObserver observer);

private:
    CustomPartners();

    // 内嵌字节只在第一次被要到时拷成 vector（g_assets 的载体要 shared_ptr<vector>）。
    std::shared_ptr<std::vector<uint8_t>> ArtBytes(std::size_t index) const;

    // 那一格跳板字节的写入/复原（`open=false` ⇒ 已写就退回官方原字节）。
    // 只由 `ArmGateFromOfficial` 调用：开闸的唯一前提就是"名册合并过、字节在手"。
    void SetGate(uintptr_t module_base, bool open, const char *reason) const;

    mutable std::mutex art_mutex_;
    mutable std::vector<std::shared_ptr<std::vector<uint8_t>>> art_cache_;

    // 闸门字节的事务：活着 = 补丁在；析构或 Rollback = 退回官方原样。
    mutable std::mutex gate_mutex_;
    mutable mem::PatchTransaction gate_patch_;
    uintptr_t gate_table_va_ = 0;
    uint32_t partner_reset_va_ = 0;
    bool gate_enabled_version_ = false;
    // 预检时看到的官方名册 + 那份合并结果（同一把锁）。留着是为了交付时能逐字节
    // 对得上：对得上就敢用它兜底，对不上说明文件不是我们验过的那份。
    mutable std::mutex arm_mutex_;
    mutable std::string armed_official_;
    mutable std::string armed_merged_;
    // 与上面两份同生共死，但单独用 atomic 暴露：解锁名单钩子跑在引擎线程上，
    // 不允许为了读一个 bool 去拿 `arm_mutex_`。只在合并成功那一刻置 true，
    // 永不再置回（一轮预检成功后，名册就一直在交付路径上）。
    // `mutable`：写它的那两个方法（`ArmGateFromOfficial` / `RosterPreflightOk`）都挂在
    // 这条只读交付链上，本征 const —— 与上面那两份 string、`gate_patch_` 同一处境。
    mutable std::atomic<bool> roster_preflight_ok_{false};

    AH_CFG(enabled, true);
    // 退路：这一条关掉（或版本未取证 / 预检没过）⇒ 引擎里一个字节都不写，
    // 行为与官方发货包逐字节一致，代价只是选人页看不到我们的角色。
    AH_CFG(allow_id_gate, true);
    // 构造抬升（round26）：引擎对**我们那几个 id** 答"造不出来"时，在我们这层包装把返回值
    // 抬成"造得出来"。默认 **开** —— 这一条就是「不依赖配置」的落点：以前 98 上选人页要
    // 手工把 `probe_force_return` 开成 1，重装/换机就失效；现在装完即生效，`probe_force_return`
    // 退回它本来的身份（诊断 A 测，默认关）。
    // 三条同时成立才抬，一条不满足就原样交回引擎的答复（逐条取证见 .cpp 里 `feature_lift`
    // 上面那段）：① id 是我们内嵌的那几条之一；② 名册预检已经过（防 `0x14a0a8c` 那次
    // 不判空的取值）；③ 引擎自己给的是 false ⇒ 只抬不压。官方那 99 个 id 一个字都不碰。
    // 关掉这一条 ⇒ 回到"引擎答 false 就 false"，也就是这一版之前那个"角色根本不出现"的状态；
    // 与其余开关同一口径：只在装钩子那一刻读一次 ⇒ 改完要重启本进程才生效。
    AH_CFG(allow_force_construct, true);
    // 显示名那条钩子的退路开关（取证见 evidence/round25/报告.md §14.9）：关掉 ⇒
    // 名字钩子一个都不装，我们那个角色的名字回到官方那份空白，其余一切照旧。
    // 只在装钩子那一刻读一次 ⇒ 改完要重启本进程才生效（与其余开关同一口径）。
    AH_CFG(allow_display_name, true);
    // 解锁名单那条钩子的退路开关（取证见 evidence/round25/报告.md §16.15）：关掉 ⇒
    // 引擎给"当前可玩搭档 id 名单"赋值的那条函数一个字节都不碰，选人页上我们的角色
    // 回到官方那种"带锁、点不动"的样子，其余一切（名册、立绘、闸门）照旧。
    // 与其余开关同一口径：只在装钩子那一刻读一次 ⇒ 改完要重启本进程才生效。
    AH_CFG(allow_unlock_list, true);
    // 语言锁（#132）：名册里标了 `require_language` 的那几条，只在引擎此刻的语言对得上时
    // 才注进解锁名单；对不上就**不注，还要把引擎名单里已有的那一颗摘掉** ⇒ 引擎自己给它
    // 上锁、点不动（这条不注的行为有档：`allow_unlock_list=false` 那一版就是"带锁、点不动"）。
    // 所以锁的画法是引擎的，我们一格代码段都不改，也不用新钩子。
    // 默认开，但只对 opt-in 的记录生效 ⇒ 现在这台机（只有 98，没标）行为逐字节不变。
    // 关掉 = 这张表整个不看，回到"我们的角色一律上解锁名单"。
    AH_CFG(allow_language_lock, true);
    // 给自定义角色补挂「引擎自己的技能对象」（round42）。关掉 = 与 r41 及之前逐字节一致
    // （引擎解析到我们的记录就自己挂，解析不到就没有技能）。
    AH_CFG(allow_engine_abilities, true);
    // 名册记录的 `skill_id`：**默认空串 = 用生成物里这一号自己带的那份**（多条角色各带各的，
    // 豆包挂 `frags_kou`、哈基米挂 `skill_saya_konzetsu`……谁也不顶谁）。官方 11 条记录的
    // 这个值就是空串（"这个搭档没有技能"），所以留空不是我们发明的组合。
    //
    // 显式填进来 ⇒ 它**顶掉我们所有角色**的那一格 —— 这是给真机那一轮留的手动挡：客户端
    // **自己实现**的"残片翻倍"技能 `skill_frag_doubled_after_earning_X`（派发臂 0x90ab58 ⇒
    // 工厂 0xe18710 ⇒ 注册 0xf7f194，官方使用者是 id 96 shirahime_flow），把它的名字填进来
    // 就能挂到我们的角色身上；但工厂**不接任何数值参数** ⇒ 阈值 X 由技能运行时自己取，
    // "挂上"不等于"一定翻倍"，所以默认不挂，等真机看过结算再定（见
    // evidence/round23/新增角色落地手册.md §4.1）。
    AH_CFG(skill_id, "", [](std::string_view value) { return value.size() <= 64; });

    // 逐只暂停（#137 的退路）：逗号分隔的 id 列表，列在里面的那一号**整个不出现** ——
    // 名册不追加它的记录、闸门不为它写字节、构造不抬升、名字不注入、解锁名单不注、
    // 能力表也不认它（判据都从 `CustomIds()` 走，那里把这一串筛掉）。
    // 为什么需要：新增角色用的是 100..199 那一段，这段**真机只在 25v 见过一次
    // 「装载逐格：id=100 … 实际返回=false」**，其余一律未验。万一某一只在需求方机器上
    // 出问题（闪退、把选人页搅乱），改这一串 + 重启进程就能单独停掉它，不用重打包，
    // 也不用把其余几只一起关掉（`enabled=false` 是整个功能，粒度过粗）。
    // 认的写法：`104` / `102,104`；空串（默认）= 一只都不停 ⇒ 与上一版逐字节一致。
    // recognize 不了的片段（不是数字、越出 0..199）⇒ 整串作废并 warn，按"没停任何一只"走：
    // 这一格是退路，把写错理解成"停错了对象"比"没停"更糟。
    AH_CFG(disabled_ids, "", [](std::string_view value) { return value.size() <= 128; });

    // 闸门那一格**写成哪个字节**（诊断开关，默认 0 = 现行的"官方 59 人在用的那条臂"）。
    // 为什么需要它：round25e 实测「已经写成 0x00、同线程同地址问前问后都读到 0x00，
    // 引擎照旧拒绝」，而派发区与整张 101 字节表都已逐字节对回文件 ⇒ 只有换一条臂
    // 再走一次才能定"这一格到底是不是那道闸"。可选值全部是这张表里真实出现过的
    // 官方臂（白名单见 cfg::partners::kPartnerGateByteChoices），白名单之外的值
    // 读不进来 ⇒ 仍按默认的 0x00 走。
    // 这个开关只影响"我们那几个 id 的那一格"，其它 100 格一个字节都不动；
    // 关掉角色（`allow_id_gate=false`）或版本未取证时仍然什么都不写。
    AH_CFG(gate_byte, uint32_t{0}, [](const uint32_t &value) {
        for (const uint8_t choice : cfg::partners::kPartnerGateByteChoices) {
            if (value == choice) return true;
        }
        return false;
    });

    // ===== 下面两条只服务 round-25h 的一次性判据实验；默认 -1 = 那条指令一个字节都不动 =====
    //
    // 为什么非要动指令：闸门那一格已经用两个不同的值（0x00、0x04）各写过一次，两次都
    // 在同一线程同一地址把那一格读回"就是我们写的值"，而引擎对 id 98 的答复始终是同
    // 一条拒绝路径 ⇒ "那一格是那道闸"这个前提被证伪。派发区 96 字节、整张表 117 字节、
    // 臂区 196 字节、被调函数头 64 字节都已经逐字节对回取证文件，进程里也只有一份引擎
    // 映像 ⇒ 剩下三种可能只有**临时改那条派发指令自己**才分得开，光读内存永远分不开：
    //   ① `ldrb` 执行到那一刻看到的仍不是我们写的那份（数据可见性）；
    //   ② `w9` 不是 98 ⇒ `add/ldr` 读的是别的格（寄存器路径）；
    //   ③ `+0x30..+0x60` 这一整段压根没跑（我们对钩子搬走什么、从哪儿接着跑的理解错了）。
    //
    // 两条各盖一个洞，且都**只对我们自己的那个 id 生效**：
    //   `probe_force_arm_byte`：把 `+0x50 ldrb w12,[x10,x9]` 整条换成 `mov w12,#N`，
    //     即"不管表里写着什么，这一趟就用 N 当臂号"。N=0 ⇒ 若 98 变成"造得出"，答案
    //     就是 ①；若仍然 false，再用 N=4 跑一次 —— 两次如果 `+0xa8` 一个是 2 一个是 1
    //     （那两条臂的差别），说明我们塞的立即数**确实被这条指令吃了进去**，那 ②③
    //     就还开着；两次读数一模一样 ⇒ 这段代码根本没执行到我们改的那里（③）。
    //   `probe_force_index`：把 `+0x30 add w9,w20,#1` 整条换成 `mov w9,#N`，即绕开
    //     w20 那条寄存器路径、由我们直给下标。N=98+1=99 ⇒ 若 98 变成"造得出"，
    //     答案是 ②（引擎那趟传进来的 w20 不是 98）。
    // 两条都是"进 `Partner::Init` 前打上、出 `Partner::Init` 后立刻复原"，中间把那条
    // 指令的字节读回核一遍，复原后再读回一遍；打之前先确认现场那个字就是取证那个字，
    // 不是就一个字节都不动。改的是**所有线程共用的一条指令**，所以同一时刻只开一个
    // 窗口（抢不到就这一次不动，宁可少一次读数），并且写完必须做一次 icache 维护，
    // 否则执行核可能还在跑它缓存里那条旧指令 —— 那会把 ③ 判成假象。
    // 默认关掉 ⇒ 发货行为与上一版逐字节一致。
    AH_CFG(probe_force_arm_byte, int32_t{-1}, [](const int32_t &value) {
        if (value == -1) return true;
        for (const uint8_t choice : cfg::partners::kPartnerGateByteChoices) {
            if (value == static_cast<int32_t>(choice)) return true;
        }
        return false;
    });
    AH_CFG(probe_force_index, int32_t{-1}, [](const int32_t &value) {
        return value == -1 || (value >= 0 &&
                               value < static_cast<int32_t>(
                                            cfg::partners::kPartnerGateTableEntries));
    });

    // 25h 实测把 ① 与 ② 一起排除了：`probe_force_arm_byte=0` 那一趟（写前核现场、
    // 写后读回 `5280000c`、复原后再读回 `3869694c`）与 `probe_force_index=99` 那一趟
    // （同样两处都对得上）返回的都是同一个 false，字段一个没写。而 `+0x28` 那条
    // `str w1,[x0,#0xc]` 的效果我们看得见（`+0xc 0→98`），跳表前那条 `bl` 的被调函数
    // 头 64 字节也实测与文件逐字节相同、并且它一进函数就把 x20/x19 全存栈（不会脏
    // 我们的 w20）。也就是说：**按静态那 21 条指令，这一趟没有第二条出路**，可它还是
    // 拒了。只剩两种可能，都得靠"改一条能直接在指纹里看见的指令"才分得开：
    //   ④ 我们写在 `模块+0xe1a0xx` 的那些字节，执行流根本没吃到（另有第二份这段代码，
    //      或者取到的是旧的一份）；
    //   ⑤ 执行流压根没走到 `+0x30`（那就是 `+0x2c` 那条 `bl` 没按 `+0x30` 返回）。
    // 取值（每个值只改一条指令，只对我们那个 id、只在进出函数那一趟）：
    //   -1 关（默认）⇒ 与上一版逐字节一致；
    //    3 `+0x34 mov w0,wzr` → `mov w0,#1`：只要执行流经过 `+0x34`，返回值必是 true，
    //      与表、与臂号、与 w9 全无关 ⇒ 这是"④ 到底成不成立"最直白的一格；
    //      **25i 实测：写后实读就是 `52800020`，98 仍然 false。** 而同一次开机里，表
    //      里同为 0x00 的 99 返回 true ⇒ 同一段代码、同一个臂号、只差 id。这一条把
    //      "改了没反应"从猜测变成了实测，也只剩下④/⑥两种解释。
    //    4 `+0x28 str w1,[x0,#0xc]` → `str w1,[x0,#0x1c]`：同一条写、只把落点挪到
    //      `+0x1c`。指纹里若出现 `+0x1c=98` 而 `+0xc` 留 0 ⇒ 我们改的字节**确实**是
    //      被执行的那条；若还是 `+0xc=98` ⇒ 改的字节没被执行（④ 成立）；
    //      **25i 实测：`+0xc` 照旧变 98、`+0x1c` 事后是 0x30312F72（"r/10"，跳表前
    //      那次调用写的路径碎片）⇒ 这一格判不了**：碎片说明 `+0x1c` 在我们之后还被
    //      别人写过，"我们那条有没有被执行"被盖掉了。也正因此，25j 的见证改放到
    //      **那次调用之后**的 `+0x58`（见 8）。
    //    5 `+0x2c bl` → `nop`：跳过跳表前那次调用。若这样 98 就造得出来 ⇒ ⑤ 成立；
    //      顺带回答"`+0x1c` 那个碎片是不是那次调用写的"。
    //    6 `+0x40 b.hi` → `nop`：把唯一的逃路堵死。若这样 98 造得出来 ⇒ 逃路就是它，
    //      而 25h 那两趟没起作用只能解释成 ④。（25j 修正：这条的现场编码是
    //      `0x54000228`，25i 里写成 `0x54000288` ⇒ 现场核对把它挡下，一个字节没动。）
    //    7 `+0x40 b.hi` → **无条件** `b #0xe1a140`：这一条被执行 ⇒ 那个 id 必返 false。
    //      配 `probe_window_id` 开在一个平时返回 true 的正常 id 上 ⇒ true→false 一翻
    //      就证明"我们写的字节确实被执行"，翻不了就是 ④/⑥，整条"改引擎字节"的路作废。
    //      **25j 实测（窗口开在 99 上）：写前现场核对过（实读 54000228）、写后实读
    //      14000011、出函数读回 54000228，全程 id=99 仍返回 true ⇒ 这一格翻不动。**
    //      连同 8 的见证（`+0x1c` 事后仍是碎片、不是 id）一起，"改引擎指令"这条路
    //      到此为止；25k 换成两问：调用者在哪份映像里（x30）、以及不改引擎字节、
    //      只改我们自己包装层的返回值会发生什么（`probe_force_return`）。
    //    8 两条同开：`+0x34`→`mov w0,#1`（想要 true）＋ `+0x58 mov w8,wzr`→
    //      `str w20,[x19,#0x1c]`（见证）。`+0x58` 是 `br x11` 前必经的一条，而臂体里
    //      没有任何一条写 `+0x1c` ⇒ 事后 `+0x1c == id` = "这一趟走到了派发"，仍是碎片
    //      = "没走到"。这一格直接把 98 的出路钉在 `+0x2c` 那一条 `bl` 上或者钉在外面。
    // 4/8 会动到 `+0x1c`（那是那次调用自己写的内容，不是引擎的既有数据），只在诊断包
    // 出现，且默认关。
    AH_CFG(probe_patch_mode, int32_t{-1}, [](const int32_t &value) {
        return value == -1 || (value >= 3 && value <= 8);
    });

    // 窗口开在哪个 id 上：-1 = 只开在我们要新增的那个 id（默认，与 25i 一致）；
    // 0..199 = 改开在这个 id 上（上界取**引擎会问到的那些 id**，不是跳板表那 101 格）。
    // 25j 要问的是"我们改的字节引擎吃不吃"，这个问题不该
    // 只在 98 身上问 —— 拿一个**平时返回 true 的正常 id** 当对照，翻得动就是机制没问题、
    // 98 是特例；翻不动就是机制本身有问题，后面全部推断一起作废。读数还是同一条规矩：
    // 写前核现场、写后读回、出函数立刻复原再读回。
    AH_CFG(probe_window_id, int32_t{-1}, [](const int32_t &value) {
        return value == -1 || (value >= cfg::partners::kPartnerAskIdMin &&
                               value <= cfg::partners::kPartnerAskIdMax);
    });

    // 25k：不改引擎的任何字节，只改**我们自己那层包装**给引擎的返回值 —— 25j 已经把
    // "改引擎指令"这条路走死了（模式 7 把唯一的逃路换成无条件跳、写后实读就是那一条，
    // 对照 id 99 照样返回 true；见证那一条也没留下痕迹）。所以这一轮换问题：
    // "引擎问我们要的那个返回值，是不是 98 上不了选人页的唯一原因"。
    //   -1 = 走上面的功能路径（`allow_force_construct`，round26 的默认发货行为）；
    //    0 = 无条件强行返回 false；1 = 无条件强行返回 true。
    // 显式开成 0/1 时**这一条压过功能路径**（A 测要的正是"开成什么就返什么"，连 true→false
    // 也压），且只作用在 `probe_window_id`（或我们要新增的那个 id）身上，别的 id 一个都不碰。
    // 风险要写清楚：强行 true 时对象里 `+0xa8`/`+0x118` 仍是被拒时的 0（25j 实测），
    // 引擎拿到的是一颗"造出来但没初始化完"的搭档 —— 会不会闪退正是这一轮要的答案。
    // 25k-A 的真机答复：不闪退，98 进了记录数组、立绘/头像/三围全部上屏（§14.2 那次读数
    // 与 §14.5 那张两种开关的对照表），只是带锁、名字空 —— 那两半后来各归 §14.9 与 §16.15。
    AH_CFG(probe_force_return, int32_t{-1}, [](const int32_t &value) {
        return value == -1 || value == 0 || value == 1;
    });
};

// 引擎此刻的语言码：`en / ja / ko / zh-Hans / zh-Hant`；读不到返回空串（退路由调用方定）。
//
// 为什么把这一格交出去：它是全模块**唯一**知道"语言码在哪一格"的地方
// （`*(*(模块+0x1b595c0) + 0xe8)` 那条 std::string，逐指令取证见 .cpp 里 `EngineLanguage`
// 上面那段）。设定页的行文案同样要它 —— 引擎给行 Label 挑的字体**按语言分四份**，
// 英文/繁中/韩文那三份画不出我们行文案里的中文字形（实测缺口 33/17/68 个字，
// 取证见 SettingsPage.cpp 里 `RowsInChinese` 的注释）⇒ 不门控就是满屏豆腐块。
// 与其在第二个文件里再抄一遍那两个常数（两份会各自过期），不如留这一个出口。
std::string ReadEngineLanguage();

} // namespace arc_helper
