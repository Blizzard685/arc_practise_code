#pragma once

// B3-UI · 在游戏里插入**原生 UI 节点**（本轮的"地基能力"）。
//
// ## 这一步要回答什么
//
// 需求方口径（2026-10-05）：B3 本轮最重要的是"**知道如何插入原生 UI 对话框**"。
// 所以这里先做**最小可见成果**：在游戏画面里显示出我们自己的节点（先是一行文本），
// 验证"节点工厂 + 挂载"这条路走得通；能显示了，再谈面板/按钮/滑块。
//
// ## 用到的引擎地址（全部经 FDE + objdump 双证，见 计划B3-运行时练习模式.md §7.2b）
//
// | 用途 | 地址 | 说明 |
// |---|---|---|
// | `ui::Text::create(text, fontName, fontSize)` | `0x18258C0` | x0=`&std::string text`、x1=`&std::string font`、s0=fontSize、返回 `Text*` |
// | `Node::addChild(Node*)` | 虚槽 `+0x1E8` | 挂在任意节点下 |
// | `Node::setPosition(Vec2)` | 虚槽 `+0x98` | 摆放 |
// | `PauseLayer::init` | `0xAB60F8` | 体内 `bl CSLoader::createNode("layouts/ingame/PauseOverlay.csb")` 建根节点并存进 `this+0x2F0` |
//
// ## 为什么先挂"暂停菜单"而不是"常驻场景"
//
// 子 agent B 的结论：`PauseLayer::init` **没有任何直接调用者**，只能被虚调用到达，
// 且全库找不到 `PauseLayer` 的构造函数 ⇒ **"暂停菜单到底走不走这条路"必须先验证**。
// 而 hook 它同时能满足两件事：① 验证它是否被调用（只读探针）；② 一旦被调用，
// `this+0x2F0` 就是一个真实的 CSB 根节点，往它上面 `addChild` 即可看到我们的东西。
//
// 若真机上发现它**从不被调用**，再退回"挂到 GameScene 帧处理拿到的场景节点"
// （`0xA0AB4C`，签名已验证唯一，尚未接线）。

#include <cstdint>
#include <string>

#include "features/Feature.hpp"
#include "game/GameProfile.hpp"

namespace arc_helper {

class B3Dialog : public Feature {
public:
    static B3Dialog &Instance();

    void Install(const cfg::GameProfile &profile);

    // 显示/隐藏我们插入的那行文本（面板将来用按钮调它）。
    void SetVisible(bool visible);
    bool Visible() const { return visible_; }

    // 已经成功插进节点树了吗（= 真机验证 UI 能力可用）。
    bool Attached() const { return attached_; }

    // 分层实测：钩子只记日志、不创建/插入节点（见 `top_bar_log_only` 配置）。
    bool TopBarLogOnly() const { return top_bar_log_only_; }

    // 要加载的现成布局路径（`csb_path` 配置的只读访问）。空串 = 不走 CSLoader 路线。
    const std::string &CsbPath() const { return csb_path_; }

    // 按钮位置 / 尺寸 / 文字的只读访问（自由函数里用）。
    double ButtonX() const { return button_x_; }
    double ButtonY() const { return button_y_; }
    double ButtonW() const { return button_w_; }
    double ButtonH() const { return button_h_; }
    const std::string &ButtonLabel() const { return button_label_; }
    const std::string &ButtonFont() const { return button_font_; }
    double ButtonFontSize() const { return button_font_size_; }
    const std::string &ButtonTexNormal() const { return button_tex_normal_; }
    const std::string &ButtonTexPressed() const { return button_tex_pressed_; }
    const std::string &LabelNodeName() const { return label_node_name_; }
    // 是否在插入前把整棵节点树转储到日志（排查"可见 UI 挂在哪"用，默认开）。
    bool DumpTree() const { return dump_tree_; }

    // 设置要显示的内容（倍率等）；下一帧刷新到节点上。
    void SetText(std::string text);

    // 探针读数（供日志/面板）：暂停菜单 init 被调用了几次。
    uint64_t PauseInitCalls() const { return pause_init_calls_; }

    // 按钮被点击时调用（由触摸回调 thunk 进入）。
    void OnButtonClicked();

    // 由 hook 调用：记一次"暂停菜单 init 被调用"（探针用）。
    void NotePauseInit() { ++pause_init_calls_; }

    // ★★ 零钩子路线（当前主路径）：从 `Director` 单例（全局 `0x1BC4478` + 对象 `+0x140`）
    // 读"当前运行的场景"，把我们的节点挂上去。**全程内存安全检查**：读不到、
    // 不像活对象、或取不到 `addChild`，就什么都不做。
    void AttachToCurrentScene();

    // 由 `GameScene` 帧钩子调用：把我们的节点挂到场景上。
    // **全程内存安全检查**：不像活对象、或取不到 addChild，就什么都不做（绝不猜偏移）。
    void AttachToScene(uintptr_t scene);

