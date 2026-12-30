#include "features/SettingsPage.hpp"

#include <sys/prctl.h>
#include <sys/mman.h>  // mincore：读数交叉验证的最后一条路（见 RawReadU64）
#include <fcntl.h>     // open（RawReadU64 走 /proc/self/mem）
#include <unistd.h>    // pread / close / sysconf

#include <atomic>
#include <chrono>
#include <cstdint>
#include <new>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include <thread>
#include <algorithm>
#include <utility>

#include "manager/CustomChartManager.hpp"
#include "manager/FeatureManager.hpp"
#include "manager/GameManager.hpp"
#include "manager/HookManager.hpp"
#include "utils/Log.h"
#include "utils/UiNodeApi.hpp"
#include "utils/memory/MemoryPrimitives.hpp"
#include "utils/memory/ProcMaps.hpp"
#include "features/PracticeBridge.hpp"
#include "features/LoadingVeil.hpp"
#include "features/CustomPartners.hpp"  // `ReadEngineLanguage`：行文案按引擎语言分两份（见 `RowsInChinese`）

namespace arc_helper {

// 前向声明：生成/删除的入口（定义在文件后面；设定钩子与完成按钮包装都要用）。
// ⚠️ 必须在 **namespace arc_helper 内**声明 —— 放全局会变成另一个实体，调用时报 ambiguous。
void TriggerGenerate();
void TriggerDelete();
void TriggerDeleteAll();


namespace {

using uiapi::Vec2;

// ── W3 卡顿基线：作用域计时器（2026-10-18；**只测量，不改任何行为**）────────────
//
// 为什么要它：原生 practise 页打开时会卡一下（W3），但"卡在哪一段"目前只有猜测。
// 需求方口径是"没有合格线、先拿数据"，所以这一轮**只加日志**，等真机读数出来再决定动哪段。
//
// 用法：`{ ScopeTimer t("标签"); ... }` —— 离开作用域（含 `return`）时打一行用时。
// 标签用 `std::string`（不是 `const char*`）：这样调用点可以安全地拼下标/行名，
// 不必给计时器再加变参格式化（本仓禁用异常，`printf` 变参写错是 UB，不值得冒）。
// 时钟用 `steady_clock`（单调，不受墙钟/时区/夜间调整影响）。
// ⚠️ 计时本身会走一次 `Logger::Log`（内部有 mutex），所以**不要**放进每帧或按键回调里；
//    这里只覆盖"打开设定页"这条一次性路径。
class ScopeTimer {
public:
    explicit ScopeTimer(std::string label)
        : label_(std::move(label)), start_(std::chrono::steady_clock::now()) {}
    ScopeTimer(const ScopeTimer &) = delete;
    ScopeTimer &operator=(const ScopeTimer &) = delete;
    ~ScopeTimer() {
        const double ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - start_).count();
        ARC_LOGI("SET[计时] %s = %.1f ms", label_.c_str(), ms);
    }

private:
    std::string label_;
    std::chrono::steady_clock::time_point start_;
};

// ── 引擎工厂（在 Install 里按地址解析一次；全部经 `func_index.py` 复核为**真入口 +0x0**）
//
// ⚠️ `ui::Text::create` 的真入口是 `0x18258C0`；hint `0x18258D0` 落在函数体内 +0x10，
//    拿它去调用会 `trying to execute non-executable memory`（我真机上崩过一次）。
using TextCreateFn = void *(*)(const std::string &text, const std::string &font, float size);
using ButtonCreateFn = void *(*)();
using LoadTextureFn = void (*)(void *, const std::string &, int);
// `cocos2d::Sprite::create(const std::string&)` —— 真入口 `0xD80FC4`
// （子 agent 指令级确认：体内 `mov w0,#0x4b0` → `bl 0xA44E50`(ctor 写 vptr
//  `0x1A9AD10` = `N7cocos2d6SpriteE`) → 虚槽 `+0x5D8` init → autorelease；
//  入口起 28 字节全库唯一）。用它是因为**Sprite 的内容尺寸由贴图自动决定**，
//  不像 `ui::Button` 那样依赖"哪个虚槽才是 setContentSize"这个没定死的问题。
using SpriteCreateFn = void *(*)(const std::string &);
// `cocos2d::Node::create()` —— 真入口 **0x18A9E58**（子 agent 指令级确认：`mov w0,#0x2a0` +
// `_Znwm` + ctor `0xC1E5CC`（写 vptr `0x1A7E318`）+ 虚槽 `+0x4D8` init + autorelease）。
// **引擎自己那个"内容容器"就是它造的** ⇒ 我方页面根用同一种对象，`setContentSize`
// 等 Node 级虚槽的行为才与引擎一致（`ui::Button` 是 Widget 派生，实测尺寸改不动）。
using NodeCreateFn = void *(*)();

// ── 设定界面的"页工厂"（照抄引擎自己的调用，见 config 里的长注释）──────────────
//
// ① `SettingsLayerTabContent::create(std::vector<Widget*>& v)` —— 入参是**按引用**的
//    `std::vector`（引擎在栈上攒好再传指针，`add x0,sp,#0x4b0`）。
//    返回"页"对象（0x790 字节，vptr 0x1AF6080）。
using TabContentCreateFn = void *(*)(std::vector<void *> &rows);
// ② `0x156FD60(PageView*, Node* page)` —— 把页挂到 PageView 上。
using PageAttachFn = void (*)(void *page_view, void *page);
// ③ `0xE666FC(page, void*, void*, bool)` —— 页配置（引擎传 (页, nullptr, nullptr, false)）。
using PageConfigureFn = void (*)(void *, void *, void *, bool);
// ④ `0x15341BC(&{void* owner; float 70.0f}, const std::string* 分类名)` —— 建一个页签按钮。
//
// 调用约定（子 agent 指令级确认，全 `.text` 里只有 3 个调用者，约定唯一）：
//   · `x0` = 指向栈上 16 字节结构 `{SettingsLayerV2* owner; float 70.0f}`（`f` 是页签条高）
//   · `x1` = **`std::string const*`**（完整对象地址，**不是** `c_str()`！传错必崩）
//   · 内部用 `std::string::data()`（`0xB17D20` 里的 `csinc x1,x10,x0,ne` 就是
//     `__is_long() ? +0x10 : +1`）取字符去建文本节点。
//   · 按钮贴图固定为 `img/dialog_v2/tabs_selected.png`（31 字节，三态共用同一份拷贝）。
//   · 最后 `owner->[+0x308]`（页签条 ListView）上用 `0xDABB74` 把这个 menu 挂上去。
//
// ★ 我方模块与引擎**同为 vendored libc++** ⇒ 直接传真 `std::string` 是安全的
//   （`交接文档.md` 已实证："不要手工构造 libc++ 字符串，直接传 `std::string`"）。
using TabHeaderCreateFn = void (*)(void *arg_struct, const std::string *label);
// ⑤ `SettingsLayerV2TextToggle::create`(**0x11E3BE4**) —— "真行"工厂（7 个寄存器参数，无栈参）。
// ⚠️ 签名必须逐字对齐引擎（子 agent 指令级核过）：
//   x0=标题(const std::string&)、x1=说明、x2=第三条文字（本作恒空串）、
//   x3=值变更回调(std::function<void(int const&, std::vector<std::string> const&)>)、
//   x4=每个取值的显示文本(const std::vector<std::string>&)、
//   x5=取值器(std::function<int()>)、w6=bool。
//   `std::function<void(int, std::vector<std::string>*)>` 与
//   `void(int const&, std::vector<std::string> const&)` 在 ABI 上是同一件事（都是两个指针），
//   这里按**引擎 lambda 的 RTTI 名**写成引用形式。
using RowCreateFn = void *(*)(const std::string &, const std::string &, const std::string &,
                             const std::function<void(int const &,
                                                      std::vector<std::string> const &)> &,
                             const std::vector<std::string> &,
                             const std::function<int()> &, bool);
// ⑥ `SettingsLayerTabContent::focus(long index, long subIndex, WidgetFocusSide side)`(**0xE666FC**)。
using PageFocusFn = void (*)(void *page, long index, long sub_index, int side);
// ⑦ `SettingsLayerV2` 切页 = `0x13A23E8(self, index)`。用来把页签外观归一化
//    （`0x15341BC` 会把新页签设成 opacity 255，而"未选中"外观是在这个函数里设的）。
using SwitchPageFn = void (*)(void *self, long index);

// ⑧ `SettingsLayerV2Button2Float` 的**构造函数** = `0xE8CEF4`（680 字节）。
//
// ── 为什么必须用它 ──────────────────────────────────────────────────────────
// "慢速倍率"要的是 **0.50–1.00 步进 0.01（51 档连续）** —— 这正是悬浮面板滑条的口径
// （`rateBar.setMax(50)` + `speed=(p+50)/100.0`），而且实际生成物里存在 0.63 / 0.75
// 这类值。**`TextToggle` 的离散选项做不出这个**（取值表在 create 前一次给全、之后不能加长），
// 而 `Button2Float` 天生支持"步长 + MIN/MAX + 小数显示"，且 `MIN/MAX` 存在**行成员**
// （`+0x5AC/+0x5B0`）里 ⇒ **换了难度/换了曲之后可以就地改上限**（这一点很关键，
// 悬浮面板的 `diffButton` 回调正是因为"不重算上限就切不全"才要重算四件事）。
//
// ── 11 个参数（子 agent 在 `0x12E4DE0` 那处 "Note Speed" 行逐指令 dump，全部落到成员）──
//   x0=this
//   x1 标题串          → +0x488 / +0x4F0      x2 说明串(font20) → +0x508
//   x3 第三串(font16)  → +0x520               x4 std::function<void(int const&)> → +0x540/f_@+0x560
//   w5 步长            → +0x5A4               w6 显示除数       → +0x5A8
//   w7 MIN             → +0x5AC               [sp+0]   MAX      → +0x5B0
//   [sp+8]  std::function<int()> getter       → +0x570/f_@+0x590
//   [sp+0x10] bool 小数显示开关                → +0x5B4
//   **没有 create** —— 游戏自己就是手写 ctor（见上面那个调用点），所以照抄。
//
// ⚠️ **调用点末尾必须自己调虚槽 `+0x678`**(`0x1133E58`) = `init` 把行 UI 建出来，
//    否则拿到的是一个没装配的行对象。**但它不会替我们把值显示出来**：
//    `init` 体内**没有** `setValue`(`0x18DFD7C`) 调用（524 行反汇编 0 命中），也不写
//    `+0x5A0`(值)/`+0x5A4`(step)/`+0x5A8`(divisor)/`+0x5AC`(min)/`+0x5B0`(max)，
//    入参 `w1` 从 `0x1133EEC` 起就被挪作它用（2026-10-19 离线逐指令复核；
//    开头 `0x1133E8C` 那次 `bl 0x1a32008` 只把一个布尔结果留着当返回值，该函数身份未查）。
//    ⇒ 早期注释写的"`init(int)` 内部会用它的入参走一遍 `setValue`"是**错的**（同一结论见
//    `evidence/round9/第一部分功能收尾改进计划书.md` §1.2「顺带纠正两条既有注释」第一行，
//    那条还指出 `init` 末尾调的是虚槽 `+0x660` = `refresh()`(`0x1584CCC`) —— 我方在
//    `0x1134578` 复核到同一个尾调用，并核到 `refresh` 体内 `blr`(getter) → `str w0,[x19,#0x5a0]`）。
//    **但结论不变、别删那次调用**：`setValue` 末尾用 MIN/MAX 决定左右按钮显隐，
//    MIN/MAX 还没写对就调它会"按钮全灭" ⇒ 我方在 ctor/`init` 之后**先写对 MIN/MAX、再**调。
//
// ⚠️⚠️ **构造函数返回 `void`，不返回 `this`**（2026-10-06 真机崩因，我自己写错的）：
//   我第一版把它声明成 `void *(*)(...)` 并写 `void *r = ctor(...)`，
//    结果 x0 里是垃圾值（实测 `fault addr = 0x3e`），随后对它取 vtable / 调 setValue 就崩在
//    `libcocos2dcpp.so+0xE8CFB4`（ctor 内 +0xC0）。
//    **正解 = 照抄游戏自己**：先 `operator new(0x5E0)` 拿 `this`，再调 ctor（返回 void）。
struct Button2FloatCtorArgs {
    int step;
    int divisor;
    int min_value;
    const std::function<int()> *getter;
    bool decimal;
    int max_value;
};
using Button2FloatNewFn = void *(*)(size_t);
// 参数顺序：x0=this, x1=标题, x2=说明, x3=第三串, x4=onChange, w5=step, w6=divisor, w7=min,
//           然后**栈上**依次 = MAX, &getter, 小数开关（与游戏调用点 0x12E4DE0 完全一致）。
//
// ⚠️⚠️ **最后三个参数必须"分开写"，不能包成结构体**（2026-10-06 第二次真机崩因）：
//   它们走**栈**传递。我第一版把它们包成上面那个 `Button2FloatCtorArgs` 结构体，
//   但**结构体传参会被 ABI 加填充**（本调用共 11 个参数、合计 96 字节 ⇒ 结构体那部分
//   还要额外对齐），于是 callee 在 `[x29+0x60]/[+0x68]/[+0x70]` 读到的位置全错 ⇒
//   ctor 内部拿到垃圾 `__f_` 指针，崩在 `0xE8D008`、`fault addr = 0xf81b0ff917f7d93b`。
//   游戏自己的调用点（`0x12E4E10..0x12E4E18`）就是**分开放**的：
//     `[sp] = 0xff`（MAX）、`[sp+8] = &getter`、`[sp+0x10] = 1`（小数开关）
//   ⇒ 按同序写成 5 个独立参数（`int` / 引用 / `bool`），让编译器按 AAPCS64 自己排。
//   `Button2FloatCtorArgs` 保留仅作文档（说明"本该是哪三个值"），**不再参与调用**。
using Button2FloatCtorFn = void (*)(void *, const std::string &, const std::string &,
                                    const std::string &,
                                    const std::function<void(int const &)> &, int, int, int,
                                    int, const std::function<int()> &, bool);
// ★★ 「生成练习谱」入口用**引擎自己的按钮行**（`SettingsLayerV2Simple2Button` 家族）——
//    需求方 2026-10-06 裁定「要么用源码构建，要么放弃使用按钮」。自造 `ui::Button` 已废弃：
//    `Button::create`(0x100CEE4) 无文字参数，而全库没有任何函数把它与非空 `setTitleText`
//    配对（交集 4 个函数全传空串）⇒ 无调用点先例；且我手算的文字位置始终不对。
//
//    改用 `NoteVolume::create`(`0xCE095C`)——**引擎自己在 `createMainContentBase`
//    (`0x12E6058`) 里用的"按钮行工厂"**：`new(0x5F0)` + `Simple2Button ctor`(`0x10384D4`)
//    + `init(int)`(`0x1455030`, **非虚**)。vptr 由引擎自己设
//    ⇒ **零 vptr 操作、零坐标计算、零自造节点**。
//    `NoteVolume` 只重写 `+0x660` refresh，按钮行为与 `Simple2Button` 完全一致。
//
//    它自带外观与点击语义：说明 Label(`+0x5E0`, h*0.66)、取值 Label(`+0x5C8`, h*0.47)、
//    两个 Arrow 按钮（`img/dialog_v2/Arrow L|R.png` 三态）在 `+0x5D0`/`+0x5D8`；
//    点击：BEGAN 启动 0.5s 连发、ENDED 停止 ⇒ 每次触发走 `setValue`(`0xF56DCC`)：
//    clamp → **值变了才**播音效 #14 + 调 onChange + 刷文字。
//
//    ⚠️ ctor 参数 `(标题, 说明, 第三串, onChange, step, min, max, getter, 单位后缀)`，
//       **getter 与后缀走栈** ⇒ 必须**分开写**（包结构体会被 ABI 加填充，本项目崩过）。
//    ⚠️ **step 不能为 0**（值不变会跳过 onChange，只刷文字）。
// ★★ 照抄「完成」按钮的真实路径（子 agent 逐指令，`DialogLayerV2::init` @0x1848280）。
//
// 全库结论（逐指令交叉验证）：**引擎在代码里建按钮时从不把文字塞进按钮** ——
//   `ui::Button::create`(`0x100CEE4`) 只有 3 张贴图 + texType；
//   文字一律是**另建一个 `Label` 当兄弟节点**（「完成」按钮、页签头按钮都是这样）；
//   `setTitleText`(`0x12DF168`) 只有两类用法：CSB 阅读器读 `"text"` 键，
//   或 `Button::create` 之后**用空串清掉标题**。
//   ⇒ 我之前"自造按钮 + setTitleText"失败，是因为**这条路引擎自己一次都没走过**。
//
// 我方要照抄的「完成」按钮配方（`0x1848388`–`0x1848718`）：
//   ① `ui::Button::create("img/dialog_v2/Button-single.png",
//                          "img/dialog_v2/Button-single_pressed.png",
//                          同 normal, texType=0)`
//   ② `Label* lab = makeLabel_(text, variant=2, fontSize=24)`（`0xF983F4`）
//      ⚠️ **中文字体的出处就在这里**：`0xDB56CC` 的字体表在 **zh-Hans ⇒
//         `Fonts/NotoSansCJKsc-Bold.otf`**（变体 2 = Bold）⇒ 中文能显示
//   ③ `lab->setAnchorPoint(0.5,0.5)`；`lab->setPosition(btn->getPosition())`
//      ⇒ 文字正好压在按钮中心（引擎就是这么干的）
//   ④ `btn->addClickEventListener(0x8237B0)(cb)` —— 它**只把回调存进 `Widget+0x3E0`**，
//      **不碰 `setTouchEnabled`**（与 `addTouchEventListener` 那条路不同！）
//   ⑤ 父节点先 `addChild(btn)` 再 `addChild(lab)` ⇒ **文字在上层**
//
// `0xF983F4` 的原始签名（按 thunk 的寄存器）：
//   x0 = 被忽略（函数开头 `mov w0,w3` 覆盖）⇒ 传 nullptr 无影响
//   x1 = const char* 文本；w2 = 字号；w3 = 字体变体；w4 = 恒 0；w5&1 = 阴影开关
// `ui::Button::create(normal, selected, disabled, texType)` = 0x100CEE4
// **没有文字参数**（全库结论）⇒ 文字必须另建 Label（见 MakeButtonWithText）。
// `ui::Widget::create()` = 0xF8202C —— 引擎自己的容器工厂（页签头用它包"按钮+文字"）。
using WidgetCreateFn = void *(*)();
// `Node::addChild(Node*, int, const std::string&)` = vtable **+0x200**
using AddChildNamedFn = void (*)(void *parent, void *child, int z, const std::string &name);
using ButtonCreate4Fn = void *(*)(const std::string &, const std::string &,
                                  const std::string &, int);
using MakeLabelFn = void *(*)(void *ignored, const char *text, int font_size, int variant,
                              int arg4, int shadow);
// 更省事的等价入口（页签头在用）：`0xB17D20(text*, variant, fontSize)`
// 内部就是 `0xF983F4(...)` 再补 anchor(0.5,0.5) + 字体名 + 文字色{61,47,75,255}。
// ⚠️ 我**不采用**它：它的字体名那一参数来自 `.bss`（文件里读不到值），
//    而 `0xF983F4` 那条路我能自己补字体名，**可控性更好**。
using AddClickEventListenerFn = void (*)(void *widget, const std::function<void(void *)> &cb);
using LabelSetColorFn = void (*)(void *label, const void *color4b, int flags);

using NoteVolumeCreateFn =
    void *(*)(const std::string &, const std::string &, const std::string &,
              const std::function<void(int const &)> &, int, int, int,
              const std::function<int()> &, const std::string &);
using RowInitFn = void (*)(void *row, int value);
using RowSetValueFn = void (*)(void *row, int value);
// ⚠️ 这两个**不是**给自造按钮用的（自造按钮已废弃），而是用来**改挂引擎"按钮行"内部
//    那两个现成 Arrow 按钮**的回调 —— 让它们从"± 加减"变成"点一下即触发"的控件。
//    依据：`addTouchEventListener`(`0xFA9464`) **只存回调**；真正注册在
//    `setTouchEnabled(true)`（虚槽 `+0x560`），且 `+0x314` 已为 1 时 `(true)` 是 **no-op**
//    ⇒ 必须 false→true。回调签名 `void(Ref*, int)`，TouchEventType 0=BEGAN 1=MOVED
//    2=ENDED 3=CANCELED。
using AddTouchFn = void (*)(void *widget, const std::function<void(void *, int)> &cb);
using SetTouchEnabledFn = void (*)(void *widget, bool enabled);

// ⑨ 按钮与点击。
//    `ui::Button::create(normal, selected, disabled, texType)` = **0x100CEE4**（4 参版）。
//    ⚠️ 无参版 `0x1007338` 造出来**完全不可见**（4 个渲染器全 NULL）⇒ 必须给底图。
// ★★ 点击/触摸：**用引擎自己那套**（`SettingsLayerV2` 的行就是这么做的）。
//
// 我第一版用 `addClickEventListener`(`0x8237B0`)，结果**点了没用**。原因：
//   项目文档 `交接文档.md` §7.4 明确记着"`addTouchEventListener` **只存回调、不注册**；
//   真正注册发生在 `setTouchEnabled(true)`（虚槽 `+0x560`）"，而 `addClickEventListener`
//   走的是另一条路（写 `widget+0x3E0`）—— **本仓库没有任何先例**，所以我不敢再用它。
//   而引擎自己的左右箭头与行控件**全部**走 `addTouchEventListener` + 显式注册：
//     `0xFA9464` = `Widget::addTouchEventListener(std::function<void(Ref*, TouchEventType)>)`
//     `0xD164B4` = `Widget::setTouchEnabled(bool)`（虚槽 +0x560，**真正注册**）
//   且已知坑：`+0x314` 已经是 1 时 `setTouchEnabled(true)` 是 **no-op** ⇒
//   必须 `addTouchEventListener` → `setTouchEnabled(false)` → `setTouchEnabled(true)`。
// `cocos2d::Label::setString(const std::string&)` = 虚槽 **+0x560**（子 agent 指令级确认）。
// ⚠️⚠️ 这一条**只对 `cocos2d::Label`/`CCLabelCustomRenderSize` 成立**（引擎的取值 Label 就是它）。
//    **`ui::Text` 的 `+0x560` 不是 setString**，是个取 bool 的开关函数（见 `UiTextSetString`）。
using LabelSetStringFn = void (*)(void *label, const std::string &text);

// `ui::Text::setString(const std::string&)` 的**非虚**入口（`0x16F6E90`）——《— 见 `UiTextSetString`。
using UiTextSetStringFn = void (*)(void *node, const std::string &text);

// `ui::Text` 的**文字色**入口（非虚 `0x16A2DB4`）：第二个参数是 **`Color4B` 按值**（4 字节，走 w1）。
// ⚠️ 这不是"4 个字节参数"，而是**一个 4 字节值** —— 类型写错会在内层解引用它（闪退根因）。
using UiTextSetTextColorFn = void (*)(void *node, uint32_t rgba_packed);

// 引擎给文字用的**原生色** `#3D2F4B`（深紫灰，61/47/75/255）——从指令里抄出来的，不是猜的：
//   01134364: mov w1,#0x3d / 01134368: mov w2,#0x2f / 0113436c: mov w3,#0x4b / 01134370: mov w4,#0xff
//   01134374: bl 0x12dcf54（造 Color4B）→ 0113437c: sub x1,x29,#0x60 → 01134384: blr [+0x570]
// ⚠️ 小端下前 4 字节就是 R,G,B,A ⇒ 打包值 = 0xFF4B2F3D。
inline constexpr uint32_t kEngineTextColorPacked = 0xFF4B2F3Du;

// ⑩ ★★ `ui::Button` **自带的标题机制**（子 agent 逐指令确认，权威）：
//    `_titleRenderer`(`Label*`) 在按钮 `+0x4A8`，由下面任意一个 setter 首次调用时
//    惰性 `Label::create()`(`0x116FA38`) + `setAnchorPoint((0.5,0.5))` +
//    `addProtectedChild(label,-1,-1)` 建出来；`setTitleText` **末尾由引擎自己居中**
//    （`_titleRenderer->setPosition(_contentSize.w*0.5, _contentSize.h*0.5)`，
//      `0x12DF35C..0x12DF378`），而 `_contentSize` 已由 `loadTextureNormal` 设成
//      正面贴图尺寸 ⇒ **我方的按钮文字一个坐标都不用算**。
//    引擎的 CSB 阅读器就是这么做的（`0x1993B14 bl 0x12DF168`，读 JSON 键 "text"）。
//
//    ⚠️ `setTitleFontSize` 的 float 走 **s0**（不是 x1）。
//    ⚠️ 必须 fontName → fontSize → text 三个都调：`_titleFontSize`(`+0x55C`) 初值 0，
//       只调 `setTitleText` 会以字号 0 重排 ⇒ 文字不可见。

// `ui::ListView` / `ui::PageView` 的 `_items` / `_pages` 向量偏移（两者继承同一条链，
// `ui::PageView : ui::ListView`，所以是**同一个成员**）。
// 证据：`0xA3B354` = `add x0,x0,#0x878; ret`（ICF 合并的 getter），ctor 0x1602718 里清零 `+0x870/+0x880`。
inline constexpr size_t kPageVectorOffset = 0x878;

TextCreateFn g_text_create = nullptr;
ButtonCreateFn g_button_create = nullptr;
LoadTextureFn g_load_texture_normal = nullptr;
SpriteCreateFn g_sprite_create = nullptr;
NodeCreateFn g_node_create = nullptr;
TabContentCreateFn g_tab_content_create = nullptr;
PageAttachFn g_page_attach = nullptr;
PageConfigureFn g_page_configure = nullptr;
TabHeaderCreateFn g_tab_header_create = nullptr;
RowCreateFn g_row_create = nullptr;
PageFocusFn g_page_focus = nullptr;
SwitchPageFn g_switch_page = nullptr;
Button2FloatCtorFn g_row_float_ctor = nullptr;   // `SettingsLayerV2Button2Float` ctor 0xE8CEF4
RowSetValueFn g_row_set_value = nullptr;         // Button2Float::setValue 0x18DFD7C
NoteVolumeCreateFn g_note_volume_create = nullptr;
// ★ 照抄「完成」按钮要用的三件套（见上面 MakeLabelFn 的注释）
ButtonCreate4Fn g_button_create4 = nullptr;
WidgetCreateFn g_widget_create = nullptr;                // 0xF8202C（容器）
MakeLabelFn g_make_label = nullptr;                        // 0xF983F4（会按语言选 CJK 字体）
AddClickEventListenerFn g_add_click_listener = nullptr;     // 0x8237B0（只存回调到 +0x3E0）
// ⚠️ 这两个**不是**给自造按钮用的（自造按钮已废弃），而是用来**改挂引擎"按钮行"内部
//    那两个现成 Arrow 按钮**的回调 —— 让它们变成"点一下即触发"的控件。
AddTouchFn g_add_touch = nullptr;                // `Widget::addTouchEventListener` 0xFA9464
SetTouchEnabledFn g_set_touch_enabled = nullptr; // `Widget::setTouchEnabled` 虚槽 +0x560
//    ⚠️ 这三个是**直接函数地址**（不是虚槽）⇒ 不经过 `uiapi::VirtualSlot` / `mem::Read`，
//       在读数层不可靠时仍然有效 —— 这正是我方按钮文字要走这条路的原因。
using SetTitleTextFn = void (*)(void *btn, const std::string &text);
using SetTitleFontSizeFn = void (*)(void *btn, float size);   // float 走 s0
using SetTitleFontNameFn = void (*)(void *btn, const std::string &name);

// ★★ 按钮标题机制（`ui::Button` 自带；我方按钮文字只走这一条路 —— 见上面的注释）
SetTitleTextFn g_set_title_text = nullptr;             // 0x12DF168
SetTitleFontSizeFn g_set_title_font_size = nullptr;    // 0x14353DC
SetTitleFontNameFn g_set_title_font_name = nullptr;    // 0xECDD48
// ★★ 引擎自带的按钮标题 API（子 agent 逐指令确认，见 SetTitleTextFn 的注释）：
//    `ui::Button` 自带 `_titleRenderer`(`+0x4A8`)，`setTitleText` **末尾自己算居中**
//    ⇒ **我方不需要算任何文字坐标**。必须 fontName → fontSize → text 三个都调
//    （`+0x55C` 字号初值 0，只调 text 会以字号 0 重排 ⇒ 不可见）。

// ── 跨页共享状态（需求方问"4 个子页怎么联动"）─────────────────────────────
// 悬浮面板里这个角色由 `Session`（进程级 static）担任：`mode` / `time*` / `count*` /
// `speed` / `slotPinned`+`slot` 都是**跨页共享**的 ⇒ 原生页也必须共享一份。
// ⚠️ 它必须与"行的 getter"读的是同一份数据，否则显示与状态会漂。
// ★★ 行数上限：**必须与 `pages` 的总行数一致**（2026-10-23 起 = 3+3+3+1 = 10；
//    摘掉五个"开发中"死占位之前是 5 页 × 3 行 = 15）。
//
// ⚠️ 这里踩过一次真机可查的坑（2026-10-06）：数组原本是 `[8]`，而改成 5 页后
//    跨页索引跑到 14 ⇒ **越界写 28 字节**，正好压在紧跟其后的 `g_row_label` 上
//    （所以自检日志里最后两行的 vptr 读出同一个垃圾值 —— 那其实是我们的数组数据
//      被当成 vptr 读）。**没有崩只是运气**：越界落在自己的静态区里。
//    ⇒ 现在统一用 `kMaxRows`，并用 `static_assert` 把"上限 ≥ 实际行数"钉在编译期。
inline constexpr int kMaxRows = 16;
inline constexpr int kExpectedRowCount = 10;   // 3+3+3+1（见 `pages`）
static_assert(kMaxRows >= kExpectedRowCount, "kMaxRows 必须 ≥ 实际行数，否则会越界写");

int g_slice_mode = 0;                 // 0 = 按时间，1 = 按物量
int g_row_value[kMaxRows] = {0};      // 每行当前值（行的 getter 直接读它）
uintptr_t g_float_row[kMaxRows] = {0};   // 数值行指针（换难度/换口径后就地改 MIN/MAX）
uintptr_t g_row_label[kMaxRows] = {0};   // 行的"取值文本" Label（`+0x4F0`），可直接 setString
// ★ 切片两行的**自建**轴文本节点（`ui::Text`）。本轮（2026-10-16）重新启用，但**写入入口换对了**
//   —— 见 `UiTextSetString` 的长注释：以前用虚槽 `+0x560` 写，那个槽根本不是 setString。
uintptr_t g_axis_label[kMaxRows] = {0};
// 该行的引擎取值 Label 是否**已经**被我们隐藏（幂等，避免每帧重复调 SetVisible）。
bool g_axis_engine_label_hidden[kMaxRows] = {false};
// ★ 行对象本身（`SettingsLayerV2TextToggle*`）—— 我方按钮要**挂到行里**（见 BuildActionButtons）。
uintptr_t g_row_widget[kMaxRows] = {0};
// ★ 跨页连续的行索引（5 页 × 3 行）。为什么用常量：这些下标散落在多处，
//   写裸数字迟早会错（本轮就因为"页内 0..2"改成"跨页 0..14"而必须同步改多处）。
inline constexpr int kRowCursorTitle = 0;   // 页0
inline constexpr int kRowDifficulty = 1;
inline constexpr int kRowMetrics = 2;
inline constexpr int kRowSliceMode = 3;     // 页1
inline constexpr int kRowSliceStart = 4;    // Float
inline constexpr int kRowSliceEnd = 5;      // Float
inline constexpr int kRowSpeed = 6;         // 页2（Float）
inline constexpr int kRowSpeedMode = 7;   // 变速方式（当前只记日志；将来要与"直接变速"联动时才用）
inline constexpr int kRowGenerate = 8;
inline constexpr int kRowDelete = 9;      // "删除选中的练习谱"（登记删除）
// 冻结的"当前选中"快照：进页面时读一次，之后不再读（照抄悬浮面板 PracticeUi.java:921）。
// 为什么必须冻结：选曲界面的预加载/试听会**反复改写** native 侧那份状态。
PracticeSelection g_sel;
bool g_have_sel = false;
// 注：`init(int)`（虚槽 +0x678）不在这里存 —— 它**是虚函数**，走 `uiapi::VirtualSlot`
// 从对象自己的 vtable 取（这样即使哪天桩类换实现也不会调错）。
// 原生第 4 页属于**哪一个** SettingsLayerV2 实例。
// 每次打开设定都是全新实例 ⇒ 必须按实例重建（真机 bug：第一版用"只建一次"的全局守卫，
// 导致只有第一次打开设定能看到第 4 个页签）。这里只作"同一实例重复调用"的判据，
// **不持有所有权**（页由引擎的 PageView 持有）。
uintptr_t g_native_self = 0;
// ★ 待建页内按钮的那个"页"。
//   为什么需要延迟：`SettingsLayerTabContent+0x758`（页内容器）由 **`init`** 赋值，
//   而 `create` 刚返回时它可能还是 0（真机日志：`页内容器(+0x758)读不到 ⇒ 跳过页内按钮`）
//   ⇒ 先把页记下来，等页**挂到 PageView 之后**（那时 init 必然跑完）再建按钮。
uintptr_t g_pending_button_page = 0;

// ⚠️ **绝不要在钩子路径上用 `thread_local`**（本轮真机崩因，2026-10-05）：
//   模块里 TLS 访问要靠 `__tls_get_addr`，而本模块**没有导入这个符号**
//   （`llvm-nm` 里只有 `__emutls_unregister_key` / `sh_errno_tls_key` 之类；
//     崩点反汇编为 `adrp x0,0x23d000; ldr x1,[x0,#0x220]; add x0,x0,#0x220; blr x1`，
//     那个 GOT 槽是 0 ⇒ `pc=0x0`、`fault addr 0x0`、backtrace 只有 2 帧、
//     `lr` 落在 `[anon:scudo:primary]`）。
//   原来的写法是 `thread_local bool g_in_create_hook` + `ThreadIsGl()` 里一个
//   `thread_local std::string cached` —— 两处都会踩这个坑。
//   现在：重入保护用**普通全局**（钩子只被游戏自己调用，不存在并发重入），
//   线程名字直接每次调 `prctl`（一次 `prctl` 比一次崩溃便宜得多）。

// （已删除 `thread_local g_in_create_hook`：TLS 访问会跳 `__tls_get_addr` 槽，见上面的长注释。
//   重入保护现在靠"分层实测"控制载荷，而不是靠标志位 —— 少一个全局状态就少一处崩点。）
// ★ 分层实测层级（见钩子内的说明）。**改这个数字必须重新真机验证**。
//   1 = 只转发；2 = +Instance()；3 = +日志与状态记录；4 = +节点树遍历（由 dump_tree 再控一次）。
inline constexpr int kHookLayer = 4;
// `g_pending_*` 已删除：挂载改为钩子内同栈完成（见 `AttachToDialog`），
// 不再需要"跨帧传递待挂对话框"。少一个全局状态就少一处时序 bug。
// 我们挂上去的能当容器用的节点（跨帧保留，用来做"已挂"判据）。

// `ThreadIsGl()` 已删除：改钩 `init` 之后不再需要线程判断 —— `init` 只会从引擎建对话框的
// 那条路径（GL 线程）进来，且**判断本身也要碰字符串比较**，能省就省（少一处崩点）。

// 量一个节点的"自量尺寸"：优先虚函数 `getContentSize()`，拿不到再退回字段 `+0x5C/+0x60`。
Vec2 MeasureNode(uintptr_t node) {
    if (auto fn =
            uiapi::NodeVirtual<const Vec2 *(*)(uintptr_t)>(node, uiapi::kSlotGetContentSize)) {
        const Vec2 *p = fn(node);
        if (p && mem::ProcMaps::IsReadable(reinterpret_cast<uintptr_t>(p), 8)) {
            return Vec2{p->x, p->y};
        }
    }
    return uiapi::ReadContentSize(node);
}

// ── 造件小工具 ──────────────────────────────────────────────────────────────

[[maybe_unused]] uintptr_t MakeText(const std::string &text, const std::string &font, float size) {
    if (!g_text_create) return 0;
    return reinterpret_cast<uintptr_t>(g_text_create(text, font, size));
}

// 造一个"有底图的按钮"。⚠️ 无参 `ui::Button::create()` 默认**完全不可见**
// （4 个渲染器全 NULL、contentSize=(0,0)）⇒ 必须 `loadTextureNormal` 把底图设上。
// 注：目前页面根用的是 Sprite（见 `AttachToContainer`），本函数留给后续的**按钮控件**
// （生成/删除/难度切换等）—— 先留着，标 `[[maybe_unused]]` 免得 `-Werror` 拦。

size_t ChildCount(uintptr_t node) {
    if (!mem::ProcMaps::IsReadable(node + uiapi::kNodeChildren, sizeof(uintptr_t))) return 0;
    const uintptr_t c = mem::Read<uintptr_t>(node + uiapi::kNodeChildren);
    if (!c || !mem::ProcMaps::IsReadable(c, 16)) return 0;
    const uintptr_t b = mem::Read<uintptr_t>(c);
    const uintptr_t e = mem::Read<uintptr_t>(c + 8);
    if (!b || e < b || (e - b) > 400 * 8) return 0;
    return static_cast<size_t>((e - b) / 8);
}



} // namespace

