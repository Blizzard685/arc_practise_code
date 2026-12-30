#pragma once

// B3-UI · 把练习面板搬进**游戏自己的"设定"对话框**里的一个新页签。
//
// 需求方口径（2026-10-05）：
//   「把我们（现有）的功能移到设定里面的新加的选项页中」
//   ⇒ 在游戏的设定对话框里新增一个页签，页签内容 = 现在的练习面板（功能必须保留），
//     不再依赖 Java 悬浮窗与 Java 全屏面板；生成逻辑仍留在 Java（经 JNI 桥调用）。
//
// ## ★★★ 本轮最重要的一条教训（闪退根因，2026-10-05）
//
// **`HookManager` 的"签名偏移"就是下钩地址，不是"附近的提示位置"。**
// `AddressResolver::ResolveBySignature` 的语义是：
//   `hint = lib_base + hint_offset`；若 `hint` 处字节 == 签名 ⇒ **直接返回 hint**。
// 所以只要把 hint 写成"函数体内某个好认的特征位置"（这是本项目**既有**的用法，
// 见 `profile.timer_update_signature_at` 的注释），钩子就会被**打在函数体中间**：
// ShadowHook 的 `backup_len=4` 搬走那一条指令、原地写跳转 ⇒ 函数**自己的栈帧布局**
// 被打乱（紧随其后的 `stp`/`add x29,sp,#N` 与入口的 `sub sp` 不再配套）
// ⇒ 真机表现：`SIGBUS BUS_ADRALN`（非对齐访问）/ `SIGSEGV`，`pc` 与 `lr` 都是垃圾值，
//   backtrace 只有 2~3 帧、`x29=0`（栈帧链已断）。
// **本项目此前两次"新增 hook 必崩"（`PauseLayer::init` / `GameScene::frame`）是同一个错**，
// 不是 ShadowHook 的锅（见 `交接文档.md` §9.7）。
//
// 本文件的正确做法：hint == 真入口，签名从**入口起**取到"全库唯一"为止
// （`SettingsLayerV2::create` 需要 **40 字节**才唯一；16 字节在全库有 9 处重复，
//  这就是当初"签名校验通过、钩子却打在体内"的原因）。
// 另加一道 `Install()` 里的**真入口自检**：解析结果 != 真入口就拒绝下钩。
//
// ## 为什么是"钩 create"而不是"找节点"
//
// 已确认事实（见 `config/CustomChartConfig.h` 里的长注释与 `计划B3` §7）：
//   · 现行设定界面由 **代码构建**，`assets/layouts/songselect/Settings.csb` 在本 build 里
//     没有路径字面量 ⇒ 是死布局，不能靠 `CSLoader` 加载；
//   · **`SettingsLayerV2` 没有 vtable** ⇒ 运行期无法用 vptr 认出它；
//   · 它唯一的入口是 `SettingsLayerV2::create`（12 个调用点）+ 唯一的 `init`。
// ⇒ 想拿到"设定打开了"这个时刻、以及内容容器节点，只能钩 `create`。
//
// ## 分层实测纪律（本项目血泪教训：不要一次上满载荷）
//
// `log_only`（默认 **true**）时：钩子只把 `create` 的返回指针、vptr、以及内容容器
// 的 `Node::_children` 树打日志，**不创建、不插入任何节点**。
// 先把"钩子本身干净 + 我们能拿到正确的容器"钉死，再打开 `insert_page` 放载荷。

#include <cstdint>
#include <string>

#include "features/Feature.hpp"
#include "game/GameProfile.hpp"

namespace arc_helper {

class SettingsPage : public Feature {
public:
    static SettingsPage &Instance();

    void Install(const cfg::GameProfile &profile);

    // ★ 防御钩：`SettingsLayerTabContent::setCurrentPage(int)`。
    //   进真函数前校验"分页圆点池"(`this+0x760`)，损坏就不调真函数
    //   ⇒ 拦掉"圆点槽里是字符串指针 ⇒ 解引用即崩"那条真机崩溃。
    static void SetCurrentPageHook(void *self, long page_index);