    // ★ 主入口：由**模块已有的**每帧钩子（Autoplay 的 `gameplay_processLogicNotes`）调用。
    // 传进来的是 `Gameplay*`。行为：
    //   · `probe_in_existing_hook`（默认开）⇒ **只读**扫描 `Gameplay` 里"像节点"的字段偏移，
    //     逐个验证（可读 + 首指针指向引擎代码段 + 能取到 `addChild` / `getChildByName`），
    //     把**验证通过**的偏移打日志。**不改任何游戏内存**。
    //   · `insert_node`（默认关）⇒ 在已验证的偏移上真正挂我们的节点。
    // 只做一次（第一帧），失败也置位，避免刷日志。
    // UI 触发点：由**模块已有的、在主菜单/选曲就会跑的 GL 线程钩子**调用
    // （当前是 songlist_difficulty_filter）。首次触发时把我们的节点插进当前场景。
    // ★ 需求方要求：练习按钮是主菜单的东西，与打歌无关 ⇒ 触发点不得依赖打歌。
    void OnUiTick();

private:
    B3Dialog();

    bool installed_ = false;
    bool visible_ = false;
    bool attached_ = false;
    uint64_t pause_init_calls_ = 0;
    // 探查只做一次；失败也置位，避免每帧重试刷日志。
    bool probe_done_ = false;
    // 按钮被点击的次数（验证点击链路用）。
    uint64_t button_clicks_ = 0;
    // 插入尝试计数（失败要能重试：启动早期 _runningScene 还是 0）。
    size_t ui_tick_attempts_ = 0;

    AH_CFG(enabled, false, [](bool) { return true; });   // 默认关：先别动玩家的游戏

    // ⚠️ **实验开关，默认关**：hook `PauseLayer::init` 当挂载点。
    //
    // **真机实测已否决这个做法**（2026-10-05，两次 tombstone 同栈）：
    // 那个函数入口是 `stp d9, d8, [sp, #-0x70]!`（SIMD 预索引写），ShadowHook 的蹦床
    // 重定位它之后，函数体内的 `str x0,[x20,#0x2F0]`（存 CSB 根节点）会崩
    // （`#00 pc 0xab61b4 / #01 pc 0xab6178`，fault addr 是 0x300 / 被截断的 32 位值）。
    // 换歌也照样崩 ⇒ 与曲子无关，是这个钩子本身的问题。
    AH_CFG(hook_pause_layer_init, false, [](bool) { return true; });

    // ⚠️ **实验开关，默认关**：hook `GameScene` 帧入口当挂载点。
    //
    // 也**真机实测否决**（2026-10-05 12:06 tombstone_03）：
    // `Cause: trying to execute non-executable memory`、`#00 pc 0x13628 [anon:.bss]`
    // ⇒ 有函数指针落进了模块自己的数据段。这条钩子只在"进歌"后才触发，
    // 与"进歌即崩"的现象吻合。
    //
    // ★ 结论（本轮最重要的教训）：
    // **不要为了做 UI 再去新增 inline hook 点**。模块里已经有一批稳定运行的钩子
    // （曲库解析、难度筛选、资产读取、FMOD loadBGM、`gameplay_processLogicNotes`），
    // UI 应该**借用它们**拿对象，而不是新开一个蹦床去赌。
    AH_CFG(hook_scene_frame, false, [](bool) { return true; });

    // ★ 真正的做法开关（默认**只读**）：在模块**已有**的每帧钩子
    // （Autoplay 的 `gameplay_processLogicNotes`）里，从 `Gameplay*` **只读扫描**
    // 出"像节点树"的字段偏移并打日志。
    //
    // 只读 = 不改任何游戏内存；扫出来的偏移要人工确认（能取到 `addChild`、
    // 且给它的父节点 `getChildByName` 能返回真节点）之后，才允许真正插入节点。
    // 这一步的目的：把"猜偏移"换成"**实测出来的偏移**"。
    AH_CFG(probe_in_existing_hook, false, [](bool) { return true; });

    // ⚠️ 真插入开关：只有在上面的只读扫描**确认过偏移**之后才准打开。
    // 打开后会在已有的每帧钩子里，往扫描到的父节点上挂我们的文本节点。
    AH_CFG(insert_node, false, [](bool) { return true; });

    // 要加载的现成布局路径。空串 = 不用 CSLoader 路线（只走 ui::Text 兜底）。
    // `layouts/dialog/Dialog.csb` 是引擎的通用对话框框架（内含 base/title/button1..4
    // /button1text/button2text/Okay/Cancel 等命名节点），里面的 Text 由**引擎自己**创建，
    // 因此**完全绕开字体逻辑** —— 这是我们踩崩之后的首选路线。
    AH_CFG(csb_path, std::string("layouts/dialog/Dialog.csb"),
           [](const std::string &) { return true; });

