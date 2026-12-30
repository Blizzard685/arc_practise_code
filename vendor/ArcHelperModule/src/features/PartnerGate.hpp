#pragma once

#include <atomic>
#include <mutex>
#include <string>

#include "config/PartnerConfig.h"
#include "features/Feature.hpp"
#include "game/GameProfile.hpp"
#include "manager/NetworkManager.hpp"

namespace arc_helper {

// 「接一条检测函数」：选中目标角色 ⇒ 自动播放开；选中别的 ⇒ 关回去。
//
// 观测点两条，都**不改引擎的一个字节**：
//   ① 既有的 NetworkManager 处理器链（本类不新增钩子，只登记处理器）：
//      * 请求：`user/me/setting/favorite_character` 的请求体 `value=<id>`
//        —— 这就是游戏自己在"用户选了谁"那一刻发出的写入（静态发出点 `0xc9a160`，
//        体 = `"value=" + std::to_string(id)`；另一处 `0x8c1a88` 内联 `value=-1`）；
//      * 响应：同一 URL 回复体里的 `"value":<id>` / `"favorite_character":<id>`
//        —— 登录、同步时服务器把"当前选中搭档"读回来。
//   ② 离线那条（round25r 新增，只在取证过的版本装）：引擎换选中搭档时先写自己的
//      "当前选中"那一格，再**尾跳**进 `profile.partners.partner_select_notify` 通知观察者，
//      id 直接是入口的 w1。平板这几轮真机日志里①一次都没跑过 —— 因为那条请求只在
//      登录/同步时发；离线点完角色，只有②会动。为什么只对 `partner_select_record_lr`
//      那一个返回地址动手、其余三个引用点为什么必须放过，逐条取证写在
//      `game/GameProfile.hpp` 那两个字段上。
//
// 没有"引擎读到我们的角色图 = 选中了"这条兜底：平板实测 3/3 次开机都在名册读取
// 之前先读到立绘（选曲界面预取当前搭档之外的图），把它当选中信号会误开自动播放。
class PartnerGate : public Feature {
public:
    static PartnerGate &Instance();

    void Install(const cfg::GameProfile &profile);

    // ── 切语言那一刻的收尾入口（round43）──────────────────────────────────────────
    // 切语言不经过任何"点格子"的钩子，所以语言锁收尾必须由外面推一把：`CustomPartners` 在
    // 「语言真的切了、名单同步完」那一刻调这个。它用**最近一次见过的那个面板对象**（见
    // `RememberPanel`）去跑 `MaybeKickLanguageLockedSelection`；那个对象要是已经不在了，
    // 下面那几道判据一道都不会过 ⇒ 一个字节都不碰。
    static void KickOnLanguageChange(const char *reason);

    // 记下"最近一次见过的选人页面板对象"。三个入口都会路过它：装配函数、格子点击、选中通知。
    static void RememberPanel(uintptr_t panel);

private:
    PartnerGate();

    static bool HandleNetworkRequest(NetworkManager::HandlerArgs &args);
    // 引擎的"选中通知"入口形状：`(观察者宿主, 搭档 id)`。挂在入口只读 x30 与 w1，
    // 一个指针都不解。
    static void HandleSelectNotify(void *observer_holder, int partner_id);
    void ApplyObservedId(int partner_id, const char *source);
    void InstallSelectNotifyHook(const cfg::GameProfile &profile);

    // 缺陷 a 的**只读探针**：选人页那一格被点下去时，引擎走的到底是哪条路。
    // 上面那条 notify 钩子只能证明"`0x16045fc` 跑过"（它全库 9 个调用方，含开机重放、
    // 结算回填），而 `0x81c1cc` 那条"点的不是当前选中"的臂静态上**不看解锁向量** ⇒
    // "锁住了所以选不了"这个解释已经被真机否掉两次。这一层记的是"这一格有没有派发"，
    // 一个寄存器都不改，判完就走。
    static void HandleCellTap(void *page, void *cell_slot);
    void InstallCellTapProbe(const cfg::GameProfile &profile);

