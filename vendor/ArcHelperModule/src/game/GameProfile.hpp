#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include <magic_enum/magic_enum.hpp>

namespace arc_helper::cfg {

enum class GameVersionId : uint8_t {
    kUnknown = 0,
    k61211c,
    k6132f,
    k6140c,
    k6162c,
    k6168c,
    k7000c,
    k7001c,
    // Repackaged "Infinity"-style hosts report 7.0.1f from the manifest while
    // shipping the exact 7.0.0c native binary. The offsets are byte-identical to
    // k7000c; only the appVersion string differs, so it needs its own entry.
    k7001f,
    k70255c,
    k70260c,
};

// Layout selection at runtime. Every build through 6.16.8c shares one set of
// note-family offsets; 7.0.x shifts the derived tail, so consumers must ask
// which row applies. Features install this right before arming hooks; until
// then reads fall back to the shared legacy row.
inline constinit std::atomic<GameVersionId> runtime_layout_version{GameVersionId::kUnknown};

inline void SetRuntimeLayoutVersion(GameVersionId version) {
    runtime_layout_version.store(version, std::memory_order_relaxed);
}

inline GameVersionId GetRuntimeLayoutVersion() {
    const GameVersionId version = runtime_layout_version.load(std::memory_order_relaxed);
    return version == GameVersionId::kUnknown ? GameVersionId::k61211c : version;
}

struct VersionProbeOffsets {
    uintptr_t app_version_string = 0;
};

struct AutoplayOffsets {
    uintptr_t gameplay_process_logic_notes = 0;
    uintptr_t gameplay_try_tap_judgement_for_touch = 0;
    uintptr_t score_state_apply_judgement = 0;
    uintptr_t score_state_apply_miss = 0;
    uintptr_t show_judgement_effect_at_note = 0;
    uintptr_t note_effect_on_miss = 0;
    uintptr_t note_effect_on_judgement = 0;
    uintptr_t logic_color_accepts_touch = 0;
    uintptr_t patch_process_logic_notes_add64_a = 0;
    uintptr_t patch_process_logic_notes_add64_b = 0;
    uintptr_t patch_process_logic_notes_addc8 = 0;
    uintptr_t typeinfo_logic_hold_note = 0;
    uintptr_t typeinfo_logic_arc_note = 0;
};

struct NetworkOffsets {
    uintptr_t httpclient_process_request = 0;
    uintptr_t curl_easy_setopt = 0;
};

struct PartnerOffsets {
    // `Partner::Init` 的跳板表（101 字节，下标 = partner id + 1）在这份二进制里的
    // VA。字节值 = 臂号，`0xe1a120 + 4*臂号` 是被跳进来的那条臂。
    // 只在**这一版取过证**的 profile 上填；0 = 未取证 ⇒ 模块一个字节都不写，
    // 行为与官方完全一致。取证与臂语义见 evidence/round25/闸门补丁.md。
    uintptr_t partner_gate_table = 0;
    // `Partner::Init` 本体的入口（跳板表的使用者）。本轮只用来**测"引擎什么时候问
    // 工厂要某个 id"**：装载循环跑在我们写闸门之前还是之后，靠这一格定案。
    // 0 = 该版本未取证 ⇒ 探针钩子不装。
    uintptr_t partner_init = 0;
    // 臂区的入口 = `adr x11` 算出来的那张跳板的基址（`0xe1a120 + 4*臂号` 的那条臂
    // 从这里起）。round25g 要定案的只剩一件事：内存里这一段是不是我们反汇编的那段
    // ——派发区已经逐字节对过（只有头 16 字节是钩子 stub），整张表也对过，唯独臂体
    // 从没抄回来比过。0 = 未取证 ⇒ 不抄。
    uintptr_t partner_init_arms = 0;
    // 抄多少字节：要盖住 `br x11` 本身（派发最后一条）+ 全部臂体 + 函数尾部，
    // 到 `0xe1a1e0` 那条 canary 失败分支为止。
    size_t partner_init_arms_size = 0;
    // `Partner::Init` 体内、跳表之前那唯一一条 `bl` 的**指令所在 VA**，以及静态读出
    // 的被调函数 VA。探针把指令里编码的目标算出来，和这个期望值对一次，再抄被调
    // 函数头几十字节 —— 用来定"内存里跑的是不是同一个被调函数、开头是不是那几行"。
    // 0 = 未取证 ⇒ 不抄。
    uintptr_t partner_init_bl = 0;
    uintptr_t partner_reset = 0;
    // 引擎里"按 partner id 取角色显示名"那个函数的入口 VA：C++ 侧就是
    // `std::string f(int id)`（AArch64 上 24 字节的 std::string 走 x8 间接返回，
    // w0 = id）。表里 id 98 那一格是空串，且和"id 越界"共用同一条臂 ⇒ 名字喂不进去，
    // 只能在这一层换返回值。机制见 evidence/round25/报告.md §14.9。
    // 0 = 该版本未取证 ⇒ 名字钩子不装，显示回到官方的空白。
    uintptr_t partner_name_by_id = 0;
    // 引擎"已解锁搭档名单"那条 int32 向量的**唯一写入 API** 的入口 VA，C++ 侧签名是
    // `void f(std::vector<int32_t>* dst, const std::vector<int32_t>* src)`：
    // `0xb08360` 开头就把 x1→x20、x0→x19，`0xb08394 ldp x1,x2,[x20]` + `0xb0839c bl 0x151e638`
    // 就是 `dst->assign(src->begin, src->end)`，之后 `0xb084c0..0xb084c8` 从 **x20（=src）**
    // 复制一份临时副本交给 `0x18ee348`。这一跳**读到的只有"src 被引擎自己带走"**；它是不是
    // 写成 cocos2d-x `UserDefault` 的 `ac_v`/`ac_k` 尚未复算（那两条串的引用数为 0，见
    // evidence/round25/报告.md §16.15）⇒ 注进去的 id 活不活得过重开，由真机日志判。
    // 选人页那把锁的唯一活输入就是这条向量（`0x821450 orr w9,w25,w24` 里只有
    // `w24` 会非 0，取证见 evidence/round25/报告.md §16.15）。
    // 全库 8 个调用点里能定源的那 6 个，x0 都来自同一条 getter `0x12afa64` ⇒ 这格一旦
    // 挂上钩，我们看到的 dst 就只有那一个对象（钩子自己也按 dst 再核一次，不匹配就原样交回）。
    // 0 = 该版本未取证 ⇒ 一个字节都不动，锁照旧。
    uintptr_t partner_unlock_list_setter = 0;
    // 引擎「把选中搭档换成 x1 指的那个对象」那条记录点的**通知出口**：入口 `0x815D88`，
    // C++ 侧签名 `void f(void* observers, int32_t partner_id)` —— x0 = `*([mgr]+0x448)`
    // （观察者向量宿主，体内只按 `+0x8d8/+0x8e0` 当 begin/end 遍历），w1 = 搭档 id。
    // id 是**由调用方算好递进来的整数**（记录点自己 `ldr w1,[x1,#0xc]` 取 Character 的 id），
    // 所以挂在这一层不需要我们解任何指针。取证：`0x815D98 ldr x21,[x0,#0x8d8]` /
    // `0x815D9C ldr x22,[x0,#0x8e0]` / `0x815DB0 cmp w8,w19` + `0x815DB4 cset w1,eq`。
    //
    // 为什么这格值得当"选中"的活输入：`favorite_character` 那条 HTTP 只在**登录/同步**时
    // 发，离线选完一个角色，那条请求压根不会跑 ⇒ 只看网络通道的角色门在离线永远不开。
    // 而这条通知不依赖网络：`0x77889C` 记录点先把 `[mgr+0x310] = x1` 写定（引擎自己的
    // "当前选中"就这一格），再 `0x7788B0 b 0x815D88` **尾跳**过来通知。
    // 0 = 该版本未取证 ⇒ 钩子不装，行为与上一版逐字节一致。
    uintptr_t partner_select_notify = 0;
    // 全库唯一那条 `bl 0x77889C` 的**返回地址**（指令在 `0x1604644`，编码 `97c5d096`，
    // 按 imm26 复算目的 = `0x1604644 − 0xE8BDA8 = 0x77889C`）。记录点是尾跳，不改 x30，
    // 所以从那条路进来的这一次，函数入口的 LR **恒等于** `0x1604648`。
    // 这一格的作用是把"选中变了"和"重新通知当前选中"分开：`0x815D88` 全库共 4 个引用点，
    // 除 `0x7788B0` 之外还有 `0xD112EC`、`0x124C088`、`0x12533B8` 三条，而那三条的 w1 都是
    // 现场从 `[mgr+0x310]+0xc` **读回来**的旧值（`0xD112E0 ldr x8,[x19,#0x310]` +
    // `0xD112E8 ldr w1,[x8,#0xc]` 同一形状）⇒ 拿它们当触发等于在引擎自己重读存档的时刻
    // 也跟着动手。只认这一个 LR，其余调用点一律只记不办。
    uintptr_t partner_select_record_lr = 0;
    // 选人页「某一格被点下去」那条回调的入口 VA，C++ 侧形状 `void f(void* page, void* cell)`
    // —— x0 = 页面/管理器宿主（体内只按 `ldr x19,[x0,#0x8]` 取一次），x1 = 指向这一格的指针
    // （`ldr x20,[x1]` ⇒ 真正的 Character*），随后 `ldr w8,[x20,#0xc]` 取这格的 id。
    // 装它**只为了读**：缺陷 a（claude 换了语言仍选不了）要分清的是"引擎压根没把这一格
    // 派发到我们看过的那条选中路径"和"派发了但没改成选中"，这两件事只有这一层看得见。
    //
    // 为什么这一层能回答：体内 `0x81c168 bl 0x12afa64`（解锁 id 向量）+ `0x81c17c..0x81c190`
    // 那个查找循环的结论（`x8 ?= x9` = "这格的 id 在不在向量里"）**只在"点的就是当前选中"
    // 那条臂**被消费（`0x81c1a8 cmp x8,x9`）；"点的是别的 id"那条臂（`0x81c1a4 b.ne 0x81c1cc`）
    // 一路走到 `0x81c1f4 bl 0x16045fc` 中间**没有任何一次锁检查** ⇒ 这一条路不看锁。
    // 真机对得上：10-31 那轮 104 被语言锁**扣在向量外**（`缺 [104]`）却两次「选中 104」，
    // Nov-2 那轮 104 已在向量里（8/8 在表）却一次选中都没有。
    // 序言 6 条 = `sub sp,sp,#0x70` / `stp x29,x30,[sp,#0x40]` / `stp x22,x21,[sp,#0x50]` /
    // `stp x20,x19,[sp,#0x60]` / `add x29,sp,#0x40` / `mrs x21,TPIDR_EL0`，全是整寄存器，
    // **没有 SIMD 预索引写** ⇒ 蹦床可安全重定位（逐条钉进 tests/verify_profile.py）。
    // 0 = 该版本未取证 ⇒ 探针不装，行为与上一版逐字节一致。
    uintptr_t partner_cell_tap = 0;
    // ⚠️ 这一格 r35 装的时候**标错了**（当成"选人页详情面板"）：`0x1171F04` 只有两个调用方
    // —— `0x7aeff8`（宿主 `0x7ae7a0`，体内 literals 是 `fragment_label`/`FRAGMENTS`/
    // `level_value`/`percentage`/`result_stats_bg_easy.png` = **结算界面**那一条碎片/等级带，
    // 它自己只被 `0xf0e940` 调用一次）与 `0x196d86c`（宿主 `0x196d838`，全库 `bl` 零次 =
    // 只在虚表里被取）。所以"选人页那一号的描述"从来不走这里；下面那四格取数本身是真取证
    // 过的，只是属于结算那一侧。r35 真机日志里这一层**一行都没打** ⇒ 与"选人页没描述"无关，
    // 但它是缺陷 c 的一条负证据：那首歌打完，结算的碎片/等级带**没跑到**。
    //
    // 体内那四格的来路（逐条钉进 tests/verify_profile.py，装钩子之前还要在内存里再对一次）。
    // C++ 侧形状 `void f(void* row, int id)` —— x0 = 面板那一行（`0x1171f34 ldr w9,[x0,#0x10]`
    // 是这一行缓存的 id），w1 = 调用方要的那一号。
    // 这一层仍然是**只读**的，判据也仍然成立，只是它证明的是"结算那一侧走到没走到 +
    // 那一号在引擎眼里存不存"：
    //   `0x1171f6c ldr x22,[x8,#0xd0]` ⇒ 技能文本唯一的活输入就是记录 +0xd0 那颗指针；
    //   `0x117212c cbz x22 → 0x1172210`，而 `0x1172210 sturh wzr,[x29,#-0x20]` = **空串**，
    //     紧跟 `0x1172214 b 0x1172264` 把这串交给面板 ⇒「+0xd0 空 ⇒ 描述那一格空白」是
    //     引擎自己的形状，不是我们的名字钩子没生效（这一条就是探针的判据）；
    //   非空那条臂 `0x1172130..0x1172140 blr [vptr+0x50]` 才产出文本，之后两次
    //     `__dynamic_cast`（`0x117215c` / `0x1172230`）只是把这串换成另一种写法
    //     （`0x1172238 ldr w1,[x0,#0xa4]` 取的是**转出来的那颗能力对象**的字段）
    //     ⇒ 空/不空这一判据只看 +0xd0，不需要我们解能力对象里面是什么。
    // 记录那一号在 `+0xc4`（`0x1171f44 ldr w9,[x8,#0xc4]` + `cmp w9,w24`，对不上就走
    // `0x11725c4` 那段 epilogue 直接返回 ⇒ 探针能证明"引擎眼里这一号存不存在"）。
    // 序言 6 条 = `sub sp,sp,#0xe0` / `stp x29,x30,[sp,#0x90]` / `str x25,[sp,#0xa0]` /
    // `stp x24,x23,[sp,#0xb0]` / `stp x22,x21,[sp,#0xc0]` / `stp x20,x19,[sp,#0xd0]`，
    // 全是整寄存器、**没有 SIMD 预索引写** ⇒ 蹦床可安全重定位（逐条钉进 verify_profile.py）。
    // 0 = 该版本未取证 ⇒ 探针不装，行为与上一版逐字节一致。
    uintptr_t partner_detail_panel = 0;
    // 技能**文案**的分派器入口，C++ 侧形状 `std::string f(const std::string &skill_id, int flag)`
    // —— x0 = 一串 `skill_id`（取到的那几处调用方都是 `add x0, obj, #0x20` 之后 `bl` 过来，
    // obj = 能力对象），
    // w1 = 一个标志，x8 = 返回缓冲（AArch64 C++ 的隐藏返回指针 ⇒ 我们照同一形状收回串）。
    //
    // 为什么这一层才是缺陷 b（"所有角色都没有技能描述"）的现场：问文案那一处取证到的是
    // `0xb67398`（`0xb676d4 ldr x8,[x19,#0x310]` 拿引擎那格"当前选中"、`0xb676dc ldr x24,[x8,#0xd0]`
    // 拿能力对象，三条出路的**屏幕读数不一样**，这一点对真机走查很值钱）：
    //   对象为空 ⇒ `0xb6787c..0xb67890` 往 `[x19,#0x508]` 那个 label 写的是**一个短横**
    //     （`mov w8,#0x2d02` + `sturh w8,[x29,#-0x60]` = SSO 长度位 0x02 ⇒ 长度 1、内容 0x2d）；
    //   对象在 ⇒ `0xb678b4..0xb678c0`（`mov x0,x24` + `ldr x9,[x8,#0x50]` + `sub x8,x29,#0x60`
    //     + `blr x9`）问它要描述，再 `bl 0x16f6e90` 交给**同一个** label；
    //   另有一条臂 `0xb676e4..0xb676f4` 把字面量 `"Skill and stats are inactive"`（`0x53898c`）
    //     交给本地化 `0x144b09c` 造串 ⇒ 屏幕上是一句译好的话，不是空白也不是短横。
    // 而那虚表的实现体（`0x13e0c04` 的 19 个调用方里的绝大多数，例 `0x12f1b58` / `0x12d7e28`
    // / `0xff06d4`）干的都是同一件事 —— `add x0, obj, #0x20` 把 obj+0x20 那串 `skill_id`
    // 递进这里。它自己再按长度逐条
    // `basic_string::compare`（`0x1a329e0`）比官方那批 skill_id 字面量，命中且 `flag==0`
    // 才尾跳 `0x13e1e20`（= 造 msgid 那一条）去本地化；否则走到 `0x13e1e34` 交回**空串**。
    // 三条已复算的臂（逐条钉进 verify_profile.py）：
    //   `0x13e0c34 cbnz x12, 0x13e0c68` —— x12 = 刚算出来的**长度**；非 0 直接跳过下面那次
    //     比较，只有长度为 0（= `skill_id` 是空串）才落到 `0x13e0c38`：拿 x0 与字面量
    //     `0x57fcbb` 比，而那一格在文件里就是**空串** ⇒ `0x13e0c54 cbz w0` 命中 ⇒
    //     `0x13e0d6c strh wzr,[x19]`（把返回缓冲写成空串）。也就是说"名册里 `skill.id` 留空"
    //     在这台引擎上的结果**必然是**描述那一格空白 —— 与我们的显示名钩子、与语言锁都无关；
    //   `0x13e0c94 cmp w21,#0` + `orr w8,w0,w21` + `cset w22,eq` ⇒ compare 命中还不够，
    //     **`flag` 必须为 0** 才走产文案那条臂；
    //   `0x13e0d6c strh wzr,[x19]` ⇒ 空串直接写进返回缓冲。
    // 序言 4 条 = `stp x29,x30,[sp,#-0x30]!` / `stp x22,x21,[sp,#0x10]` /
    // `stp x20,x19,[sp,#0x20]` / `mov x29,sp`：全是整寄存器，第 1 条虽是预索引但只动 sp
    // 与自己存的两个 x29/x30，蹦床重定位后语义不变（真机崩过的是 SIMD 预索引那一种）。
    // 装它**只为了读**：探针把 (进来的那一串 skill_id, flag, 调用者偏移, 出去的那一串) 抄一行，
    // 返回值原样交回 ⇒ 官方那 27 号与我们的 100..106 各答一半，才分得清"按设计留空"和
    // "名册那条链断了"。0 = 该版本未取证 ⇒ 探针不装，行为与上一版逐字节一致。
    uintptr_t partner_skill_text = 0;
    // 选人页那格「技能描述」的**装配函数入口**，C++ 侧形状 `void f(ui::Node* this /*x0*/)`
    // （调用方 `0x13a69c4` 之后紧接着自己又读 `[x20+0x310]`+`+0xc`，**没有用返回值** ⇒ 按
    //  void 收回）。四个调用方：`0x13a69c4` / `0x13a6ad0` / `0x13efd8c` / `0x18cda08`。
    //
    // 这一层是缺陷 b（"官方角色都有技能描述，我们的一个都没有"）唯一能同时做到
    // "官方一格不动"与"我们自己写句子"的位置，因为**只有在这里还知道是哪一号在问**：
    //   `0xb676d4 ldr x8,[x19,#0x310]` = 引擎那格"当前选中"的记录，`[记录+0xc]` = id；
    //   `0xb676dc ldr x24,[x8,#0xd0]` = 该记录的能力对象（分派链 `0x908268` 造出来的那颗）；
    //   `0xb6787c..0xb67890` 对象为空 ⇒ 往 `[x19,#0x508]` 那个 label 写**一个短横**；
    //   `0xb678ac..0xb678cc` 对象在 ⇒ 问虚槽 `+0x50` 要句子，再 `bl 0x16f6e90` 交给**同一个** label。
    // ⇒ 文案链 `0x13E0C04` 那一头拿不到 id（它只收到一串 `skill_id`），所以我们自造的句子
    //   只能写在这里：原函数跑完之后，用引擎自己的 `ui::Text::setString`（非虚入口
    //   `0x16F6E90`，真机确认可见的那条）覆盖 `[x19+0x508]`。
    // 序言 4 条 = `sub sp,sp,#0x1a0` / `str d10,[sp,#0x120]` / `stp d9,d8,[sp,#0x130]` /
    // `stp x29,x30,[sp,#0x140]`：sp 先减、后面那些都是**普通偏移**写（不是预索引回写），
    // 蹦床重定位后语义不变（真机崩过的 SIMD **预索引**那一种在这里没有）。
    // 0 = 该版本未取证 ⇒ 一个字节都不动，那一格继续显示引擎自己写的（短横/空白）。
    uintptr_t partner_desc_ui = 0;
    // 引擎「把当前选中换成 x1 指的那条记录」那个**记录点**的入口 VA（`0x77889C`），C++ 侧形状
    // `void f(void* panel /*x0*/, void* record /*x1*/)`：
    //   `0077889c: mov x8, x0` / `007788a0: ldr x0,[x0,#0x448]` / `007788a4: str x1,[x8,#0x310]` /
    //   `007788a8: cbz x0, 0x7788b4` / `007788ac: ldr w1,[x1,#0xc]` / `007788b0: b 0x815d88`。
    // 它就是引擎自己换选中时走的那条路（`0x1604644 bl 0x77889C`，全库唯一一条 `bl`），
    // 所以调它 = 引擎自己换选中，不改任何一个字节。
    // 用途：语言切完之后当前选中还停在一个被语言锁扣下的号上 ⇒ 用它把选中切到别的角色。
    // 0 = 该版本未取证 ⇒ 这一次切选中不发生（只会弹彩蛋、选中照旧）。
    uintptr_t partner_set_current = 0;