    // 由 `SettingsLayerV2::create` 的钩子调用：**只做诊断**（记指针 + 打一行日志）。
    // ⚠️ 不要试图从这个返回值上找内容容器：真机实证它的 `_children` 是空的
    //    （`DialogLayer` 派生对象不是普通 `Node`）。容器请用 `OnSettingsInit` 的 x1。
    void OnSettingsCreated(uintptr_t dialog, uintptr_t delegate, bool arg1, bool arg2);

    // 由 `SettingsLayerV2::init` 的钩子调用：`container` 就是 `init` 的第 2 个参数，
    // 也就是设定的**内容容器**（挂页面的父节点）。这里只量尺寸 + 首次转储子树。
    void OnSettingsInit(uintptr_t self, uintptr_t container, uintptr_t delegate);

    // 由 `init` 钩子在本栈内直接调用。
    // 现在**只做只读诊断** —— 叠加层路线已停（需求方决定全面转"原生第 4 页"）。
    void AttachToContainer(uintptr_t self, uintptr_t container);

    // ★ 原生"第 4 页"：照抄引擎自己的四步
    //   ① 真行 `SettingsLayerV2TextToggle::create`(0x11E3BE4)
    //   ② 页   `SettingsLayerTabContent::create`(0x863E68)（vector **必须非空**）
    //   ③ 挂   `0x156FD60(PageView+0x310, 页)`
    //   ④ 定   `focus(页,0,0,0)`(0xE666FC)
    // 返回"页是否已挂上"。**本批不碰页签按钮**（那是下一步，等页签 agent 的结论）。
    bool BuildNativePage(uintptr_t self);

    // 分层开关包装：`native_page` 为真时才真的建（默认关 —— 先验"页"，再验"页签"）。
    bool MaybeBuildNativePage(uintptr_t self);

    // 注：`ApplySliceRanges` / `MakeGenerateButton` 是 .cpp 匿名命名空间里的
    // **自由函数**（静态回调不能捕获 this，且它们只操作全局状态）。

    // 是否已经成功把页签挂进设定对话框（真机验证用）。
    bool Attached() const { return attached_; }
    // `create` / `init` 被调用的次数（探针）。自增点**只在钩子里**。
    uint64_t CreateCalls() const { return create_calls_; }
    uint64_t InitCalls() const { return init_calls_; }
    uint64_t &MutableCreateCalls() { return create_calls_; }
    uint64_t &MutableInitCalls() { return init_calls_; }
    // 最近一次拿到的指针（诊断用）。
    uintptr_t LastDialog() const { return last_dialog_; }
    uintptr_t LastContainer() const { return last_container_; }

private:
    SettingsPage();

    bool installed_ = false;
    bool attached_ = false;
    uint64_t create_calls_ = 0;
    uint64_t init_calls_ = 0;
    uintptr_t last_dialog_ = 0;
    uintptr_t last_self_ = 0;
    uintptr_t last_container_ = 0;
    bool dumped_once_ = false;
    // 只读诊断只打一次（叠加层路线已停，本函数现在只做诊断）。
    bool diagnosed_ = false;
    // 原生第 4 页的页对象（挂上后记下来，供后续加控件用）。
    uintptr_t g_native_page = 0;

    AH_CFG(enabled, true, [](bool) { return true; });

    // ★ 分层实测开关（**默认 false = 真的挂页面**）。
    // 排障时置 true：钩子只打日志、不插节点，用来把"钩子/ABI 问题"与"载荷问题"分开。
    AH_CFG(log_only, false, [](bool) { return true; });

    // 转储内容容器子树（深度/名字/尺寸/vptr）。默认关：这是排障用的诊断，别留在交付包里刷日志。
    AH_CFG(dump_tree, false, [](bool) { return true; });

    // ★ 是否**真的造原生第 4 页**（false = 只跑只读诊断，不创建任何对象）。
    AH_CFG(native_page, true, [](bool) { return true; });