    // 缺陷 b 的**只读探针**：技能文案那一层到底进来的是什么、出去的是什么。
    // r35 那一版挂的是 `0x1171F04`，事后复算证明它是**结算界面**那条碎片/等级带
    // （`evidence/round23/技能分派表.md` 里记的错标已改到 `GameProfile.hpp` 那条字段注释），
    // 而"问这一号要描述"真正走的是能力对象虚表 `[vptr+0x50]` → 实现体把 obj+0x20 那串
    // `skill_id` 递进 `0x13E0C04`。这一层能一次答完三件事，而这三件事的修法各不相同：
    //   ① 进来的那一串是空 ⇒ 名册里 `skill.id` 留空，按 `0x13e0d6c` 就是写空串（我们的
    //      98/102/103/104/106 属于这一类，要修得**给句子**，不能替他编）；
    //   ② 进来的是官方那批名字却仍出去空 ⇒ 看 flag：`0x13e0c94` 那三条要求 `flag==0`，
    //      调用方递 1 就一律落空（`0xb101c4` 那条 `cmp w0,#0x64` 就是嫌疑来路）；
    //   ③ 屏幕上那一格是**一个短横**（`-`）而不是空白 ⇒ 能力对象整个没建起来
    //      （`0xb6787c` 那条臂写的就是一横，压根不会走到这一层 ⇒ 日志里一行都没有）；
    //      空白 ⇒ 走到这一层了，看①②。两种修法完全不同，而这一层是唯一分得清的地方。
    // C++ 侧签名与引擎一致：`std::string f(const std::string &skill_id, int flag)`
    // （x8 = 隐藏返回缓冲 ⇒ 与显示名钩子同一种 sret 形状，返回值原样交回，一个字节不改）。
    static std::string HandleSkillText(const std::string &skill_id, int flag);
    void InstallSkillTextProbe(const cfg::GameProfile &profile);

    // ── 缺陷 b 的**修法**（#137）：描述那一格由我们自己给句子 ────────────────────────
    // 为什么挂这一处而不是文案链：`0x13E0C04` 只收到一串 `skill_id`，拿不到"是哪一号在问"，
    // 而我们自造的句子必须只对**我们的号**生效（官方那 99 号那一格是引擎自己从 `.mo` 取的，
    // 一个字节都不能动）。装配函数 `0xB67398` 的 `x0` 就是那个界面对象，从它身上
    // `+0x310` 取"当前选中"记录、记录 `+0xc` 取 id ⇒ 这里第一次能同时知道**谁在问**和
    // **那一格在哪**（`[ui+0x508]` 那个 label）。
    // 做什么：**先让原函数照常跑完**（引擎自己那一横/那一句照常写），然后只有当这一号在
    // `kEmbeddedSkillTexts` 里时，用引擎自己的 `ui::Text::setString`（`0x16F6E90`，真机确认
    // 可见的那条非虚入口；见 `SettingsPage.cpp` 里 `UiTextSetString`）把那一格改成我们那句。
    // 不在表里 ⇒ 一个字节都不覆盖。签名按取证形状 `void f(void *this)`（调用方
    // `0x13a69c4` 之后立刻自己又读 `[x20+0x310]+0xc`，没用返回值 ⇒ 返回值不作数）。
    static void HandleSkillDescUi(void *ui);
    void InstallSkillDescOverride(const cfg::GameProfile &profile);

    // 覆盖那一格的**动作本体**，从 `ui`（= 那个界面对象，`+0x310` 是当前选中记录、`+0x508` 是
    // 那一格）取号、取节点、写句子。两个调用方共用它：装配函数 `0xB67398` 的事后，以及
    // 格子点击 `0x81C0D8` 的事后 —— 真机 r38 证明后者才是"换选中"那一条路（15 次点击只响 1 次
    // 的是前者），所以这一份要从两个入口都能进来。
    static void ApplySkillDescOverride(uintptr_t ui);