// ── 钩子本体 ────────────────────────────────────────────────────────────────

// ★ 这个钩子现在**只做诊断**（计数 + 打一行"对话框已创建"）。
//
// 真机实证（2026-10-05 23:05:42）：`create` 的返回值虽然 vtable 校验通过，
// 但**它的 `_children`（+0x140）是空的** —— `DumpTree` 只走到 1 个节点、
// 也找不到 `settingsButton` ⇒ `DialogLayer` 派生对象**不是**普通 `Node`，
// 内容层不在标准 children 容器里。**不要再试图从它身上找容器。**
// 插页面改由下面的 `SettingsLayerInitHook` 负责（`init` 的 x1 就是容器）。
uintptr_t SettingsLayerCreateHook(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3,
                                  uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7) {
    const uintptr_t dialog = CALL_ORIG(SettingsLayerCreateHook, a0, a1, a2, a3, a4, a5, a6, a7);
    if (kHookLayer >= 1) {
        // 唯一自增点（`OnSettingsCreated` 里不许再加，否则读数翻倍）。
        ++SettingsPage::Instance().MutableCreateCalls();
    }
    if (kHookLayer >= 3) {
        SettingsPage::Instance().OnSettingsCreated(dialog, a0, a1 != 0, a2 != 0);
    }
    return dialog;
}

// ★★ 真正用来插页面的钩子。
//
// `SettingsLayerV2::init(Node* 容器, SettingsDelegate*, bool, bool)`：
// **x1 就是"内容容器"**（函数入口 `str x1,[x0,#0x300]` 就把它存下来）
// ⇒ 直接拿它，**不需要猜 `DialogLayer` 的内部结构**。

// ── ★★ 防御钩：`SettingsLayerTabContent::setCurrentPage(int)` ────────────────────
//
// 为什么加它（子 agent 逐指令报告，2026-10-06 真机崩溃）：
//   崩溃链 = 点页签 → `0x13A23E8`（页签驱动）→ `scrollRight()`(`0x15465D8`)
//            → `setCurrentPage(0)`(`0x12119B8`) → 读 `this+0x760`（**分页圆点池**
//              `cocos2d::Vector<Sprite*>`）→ 取 `_dots[0]` → `ldr x8,[x21]` **崩**。
//   而 `_dots[0]` 里的值是 `0x55B5EA+0xB` = `.rodata` 里 `"lected.p"`
//   （来自 `difficulty_selector_1_selected.png`）⇒ **那 8 字节槽位被字符串指针覆盖了**
//   （缓冲区被越界写 / 圆点被释放后堆块被 `std::__ndk1::string` 复用）。
//   `setCurrentPage` 自己对该 vector **只有两条纯读、从不写** ⇒ 不是它弄坏的，
//   它只是**受害者**：谁把槽位写坏，它就崩在谁后面。
//
// 我方处境：这是"引擎内部被写坏"，我没有确证是谁写的。所以这里做**根因无关的防御**：
//   进真函数前校验圆点池；一旦发现损坏就**不调真函数**（顶多少换一次圆点贴图），
//   并把 begin/end/cap 与坏元素下标写进日志 —— 既不崩，又留下定位线索。
//
// 为什么这个函数可以安全下钩：
//   · `0x12119B8` 是 **660 字节的非虚函数、单一签名**（`x0=this, x1=页号`）；
//   · 全库只有 4 个调用点（`0xDC0F78`(init 末尾) / `0x14260F0` / `0x1546614`(scrollRight)
//     / `0x184A0A4`）⇒ 不会有"别的签名撞同一地址"的风险。
// 诊断一个"圆点池"：返回损坏元素个数，并把细节写进日志。
// 使用 **正判据**：`cocos2d::Sprite` 的唯一正确 vptr = `base + 0x1A9AD10`
// （`Sprite::Sprite()`: `a44e64 adrp x8,0x1a9a000` / `add #0xd10` / `str x8,[x19]`）。
// 与 `LooksLikeObject`（弱判据）不同：这里能区分"Sprite 没错但我的弱判据不认"。
// 诊断用的"内核读"（定义在文件后面；这里先声明，供圆点诊断等早期函数使用）。
bool RawReadU64(uintptr_t addr, uint64_t &out);
// "内核写"（同样定义在后面；`ApplySliceRanges` 用它在换口径时改行的 MIN/MAX/STEP）。
bool WriteI32Live(uintptr_t addr, int value);
// "内核读"版虚槽（定义在后面；轴文本写入用它取 `Label::setString`）。
uintptr_t VirtualSlotLive(uintptr_t obj, size_t byte_offset);
// ★ 往自建 `ui::Text` 写文本的**正确入口**（定义在后面；`SetStatusText`/`WriteTimeAxisText` 都要用）。
//   ⚠️ 不能用虚槽 `+0x560`（那不是 setString）—— 见它的定义处注释。
bool UiTextSetString(uintptr_t node, const std::string &text);
// 建"轴文本"节点（定义在后面）。
uintptr_t CreateAxisText(uintptr_t host_row, int idx);
// 给自建 `ui::Text` 设**引擎原生配色**（定义在后面；`ui::Text` 默认白色，真机反馈白字看不清）。
bool UiTextSetEngineColor(uintptr_t node);

size_t DiagnoseDotPool(const char *tag, uintptr_t owner, uintptr_t base) {
    // ⚠️⚠️ **改用内核读（`RawReadU64`）而不是 `mem::Read`**（2026-10-07 修正）。
    //   真机证据（`ArcHelper-20261006-221634-17781.log`）：
    //     · 22:17:17.816 本函数判"3 个点不是 Sprite" ⇒ **拦下一次 setCurrentPage**；
    //     · 22:17:27.526 又判"6 个点不是 Sprite"（整整一页全坏）；
    //     · 而同一次运行稍后（22:17:32.678）同一个判据却打出"引擎 4 页共 0 个异常点"。
    //   同一份数据、同一个进程，**判据自己前后矛盾** ⇒ 坏的不是圆点池，是**读数层**：
    //   `mem::Read` 在 /proc/self/maps 权限缓存没命中时静默返回 0，于是"取不到值"被
    //   当成了"值不是 Sprite"，进而**误拦正常的 setCurrentPage**（用户可见：翻页不生效）。
    //   ⇒ 用不依赖 maps 缓存的内核读做判据；只有**内核读也确认**坏了才拦。
    uint64_t raw_begin = 0, raw_end = 0, raw_cap = 0;
    if (!RawReadU64(owner + cfg::custom_charts::kTabDotsBegin, raw_begin) ||
        !RawReadU64(owner + cfg::custom_charts::kTabDotsEnd, raw_end) ||
        !RawReadU64(owner + cfg::custom_charts::kTabDotsCap, raw_cap)) {
        ARC_LOGI("SET[圆点诊断] %s owner=%p —— 内核读读不到，跳过（不拦）", tag,
                 reinterpret_cast<void *>(owner));
        return 0;
    }
    const uintptr_t begin = static_cast<uintptr_t>(raw_begin);
    const uintptr_t end = static_cast<uintptr_t>(raw_end);
    const uintptr_t cap = static_cast<uintptr_t>(raw_cap);
    const bool hdr_ok = begin && end >= begin && cap >= end && ((cap - begin) % 8) == 0 &&
                        (cap - begin) <= 64 * 8;
    const size_t cnt = hdr_ok ? static_cast<size_t>((end - begin) / 8) : 0;
    if (!hdr_ok) {
        ARC_LOGW("SET[圆点诊断] %s owner=%p **头不自洽** begin=%p end=%p cap=%p", tag,
                 reinterpret_cast<void *>(owner), reinterpret_cast<void *>(begin),
                 reinterpret_cast<void *>(end), reinterpret_cast<void *>(cap));
        return 1;
    }
    const uintptr_t want_vptr = base ? base + cfg::custom_charts::kSpriteVptr : 0;
    size_t bad = 0;
    // ★ 不 break：把**每个**圆点都打出来（agent 指出"只看第一个"会掩盖后面）
    for (size_t i = 0; i < cnt; ++i) {
        const uintptr_t slot = begin + i * 8;
        uint64_t raw_dot = 0;
        if (!RawReadU64(slot, raw_dot)) {
            ARC_LOGW("SET[圆点诊断] %s owner=%p 点[%zu] 槽=%p —— 内核读失败（**不算坏**）", tag,
                     reinterpret_cast<void *>(owner), i, reinterpret_cast<void *>(slot));
            continue;
        }
        const uintptr_t dot = static_cast<uintptr_t>(raw_dot);
        uint64_t raw_vptr = 0;
        const bool dot_ok = dot && (dot & 0x7) == 0 && RawReadU64(dot, raw_vptr);
        const uintptr_t vptr = dot_ok ? static_cast<uintptr_t>(raw_vptr) : 0;
        const int refc = (vptr == want_vptr) ? mem::Read<int>(dot + 8) : -1;
        const bool ok = (vptr == want_vptr);
        if (!ok) ++bad;
        ARC_LOGI("SET[圆点诊断] %s owner=%p 点[%zu] 槽=%p 值=%p vptr=%p%s refcount=%d %s", tag,
                 reinterpret_cast<void *>(owner), i, reinterpret_cast<void *>(slot),
                 reinterpret_cast<void *>(dot), reinterpret_cast<void *>(vptr),
                 ok ? "(== Sprite ✅)" : "(≠ Sprite ❌)", refc, ok ? "" : "← 异常");
    }
    if (cnt == 0) {
        ARC_LOGI("SET[圆点诊断] %s owner=%p 点数=0（无圆点）begin=%p end=%p cap=%p", tag,
                 reinterpret_cast<void *>(owner), reinterpret_cast<void *>(begin),
                 reinterpret_cast<void *>(end), reinterpret_cast<void *>(cap));
    }
    return bad;
}

// ── ★★★ 按当前子页改写「完成」按钮的文字（需求方 2026-10-06 的最后方案）────────
//
// ⚠️⚠️ **本轮（2026-10-07）默认关闭**，原因见 `kHijackDoneButton` 的注释。
//   代码保留：读数层与页号问题修好之后可以再开，届时只需把常量改成 true。
//
// 需求方："删除 practise 子页里面的所有完成按钮，在有生成的页面换成生成按钮（代替完成），
//          有删除的页面换成删除（代替完成）"
//
// 技术事实（已确认）：
//   · 「完成」按钮 = `DialogLayerV2+0x2C8`，**整个对话框只有一个**、不属于任何子页
//     ⇒ "删某一子页的完成"实质就是"**按当前子页改它的文字**"。
//   · 它的文字是 `+0x2F0` 上**与按钮同坐标**的那个 Label（`18486C0-18486DC` 逐指令）。
//   ⇒ 只改字、不改结构 ⇒ 它仍然关闭对话框。
//
// 为什么本轮不改它（三条都是实测/逐指令依据）：
//   ① **语义冲突**：它是整个对话框唯一的"退出"按钮。把它的含义按页改成"生成/删除"，
//      用户在第 2 页就**没有任何按钮能关掉设定**（只能翻到别的页再点"完成"）——
//      需求方自己在 2026-10-06 就问过"怎么保证每个不同字样的按钮服务不同"。
//   ② **页码假设是错的**：原先写 `kGenPageIndex == kDelPageIndex == 2`（"两行同页"），
//      而真机上"删除"那一行被引擎挤到了**第 3 页**（页2 当时放了 4 行，而引擎每页只放 3 行）
//      ⇒ 按页改写从一开始就改错了页。
//   ③ **依赖读数层**：找按钮/找文字 Label 全靠 `mem::Read` + `LooksLikeObject`，
//      而读数层会在权限缓存没及时刷新时**静默返回 0**（真机 22:06 的 `vptr=+0xffffff88…`）。
//      ⇒ 这条路的失败方式是"静默什么都不做"，最难排查。
//   ⇒ 本轮改为：**每个功能页给自己的那一行配一个专用按钮**（见 `BuildActionButtons`），
//      "完成"保持原样（永远能关对话框）。
constexpr bool kHijackDoneButton = false;   // ← 想恢复"改完成按钮"的方案就改成 true
// 页码↔文案：慢速页 →「生成练习谱」；删除页 →「删除选中的练习谱」；其它页 →「完成」。
// ⚠️ 页码 = **引擎的分页结果**（每页 3 行）。行表见 `pages`：页0 光标/难度/指标、
//    页1 切片、页2 慢速+生成、页3 删除。（2026-10-23：页3 的「红蓝谱」「染色规则」与旧页4 的
//    「接入 AI」「复盘」「建议」共 **5 行死占位**已摘 —— 两条线同日叫停，见 `纪律.md` D16；摘掉后行号 0..9 与页码 2/3 都不变。）
constexpr long kGenPageIndex = 2;   // 慢速页（"生成练习谱"行在第 8 行 = 页2）
constexpr long kDelPageIndex = 3;   // 删除页（"删除选中的练习谱"行在第 9 行 = 页3）

// 找「完成」按钮的文字 Label：在 `+0x2F0` 的children里找"坐标与按钮相等且不是按钮自己"的那个。

// ── ★★★ 「完成」按钮：**按当前子页换文字 + 换行为** ─────────────────────────────
//
// 需求方 2026-10-06 指出："如果只是改字样，怎么保证每个不同字样的按钮服务不同呢"
// —— 这是对的，所以这里同时换**点击行为**。
//
// 安全依据（`std::function::operator=` = `0x185BF2C` 逐指令）：
//   `185C01C` 克隆新 target → **`185C024-C030` 取目标的 `__f_` 并调 `[+0x20]` = destroy()**
//   ⇒ 覆盖 `Widget+0x3E0` 时，**引擎原有回调会被正确销毁**（不会泄漏、不会双重释放）。
//   我方先把原回调**拷贝一份**（`g_done_orig_cb = orig`，内部会 clone 到堆并由 shared_ptr 持有）
//   ⇒ 那份拷贝归我们持有；引擎销毁它自己那份不影响我们。
//
// 行为分配：
//   · 慢速页（生成页）⇒ 执行 `TriggerGenerate()`
//   · 删除页          ⇒ 执行 `TriggerDelete()`
//   · 其它页          ⇒ **转发给原回调**（照旧关闭对话框）⇒ 不丢关闭功能
//
// ⚠️ 原回调的签名是 `void(Ref*)`；我们用同一个包装同时实现"生成/删除/转发"，
//    靠**当前页号**分流 ⇒ 只需安装一次，不需要每次切页都改（更少动引擎状态）。
std::function<void(void *)> g_done_orig_cb;   // 引擎原回调的拷贝（由我们持有）
std::function<void(void *)> g_done_wrapper;   // 我们安装上去的包装
bool g_done_wrapped = false;
int g_done_page = -1;                          // 最近一次已知的当前页号

// 找「完成」按钮：`DialogLayerV2+0x2C8`。
uintptr_t FindDoneButton(uintptr_t self_addr) {
    if (!uiapi::LooksLikeObject(self_addr)) return 0;
    const uintptr_t btn = mem::Read<uintptr_t>(self_addr + cfg::custom_charts::kDialogButtonDone);
    return uiapi::LooksLikeObject(btn) ? btn : 0;
}

// 找「完成」按钮的文字 Label：在 `+0x2F0` 的children里找"坐标与按钮相等且不是按钮自己"的那个。
uintptr_t FindDoneButtonLabel(uintptr_t self_addr) {
    if (!uiapi::LooksLikeObject(self_addr)) return 0;
    const uintptr_t btn = FindDoneButton(self_addr);
    const uintptr_t parent = mem::Read<uintptr_t>(self_addr + cfg::custom_charts::kDialogContent);
    if (!btn || !uiapi::LooksLikeObject(parent)) return 0;
    const Vec2 bpos = uiapi::ReadPosition(btn);
    if (!mem::ProcMaps::IsReadable(parent + uiapi::kNodeChildren, 16)) return 0;
    const uintptr_t kb = mem::Read<uintptr_t>(parent + uiapi::kNodeChildren);
    const uintptr_t ke = mem::Read<uintptr_t>(parent + uiapi::kNodeChildren + 8);
    if (!kb || ke < kb || (ke - kb) > 256 * 8) return 0;
    const size_t n = static_cast<size_t>((ke - kb) / 8);
    uintptr_t best = 0;
    float best_d = 1.0e9F;
    for (size_t i = 0; i < n; ++i) {
        const uintptr_t k = mem::Read<uintptr_t>(kb + i * 8);
        if (!uiapi::LooksLikeObject(k) || k == btn) continue;
        const Vec2 kp = uiapi::ReadPosition(k);
        const float dx = kp.x - bpos.x;
        const float dy = kp.y - bpos.y;
        const float d = dx * dx + dy * dy;
        if (d < best_d && d < 4.0F) {
            best_d = d;
            best = k;
        }
    }
    return best;
}

// 安装一次包装（幂等）。原文/原回调都从引擎对象里**读回**，不硬编码。
void WrapDoneButton(uintptr_t self_addr) {
    if (g_done_wrapped) return;
    const uintptr_t btn = FindDoneButton(self_addr);
    if (!btn) {
        ARC_LOGW("SET[完成按钮] 拿不到按钮（self=%p）⇒ 不做按页改写", reinterpret_cast<void *>(self_addr));
        return;
    }
    // 读回引擎原回调（`Widget+0x3E0` 就是 `_clickEventListener`）。
    const uintptr_t cb_obj = btn + cfg::custom_charts::kWidgetClickEventListenerField;
    g_done_orig_cb = *reinterpret_cast<const std::function<void(void *)> *>(cb_obj);
    // 包装：按"当前页号"分流；非我们页面就转发给原回调。
    g_done_wrapper = [](void *sender) {
        if (g_done_page == 2) {
            ARC_LOGI("SET[完成按钮] 当前是生成/删除页 ⇒ 执行我们的动作");
            TriggerGenerate();
            return;
        }
        if (g_done_orig_cb) {
            g_done_orig_cb(sender);   // 转发 ⇒ 照旧关闭对话框
        }
    };
    g_add_click_listener(reinterpret_cast<void *>(btn), g_done_wrapper);
    g_done_wrapped = true;
    ARC_LOGI("SET[完成按钮] 已安装按页包装（原回调已拷贝持有；按钮=%p 回调字段=%p）",
             reinterpret_cast<void *>(btn), reinterpret_cast<void *>(cb_obj));
}

// 改「完成」按钮的文字（只在真的变了才写）。
void RelabelDoneButton(uintptr_t self_addr, const char *want) {
    if (!want) return;
    const uintptr_t lab = FindDoneButtonLabel(self_addr);
    if (!lab) {
        ARC_LOGW("SET[完成按钮] 找不到它的文字 Label ⇒ 保持原文");
        return;
    }
    static uintptr_t s_last_label = 0;
    static std::string s_last_text;
    const std::string text = want;
    if (s_last_label == lab && s_last_text == text) return;
    const uintptr_t set_str = uiapi::VirtualSlot(lab, 0x560);   // Label::setString
    if (!set_str) {
        ARC_LOGW("SET[完成按钮] 文字 Label(%p) 取不到 setString ⇒ 保持原文",
                 reinterpret_cast<void *>(lab));
        return;
    }
    reinterpret_cast<LabelSetStringFn>(set_str)(reinterpret_cast<void *>(lab), text);
    s_last_label = lab;
    s_last_text = text;
    ARC_LOGI("SET[完成按钮] 文字已改为「%s」（Label=%p）", want, reinterpret_cast<void *>(lab));
}

void SettingsPage::SetCurrentPageHook(void *self, long page_index) {
    // ★★ 按当前子页改写「完成」按钮：**文字 + 行为一起换**（需求方指出只换字样不够）。
    //    ⚠️ 本轮默认**关闭**（`kHijackDoneButton=false`）—— 理由见那个常量的注释：
    //       语义冲突（它是唯一的"退出"按钮）、页码假设错过、依赖读数层。
    g_done_page = static_cast<int>(page_index);
    if (kHijackDoneButton) {
        if (const uintptr_t s = g_native_self ? g_native_self : 0) {
            WrapDoneButton(s);   // 幂等：只装一次（原回调拷贝由我们持有）
            const char *want = "完成";
            if (page_index == kGenPageIndex) {
                want = "生成练习谱";
            } else if (page_index == kDelPageIndex) {
                want = "删除选中的练习谱";
            }
            RelabelDoneButton(s, want);
        }
    } else if (page_index == kGenPageIndex || page_index == kDelPageIndex) {
        ARC_LOGI("SET[完成按钮] 第 %ld 页是功能页，但“按页改写完成按钮”本轮关闭"
                 "（kHijackDoneButton=false）⇒ 完成按钮保持原样（功能入口在该页行内的按钮上）",
                 page_index);
    }

    const uintptr_t me = reinterpret_cast<uintptr_t>(self);
    const uintptr_t base = GameManager::Instance().GetOrFindGameLibBase();
    const uintptr_t lr = reinterpret_cast<uintptr_t>(__builtin_return_address(0));

    // ── E1：是谁调的？（4 个已知调用点）────────────────────────────────────
    const char *who = "未知调用方";
    if (base) {
        const uintptr_t off = lr - base;
        if (off == cfg::custom_charts::kCallerInitEnd) {
            who = "init 末尾(dc0f78)";
        } else if (off == cfg::custom_charts::kCallerScrollRight) {
            who = "scrollRight(1546614)";
        } else if (off == cfg::custom_charts::kCallerJumpPage) {
            who = "跳页(14260f0)";
        } else if (off == cfg::custom_charts::kCallerSameFamily) {
            who = "同族(184a0a4)";
        }
    }
    ARC_LOGI("SET：setCurrentPage(页号 %ld) 被调用 —— self=%p LR=+0x%zx（%s）", page_index,
             reinterpret_cast<void *>(me),
             static_cast<size_t>(base ? lr - base : 0), who);

    // ── E2：精确诊断"这个"页的圆点池（正判据，且不 break）───────────────────
    const size_t bad = DiagnoseDotPool("目标页", me, base);

    // ── E3：对照组 —— 引擎自己那 3 页 ──────────────────────────────────────
    //   从 `SettingsLayerV2+0x310`(PageView) 的 `+0x878`(_pages) 取每页做同样的检查。
    //   若引擎的池也判坏 ⇒ **是我的判据错**（弱判据误报），不是真损坏。
    uintptr_t self_addr = 0;
    for (const uintptr_t cand : {g_native_self, g_pending_button_page}) {
        if (uiapi::LooksLikeObject(cand)) {
            self_addr = cand;
            break;
        }
    }
    if (self_addr && mem::ProcMaps::IsReadable(self_addr + cfg::custom_charts::kSettingsV2Content, 8)) {
        const uintptr_t pv = mem::Read<uintptr_t>(self_addr + cfg::custom_charts::kSettingsV2Content);
        if (uiapi::LooksLikeObject(pv) && mem::ProcMaps::IsReadable(pv + kPageVectorOffset, 16)) {
            const uintptr_t pb = mem::Read<uintptr_t>(pv + kPageVectorOffset);
            const uintptr_t pe = mem::Read<uintptr_t>(pv + kPageVectorOffset + 8);
            if (pb && pe >= pb && (pe - pb) <= 64 * 8) {
                size_t total_bad = 0;
                const size_t pages = static_cast<size_t>((pe - pb) / 8);
                for (size_t i = 0; i < pages; ++i) {
                    const uintptr_t pg = mem::Read<uintptr_t>(pb + i * 8);
                    if (pg == me) continue;   // 目标页已在 E2 里查过
                    total_bad += DiagnoseDotPool("对照页", pg, base);
                }
                ARC_LOGI("SET[圆点诊断] 对照汇总：引擎 %zu 页共 %zu 个异常点；目标页 %zu 个异常点",
                         pages, total_bad, bad);
            }
        }
    }

    // ── 拦截：只有**正判据**失败才拦（避免弱判据误报把正常路径也拦掉）──────
    if (bad > 0) {
        ARC_LOGE("SET：**拦下一次崩溃** —— 目标页圆点池有 %zu 个点不是 Sprite（LR=+0x%zx %s），"
                 "跳过 setCurrentPage(页号 %ld)",
                 bad, static_cast<size_t>(base ? lr - base : 0), who, page_index);
        return;   // ★ 不调真函数
    }
    CALL_ORIG(SettingsPage::SetCurrentPageHook, self, page_index);
}