    // ★ 按钮在 cocos 设计坐标里的位置与尺寸（**可配置 ⇒ 改完只需重启应用，不用重编**）。
    //
    // 坐标系：cocos2d 原点在**左下**。引擎设计分辨率 1080 宽（贴图都在 `layouts/1080/`），
    // 屏幕 3200×2136 ⇒ 可见高度约 1080×2136/3200 ≈ 721 设计单位。
    // 所以"右上角、设定按钮左边"大致是 x≈900、y≈650 一带；具体值靠视觉微调。
    AH_CFG(button_x, 880.0, -2000.0, 4000.0);
    AH_CFG(button_y, 650.0, -2000.0, 4000.0);
    // 按钮尺寸（设计单位）。取小一点，像设定那样的小方块/小长条。
    AH_CFG(button_w, 150.0, 40.0, 600.0);
    AH_CFG(button_h, 60.0, 20.0, 300.0);
    // 按钮上的文字（用 `Dialog.csb` 里现成的文字节点做标签，避免自己造字体）。
    // 按钮文字；中文用 Fonts/NotoSansCJKsc-Regular.otf（引擎自带）。
    AH_CFG(button_label, std::string("\u7ec3\u4e60"), [](const std::string &) { return true; });
    AH_CFG(button_font, std::string("Fonts/NotoSansCJKsc-Regular.otf"),
           [](const std::string &) { return true; });
    AH_CFG(button_font_size, 30.0, 8.0, 120.0);
    // 按钮底图（照"设定按钮"用的那组贴图）。路径相对引擎资源根、不带 assets/。
    AH_CFG(button_tex_normal, std::string("layouts/1080/topbar/top_button_settings.png"),
           [](const std::string &) { return true; });
    AH_CFG(button_tex_pressed,
           std::string("layouts/1080/topbar/top_button_settings_pressed.png"),
           [](const std::string &) { return true; });
    // 插入前把整棵节点树转储到日志（排查"可见 UI 挂在哪 / 设定按钮的父层是谁"）。
    AH_CFG(dump_tree, true, [](bool) { return true; });
    // 从 `Dialog.csb` 里取哪个文字节点的样式做标签。
    AH_CFG(label_node_name, std::string("button1text"), [](const std::string &) { return true; });

    // ★★ 主挂载点开关（默认开）：hook 顶层栏（TopBar）构建函数。
    //
    // 这是本轮唯一"新增的钩子"，也是**游戏 UI 自己的初始化函数**（不是播放路径）。
    // 入口序言已核对：`sub sp,#0x120` + 标量 `str d8` + 若干 `stp`，**无 SIMD 预索引写**
    // ⇒ 避开 §7.9 那个让 ShadowHook 蹦床出错的形态。
    // 钩子内部：拿 `TopBar+0x2B8`（loaded CSB 根节点）→ 往它上面挂"练习"按钮。
    AH_CFG(hook_top_bar_init, true, [](bool) { return true; });

    // ★ 分层实测开关（子 agent A 的建议：纯 pass-through → 只加日志 → 只读探针 → 再加载荷）。
    // `true` = 钩子只把 `TopBar` 与根节点地址打进日志，**不创建、不插入任何节点**。
    // 用途：把"钩子/ABI 问题"与"UI 载荷问题"分开 —— 先证明钩子本身干净，再放载荷。
    AH_CFG(top_bar_log_only, true, [](bool) { return true; });
};

// 供 hook 使用的自由函数（签名 = 引擎侧 `PauseLayer::init(PauseLayerDelegate*, GameModel*, PauseLayerStyle)`）。
using PauseLayerInitFn = bool (*)(void *self, void *delegate, void *game_model, int style);
bool PauseLayerInitHook(void *self, void *delegate, void *game_model, int style);

// `GameScene` 帧入口的钩子（`x0` = `GameScene*`）。⚠️ 已实测会崩（见上面的开关注释），
// 保留签名只为编译期用。
void SceneFrameHook(uintptr_t scene, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4);

// ★ 顶层栏（TopBar）构建钩子：`x0` = `TopBar*`，`TopBar+0x2B8` 装着 loaded CSB 根节点。
// 这是 B3-UI 的**主挂载点** —— 游戏 UI 自己的初始化函数。
//
// ⚠️ **形参必须覆盖目标真正读取的入参寄存器**：ShadowHook 的 `hook_func_addr` 模式
// 不保存/恢复 `x0..x7`，漏转发哪个，原函数就读到垃圾。实测该目标在写入前读 `w1`
// （`15a6878: mov w21, w1`），所以这里按 ABI 补齐到 `x0..x7`。
void TopBarInitHook(uintptr_t top_bar, uintptr_t a1, uintptr_t a2, uintptr_t a3,
                    uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7);

} // namespace arc_helper