    // ── 语言锁的收尾（#138）：语言切完之后当前选中还停在一个被语言锁扣下的号上 ────────
    // 现象：英文下选中 104（claude）→ 切回中文 → 解锁名单把 104 摘了、点击也被拦了，可
    // 「当前选中」那一格还是 104，玩家看到的仍然是 claude。
    // 做什么：`panel` 身上 `+0x310` 那条记录若此刻被语言锁扣下，就用引擎自己那条记录点
    // `profile.partners.partner_set_current`（`0x77889C`）把选中换成另一条记录 —— 那是引擎
    // 换选中时走的同一条路，一个字节都不改。找不到可用的替代记录、或那一格入口指纹对不上，
    // 就什么都不做（宁可停在 claude，也不去调一个没核过的地址）。
    static void MaybeKickLanguageLockedSelection(uintptr_t panel);
    void InstallSetCurrentCheck(const cfg::GameProfile &profile);

    // ── 语言锁的彩蛋（#138 的另一半）：用引擎自己的对话框弹一句「地区不支持」──────────
    // 触发点与上面那条收尾**同一个**（「当前选中」那一格此刻被语言锁扣下），顺序按需求方
    // 的原话：先弹窗，再切选中。
    // 做什么：调引擎那个 285 个调用方都在用的对话框助手 `0x11ED300`（它自己从
    // `layouts/dialog/ErrorDialog.csb` 建节点、写文案、按换行数算 y_offset），再照引擎自己
    // 「造完就显示」那 77 处的同一套三步把它挂上去：`Director::getInstance()` ⇒
    // `_runningScene` ⇒ `addChild`（虚槽 `+0x1E8`）⇒ `show`（虚槽 `+0x628`）。
    // 「确定」按钮的回调**复用引擎自己那张虚表**（`dialog_cb_vtable`），因为它的调用槽
    // 干的事正是「关掉这个对话框」；空回调会抛 `std::bad_function_call`，所以不能递零。
    // 每次进程只弹**一次**（`g_region_dialog_shown`）：彩蛋是玩笑，不该刷屏；而且万一
    // 切选中没成功，这一颗也保证不会每次点格子都弹一遍。
    // 返回 true = 真的弹出来了；false = 这一版没核过 / 没有运行中的场景 / 助手返回空。
    static bool ShowRegionDialog();
    void InstallRegionDialogCheck(const cfg::GameProfile &profile);

    // 上面那一格（`0x1171F04`）现在**只作为缺陷 c 的探针留着**：r36 复算确认它是结算界面那条
    // 碎片/等级带的装配函数（调用方 `0x7aeff8` 在 `0x7ae7a0` 体内，literals 是
    // `fragment_label`/`level_value`/`result_stats_bg_easy.png`），与选人页的描述无关。
    // 引擎给那一行挑到的记录里那颗能力对象在不在，静态链已经闭到一处
    // （`模块+0x1171f6c ldr x22,[x8,#0xd0]` ⇒ `0x117212c cbz x22` ⇒ `0x1172210` 写**空串**）。
    // r35 真机它**一行都没打**，而他报的是"打完一首歌结算卡住" ⇒ 这条负证据留着有用：
    // 下一趟若还是零行，就说明结算那一段**根本没跑到**这条函数，卡点在它上游。
    // 同样一个寄存器都不改，判完就走。
    static void HandleDetailPanel(void *row, int partner_id);
    void InstallDetailPanelProbe(const cfg::GameProfile &profile);

    bool installed_ = false;
    // 只有"我们亲手指令开过"自动播放，才有资格把它关回去：
    // 练习面板上手动开的开关，我们绝不抢。
    std::mutex state_mutex_;
    bool gate_forced_on_ = false;