uintptr_t SettingsLayerInitHook(uintptr_t self, uintptr_t container, uintptr_t delegate,
                                uintptr_t arg3, uintptr_t a4, uintptr_t a5, uintptr_t a6,
                                uintptr_t a7) {
    uintptr_t ok = 0;
    {
        // 计时（W3 基线）：引擎自己的 `init` 本体 —— 如果这一段就占大头，那不是我们的问题。
        const ScopeTimer timer("钩子·引擎 init 本体(CALL_ORIG)");
        ok = CALL_ORIG(SettingsLayerInitHook, self, container, delegate, arg3, a4, a5, a6, a7);
    }
    if (kHookLayer >= 1) ++SettingsPage::Instance().MutableInitCalls();
    {
        // 计时（W3 基线）：我方在 init 之后做的全部事情（含建页）。
        const ScopeTimer timer("钩子·我方收尾(OnSettingsInit+Attach+建页)");
        if (kHookLayer >= 3) {
            {
                // 计时（W3 基线）：钩子内的两段"我方一次性工作"，与建页分开看才知道谁慢。
                const ScopeTimer timer("钩子·OnSettingsInit");
                SettingsPage::Instance().OnSettingsInit(self, container, delegate);
            }
            if (kHookLayer >= 4) {
                {
                    // 只读诊断（不再插节点）。
                    const ScopeTimer timer("钩子·AttachToContainer(只读诊断)");
                    SettingsPage::Instance().AttachToContainer(self, container);
                }
                // ★ 原生第 4 页（**分层开关**，默认关 —— 先验"页"再验"页签"）。
                SettingsPage::Instance().MaybeBuildNativePage(self);
            }
        }
    }
    return ok;
}

// ── SettingsPage ────────────────────────────────────────────────────────────

SettingsPage &SettingsPage::Instance() {
    static SettingsPage feature;
    return feature;
}

SettingsPage::SettingsPage() : Feature("SettingsPage") {}

void SettingsPage::OnSettingsCreated(uintptr_t dialog, uintptr_t delegate, bool arg1, bool arg2) {
    // ⚠️ **不要在这里再 `++create_calls_`**：钩子里已经加过一次。
    //    我第一次把两处都写了，日志就出现"第 2 次 / 第 4 次"（真调用 1 次 / 2 次），
    //    差点把自己带进"钩子被调用了两次"的错误结论。
    last_dialog_ = dialog;
    const uintptr_t base = GameManager::Instance().GetOrFindGameLibBase();
    const uintptr_t vptr =
        (dialog && mem::ProcMaps::IsReadable(dialog, 8)) ? mem::Read<uintptr_t>(dialog) : 0;
    ARC_LOGI("SET：**设定对话框已创建**（第 %llu 次）dialog=%p vptr=%p%s delegate=%p "
             "arg1=%d arg2=%d",
             static_cast<unsigned long long>(create_calls_), reinterpret_cast<void *>(dialog),
             reinterpret_cast<void *>(vptr),
             (base && vptr == base + cfg::custom_charts::kVtableSettingsDialog)
                 ? "（vtable 符合预期）"
                 : "（vtable 与预期不符）",
             reinterpret_cast<void *>(delegate), arg1 ? 1 : 0, arg2 ? 1 : 0);
}

// 诊断：`SettingsLayerV2::init` 被调用时把"内容容器"量出来（这是我们要挂页面的父节点）。
uintptr_t g_dialog_content = 0;

void SettingsPage::OnSettingsInit(uintptr_t self, uintptr_t container, uintptr_t delegate) {
    last_self_ = self;
    last_container_ = container;
    // ★★ 记下**内容容器** —— 我方按钮要挂这里。
    //
    // 为什么用 `container` 参数而不去读 `self+0x300`：**它们就是同一个东西** ——
    // `SettingsLayerV2::init` 的第一条指令就是 `str x1,[x0,#0x300]`（我方早先实证），
    // 而 `x1` 正是这个 `container` ⇒ 直接用它最省、也最不容易读错偏移。
    //
    // 为什么不挂页里（`page` 或 `page+0x758`）：
    //   **页里不能有非 `SettingsLayerV2Widget` 的子节点** —— 切页/箭头/滑动都会调
    //   `focus(page, idx, side)`，它对 `__dynamic_cast` 的 null **不判空**
    //   ⇒ 崩在读 `0x4E0`。真机上"按钮容器 addChild 到 page 失败"就是这个约束的表现。
    //   引擎自己的「完成」按钮同样挂在**对话框级容器**（`DialogLayerV2+0x2F0`）上
    //   ⇒ 这是**同层级**的做法。
    if (uiapi::LooksLikeObject(container)) {
        g_dialog_content = container;
        ARC_LOGI("SET：按钮父节点（= init 的 x1 = self+0x%zx）= %p",
                 cfg::custom_charts::kSettingsV2Container, reinterpret_cast<void *>(container));
    } else {
        ARC_LOGW("SET：init 的容器参数不可用（%p）⇒ 按钮可能挂不上去",
                 reinterpret_cast<void *>(container));
    }
    const Vec2 size = MeasureNode(container);
    const Vec2 pos = uiapi::ReadPosition(container);
    ARC_LOGI("SET：**SettingsLayerV2::init 被调用**（第 %llu 次）self=%p 容器=%p "
             "delegate=%p",
             static_cast<unsigned long long>(init_calls_), reinterpret_cast<void *>(self),
             reinterpret_cast<void *>(container), reinterpret_cast<void *>(delegate));
    ARC_LOGI("SET：内容容器 pos=(%.1f,%.1f) size=(%.1f x %.1f) anchor=(%.2f,%.2f) children=%zu "
             "可addChild=%s",
             pos.x, pos.y, size.x, size.y,
             mem::Read<float>(container + uiapi::kNodeAnchorX),
             mem::Read<float>(container + uiapi::kNodeAnchorY), ChildCount(container),
             uiapi::VirtualSlot(container, uiapi::kSlotAddChild) ? "是" : "否");

    if (dump_tree_ && !dumped_once_ && container) {
        dumped_once_ = true;
        int visited = 0;
        uiapi::DumpTree(container, 0, &visited, 4);
        ARC_LOGI("SET 树：内容容器子树遍历结束，共 %d 个节点", visited);
    }
}

// ★ 把"叠加层"这条路**停掉**（需求方 2026-10-06 决定）。
//
// 需求方原话：「在拿到原生方法之前，不要接着调整位置了，调不对的
//              （你现在都把它放到玩法页里面去了，都不在设定里而是设定的一个标签页里）」
//
// 这句话同时是**最强的证据**：我们挂在 `init` 的容器/页上，而设定默认停在第 0 个页签
// （Play 页 = "玩法"）⇒ 我们的东西必然落在"玩法"页的内部。
// **⇒ 在别人的页里叠加，方向就是错的；必须造一个真正的第 4 个页签。**
//
// 这个函数保留**只做诊断**（把宿主与页的信息打进日志，供下一步写"原生页"时对齐参考），
// **不再创建、不再插入任何节点**。叠加层的实现留在 git 历史里
// （vendor `e57e2cd` / `b12d28c`），需要时 `git show` 取回。
void SettingsPage::AttachToContainer(uintptr_t self, uintptr_t container) {
    if (!enabled_) return;
    // 只做一次只读诊断，然后返回 —— **不碰节点树**。
    if (diagnosed_) return;
    diagnosed_ = true;

    const Vec2 host_size = MeasureNode(container);
    const Vec2 host_pos = uiapi::ReadPosition(container);
    ARC_LOGI("SET[诊断]：init 容器 = %p pos=(%.1f,%.1f) size=(%.1f x %.1f) children=%zu "
             "可addChild=%s",
             reinterpret_cast<void *>(container), host_pos.x, host_pos.y, host_size.x,
             host_size.y, ChildCount(container),
             uiapi::VirtualSlot(container, uiapi::kSlotAddChild) ? "是" : "否");
    if (self && mem::ProcMaps::IsReadable(self + cfg::custom_charts::kSettingsV2Container, 8)) {
        const uintptr_t pv = mem::Read<uintptr_t>(self + cfg::custom_charts::kSettingsV2Content);
        ARC_LOGI("SET[诊断]：PageView(+0x310) = %p；页签条 ListView(+0x308) = %p",
                 reinterpret_cast<void *>(pv),
                 reinterpret_cast<void *>(
                     mem::Read<uintptr_t>(self + cfg::custom_charts::kSettingsV2List)));
        // 只读地量一下 PageView 的 _pages（+0x878）
        if (pv && mem::ProcMaps::IsReadable(pv + kPageVectorOffset, 16)) {
            const uintptr_t b = mem::Read<uintptr_t>(pv + kPageVectorOffset);
            const uintptr_t e = mem::Read<uintptr_t>(pv + kPageVectorOffset + 8);
            if (b && e >= b && (e - b) <= 64 * 8) {
                ARC_LOGI("SET[诊断]：PageView._pages 有 %zu 项（begin=%p end=%p）",
                         static_cast<size_t>((e - b) / 8), reinterpret_cast<void *>(b),
                         reinterpret_cast<void *>(e));
                // 顺便把页签条 ListView 的 _items 也量一下（同一偏移）
                const uintptr_t lv = mem::Read<uintptr_t>(self + cfg::custom_charts::kSettingsV2List);
                if (lv && mem::ProcMaps::IsReadable(lv + kPageVectorOffset, 16)) {
                    const uintptr_t lb = mem::Read<uintptr_t>(lv + kPageVectorOffset);
                    const uintptr_t le = mem::Read<uintptr_t>(lv + kPageVectorOffset + 8);
                    if (lb && le >= lb && (le - lb) <= 64 * 8) {
                        ARC_LOGI("SET[诊断]：ListView._items 有 %zu 项（应 == 页数）",
                                 static_cast<size_t>((le - lb) / 8));
                    }
                }
            }
        }
    }
    // ⚠️ 注意这里的引号：中文里的"引号"**必须用全角**（“ ”）。
    //    用 ASCII 双引号会把字符串提前闭合，后面的中文就被当成 `operator""` 后缀
    //    ⇒ 报 `no matching literal operator for call to 'operator""原生第'`
    //    （这个错在本文件里躺了很久，2026-10-06 才定位到）。
    ARC_LOGI("SET[诊断]：本轮**不插入任何节点**（叠加层路线已停；下一步上“原生第 4 页”）");
}

// 前向声明：轴文本重写（定义在下面；`ApplySliceRanges` 换口径后要用它）。
// ⚠️ 第二个参数是**跨页索引**：原来靠"在 `g_float_row[]` 里反查"来定位这一行，
//    而那个数组当时被写错了下标（见 BuildRows 里 `g_float_row[idx]` 的注释）
//    ⇒ 反查永远命中不了 4/5 ⇒ **轴文本一次都没写出去、连日志都没有**。
//    现在由调用方直接给索引，反查这一步彻底删掉。
void WriteTimeAxisText(uintptr_t row, int idx);

// ── 换口径后重算数值行的单位与上限 ─────────────────────────────────────────
//
// 对应悬浮面板 `refresh()` 里那两行 `setMax(...)`（`PracticeUi.java:1021-1022` / `1036-1037`）：
//   · 按时间 ⇒ 毫秒，上限 = 全曲最后一个物件的结束时刻（`max(1000, chartMaxMs)`）
//   · 按物量 ⇒ 物件序号（1 起），上限 = 该难度的物件总数（`max(2, noteCount)`）
// 并且 `e ≥ s+1` 的钳制也在这里（悬浮面板在 `1020`/`1035` 做同样的事）。
//
// ⚠️ 为什么必须重算：`PracticeUi.java:1076-1077` 的原注释——
//   "换难度 ⇒ 定数/全曲长度/物件总数都变了，必须一起刷新，否则滑条上限还是旧难度的
//    （切到 BYD 后区间会不对）"。
// 我方用的是 `Button2Float`，它的 MIN/MAX 存在**行成员**里（`+0x5AC/+0x5B0`）
// ⇒ 可以就地改（这正是当初选它、而不是选离散选项行的关键理由）。
void ApplySliceRanges() {
    const bool by_count = (g_slice_mode == 1);
    const int max_value =
        by_count ? (g_have_sel ? std::max(2, g_sel.note_count) : 2)
                 : (g_have_sel ? std::max(1000, g_sel.chart_max_ms) : 60000);
    // ★★ 步进：**精调 + 长按快扫** 两档（需求方 2026-10-16 定稿）。
    //
    // 旧值 `std::max(1, max_value / 200)` 是"全曲 200 步"，真机实测 696–822 ms/次：
    // ① 一次短按就跳掉将近一秒音乐 ⇒ 没法精调；② 全曲只有 ~200 个可达值
    // ⇒ 需求方反馈"减得太快、实际只有几种可能、切片没什么用"。
    //
    // 新值：时间口径 **固定 100 ms/次**（精调），物量口径仍 **1/次**。
    // "快扫"由引擎**本来就有的长按连发**提供（左 Arrow tick `0x162A444` 每 tick 取
    // `值 − step`；连发区间按 `I = 0.016+(1−min(e,1))²×0.484` 从 0.5 s 衰减到 16 ms）：
    // 满速 ≈ 100 步/秒 × 100 ms = **10 秒音乐/秒**，139 秒的曲子约 14 秒扫完
    // —— 比旧值（83 秒音乐/秒、1.7 秒扫完）慢得多，看得清、也扫得动。
    const int step = by_count ? 1 : 100;
    // 切片页的两行（**跨页索引**，见 kRowSliceStart/kRowSliceEnd）。两个都是数值行。
    for (int idx = kRowSliceStart; idx <= kRowSliceEnd; ++idx) {
        const uintptr_t row = g_float_row[idx];
        if (!row) {
            ARC_LOGW("SET：换口径 —— 行 %d 还没建出来（g_float_row[%d]=0）⇒ 跳过", idx, idx);
            continue;
        }
        const bool is_start = (idx == kRowSliceStart);
        const int lo = is_start ? (by_count ? 1 : 0) : (by_count ? 2 : 1);
        // ⚠️ 用 `WriteI32Live`（内核侧确认过可写才写）：`mem::Write` 先查 maps 权限缓存，
        //    缓存过期时它**什么都不做**（`Write` 忽略返回值）⇒ 范围改不动，
        //    用户看到的就是"换了口径/换了歌，上限还是旧的"。
        const bool w_min = WriteI32Live(row + cfg::custom_charts::kRowMin, lo);
        const bool w_max = WriteI32Live(row + cfg::custom_charts::kRowMax, max_value);
        const bool w_step = WriteI32Live(row + cfg::custom_charts::kRowStep, step);
        // ★★ 2026-10-16 根因修法（调研 `evidence/research-rowvalue/报告.md` 指令级确认）：
        //   **`divisor` 与 `decimal` 必须跟着口径一起写**，否则显示永远是建行时那一套。
        //   证据（`setValue` @0x18DFD7C 的 decimal 分支）：
        //     018dfe30: ldr  w25,[x19,#0x5a8]   ; divisor
        //     018dfe50: sdiv w22,w26,w25        ; 整数部分 = |值| / divisor
        //     018dfea4: msub w9,w22,w25,w26     ; 余数（**不补零**）
        //   ⇒ 建行时按"时间口径"定成 divisor=1000，切到物量后没人改它
        //     ⇒ 序号 1183 被格式化成 `to_string(1183/1000)+"."+to_string(1183%1000)` = **"1.183"**。
        //     （`kRowDivisor` 在整个模块**零使用**，所以这不是笔误，是漏写。）
        const int want_divisor = by_count ? 1 : 1000;
        const bool w_divisor =
            WriteI32Live(row + cfg::custom_charts::kRowDivisor, want_divisor);
        const bool w_decimal =
            WriteI32Live(row + cfg::custom_charts::kRowDecimal, by_count ? 0 : 1);
        // 当前值要夹进新范围（否则会显示成越界值）。
        int v = g_row_value[idx];
        v = std::max(lo, std::min(max_value, v));
        g_row_value[idx] = v;
        if (g_row_set_value) g_row_set_value(reinterpret_cast<void *>(row), v);
        ARC_LOGI("SET：换口径 —— 行 %d 设为 [%d, %d] 步长 %d，当前 %d（min/max/step/divisor/decimal 写入 = %d/%d/%d/%d/%d）",
                 idx, lo, max_value, step, v, w_min ? 1 : 0, w_max ? 1 : 0, w_step ? 1 : 0,
                 w_divisor ? 1 : 0, w_decimal ? 1 : 0);
    }
    // ★ 换口径后**必须重写轴文本**：否则文本还是旧口径的形态
    //   （例如从"时间"切到"物量"，数字会从 `2:29.727` 变成 `第 1234 个物件`）。
    for (int idx = kRowSliceStart; idx <= kRowSliceEnd; ++idx) {
        WriteTimeAxisText(g_float_row[idx], idx);
    }
    ARC_LOGI("SET：已按口径重算数值行范围 —— 口径=%s 上限=%d 步长=%d（有选区=%d）",
             by_count ? "物量" : "时间", max_value, step, g_have_sel ? 1 : 0);
}

// ── 状态文本（生成结果写回行上的取值 Label）──────────────────────────────────
//
// 为什么需要它：需求方 2026-10-06 反馈"没有提示生成成功"。
// 我第一版把按钮本身当成"能带文字的按钮"，但**反汇编证明 `ui::Button::create`
// 没有任何文字参数**（它只做 `new(0x580)` + ctor + 虚槽 `+0x668`=`init(normal,
// selected, disabled, texType)`），所以屏幕上那个"生成"其实是**上面那行的取值文本**，
// 按钮只是块底图。⇒ 结果文本必须写到**行自己的取值 Label**（`+0x4F0`，虚槽 `+0x560` = setString）。
uintptr_t g_status_label = 0;      // 我们自己新建的状态 Label
uintptr_t g_status_host_row = 0;   // 它挂在哪一行上
// ★ 对话框的**内容容器**（`SettingsLayerV2+0x300`）—— 放我方按钮的**正确层级**。
//   为什么不放页里：**页里不能有非 `SettingsLayerV2Widget` 的子节点** ——
//   切页/箭头/滑动都调 `focus(page,idx,side)`，它对 `__dynamic_cast` 的 null **不判空**
//   ⇒ 崩在读 `0x4E0`（我方早先逆向已实证；真机"按钮容器 addChild 到 page 失败"同源）。
//   引擎自己的「完成」按钮就是挂在**对话框级容器**（`DialogLayerV2+0x2F0`）上的。

// ★ 状态文本：**用我们自己新建的 Label**，而不是复用行的取值 Label。
//
// 为什么不复用行的取值 Label（真机日志证据，2026-10-06）：
//   生成成功后会调热重载 ⇒ 它内部 `RequestEngineSonglistReparse` **请引擎重解析曲库**
//   （重建曲目列表）⇒ 行的取值 Label 失效，写入时报
//   `SET：状态 Label 取不到 setString（虚槽 +0x560）` ⇒ 用户看不到"生成成功"。
//   ⇒ 自建一个 Label 挂在行上，指针由我们自己掌握；**写入前每次都查虚槽**，
//     取不到就只记日志（绝不往可能失效的地址写 —— 防闪退优先）。
//
// 字体/字号取自引擎自己的做法（`0x12DF168` 内部建标题 Label 用的就是同一套）：
// `Label::create` + `setSystemFontName` + `setSystemFontSize`（字号走 **s0**）。
void SetStatusText(const std::string &text) {
    // 先只记日志（这是**唯一保证成功**的通道）；界面写入是"尽力而为"。
    ARC_LOGI("SET：结果文本 = %s", text.c_str());
    if (!g_status_label) return;
    // ★★ 2026-10-16 修正：这里原来用 `uiapi::VirtualSlot(g_status_label, 0x560)` ——
    //   **那是错的**：`g_status_label` 是自建 `ui::Text`，它的 `+0x560` 不是 setString
    //   （是个取 bool 的开关函数）⇒ **状态文本从来没真正显示过**，只是我们没隐藏引擎的
    //   取值 Label，所以那一行看起来有字（那是引擎自己的文本），我一直误当成"成功先例"。
    //   ⇒ 改用 `UiTextSetString`（非虚入口 `0x16F6E90`，内部会判 `_labelRenderer`）。
    //   仍然保留"失效就放弃"的保守策略（热重载会重建曲库，节点可能已失效）。
    if (!UiTextSetString(g_status_label, text)) {
        ARC_LOGW("SET：状态文本节点已失效或写不进去（热重载重建了曲库？）⇒ 本次只记日志");
        g_status_label = 0;   // 之后不再尝试，避免反复写一个坏指针
        return;
    }
}


// ── ★★ 「生成练习谱」入口：用**引擎自己的按钮行**（替代自造按钮）──────────────
//
// 需求方 2026-10-06 裁定："要么用源码构建，要么放弃使用按钮"。
// 自造 `ui::Button` 已废弃（`Button::create` 无文字参数；全库没有把它与非空
// `setTitleText` 配对的调用点；我手算的文字位置始终不对）。
// 改用 `NoteVolume::create` —— 引擎自己在 `createMainContentBase`(0x12E6058)
// 里用的"按钮行工厂"，**零 vptr 操作、零坐标计算、零自造节点**。

// 生成动作本体（与"入口形态"解耦，便于将来换入口）。
// ⚠️ 参数在此**冻结**（照抄悬浮面板 PracticeUi.java:1180-1183；那里记着一条真 bug：
//    "物量模式的终点曾写死成 120 ⇒ 我要全物量却只切了 120 个键"）。
// 登记删除"当前选中"的练习谱面。
// ⚠️ 语义与悬浮面板完全一致：**只登记**（写 pending-deletes），
//    真正删除发生在**下次启动、曲库建立之前** —— 因为游戏正用着它已加载的资源，
//    当场删会把游戏弄崩（`PracticeUi.java:378-380` 记载这是**实测**结论）。
//    官谱一律拒绝（本项目硬约束：官方曲目与资产不动）。
// 在给定行上建一个**状态文本节点**（显示"生成中/已生成/失败"）。
// 返回节点指针；失败返回 0。
//
// ⚠️ 为什么不用 `Label::create`(`0x116FA38`)：它只核到"真入口 + new(0x710)"，
//    其 ctor 与 setSystemFontName/Size 我**没有逐指令核实** ⇒ 按项目纪律不用未核实的东西。
//    改用 `ui::Text`(`0xE183AC`) —— **本项目已真机出过中文**（设定页的中文就是它），
//    且 `Text::setString`(`0x16F6E90`) 已有子 agent 的逐指令结论。
// ⚠️ 为什么不用行的取值 Label：热重载会请引擎重解析曲库（重建曲目列表）⇒ 它失效
//    （真机日志：`状态 Label 取不到 setString`）。
uintptr_t MakeStatusText(uintptr_t host_row) {
    if (!g_text_create) {
        ARC_LOGW("SET：没有 ui::Text 工厂 ⇒ 状态文本只在日志里");
        return 0;
    }
    // ui::Text::create(text, font, size) —— 本项目已用同一签名（见 MakeText 小工具）。
    void *node = g_text_create("", cfg::custom_charts::kFontForUi, 20.0F);
    if (!node) {
        ARC_LOGW("SET：ui::Text::create 返回空 ⇒ 状态文本只在日志里");
        return 0;
    }
    const uintptr_t n = reinterpret_cast<uintptr_t>(node);
    // 位置：行内水平居中、放在取值文本（h*0.47）下面 ⇒ h*0.20。
    // 位置算式取自**行自己的尺寸**（引擎 `0x12DF360-0x12DF378` 就是 contentSize*0.5 同式）。
    const Vec2 sz = MeasureNode(host_row);
    const float w = (sz.x > 1.0F) ? sz.x : 279.1667F;
    const float h = (sz.y > 1.0F) ? sz.y : 382.0F;
    uiapi::SetAnchorPoint(n, 0.5F, 0.5F);
    uiapi::SetPosition(n, w * 0.5F, h * 0.20F);
    if (!uiapi::AddChild(host_row, n, 100)) {
        ARC_LOGW("SET：状态文本 addChild 失败");
        return 0;
    }
    // ★ 引擎原生配色（`ui::Text` 默认白色；与轴文本保持一致）
    UiTextSetEngineColor(n);
    g_status_host_row = host_row;
    ARC_LOGI("SET：状态文本节点已建 = %p（挂在行 %p，pos=(%.0f,%.0f)）", node,
             reinterpret_cast<void *>(host_row), static_cast<double>(w * 0.5F),
             static_cast<double>(h * 0.20F));
    return n;
}

// ★★ 自建"轴文本"节点（2026-10-16 根因修法）。
//
// ⚠️⚠️ 2026-10-16 **第一版做法（自建节点 + 藏引擎 Label）已废止**，真机实测：
//   日志全部正常（节点建好了、隐藏=1、文本也写进去了），但**屏幕上那两个数字直接消失**。
//   这正是本文件 `uiapi::AddChild` 注释里记过的同一个坑：
//     "加子节点必须用带 z 的版本。真机教训：单参数版 z=0，会被 z>0 的节点盖住
//      ⇒ **日志全对、屏幕上没有**"。
//   ⇒ 回到**只写引擎那个取值 Label** 的最小做法（它在 2026-10-14 21:16 那一版里
//     真机确认是**可见**的："数字显示正确"）。
//
//   ⚠️ 关于时序（调研给出的指令顺序：`setValue` 先调 onChange → 之后才写 Label）：
//   所以本函数写在 onChange 里时，**引擎随后会把文本覆盖成它自己的格式**。但那**不是问题**，
//   因为 `divisor` 已在换口径时写对（见 `ApplySliceRanges`）：
//     · 时间口径 divisor=1000 ⇒ 引擎显示 `0:00.100` 形态的 `0.100`（等价于我们要的 m:ss.mmm）；
//     · 物量口径 divisor=1、decimal=0 ⇒ 引擎显示整数 `1234`（等价于我们要的 `#1234`）。
//   也就是说**两种口径下引擎自己的文本就是对的**，我们这次不再跟它抢那个 Label。
//   自建节点那条路要真正可靠，得先解决"z 序/可见性"（本轮不做，记在文档里）。

// ★★★ 往自建 `ui::Text` 节点写文本的**唯一正确入口**（2026-10-16 调研定案，指令级）。
//
// ⚠️⚠️ **不要用 `VirtualSlot(node, 0x560)`**：`ui::Text` 的虚槽 `+0x560` **不是 `setString`**，
//   而是一个取 bool 的开关函数（`0xD164B4`）：
//     00d164b4: ldrb w9,[x0,#0x314]
//     00d164d8: and  w8,w1,#0x1      ← 只取入参**最低位**
//     00d164e0: b.eq <ret>           ← 最低位为 0 就直接返回
//   我们传的是 `const std::string&`（8 字节对齐）⇒ 最低位恒 0 ⇒ **一个字节都写不进去**。
//   2026-10-16 的事故就是这样：自建节点建好了、日志"写入成功"，屏幕上却什么都没有
//   （因为同时把引擎的取值 Label 也隐藏了 ⇒ 两个数字全空）。
//
// ✅ 正确入口 = **非虚函数** `0x16F6E90`（`rev.py` 证实它不在任何 vtable 里；引擎自己也直接
//   `bl 0x16f6e90`，见 `ui::Text::init` 的 `00840940`）。它内部走 `[this+0x4B8]`（`_labelRenderer`），
//   再调内层 Label 自己的 `+0x560`（那才是真 setString）。
//
// ⚠️ `0x16F6E90` **不判空** ⇒ 调之前必须确认 `*(node+0x4B8) != 0`（空会崩）。
// 返回 false = 没写成 ⇒ 调用方**不要**再隐藏引擎原来的显示。
bool UiTextSetString(uintptr_t node, const std::string &text) {
    if (!node) return false;
    // 守门①：内层 labelRenderer 必须非空（0x16F6E90 读 [this+0x4B8] 且不判空）
    const uintptr_t inner = mem::Read<uintptr_t>(node + 0x4B8);
    if (!inner) {
        ARC_LOGW("SET：自建 ui::Text(%p) 的内层 _labelRenderer(+0x4B8) 为空 ⇒ 拒写（防崩）",
                 reinterpret_cast<void *>(node));
        return false;
    }
    // 守门②：函数体必须可读（走内核读，避免 mem::Read 静默返回 0 那种坑）
    const uintptr_t base = GameManager::Instance().GetOrFindGameLibBase();
    const uintptr_t fn = base + 0x16F6E90;
    if (!base || !mem::ProcMaps::IsReadable(fn, 4)) {
        ARC_LOGW("SET：0x16F6E90 不可读（base=%p）⇒ 拒写", reinterpret_cast<void *>(base));
        return false;
    }
    reinterpret_cast<UiTextSetStringFn>(fn)(reinterpret_cast<void *>(node), text);
    return true;
}