    // ★ 是否调引擎的页签工厂 `0x15341BC` 建一个页签按钮。
    //   这两个开关必须是 true：**新装的手机没有 config.json**（ConfigManager::Load() 找不到文件
    //   就用编译期默认值），默认关 ⇒ 玩家打开游戏看不到任何练习入口。
    AH_CFG(create_tab, true, [](bool) { return true; });

    // ★ 临时开关：Practice 页签里**建哪一页**（0=光标/难度 1=切片 2=慢速+生成 3=删除）。
    //   改完需要**重启应用**（配置只在启动时读一次）。
    //   为什么是临时：最终形态应是页内多页 + 左右箭头/滑动切换，但那需要
    //   native→Java 桥把用户操作回传（桥尚未建），所以先给一个能验证 4 页的开关。
    AH_CFG(practice_page, 0, [](int v) { return v >= 0; });

    // 我们的页签在设定页签栏里的显示名（ASCII，避免额外字体依赖）。
    AH_CFG(tab_label, std::string("Practice"), [](const std::string &) { return true; });
    // 页面标题（可用中文：`Fonts/NotoSansCJKsc-Regular.otf` 已真机验证能出中文字形）。
    AH_CFG(page_title, std::string("\u7ec3\u4e60\u8bbe\u7f6e"),
           [](const std::string &) { return true; });
    AH_CFG(font_name, std::string("Fonts/NotoSansCJKsc-Regular.otf"),
           [](const std::string &) { return true; });
    AH_CFG(title_font_size, 30.0, 8.0, 96.0);
    AH_CFG(body_font_size, 24.0, 8.0, 96.0);
    AH_CFG(row_height, 56.0, 20.0, 200.0);
    AH_CFG(content_width, 900.0, 200.0, 2000.0);

    // ★ 行文案是否跟着引擎语言走（缺陷 d「变英文后 practise 页中文异常」的修法）。
    //   开（默认）⇒ 只有引擎语言是 `zh-Hans` 时用中文，其余（en/ja/ko/zh-Hant/读不到以外的）
    //   用英文；判据是四种字形的实测覆盖量，见 .cpp 里 `RowsInChinese` 上面那段。
    //   关掉 ⇒ 回到"永远给中文"，也就是这一版之前的样子（英文下会糊成豆腐块，
    //   但中文/简中下完全不受影响）⇒ 万一英文那一份措辞不合他意，改这一格 + 重启进程即可，
    //   不用重打包。与其余开关同一口径：只在建页那一刻读一次。
    AH_CFG(localized_rows, true, [](bool) { return true; });
};

// ★ 钩子本体：签名必须覆盖目标真正读取的入参寄存器（`ShadowHook` 的 `hook_func_addr`
//   模式**不保存/恢复 x0..x7** ⇒ 钩子返回后引擎读到的可能是被我们 clobber 的寄存器）。
//
// `SettingsLayerV2::create(SettingsDelegate* x0, bool w1, bool w2)`。
// 它的入参在 `bl` 之前就已存进 callee-saved（`mov w20,w2 / mov w21,w1 / mov x19,x0`），
// 但仍按纪律把 x0..x7 全量透传，不赌"反正它不读"。
uintptr_t SettingsLayerCreateHook(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3,
                                  uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7);

// ★★ 插页面用的钩子：`SettingsLayerV2::init(Node* x0 内容容器, SettingsDelegate* x1, bool w2, bool w3)`。
// 返回 `bool`（引擎的 `init` 返回类型）。
//
// ⚠️ 返回类型**必须与目标一致**：`init` 返回 bool（`w0`），若我们在钩子里把它当成
//    指针或 void，返回值会被引擎拿去判断"初始化成功没有"⇒ 失败会走早退分支。
uintptr_t SettingsLayerInitHook(uintptr_t self, uintptr_t container, uintptr_t delegate,
                                uintptr_t arg3, uintptr_t a4, uintptr_t a5, uintptr_t a6,
                                uintptr_t a7);

} // namespace arc_helper