    AH_CFG(enabled, true);
    // 这一颗现在只是**退路**：名册里只要有任何一号标了 `autoplay`（#136 的
    // `kEmbeddedAbilities`），触发就完全按那张表走，这一格不看；表里一条没标
    // （老的单角色 manifest、或想临时手动指定一只）才回到这里。
    // 为什么这么排：需求方要的是"装上就有效果"，多只角色各带各的能力，配置里那一颗
    // 单 id 装不下（大肥鱼与「大！肥鱼」都要自动打，就是两颗）。
    AH_CFG(target_id, 98, 0, cfg::partners::kMaximumPartnerId);
    // 退路：`allow_select_notify=false` ⇒ 这条钩子一个都不装，回到①单独起作用的样子
    // （= round25q 及之前的行为）。默认开：需求方的口径是"傻瓜式，装上就有效果"。
    AH_CFG(allow_select_notify, true);
    // 退路二：`probe_cell_tap=false` ⇒ 那一格不挂钩（少一处 inline hook，其余一切照旧）。
    // 默认开：这是缺陷 a 唯一的**现场**证据来源，装了不需要需求方做任何额外操作。
    AH_CFG(probe_cell_tap, true);
    // 修法：`enforce_language_lock_at_tap=false` ⇒ 点格子那一处只观测、不拦（回到 r38 之前
    // "锁只在开机给名单赋值那一次算"的样子）。默认开。
    // 为什么要挂在**点下去**这一处：真机 r38 那趟 `解锁名单钩子活动量` 报的是「注入 1 次 ｜
    // 语言锁扣下 0 次」，而需求方在同一进程里切过语言 —— 名单一辈子只赋一次值，切语言不会
    // 重算；静态那边也核过，点选那条路（`0x81c1f4 bl 0x16045fc`）压根不查解锁向量，
    // 所以"把这一号摘出名单"并不等于"选不了"。只有这一处是每次点击都跑、且语言是现读的。
    AH_CFG(enforce_language_lock_at_tap, true);
    // 退路三：`probe_detail_panel=false` ⇒ 结算那一处不挂钩（缺陷 c 少一条"走到没走到"的负证据）。
    // 默认开：与上面那条同一个口径 —— 装了就不需要需求方做任何额外操作。
    AH_CFG(probe_detail_panel, true);
    // 退路四：`probe_skill_text=false` ⇒ 文案分派器那一处不挂钩（缺陷 b 回到只有名册读数）。
    // 默认开：这一层是"描述为什么空"的唯一**现场**判据，而三种答案要的是三种修法；
    // 装了不要求需求方做任何额外操作 —— 走到选人页翻几个角色就有读数。
    AH_CFG(probe_skill_text, true);
    // 修法总闸：`allow_skill_text_override=false` ⇒ 描述那一格**只观测不覆盖**（回到 r36
    // 只有探针读数的样子；探针那颗 `probe_skill_text` 与这一颗各管各的，关掉这颗不影响读数）。
    // 默认开：需求方的口径是"装上就该看到技能描述"，而这一格静态上只能由我们写 ——
    // 引擎那 99 把键里没有"自动播放 / 融合血条 / 困难 + FAR 不回血"任何一把。
    AH_CFG(allow_skill_text_override, true);
    // 语言锁收尾的总闸：`allow_language_lock_kick=false` ⇒ 语言切完之后选中照旧停在被锁的
    // 那一号上（= r41 及之前的行为），其余一切不变。默认开。
    AH_CFG(allow_language_lock_kick, true);

    // 彩蛋弹窗的总闸：`allow_region_dialog=false` ⇒ 只切选中、不弹窗（= 这一版之前的行为）。
    // 默认开：需求方要的就是这个彩蛋。
    AH_CFG(allow_region_dialog, true);

    // 引擎「换当前选中」那个记录点的绝对地址；0 = 这一版没取到 / 入口指纹对不上 ⇒ 不切。
    uintptr_t set_current_va_ = 0;

    // 彩蛋弹窗那几格的绝对地址；全 0 = 这一版没取到 / 指纹或虚表对不上 ⇒ 不弹窗。
    // `dialog_helper_va_` 与 `dialog_director_va_` 是代码入口，`dialog_cb_vtable_va_` 是那张
    // 虚表在内存里的地址（已按重定位后的绝对地址核过三格）。
    uintptr_t dialog_helper_va_ = 0;
    uintptr_t dialog_director_va_ = 0;
    uintptr_t dialog_cb_vtable_va_ = 0;
    uintptr_t dialog_layer_vtable_va_ = 0;
};

} // namespace arc_helper