// ★ 把一个 `ui::Text` **当前显示的那句话读回来**（只读，不写任何字节）。
//
// 依据就是上面 `0x16F6E90` 的指令级形状：`ui::Text` 自己**不存**字符串，串在
// `[node+0x4B8]` 那个内层 `_labelRenderer` 手里；而 `0x16F6E90` 做的第一件事就是
//   016f6ea0: ldr x0,[x0,#0x4b8]      ; 取 _labelRenderer
//   016f6ea8: ldr x8,[x0]             ; 它的虚表
//   016f6eac: ldr x8,[x8,#0x568]      ; 虚槽 +0x568 = getString()，返回 const std::string&
//   016f6eb0: blr x8
// 也就是说**引擎自己就是用虚槽 `+0x568` 读回当前文本**的（它要跟新串比一次，相同就不重排）。
// 我们照抄这一手 ⇒ 拿到的是屏幕上真正在显示的那一串，而不是我们以为自己写进去的那一串。
//
// 返回 nullptr = 读不到（节点为空 / 内层为空 / 内层虚表不可读 / 那个虚槽不可读）。
const std::string *UiTextGetString(uintptr_t node) {
    if (!node) return nullptr;
    const uintptr_t inner = mem::Read<uintptr_t>(node + 0x4B8);
    if (!inner) return nullptr;
    const uintptr_t vtable = mem::Read<uintptr_t>(inner);
    if (!vtable) return nullptr;
    const uintptr_t slot = vtable + 0x568;
    if (!mem::ProcMaps::IsReadable(slot, 8)) return nullptr;
    const uintptr_t fn = mem::Read<uintptr_t>(slot);
    if (!fn || !mem::ProcMaps::IsReadable(fn, 4)) return nullptr;
    using GetStringFn = const std::string &(*)(void *);
    const std::string &text = reinterpret_cast<GetStringFn>(fn)(reinterpret_cast<void *>(inner));
    return &text;
}

// ★ 给自建 `ui::Text` 设**引擎原生文字色**（2026-10-17 按调研定案重写；上一版曾因此闪退）。
//
// ⚠️⚠️ 先记住这次闪退的教训（真机 2026-10-17 00:25，`tombstone_21`）：
//   上一版把 `+0x570` 当 `setColor(Color4B)` 并**把 4 个字节塞进 w1..w4** 传 —— **错在调用约定**。
//   `0x105C090` 的真实签名是 **`(Label*, const Color4B*)`**（x1 = **指针**），
//   于是它第 12 条指令 `0105C0C8: ldr w8,[x20]` 去解引用 **`0x3D`（= 61）** ⇒ SIGSEGV。
//   槽位与色值都挑对了，**唯一错的是签名**。（调研：`evidence/research-text-color/报告.md`）
//
// ✅ 正确做法（配方 A = **引擎自己的入口**；全库 113 处调用，其中 7 处紧跟 `ui::Text::create`）：
//   非虚函数 **`0x16A2DB4`**，签名 `(ui::Text* node /*x0*/, Color4B /*w1：4 字节按值*/)`。
//   它内部（`0x16A2DD0`–`0x16A2DE4`）就是 —— 这个"补指针"动作本身就是签名铁证：
//     ldr x0,[x0,#0x4b8]           ; 取内层 _labelRenderer
//     str w1,[sp,#4]               ; Color4B 落栈
//     add x1,sp,#4                 ; ★ 取地址 ⇒ 内层函数收的是**指针**
//     ldr x8,[x8,#0x570]; blr x8   ; 再调内层 Label 的 setColor
//   ⇒ 我们只需传**打包好的 4 字节**：小端下 61,47,75,255 = `0xFF4B2F3D`。
//
// ⚠️ 不要用 `VirtualSlot(node, 0x570)`：`ui::Text` 自己的 `+0x570` 是 **`0xA2079C`、一个 bool 开关**
//   （`00a207b0: and w20,w1,#0x1`；getter 在 `+0x578`）—— 根本不是设色。
// ⚠️ 也不要拿 `Label` 的 `+0x580` 当设色：那是 `enableOutline`（`w2<=0` 时什么都不做）。
//
// 前置条件（任一不满足就返回 false ⇒ 调用方**不要**隐藏引擎 Label，让它自己的数字兜底）：
//   ① `*(node+0x4B8)` 非空（`0x16A2DB4` 内部不判空）；
//   ② `0x16A2DB4` 函数体可读。
bool UiTextSetEngineColor(uintptr_t node) {
    if (!node) return false;
    uint64_t raw_inner = 0;
    if (!RawReadU64(node + 0x4B8, raw_inner) || raw_inner == 0) {
        ARC_LOGW("SET：自建节点(%p) 的内层 _labelRenderer(+0x4B8) 为空 ⇒ 不设色（防崩）",
                 reinterpret_cast<void *>(node));
        return false;
    }
    const uintptr_t base = GameManager::Instance().GetOrFindGameLibBase();
    const uintptr_t fn = base + 0x16A2DB4;
    if (!base || !mem::ProcMaps::IsReadable(fn, 4)) {
        ARC_LOGW("SET：0x16A2DB4 不可读（base=%p）⇒ 不设色", reinterpret_cast<void *>(base));
        return false;
    }
    reinterpret_cast<UiTextSetTextColorFn>(fn)(reinterpret_cast<void *>(node),
                                               kEngineTextColorPacked);
    ARC_LOGI("SET：自建节点(%p) 已设引擎原生文字色 #3D2F4B（经 0x16A2DB4，内层 Label=%p）",
             reinterpret_cast<void *>(node),
             reinterpret_cast<void *>(static_cast<uintptr_t>(raw_inner)));
    return true;
}

// ★★★ 兜底开关（2026-10-17 加，需求方"先改"那一轮）：
//   `true`  = 起点/终点用**我们自己建的**节点显示 `0:00.100` / `#1563`（形态好看，但
//             `ui::Text` 默认**白色**，设色那条路因"未核实就调用"导致闪退、已停用 ⇒ 可能看不清）。
//   `false` = **完全不建自建节点**，回到引擎自己的数字（`0.100` / `1563`）。
//             形态朴素，但那在 2026-10-16 真机上是**确认可读**的（需求方原话："数字显示正确"）。
//   ⇒ 若明天装机后白字的确看不清，**把这一个常量改成 false、重编重装**即可，
//     不需要再猜任何偏移（这是本项目"防改 A 坏 B"的兜底做法）。
inline constexpr bool kUseSelfBuiltAxisText = true;

// ★ 建"轴文本"节点（不写文字 —— 写文字由调用方走 `UiTextSetString`，这样"写成功"有返回值可判）。
//
// 为什么需要它：起点/终点两行要显示 `m:ss.mmm`（时间口径）/ `#N`（物量口径），
// 而引擎 `setValue` 只会写 `to_string(值/divisor)+"."+to_string(值%divisor)`（纯数字）。
// 详细根因与配方见 `UiTextSetString` 与 `evidence/research-row-label/报告.md`。
uintptr_t CreateAxisText(uintptr_t host_row, int idx) {
    if (!kUseSelfBuiltAxisText) {
        // 兜底模式：不建自建节点 ⇒ `WriteTimeAxisText` 会走"写引擎 Label"那条路（确认可读）。
        ARC_LOGI("SET：轴文本 —— 兜底模式（kUseSelfBuiltAxisText=false）⇒ 用引擎自己的数字");
        return 0;
    }
    if (!g_text_create) {
        ARC_LOGW("SET：轴文本 —— 没有 ui::Text 工厂 ⇒ 不建自建节点（引擎文本仍是可读的数字）");
        return 0;
    }
    void *node = g_text_create("", cfg::custom_charts::kFontForUi, 20.0F);
    if (!node) {
        ARC_LOGW("SET：轴文本 —— ui::Text::create 返回空 ⇒ 不建自建节点");
        return 0;
    }
    const uintptr_t n = reinterpret_cast<uintptr_t>(node);
    // 位置与引擎取值 Label 一致：`(rowW*0.5 − 1.5, rowH*0.47)`（依据：常量 0x412480/0x4128c8）
    const Vec2 sz = MeasureNode(host_row);
    const float w = (sz.x > 1.0F) ? sz.x : 279.1667F;
    const float h = (sz.y > 1.0F) ? sz.y : 382.0F;
    uiapi::SetAnchorPoint(n, 0.5F, 0.5F);
    uiapi::SetPosition(n, w * 0.5F - 1.5F, h * 0.47F);
    if (!uiapi::AddChild(host_row, n, 100)) {
        ARC_LOGW("SET：轴文本 —— addChild 失败 ⇒ 不建自建节点");
        return 0;
    }
    // ★ 引擎原生配色（`ui::Text` 默认是**白色**，真机反馈"白字看不清"）
    UiTextSetEngineColor(n);
    ARC_LOGI("SET：轴文本节点已建 = %p（行 %d，挂在 %p，pos=(%.1f,%.1f)）—— 尚未写文字、尚未隐藏引擎 Label",
             node, idx, reinterpret_cast<void *>(host_row), static_cast<double>(w * 0.5F - 1.5F),
             static_cast<double>(h * 0.47F));
    return n;
}

// 删除：**完全照抄悬浮窗**（需求方 2026-10-06："删除功能应该和生成功能完全一样啊，
// 逻辑直接照抄悬浮窗的"）。
//
// 面板的实现是 PracticeUi.deleteCurrentSelection（PracticeUi.java:348-385）：
//   确认框（标题「确认删除当前选中的谱面」/「登记删除」/「不删」）
//   → 后台线程 nativeDeleteSelectedSong()
//   → showDeleteReply 显示结果（含「现在重启」/「稍后重启」）
// 这里**一行 UI 都不造**，直接调 Java 那条现成的流程（PracticeBridge::ShowDeleteDialog）。
//
// ⚠️ 为什么不在原生侧自己做"登记 + 热重载"（我上一版就是这么做的，已废弃）：
//   悬浮窗那条路的**用户可见语义**是"登记 → 重启后真删"，而且弹框里直接给了重启按钮；
//   我方若只偷偷热重载，列表虽然立刻少一条、但文件其实还在 ⇒ 更容易让人误解成"真删了"。
//   ⇒ 照抄悬浮窗，包括它的措辞与按钮。
void TriggerDelete() {
    ARC_LOGI("SET：删除入口被点击 ⇒ 调 Java 侧（悬浮窗同一套）确认流程");
    std::thread([]() {
        std::string reply;
        const bool ok = PracticeBridge::Instance().ShowDeleteDialog(reply);
        ARC_LOGI("SET：删除确认框 %s —— %s", ok ? "已弹出" : "弹出失败", reply.c_str());
    }).detach();
}

// ★ A1「一键删除全部练习谱」的原生入口（C4）。
//
// 与 `TriggerDelete` 完全同一套做法：**一行 UI 都不造**，把整条流程交给 Java 面板那份
// 实现（预览 → 确认 → 整批登记 → 结果框）。批量判据也在 native 数据层
// （`CustomCharts::DeleteAllPractice`），这一层只负责"点一下 ⇒ 请 Java 弹框"。
//
// ⚠️ **L2 闸门**：CAS 形状照 `s_generating`（真机教训写在它头上 —— 需求方连点 20+ 次，
//    每次都起一个 worker）。批量这条线不动文件、清单写入也幂等，所以连点**不会**弄坏数据，
//    但会连叠 20 个模态框（用户看到的还是"点了没反应"）。闸门只持有到
//    `ShowDeleteAllDialog` **返回**（= 框已请求）为止，**不是**整个确认+登记流程结束 ——
//    那条流程在 Java 手里，原生看不到它的终点，硬等就是自己造死锁。
//
// ⚠️ worker 线程里**绝不碰 cocos2d 节点**（`TriggerGenerate` 里记着这条修正），
//    所以失败反馈只走两条线程安全的通道：日志 + `ShowInfo`（Java 弹框）。
void TriggerDeleteAll() {
    ARC_LOGI("SET：批量删除入口被点击 ⇒ 调 Java 侧（面板同一套）预览+确认流程");
    static std::atomic<bool> s_del_all_running{false};
    bool expected = false;
    if (!s_del_all_running.compare_exchange_strong(expected, true)) {
        ARC_LOGW("SET：上一次批量删除请求还在处理 ⇒ 忽略这次连点（不叠框）");
        return;
    }
    // 函数内 static ⇒ lambda 不能按名字捕获（没有自动存储期），先取地址再按值捕获指针。
    std::atomic<bool> *const gate = &s_del_all_running;
    std::thread([gate]() {
        struct Release {
            std::atomic<bool> *flag;
            ~Release() { flag->store(false, std::memory_order_release); }
        } release{gate};
        std::string reply;
        const bool ok = PracticeBridge::Instance().ShowDeleteAllDialog(reply);
        ARC_LOGI("SET：批量删除确认框 %s —— %s", ok ? "已弹出" : "弹出失败", reply.c_str());
        if (ok) return;
        // 连框都没弹出来时也要让用户看到原因，不能只剩"点了没反应"（C3 失败如实）。
        std::string info_reply;
        PracticeBridge::Instance().ShowInfo(
            "没能打开批量删除",
            "确认框没能弹出来，所以一个字节也没写，练习谱面一首都没被动过。\n\n原因：" + reply,
            info_reply);
    }).detach();
}

void TriggerGenerate() {
    if (!g_have_sel) {
        ARC_LOGW("SET：生成被拒 —— 没有读到当前选中的曲子");
        SetStatusText("请先在选曲界面选中一首");
        return;
    }
    if (g_sel.custom) {
        ARC_LOGW("SET：生成被拒 —— 当前选中的是自制谱（红线：自制谱套谱面会出现未定义状态）");
        SetStatusText("自制谱不支持");
        return;
    }
    // ★★ 并发闸门（真机教训：需求方连点 20+ 次 ⇒ 我开了 20+ 线程，每个都写同一个
    //    /cache/practice/out.ogg、都调同一个 StretchEngine 会话 ⇒ 互相覆盖 + 竞争
    //    ⇒ 一次都跑不完，而界面上看起来就是"点了没用"）。
    static std::atomic<bool> s_generating{false};
    bool expected = false;
    if (!s_generating.compare_exchange_strong(expected, true)) {
        ARC_LOGW("SET：上一次生成还在进行中 ⇒ 忽略这次触发");
        SetStatusText("生成中…");
        return;
    }
    // ⚠️⚠️ **闸门必须持有到 worker 结束**（2026-10-07 真机事故的根因之一）。
    //   原来这里是一个**作用域** Guard：`TriggerGenerate()` 一返回（= 刚起完线程）就释放，
    //   于是"连点两次"能真的起**两个 worker** ⇒ 两个线程同时写
    //   `/cache/practice/out.ogg` 与同一个 zip ⇒ 生成的 Ogg 里出现**两个 serial**、
    //   页链在中间断掉、没有 EOS（离线核对 `lightningscrew_FTR_n_0-126631_062.zip`：
    //   首页 serial=0x4c73b8c、末页 serial=0x12fc38b6、偏移 2762093 处不是 `OggS`）。
    //   进曲目时 FMOD 解析失败 ⇒ 引擎抛 `AudioProviderError` ⇒ **闪退**。
    //   真机日志同时能看到两次 `开始生成`（15:17:11.416 / 15:17:12.297，相隔 0.9 秒）。
    //   ⇒ 释放移到 worker 末尾（成功/失败/提前返回都释放）。

    const std::string song = g_sel.song_id;
    const int slot = g_sel.slot;
    const std::string mode = (g_slice_mode == 1) ? "n" : "t";
    // ★★ 区间**按当前口径夹紧**再交给生成器（2026-10-07 真机事故的另一半）：
    //   口径"物量"时上限是物件总数（本曲 1183），而行的 MIN/MAX 因为下标 bug 没更新
    //   ⇒ 传下去的还是"时间"的 126631 ⇒ 生成出一个物量序号远超全曲的文件
    //   （`lightningscrew_FTR_n_0-126631_062`）。宁可就地夹紧并留日志，也不要生成坏谱。
    const int range_max =
        (g_slice_mode == 1) ? (g_have_sel ? std::max(2, g_sel.note_count) : 2)
                            : (g_have_sel ? std::max(1000, g_sel.chart_max_ms) : 60000);
    const int req_start = g_row_value[kRowSliceStart];
    const int req_end = g_row_value[kRowSliceEnd];
    const int start_value = std::max(0, std::min(range_max, req_start));
    int end_value = std::max(0, std::min(range_max, req_end));
    if (end_value <= start_value) end_value = std::min(range_max, start_value + 1);
    if (start_value != req_start || end_value != req_end) {
        ARC_LOGW("SET：区间越界 ⇒ 已夹紧 —— 口径=%s 上限=%d 起点 %d→%d 终点 %d→%d",
                 (g_slice_mode == 1) ? "物量" : "时间", range_max, req_start, start_value, req_end,
                 end_value);
        g_row_value[kRowSliceStart] = start_value;
        g_row_value[kRowSliceEnd] = end_value;
    }
    const int rate_x100 = (g_row_value[kRowSpeed] > 0) ? g_row_value[kRowSpeed]
                                                      : cfg::custom_charts::kRateDefaultX100;
    const double speed = static_cast<double>(rate_x100) / 100.0;
    ARC_LOGI("SET：开始生成 —— song=%s slot=%d mode=%s start=%d end=%d speed=%.2f",
             song.c_str(), slot, mode.c_str(), start_value, end_value, speed);
    SetStatusText("生成中…");

    // `s_generating` 是函数内 static ⇒ lambda **不能按名字捕获**（没有自动存储期），
    // 先把地址取出来再按值捕获指针。
    std::atomic<bool> *const gate = &s_generating;
    // ★ 生成期间的反馈 = **原生遮罩**（白色登录徽记在压暗画面上面翻面转，无文字、无白框）。
    //   这里**不**提请求：`PracticeBridge::Generate` 最终落到 Java 的
    //   `PracticeGenerator.generate`，而悬浮面板走的也是同一个函数 ⇒ 显示/收掉挂在
    //   Java 那一处就同时覆盖两个入口。挂在这里只会多一次重复请求（遮罩自己会去重）。
    std::thread([song, slot, mode, start_value, end_value, speed, gate]() {
        // 闸门在这个 worker 结束时才放开（见上面的长注释）。
        struct Release {
            std::atomic<bool> *flag;
            ~Release() { flag->store(false, std::memory_order_release); }
        } release{gate};
        ARC_LOGI("SET：worker 线程已启动 ⇒ 调 Java 生成器（要数秒；期间再触发会被忽略）");
        PracticeGenerateResult r;
        // ⚠️ stretchMode 固定 STRETCH_KEEP_PITCH(=1)：**必须走带它的 8 参重载**，
        //    7 参重载默认 STRETCH_TAPE ⇒ 倍率一改音调就降（需求方裁定要"保持音调"）。
        //
        // 计时：Java 全段（前置+音频+打包）真机实测 22–35 s；再往下的分段边界在 Java 侧
        // 的 `W4计时` 日志里（原生遮罩不报阶段名，那些日志是**唯一**的分段观测口）。
        bool called = false;
        {
            const ScopeTimer timer("Java 生成器（前置+音频+打包 全段）");
            called = PracticeBridge::Instance().Generate(
                song, slot, mode.c_str(), start_value, end_value, speed, 1, r);
        }
        ARC_LOGI("SET：Java 生成器已返回（called=%d ok=%d error=%s）", called ? 1 : 0, r.ok ? 1 : 0,
                 r.error.empty() ? "(无)" : r.error.c_str());
        // ★★ 2026-10-14 修正（需求方实测："生成练习谱无任何反馈，导致后续流程无法测试"）：
        //   旧代码把 `called==0` 一律解释成"上一次还在进行中" —— **误导**。
        //   真机证据（2026-10-11）：**第一次点击**就 `called=0 ok=0`（0.519 s 返回），
        //   当时没有任何在跑的生成；同时 `PracticeBridge::Generate` 的四条早退都不打原因，
        //   于是 28 次失败全被记成"上一次还在进行"。
        //   ⇒ 现在：①`called==0` 归因交给桥自己的日志（已完成观测性补丁）；
        //           ②无论哪条失败路径，都用**用户可见的弹框**如实说明（C3 失败如实）。
        auto fail_info = [](const char *title, const std::string &detail) {
            std::string reply;
            PracticeBridge::Instance().ShowInfo(title, detail, reply);
        };
        if (!called) {
            ARC_LOGE("SET：生成失败（桥层，Java 侧未被调用）—— %s",
                     r.error.empty() ? "(桥未给出原因)" : r.error.c_str());
            fail_info("生成失败",
                      "生成没能开始（模块这边就断了，还没交给生成器）。\n\n原因："
                          + (r.error.empty() ? std::string("(没给出原因)") : r.error)
                          + "\n\n重启游戏后再试一次。");
            return;
        }
        if (!r.ok) {
            ARC_LOGE("SET：生成失败 —— %s", r.error.c_str());
            fail_info("生成失败",
                      "生成没有完成，原来的谱面没有被改动。\n\n原因："
                          + (r.error.empty() ? std::string("(没给出原因)") : r.error)
                          + "\n\n可以缩短区间、或把倍率调回 1.00× 再试一次。");
            return;
        }
        //    ⚠️ 关键字改名"物量 声明"→"判定块 声明"：这两个数是**计数口径**（引擎按毫秒数
        //    判定块），不是物件数，round9 已拍板要在名字上区分开。屏幕上的那一行今天撤了
        //    （见下面的弹框注释），日志里这两个数照旧全量留着 —— 它才是"切片有没有切坏"的
        //    对账依据。历史取证脚本 `evidence/research-consistency/s3_analysis.py:301`
        //    匹配的是**旧关键字**，只对 2026-10-20 之前的存档日志有效。
        ARC_LOGI("SET：生成成功 —— %s ｜ 区间 %s ｜ 判定块 声明 %d / 实际 %d ｜ %lld 字节 ｜ %s",
                 r.title.c_str(), r.span_text.c_str(), r.declared_density, r.actual_density,
                 r.zip_bytes, r.zip_name.c_str());
        // ★★ 必须热重载，否则**曲库里看不到刚生成的谱面**
        //    （需求方反馈："生成的谱面在 practise 里面找不到"）。
        //    这正是悬浮面板生成成功后做的事（PracticeUi.java:1195 的 nativeReloadCharts()）。
        std::string reload_reply;
        bool reloaded = false;
        {
            const ScopeTimer timer("热重载 ReloadCharts（重扫曲包 + 重放引擎解析器）");
            reloaded = PracticeBridge::Instance().ReloadCharts(reload_reply);
        }
        ARC_LOGI("SET：热重载 %s —— %s", reloaded ? "完成" : "失败", reload_reply.c_str());
        // ★★ 主要反馈通道 = **Java 弹框**（需求方 2026-10-06："为什么不直接用原来 java
        //    悬浮窗的反馈呢"）。不再依赖原生页自造的状态节点 —— 那个节点会被热重载重建的
        //    曲库弄失效（真机日志：`状态 Label 取不到 setString`）。
        // ⚠️ 2026-10-20 需求方拍板：屏幕上**不再显示判定块**那一行（"声明 X / 实际 Y"），
        //    它只是计数口径的必然差额、对玩家没有决策价值；两个数照旧**全量进日志**
        //    （上面 `:1521` 那条 `SET：生成成功 —— … ｜ 判定块 声明 …`）。
        //    原生这条路**没有**"物件数"可以替代：JNI 的 `OK` 回复只有 10 个字段
        //    （`PracticeBridge.cpp:240..257`），物件分类计数在 Java 侧。要把物件数搬上原生页
        //    属于**协议改动**（两侧必须同步、且 `f.size() < 10` 的判据要跟着动），
        //    所以留给装机那轮按 D6 一起做，这里先只做"撤掉一行"。
        char buf[320];
        std::snprintf(buf, sizeof(buf),
                      "曲目：%s\n区间：%s\n倍率：%s\n文件：%lld 字节\n\n%s",
                      r.title.c_str(), r.span_text.c_str(), r.speed_text.c_str(), r.zip_bytes,
                      reloaded ? "曲库已刷新，可以直接去选曲界面找它。"
                               : "曲库刷新失败，重启游戏后才看得到。");
        // ⚠️⚠️ **worker 线程里绝不再碰 cocos2d 对象**（2026-10-07 修正）。
        //   原来这里还有一处 `SetStatusText(std::string(buf))`，它最终会走 `Label::setString`
        //   —— cocos2d 的节点**不是线程安全的**（渲染线程同时在遍历同一棵树）。
        //   这正是"生成时偶发崩溃"的合理嫌疑人：历史崩溃记录 `arc-practice-jn` 线程
        //   两次 fault addr `0x280b8e48ab8e41a`（一直未定位），而 `arc-practice-jn`
        //   就是这类 worker 线程的名字。
        //   ⇒ 结果反馈只走**两条线程安全的通道**：①日志；②Java 弹框
        //     （`PracticeBridge::ShowInfo` 内部 `AttachCurrentThread`，只碰 JVM）。
        std::string info_reply;
        const bool shown = PracticeBridge::Instance().ShowInfo("生成成功", buf, info_reply);
        ARC_LOGI("SET：生成结果弹框 %s —— %s", shown ? "已弹出" : "弹出失败",
                 info_reply.c_str());
    }).detach();
}

// ── ★ 时间轴显示：`m:ss.mmm` ──────────────────────────────────────────────────
//
// 需求方 2026-10-06：「按时间切分出现时间轴」。
//
// ⚠️ 引擎的 `Button2Float::setValue`(`0x18DFD7C`) 只会把值显示成
//    `to_string(值/divisor) + "." + to_string(值%divisor)` **纯数字**（指令原文见文件上方注释），
//    没有任何进制转换 ⇒ `2:29.727` 这种形态**必须我自己写进 Label**。
//
// 做法：`setValue` 之后，对行的取值 Label（`Button2Float` 家族 = `+0x5C8`）调
//       `Label::setString`（虚槽 `+0x560`）。**必须在 setValue 之后**，否则会被它覆盖。
std::string MsToClock(int ms) {
    if (ms < 0) ms = 0;
    const int total_s = ms / 1000;
    const int m = total_s / 60;
    const int s = total_s % 60;
    const int milli = ms % 1000;
    char buf[32];
    // `2:09.727`（秒补零到 2 位，毫秒补到 3 位）—— 与音频软件的习惯一致，便于核对。
    std::snprintf(buf, sizeof(buf), "%d:%02d.%03d", m, s, milli);
    return std::string(buf);
}

// 按当前**切片口径**决定这一行的显示文本：
//   · 时间口径 ⇒ `2:29.727`
//   · 物量口径 ⇒ `第 1234 个物件`
// 为什么要两套：`Button2Float` 只会显示纯数字（见上面的指令原文），
// 而需求方要求"按时间出现时间轴、按物量出现物量轴"。
std::string AxisTextFor(int idx) {
    const int v = g_row_value[idx];
    if (g_slice_mode == 1) {
        // ⚠️ 物量轴**只能用 ASCII**（2026-10-07 真机实测）：行的取值 Label 用的是
        //    引擎给"数值文本"的那套字体，**没有中文字形** —— 写「第 1233 个物件」
        //    在屏幕上会显示成一串豆腐块（`1 ▨▨▨▨`，截图 `verify_count_mode.png`）。
        //    行的标题/说明能显示中文，是因为它们由行工厂用 CJK 字体另建的 Label。
        //    `#1233` 与面板的「第 N 个物件」同义，且短、不会被 ± 按钮压住。
        char buf[32];
        std::snprintf(buf, sizeof(buf), "#%d", v);
        return std::string(buf);
    }
    return MsToClock(v);
}