    // ── round42：给自定义角色挂「引擎自己的技能对象」──────────────────────────────
    // 引擎给搭档挂技能只有一个入口（全库仅 2 个调用方，都在 `0xFEC678` 这个解析函数里）：
    //   `void f(Partner* /*x0*/, const std::string& skill_id /*x1*/)`
    // 它 `sub sp,#0x40` 存 x19=x0、把 x1 拷成一个局部 string、交给按字符串键取对象的工厂
    // `0x908268`，然后**无条件** `str x0,[x19,#0xd0]`（`0x1314064`）、非空就 retain。
    // 解析函数挑 x0 的办法是走 `holder+0x18` 那条记录数组、按 `[记录+0xc] == character_id`
    // 找；找不到就退到 `holder+0x68` 那颗 id=-1 的哨兵。⇒ 我们自己调它时，x0 必须是**数组里
    // 按 id 找到的那一条**；哨兵绝对不能碰（碰了 = 所有角色都拿到我们的技能）。
    // 0 = 该版本未取证 ⇒ 一个技能都不挂（角色仍然只是没有技能，不会崩）。
    uintptr_t partner_ability_attach = 0;

    // ── 彩蛋弹窗：引擎自己的对话框（#138 的另一半）──────────────────────────────
    // 「弹一个 Arcaea 自己的弹窗」这件事在引擎里是**两段**：先造，再挂到当前场景上显示。
    // 造的那一段用 `dialog_helper`（全库 285 个调用方），显示那一段是 `Director` 三步。
    // 全部按官方那份 7.0.1f 逐条指令取证；任何一个为 0 ⇒ 彩蛋不弹（选中照旧被切走）。
    //
    // `void* f(const std::string& title /*x0*/, const std::string& message /*x1*/,
    //         const std::string& button1 /*x2*/, const std::string& button2 /*x3*/,
    //         void* cb1 /*x4*/, void* cb2 /*x5*/)`
    // 它自己从 `layouts/dialog/ErrorDialog.csb` 建节点、把 message 写进那个 `text` 子节点、
    // 按 message 里的换行数算 y_offset，再调底层工厂 `0x162F24C`。**返回的是 autoreleased
    // 对象，绝对不能自己 release**（挂到场景上之后由场景 retain）。
    // 实参顺序在入口第 11/12 条就钉死了：`011ed330 mov x20,x5` / `011ed334 mov x21,x4`。
    uintptr_t dialog_helper = 0;
    // `Director::getInstance()`（`0xD2B370`）—— 77 个「造完就显示」的调用方全都这么拿。
    uintptr_t dialog_director = 0;
    // 按钮回调对象（引擎内部叫它 CbObj）那一族：
    //   * `dialog_cb_vtable` 是**数据**（`.data.rel.ro` 里的一张虚表，装载时按 R_AARCH64_RELATIVE
    //     重定位成绝对地址）⇒ 运行时读出来逐格核，不进静态指纹表；
    //   * 后面三格是**代码**，进 `verify_profile.py` 静态钉死。
    // 为什么直接复用引擎这张表而不是自己造一张：它的调用槽 `+0x30` 干的事正是
    // 「`ldr x0,[x1]` 取对话框指针 ⇒ 尾跳 `0xFCA890`（关掉这个对话框）」—— 这就是「确定」
    // 按钮该做的事；而空回调会走 `0x9A7DCC`（`std::__throw_bad_function_call`）**抛异常**，
    // 所以绝对不能递一个全零的回调进去。
    uintptr_t dialog_cb_vtable = 0;
    // 虚表 `+0x18`：「原地克隆到 out」—— `0xCDE3A0`，全身只有三条：`adrp/add` 取出虚表地址、
    // `str x8,[x1]` 写进 out、`ret`。工厂只在「回调对象的 `+0x20` 指回它自己」时走这一格。
    uintptr_t dialog_cb_clone = 0;
    // 虚表 `+0x30`：调用槽 —— `0xED28C8`，`ldr x0,[x1]` + `b 0xFCA890`。
    uintptr_t dialog_cb_invoke = 0;
    // 虚表 `+0x00`：析构 —— `0x1432B7C`，一条 `ret`。
    uintptr_t dialog_cb_dtor = 0;
    // 工厂造出来那个对话框自己的虚表（`0x162F24C` 里 `adrp x8,0x1af1000` + `add x8,x8,#0x650`
    // ⇒ `0x1AF1650`，写在对象 `+0x00`）。同样是**数据** ⇒ 运行时核：助手返回的那颗指针
    // 身上 `+0x00` 必须是这一张，才算「真的造出了一个 DialogLayer」。
    uintptr_t dialog_layer_vtable = 0;
};

// 自制技能（风暴流血 + 下限升高）那一套要动的引擎位置。
//
// ⚠️ 这一族偏移**只在 7.0.1f（取证那份 sha256 143e1c8b…3bb23）逐条核过**，
// 所以只有那一版填值、也只有那一版把 `capabilities.custom_ability` 打开。
// 任何一格是 0 ⇒ 特性一个字节都不动（日志会说是哪一格缺）。取证逐条在
// evidence/round26/Claude机制调研.md §14、§15。
struct AbilityOffsets {
    // `LifeBarState::init` 的**函数入口**（不是签名偏移）。C++ 侧形状
    // `uint32_t init(LifeBarState* x0, host x1, int32_t kind w2, CharacterAbility* x3,
    //  w4, w5, w6, w7, int32_t 栈参数)` —— 那 4 条序言逐字节核过并钉在
    // `cfg::ability::kLifeBarInitSignatureWords`，装钩子前先对一遍内存里的头 16 字节。
    // 这是本特性**唯一**一处 inline hook：只把 `x3` 换成我们造的能力对象、`w2` 换成
    // 6，其余原样递回 `CALL_ORIG` ⇒ 剩下的装配（含析构归属、池子、标志位）全由引擎自己做。
    // 为什么是这一处：它是全库**唯一**写 `LifeBarState+0xc8`（能力指针）的指令
    // （`0x9705bc str x3,[x0,#0xc8]`），而析构 `0xab0370` 从不碰 `+0xc8` ⇒
    // 我们递一个静态对象进去，引擎不会把它 free 掉。
    uintptr_t lifebar_init = 0;
    // `CharacterAbility` 的 **typeinfo** VA（运行时值，来自 `R_AARCH64_RELATIVE`
    // 重定位，不是文件字节；文件里那 8 字节是 0）。
    // 为什么必须是它：血条层每次写 HP 的开头会拿 `[GOT 0x1b59b00]` 那颗 typeinfo 做
    // **两次** `__dynamic_cast`（`0x1453ab4` 起，目标 `CharacterAbilityClearBasedOnScore`
    // /`ClearBasedOnBestGrade`，转中就 `str s0,[bar,#0x10]` 直接覆盖当前血）。我们造的那颗
    // 对象要把 `[vptr-0x8]` 指到**真** typeinfo，转换才会走"读名字串比指针"那条不崩的路；
    // 填垃圾 = 必崩。复用官方的这一颗 ⇒ 两次转换自然失败 ⇒ 血条数值由我们写的说了算。
    uintptr_t character_ability_typeinfo = 0;
    // `LifeBarState` 对象 vptr（= `_ZTV12LifeBarState + 0x10`，同样取自重定位）。
    // 只用来**校验**"我手里这条指针确实还是引擎那条血"：血条被引擎释放后那块内存会被
    // 分配器复用，vptr 对不上就当我们不认识它，直接摘掉登记，绝不往那块地址写。
    uintptr_t lifebar_state_vptr = 0;
    // 基类 `CharacterAbility` 的对象 vptr（`_ZTV16CharacterAbility + 0x10`）。
    // 不参与判定，只在真机第一轮日志里抄回来对账：这颗和我们 vtable 的差 = 表头 2 格，
    // 对上了才说明"我们的 blob 和官方基类同布局"。
    uintptr_t ability_base_vptr = 0;
    // `HPBar::init` 的函数入口（HUD 血条贴图）。入参 `w1` = 这一局要画哪一套贴图
    // （2 = 困难红条、9 = 风暴条 + 宿命光下限叠层），改成它才画得对。
    // 头 16 字节钉在 `cfg::ability::kHpBarInitSignatureWords`。**0 = 不装这个钩子**
    // （未取证的版本一律留 0 ⇒ 只少一张对的贴图，不影响别的）。
    uintptr_t hpbar_init = 0;
    // `PlaySession::init` 的函数入口。入参 `w6` = 这一局的血条 kind，写进 `session+0x144`
    // （引擎死亡判定的掩码筛子）并递给血条容器建造器。不改它 ⇒ 「下限」抬得起来但拦不住人、
    // 「归零即判负」也只剩观感。头 16 字节钉在 `cfg::ability::kPlaySessionInitSignatureWords`。
    // 调用点压了 6 条栈参数，钩子签名必须一起收一起递回。**0 = 不装这个钩子**。
    uintptr_t play_session_init = 0;
};

struct SslPinsOffsets {
    uintptr_t skip_cbz = 0;     // CBZ X20,skip → B skip
    uintptr_t tail_call = 0;    // BL sub_XXXX → NOP
    uint32_t expected_skip_cbz = 0;
    uint32_t expected_tail_call = 0;
};

struct CustomChartsOffsets {
    uintptr_t songlist_parser = 0;
    // Return address immediately after the validated AAssetManager_open BL
    // that reads songs/songlist.
    // This is deliberately an exact caller match; the nearby integrity/preload
    // caller is official.
    uintptr_t songlist_asset_loader_caller = 0;
    uintptr_t asset_bundle_loader = 0;
    uintptr_t songlist_digest_size_guard = 0;
    uintptr_t songlist_digest_compare_guard = 0;
    uintptr_t songlist_difficulty_filter = 0;
    uintptr_t difficulty_availability = 0;
    uintptr_t song_unlock_mask_check = 0;
    uintptr_t content_availability = 0;
    uintptr_t play_launcher = 0;
    uintptr_t chart_path = 0;
    uintptr_t song_registry_global = 0;
    uintptr_t find_song_by_id = 0;
    // B1：曲库装载器入口（体内读 songs/songlist + packlist + unlocks，并调用
    // songlist_parser）。引擎只在启动时调它一次，之后不再读资产 —— 这就是
    // "生成新谱必须重启才看得见"的直接原因。模块 hook 这个入口，在面板请求热重载
    // 时把装载器 `this` 的"已加载"守卫字节清零再放行，让它真正再装载一遍。
    // 0 = 该版本不提供此能力（钩子不装，行为与以前完全一致）。
    uintptr_t songlist_reload = 0;
    // Encoded BL at songlist_asset_loader_caller - 4; the immediate differs
    // per build because it targets the PLT stub of that binary.
    uint32_t expected_songlist_loader_call = 0;
    // Bool getter over the play-context byte +0x110. Only the retired
    // April-Fools dynamix_conflict chart raises that byte, so parsed
    // scenecontrol/timing commands stay dormant for every other chart. The
    // module swaps this function for an always-true return while custom charts
    // are installed; zero keeps older profiles untouched.
    uintptr_t scenecontrol_gate_getter = 0;
    // B3：`Timer::update(Timer*)` 的**签名所在偏移**（**不是**函数入口）。
    // 7.0.0c：函数入口 0xD6FA64、签名在 0xD6FA70（入口前 16 字节是通用序言，全库命中 50 处，
    // 只能拿体内那段"读 [x0,#0x2d]"的特征字节来定位，全库唯一命中 1 处）。
    // HookManager 的语义：签名在 `lib_base + 本偏移` 处比对，钩子打在函数入口。
    // 0 = 该版本不提供此能力（运行时倍率自动跳过，行为与以前完全一致）。
    uintptr_t timer_update_signature_at = 0;
    // B3-UI：`PauseLayer::init(PauseLayerDelegate*, GameModel*, PauseLayerStyle)` 的
    // **签名所在偏移**（函数入口 = 本值 − 0x88；7.0.0c：入口 0xAB60F8、签名 0xAB6180）。
    // 兼作"暂停菜单是否真的走这条路"的探针。0 = 该版本不支持（自动跳过）。
    uintptr_t pause_layer_init = 0;
    // B3-UI：GameScene 帧处理函数 = 0xA0AB4C（每帧跑，**第一个参数就是 GameScene***）。
    // 存的是**签名所在偏移** 0xA0AB60（全库唯一命中 1 处）。
    // 选它的理由：① 第一个参数直接是节点树里的一层，不用猜 Gameplay 的内部布局；
    // ② 序言是普通 stp，没有 SIMD 预索引写。
    // ⚠️ 不用 PauseLayer::init（0xAB60F8）：那个函数入口是 stp d9,d8,[sp,#-0x70]!，
    // ShadowHook 蹦床重定位它会崩（真机两次 tombstone 同栈，换歌也崩，见交接文档 §7.9）。
    uintptr_t scene_frame = 0;
    // ★ B3-UI 主挂载点：顶层栏（TopBar）构建函数 = `0x15A6814`。
    // 存的是**签名所在偏移** `0x15A6840`（全库唯一命中 1 处）。入口序言安全
    // （`sub sp` + 标量 `str d8` + 若干 `stp`，**无 SIMD 预索引写**），可直接 hook。
    // 它是**游戏 UI 自己的初始化函数**（不是播放路径），体内就用 `settingsButton` 等
    // 命名节点建顶层栏、并给按钮挂 `addTouchEventListener` ⇒ 我们往同一棵树里插
    // "练习"按钮（需求方指定：放设定按钮左边）。
    uintptr_t top_bar_init = 0;
};

struct FeatureCapabilities {
    bool autoplay = false;
    bool network = false;
    bool custom_charts = false;
    // 打开自定义 partner id 的那道引擎闸门（改 1 个字节）。只有取过证的版本为 true。
    bool partner_gate = false;
    // 自制角色技能（风暴流血 + 下限逐渐变高融合）。只在 `ability` 那一族偏移逐条取过证的
    // 版本上为 true —— 这一条会往引擎的堆对象（血条/血条容器/会话）写数值，
    // 未取证的版本上写错一格就是崩，所以默认 false，不给"大概一样"的版本放行。
    bool custom_ability = false;
};

struct GameProfile {
    GameVersionId id = GameVersionId::kUnknown;
    const char *version_name = nullptr;
    VersionProbeOffsets version_probe{};
    AutoplayOffsets autoplay{};
    NetworkOffsets network{};
    SslPinsOffsets ssl_pins{};
    CustomChartsOffsets custom_charts{};
    PartnerOffsets partners{};
    AbilityOffsets ability{};
    FeatureCapabilities capabilities{};
};

inline constexpr std::array<GameProfile, 10> kSupportedGameProfiles = {{
    {
        .id = GameVersionId::k61211c,
        .version_name = "6.12.11c",
        .version_probe = {
            .app_version_string = 0x1918CD0,
        },
        .autoplay = {
            .gameplay_process_logic_notes = 0x147671C,
            .gameplay_try_tap_judgement_for_touch = 0x134BDA8,
            .score_state_apply_judgement = 0x0ACEEF4,
            .score_state_apply_miss = 0x0E532B0,
            .show_judgement_effect_at_note = 0x1253E98,
            .note_effect_on_miss = 0x1547754,
            .note_effect_on_judgement = 0x15D3180,
            .logic_color_accepts_touch = 0x116BA0C,
            .patch_process_logic_notes_add64_a = 0x1476C04,
            .patch_process_logic_notes_add64_b = 0x1476CBC,
            .patch_process_logic_notes_addc8 = 0x1476D0C,
            .typeinfo_logic_hold_note = 0x18AAB60,
            .typeinfo_logic_arc_note = 0x18265D0,
        },
        .network = {
            .httpclient_process_request = 0x133E000,
            .curl_easy_setopt = 0x0C2F838,
        },
        .ssl_pins = {
            .skip_cbz = 0xBBCB24,
            .tail_call = 0xBBF3F0,
            .expected_skip_cbz = 0xB40000F4,
            .expected_tail_call = 0x97F866C5,
        },
        .capabilities = {.autoplay = true, .network = true},
    },
    {
        .id = GameVersionId::k6132f,
        .version_name = "6.13.2f",
        .version_probe = {
            .app_version_string = 0x1872370,
        },
        .autoplay = {
            .gameplay_process_logic_notes = 0x0E823CC,
            .gameplay_try_tap_judgement_for_touch = 0x13E9414,
            .score_state_apply_judgement = 0x0EC79B4,
            .score_state_apply_miss = 0x0E30F20,
            .show_judgement_effect_at_note = 0x122BB88,
            .note_effect_on_miss = 0x0A29080,
            .note_effect_on_judgement = 0x0E6F10C,
            .logic_color_accepts_touch = 0x09E8A70,
            .patch_process_logic_notes_add64_a = 0x0E828B4,
            .patch_process_logic_notes_add64_b = 0x0E8296C,
            .patch_process_logic_notes_addc8 = 0x0E829BC,
            .typeinfo_logic_hold_note = 0x1734438,
            .typeinfo_logic_arc_note = 0x17D4F80,
        },
        .network = {
            .httpclient_process_request = 0x1550024,
            .curl_easy_setopt = 0x0D8FD08,
        },
        .ssl_pins = {},
        .capabilities = {.autoplay = true, .network = true},
    },
    {
        .id = GameVersionId::k6140c,
        .version_name = "6.14.0c",
        .version_probe = {
            .app_version_string = 0x1984120,
        },
        .autoplay = {
            .gameplay_process_logic_notes = 0x1511C64,
            .gameplay_try_tap_judgement_for_touch = 0x8282E8,
            .score_state_apply_judgement = 0x97332C,
            .score_state_apply_miss = 0x179222C,
            .show_judgement_effect_at_note = 0x89D48C,
            .note_effect_on_miss = 0x1363C88,
            .note_effect_on_judgement = 0xDE4060,
            .logic_color_accepts_touch = 0xEA9488,
            .patch_process_logic_notes_add64_a = 0x151214C,
            .patch_process_logic_notes_add64_b = 0x1512204,
            .patch_process_logic_notes_addc8 = 0x1512254,
            .typeinfo_logic_hold_note = 0x18960F0,
            .typeinfo_logic_arc_note = 0x1891500,
        },
        .network = {
            .httpclient_process_request = 0x127FFE4,
            .curl_easy_setopt = 0xFC8250,
        },
        .ssl_pins = {
            .skip_cbz = 0x10D462C,
            .tail_call = 0x10D6EF8,
            .expected_skip_cbz = 0xB40000F4,
            .expected_tail_call = 0x97E6365C,
        },
        .capabilities = {.autoplay = true, .network = true},
    },
    {
        .id = GameVersionId::k6162c,
        .version_name = "6.16.2c",
        .version_probe = {
            .app_version_string = 0x1A9C880,
        },
        .autoplay = {
            .gameplay_process_logic_notes = 0xBEE260,
            .gameplay_try_tap_judgement_for_touch = 0x184FBD4,
            .score_state_apply_judgement = 0x745BC4,
            .score_state_apply_miss = 0x1361DE4,
            .show_judgement_effect_at_note = 0x103A07C,
            .note_effect_on_miss = 0x14A948C,
            .note_effect_on_judgement = 0xA193CC,
            .logic_color_accepts_touch = 0xE59C90,
            .patch_process_logic_notes_add64_a = 0xBEE748,
            .patch_process_logic_notes_add64_b = 0xBEE800,
            .patch_process_logic_notes_addc8 = 0xBEE850,
            .typeinfo_logic_hold_note = 0x1979468,
            .typeinfo_logic_arc_note = 0x1A10D78,
        },
        .network = {
            .httpclient_process_request = 0x17E9698,
            .curl_easy_setopt = 0x778FD0,
        },
        .ssl_pins = {},
        .custom_charts = {
            .songlist_parser = 0xCA2280,
            .songlist_asset_loader_caller = 0x142CFB0,
            .asset_bundle_loader = 0x100F3E8,
            .songlist_digest_size_guard = 0x100F814,
            .songlist_digest_compare_guard = 0x100F830,
            .songlist_difficulty_filter = 0x12638FC,
            .difficulty_availability = 0xE162C8,
            .song_unlock_mask_check = 0xD988F4,
            .content_availability = 0x121E9FC,
            .play_launcher = 0xC987A8,
            .chart_path = 0xA74680,
            .song_registry_global = 0x1AAB6E0,
            .find_song_by_id = 0xCADFA4,
            .expected_songlist_loader_call = 0x94140479,
        },
        .capabilities = {.autoplay = true, .network = true, .custom_charts = true},
    },
    {
        .id = GameVersionId::k6168c,
        .version_name = "6.16.8c",
        .version_probe = {
            .app_version_string = 0x1AA3250,
        },
        .autoplay = {
            .gameplay_process_logic_notes = 0xD7A8D4,
            .gameplay_try_tap_judgement_for_touch = 0xD4F330,
            .score_state_apply_judgement = 0xDA6D04,
            .score_state_apply_miss = 0x979CD0,
            .show_judgement_effect_at_note = 0x1401F98,
            .note_effect_on_miss = 0xB79F1C,
            .note_effect_on_judgement = 0xB4D628,
            .logic_color_accepts_touch = 0x11F1AC4,
            .patch_process_logic_notes_add64_a = 0xD7ADBC,
            .patch_process_logic_notes_add64_b = 0xD7AE74,
            .patch_process_logic_notes_addc8 = 0xD7AEC4,
            .typeinfo_logic_hold_note = 0x196A440,
            .typeinfo_logic_arc_note = 0x19549E0,
        },
        .network = {
            .httpclient_process_request = 0xFA5D40,
            .curl_easy_setopt = 0x750734,
        },
        .ssl_pins = {},
        .custom_charts = {
            .songlist_parser = 0xDC9CBC,
            .songlist_asset_loader_caller = 0x1709D98,
            .asset_bundle_loader = 0x77AA00,
            .songlist_digest_size_guard = 0x77AE2C,
            .songlist_digest_compare_guard = 0x77AE48,
            .songlist_difficulty_filter = 0xD3AF00,
            .difficulty_availability = 0xE8792C,
            .song_unlock_mask_check = 0x1068020,
            .content_availability = 0xF64A90,
            .play_launcher = 0xA1F1A0,
            .chart_path = 0xDA71E8,
            .song_registry_global = 0x1A9DA58,
            .find_song_by_id = 0xC05E74,
            .expected_songlist_loader_call = 0x94089DEB,
        },
        .capabilities = {.autoplay = true, .network = true, .custom_charts = true},
    },
    {
        .id = GameVersionId::k7000c,
        .version_name = "7.0.0c",
        .version_probe = {
            .app_version_string = 0x1BAF300,
        },
        .autoplay = {
            .gameplay_process_logic_notes = 0xF21224,
            .gameplay_try_tap_judgement_for_touch = 0x109F144,
            .score_state_apply_judgement = 0x9D5500,
            .score_state_apply_miss = 0xE03F70,
            .show_judgement_effect_at_note = 0xB804E4,
            .note_effect_on_miss = 0x7A5484,
            .note_effect_on_judgement = 0xD0B0F4,
            .logic_color_accepts_touch = 0x18DBD7C,
            .patch_process_logic_notes_add64_a = 0xF2170C,
            .patch_process_logic_notes_add64_b = 0xF217C4,
            .patch_process_logic_notes_addc8 = 0xF21814,
            .typeinfo_logic_hold_note = 0x1A54038,
            .typeinfo_logic_arc_note = 0x1B08D30,
        },
        .network = {
            .httpclient_process_request = 0x1459B6C,
            .curl_easy_setopt = 0xD8B4C4,
        },
        .ssl_pins = {},
        .custom_charts = {
            .songlist_parser = 0xCCE050,
            .songlist_asset_loader_caller = 0x105F0F8,
            .asset_bundle_loader = 0x928590,
            .songlist_digest_size_guard = 0x9289BC,
            .songlist_digest_compare_guard = 0x9289D8,
            .songlist_difficulty_filter = 0xB6E964,
            .difficulty_availability = 0x195AE9C,
            .song_unlock_mask_check = 0x1399B04,
            .content_availability = 0x18D8DE0,
            .play_launcher = 0xA0C430,
            .chart_path = 0xF4D3C8,
            .song_registry_global = 0x1BC28F0,
            .find_song_by_id = 0x7AF94C,
            .songlist_reload = 0x1057FAC,
            .expected_songlist_loader_call = 0x94275287,
            .scenecontrol_gate_getter = 0xE6F768,
            // B3 运行时倍率：签名在 0xD6FA70（函数入口 0xD6FA64，见字段注释）
            .timer_update_signature_at = 0xD6FA70,
            // B3-UI：PauseLayer::init 入口 0xAB60F8、签名在 0xAB6180
            .pause_layer_init = 0xAB6180,
            .scene_frame = 0xA0AB60,
            // B3-UI：TopBar 构建入口 0x15A6814（签名在 0x15A6840）
            .top_bar_init = 0x15A6840,
        },
        .capabilities = {.autoplay = true, .network = true, .custom_charts = true},
    },
    {
        // Repackaged host: manifest reports 7.0.1f, native binary is 7.0.0c.
        // Verified byte-for-byte against the host's libcocos2dcpp.so
        // (sha256 143e1c8bd6683a93ac02f895f500b3ff2a1143a528f1dab56788fa655d3cbb23):
        // all 7 inline-hook prologues, the songlist loader call word and the
        // scenecontrol gate match, so the offsets are identical to k7000c.
        // The only runtime difference is that this host ships both songlist
        // digest guards pre-patched to NOP, which ValidateInstallTargets accepts.
        .id = GameVersionId::k7001f,
        .version_name = "7.0.1f",
        .version_probe = {
            .app_version_string = 0x1BAF300,
        },
        .autoplay = {
            .gameplay_process_logic_notes = 0xF21224,
            .gameplay_try_tap_judgement_for_touch = 0x109F144,
            .score_state_apply_judgement = 0x9D5500,
            .score_state_apply_miss = 0xE03F70,
            .show_judgement_effect_at_note = 0xB804E4,
            .note_effect_on_miss = 0x7A5484,
            .note_effect_on_judgement = 0xD0B0F4,
            .logic_color_accepts_touch = 0x18DBD7C,
            .patch_process_logic_notes_add64_a = 0xF2170C,
            .patch_process_logic_notes_add64_b = 0xF217C4,
            .patch_process_logic_notes_addc8 = 0xF21814,
            .typeinfo_logic_hold_note = 0x1A54038,
            .typeinfo_logic_arc_note = 0x1B08D30,
        },
        .network = {
            .httpclient_process_request = 0x1459B6C,
            .curl_easy_setopt = 0xD8B4C4,
        },
        .ssl_pins = {},
        .custom_charts = {
            .songlist_parser = 0xCCE050,
            .songlist_asset_loader_caller = 0x105F0F8,
            .asset_bundle_loader = 0x928590,
            .songlist_digest_size_guard = 0x9289BC,
            .songlist_digest_compare_guard = 0x9289D8,
            .songlist_difficulty_filter = 0xB6E964,
            .difficulty_availability = 0x195AE9C,
            .song_unlock_mask_check = 0x1399B04,
            .content_availability = 0x18D8DE0,
            .play_launcher = 0xA0C430,
            .chart_path = 0xF4D3C8,
            .song_registry_global = 0x1BC28F0,
            .find_song_by_id = 0x7AF94C,
            .songlist_reload = 0x1057FAC,
            .expected_songlist_loader_call = 0x94275287,
            .scenecontrol_gate_getter = 0xE6F768,
            // B3 运行时倍率：签名在 0xD6FA70（函数入口 0xD6FA64，见字段注释）
            .timer_update_signature_at = 0xD6FA70,
            // B3-UI：PauseLayer::init 入口 0xAB60F8、签名在 0xAB6180
            .pause_layer_init = 0xAB6180,
            .scene_frame = 0xA0AB60,
            // B3-UI：TopBar 构建入口 0x15A6814（签名在 0x15A6840）
            .top_bar_init = 0x15A6840,
        },
        // 新增角色的构造臂跳板表。取证那份 `libcocos2dcpp.so` 就是这台宿主真正在跑的
        // 文件（sha256 143e1c8b…3bb23，与上面"逐字节核过"是同一份）：表基址
        // `0x4E9741` 由 `Partner::Init 0xE1A0BC` 体内 `adrp x10,0x4e9000` +
        // `add x10,x10,#0x741` 直接算出，101 格逐字节钉在 tests/verify_profile.py 的
        // "7.0.1f" 条目；取证见 evidence/round25/闸门补丁.md。
        .partners = {
            .partner_gate_table = 0x4E9741,
            .partner_init = 0xE1A0BC,
            // 臂区 = `br x11`（0xE1A11C）起到 canary 失败分支（0xE1A1E0）止，共 196 字节；
            // 覆盖表里全部臂的落点（`0xE1A120 + 4*臂号`，表内最大臂号 0x2c ⇒ 0xE1A1D0，
            // 那条臂本身有 4 条指令到 0xE1A1DC）。这 196 字节整段钉在
            // tests/verify_profile.py 的 "7.0.1f" 条目里（0xE1A11C 起 392 个 hex 字符）。
            .partner_init_arms = 0xE1A11C,
            .partner_init_arms_size = 0xC4,
            // 静态反汇编 + 脚本按编码复算：`0xE1A0E8 bl #0x19eefc8` —— 跳表之前唯一一条调用。
            .partner_init_bl = 0xE1A0E8,
            .partner_reset = 0x19EEFC8,
            // 静态取证：入口 `0x17810A4`，`0x17810C0 cmp w0,#0x63` + `0x17810D0 b.hi` →
            // 半字跳表 `0x4ABB42`（100 格），98 那一格的落点和"越界"是同一条臂
            // `0x178185C` = `assign("")`。全库对这个入口的 `bl` 只有 1 条（`0x13C0B04`）。
            .partner_name_by_id = 0x17810A4,
            // 静态取证：入口 `0xB08360`（`sub sp,sp,#0x80` / `0xb08380 mov x20,x1` /
            // `0xb08384 mov x19,x0` / `0xb08388 cmp x0,x1`），`0xb0839c bl 0x151e638` = assign，
            // 尾部 `0xb084c4 mov x1,x20` + `0xb084c8 bl 0x1525218` = 从 src 造一份临时副本
            // 交给 `0x18ee348`（键名 `ac_v`/`ac_k` 那一跳未复算，见上面字段注释）。
            // 全库 `bl 0xb08360` 共 8 处：`0x866894 0x869414 0x89cdd0 0xa2594c 0xc2a998
            // 0xff6a04 0x149b0f8 0x16fd1ac`。
            .partner_unlock_list_setter = 0xB08360,
            // 静态取证：入口 `0x815D88`（头 6 条 `stp x29,x30,[sp,#-0x30]!` /
            // `stp x22,x21,[sp,#0x10]` / `stp x20,x19,[sp,#0x20]` / `mov x29,sp` /
            // `ldr x21,[x0,#0x8d8]` / `ldr x22,[x0,#0x8e0]`，逐条钉进
            // tests/verify_profile.py），全库引用 4 处 `0x7788B0 0xD112EC 0x124C088
            // 0x12533B8`；记录点 `0x77889C` 全库只有一条 `bl`（`0x1604644`）⇒ 那条路的
            // LR 唯一 = `0x1604648`。
            .partner_select_notify = 0x815D88,
            .partner_select_record_lr = 0x1604648,
            // 静态取证：入口 `0x81C0D8`（头 6 条逐条钉进 tests/verify_profile.py），体内
            // `0x81c108 ldr x19,[x0,#0x8]` / `0x81c10c ldr x20,[x1]` / `0x81c124 ldr w8,[x20,#0xc]`
            // 三格钉死"x1 指向一格、那格的 id 在 +0xc"；不同 id 那条臂 `0x81c1cc..0x81c1f4`
            // 中间不读解锁向量 ⇒ 这条路上没有锁（`0x81c1f4` 那条 `bl` 的目的由脚本按 imm26
            // 自己算 = `0x16045FC`，与上面那条 `bl 0x77889C` 的宿主函数同一个入口）。
            .partner_cell_tap = 0x81C0D8,
            // 静态取证：入口 `0x1171F04`（头 6 条 + `取行/取记录/取能力对象` 那 4 条逐条钉进
            // tests/verify_profile.py），体内 `0x1171f6c ldr x22,[x8,#0xd0]` 之后紧跟
            // `0x117212c cbz x22 → 0x1172210 sturh wzr,[x29,#-0x20]` ⇒「+0xd0 空 ⇒ 技能描述
            // 那一格写空串」是引擎自己的形状。探针复用的就是这条链上已经核对过的偏移。
            .partner_detail_panel = 0x1171F04,
            // 静态取证：入口 `0x13E0C04`（头 16 字节 = `stp x29,x30,[sp,#-0x30]!` /
            // `stp x22,x21,[sp,#0x10]` / `stp x20,x19,[sp,#0x20]` / `mov x29,sp`，逐条钉进
            // tests/verify_profile.py）。这一处**不只有选人页**：全库 `bl 0x13e0c04` 共 28 条、
            // 分布在 19 个函数里（多数是能力对象的虚表实现，另两处 `0xafc9e4`/`0x199a360` 的
            // literals 是 `skill_intruder`/`Lacrymira` 那种硬编码演示），所以探针按
            // (skill_id, flag, 调用者偏移) 去重、限量，不参与任何判定。
            .partner_skill_text = 0x13E0C04,
            // 描述那格的装配函数（`void f(this)`，`[this+0x310]` = 当前选中记录、
            // `[this+0x508]` = 那一格 label）。四个调用方都在选人页/角色详情那条路上，
            // 挂这一处而不是文案链：只有这里还拿得到 id ⇒ 才分得出"是我们的号"。
            .partner_desc_ui = 0xB67398,
            // 记录点 `0x77889C`：头 6 条 = `mov x8,x0` / `ldr x0,[x0,#0x448]` /
            // `str x1,[x8,#0x310]` / `cbz x0,0x7788b4` / `ldr w1,[x1,#0xc]` / `b 0x815d88`
            // ⇒ `aa0003e8 f9422400 f9018901 b4000060 b9400c21 14027536`。
            // 它是**尾跳**进通知函数的，不改 x30、不建栈帧 ⇒ 可以在我们自己的钩子里直接调。
            .partner_set_current = 0x77889C,
            // `0x1314030`：头 8 条 = `sub sp,sp,#0x40` / `stp x29,x30,[sp,#0x20]` /
            // `stp x20,x19,[sp,#0x30]` / `add x29,sp,#0x20` / `mrs x20,TPIDR_EL0` /
            // `ldr x8,[x20,#0x28]` / `mov x19,x0` / `mov x0,sp`
            // ⇒ `d10103ff a9027bfd a9034ff4 910083fd d53bd054 f9401688 aa0003f3 910003e0`。
            // 另外三格单独钉：`+0x24` 是 `bl` 字符串拷贝（x1 必须是 std::string 引用）、
            // `+0x2c` 是 `bl 0x908268`（工厂）、`+0x34` 是 `str x0,[x19,#0xd0]`（落点）。
            .partner_ability_attach = 0x1314030,
            // ── 彩蛋弹窗那一族（全部取自同一份取证 .so）──
            // `0x11ED300`：头 8 条 = `sub sp,sp,#0x140` / `stp x29,x30,[sp,#0xe0]` /
            // `stp x28,x27,[sp,#0xf0]` / `stp x26,x25,[sp,#0x100]` / `stp x24,x23,[sp,#0x110]` /
            // `stp x22,x21,[sp,#0x120]` / `stp x20,x19,[sp,#0x130]` / `add x29,sp,#0xe0`
            // ⇒ `ff0305d1 fd7b0ea9 fc6f0fa9 fa6710a9 f85f11a9 f65712a9 f44f13a9 fd830391`。
            .dialog_helper = 0x11ED300,
            // `0xD2B370`：头 4 条 = `stp x29,x30,[sp,#-0x20]!` / `str x20,[sp,#0x10]` /
            // `mov x29,sp` / `adrp x20,...` ⇒ `fd7bbea9 f44f01a9 fd030091 d47400b0`。
            .dialog_director = 0xD2B370,
            // CbObj 那张虚表（`.data.rel.ro`，9 个函数槽 + 0x10）。
            .dialog_cb_vtable = 0x1A922B0,
            // `+0x18` 原地克隆：`adrp x8,0x1a92000` / `add x8,x8,#0x2b0` / `str x8,[x1]` / `ret`
            // ⇒ `a86d0090 08c10a91 280000f9 c0035fd6`。
            .dialog_cb_clone = 0xCDE3A0,
            // `+0x30` 调用槽：`ldr x0,[x1]` / `b 0xFCA890` ⇒ `200040f9 f1df0314`
            // （imm26 = 0x3dff1 ⇒ 0xed28cc + 0xf7fc4 = 0xfca890 = 关掉这个对话框）。
            .dialog_cb_invoke = 0xED28C8,
            // `+0x00` 析构：一条 `ret` ⇒ `c0035fd6`。
            .dialog_cb_dtor = 0x1432B7C,
            // 对话框对象自己的虚表（工厂写进 `+0x00` 的那一张）。
            .dialog_layer_vtable = 0x1AF1650,
        },
        // 自制技能那一族。四个值都来自取证那份 `libcocos2dcpp.so`
        // （sha256 143e1c8bd6683a93ac02f895f500b3ff2a1143a528f1dab56788fa655d3cbb23）：
        //   `lifebar_init` = 血条装配函数入口，头 16 字节逐字节核过
        //     `ff 03 03 d1 | e8 43 00 fd | fd fb 08 a9 | f7 4f 00 f9`
        //     = `sub sp,sp,#0xc0` / `str d8,[sp,#0x80]` / `stp x29,x30,[sp,#0x88]` / `str x23,[sp,#0x98]`
        //     序言是 `sub sp` + **标量** `str d8`（不是 SIMD 预索引写）⇒ 蹦床可安全重定位，
        //     与 `scene_frame`/`top_bar_init` 同口径（真机崩过两次的那两种序言不是这一种）。
        //   `character_ability_typeinfo` / `lifebar_state_vptr` / `ability_base_vptr` 是
        //     **运行时值**：文件里那几格是 0，值来自 `R_AARCH64_RELATIVE` 重定位
        //     （`tools/ghidra/elfutil.py` 的 `load_relocs()`），逐条对过 ——
        //     typeinfo `0x1ab2448` 的名字串 `16CharacterAbility` 在文件 `0x42baa7`，
        //     `_ZTV12LifeBarState` 表头 `0x1b0b4d8`（对象 vptr = +0x10），
        //     `_ZTV16CharacterAbility` 表头 `0x1aff4f8`（对象 vptr = +0x10）。
        .ability = {
            .lifebar_init = 0x970574,
            .character_ability_typeinfo = 0x1AB2448,
            .lifebar_state_vptr = 0x1B0B4E8,
            .ability_base_vptr = 0x1AFF508,
            // r46 新增的两处（头 16 字节逐条取自 `D:/arc-work/re/libcocos2dcpp.so`，
            // 与上面那一份同一个 sha256）：
            //   `0x17f94d8` = `sub sp,sp,#0x140` / `str d8,[sp,#0xd0]` / `stp x29,x30,[sp,#0xe0]`
            //                  / `stp x28,x27,[sp,#0xf0]`（标量 `str d8` ⇒ 蹦床可重定位）；
            //   `0xa80f94`  = `sub sp,sp,#0x150` / `stp x29,x30,[sp,#0xf0]` / `stp x28,x27,[sp,#0x100]`
            //                  / `stp x26,x25,[sp,#0x110]`（开头没有 SIMD 写）。
            // 别的 profile 一律留 0 ⇒ 那两处钩子不装，只少一张对的贴图、拦不住人，其余照旧。
            .hpbar_init = 0x17f94d8,
            .play_session_init = 0xa80f94,
        },
        .capabilities = {.autoplay = true,
                         .network = true,
                         .custom_charts = true,
                         .partner_gate = true,
                         .custom_ability = true},
    },
    {
        .id = GameVersionId::k7001c,
        .version_name = "7.0.1c",
        .version_probe = {
            .app_version_string = 0x1BAA8C8,
        },
        .autoplay = {
            .gameplay_process_logic_notes = 0xFFC84C,
            .gameplay_try_tap_judgement_for_touch = 0x15D28B0,
            .score_state_apply_judgement = 0x140CFF4,
            .score_state_apply_miss = 0x11306E0,
            .show_judgement_effect_at_note = 0xAC4794,
            .note_effect_on_miss = 0x8372E0,
            .note_effect_on_judgement = 0x19AE168,
            .logic_color_accepts_touch = 0x886444,
            .patch_process_logic_notes_add64_a = 0xFFCD34,
            .patch_process_logic_notes_add64_b = 0xFFCDEC,
            .patch_process_logic_notes_addc8 = 0xFFCE3C,
            .typeinfo_logic_hold_note = 0x1AA4C68,
            .typeinfo_logic_arc_note = 0x1B0DAC8,
        },
        .network = {
            .httpclient_process_request = 0x10FC860,
            .curl_easy_setopt = 0x1A09024,
        },
        .ssl_pins = {},
        .custom_charts = {
            .songlist_parser = 0xC8B1D0,
            .songlist_asset_loader_caller = 0xE22208,
            .asset_bundle_loader = 0x17BBBD8,
            .songlist_digest_size_guard = 0x17BC004,
            .songlist_digest_compare_guard = 0x17BC020,
            .songlist_difficulty_filter = 0x18AEFBC,
            .difficulty_availability = 0x1638058,
            .song_unlock_mask_check = 0x11A0070,
            .content_availability = 0x19A7194,
            .play_launcher = 0x18233EC,
            .chart_path = 0x1937B3C,
            .song_registry_global = 0x1BAEB28,
            .find_song_by_id = 0xE4B5F8,
            .expected_songlist_loader_call = 0x9430485F,
            .scenecontrol_gate_getter = 0x11A57A8,
        },
        .capabilities = {.autoplay = true, .network = true, .custom_charts = true},
    },
    {
        .id = GameVersionId::k70255c,
        .version_name = "7.0.255c",
        .version_probe = {
            .app_version_string = 0x1BDFF80,
        },
        .autoplay = {
            .gameplay_process_logic_notes = 0x127D830,
            .gameplay_try_tap_judgement_for_touch = 0x14B7010,
            .score_state_apply_judgement = 0xB4DB58,
            .score_state_apply_miss = 0xE19784,
            .show_judgement_effect_at_note = 0xEED33C,
            .note_effect_on_miss = 0x12E3B28,
            .note_effect_on_judgement = 0x13511A0,
            .logic_color_accepts_touch = 0x16DA304,
            .patch_process_logic_notes_add64_a = 0x127DD18,
            .patch_process_logic_notes_add64_b = 0x127DDD0,
            .patch_process_logic_notes_addc8 = 0x127DE20,
            .typeinfo_logic_hold_note = 0x1AAAB10,
            .typeinfo_logic_arc_note = 0x1ACC9F0,
        },
        .network = {
            .httpclient_process_request = 0x13D6630,
            .curl_easy_setopt = 0xD2F7D8,
        },
        .ssl_pins = {},
        .custom_charts = {
            .songlist_parser = 0x19398D8,
            .songlist_asset_loader_caller = 0xD27880,
            .asset_bundle_loader = 0x13DAFD0,
            .songlist_digest_size_guard = 0x13DB3FC,
            .songlist_digest_compare_guard = 0x13DB418,
            .songlist_difficulty_filter = 0x126F07C,
            .difficulty_availability = 0x150560C,
            .song_unlock_mask_check = 0x115DE64,
            .content_availability = 0x13360A4,
            .play_launcher = 0xD2A368,
            .chart_path = 0x903168,
            .song_registry_global = 0x1BE7028,
            .find_song_by_id = 0x19E8F54,
            .expected_songlist_loader_call = 0x9434D331,
            .scenecontrol_gate_getter = 0x17B0140,
        },
        .capabilities = {.autoplay = true, .network = true, .custom_charts = true},
    },
    {
        .id = GameVersionId::k70260c,
        .version_name = "7.0.260c",
        .version_probe = {
            .app_version_string = 0x1BE5F68,
        },
        .autoplay = {
            .gameplay_process_logic_notes = 0x188BA60,
            .gameplay_try_tap_judgement_for_touch = 0x10AC6C4,
            .score_state_apply_judgement = 0x156EBA8,
            .score_state_apply_miss = 0x1727198,
            .show_judgement_effect_at_note = 0xF63130,
            .note_effect_on_miss = 0x16F2CB4,
            .note_effect_on_judgement = 0x9A1B4C,
            .logic_color_accepts_touch = 0x1424BB0,
            .patch_process_logic_notes_add64_a = 0x188BF48,
            .patch_process_logic_notes_add64_b = 0x188C000,
            .patch_process_logic_notes_addc8 = 0x188C050,
            .typeinfo_logic_hold_note = 0x1B61FA8,
            .typeinfo_logic_arc_note = 0x1ADC2C8,
        },
        .network = {
            .httpclient_process_request = 0xEA1BB4,
            .curl_easy_setopt = 0xE1D294,
        },
        .ssl_pins = {},
        .custom_charts = {
            .songlist_parser = 0x9C3A70,
            .songlist_asset_loader_caller = 0x165A204,
            .asset_bundle_loader = 0x17BAEC0,
            .songlist_digest_size_guard = 0x17BB2EC,
            .songlist_digest_compare_guard = 0x17BB308,
            .songlist_difficulty_filter = 0xB233C4,
            .difficulty_availability = 0x1994504,
            .song_unlock_mask_check = 0x8DB778,
            .content_availability = 0x1A45494,
            .play_launcher = 0x19282C4,
            .chart_path = 0x1520354,
            .song_registry_global = 0x1BE0DD0,
            .find_song_by_id = 0x8C606C,
            .expected_songlist_loader_call = 0x941020B4,
            .scenecontrol_gate_getter = 0x83DDAC,
        },
        .capabilities = {.autoplay = true, .network = true, .custom_charts = true},
        // 这个版本没有我们的二进制可核（手上唯一那份是宿主 7.0.1f 的 143e1c8b…），
        // 跳板表一律不取证 ⇒ partner_gate 保持 false ⇒ 装到 7.0.260c 上时一个字节
        // 都不写，名册也不会被交付合并版（闸门与交付必须同时成立，见下方注释）。
    },
}};

consteval bool GameProfilesCoverKnownVersions() {
    for (const GameVersionId version : magic_enum::enum_values<GameVersionId>()) {
        // count_if returns a signed difference type, so the expected count must
        // be signed too or -Wsign-compare rejects the comparison.
        const auto matches = std::ranges::count_if(
            kSupportedGameProfiles, [version](const auto &profile) { return profile.id == version; });
        if (matches != (version == GameVersionId::kUnknown ? 0 : 1)) return false;
    }
    return true;
}

static_assert(GameProfilesCoverKnownVersions(),
              "each known game version must have exactly one profile");

// Either pointer may legitimately be null: an unread version string, or a
// profile that carries no name. Building a string_view from nullptr is UB, so
// the pointers are checked before being viewed; the comparison itself is then
// a plain value compare rather than a byte scan.
inline bool GameVersionMatches(const char *actual, const char *expected) {
    return actual && expected && std::string_view(actual) == std::string_view(expected);
}

inline const GameProfile *FindGameProfileByVersionString(const char *version) {
    const auto it = std::ranges::find_if(kSupportedGameProfiles, [version](const auto &profile) {
        return GameVersionMatches(version, profile.version_name);
    });
    return it != kSupportedGameProfiles.end() ? &(*it) : nullptr;
}

} // namespace arc_helper::cfg