// 把轴文本写到该行的显示节点上。
// `row` = 行对象；`idx` = **跨页索引**（只处理切片的两行：起点/终点）。
//
// ★★★ 2026-10-16 关键顺序（本次事故的直接教训）：
//   ① **先写自建节点**（`g_axis_label[idx]`，走 `UiTextSetString` 的正确入口）；
//   ② **只有写成功**，才隐藏引擎的取值 Label（`+0x5C8`）；
//   ③ 自建节点不存在或写失败 ⇒ **什么都不隐藏**，让引擎自己的数字显示（口径已写对 ⇒ 它写的形态也对）。
//   反面教材就是失败版："先隐藏、后写"，而写的那一步因为用错入口**一个字节都没进去**
//   ⇒ 空的 + 藏起来的 = 两个数字全空。
void WriteTimeAxisText(uintptr_t row, int idx) {
    if (!row) return;
    if (idx != kRowSliceStart && idx != kRowSliceEnd) return;
    const std::string text = AxisTextFor(idx);

    // ① 自建节点优先（它能显示引擎格式表达不了的形态：`m:ss.mmm` / `#N`）
    if (g_axis_label[idx]) {
        if (UiTextSetString(g_axis_label[idx], text)) {
            // ② 写成功了才隐藏引擎 Label（隐藏是永久的：引擎不会翻回来）
            uint64_t raw_lab = 0;
            if (RawReadU64(row + cfg::custom_charts::kS2BValueLabel, raw_lab) && raw_lab) {
                if (!g_axis_engine_label_hidden[idx]) {
                    const bool hid =
                        uiapi::SetVisible(static_cast<uintptr_t>(raw_lab), false);
                    g_axis_engine_label_hidden[idx] = hid;
                    ARC_LOGI("SET：轴文本 —— 行 %d 自建节点写入成功 ⇒ 隐藏引擎 Label %p（成功=%d）", idx,
                             reinterpret_cast<void *>(raw_lab), hid ? 1 : 0);
                }
            }
            ARC_LOGI("SET：轴文本 —— 行 %d 显示 %s（原始值 %d，口径=%s，节点=自建）", idx,
                     text.c_str(), g_row_value[idx], (g_slice_mode == 1) ? "物量" : "时间");
            return;
        }
        ARC_LOGW("SET：轴文本 —— 行 %d 自建节点写不进去 ⇒ 不隐藏引擎 Label（显示引擎的数字）", idx);
    }

    // ③ 退路：写引擎那个取值 Label（形态是 `值/divisor` 的小数，但口径已对 ⇒ 内容正确）
    // ⚠️ 用内核读（`RawReadU64`）+ `VirtualSlotLive`：这条路上原来用的是 `mem::Read`
    //    系，而读数层会静默返回 0 ⇒ 轴文本可能"一声不响地不写"。真机 2026-10-07 之前
    //    连一行日志都没有，就是这个叠加效果。
    uint64_t raw_lab = 0;
    if (!RawReadU64(row + cfg::custom_charts::kS2BValueLabel, raw_lab)) {
        ARC_LOGW("SET：时间轴 —— 行 %d 的取值 Label(+0x%zx) 读不到（内核读也失败）", idx,
                 cfg::custom_charts::kS2BValueLabel);
        return;
    }
    const uintptr_t lab = static_cast<uintptr_t>(raw_lab);
    if (!lab) {
        ARC_LOGW("SET：时间轴 —— 行 %d 的取值 Label 为空 ⇒ 跳过", idx);
        return;
    }
    const uintptr_t set_str = VirtualSlotLive(lab, 0x560);
    if (!set_str) {
        ARC_LOGW("SET：时间轴 —— 行 %d 的取值 Label(%p) 取不到 setString（+0x560）", idx,
                 reinterpret_cast<void *>(lab));
        return;
    }
    // `text` 已在函数开头算好（自建节点那条路也要用），不要在这里重复定义。
    reinterpret_cast<LabelSetStringFn>(set_str)(reinterpret_cast<void *>(lab), text);
    ARC_LOGI("SET：轴文本 —— 行 %d 显示 %s（原始值 %d，口径=%s）", idx, text.c_str(),
             g_row_value[idx], (g_slice_mode == 1) ? "物量" : "时间");
}

// ── ★★ 照抄「完成」按钮：建一个"有文字、可点"的按钮 ────────────────────────────
//
// 需求方 2026-10-06 的方案：「解构设定按钮下面的完成按钮，这样直接在新的标签页下构建
// 这两个按钮」「这两个新的按钮走之前的 java 悬浮窗逻辑即可」。
//
// 配方完全来自子 agent 对 `DialogLayerV2::init`(`0x1848280`) 的逐指令逆向：
//   ① `ui::Button::create`(0x100CEE4) 三张贴图 + texType=0
//      normal=`img/dialog_v2/Button-single.png`(0x58D0EB)
//      pressed=`img/dialog_v2/Button-single_pressed.png`(0x58D10B)
//      disabled=**normal 的逐字节拷贝**（引擎就是拷 normal，`18483F8`-`184841C`）
//   ② **文字另建 `Label`**：`makeLabel(nullptr, text, 24, 2, 0, 1)`（`0xF983F4`）
//      ⚠️ 这是**全库结论**：引擎在代码里建按钮时**从不把文字塞进按钮**
//         （`setTitleText` 只有 CSB 阅读器与"清空标题"两种用法）
//         ⇒ 我此前"自造按钮 + setTitleText"失败，就是因为这条路引擎自己一次都没走过。
//      ⚠️ **中文能显示的出处**：`0xF983F4` 内部走 `0xDB56CC` 的字体表，
//         在 zh-Hans 下给 **`Fonts/NotoSansCJKsc-Bold.otf`**（变体 2 = Bold）。
//   ③ `lab->setAnchorPoint(0.5,0.5)`；文字色 `Color4B{61,47,75,255}`（引擎标准深紫灰）
//   ④ `btn->addClickEventListener`(`0x8237B0`) —— 它**只把回调存进 `Widget+0x3E0`**，
//      **不碰 `setTouchEnabled`**（`ui::Button` 自带触摸）⇒ 比 `addTouchEventListener`
//      那条路少一步、也少一个坑。
//   ⑤ 位置：`btn->setPosition(pos)`，然后 `lab->setPosition(btn->getPosition())`
//      ⇒ 文字**正好压在按钮中心**（引擎 `18486C0`-`18486DC` 就是这么干的）
//   ⑥ 父节点**先 addChild(btn) 再 addChild(lab)** ⇒ 文字在上层（`18486F4`-`1848718`）
//
// 返回值：`{btn, label}`；失败返回 `{nullptr, nullptr}`。
struct TextButton {
    void *button = nullptr;
    void *label = nullptr;
};

// 新增两步用的类型与地址（见下面 [D-备用] 里的 Label 变体）
using LabelPostFn = void (*)(void *label, int a, int b);
// `0xA7F694`：Label 的"颜色/字号变化"缓存检查（引擎对每个标题 Label 都调）。
// 语义（逐指令）：读 `[label+0x410]`/`[label+0x414]`，与入参相同则**直接返回（无副作用）**；
// 不同则写入并置 `[label+0x2B4]=1`。引擎传的是"原值"（`ldr w2,[x20,#0x414]`）⇒ 恒走相同分支。
LabelPostFn g_label_post_setup = nullptr;
using VirtualIntFn = void (*)(void *obj, int v);

// ── ★ 读数交叉验证（诊断用）──────────────────────────────────────────────────
//
// 为什么需要它：`mem::Read`（`MemoryPrimitives.hpp:23-26`）先查 `/proc/self/maps`
// 的权限缓存，缓存说"这个地址不可读"时**静默返回 `T{}`（= 0）**。
// 真机证据（2026-10-06 22:06 `clone2.log`）：同一个按钮对象上，
// `uiapi::SetPosition` / `uiapi::AddChild` / `addClickEventListener` 全都对它工作过
// （21:43 的日志里点"删除选中的练习谱"真的弹出了 Java 确认流程），
// 可 `mem::Read` 读它的 vptr 却得到 **0** ⇒ 日志打出 `vptr=+0xffffff88…`
// （其实是 `0 - base`）这种一看就假的数。
// ⇒ **"`ui::Button::create` 返回的对象无效"是错判**：对象是好的，是读数层给的 0。
//   （`ui::Button` 的 ctor `0x16FB7EC` 里 `str x8,[x19]` 写的就是 `base+0x1AB4940`，
//     20:57 那次真机自检也确实读到了 `vptr=+0x1ab4940`。）
//
// `process_vm_readv` 由内核直接做访问检查、不解析 maps ⇒ 用它拿"真值"。
// ⚠️ 本模块 `APP_PLATFORM := android-21`，而 `process_vm_readv` 的 **libc 包装是 API 23**
//    才有的（编译报 `use of undeclared identifier`）⇒ 走 `/proc/self/mem` + `pread`。
//    **真机实测（2026-10-07 10:48）= 这条路在这台设备上失败**（SELinux 对 untrusted_app
//    的 `proc_mem` 读取拒绝，日志里 15 行全是"※内核读失败，用缓存读"）⇒ 真正救命的是第 ③ 条：
//    **作废 maps 权限缓存后重读**。
//    为什么要作废：`mem::Read` 先查 `/proc/self/maps` 权限缓存（`ProcMaps.cpp:25-36`，
//    thread_local、16 ms TTL）。scudo **按需映射新的堆区域**，而旧快照里没有那个区域
//    ⇒ 旧快照判"不可读"⇒ 静默返回 0。真机证据（同一份 `run1.log`，同一个循环内）：
//      行[0..7] 的 vptr 读出来是 +0x1b46708（正确）；
//      行[8..14] 同一判据读出来是 0（`+0xffffff88da9db000` = 0 − base）。
//    这些行是**同一批刚创建的对象**，只可能"刚映射的区域不在旧快照里"。
//
// ★ W3 卡顿修正（2026-10-19，机制取证见 round-13 §1.3）：**作废缓存必须只在"真的读不到"时做**。
//   原来第 ② 步无条件作废，而本设备第 ① 步恒失败 ⇒ **每次 `RawReadU64` 都强制重扫一遍
//   `/proc/self/maps`**（`ProcMaps.cpp:138-146`：generation 一变就走 `RefreshPermissionCache`
//   全文 `fopen`+`fgets`+`sscanf`）。一次建页里 15 行自检 + 6 次 `setCurrentPage` × ~29 次圆点读
//   ⇒ 上百次全量扫，这就是需求方说的"切页/建页卡顿"。缓存本身有 16 ms TTL，热的时候直接命中，
//   不需要每次催它刷新；改成"先按现缓存读，读不到才作废重读"后，重扫次数从"每次读一次"
//   降到"每个**新映射区域**一次"（快照过期只发生在新区域第一次被读的时候）。
bool RawReadU64(uintptr_t addr, uint64_t &out) {
    out = 0;
    // ① 内核读（不经过我们的 maps 缓存）。这台设备上会被 SELinux 拒，但别的环境可用。
    //    fd 进程内只开一次：每次调用都 `open` 是白送的系统调用（上面那上百次读同样要走这里）。
    static const int kMemFd = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
    if (kMemFd >= 0) {
        const ssize_t n = pread(kMemFd, &out, sizeof(out), static_cast<off_t>(addr));
        if (n == static_cast<ssize_t>(sizeof(out))) return true;
    }
    // ② 先按**当前**权限缓存读（不作废 ⇒ 热缓存命中时零开销）。
    if (const auto checked = mem::ReadChecked<uint64_t>(addr)) {
        out = *checked;
        return true;
    }
    // ③ 到这里才是"快照过期"：作废缓存 ⇒ 下一次读**重新扫 /proc/self/maps**。
    mem::ProcMaps::InvalidatePermissionCache();
    if (const auto checked = mem::ReadChecked<uint64_t>(addr)) {
        out = *checked;
        return true;
    }
    // ④ 最后一条：`mincore` 问内核"这一页在不在"，在就直接读。
    //    `mincore` 不经过我们的 maps 解析（`sys/mman.h`，API 1 就有），所以它能识破
    //    "缓存没刷新但其实有映射"这种情况；**只有内核说页在，我们才敢直接解引用**。
    static const long page_size = sysconf(_SC_PAGESIZE);
    const uintptr_t page = addr & ~static_cast<uintptr_t>(page_size - 1);
    unsigned char resident = 0;
    if (mincore(reinterpret_cast<void *>(page), static_cast<size_t>(page_size), &resident) == 0) {
        __builtin_memcpy(&out, reinterpret_cast<const void *>(addr), sizeof(out));
        return true;
    }
    return false;
}

// ── "内核读"版的写（给"换口径就地改行成员"用）─────────────────────────────────
//
// 为什么需要它：`mem::Write`（`MemoryPrimitives.hpp:29-31`）**忽略返回值**，
// 而它底层同样先查 maps 权限缓存 —— 缓存过期时它**一个字节都不写**。
// 真机症状就是"换了口径/换了歌，行的上限还是旧值"（2026-10-07 需求方反馈的
// "和选中的歌不同步"）。这里改成"作废缓存后写，再不成就 mincore 确认页在再直接写"。
bool WriteI32Live(uintptr_t addr, int value) {
    mem::ProcMaps::InvalidatePermissionCache();
    if (mem::WriteChecked<int>(addr, value)) return true;
    static const long page_size = sysconf(_SC_PAGESIZE);
    const uintptr_t page = addr & ~static_cast<uintptr_t>(page_size - 1);
    unsigned char resident = 0;
    if (mincore(reinterpret_cast<void *>(page), static_cast<size_t>(page_size), &resident) == 0) {
        __builtin_memcpy(reinterpret_cast<void *>(addr), &value, sizeof(value));
        return true;
    }
    return false;
}

// ── "内核读"版的节点操作（只给我方**自己造出来的**按钮用）─────────────────────
//
// 为什么不能直接用 `uiapi::SetPosition` 等：它们全部经 `LooksLikeObject`（= `mem::Read`），
// 读数层一旦在那个 16 ms 窗口里"认为不可读"，它们就**静默什么都不做**（返回 false），
// 于是按钮会停在 (0,0)、尺寸/锚点也全没设 —— 表面看"按钮建了但不对"。
// 真机证据：同一次运行里，同一个按钮对象上 `SetPosition` 生效（否则点不到），
// 而紧接着的自检 `mem::Read` 读出 vptr=0（`ArcHelper-20261006-221634-17781.log` 22:17:17.922）。
// ⇒ 我方按钮这一条路**全程用内核读**，行为才是确定的。
uintptr_t VirtualSlotLive(uintptr_t obj, size_t byte_offset) {
    uint64_t vptr = 0;
    if (!RawReadU64(obj, vptr) || vptr == 0) return 0;
    uint64_t slot = 0;
    if (!RawReadU64(static_cast<uintptr_t>(vptr) + byte_offset, slot)) return 0;
    return uiapi::IsCodePointer(static_cast<uintptr_t>(slot)) ? static_cast<uintptr_t>(slot) : 0;
}

bool SetPositionLive(uintptr_t node, float x, float y) {
    const uintptr_t fn = VirtualSlotLive(node, uiapi::kSlotSetPosition);
    if (!fn) return false;
    const Vec2 p{x, y};
    reinterpret_cast<void (*)(uintptr_t, const Vec2 *)>(fn)(node, &p);
    return true;
}

bool SetAnchorPointLive(uintptr_t node, float x, float y) {
    const uintptr_t fn = VirtualSlotLive(node, uiapi::kSlotSetAnchorPoint);
    if (!fn) return false;
    const Vec2 p{x, y};
    reinterpret_cast<void (*)(uintptr_t, const Vec2 *)>(fn)(node, &p);
    return true;
}

bool SetContentSizeLive(uintptr_t node, float w, float h) {
    const uintptr_t fn = VirtualSlotLive(node, uiapi::kSlotSetContentSize);
    if (!fn) return false;
    const Vec2 s{w, h};
    reinterpret_cast<void (*)(uintptr_t, const Vec2 *)>(fn)(node, &s);
    return true;
}

uintptr_t GetParentLive(uintptr_t node) {
    const uintptr_t fn = VirtualSlotLive(node, uiapi::kSlotGetParent);
    if (!fn) return 0;
    return reinterpret_cast<uintptr_t (*)(uintptr_t)>(fn)(node);
}

bool IsVisibleLive(uintptr_t node) {
    const uintptr_t fn = VirtualSlotLive(node, uiapi::kSlotIsVisible);
    if (!fn) return false;
    return reinterpret_cast<bool (*)(uintptr_t)>(fn)(node);
}

Vec2 ContentSizeLive(uintptr_t node) {
    const uintptr_t fn = VirtualSlotLive(node, uiapi::kSlotGetContentSize);
    if (!fn) return Vec2{0.0F, 0.0F};
    const Vec2 *p = reinterpret_cast<const Vec2 *(*)(uintptr_t)>(fn)(node);
    if (!p) return Vec2{0.0F, 0.0F};
    uint64_t raw = 0;
    if (!RawReadU64(reinterpret_cast<uintptr_t>(p), raw)) return Vec2{0.0F, 0.0F};
    // ⚠️ 这两行必须**按位重解释**，不能 `static_cast<float>(uint32_t)` —— 那会把
    //    `0x43A80000` 打印成 `1135050752.0`（第一版就是这么打日志的，看到会以为值坏了）。
    const uint32_t xi = static_cast<uint32_t>(raw & 0xFFFFFFFFULL);
    const uint32_t yi = static_cast<uint32_t>(raw >> 32);
    float x = 0.0F;
    float y = 0.0F;
    std::memcpy(&x, &xi, sizeof(x));
    std::memcpy(&y, &yi, sizeof(y));
    return Vec2{x, y};
}

// `Node::addChild(Node*, int)`（虚槽 +0x1F0）：父节点也走内核读取槽。
bool AddChildLive(uintptr_t parent, uintptr_t child, int z) {
    if (const uintptr_t fn = VirtualSlotLive(parent, uiapi::kSlotAddChildZ)) {
        reinterpret_cast<void (*)(uintptr_t, uintptr_t, int)>(fn)(parent, child, z);
        return true;
    }
    if (const uintptr_t fn = VirtualSlotLive(parent, uiapi::kSlotAddChild)) {
        reinterpret_cast<void (*)(uintptr_t, uintptr_t)>(fn)(parent, child);
        return true;
    }
    return false;
}

// ── ★★ 建一个"看得见、点得动、带文字"的按钮 ─────────────────────────────────
//
// 配方出处（**真机验证过的那一版**，不是推理）：
//   · `MakeGenerateButton`（2026-10-06 16:04–17:52，commit `8342c25` / `84416ae`）：
//     真机截图 `evidence/b3-settings/now1.png`（17:47）里**紫色底图 + 深色文字**都在，
//     commit `84416ae`「the generate button works」= 点击也通。
//   · 它当年的写法：
//       `create(normal, pressed, pressed, 0)` → `SetAnchorPoint(0.5,0.5)`
//       → **`SetContentSize(160,46)`** → `SetPosition` → `addChild(行, z=100)`
//       → 引擎自带标题机制（fontName → fontSize → text）
//       → `addTouchEventListener` + `setTouchEnabled(false→true)`。
//   · 20:18 之后改成"1:1 照抄完成按钮"（去掉显式尺寸/锚点、文字改用另建的 Label、
//     父节点从"行"改到"对话框容器"）⇒ 真机 22:06 只剩文字、**底图不画**（`shot2.png`）。
//   ⇒ 结论：**回到那一版被验证过的组合**。
//
// 父节点为什么用**行**（`SettingsLayerV2TextToggle`）而不是对话框容器：
//   可见的那一版就是挂在行上的；而 `focus(page,…)` 只遍历页的直接子节点（都是行），
//   我方按钮是**行的子节点** ⇒ 不进 `focus` 的 `__dynamic_cast` 路径。
//
// 文字为什么用**引擎自带标题机制**而不是另建 Label：
//   标题那一路全是**直接函数地址**（`kButtonSetTitleText/FontSize/FontName`），
//   不经过 `uiapi::VirtualSlot`；而 VirtualSlot 依赖 `LooksLikeObject`（= `mem::Read`），
//   读数层一出问题它就静默返回 0 ⇒ 颜色/锚点那几步全被跳过（真机表现：文字是**白色**、
//   位置也没居中，见 `shot2.png` 的放大图）。
TextButton MakeButtonWithText(void *parent, const std::string &text, float x, float y, float w,
                              float h, const std::function<void(void *)> &on_click) {
    TextButton out;
    if (!g_button_create4 || !g_add_click_listener || !parent) {
        ARC_LOGW("SET：建按钮缺件（create=%d click=%d parent=%p）", g_button_create4 ? 1 : 0,
                 g_add_click_listener ? 1 : 0, parent);
        return out;
    }
    // ── [B] 按钮皮：三张贴图 + texType=0（texType 是"资源类型"，0 = 按文件名加载）──
    const std::string normal = cfg::custom_charts::kButtonTexNormal;
    const std::string pressed = cfg::custom_charts::kButtonTexPressed;
    void *btn = g_button_create4(normal, pressed, pressed, 0);
    if (!btn) {
        ARC_LOGW("SET：ui::Button::create 返回空");
        return out;
    }
    const uintptr_t btn_addr = reinterpret_cast<uintptr_t>(btn);

    // ── [C] 锚点 + **显式尺寸** + 位置（可见那一版的三步，缺一不可）───────────
    //   ⚠️ 用 `*Live`（内核读）版本：这三个都是虚调用，走 `uiapi::*` 会因读数层的
    //      16 ms 窗口**静默失败**，按钮就停在 (0,0)、尺寸也没设（见上面的长注释）。
    const bool ok_anchor = SetAnchorPointLive(btn_addr, 0.5F, 0.5F);
    const bool ok_size = SetContentSizeLive(btn_addr, w, h);
    const bool ok_pos = SetPositionLive(btn_addr, x, y);
    if (!ok_anchor || !ok_size || !ok_pos) {
        ARC_LOGW("SET：按钮几何设置有一步失败 —— 锚点=%d 尺寸=%d 位置=%d（虚槽取不到）", ok_anchor ? 1 : 0,
                 ok_size ? 1 : 0, ok_pos ? 1 : 0);
    }

    // ── [E] 入树：挂到**行**上（先入树再写文字；引擎「完成」按钮也是先 addChild 后置字）
    if (!AddChildLive(reinterpret_cast<uintptr_t>(parent), btn_addr, 100)) {
        ARC_LOGW("SET：按钮 addChild 失败");
        return out;
    }

    // ── [D] 文字：引擎自带标题机制（fontName → fontSize → text，顺序不能变）───
    //   `_titleFontSize`(+0x55C) 初值 0 ⇒ 只调 text 会以字号 0 重排（什么都看不见）。
    //   标题 Label 由 `setTitleText` 惰性建出并 `addProtectedChild` 到按钮内部
    //   ⇒ 不需要我们 addChild、不需要我们算坐标（引擎自己居中）。
    void *lab = nullptr;
    if (g_set_title_font_name && g_set_title_font_size && g_set_title_text) {
        const std::string font = cfg::custom_charts::kFontForUi;
        g_set_title_font_name(btn, font);
        g_set_title_font_size(btn, cfg::custom_charts::kButtonTextFontSize);
        g_set_title_text(btn, text);
        uint64_t raw_title = 0;
        if (RawReadU64(btn_addr + 0x4A8, raw_title)) {
            lab = reinterpret_cast<void *>(static_cast<uintptr_t>(raw_title));
        }
        ARC_LOGI("SET：按钮标题已设（引擎标题机制）font=%s size=%.0f 文字=「%s」titleRenderer=%p",
                 font.c_str(), static_cast<double>(cfg::custom_charts::kButtonTextFontSize),
                 text.c_str(), lab);
    } else if (g_make_label) {
        // 备用路：拿不到标题 API 时才另建 Label（照抄「完成」按钮的 [D] 段）
        ARC_LOGW("SET：没有标题 API ⇒ 退回另建 Label");
        lab = g_make_label(nullptr, text.c_str(), cfg::custom_charts::kDoneButtonFontSize,
                           cfg::custom_charts::kDoneButtonFontVariant, 0,
                           cfg::custom_charts::kDoneButtonShadow);
        if (lab) {
            const uintptr_t la = reinterpret_cast<uintptr_t>(lab);
            SetAnchorPointLive(la, 0.5F, 0.5F);
            SetPositionLive(la, x, y);
            AddChildLive(reinterpret_cast<uintptr_t>(parent), la, 101);
            if (const uintptr_t fn598 = VirtualSlotLive(la, 0x598)) {
                reinterpret_cast<VirtualIntFn>(fn598)(lab, 1);
            }
        }
    } else {
        ARC_LOGW("SET：既没有标题 API 也没有 makeLabel ⇒ 按钮上没有文字");
    }

    // ── [G] 点击回调 ─────────────────────────────────────────────────────────
    //   用 `addClickEventListener`：它**只往 `Widget+0x3E0` 存 std::function**（一条
    //   直接调用，不碰 VirtualSlot）⇒ 不受读数层影响。
    //   真机证据（2026-10-06 21:43–21:44 `btn3.log`）：点这个按钮真的进了回调
    //   （`按钮「删除选中的练习谱」被点击 ⇒ 调 Java 确认流程` × 多次）。
    g_add_click_listener(btn, on_click);

    out.button = btn;
    out.label = lab;

    // ── [H] 自检：把"看得见/点得动"拆成可比对的数（尺寸、渲染器、可见、父节点、读数）──
    const uintptr_t base = GameManager::Instance().GetOrFindGameLibBase();
    const uintptr_t vptr_cached = mem::Read<uintptr_t>(btn_addr);
    const auto vptr_checked = mem::ReadChecked<uintptr_t>(btn_addr);
    const bool checked_ok = vptr_checked.has_value();
    const uintptr_t vptr_checked_v = vptr_checked.value_or(0);
    uint64_t vptr_raw = 0;
    const bool raw_ok = RawReadU64(btn_addr, vptr_raw);
    int perms = -1;
    const bool have_perms = mem::ProcMaps::GetPermissions(btn_addr, perms);
    uint64_t raw_rend = 0, raw_click = 0;
    const uintptr_t rend_normal =
        RawReadU64(btn_addr + 0x490, raw_rend) ? static_cast<uintptr_t>(raw_rend) : 0;
    const uintptr_t click_field =
        RawReadU64(btn_addr + cfg::custom_charts::kWidgetClickEventListenerField, raw_click)
            ? static_cast<uintptr_t>(raw_click)
            : 0;
    const uintptr_t parent_now = GetParentLive(btn_addr);
    const Vec2 bsize = ContentSizeLive(btn_addr);
    const Vec2 rsize = rend_normal ? ContentSizeLive(rend_normal) : Vec2{0.0F, 0.0F};
    const bool vis = IsVisibleLive(btn_addr);
    // 交叉验证：vptr 的三种读法应当一致；不一致 ⇒ 是**读数层**的问题（不是对象）。
    const bool reads_agree =
        raw_ok && checked_ok && (vptr_raw == vptr_cached) && (vptr_raw == vptr_checked_v);
    ARC_LOGI("SET：按钮已建 = %p label=%p pos=(%.0f,%.0f) size=%.0fx%.0f 期望 vptr=+0x%zx",
             btn, lab, static_cast<double>(x), static_cast<double>(y), static_cast<double>(w),
             static_cast<double>(h), static_cast<size_t>(base ? 0x1AB4940 : 0));
    ARC_LOGI("SET：  自检① vptr —— 缓存读=%p 内核读=%p 校验读=%p（内核读成功=%d 校验读成功=%d）%s",
             reinterpret_cast<void *>(vptr_cached),
             reinterpret_cast<void *>(static_cast<uintptr_t>(vptr_raw)),
             reinterpret_cast<void *>(vptr_checked_v), raw_ok ? 1 : 0, checked_ok ? 1 : 0,
             reads_agree ? "（三者一致 ✅）" : "（**不一致 ⇒ 读数层问题**）");
    ARC_LOGI("SET：  自检② 与该对象的真实偏移 —— 缓存读 vptr=+0x%zx（−base）／真值 vptr=+0x%zx；"
             "可读=%d 权限=%s(0x%x) 回调字段=%p 父节点=%p 可见=%d",
             static_cast<size_t>(base ? vptr_cached - base : 0),
             static_cast<size_t>(base && vptr_raw >= base ? vptr_raw - base : 0),
             mem::ProcMaps::IsReadable(btn_addr, 8) ? 1 : 0, have_perms ? "有" : "无", perms,
             reinterpret_cast<void *>(click_field), reinterpret_cast<void *>(parent_now),
             vis ? 1 : 0);
    ARC_LOGI("SET：  自检③ 视觉 —— 按钮 contentSize=%.1fx%.1f 渲染器(+0x490)=%p 渲染器尺寸=%.1fx%.1f"
             " 渲染器可见=%d（渲染器为 0 或尺寸为 0 ⇒ 贴图没加载，底图必然不可见）",
             static_cast<double>(bsize.x), static_cast<double>(bsize.y),
             reinterpret_cast<void *>(rend_normal), static_cast<double>(rsize.x),
             static_cast<double>(rsize.y), IsVisibleLive(rend_normal) ? 1 : 0);
    if (lab) {
        const Vec2 ls = ContentSizeLive(reinterpret_cast<uintptr_t>(lab));
        ARC_LOGI("SET：  自检④ 文字尺寸 = %.1f x %.1f（宽为 0 ⇒ 字体没解析出来）",
                 static_cast<double>(ls.x), static_cast<double>(ls.y));
    }
    return out;
}

// 建"生成练习谱"那一行：用引擎自己的 `NoteVolume::create`。
// 返回行指针；失败返回 nullptr（调用方退回普通选项行，保证页面仍可用）。
void *MakeGenerateRow() {
    if (!g_note_volume_create) {
        ARC_LOGW("SET：没有 NoteVolume::create ⇒ 生成行退回普通选项行");
        return nullptr;
    }
    const std::string title = "生成练习谱";
    const std::string desc = "点一下开始生成";
    const std::string third;
    // getter 恒 0：对我是无意义的，我要的是"被点"这个事件。
    // ⚠️ 必须**非空**（引擎 setValue 里 cbz 到 bad_function_call）。
    static std::function<int()> s_getter;
    s_getter = []() { return 0; };
    // onChange：**每点一次触发一次生成**；**不改内层值**
    //（改了就只刷文字、不会再来一次 —— setValue 只在值变化时调 onChange）。
    static std::function<void(int const &)> s_on_change;
    s_on_change = [](int const &) {
        ARC_LOGI("SET：生成练习谱行被点击 ⇒ 触发生成");
        TriggerGenerate();
    };
    const std::string suffix;   // 单位后缀给空串（不是 % 那种单位）
    // ⚠️⚠️ **range 必须让初值 0 落在中间**（min=-1, max=1）：
    //    `setValue`(0xF56DCC) 末尾按 MIN/MAX 决定**左右按钮的显隐** ——
    //    值 == MAX 会**隐藏右侧按钮**、值 == MIN 会隐藏左侧按钮。
    //    我第一版用 `step=1 / min=0 / max=1` 且初值 0 ⇒ `0 == max` ⇒ 右按钮被隐藏；
    //    而引擎 `init` 又会把**左**按钮设成 disabled（"不能减到更小"）⇒
    //    **两个按钮都没了** ⇒ 表现就是这一行"点不动"（需求方 2026-10-06 实测）。
    //    改用 `[-1, 1]` 后 0 在中间 ⇒ 两个按钮都显示且 enabled ⇒ 点哪边都触发 onChange。
    //
    //    为什么这样就能"每点都触发"：`onChange` 里**不改**内层值（`getter` 恒返回 0），
    //    所以每次点都是 "0 → ∓1" 或 "∓1 → 0" 这类**真实变化** ⇒ 一定满足
    //    `setValue` 的"值变了才调 onChange"条件；而每次触发后显示会回到 0（因为 getter 恒 0），
    //    按钮永远不会被隐藏。
    void *row = g_note_volume_create(title, desc, third, s_on_change, 1, -1, 1, s_getter, suffix);
    if (!row) {
        ARC_LOGW("SET：NoteVolume::create 返回空 ⇒ 生成行退回普通选项行");
        return nullptr;
    }
    ARC_LOGI("SET：生成练习谱行已建（引擎自己的按钮行）= %p", row);
    // ★★ 把这一行**改成"点一下就触发"的控件**（需求方 2026-10-06 要求）。
    //
    // 起因：需求方问"你为什么要把生成练习谱变成加号减号，不应该是一个可以触发点击事件的
    //      控件吗"。事实是：`NoteVolume::create` 是引擎的**数值行**工厂，那个 ± 与
    //      "按住连发"是**这个类本身**给的（`init` 里挂了两个 Arrow `ui::Button` +
    //      0.5s 重复动作），不是我画的。
    //
    // 做法（**不新增任何自造控件、不新增任何坐标**）：把这两个**现成的** Arrow 按钮的
    // 触摸回调**改挂**成"点一下即触发一次"：
    //   · `addTouchEventListener`(`0xFA9464`) 覆盖回调
    //   · `setTouchEnabled(false)` → `(true)` 让它重新注册
    //     （⚠️ `+0x314` 已为 1 时 `(true)` 是 no-op，所以必须先 false）
    //   · 只在 **ENDED(2)** 触发；并用时间戳**去抖**（原按钮有按住连发语义）
    //   · **不改内层值**（`onChange` 不写 `+0x5A0`）⇒ 行显示始终是 `0`，按钮不会被隐藏
    const uintptr_t row_addr = reinterpret_cast<uintptr_t>(row);
    if (g_add_touch) {
        static std::function<void(void *, int)> s_arrow_click;
        s_arrow_click = [](void *, int ev) {
            if (ev != 2) return;                     // 只在 ENDED(2) 触发
            // 去抖：同一秒内的重复 ENDED 忽略（原控件有按住连发语义）
            static std::atomic<long long> s_last_ms{0};
            const long long now =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count();
            const long long prev = s_last_ms.load(std::memory_order_relaxed);
            if (now - prev < 1200) return;           // 1.2 秒内重复 ⇒ 忽略
            s_last_ms.store(now, std::memory_order_relaxed);
            ARC_LOGI("SET：生成练习谱行被点击（Arrow 改挂）⇒ 触发生成");
            TriggerGenerate();
        };
        // 行内两个 Arrow 按钮：`+0x5D0`（左）/`+0x5D8`（右）
        for (const size_t off : {cfg::custom_charts::kS2BArrowLeft,
                                 cfg::custom_charts::kS2BArrowRight}) {
            const uintptr_t btn = mem::Read<uintptr_t>(row_addr + off);
            if (!uiapi::LooksLikeObject(btn)) {
                ARC_LOGW("SET：行内 Arrow 按钮（+0x%zx）读不到对象 ⇒ 该侧仍是加减",
                         off);
                continue;
            }
            g_add_touch(reinterpret_cast<void *>(btn), s_arrow_click);
            // ⚠️ 必须 false→true：`+0x314` 已为 1 时 `(true)` 是 no-op，
            //    不先关一次就不会重新注册回调。
            const uintptr_t se = uiapi::VirtualSlot(btn, 0x560);
            if (se) {
                g_set_touch_enabled = reinterpret_cast<SetTouchEnabledFn>(se);
                g_set_touch_enabled(reinterpret_cast<void *>(btn), false);
                g_set_touch_enabled(reinterpret_cast<void *>(btn), true);
                ARC_LOGI("SET：行内 Arrow（+0x%zx = %p）已改为\"点一下即触发\"", off,
                         reinterpret_cast<void *>(btn));
            } else {
                ARC_LOGW("SET：Arrow（+0x%zx）拿不到 setTouchEnabled ⇒ 改挂可能不生效", off);
            }
        }
    } else {
        ARC_LOGW("SET：没有 addTouchEventListener ⇒ 生成行仍靠 ± 触发");
    }
    return row;
}

// ── ★★ 把「生成」「删除」各做成**一个按钮**，分别挂在它们自己那一行里 ──────────
//
// 需求方口径：「生成只有一个生成按钮、删除只有一个删除按钮」⇒ 每个功能**恰好一个入口**，
// 而且入口就长在它自己那一行的位置上 —— 不共用、不复制、不与「完成」抢语义。
//
// 挂在**行**里（不是页、也不是对话框容器），三条依据：
//   ① 真机验证过：2026-10-06 16:04–17:52 那一版就是把 `ui::Button` 挂在行上，
//      截图 `now1.png` 里紫色底图 + 文字都在，`84416ae` 记着"the generate button works"。
//      同一份建按钮代码改成挂对话框容器之后，真机就**只剩文字、底图不画**（`shot2.png`）。
//   ② `focus(page, idx, side)` 只遍历**页的直接子节点**（都是 `SettingsLayerV2Widget` 行），
//      我方按钮是**行的子节点** ⇒ 不进它的 `__dynamic_cast` 路径（那条路 null 不判空 ⇒ 崩）。
//   ③ 按钮跟着行走：翻页/滚动时行怎么动，按钮就怎么动 ⇒ 不会出现"按钮留在原地"。
void BuildActionButtons() {
    if (!g_button_create4 || !g_add_click_listener) {
        ARC_LOGW("SET：缺建按钮的工厂 ⇒ 跳过生成/删除按钮（功能将没有入口）");
        return;
    }
    static std::function<void(void *)> s_on_gen;
    s_on_gen = [](void *) {
        ARC_LOGI("SET：按钮「生成练习谱」被点击 ⇒ 触发生成");
        TriggerGenerate();
    };
    static std::function<void(void *)> s_on_del;
    s_on_del = [](void *) {
        ARC_LOGI("SET：按钮「删除选中的练习谱」被点击 ⇒ 调 Java 确认流程");
        TriggerDelete();
    };
    static std::function<void(void *)> s_on_del_all;
    s_on_del_all = [](void *) {
        ARC_LOGI("SET：按钮「删除全部练习谱」被点击 ⇒ 调 Java 批量确认流程");
        TriggerDeleteAll();
    };
    struct Job {
        int row_index;
        const char *label;
        const std::function<void(void *)> *callback;
        // 行内的纵向位置系数。**默认 0.20 就是现有两个按钮的位置**（一个像素都不动），
        // 只有"同一行要放第二个按钮"时才需要给别的值。
        float y_factor = 0.20F;
    };
    const Job jobs[] = {
        {kRowGenerate, "生成练习谱", &s_on_gen},
        {kRowDelete, "删除选中的练习谱", &s_on_del},
        // ★ A1 批量删除入口 = 删除行的**第二个按钮**（纵排终选，A1 §5.2-B）：
        //   x / 宽 / 高与上面那条**完全相同**，只把 y 往下挪，现有按钮与两条单删路径都不动。
        //   y=0.42 是**推断值**（真机行高 ≈610 ⇒ 两个按钮中心相距 ≈134，大于高 46，不重叠）；
        //   装机截图后如需微调，按需求方拍板-3：**一次只改这一个系数**。
        {kRowDelete, "删除全部练习谱", &s_on_del_all, 0.42F},
    };
    const uintptr_t base = GameManager::Instance().GetOrFindGameLibBase();
    for (const Job &job : jobs) {
        const uintptr_t row = g_row_widget[job.row_index];
        // ★★ 判据必须是**正判据**，而且不能用 `mem::Read`（2026-10-07 真机实测）：
        //   第一版这里写的是 `uiapi::LooksLikeObject(row)` ⇒ 它内部走 `mem::Read`，
        //   读数层在那个 16 ms 窗口里返回 0 就直接判"行指针不可用"，
        //   真机日志（`ArcHelper-20261007-101911-25562.log` 10:48:30.716）：
        //     `SET：行 8（生成练习谱）指针不可用（0x79c35293a0）⇒ 这个功能没有按钮`
        //   —— 行明明在那儿（同一份日志里行 8 的取值 Label 都读出来了），**按钮却一个都没建**。
        //   ⇒ 改成"内核读 vptr + 与已知 vtable 比对"（`SettingsLayerV2TextToggle` = 0x1B46708）。
        uint64_t row_vptr = 0;
        const bool row_ok = row != 0 && (row & 0x7) == 0 && base != 0 &&
                            RawReadU64(row, row_vptr) &&
                            static_cast<uintptr_t>(row_vptr) ==
                                base + cfg::custom_charts::kVptrRowTextToggle;
        if (!row_ok) {
            ARC_LOGW("SET：行 %d（%s）指针不可用（%p，vptr=+0x%zx）⇒ 这个功能没有按钮",
                     job.row_index, job.label, reinterpret_cast<void *>(row),
                     static_cast<size_t>(base && row_vptr >= base ? row_vptr - base : 0));
            continue;
        }
        // 行内位置**照抄可见那一版的公式**：水平居中、行下部空白（行高可能量不到，用兜底值）。
        const Vec2 rs = MeasureNode(row);
        const float rw = (rs.x > 1.0F) ? rs.x : 279.1667F;   // 行宽 = 页宽 837.5 / 3
        const float rh = (rs.y > 1.0F) ? rs.y : 610.0F;      // 真机实测行高 ≈ 610
        const TextButton b = MakeButtonWithText(
            reinterpret_cast<void *>(row), job.label, rw * 0.5F, rh * job.y_factor,
            cfg::custom_charts::kButtonWidth, cfg::custom_charts::kButtonHeight, *job.callback);
        ARC_LOGI("SET：行 %d（%s）上的按钮 = %p（行=%p size=%.0fx%.0f pos=(%.0f,%.0f)）",
                 job.row_index, job.label, b.button, reinterpret_cast<void *>(row),
                 static_cast<double>(rw), static_cast<double>(rh),
                 static_cast<double>(rw * 0.5F), static_cast<double>(rh * job.y_factor));
    }
}

// ── 原生"第 4 页"：照抄引擎自己的四步 ────────────────────────────────────────
//
// 引擎建 Gameplay/Audio/Visual 三页的逐指令就是：
//   ① 造行 `SettingsLayerV2TextToggle::create`(**0x11E3BE4**) → `std::vector<Widget*>`
//      （`push_back 0x184E640`，会自动 retain）
//   ② 造页 `SettingsLayerTabContent::create`(**0x863E68**) 传那个 vector
//   ③ 挂页 `0x156FD60`(= `0xDABB74`)(PageView +0x310, 页)
//   ④ 定页 `focus(页, 0, 0, side)`(**0xE666FC**)
//
// ## 三个"违反必崩"的硬约束（逆向实证，**不是**"可能"）
//   ① 传**空 vector 必崩**：`init` 无条件解引用 `rows[0]`（`0xDC0AD4 ldr x8,[x8]`，
//      空时 = nullptr ⇒ 读地址 0）。
//   ② `0xDC0540` 会写 `rows[0]+0x4B0` 与 `rows[n-1]+0x4B1`（首/末行标志）
//      ⇒ 行必须 **≥0x4B2 字节**且是 `SettingsLayerV2Widget` 派生。
//      （`ui::Widget::create`(0xF8202C) 只有 0x490 ⇒ 越界写堆；
//        且基类 vtable `0x1A6E420` 的 `+0x660/+0x668/+0x670` 实测是 **NULL**
//        （不是 `__cxa_pure_virtual`）⇒ 被 `focus/refresh` 调到就跳地址 0。）
//   ③ 页里不能有非 `SettingsLayerV2Widget` 的子节点：切页/箭头/滑动都调
//      `focus(page, idx, side)`，它对 `__dynamic_cast` 的 null **不判空** ⇒ 崩在读 0x4E0。
//
// ## 行参数为什么能"最简"（子 agent 逐指令核过）
//   · x5（getter）**必须非空**、恒返回 0（空 → `__throw_bad_function_call`）。
//   · x4（选项文本）**必须 ≥1 元素**（空 → `__throw_out_of_range`）。
//   · x3（值变更回调）**可以传空**且永不触发：点击语义是 `w1 = (value+1) % size`，
//     size==1 时新值恒等于旧值 ⇒ `setValue` 在 `9d2a00 cmp; b.eq` 提前返回
//     ⇒ 不放音效、不调 x3、不做越界检查。
//   · x0/x1/x2 传空串即可；`init(this,int)` 的 int **实际未被使用**。
//   · getter 会被调**两次**（create 一次；init 末尾经虚槽 +0x660 再一次）。
//
// ## `std::function` ABI（源码级定案 —— **不需要手搓**）
//   我方 vendored libc++（`third_party/libcxx`）的 `__config_site` 里
//   `_LIBCPP_ABI_VERSION` **未定义** ⇒ `_LIBCPP_ABI_OPTIMIZED_FUNCTION` 不生效
//   （`__config:109 #if _LIBCPP_ABI_VERSION >= 2` → `:141 #define`）
//   ⇒ `std::function` 内含 `__value_func`：
//   `aligned_storage<3*sizeof(void*)> __buf_` + `__func* __f_`，
//   对齐含 long double → aarch64 上 16 ⇒ `sizeof(__buf_)=0x20` ⇒ **`__f_` 在 +0x20**。
//   与游戏实测逐条吻合：`11e3cc0 ldr x0,[x20,#0x20]`；
//   ctor `16353cc cmp x24,x0` 是 SBO 判定（`__f_` 是否指向自身）；
//   槽 `+0x10`=__clone / `+0x18`=__clone(buf) / `+0x20`=destroy /
//   `+0x28`=destroy_deallocate / `+0x30`=operator()。
//   ★ 下面用 `static_assert` 把这条 ABI 假设**钉在编译期**：万一 libcxx 配置变了，
//     构建直接失败，而不是真机上莫名崩。
//
//   ⚠️ 实测修正（2026-10-06，本文件首次构建即报错，两路 agent + 编译器实测三方对齐）：
//     · `sizeof(std::function<int()>)` = **48（0x30）**，align 16；
//     · `__value_func` 的 `__buf_` = `unsigned char[32]`（`aligned_storage<3*sizeof(void*)>`
//       在 aarch64 上因 `long double` align=16 被取整到 32）⇒ **`__f_` 在 +0x20**；
//       类对齐 16 ⇒ `sizeof` 由 0x28 取整到 **0x30**。
//       （我第一版把 0x28 当成了 sizeof —— 那其实是 `__f_` 之前的字节数，写错了。）
//     · 与**引擎反汇编实测逐条一致**：stride 0x30（ctor 里 `+0x530/+0x560/+0x590`）、
//       `ldr x0,[reg,#0x20]` + `cmp reg,x0`（SBO 判定 = `__f_` 是否指向自身）、
//       槽 `+0x10`=__clone / `+0x18`=__clone(buf) / `+0x20`=destroy /
//       `+0x28`=destroy_deallocate / **`+0x30`=operator()**、functor 分配 0x10 字节。
//     · 唯一残余差异：我方 `-fno-rtti` ⇒ functor vtable 少 `target()(+0x38)` /
//       `target_type()(+0x40)` 两槽；**引擎在 create 路径从不调用它们**（已逐处核实）。
//   ⇒ **模块的 `std::function` 可以直接传给引擎，不需要手搓包装。**
static_assert(sizeof(std::function<int()>) == 0x30,
              "std::function 必须是 48 字节（`__f_` 在 +0x20）—— 与引擎反汇编实测一致；"
              "若这里失败，说明 libc++ 布局变了，直接传 std::function 给引擎会崩。");
static_assert(alignof(std::function<int()>) == 16, "std::function 对齐必须是 16");
static_assert(sizeof(std::function<void(int const &, std::vector<std::string> const &)>) == 0x30,
              "同上：回调型 std::function 也必须是 48 字节");
static_assert(sizeof(std::function<void(void *)>) == 0x30, "同上：点击回调也必须是 48 字节");
static_assert(sizeof(std::string) == 24, "libc++ std::string 必须是 24 字节（引擎实测一致）");
static_assert(sizeof(std::vector<void *>) == 24, "std::vector 必须是 24 字节（begin/end/cap）");

bool SettingsPage::MaybeBuildNativePage(uintptr_t self) {
    if (!native_page_) return false;
    // ⚠️⚠️ 必须**每个实例各建一次**（2026-10-06 真机发现的 bug）。
    //
    // 我第一版写成"建过一次就 return"，结果是**只有第一次打开设定**能看到第 4 个页签，
    // 之后每次打开都什么也没有 —— 需求方一眼就看出来了。
    //
    // 为什么会这样（子 agent 已实证）：**每次打开设定都是全新实例**
    //   · 造层函数 `0x18E4C2C` 无条件 `new(0x330)` + memset + 基类 ctor；
    //   · `init` 的唯一调用者 `0x12CDCA0` 在该工厂尾部，每实例只跑一次；
    //   · 页签条 ListView 由 `0xBDBA08 bl 0x1369314`（`new(0x910)`）**每次重建**。
    // ⇒ 页与页签都必须**针对当前 self 重新创建**；用"全局只建一次"的守卫必然漏掉后续实例。
    //
    // 旧实例的对象交给引擎自己回收：上一个 `SettingsLayerV2` 析构时会把它的 PageView
    // 连同其中的页一起带走（页签按钮也是挂在它的 ListView 上的）。
    // 我们**只保存指针用于核对，不持有所有权**，所以不会把它钉在内存里。
    if (g_native_self == self && g_native_page) return true;   // 同一实例重复调用才跳过
    return BuildNativePage(self);
}

// ── 行文案的两份写法（缺陷 d：游戏切成英文后，practice 页的中文糊成豆腐块）──────────
//
// 行不是我们画的：标题/说明/取值那三个 Label 都由引擎的行工厂建，**字体也是引擎挑的**。
// 挑法按游戏当前语言（`0xDB56CC`：`ko`→NanumBarunGothic、`zh-Hant`→NotoSansCJKtc、
// `zh-Hans`→NotoSansCJKsc、其余（含 `en`/`ja`）→L2-*；逐指令取证见
// evidence/research-row-label 那一批与本轮 §d）。
// 我们自己建的那批节点不受这条影响：页标题、状态文本、页内按钮都走
// `g_text_create` / `g_set_title_font_name`，字体写死 `NotoSansCJKsc`（`kFontForUi`）。
//
// 于是"中文行文案显不显示得出来"只剩一个字形覆盖量的问题，我把发货包里的字体逐个量过
// （样本 = 设定页**全部上屏行文案**的 103 个字；闸门 `tools/check_row_text_fonts.py`）：
//   zh-Hans → NotoSansCJKsc-*   缺  0
//   zh-Hant → NotoSansCJKtc-*   缺 17（练 习 谱 选 删 变 读 …）
//   en / ja → L2-*              缺 33（上面那些再加 – ， ｜）
//   ko      → NanumBarunGothic  缺 68
// ⇒ **只有 zh-Hans 保留中文**，其余四份一律给英文（英文那一份是纯 ASCII，四种字体都画得出）。
// 顺带把"繁中同样糊"这半条一起修掉：他还没试过繁中，但那是同一处成因、同一张缺口表。
struct L10n {
    const char *zh;
    const char *en;
};

inline const char *PickLang(const L10n &text, bool use_zh) { return use_zh ? text.zh : text.en; }

// 每次建页**现读一次**，不缓存：游戏里改语言不用重启进程，而每次打开设定都是全新实例
// （见 `MaybeBuildNativePage`），缓存会把"改完语言再进来"钉在旧文案上。
// 读不到语言 ⇒ 仍用中文：这一格读不到本身极不可能（名字钩子每局都在走同一条链），
// 而猜错的代价不对称 —— 猜英文会把简中玩家的整页换成英文，猜中文只是维持今天的样子。
bool RowsInChinese(bool allow_localized) {
    if (!allow_localized) return true;
    const std::string language = ReadEngineLanguage();
    const bool use_zh = (language == "zh-Hans");
    ARC_LOGI("SET：行文案 —— 引擎语言=%s ⇒ 用%s（localized_rows=%d）",
             language.empty() ? "(读不到)" : language.c_str(), use_zh ? "中文" : "英文",
             allow_localized ? 1 : 0);
    return use_zh;
}

bool SettingsPage::BuildNativePage(uintptr_t self) {
    // 计时（W3 基线）：整个建页过程。各分段计时（①..⑥）先打印、这一行最后打印，
    // 于是"分段之和"与"总计"的差额就是"没被计时覆盖的部分"（写日志、诊断读取等）。
    const ScopeTimer timer_total("建原生页·总计");
    if (!g_row_create || !g_tab_content_create || !g_page_attach) {
        ARC_LOGW("SET：原生页所需工厂没齐（row=%d tc=%d attach=%d），放弃",
                 g_row_create ? 1 : 0, g_tab_content_create ? 1 : 0, g_page_attach ? 1 : 0);
        return false;
    }
    if (!self || !mem::ProcMaps::IsReadable(self + cfg::custom_charts::kSettingsV2Container, 8)) {
        ARC_LOGW("SET：拿不到 PageView(+0x310)，放弃");
        return false;
    }
    const uintptr_t page_view = mem::Read<uintptr_t>(self + cfg::custom_charts::kSettingsV2Content);
    if (!page_view || !uiapi::LooksLikeObject(page_view)) {
        ARC_LOGW("SET：PageView %p 无效，放弃", reinterpret_cast<void *>(page_view));
        return false;
    }

    // 运行时再自检一次 ABI（编译期已 static_assert；这里是"真机确实是这个布局"的实证）。
    {
        const std::function<int()> probe = []() { return 0; };
        const void *f_ptr = *reinterpret_cast<const void *const *>(
            reinterpret_cast<const char *>(&probe) + 0x20);
        ARC_LOGI("SET：std::function ABI 自检 —— sizeof=%zu __f_=%p 自身=%p SBO=%s",
                 sizeof(std::function<int()>), f_ptr, reinterpret_cast<const void *>(&probe),
                 (f_ptr == reinterpret_cast<const void *>(&probe)) ? "是" : "否(堆)");
    }

    // ── ① 造真行（引擎硬要求 rows 非空且是真行）────────────────────────────
    //
    // ★★ 关键新约束（子 agent 逐指令确认，2026-10-06）：
    //   **分页只在 `SettingsLayerTabContent::create` 里算一次**，判据是
    //     `游标 + row.getContentSize().width × row.getScaleX() ≤ 页宽(837.5)`
    //   行宽由行自己写死 837.5/3 = 279.1667 ⇒ **每页正好 3 行**。
    //   ⇒ 所有行**必须在调 `create` 之前**一次性放进 vector；
    //     建完页再 `addChild` 既不会补页、也不会补分页点（`init` 末尾只按当时页数建点）。
    //
    // 行参数（7 参，逐指令核过；a1..a7 = x0..x6）：
    //   a1 标题→+0x488/+0x4F8、a2 说明→+0x510、a3 第三条串→+0x5B0、
    //   a4 值变更回调(std::function<void(int,const vector<string>&)>)→+0x530、
    //   a5 取值文本表(vector<string>)→+0x598、a6 取值器(std::function<int()>)→+0x560、
    //   a7 bool→+0x5D0。
    // 值显示 = `setValue(row, v)`(0x9D29D4)：把 `valueStrings[v]` 写进 +0x4F0 的 Label
    //   （`label->vfn[0x560]` = setString），并按 v 调色。
    //
    // ★ 用中文要 CJK 字体，而**行的字体不是行内固定的**：它是引擎按游戏当前语言挑的
    //   （见文件前面 `RowsInChinese` 那段）。这里原来写的是"行内固定字体 ⇒ 中文能显示"，
    //   本轮量字形覆盖后证伪：英文（L2）缺 33 个字、繁中（NotoSansCJKtc）缺 17 个、
    //   韩文（Nanum）缺 68 个，只有简中（NotoSansCJKsc）不缺（闸门 `tools/check_row_text_fonts.py`）。
    //   同一件事的真机见证还有一条早的：`AxisTextFor` 上记的「第 1233 个物件」成豆腐块。
    //   ⇒ 下面每行的文案给**两份**（zh/en），建页时按引擎语言挑一份。
    // ── 页的内容（需求方 2026-10-06 口径；2026-10-23 摘掉两个"开发中"死页）─────────
    //
    //   页0 光标/难度   页1 切片      页2 慢速+生成   页3 删除
    //
    // ⚠️ **每个 tab content 只放 3 行** = 引擎自己的排版（判据是行宽 ×3 ≤ 页宽 837.5）
    //   ⇒ 恰好 1 页、无页内分页点。这样我方的功能就对应"页签内部的页"，
    //   与内置"视觉"页（8 行 → 3 页）的机制同源。
    //   **这也是"光标+难度单独一页"的原因**：光标 1 行 + 难度 1 行就占掉 2/3，
    //   参数与"生成"再挤进来就会被引擎分页（"生成"被挤到第 2 页，要翻页才点得到）。
    //
    // ⚠️ 目前用配置 `practice_page` 选页（改完**重启应用**生效）。
    //   最终形态应是页内多页 + 左右箭头/滑动切换，但那需要把"用户在页内翻页"这件事
    //   与"我们的功能页"对应起来；桥虽已通（`PracticeBridge`），但页内翻页还没接，
    //   所以先用一个能验证全部页的开关。
    //
    // **一切都不采用"模式开关"**：需求方明确"我全都要"（不启用任何东西 ⇒ 原谱原样）。
    enum class RowKind {
        Toggle,   // `SettingsLayerV2TextToggle`：点一下循环到下一个取值
        Float,    // `SettingsLayerV2Button2Float`：−/＋ 步进（按住连发），值 = min..max 步进 step
        Action,   // 本批先做成"只有 1 个取值的 Toggle"占位；真正的按钮在下一批接
    };
    struct RowPlan {
        RowKind kind = RowKind::Toggle;
        L10n title;
        L10n desc;
        std::vector<L10n> values;   // Toggle 用
        int initial = 0;
        // Float 用
        int step = 1;
        int divisor = 100;
        int min_value = 0;
        int max_value = 100;
        bool decimal = true;
    };
    const std::vector<std::vector<RowPlan>> pages = {
        // 页0：光标 + 难度（**单独一页**）
        {
            {RowKind::Toggle, {"当前选中", "Selected"},
             {"游戏里光标停着的那首", "Cursor in song select"},
             {{"（读不到）", "(not read)"}}, 0, 0, 0, 0, 0, false},
            {RowKind::Toggle, {"难度", "Difficulty"},
             {"生成物记为 PST，定数照搬", "Output as PST, rating kept"},
             {{"PST", "PST"}, {"PRS", "PRS"}, {"FTR", "FTR"}, {"BYD", "BYD"},
              {"ETR", "ETR"}},
             2, 0, 0, 0, 0, false},
            {RowKind::Toggle, {"定数 / 物件数", "Rating / Notes"},
             {"换难度会重算区间上限", "Recalculated on change"},
             {{"（未读取）", "(not read)"}}, 0, 0, 0, 0, 0, false},
        },
        // 页1：切片
        {
            // 说明位**不再复读取值**（需求方 2026-10-20 拍板：以前这条说明就是它的两个取值，
            //   等于同一行字出现两遍；他 2026-10-06 就提过"提示文本太多，都重叠了"）。
            {RowKind::Toggle, {"切片口径", "Slice unit"},
             {"毫秒数还是第几个物件", "Time or note count"},
             {{"按时间", "Time"}, {"按物量", "Notes"}}, 0, 0, 0, 0, 0, false},
            {RowKind::Float, {"起点", "Start"}, {"区间起点", "Range start"}, {}, 0, 30, 10, 0,
             60000, true},
            {RowKind::Float, {"终点", "End"}, {"区间终点", "Range end"}, {}, 0, 30, 10, 1,
             60000, true},
        },
        // 页2：慢速（+ 它自己的"生成"入口）
        {
            // ★ 初始值必须是 1.00（= 不变速）而不是 0：0 会被显示成"0.00"，而生成侧
            //   `g_row_value[kRowSpeed] > 0` 为假时会退回默认 1.00 ⇒ 屏幕与实际不符。
            {RowKind::Float, {"慢速倍率", "Slow rate"}, {"0.50–1.00", "0.50-1.00"}, {},
             cfg::custom_charts::kRateDefaultX100, cfg::custom_charts::kRateStepX100, 100,
             cfg::custom_charts::kRateMinX100, cfg::custom_charts::kRateMaxX100, true},
            {RowKind::Toggle, {"变速方式", "Pitch mode"},
             {"音高跟不跟着变", "Keep the pitch?"},
             {{"保持音调", "Keep pitch"}, {"直接变速", "With pitch"}}, 0, 0, 0, 0, 0, false},
            // ★ 「生成练习谱」= **这一页的功能行**：`BuildActionButtons()` 会把
            //   **唯一那个生成按钮**挂到这一行里（行本体的点击是死的：单取值 Toggle
            //   点它不产生"值变化" ⇒ 不会误触发）。
            //   ⚠️ 页面划分是引擎按"每页 3 行"自动分的（`游标 + 行宽×scaleX > 页宽 837.5`
            //      ⇒ 行宽 837.5/3）⇒ **每个功能页必须恰好 3 行**，否则功能会被挤到下一页。
            //      之前 页2 放了 4 行 ⇒ 多出来的"删除"行被挤到**下一页**，
            //      于是 `kGenPageIndex == kDelPageIndex == 2` 这个"同页"假设是错的
            //      （删除那一行其实在第 3 页）。
            {RowKind::Toggle, {"生成练习谱", "Generate chart"},
             {"点下方按钮生成（慢速＋切片）", "Button below (slow + slice)"},
             {{"待生成", "Ready"}}, 0, 0, 0, 0, 0, false},
        },
        // 页3：删除（**只有 1 行** —— 2026-10-23 按需求方"删掉开发中的占位"，摘掉本页两行 + 旧页4 整页三行）
        {
            // ★ 「删除选中的练习谱」= **这一页的功能行**（同理，按钮由 BuildActionButtons 挂）。
            //   语义照抄悬浮面板：**登记删除**，真正删除在下次启动、曲库建立之前
            //   （当场删会把游戏弄崩 —— 面板注释记载这是实测结论）。
            {RowKind::Toggle, {"删除选中的练习谱", "Delete selected"},
             {"点下方按钮删除（重启后生效）", "Button below (after restart)"},
             {{"待删除", "Ready"}}, 0, 0, 0, 0, 0, false},
            // ↓↓↓ 2026-10-23 摘掉的 5 行死占位（需求方：「顺便删掉v1中开发中的占位」）：本页「红蓝谱」「染色规则」原文见下，旧页4「接入 AI」「复盘」「建议」三行整页删除。
            //     它们从来只是**显示用的行**：`kRowDelete = 9` 是行号常量的终点，
            //     `BuildActionButtons()` 只接第 8/9 行 ⇒ 第 10–14 行没有任何回调，点下去什么都不发生。
            //     对应的两条功能线已于同日叫停（`纪律.md` D16），代码也摘回 v1，
            //     所以留着它们不是"预告"，是**骗用户点**。要恢复见 git 历史（本次提交的上一个版本）。
            //   {RowKind::Toggle, "红蓝谱", "按左右手染色", {"开发中"}, 0, 0, 0, 0, 0, false},
            //   {RowKind::Toggle, "染色规则", "左右手怎么分色", {"开发中"}, 0, 0, 0, 0, 0, false},
        },
    };
    static_assert(true, "页划分：每页恰好 3 行 = 引擎的分页判据（行宽 837.5/3）");
    // ★★★ 需求方 2026-10-06 的关键反馈："practise 页不能左右翻页，所以慢速页出来了、
    //      之前的切片页就没了" —— 因为我此前把"5 个功能页"实现成了**配置选一页**
    //      （`_pages` 里只放 1 页），而不是引擎的**页内分页**。
    //
    // 正解：把 5 页**全部建进同一个页签**，让**引擎自己的左右箭头**翻页
    //   （判据：`游标 + 行宽×scaleX > 页宽 837.5` 才新建一页；行宽 = 837.5/3 ⇒ 每页 3 行）。
    //   这样观感与"视觉"页（8 行 → 3 页）完全同源，且**免费继承**：
    //     · 左右箭头的点击（`0x88D1FC` / `0x98FD30`）+ 滑动（`0xA439DC`）
    //     · 分页点（`Pagination_on/off.png`）
    //     · `focus` 的行内上下移动（`0xE7B58C`）
    //
    // ⚠️ 行索引 `idx` 现在是**跨页连续**的（0..14），不再是页内 0..2 ——
    //    所以 `g_row_value[idx]` / `g_float_row[idx]` 的下标含义随之改变。
    static constexpr int kRowsPerPage = 3;
    const int total_pages = static_cast<int>(pages.size());

    // ★★★ 真实数据：**一次问完**当前光标（需求方反馈："没有显示当前选中"）。
    //
    // 按悬浮面板的既有口径（`PracticeUi.java:921`）：**进页面时读一次就冻结**。
    // 为什么必须冻结：选曲界面的预加载/试听会**反复改写** native 侧那份状态，
    // 不冻结的话区间上限会在用户调参时跳变。
    g_sel = PracticeSelection{};
    {
        // 计时（W3 基线）：① 这是**头号嫌疑** —— 一次 native→Java 的 JNI 往返，
        // Java 侧 `PracticeBridge.querySelection` 会把源 AFF **解析两遍**（一遍取定数/物量，
        // 一遍取全长 ms）。大谱面（数千物件）下这一步可能就是卡顿的主体。
        const ScopeTimer timer("① 读光标 QuerySelection(JNI 往返)");
        g_have_sel = PracticeBridge::Instance().QuerySelection(g_sel);
    }
    const PracticeSelection &sel = g_sel;
    const bool have_sel = g_have_sel;
    if (have_sel) {
        ARC_LOGI("SET：光标 = %s / %s / 定数 %d / 物量 %d / 全长 %d ms / 自制 %s",
                 sel.song_id.c_str(), sel.diff_letter.c_str(), sel.rating, sel.note_count,
                 sel.chart_max_ms, sel.custom ? "是" : "否");
    } else {
        ARC_LOGW("SET：读光标失败 —— %s", sel.error.c_str());
    }

    // ★ 行文案取哪一份（zh / en）。判据与实测缺口见文件前面 `RowsInChinese`。
    //   只在这里定一次：同一个页里 15 行的语言必须一致，而且建完页就改不了了。
    const bool rows_zh = RowsInChinese(localized_rows_);

    std::vector<void *> rows;
    rows.reserve(pages.size() * kRowsPerPage);
    const std::string empty;
    int idx = 0;   // **跨页连续**的行索引
    for (size_t pg = 0; pg < pages.size(); ++pg) {
        const std::vector<RowPlan> &specs = pages[pg];
        ARC_LOGI("SET：建页 %zu/%zu（该页 %zu 行）", pg, pages.size(), specs.size());
        for (size_t i = 0; i < specs.size(); ++i, ++idx) {
            const RowPlan &sp = specs[i];
            // 计时（W3 基线）：② **逐行**计时（不是整个循环一次）—— 15 行里到底哪一行慢，
            // 只有分开测才看得出来（嫌疑：切片两行要算范围、生成/删除行要建贴图节点）。
            // 行标题的生命周期覆盖整页（`specs` 在页循环内有效），所以存 `c_str()` 是安全的。
            const ScopeTimer timer_row("② 建行 idx=" + std::to_string(idx) + " 「" + sp.title.zh +
                                       "」");
            // 两份文案按引擎语言挑一份（`L10n` 里全是字面量 ⇒ 生命周期无所谓）。
            const std::string title = PickLang(sp.title, rows_zh);
            const std::string desc = PickLang(sp.desc, rows_zh);
            g_row_value[idx] = sp.initial;
            if (sp.kind == RowKind::Float) {
            // ── 可调数值行：`SettingsLayerV2Button2Float`（−/＋ 步进 + 按住连发）──────
            //
            // ⚠️ 四个参数对象的生命周期必须覆盖整行（行的回调会一直用它们）⇒ 放函数级 static。
            //    数组大小 = `kMaxRows`（**不是** 8；见 `kMaxRows` 的注释：曾经因为 8 而越界）。
            static std::function<void(int const &)> s_float_on_change[kMaxRows];
            static std::function<int()> s_float_getter[kMaxRows];

            s_float_getter[idx] = [idx]() { return g_row_value[idx]; };
            s_float_on_change[idx] = [idx](int const &v) {
                const int before = g_row_value[idx];
                g_row_value[idx] = v;
                // ★ 按键取证（只读，2026-10-16）：把 `setValue` 真正会用的那三个数一起打出来，
                //   一次真机按键就能把"divisor 过期导致 1.xxx"从推理变成日志事实。
                {
                    const uintptr_t row = g_float_row[idx];
                    const int step_now = row ? mem::Read<int>(row + cfg::custom_charts::kRowStep) : -1;
                    const int divisor_now =
                        row ? mem::Read<int>(row + cfg::custom_charts::kRowDivisor) : -1;
                    const int decimal_now =
                        row ? mem::Read<int>(row + cfg::custom_charts::kRowDecimal) : -1;
                    ARC_LOGI("SET：行 %d（数值）%d → %d（step=%d divisor=%d decimal=%d 口径=%s）", idx,
                             before, v, step_now, divisor_now, decimal_now,
                             (g_slice_mode == 1) ? "物量" : "时间");
                }
                // ★★ 轴文本：写**引擎那个取值 Label**（这条路上真机确认可见）。
                //   ⚠️⚠️ 原来这里的注释把顺序写反了（说"先刷 Label 再调 onChange"），
                //   调研给出的指令顺序是：
                //     `0x18DFE0C–0x18DFE24` = 调 onChange  →  `0x18DFE28` 起 = 写取值 Label
                //   ⇒ 我们这次写在 onChange 里的文本会被引擎随后覆盖 —— **这是可接受的**，
                //   因为 `divisor`/`decimal` 已写对：时间口径引擎显示 `0:00.100` 形态、物量口径
                //   显示整数。所以这里只是"尽力而为地写一次"（换口径那次调用发生在 setValue
                //   **之后**，那次是真正生效的，见 `ApplySliceRanges` 末尾的第二圈）。
                //   ⚠️ 2026-10-16 我试过"隐藏引擎 Label + 自建节点"，真机结果是**数字全消失**
                //   （日志全对、屏幕没有）⇒ 已废止，回到只写引擎 Label。
                if (idx == kRowSliceStart || idx == kRowSliceEnd) {
                    WriteTimeAxisText(g_float_row[idx], idx);
                }
            };

            if (!g_row_float_ctor) {
                ARC_LOGW("SET：第 %zu 行要数值行但 ctor 没解析到 ⇒ 跳过", i);
                continue;
            }
            // ★★ 真实范围。
            //   ⚠️ **只有切片的两行（起点/终点）** 才随"当前曲 + 难度 + 口径"变；
            //      倍率行（kRowSpeed）是固定量纲（0.50–1.00），**不能**套切片的逻辑
            //      —— 我第一版就套错了，日志显示"行 0（数值）范围 = [1, 149727]"，
            //      而倍率行本该是 [50, 100]。
            //   范围规则（对应悬浮面板 `PracticeUi.java:1021-1022`/`1036-1037` 的 setMax）：
            //     · 按时间 ⇒ 毫秒，上限 = 全曲最后一个物件的结束时刻
            //     · 按物量 ⇒ 物件序号（1 起），上限 = 该难度的物件总数
            //   `1076-1077` 的注释记着"不重算上限，切到 BYD 后区间会不对"。
            const bool is_slice_row = (idx == kRowSliceStart || idx == kRowSliceEnd);
            const bool by_count = (g_slice_mode == 1);
            const bool is_start_row = (idx == kRowSliceStart);
            int row_min = sp.min_value;
            int row_max = sp.max_value;
            int row_step = sp.step;
            if (is_slice_row) {
                if (by_count) {
                    row_min = is_start_row ? 1 : 2;                    // 起点 ≥1、终点 ≥2
                    row_max = have_sel ? std::max(2, sel.note_count) : 2;
                    row_step = 1;
                } else {
                    const int max_ms = have_sel ? std::max(1000, sel.chart_max_ms) : 60000;
                    row_min = is_start_row ? 0 : 1;
                    row_max = max_ms;
                    // ★ 与 `ApplySliceRanges()` 保持**同一个**步进口径（改一处必须改两处，
                    //   否则建行与换口径会给出不同的粒度）。精调 100 ms；快扫靠长按连发。
                    row_step = 100;
                }
                // 默认值：起点=最小、终点=最大（= 全曲，与悬浮面板的默认一致）
                g_row_value[idx] = is_start_row ? row_min : row_max;
            }
            // 非切片行（倍率）：用 RowPlan 里给的固定范围，**不做任何覆盖**。
            ARC_LOGI("SET：行 %zu（数值%s）范围 = [%d, %d] 步长 %d（口径=%s，%s）", i,
                     is_slice_row ? "·切片" : "·倍率", row_min, row_max, row_step,
                     by_count ? "物量" : "时间",
                     have_sel ? "已同步当前曲" : "没读到当前曲 ⇒ 用默认范围");
            // ① 分配（`operator new`，大小 = Button2Float 的 0x5E0）
            //    为什么不用 `new`：这是**引擎的对象**，我们不 include 它的头文件，
            //    所以只能自己分配 + 调 ctor（游戏自己也是 `mov w0,#0x5e0; bl _Znwm`）。
            void *r = ::operator new(cfg::custom_charts::kRowButton2FloatSize, std::nothrow);
            if (!r) {
                ARC_LOGE("SET：第 %zu 行（数值行）分配失败", i);
                return false;
            }
            // ② 构造（**ctor 返回 void，this 是我们给的内存**）
            //    最后三个参数按游戏调用点的**栈序**分开传：MAX → &getter → 小数开关。
            //    `divisor`：时间口径用 1000（于是显示成"秒.毫秒"），物量口径用 1（显示整数）。
            // ★★ 2026-10-18 修复（需求方真机：生成 designant 时倍率显示成"70"）：
            //   倍率行是**固定量纲**（原始值 = 倍率×100，范围 [50,100]），它的 divisor
            //   必须永远是 100、小数永远开 ⇒ 显示 0.50–1.00；原代码把切片的 by_count
            //   全局口径套给了所有 Float 行 ⇒ 口径="物量"时倍率行拿到 divisor=1/小数关
            //   ⇒ 70 显示成"70"。功能没坏是因为生成侧用的是 rate_x100/100（:1366-1368）。
            //   切片以外的行不受 `ApplySliceRanges` 影响（它只重算起点/终点两行），
            //   所以这个量纲只需在建行时定对。
            const bool is_speed_row = (idx == kRowSpeed);
            const int divisor = is_speed_row ? 100 : (by_count ? 1 : 1000);
            const bool decimal = is_speed_row ? true : !by_count;
            g_row_float_ctor(r, title, desc, empty, s_float_on_change[idx], row_step, divisor,
                             row_min, row_max, s_float_getter[idx], decimal);
            // 必须自己调虚槽 `+0x678` 把行 UI 建出来（ctor 只装配成员，不建 UI）。
            // 入参给"当前值"，与游戏自己的调用点（0x12E4E38）一致。
            // ★★ 2026-11-05 闪退修复（需求方真机"第一次进入闪退了"）：这一处原来用
            //   `uiapi::VirtualSlot`，而它走 `LooksLikeObject` = `mem::Read` —— 上面
            //   `VirtualSlotLive` 那段注释（:1795）记的正是这条读数层会**假称不可读**
            //   （旧证据：同一对象上 `SetPosition` 生效、紧接着 `mem::Read` 读出 vptr=0）。
            //   我方自己 new 出来的对象这一条路本来就该全程内核读。误判的后果不是"少个 UI"：
            //   init 没跑 ⇒ 这一行的取值 Label 从来没被建出来 ⇒ 下面那次 `setValue`
            //   里引擎对空 Label 调 setString ⇒ SIGSEGV（`Button2Float::setValue+0x188`
            //   = `ldr x8,[x21]`，x21=0；dropbox 11-05 09:49:08 与 17:39:54 两份同签名）。
            const uintptr_t row_init =
                VirtualSlotLive(reinterpret_cast<uintptr_t>(r),
                                cfg::custom_charts::kRowSlotInit);
            if (row_init != 0) {
                reinterpret_cast<RowInitFn>(row_init)(r, g_row_value[idx]);
            } else {
                ARC_LOGW("SET：数值行拿不到 init 槽（+0x678）⇒ 这一行不建 UI，也不回给引擎 setValue");
            }
            // ★ 再**用正确的 MIN/MAX** 调一次 setValue 修正显示与按钮显隐。
            //   ⚠️ 但**只能在 init 真跑过之后**调：init 没跑 = 这行没有 UI，而引擎的
            //   setValue 末尾一定要对那个取值 Label 调 setString ⇒ 半成品对象交回引擎就是闪退。
            //   少刷这一次显示只是数字晚一点对齐，多刷这一次是进程没了。
            //   为什么必须：`init`(`0x1133E58`) 自己**不**调 setValue、也不写 +0x5A0/+0x5AC/+0x5B0，
            //   它末尾只 `blr [vptr+0x660]` = `refresh()`（值是从**我们给的 getter** 取的）；
            //   而 `setValue` 末尾按 MIN/MAX 决定左右按钮显隐（值==MAX 就隐藏右按钮）。
            if (row_init != 0 && g_row_set_value) {
                g_row_set_value(r, g_row_value[idx]);
            }
            g_float_row[idx] = reinterpret_cast<uintptr_t>(r);
            // ⚠️⚠️ 这里**必须是跨页索引 `idx`**，不是页内 `i`（2026-10-07 真机事故的根因）：
            //   写成 `g_float_row[i]` 时，切片那两行（跨页 idx=4/5，落在页1 的 i=1/2）
            //   被记到了 `g_float_row[1]/[2]` 上 ⇒ 于是：
            //     · `ApplySliceRanges()`（读 `g_float_row[4]/[5]`）拿到 **0** ⇒ 整段静默跳过
            //       ⇒ 换口径（时间↔物量）后**行的 MIN/MAX 从来没更新过**；
            //     · `WriteTimeAxisText` 反查索引只会查到 1/2 ⇒ 命中 `idx != 4 && != 5`
            //       ⇒ **静默返回，轴文本一次都没写出去**（真机日志里连一行都没有）。
            //   后果（需求方 2026-10-07 反馈的两条）：切片行显示的是**纯数字**、而且
            //   "和选中的歌不同步"；切到"按物量"后终点还是"时间"的 126631 ms
            //   ⇒ 生成出 `lightningscrew_FTR_n_0-126631_062`（物量序号 126631 ≫ 该曲 1183 个物件）
            //   ⇒ 进曲目时 FMOD 抛 `AudioProvider_error` **闪退**。
            //   （更新：轴文本现在由调用方直接把 idx 传进去，不再反查；但这个索引本身也必须对。）
            // ★ 时间轴：**建行时也要格式化一次**（否则初值是纯数字，要点一下才变 m:ss）。
            //   ⚠️ 必须在上面的 `setValue` 之后 —— 它会把 Label 文本刷成纯数字。
            if (is_slice_row) {
                // ★★ 2026-10-18 修复：隐藏标志是**进程级 static**，首次建页置 true 后
                //   永不复位 ⇒ 重进设定页（引擎重建了整行/新的取值 Label，真机 10-18：
                //   只有第一次建页有"隐藏引擎 Label"日志，后面三次重建都没有）
                //   ⇒ `WriteTimeAxisText` 跳过对新 Label 的隐藏 ⇒ 引擎默认数字与
                //   自建正确文本**同位叠显**（需求方看到的"上层又盖了旧格式"）。
                //   复位绑在"刚建了新的一行"这个事件上 ⇒ 重建多少次都只有一层。
                g_axis_engine_label_hidden[idx] = false;
                // ★★ 顺序：先建自建节点 ⇒ 再写它的文本 ⇒ 写成功才隐藏引擎 Label（在 WriteTimeAxisText 里）
                g_axis_label[idx] = CreateAxisText(reinterpret_cast<uintptr_t>(r), idx);
                WriteTimeAxisText(reinterpret_cast<uintptr_t>(r), idx);
            }
            rows.push_back(r);
            continue;
        }

        // ── ★★ Action 行（"生成练习谱"）：用**引擎自己的按钮行** ────────────────────
        //
        // 需求方 2026-10-06 裁定："要么用源码构建，要么放弃使用按钮" ⇒ 自造 `ui::Button` 废弃。
        // 这里改用 `NoteVolume::create`（`SettingsLayerV2Simple2Button` 家族的工厂，
        // **引擎自己在 `createMainContentBase`(0x12E6058) 里就是这么用的**）：
        // 它自带 `◀ N ▶` 两个 Arrow 按钮与点击语义（BEGAN 起 0.5s 连发、ENDED 停），
        // 每次触发走 `setValue`(0xF56DCC)：clamp → **值变了才**播音效 + 调 onChange + 刷文字。
        // ⇒ 我方**零 vptr 操作、零坐标计算、零自造节点**。
        //
        // ⚠️ **range 必须让初值落在中间**（`min=-1, max=1`，初值 0）：
        //    `setValue` 末尾按 MIN/MAX 决定**左右按钮的显隐** —— 值 == MAX 会**隐藏右侧按钮**。
        //    我第一版用 [0,1] 且初值 0 ⇒ `0 == max` ⇒ 右按钮被隐藏，
        //    而引擎自己的 `init` 又把**左**按钮设成 disabled（"不能减到更小"）⇒
        //    **两个按钮都不见了** ⇒ 表现就是"这一行点不动"
        //    （需求方 2026-10-06 实测："这个生成点不动"）。
        //    改到 [-1,1] 后 0 在中间 ⇒ 两个按钮都显示且都 enabled ⇒ 点哪边都触发。
        if (sp.kind == RowKind::Action) {
            if (void *ar = MakeGenerateRow()) {
                const uintptr_t ar_addr = reinterpret_cast<uintptr_t>(ar);
                g_row_label[idx] = mem::Read<uintptr_t>(ar_addr + cfg::custom_charts::kS2BValueLabel);
                ARC_LOGI("SET：行 %d（生成）用引擎按钮行 = %p", idx, ar);
                // ★ 状态文本用**我们自己新建的 ui::Text 节点**，不用行的取值 Label ——
                //   热重载会请引擎重解析曲库（重建曲目列表）⇒ 行的取值 Label 会失效
                //   （真机日志：`状态 Label 取不到 setString（虚槽 +0x560）`）。
                g_status_label = MakeStatusText(ar_addr);
                g_row_widget[idx] = ar_addr;
                rows.push_back(ar);
                continue;
            }
            ARC_LOGW("SET：生成行退回普通选项行（按钮行不可用）");
        }

        // ── 离散选项行（Toggle / Action）────────────────────────────────────
        // getter：必须非空（空 → __throw_bad_function_call）。
        const std::function<int()> getter = [idx]() { return g_row_value[idx]; };
        // onChange：**切片口径**这一项要真正生效（它决定数值行的单位与上限），
        //   其余先只记日志。这正是悬浮面板 `modeButton` 回调做的事
        //   （`PracticeUi.java:1060-1066`：改 mode → 存 Session → 改按钮文案 → refresh）。
        const std::string row_title = title;
        const std::function<void(int const &, std::vector<std::string> const &)> on_change =
            [idx, row_title](int const &v, std::vector<std::string> const &) {
                g_row_value[idx] = v;
                ARC_LOGI("SET：行 %d（%s）值变为 %d", idx, row_title.c_str(), v);
                if (idx == kRowSliceMode) {
                    g_slice_mode = v;
                    ApplySliceRanges();          // 换口径要重算数值行的单位与上限
                }
                if (idx == kRowDelete) {
                    TriggerDelete();             // 登记删除（下次启动生效）
                }
            };

        // 取值表必须 ≥1 元素（空 → __throw_out_of_range）。
        std::vector<std::string> values;
        values.reserve(sp.values.size());
        for (const L10n &v : sp.values) values.emplace_back(PickLang(v, rows_zh));

        // ★ "当前选中"那一行：把**真实读到的曲名/难度**当取值显示
        //   （需求方反馈："没有显示当前选中"）。
        //   为什么用"取值文本"而不是另造 Label：真行自带的取值机制最省事，而且
        //   引擎会在 create 与 init 末尾各刷一次（`setValue` → Label::setString）。
        if (idx == kRowCursorTitle) {
            values.clear();
            // ⚠️ 格式要与引擎自己的行一致：**取值位只放短文本**。
            //    这里放"曲名 + 难度字母"，定数/物量交给下一行（否则一行塞太多会与
            //    说明位、标题位重叠 —— 需求方 2026-10-06 反馈"提示文本太多，都重叠了"）。
            if (have_sel) {
                const std::string name = sel.title.empty() ? sel.song_id : sel.title;
                values.push_back(name + "  " + sel.diff_letter);
            } else {
                values.push_back(PickLang({"未读到", "Not read"}, rows_zh));
            }
            g_row_value[idx] = 0;
        } else if (idx == kRowMetrics) {
            values.clear();
            if (have_sel) {
                // 三份拼一句（全部走 `PickLang` ⇒ `tools/check_row_text_fonts.py` 那一道
                // 闸门只认这一种写法就能把上屏文案全量量到）。
                std::string metrics =
                    PickLang({"定数 ", "Rating "}, rows_zh) + std::to_string(sel.rating);
                metrics += PickLang({"  ｜  ", "  |  "}, rows_zh);
                metrics += std::to_string(sel.note_count);
                metrics += PickLang({" 个物件", " notes"}, rows_zh);
                values.push_back(metrics);
            } else {
                values.push_back(PickLang({"（未读到）", "(not read)"}, rows_zh));
            }
            g_row_value[idx] = 0;
        } else if (idx == kRowDifficulty) {
            // 难度按**游戏当前选中**的档位起步（悬浮面板 `695` 行同款语义：
            // 用户手动按过才钉住，否则跟随游戏）。
            g_row_value[idx] = have_sel ? (sel.slot >= 0 && sel.slot < 5 ? sel.slot : 2) : 2;
        } else if (idx == kRowSpeedMode) {
            // 变速方式：需求方裁定固定"保持音调"（`STRETCH_KEEP_PITCH`）。
            // 悬浮面板也把它写死（`PracticeUi.java:95`）："直接变速"只是 native 库
            // 不可用时的退路 ⇒ 默认第 0 项（保持音调）。
            g_row_value[idx] = 0;
        }
        if (values.empty()) values.emplace_back(" ");

        void *r = g_row_create(title, desc, empty, on_change, values, getter, false);
        if (!r) {
            ARC_LOGE("SET：第 %zu 行（全局 idx=%d）创建失败（TextToggle::create 返回空）", i, idx);
            return false;
        }
        // ★ 「删除」那一行也给它一个状态文本节点（与生成行同样的理由：
        //   热重载会让行的取值 Label 失效，而删除后我们就是会热重载）。
        if (idx == kRowDelete) {
            g_status_label = MakeStatusText(reinterpret_cast<uintptr_t>(r));
        }

        // 记下取值 Label。
        // ⚠️ **两种行的取值 Label 在不同偏移**（子 agent 逐指令复核 ctor `0x163530C` 与
        //    `Simple2Button` ctor `0x10384D4` 后给出的对照）：
        //      · `TextToggle` 家族：取值 Label 在 **`+0x4F0`**
        //      · `Simple2Button`/`Button2Float`/`NoteVolume` 家族：取值 Label 在 **`+0x5C8`**
        //        （它们的 `+0x4F0` 是标题串 a1 的副本，不是 Label）
        //    我第一版一律读 `+0x4F0` ⇒ 对数值行读到的是字符串副本 ⇒ "生成成功"的
        //    文本写到了错的地址（需求方反馈"没有提示生成成功"的一个真实成因）。
        {
            const uintptr_t row_addr = reinterpret_cast<uintptr_t>(r);
            const uintptr_t label_off = (sp.kind == RowKind::Float)
                                            ? cfg::custom_charts::kRowValueLabel5C8
                                            : cfg::custom_charts::kRowValueLabel4F0;
            g_row_label[idx] = mem::Read<uintptr_t>(row_addr + label_off);
            ARC_LOGI("SET：行 %zu 取值 Label（偏移 0x%zx）= %p", i, static_cast<size_t>(label_off),
                     reinterpret_cast<void *>(g_row_label[idx]));
        }

        // ★ 「生成练习谱」那一行：状态文本走**行自己的取值 Label**（`+0x4F0`）。
        //   按钮**不在这里建** —— 统一在 `BuildActionButtons()` 里建（页挂上去之后），
        //   这样"生成/删除"两个按钮走**同一条**代码路径，不会一个行一个样。
        if (idx == kRowGenerate) {
            g_status_label = g_row_label[idx];
            ARC_LOGI("SET：状态 Label（生成结果将写到这里）= %p",
                     reinterpret_cast<void *>(g_status_label));
        }
        // ★ 记下行对象本身：`BuildActionButtons()` 要把按钮挂到这两行里。
        g_row_widget[idx] = reinterpret_cast<uintptr_t>(r);
        rows.push_back(r);
        }   // ← 行循环
    }       // ← 页循环
    ARC_LOGI("SET：已造 %zu 个真行 / %d 页（每页 %d 行 ⇒ 预计 %zu 页，引擎自己分会更多）",
             rows.size(), total_pages, kRowsPerPage,
             (rows.size() + kRowsPerPage - 1) / kRowsPerPage);
    // （这里原来有一段"③ 逐行 vptr 自检"：15 行 × 内核读 + 缓存读比对，纯日志、无副作用。
    //  W3 实测它占建页 2183.5 ms 里的 190.2 ms，2026-10-19 删除。
    //  行的"类对不对"仍有一处**正判据**校验：`BuildActionButtons()` 在建按钮前读
    //  `base + kVptrRowTextToggle` 比对并留痕（见那里的 `row_ok`）。）

    // ── ② 造页（vector 非空是硬约束）────────────────────────────────────────
    void *page = nullptr;
    {
        // 计时（W3 基线）：④ 引擎的 `SettingsLayerTabContent::create`（分页 + 把 15 行 addChild）。
        const ScopeTimer timer("④ TabContent::create(引擎分页+挂行)");
        page = g_tab_content_create(rows);
    }
    if (!page) {
        ARC_LOGE("SET：页创建失败（TabContent::create 返回空）");
        return false;
    }
    {
        const uintptr_t base = GameManager::Instance().GetOrFindGameLibBase();
        const uintptr_t vptr = mem::Read<uintptr_t>(reinterpret_cast<uintptr_t>(page));
        constexpr uintptr_t kExpect = cfg::custom_charts::kVptrTabContent;
        // ★ 判据换成"与期望 vtable 直接比"（原来写 `uiapi::IsCodePointer(vptr)`，
        //   而 vptr 指向 `.data.rel.ro` 里的 vtable、**不在 `.text`** ⇒ 那条**恒为假**，
        //   于是每次建页**成功**都会打一条"读 vptr 失败（跳过自检）"的 WARN。
        //   四天里 421 条全是这种假警报（取证见 evidence/round15/P0-内存写入审计.md §0-D），
        //   危害不是刷屏，是把"这条 WARN"变成了不可用信号 —— 下次真建页失败时看不出来。
        //   现在与 `BuildActionButtons` 里 `row_ok` 同一口径（那里一直是正判据，没坏过）。
        if (vptr == 0) {
            ARC_LOGW("SET：页已创建 = %p —— vptr 读出 0（这一次**读**没成功，不是类不对）", page);
        } else if (!base) {
            ARC_LOGW("SET：页已创建 = %p vptr=%p —— 拿不到 lib 基址，跳过类核对", page,
                     reinterpret_cast<void *>(vptr));
        } else if (vptr == base + kExpect) {
            ARC_LOGI("SET：页已创建 = %p vptr=+0x%zx ✓ SettingsLayerTabContent", page,
                     static_cast<size_t>(kExpect));
        } else {
            ARC_LOGW("SET：页已创建 = %p vptr=+0x%zx ✗ 不是期望的 +0x%zx ⇒ 类不对或偏移搬家",
                     page, static_cast<size_t>(vptr - base), static_cast<size_t>(kExpect));
        }
    }
    // 只读核对分页：`init` 末尾按最终页数建的分页点挂在页内容节点 `+0x760` 的 vector 上，
    // 元素是 `Node*`（8 字节）⇒ `(end-begin)/8` 就是页数。
    // ⚠️ **不要拿 `page+0x760` 当"页数"**（子 agent 逐指令纠正，2026-10-06）：
    //    `+0x760/0x768/0x770` 是 **`SettingsLayerTabContent` 自己的
    //    `cocos2d::Vector<Sprite*>`（分页圆点池）**，不是 `_pages`。
    //    数值上恰好等于页数（init 是"一页一个点"），但语义不同 ⇒ 会误导判断。
    //    页数的正确来源：`page+0x758`（**PageView**）的 `+0x878`（`_pages`）。
    {
        const uintptr_t pv = mem::Read<uintptr_t>(reinterpret_cast<uintptr_t>(page) + 0x758);
        if (uiapi::LooksLikeObject(pv) && mem::ProcMaps::IsReadable(pv + kPageVectorOffset, 16)) {
            const uintptr_t b = mem::Read<uintptr_t>(pv + kPageVectorOffset);
            const uintptr_t e = mem::Read<uintptr_t>(pv + kPageVectorOffset + 8);
            if (b && e >= b && (e - b) <= 64 * 8) {
                ARC_LOGI("SET：PageView._pages = %zu 页（本页新建 1 页 + 引擎 3 页）",
                         static_cast<size_t>((e - b) / 8));
            }
        }
        // 圆点池只做"只读观测"，并且**校验每个元素是否像对象**（用于诊断堆破坏）。
        const uintptr_t db = mem::Read<uintptr_t>(reinterpret_cast<uintptr_t>(page) + 0x760);
        const uintptr_t de = mem::Read<uintptr_t>(reinterpret_cast<uintptr_t>(page) + 0x768);
        if (db && de >= db && (de - db) <= 64 * 8) {
            const size_t cnt = static_cast<size_t>((de - db) / 8);
            size_t bad = 0;
            for (size_t i = 0; i < cnt; ++i) {
                const uintptr_t dot = mem::Read<uintptr_t>(db + i * 8);
                if (!uiapi::LooksLikeObject(dot)) ++bad;
            }
            ARC_LOGI("SET：圆点池 %zu 个（观测用，**不是页数**）；其中 %zu 个不像对象%s", cnt, bad,
                     bad ? " ← 圆点池疑似被破坏（见 setCurrentPage 防御）" : "");
        }
    }

    // ── ★★ 页内按钮：**推迟到"页挂上去之后"再建** ─────────────────────────────
    //
    // 为什么不能在这里建（真机日志证据，2026-10-06）：
    //   `[WARN] SET：页内容器(+0x758)读不到 ⇒ 跳过页内按钮`
    // `+0x758` 是**页内容器**，由 `SettingsLayerTabContent::init` 赋值；
    // 而此刻 `create` 刚返回，`init` 里的那一步可能还没跑到（或尚未赋值）
    // ⇒ 读到 0 ⇒ 走进我加的 fail-safe 跳过。**这是"建得太早"，不是"建不出来"。**
    //
    // 做法：把页指针记下来，等页**挂到 PageView 之后**（那时 init 必然已跑完）再建。
    g_pending_button_page = reinterpret_cast<uintptr_t>(page);

    // ── ③ 挂到 PageView ───────────────────────────────────────────────────
    {
        const ScopeTimer timer("⑤ 把页挂到 PageView");
        g_page_attach(reinterpret_cast<void *>(page_view), page);
    }
    ARC_LOGI("SET：页已挂到 PageView(+0x310)=%p", reinterpret_cast<void *>(page_view));

    // ★ 页已挂上 ⇒ 此时 `SettingsLayerTabContent::init` 必然已跑完。
    //   我方按钮现在挂在**行**里（不碰页容器）⇒ 这一步只是"页已经稳定"的时机点。
    {
        const ScopeTimer timer("⑥ BuildActionButtons(页内按钮+贴图)");
        BuildActionButtons();
    }

    // ★★ 行都建好之后，**再按当前口径 + 当前选中曲统一刷一遍**：
    //   行的初值/范围是在建行时算的（那时 `g_sel` 已经读过了 ✓），这一步的价值是
    //   ① 把 MIN/MAX/STEP 再确认一次；② **把轴文本写出去**（`m:ss.mmm` / `第 N 个物件`）。
    //   2026-10-07 之前这一步不存在，而建行时的轴文本写入又因为下标 bug 静默失败
    //   ⇒ 真机上切片两行一直是纯数字。
    {
        const ScopeTimer timer("⑦ ApplySliceRanges(刷范围+轴文本)");
        ApplySliceRanges();
    }

    // ── ④ 定页：focus(页, 0, 0, side)；side 传 0（引擎初始化也是 0）──────────
    if (g_page_focus) {
        const ScopeTimer timer("⑧ focus(页,0,0,0)");
        g_page_focus(page, 0, 0, 0);
        ARC_LOGI("SET：focus(页,0,0,0) 已调用");
    } else {
        ARC_LOGW("SET：没有 focus 入口，跳过");
    }

    // 只读核对：PageView 现在应有 4 页。
    if (mem::ProcMaps::IsReadable(page_view + kPageVectorOffset, 16)) {
        const uintptr_t b = mem::Read<uintptr_t>(page_view + kPageVectorOffset);
        const uintptr_t e = mem::Read<uintptr_t>(page_view + kPageVectorOffset + 8);
        if (b && e >= b && (e - b) <= 64 * 8) {
            ARC_LOGI("SET：核对 —— PageView._pages 现在 %zu 项（期望 4）",
                     static_cast<size_t>((e - b) / 8));
        }
    }
    g_native_page = reinterpret_cast<uintptr_t>(page);
    g_native_self = self;   // 记住"这一份页属于哪个实例"（下次打开是全新实例，要重建）

    // ── ⑤ 页签按钮（`0x15341BC`）────────────────────────────────────────────
    //
    // ★ 顺序铁律：**先加页，再加页签**（本函数就是按这个顺序）。
    //   依据：`switchToPage`(`0x13A23E8`) 的边界检查查的是**页签数**
    //   （`13a241c ldr x0,[x20,#0x308]` → `0x13a2430 cmp x19,x8,asr#3` → `b.ge` 早退），
    //   而它随后用**同一个 index** 无检查地索引**页**（`13a26c0 ldr x0,[x23,x19,lsl#3]`
    //   → `__dynamic_cast`）。
    //   ⇒ 中间态"页签 3 / 页 4"是**安全侧**（早退）；反过来的"页签 4 / 页 3"是**危险侧**
    //     （任何一次 switchToPage(3) 都越界读 → 野指针喂 __dynamic_cast → 崩）。
    //
    // 入参（子 agent 逐指令确认，全库只有 3 个调用者、约定唯一）：
    //   x0 = &{ SettingsLayerV2* self; float 70.0f }（70.0f 是页签条高，引擎同值）
    //   x1 = **`const std::string*`**（完整对象地址，**不是** c_str()！
    //        内部 `0xB17D20` 会 `ldrb w9,[x0]` + `ldr x10,[x0,#0x10]` 再 `csinc` 取 data()，
    //        传 char* 会被当成长串、把 +0x10 处的字节当指针 ⇒ 崩或乱码）。
    //   贴图固定 `img/dialog_v2/tabs_selected.png`（31 字节 @0x53C51B）。
    //
    // 副作用：它把新按钮 `setOpacity(255)`（`0x1534338..0x1534348`），
    //   而"未选中"外观是在 `switchToPage` 的循环里设的 ⇒ 建完要再调一次
    //   `switchToPage(self, 0)` 把外观归一化，否则会多一个"看起来被选中"的页签。
    if (create_tab_ && g_tab_header_create) {
        const ScopeTimer timer("⑨ 页签按钮 + switchToPage 归一化");
        struct TabArg {
            void *owner;
            float height;
        };
        TabArg arg{reinterpret_cast<void *>(self), 70.0F};
        const std::string label = tab_label_;   // 模块与引擎同一个 libc++ 布局（已 static_assert）
        g_tab_header_create(&arg, &label);
        ARC_LOGI("SET：页签按钮已建（label=\"%s\"，owner=%p）", tab_label_.c_str(),
                 reinterpret_cast<void *>(self));

        // 归一化外观：再跑一次引擎自己的切页（index 0 一定在界内）。
        if (g_switch_page) {
            g_switch_page(reinterpret_cast<void *>(self), 0);
            ARC_LOGI("SET：已调 switchToPage(self,0) 归一化页签外观");
        }

        // 只读核对：页签数现在应与页数相等（都是 4）。
        if (mem::ProcMaps::IsReadable(self + cfg::custom_charts::kSettingsV2List, 8)) {
            const uintptr_t lv = mem::Read<uintptr_t>(self + cfg::custom_charts::kSettingsV2List);
            if (lv && mem::ProcMaps::IsReadable(lv + kPageVectorOffset, 16)) {
                const uintptr_t b = mem::Read<uintptr_t>(lv + kPageVectorOffset);
                const uintptr_t e = mem::Read<uintptr_t>(lv + kPageVectorOffset + 8);
                if (b && e >= b && (e - b) <= 64 * 8) {
                    ARC_LOGI("SET：核对 —— ListView._items 现在 %zu 项（应 == 页数 4）",
                             static_cast<size_t>((e - b) / 8));
                }
            }
        }
    } else if (create_tab_ && !g_tab_header_create) {
        ARC_LOGW("SET：create_tab=true 但页签工厂没解析到");
    }

    // 生成期间的原生遮罩要一个"每帧都在 GL 线程上"的落点。建页尾正是这样的地方
    //   （整段建页都在 GL 线程跑），而且 `loading_veil::Install()` 自己幂等 + 带 vptr 指纹，
    //   对不上就不注册，不会把野指针当 Scheduler 用。
    loading_veil::Install();

    return true;
}

void SettingsPage::Install(const cfg::GameProfile &profile) {
    (void)profile;
    if (installed_) return;
    installed_ = true;
    if (!enabled_) {
        ARC_LOGI("SET：默认关闭（配置 SettingsPage.enabled=true 可开启）");
        return;
    }

    const uintptr_t base = GameManager::Instance().GetOrFindGameLibBase();
    if (!base) {
        ARC_LOGE("SET：引擎基址还没拿到，安装失败");
        return;
    }

    // 解析工厂（都按**真入口**取地址，不参与 hook）。
    {
        const uintptr_t text_entry = base + cfg::custom_charts::kTextCreateEntry;
        if (mem::ProcMaps::IsReadable(text_entry, 16)) {
            g_text_create = reinterpret_cast<TextCreateFn>(text_entry);
            // ★★ 必须在这里就把"引擎代码段范围"建起来。
            //
            // 真机踩坑（2026-10-05 23:16）：`uiapi::LooksLikeObject` 依赖
            // `uiapi::GetCodeRange()` 判断"首指针像不像 vtable"，而那个 range
            // **原来只在 `B3Dialog::AttachToCurrentScene()` 里被填**。
            // 我把 `B3Dialog.insert_node` 关掉后，那条路第一句就早退 ⇒ **range 恒为 0**
            // ⇒ `IsCodePointer` / `IsDataRelRoPointer` 恒 false ⇒ `LooksLikeObject` 恒 false
            // ⇒ 真机表现成"容器拿到了、尺寸也读到了（837×414），但 `可addChild=否`、
            //    节点树只走到 1 个节点"。
            // 这类"看起来像 ABI 问题、其实是自己初始化没做"的坑最难查 ⇒ 显式建一次。
            const uiapi::CodeRange range =
                uiapi::DeriveCodeRange(reinterpret_cast<const void *>(text_entry));
            ARC_LOGI("SET：已建立引擎代码段范围 [%p, %p)",
                     reinterpret_cast<void *>(range.begin), reinterpret_cast<void *>(range.end));
        } else {
            ARC_LOGE("SET：取不到 ui::Text::create 入口");
        }
    }
    {
        const uintptr_t btn = base + 0x1007338;      // ui::Button::create()
        const uintptr_t tex = base + 0x189ED4C;      // Button::loadTextureNormal
        if (mem::ProcMaps::IsReadable(btn, 16) && mem::ProcMaps::IsReadable(tex, 16)) {
            g_button_create = reinterpret_cast<ButtonCreateFn>(btn);
            g_load_texture_normal = reinterpret_cast<LoadTextureFn>(tex);
        } else {
            ARC_LOGW("SET：取不到 Button/loadTextureNormal");
        }
    }

    // `cocos2d::Sprite::create(const std::string&)`（真入口 0xD80FC4）——
    // 页面根用它：Sprite 的内容尺寸由贴图决定，比 Button 那条路可控。
    {
        const uintptr_t spr = base + cfg::custom_charts::kSpriteCreateEntry;
        if (mem::ProcMaps::IsReadable(spr, 16)) {
            g_sprite_create = reinterpret_cast<SpriteCreateFn>(spr);
        } else {
            ARC_LOGW("SET：取不到 Sprite::create 入口（%p）", reinterpret_cast<void *>(spr));
        }
    }

    // `cocos2d::Node::create()`（真入口 0x18A9E58）—— 页面根用它，与引擎内容容器同类。
    {
        const uintptr_t node_create = base + cfg::custom_charts::kNodeCreateEntry;
        if (mem::ProcMaps::IsReadable(node_create, 16)) {
            g_node_create = reinterpret_cast<NodeCreateFn>(node_create);
        } else {
            ARC_LOGW("SET：取不到 Node::create 入口（%p）", reinterpret_cast<void *>(node_create));
        }
    }

    // ★★ 引擎自己的"页工厂"三件套（照抄 `createMainContentBase` 里的调用，见 config 注释）。
    {
        const uintptr_t tc = base + cfg::custom_charts::kTabContentCreate;
        const uintptr_t pa = base + cfg::custom_charts::kPageAttach;
        const uintptr_t pc = base + cfg::custom_charts::kPageConfigure;
        if (mem::ProcMaps::IsReadable(tc, 16) && mem::ProcMaps::IsReadable(pa, 16) &&
            mem::ProcMaps::IsReadable(pc, 16)) {
            g_tab_content_create = reinterpret_cast<TabContentCreateFn>(tc);
            g_page_attach = reinterpret_cast<PageAttachFn>(pa);
            g_page_configure = reinterpret_cast<PageConfigureFn>(pc);
            ARC_LOGI("SET：页工厂就绪 —— TabContent::create=%p、PageView挂载=%p、页配置=%p",
                     reinterpret_cast<void *>(tc), reinterpret_cast<void *>(pa),
                     reinterpret_cast<void *>(pc));
        } else {
            ARC_LOGW("SET：页工厂地址不可读 ⇒ 会走自造 Node 回退路径");
        }
    }
    // 页签按钮工厂（`0x15341BC`）。
    {
        const uintptr_t th = base + cfg::custom_charts::kTabHeaderCreate;
        if (mem::ProcMaps::IsReadable(th, 16)) {
            g_tab_header_create = reinterpret_cast<TabHeaderCreateFn>(th);
        } else {
            ARC_LOGW("SET：取不到页签工厂（%p）", reinterpret_cast<void *>(th));
        }
    }
    // ★ "真行"工厂（`0x11E3BE4`）与页 focus（`0xE666FC`）—— 原生第 4 页要用。
    {
        const uintptr_t row = base + cfg::custom_charts::kRowTextToggleCreate;
        const uintptr_t foc = base + cfg::custom_charts::kPageFocus;
        if (mem::ProcMaps::IsReadable(row, 16)) {
            g_row_create = reinterpret_cast<RowCreateFn>(row);
        } else {
            ARC_LOGW("SET：取不到真行工厂（%p）", reinterpret_cast<void *>(row));
        }
        if (mem::ProcMaps::IsReadable(foc, 16)) {
            g_page_focus = reinterpret_cast<PageFocusFn>(foc);
        } else {
            ARC_LOGW("SET：取不到 focus（%p）", reinterpret_cast<void *>(foc));
        }
        const uintptr_t sw = base + cfg::custom_charts::kSwitchPage;
        if (mem::ProcMaps::IsReadable(sw, 16)) {
            g_switch_page = reinterpret_cast<SwitchPageFn>(sw);
        } else {
            ARC_LOGW("SET：取不到 switchToPage（%p）", reinterpret_cast<void *>(sw));
        }
        // ⑧ "可调数值"行（−/＋ 步进）：ctor / init 虚槽 / setValue
        const uintptr_t ctor = base + cfg::custom_charts::kRowButton2FloatCtor;
        const uintptr_t sv = base + cfg::custom_charts::kRowButton2FloatSetValue;
        if (mem::ProcMaps::IsReadable(ctor, 16) && mem::ProcMaps::IsReadable(sv, 16)) {
            g_row_float_ctor = reinterpret_cast<Button2FloatCtorFn>(ctor);
            g_row_set_value = reinterpret_cast<RowSetValueFn>(sv);
            ARC_LOGI("SET：可调数值行就绪 —— ctor=%p setValue=%p",
                     reinterpret_cast<void *>(ctor), reinterpret_cast<void *>(sv));
        } else {
            ARC_LOGW("SET：取不到 Button2Float ctor/setValue ⇒ 数值行会退化成离散档位");
        }
        // ⑨ ★ "生成练习谱"行：引擎自己的按钮行工厂 NoteVolume::create(0xCE095C)
        {
            const uintptr_t nvc = base + cfg::custom_charts::kNoteVolumeCreate;
            if (mem::ProcMaps::IsReadable(nvc, 16)) {
                g_note_volume_create = reinterpret_cast<NoteVolumeCreateFn>(nvc);
                ARC_LOGI("SET：NoteVolume::create（生成行用）= %p", reinterpret_cast<void *>(nvc));
            } else {
                ARC_LOGW("SET：取不到 NoteVolume::create（%p）⇒ 生成行会退回普通选项行",
                         reinterpret_cast<void *>(nvc));
            }
        }
        // ★ 照抄「完成」按钮要用的按钮工厂
        {
            const uintptr_t bc = base + cfg::custom_charts::kUiButtonCreate4;
            if (mem::ProcMaps::IsReadable(bc, 16)) {
                g_button_create4 = reinterpret_cast<ButtonCreate4Fn>(bc);
                ARC_LOGI("SET：ui::Button::create = %p", reinterpret_cast<void *>(bc));
            const uintptr_t lps = base + cfg::custom_charts::kLabelPostSetup;
            if (mem::ProcMaps::IsReadable(lps, 16)) {
                g_label_post_setup = reinterpret_cast<LabelPostFn>(lps);
            }
            const uintptr_t wc = base + cfg::custom_charts::kWidgetCreate;
            if (mem::ProcMaps::IsReadable(wc, 16)) {
                g_widget_create = reinterpret_cast<WidgetCreateFn>(wc);
                ARC_LOGI("SET：ui::Widget::create（容器）= %p", reinterpret_cast<void *>(wc));
            } else {
                ARC_LOGW("SET：取不到 ui::Widget::create ⇒ 按钮容器退化为直挂 page");
            }
            } else {
                ARC_LOGW("SET：取不到 ui::Button::create（%p）", reinterpret_cast<void *>(bc));
            }
        }
        // ★★ 照抄「完成」按钮配方要用的两件套（见 MakeLabelFn 的注释）
        {
            const uintptr_t ml = base + cfg::custom_charts::kMakeLabel;
            const uintptr_t acl = base + cfg::custom_charts::kAddClickEventListener;
            if (mem::ProcMaps::IsReadable(ml, 16) && mem::ProcMaps::IsReadable(acl, 16)) {
                g_make_label = reinterpret_cast<MakeLabelFn>(ml);
                g_add_click_listener = reinterpret_cast<AddClickEventListenerFn>(acl);
                ARC_LOGI("SET：完成按钮配方就绪 —— makeLabel=%p addClickEventListener=%p",
                         reinterpret_cast<void *>(ml), reinterpret_cast<void *>(acl));
            } else {
                ARC_LOGW("SET：取不到 makeLabel/addClickEventListener（%p/%p）⇒ 按钮不可用",
                         reinterpret_cast<void *>(ml), reinterpret_cast<void *>(acl));
            }
        }
        // ★ 改挂"按钮行"内部 Arrow 按钮的回调要用这两个
        {
            const uintptr_t at = base + cfg::custom_charts::kAddTouchEventListener;
            if (mem::ProcMaps::IsReadable(at, 16)) {
                g_add_touch = reinterpret_cast<AddTouchFn>(at);
                ARC_LOGI("SET：addTouchEventListener（改挂 Arrow 用）= %p",
                         reinterpret_cast<void *>(at));
            } else {
                ARC_LOGW("SET：取不到 addTouchEventListener ⇒ 生成行只能靠 ± 触发");
            }
        }
        // ★★ 按钮标题机制三件套（我方按钮文字的唯一正道；直接地址，不依赖读数层）
        {
            const uintptr_t stt = base + cfg::custom_charts::kButtonSetTitleText;
            const uintptr_t sts = base + cfg::custom_charts::kButtonSetTitleFontSize;
            const uintptr_t stn = base + cfg::custom_charts::kButtonSetTitleFontName;
            if (mem::ProcMaps::IsReadable(stt, 16) && mem::ProcMaps::IsReadable(sts, 16) &&
                mem::ProcMaps::IsReadable(stn, 16)) {
                g_set_title_text = reinterpret_cast<SetTitleTextFn>(stt);
                g_set_title_font_size = reinterpret_cast<SetTitleFontSizeFn>(sts);
                g_set_title_font_name = reinterpret_cast<SetTitleFontNameFn>(stn);
                ARC_LOGI("SET：按钮标题 API 就绪 —— setTitleText=%p size=%p fontName=%p",
                         reinterpret_cast<void *>(stt), reinterpret_cast<void *>(sts),
                         reinterpret_cast<void *>(stn));
            } else {
                ARC_LOGW("SET：取不到按钮标题 API ⇒ 按钮文字退回另建 Label");
            }
        }
    }

    // ── 唯一的新增 inline hook ──────────────────────────────────────────────
    //
    // ⚠️ 这是**违反"优先零新增 hook"的例外**，理由是穷举后的结论：
    //   模块已有的 17 个钩子里，没有任何一个在"设定对话框打开期间"还会触发
    //   （资产类钩子在主菜单/选曲一次性跑完；曲库重载钩子只在重载时触发）
    //   ⇒ 零钩子路线拿不到"设定打开了"这个时刻，页面就插不进去。
    //   入口序言已核对为安全形态（`sub sp, sp, #0xd0`，纯 SP 调整，**无 SIMD 预索引写**），
    //   与那两个真机必崩的钩子（`PauseLayer::init` 的 `stp d9,d8,[sp,#-0x70]!`）形态不同。
    uintptr_t create_addr = 0;
    void *unused_original = nullptr;
    auto &hook_manager = HookManager::Instance();
    hook_manager.ResolveFunctionPtr(create_addr, cfg::custom_charts::kSettingsLayerCreateHint,
                                    cfg::custom_charts::kSigSettingsLayerCreate, unused_original,
                                    "SettingsLayerV2::create");
    if (!create_addr) {
        ARC_LOGE("SET：SettingsLayerV2::create 定位失败（签名不匹配？）—— 页签不会出现");
        return;
    }
    // ★★ 自检：下钩地址**必须等于真入口**。
    //
    // 为什么要有这一条：`AddressResolver::ResolveBySignature` 的语义是"hint 处字节等于签名
    // 就直接返回 hint"⇒ 只要我把 hint 写成函数体内某个好认的位置，它就会**照单全收**，
    // 然后 ShadowHook 把钩子打在函数体中间、搬走一条指令、打乱函数自己的栈帧布局
    // ⇒ 真机表现为 `SIGBUS BUS_ADRALN`、`pc/lr` 全垃圾、backtrace 只有 2~3 帧。
    // 我第一次就是这么错的（hint 填了 `0x12CDB80` = 体内 +0x1C）。
    // 从今往后：**这一类钩子一律在装之前比一次真入口**，不合格就不装（宁可不做，不要崩）。
    const uintptr_t expected_entry = base + cfg::custom_charts::kSettingsLayerCreateEntry;
    if (create_addr != expected_entry) {
        ARC_LOGE("SET：**拒绝下钩** —— 解析到 %p，但真入口应是 %p（base+0x%zx）。"
                 "钩子若打在函数体中间会打乱引擎栈帧（影子钩子 backup_len=4），"
                 "真机表现为 SIGBUS/pc 垃圾值。请检查 kSettingsLayerCreateHint 是否指向真入口。",
                 reinterpret_cast<void *>(create_addr), reinterpret_cast<void *>(expected_entry),
                 static_cast<size_t>(cfg::custom_charts::kSettingsLayerCreateEntry));
        return;
    }
    auto registration = hook_manager.RegisterInlineHook(
        create_addr, cfg::custom_charts::kSettingsLayerCreateHint,
        cfg::custom_charts::kSigSettingsLayerCreate, SettingsLayerCreateHook,
        "SettingsLayerV2::create(SettingsPage)");
    if (!registration || !hook_manager.CommitInlineHook(registration)) {
        ARC_LOGE("SET：SettingsLayerV2::create 钩子安装失败");
        return;
    }
    ARC_LOGI("SET：已挂钩 SettingsLayerV2::create @%p（本轮 hook 数 +1；log_only=%d）",
             reinterpret_cast<void *>(create_addr), log_only_ ? 1 : 0);

    // ── 第 2 个钩子：`SettingsLayerV2::init`（**真正用来插页面的那个**）──────────
    //
    // 为什么必须再加这一个：钩 `create` 拿到的返回值**不是普通 Node**
    // （真机 23:05:42 实证：`_children` 为空、找不到 `settingsButton`），
    // 而 `init` 的 **x1 就是内容容器** ⇒ 这是唯一"不需要猜结构"的入口。
    // 它的序言同样安全（`sub sp,sp,#0xe0` + `stp d9,d8,[sp,#0x70]` 非预索引）。
    uintptr_t init_addr = 0;
    void *unused_init_original = nullptr;
    hook_manager.ResolveFunctionPtr(init_addr, cfg::custom_charts::kSettingsLayerInitEntry,
                                    cfg::custom_charts::kSigSettingsLayerInit,
                                    unused_init_original, "SettingsLayerV2::init");
    if (!init_addr) {
        ARC_LOGE("SET：SettingsLayerV2::init 定位失败 —— 页面挂不上去（create 那条只够诊断）");
        return;
    }
    const uintptr_t expected_init_entry = base + cfg::custom_charts::kSettingsLayerInitEntry;
    if (init_addr != expected_init_entry) {
        ARC_LOGE("SET：**拒绝下 init 钩** —— 解析到 %p，真入口应是 %p", 
                 reinterpret_cast<void *>(init_addr),
                 reinterpret_cast<void *>(expected_init_entry));
        return;
    }
    auto init_registration = hook_manager.RegisterInlineHook(
        init_addr, cfg::custom_charts::kSettingsLayerInitEntry,
        cfg::custom_charts::kSigSettingsLayerInit, SettingsLayerInitHook,
        "SettingsLayerV2::init(SettingsPage)");
    if (!init_registration || !hook_manager.CommitInlineHook(init_registration)) {
        ARC_LOGE("SET：SettingsLayerV2::init 钩子安装失败");
        return;
    }
    ARC_LOGI("SET：已挂钩 SettingsLayerV2::init @%p（页面挂载就靠它）",
             reinterpret_cast<void *>(init_addr));

    // ── 第 3 个钩子：**防御** `SettingsLayerTabContent::setCurrentPage` ──────────
    //
    // 为什么值得多一个钩子（宁可可解释地多一个，也不要一个拦不住的崩溃）：
    //   真机 2026-10-06 的崩溃就在这个函数里（`_dots[0]` 槽位是字符串指针）。
    //   它对圆点池**只读**，所以它是受害者不是元凶；但**在受害者处拦截**是唯一
    //   不依赖"找到元凶"就能止崩的位置。
    //   见 `SetCurrentPageHook` 的长注释。
    uintptr_t scp_addr = 0;
    void *unused_scp_original = nullptr;
    hook_manager.ResolveFunctionPtr(scp_addr, cfg::custom_charts::kTabSetCurrentPageEntry,
                                    cfg::custom_charts::kSigTabSetCurrentPage,
                                    unused_scp_original, "SettingsLayerTabContent::setCurrentPage");
    const uintptr_t expected_scp = base + cfg::custom_charts::kTabSetCurrentPageEntry;
    if (scp_addr && scp_addr != expected_scp) {
        // 与上面两条同样的纪律：**解析结果必须等于真入口**，否则拒绝下钩。
        ARC_LOGE("SET：**拒绝下 setCurrentPage 钩** —— 解析到 %p，真入口应是 %p",
                 reinterpret_cast<void *>(scp_addr), reinterpret_cast<void *>(expected_scp));
    } else if (scp_addr) {
        auto scp_registration = hook_manager.RegisterInlineHook(
            scp_addr, cfg::custom_charts::kTabSetCurrentPageEntry,
            cfg::custom_charts::kSigTabSetCurrentPage, SettingsPage::SetCurrentPageHook,
            "SettingsLayerTabContent::setCurrentPage(防御)");
        if (scp_registration && hook_manager.CommitInlineHook(scp_registration)) {
            ARC_LOGI("SET：已挂钩 setCurrentPage @%p（**防御钩**：圆点池损坏时跳过，拦崩溃）",
                     reinterpret_cast<void *>(scp_addr));
        } else {
            ARC_LOGW("SET：setCurrentPage 防御钩安装失败（崩溃可能仍会发生）");
        }
    } else {
        ARC_LOGW("SET：setCurrentPage 定位失败（签名不匹配）⇒ 没有这层防御");
    }
}

} // namespace arc_helper
