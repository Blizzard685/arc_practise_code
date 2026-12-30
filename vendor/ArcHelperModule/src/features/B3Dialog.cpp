#include "features/B3Dialog.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <sys/prctl.h>   // PR_GET_NAME：自证当前线程名（UI 只能在 GL 线程碰）

#include <mutex>

#include "config/CustomChartConfig.h"
#include "manager/HookManager.hpp"
#include "utils/Log.h"
#include "utils/MemoryUtils.hpp"
#include "utils/UiNodeApi.hpp"

namespace arc_helper {
namespace {


// 参数是**引用**（ABI 上就是传指针；照签名写更不容易出错）。
using TextCreateFn = void *(*)(const std::string &text, const std::string &font, float size);
using NodeVoidFn = void (*)(void *node);

// `ui::Text::create` 的地址（本 profile 0x18258C0）。
TextCreateFn g_text_create = nullptr;

// CSLoader::createNode(const std::string&) = 0xBAD5D0（加载现成 .csb 布局）。
using CsbCreateFn = void *(*)(const std::string &path);
CsbCreateFn g_csb_create = nullptr;

// `ui::Button::create()`（**无参版**）= `0x1007338`。造出来的按钮**完全不可见**
// （4 个渲染器指针全 NULL、contentSize=(0,0)），必须先 `loadTextureNormal` 才有外观。
// 好消息：它的 ctor 结尾**已经 `setTouchEnabled(true)`**（所以按钮天生可点）。
using ButtonCreateFn = void *(*)();
ButtonCreateFn g_button_create = nullptr;

// `ui::Button::loadTextureNormal(const std::string&, int texType)` = `0x189ED4C`。
// `texType`：0 = NORMAL、1 = PRESSED（其他值不改贴图）；
// 路径相对**引擎资源根**、**不带 `assets/`**；调用后**会自动把 contentSize 设成贴图尺寸**
// （末尾 `bl 0x1863598`），所以**不要再手动 setContentSize**。
using LoadTextureFn = void (*)(void *, const std::string &, int);
LoadTextureFn g_load_texture_normal = nullptr;

// 记住"设定按钮"的指针，用于并排对比位置（只用于诊断/对齐计算）。
uintptr_t g_settings_button = 0;

// 节点虚函数：按**字节偏移**取（见 §7.2b 的 vtable 槽表）。
//   Node::addChild(Node*)         虚槽 +0x1E8
//   Node::setPosition(const Vec2&)虚槽 +0x98
//   Node::setVisible(bool)        虚槽 +0x158（Widget 门禁用的也是这个；Node 上同样有效）
template <typename Fn>
Fn NodeVirtual(void *node, size_t byte_offset) {
    if (!node) return nullptr;
    void **vptr = *reinterpret_cast<void ***>(node);
    if (!vptr) return nullptr;
    return reinterpret_cast<Fn>(vptr[byte_offset / sizeof(void *)]);
}

// PauseLayer::init 的偏移（vtable +0x628）与 CSB 根节点成员偏移（+0x2F0）。
// ⚠️ 原函数一律用 `CALL_ORIG(PauseLayerInitHook, ...)`（蹦床），不要自己存指针 ——
// 那会拿到目标函数本身 ⇒ 无限递归爆栈（RuntimeSpeed 第一次实现踩过这个坑）。

// 我们插入的文本节点 + 待显示文本。
void *g_text_node = nullptr;
std::mutex g_text_mutex;
std::string g_pending_text = "PAC";
std::atomic<bool> g_probe_logged{false};

// 注：字体名不再经模块的 `std::string` 传给引擎（ABI 风险，见 `MakeShortString` 的注释）。
// 现在传 "Arial"（引擎内置字体别名，长度也满足短串 ≤22）。

// ── 安全检查工具箱 ────────────────────────────────────────────────────────────
//
// 这一段的全部意义：**不确定就什么都不做**。
// 教训（2026-10-05）：之前直接 hook `PauseLayer::init` 当挂载点，结果 ShadowHook 的蹦床
// 重定位 `stp d9, d8, [sp, #-0x70]!` 出错，进歌/暂停就崩。现在的原则是
// "地址必须是**验证过的**，验证不过就放弃"，绝不拿玩家的游戏去赌。

// 引擎 `libcocos2dcpp.so` 的代码范围（用来判断"这个指针像不像虚函数"）。
// 由 `ui::Text::create` 的已知偏移反推：该函数 VA = 0x18258C0。
struct CodeRange {
    uintptr_t begin = 0;
    uintptr_t end = 0;
};
CodeRange g_code_range;

CodeRange DeriveCodeRange(const void *known_fn) {
    // 已知 `known_fn` 的 VA = 0x18258C0（profile 里的 kTextCreateHint 同段）。
    constexpr uintptr_t kKnownVa = 0x18258C0;
    CodeRange r;
    const auto base = reinterpret_cast<uintptr_t>(known_fn) - kKnownVa;
    r.begin = base + 0x777000;      // .text 起（见交接文档 §2 段表）
    r.end = base + 0x1A328E4;       // .text 止
    // ★ 同一份判定共享给 `utils/UiNodeApi`（`SettingsPage` 那一路要用）。
    //   不共享的话两边各推一遍，早晚在"vtable 落在哪一段"上再吵一次。
    uiapi::SetCodeRange(r.begin, r.end);
    return r;
}

bool IsCodePointer(uintptr_t p) {
    return g_code_range.begin && p >= g_code_range.begin && p < g_code_range.end;
}

// `p` 是否指向引擎的 **`.data.rel.ro`**（vtable 真正所在的段）。
//
// ★ 本轮最关键的一处修正：vtable **不在 `.text`**，而在 `.data.rel.ro`！
// 我原来的 `LooksLikeObject()` 要求"对象首指针落在 `.text`"，于是对**所有**正常
// 对象都判 false ⇒ `VirtualSlot()` 永远返回 0。真机上因此出现自相矛盾的一幕：
// 手工 dump 明明打出 `+1E8=0x77293be2ac*`（合法代码指针），同一帧 `VirtualSlot`
// 却说"取不到 addChild"。
// 段范围（交接文档 §2）：`.text` 0x777000..0x1A328E4、`.data.rel.ro` 0x1A46440..0x1B57E40。
bool IsDataRelRoPointer(uintptr_t p) {
    if (!g_code_range.begin) return false;
    const uintptr_t base = g_code_range.begin - 0x777000;   // 由 `.text` 起点反推加载基址
    return p >= base + 0x1A46440 && p < base + 0x1B57E40;
}

// "这个地址像不像一个含 vtable 的活对象"：可读 + 首指针指向 `.data.rel.ro` 或 `.text`。
bool LooksLikeObject(uintptr_t addr) {
    if (!mem::ProcMaps::IsReadable(addr, sizeof(void *))) return false;
    const uintptr_t vptr = mem::Read<uintptr_t>(addr);
    return IsDataRelRoPointer(vptr) || IsCodePointer(vptr);
}

// 取虚函数地址（槽按**字节偏移**给，与 §7.2b 的表一致）。
uintptr_t VirtualSlot(uintptr_t obj, size_t byte_offset) {
    if (!LooksLikeObject(obj)) return 0;
    const uintptr_t vptr = mem::Read<uintptr_t>(obj);
    if (!mem::ProcMaps::IsReadable(vptr + byte_offset, sizeof(void *))) return 0;
    const uintptr_t fn = mem::Read<uintptr_t>(vptr + byte_offset);
    return IsCodePointer(fn) ? fn : 0;
}

// 这个对象是 `ui::Widget` 家族吗（用 RTTI 虚槽 +0x18 的 typeinfo 名字判）。
// 只读、只在能确认的情况下返回 true —— 用于判断"能不能给它挂触摸"。
bool LooksLikeWidget(uintptr_t obj) {
    // `Widget::hitTest` 在虚槽 +0x5A8；纯 Node 没有这个槽（Node vtable 只到 +0x2xx）。
    // 用"该槽是不是合法代码指针"当判据，比读 typeinfo 更省事且更抗版本差异。
    return VirtualSlot(obj, 0x5A8) != 0;
}

// ── 关于字符串 ABI：**直接用真正的 `std::string`**（2026-10-05 的血泪结论）──────
//
// 我先后写错过两次手工构造，每次都崩在真机上，教训如下（子 agent 逐指令定性）：
//
// ① libc++ 的 24 字节 `std::string`：**byte0 的 bit0 = 1 表示"长串"**。
//    引擎在 `FileUtilsAndroid`（`0xF7326C`）里取数据指针是**有条件**的：
//        0xF73288  ldr  x9, [x1, #0x10]
//        0xF7328C  tst  w8, #0x1          ; __is_long()
//        0xF73290  csinc x23, x9, x1, ne  ; bit0=1 ⇒ *(x1+0x10)；bit0=0 ⇒ x1+1
//        0xF73294  ldrb w9, [x23]         ; ← 读首字符判 '/'
//    我第一次写 `first = (len<<1)|1`（bit0 置 1）⇒ 引擎按**长串**读 `[+0x10]`，
//    而那里面是我填的 `capacity = 22` ⇒ **`fault addr = 0x16`（=22）**。这不是巧合。
// ② 我第二次"修"成 `[+16] = &s + 1` 也是错的：短串**根本不读** `[+16]`（`csinc` 有条件），
//    而且 `MakeShortString` 是**按值返回**，`&s + 1` 指向**已被销毁的被调方栈帧**
//    （use-after-scope），只是"还没被覆盖"才看起来能跑。
//
// ③ **正解：不要手工构造。** 模块 `src/` 用的就是**同一份 vendored libc++**
//    （`third_party/libcxx`，同为 `std::__ndk1` 24 字节布局，模块自身反汇编里的
//    `ldr x9,[x26,#0x10] / ldrb w8,[x26] / tst w8,#1 / csinc x0,x9,x26,ne`
//    就是同款 `c_str()` 惯用法）⇒ **直接传 `std::string` 是安全的**。
//    "模块与引擎 libc++ 不兼容"这个我最初的猜测**是错的**。

// ── 在节点树里找"顶层栏"（TopBar），进而拿到设定按钮的位置 ────────────────────
//
// 需求方要求：练习按钮放在**设定按钮左边**。做法不猜坐标，而是：
//   ① 在场景子树里按 vtable 指纹认出 `TopBar`（`0x1AF87F8`）；
//   ② `TopBar + 0x2B8` = `TopBar.csb` 的根节点（该偏移来自 `TopBar::init` 的反汇编：
//      `+0x98 bl CSLoader::createNode` → `+0xA4 str x0,[x20,#0x2b8]`）；
//   ③ `getChildByName("settingsButton")` 取设定按钮，读它的 `position`；
//   ④ 我们的按钮放它左边（x 减去一个间距），并接到**同一个父节点**下（继承同一套布局/层级）。

// `cocos2d::Node` 的 `position`（`Vec2`）在 `+0x2C`：子类 `Widget` 里 `setPosition` 写它，
// 我们只**读**、不写，读错顶多是位置偏，不会崩。



// ★ 一次拿全的树转储：深度/名字/子节点数/vtable 全打出来。
//
// 只读、只在插入前跑一次。用途：把"可见 UI 到底挂在哪、设定按钮的父层是谁"钉死，
// 而不是靠推算（之前推算错过三次）。
void DumpNodeTree(uintptr_t node, int depth, int *visited) {
    if (!node || depth > 10 || !visited) return;
    if (++(*visited) > 500) return;
    if (!LooksLikeObject(node)) return;

    // 读名字：`Node::_name` 是 `std::string`，在 `+0x178`（libc++ 布局，bit0 判别长串）。
    static char name_buf[64];
    name_buf[0] = '\0';
    if (mem::ProcMaps::IsReadable(node + 0x178, 24)) {
        const uint64_t first = mem::Read<uint64_t>(node + 0x178);
        const uint64_t size = mem::Read<uint64_t>(node + 0x180);
        const uint64_t cap_or_ptr = mem::Read<uint64_t>(node + 0x188);
        const bool is_long = (first & 1ULL) != 0;
        const uintptr_t text_va = is_long ? cap_or_ptr : (node + 0x178 + 1);
        const size_t text_len = is_long ? static_cast<size_t>(size)
                                        : static_cast<size_t>(first >> 1);
        if (text_len > 0 && text_len < 48 && mem::ProcMaps::IsReadable(text_va, text_len)) {
            for (size_t i = 0; i < text_len; ++i) {
                name_buf[i] = static_cast<char>(mem::Read<uint8_t>(text_va + i));
            }
            name_buf[text_len] = '\0';
        }
    }

    const uintptr_t vptr = mem::Read<uintptr_t>(node);
    const uintptr_t base = g_code_range.begin ? g_code_range.begin - 0x777000 : 0;
    ARC_LOGI("B3-UI 树：%*s%p vptr=+0x%zx name=\"%s\"", depth * 2, "",
             reinterpret_cast<void *>(node), static_cast<size_t>(base ? vptr - base : 0),
             name_buf);

    // children：`+0x140` 是**指向容器的指针**，begin/end 在容器里（见 `getChildByName` 反汇编）。
    constexpr size_t kContainer = 0x140;
    if (!mem::ProcMaps::IsReadable(node + kContainer, 8)) return;
    const uintptr_t cont = mem::Read<uintptr_t>(node + kContainer);
    if (!cont || !mem::ProcMaps::IsReadable(cont, 16)) return;
    const uintptr_t first = mem::Read<uintptr_t>(cont);
    const uintptr_t last = mem::Read<uintptr_t>(cont + 8);
    if (!first || last < first || (last - first) > 200 * 8) return;
    for (uintptr_t p = first; p < last; p += 8) {
        if (!mem::ProcMaps::IsReadable(p, 8)) break;
        const uintptr_t child = mem::Read<uintptr_t>(p);
        if (!child) continue;
        DumpNodeTree(child, depth + 1, visited);
    }
}

// 把待显示文本做成节点并挂上去（**分步日志**：哪一步炸一目了然）。
//
// `z_order`：**必须给正值**（0x7FFFFFFF 最佳）。真机教训：用单参数 `addChild`（z=0）时，
// 顶层栏里 z>0 的节点会在我们**之后**绘制，把我们**盖住** —— 表现就是"日志全对、屏幕上没有"。
void AttachTextTo(uintptr_t parent, int z_order = 0x7FFFFFFF) {
    if (!parent || g_text_node) return;
    if (!VirtualSlot(parent, 0x1E8)) {
        ARC_LOGW("B3-UI：父节点没有 addChild（虚槽 +0x1E8），放弃");
        return;
    }

    void *node = nullptr;
    void *label = nullptr;   // 文字节点（若用 Button 底板，文字是它的子节点）

    // ── 路线 A（首选）：照"设定按钮"的做法做 —— `ui::Button` + 同款贴图 + 文字子节点 ──
    //
    // 需求方明确要求："样式去找设定按钮的实现方式"。子 agent 给的配方：
    //   `ui::Button::create()`(`0x1007338`，**无参版默认完全不可见**：4 个渲染器全 NULL、
    //   contentSize=(0,0)) → `loadTextureNormal(path, texType)`(`0x189ED4C`，
    //   **会自动把 contentSize 设成贴图尺寸**，路径相对引擎资源根、**不带 `assets/`**)。
    //   文字：`Button::addChild` 没被重写（`+0x1E8` 就是 `Node::addChild`）⇒ 自己造 Text 挂上去。
    //   ⚠️ `Button` 没有 `setTitleText`；也**绝不能**对已有节点调 `setString`（`.csb` 的 Label 可能为 NULL）。
    if (g_button_create && g_load_texture_normal && g_text_create) {
        const std::string tex_normal = B3Dialog::Instance().ButtonTexNormal();
        const std::string tex_pressed = B3Dialog::Instance().ButtonTexPressed();
        ARC_LOGI("B3-UI：Button::create() + loadTextureNormal(\"%s\")", tex_normal.c_str());
        node = g_button_create();
        ARC_LOGI("B3-UI：Button::create 返回 %p", node);
        if (node) {
            g_load_texture_normal(node, tex_normal, 0);
            if (!tex_pressed.empty()) g_load_texture_normal(node, tex_pressed, 1);
            ARC_LOGI("B3-UI：底图已设（normal=%s pressed=%s）", tex_normal.c_str(),
                     tex_pressed.c_str());
            // 文字：新造一个 Text 当按钮的子节点（居中）
            const std::string text = B3Dialog::Instance().ButtonLabel();
            const std::string font = B3Dialog::Instance().ButtonFont();
            const auto size = static_cast<float>(B3Dialog::Instance().ButtonFontSize());
            label = g_text_create(text, font, size);
            ARC_LOGI("B3-UI：文字节点 = %p（\"%s\" / %s / %.0f）", label, text.c_str(),
                     font.c_str(), size);
            if (label) {
                if (auto add_child = NodeVirtual<void (*)(void *, void *)>(node, 0x1E8)) {
                    add_child(node, label);
                }
            }
        }
    }

    // ── 路线 B（兜底）：只用 `ui::Text::create`（无背景框，纯文字）────────────────
    if (!node && g_text_create) {
        const std::string text = B3Dialog::Instance().ButtonLabel();
        const std::string font = B3Dialog::Instance().ButtonFont();
        const auto size = static_cast<float>(B3Dialog::Instance().ButtonFontSize());
        ARC_LOGI("B3-UI：退化为纯文字 ui::Text::create(\"%s\", \"%s\", %.0f)", text.c_str(),
                 font.c_str(), size);
        node = g_text_create(text, font, size);
        ARC_LOGI("B3-UI：ui::Text::create 返回 %p", node);
    }

    if (!node) {
        ARC_LOGE("B3-UI：两条创建路线都没拿到节点");
        return;
    }

    struct Vec2 {
        float x;
        float y;
    };

    // 注：这里**不再**去 `.csb` 里找现成文字节点来改字。
    //
    // 2026-10-05 真机崩溃的根因（已逐指令定位）：从 `.csb` 加载出来的 Text 节点，
    // **内层 Label（`+0x4b8`）是 NULL**，而 `ui::Text::setString`（`0x16F6E90`）第一步就
    // `ldr x0,[x19,#0x4b8]; ldr x8,[x0]` ⇒ 空指针崩。所以 `.csb` 的 Text 不能碰。
    // 现在节点本身就是 `ui::Text::create` 造出来的，**它的文字在创建时就设好了**，
    // 不需要再调 setString。

    // ── 摆放：**照抄设定按钮的 anchor 与 y** ⇒ 顶边必然对齐（不依赖我对容器变换的推算）──
    //
    // 真机读数（2026-10-05 21:15）：
    //   · 顶层栏容器 `position=(0,854) anchor=(0,1) size=(1280×300)` ⇒ 场景里占 y=554…854
    //   · 设定按钮 `position=(762.9, 301.0) anchor=(0.50, 1.00) size=(98×51)`
    // ⇒ **只要 anchor 与 y 和它一样，两者顶边就必然在同一水平线**，x 单独调。
    //
    // ⚠️ 我先前的错误：`anchor=(0.5,0.5)` + `y` 按"场景高 854"推算（填 890 ⇒ 落到栏外被裁），
    //   后来填 275 又让文字落到了屏幕下方与"其他"重叠。改用"与设定按钮同 anchor 同 y"最稳。
    const double cfg_x = B3Dialog::Instance().ButtonX();
    const double cfg_y = B3Dialog::Instance().ButtonY();
    const Vec2 pos{static_cast<float>(cfg_x), static_cast<float>(cfg_y)};
    // 与设定按钮一致：anchor=(0.5, 1.0)（横向居中、纵向贴顶）
    const Vec2 anchor{0.5f, 1.0f};
    if (auto set_anchor = NodeVirtual<void (*)(void *, const Vec2 *)>(node, 0x128)) {
        set_anchor(node, &anchor);
    }
    if (auto set_position = NodeVirtual<void (*)(void *, const Vec2 *)>(node, 0x98)) {
        set_position(node, &pos);
    }
    // 读回：用**虚函数** `getPosition()`（`+0xA0`）而不是猜偏移；顺便按正确偏移复核一次。
    {
        using GetPosFn = const void *(*)(void *);
        if (auto get_pos = NodeVirtual<GetPosFn>(node, 0xA0)) {
            const void *p = get_pos(node);
            if (p && mem::ProcMaps::IsReadable(reinterpret_cast<uintptr_t>(p), 8)) {
                const auto fx = mem::Read<float>(reinterpret_cast<uintptr_t>(p));
                const auto fy = mem::Read<float>(reinterpret_cast<uintptr_t>(p) + 4);
                ARC_LOGI("B3-UI：getPosition=(%.1f, %.1f)（配置 %.1f, %.1f）%s", fx, fy, cfg_x,
                         cfg_y,
                         (std::abs(fx - cfg_x) < 0.5 && std::abs(fy - cfg_y) < 0.5) ? " ✅一致"
                                                                                   : " ❌不一致");
            }
        }
        const auto n = reinterpret_cast<uintptr_t>(node);
        if (mem::ProcMaps::IsReadable(n + 0x38, 8)) {
            ARC_LOGI("B3-UI：按 +0x38 复核 _position=(%.1f, %.1f)", mem::Read<float>(n + 0x38),
                     mem::Read<float>(n + 0x3C));
        }
    }

    //
    // 需求方要"直接和设定一样加进顶部菜单栏"。我们确实已经挂在同一个父节点下，
    // 所以**位置差异只能来自 position/anchor/contentSize**这三项 —— 并排打出来一目了然。
    if (B3Dialog::Instance().DumpTree()) {
        const uintptr_t sb = g_settings_button;
        const auto n = reinterpret_cast<uintptr_t>(node);
        if (sb) {
            using GetPosFn = const void *(*)(void *);
            float ox = -9999, oy = -9999, sx = -9999, sy = -9999;
            if (auto gp = NodeVirtual<GetPosFn>(node, 0xA0)) {
                const void *pv = gp(node);
                if (pv) {
                    ox = mem::Read<float>(reinterpret_cast<uintptr_t>(pv));
                    oy = mem::Read<float>(reinterpret_cast<uintptr_t>(pv) + 4);
                }
            }
            if (auto gp2 = NodeVirtual<GetPosFn>(reinterpret_cast<void *>(sb), 0xA0)) {
                const void *pv = gp2(reinterpret_cast<void *>(sb));
                if (pv) {
                    sx = mem::Read<float>(reinterpret_cast<uintptr_t>(pv));
                    sy = mem::Read<float>(reinterpret_cast<uintptr_t>(pv) + 4);
                }
            }
            ARC_LOGI("B3-UI 对比：我们 pos=(%.1f, %.1f) anchor=(%.2f, %.2f) size=(%.1f x %.1f)",
                     ox, oy, mem::Read<float>(n + 0x54), mem::Read<float>(n + 0x58),
                     mem::Read<float>(n + 0x5C), mem::Read<float>(n + 0x60));
            ARC_LOGI("B3-UI 对比：设定 pos=(%.1f, %.1f) anchor=(%.2f, %.2f) size=(%.1f x %.1f)",
                     sx, sy, mem::Read<float>(sb + 0x54), mem::Read<float>(sb + 0x58),
                     mem::Read<float>(sb + 0x5C), mem::Read<float>(sb + 0x60));
            ARC_LOGI("B3-UI 对比：Δpos=(%.1f, %.1f)（目标：与设定同一水平线）", ox - sx, oy - sy);
        } else {
            ARC_LOGW("B3-UI 对比：没记住设定按钮指针，无法对比");
        }
    }

    // 注：树转储已移到 `AttachToCurrentScene` 里做（**只做一次**）。
    // 早先放在这里会跟着 `AttachTextTo` 跑，日志重复且影响判断。

    void *parent_node = reinterpret_cast<void *>(parent);
    // ★ 用**带 z-order 的 `addChild`**（虚槽 `+0x1F0`）而不是单参数版（`+0x1E8`，z=0）。
    // 真机教训：z=0 会被顶层栏里 z>0 的节点盖住 ⇒ 看起来"插上了但看不见"。
    bool added = false;
    if (auto add_child_z = NodeVirtual<void (*)(void *, void *, int)>(parent_node, 0x1F0)) {
        ARC_LOGI("B3-UI：准备 addChild(parent=%p child=%p z=%d)", parent_node, node, z_order);
        add_child_z(parent_node, node, z_order);
        added = true;
    } else if (auto add_child = NodeVirtual<void (*)(void *, void *)>(parent_node, 0x1E8)) {
        ARC_LOGW("B3-UI：取不到带 z 的 addChild，退回单参数版（z=0，可能被盖住）");
        add_child(parent_node, node);
        added = true;
    }
    if (added) {
        g_text_node = node;
        ARC_LOGI("B3-UI：**已在游戏里插入我们自己的节点**（%p，父节点 %p，z=%d）", node,
                 parent_node, z_order);

        // ★ 可见性 / 尺寸 / 父子关系核对（**这一步决定"看不看得见"**）。
        // 真机现象：节点明明挂上了，屏幕上却没有 ⇒ 必须把这几项读出来，而不是猜。
        // 已确认偏移（子 agent 复核）：`_contentSize`=`+0x5C`、`_children` 容器指针=`+0x140`、
        // 容器内 `[0]=begin/[8]=end`、`_position`=`+0x38`、`_scale`=`+0x2C`。
        {
            const auto n = reinterpret_cast<uintptr_t>(node);
            // `isVisible()` 虚槽 +0x158；读不到就退回字段（`Widget`/`Node` 的可见标志）
            bool visible = true;
            using IsVisFn = bool (*)(void *);
            if (auto is_vis = NodeVirtual<IsVisFn>(node, 0x158)) visible = is_vis(node);
            const float cw = mem::ProcMaps::IsReadable(n + 0x5C, 8) ? mem::Read<float>(n + 0x5C) : -1;
            const float ch = mem::ProcMaps::IsReadable(n + 0x60, 4) ? mem::Read<float>(n + 0x60) : -1;
            const float sx = mem::ProcMaps::IsReadable(n + 0x2C, 4) ? mem::Read<float>(n + 0x2C) : -1;
            const float sy = mem::ProcMaps::IsReadable(n + 0x30, 4) ? mem::Read<float>(n + 0x30) : -1;
            ARC_LOGI("B3-UI 核对：node visible=%d contentSize=(%.1f x %.1f) scale=(%.2f, %.2f)",
                     visible ? 1 : 0, cw, ch, sx, sy);

            // 父节点的可见性 + 子节点数（确认我们确实在它的 children 里）。
            const auto p = reinterpret_cast<uintptr_t>(parent_node);
            bool p_visible = true;
            if (auto p_is_vis = NodeVirtual<IsVisFn>(parent_node, 0x158)) {
                p_visible = p_is_vis(parent_node);
            }
            long long p_children = -1;
            if (mem::ProcMaps::IsReadable(p + 0x140, 8)) {
                const uintptr_t cont = mem::Read<uintptr_t>(p + 0x140);
                if (cont && mem::ProcMaps::IsReadable(cont, 16)) {
                    const uintptr_t b = mem::Read<uintptr_t>(cont);
                    const uintptr_t e = mem::Read<uintptr_t>(cont + 8);
                    p_children = (b && e >= b && (e - b) <= 4000 * 8)
                                     ? static_cast<long long>((e - b) / 8)
                                     : 0;
                    // 在 children 里找我们自己，确认真的加进去了
                    bool found = false;
                    for (uintptr_t q = b; q < e && q < b + 8 * 4000; q += 8) {
                        if (!mem::ProcMaps::IsReadable(q, 8)) break;
                        if (mem::Read<uintptr_t>(q) == n) { found = true; break; }
                    }
                    ARC_LOGI("B3-UI 核对：parent visible=%d children=%lld 其中包含我们=%s",
                             p_visible ? 1 : 0, p_children, found ? "是" : "否");
                }
            }
            // 父节点的 contentSize（若父是裁剪容器，落在外面就会被裁掉）
            if (mem::ProcMaps::IsReadable(p + 0x5C, 8)) {
                ARC_LOGI("B3-UI 核对：parent contentSize=(%.1f x %.1f)",
                         mem::Read<float>(p + 0x5C), mem::Read<float>(p + 0x60));
            }
            // ★★ 父节点**自己的 position / scale / anchor**（决定"我们的坐标到底落在屏幕哪里"）。
            // 之前我一直不知道父容器在屏幕上处于什么位置，所以每次都在猜坐标系 —— 这次读出来。
            {
                using GetPosFn2 = const void *(*)(void *);
                float ppx = -9999, ppy = -9999;
                if (auto gp = NodeVirtual<GetPosFn2>(parent_node, 0xA0)) {
                    const void *pv = gp(parent_node);
                    if (pv && mem::ProcMaps::IsReadable(reinterpret_cast<uintptr_t>(pv), 8)) {
                        ppx = mem::Read<float>(reinterpret_cast<uintptr_t>(pv));
                        ppy = mem::Read<float>(reinterpret_cast<uintptr_t>(pv) + 4);
                    }
                }
                ARC_LOGI("B3-UI 核对：parent position=(%.1f, %.1f) scale=(%.2f, %.2f) "
                         "anchor=(%.2f, %.2f) z=%d",
                         ppx, ppy, mem::Read<float>(p + 0x2C), mem::Read<float>(p + 0x30),
                         mem::Read<float>(p + 0x54), mem::Read<float>(p + 0x58),
                         mem::Read<int>(p + 0x134));
                // 我们自己的 z（确认引擎是否真的接受了我们给的 z）
                ARC_LOGI("B3-UI 核对：node z=%d（我们请求的是 %d）", mem::Read<int>(n + 0x134),
                         z_order);
            }
        }
    } else {
        ARC_LOGE("B3-UI：取不到 addChild 虚槽，插入失败");
        return;
    }
}

// 把待显示文本刷到节点上：`ui::Text::setString` 需要 Label 内层对象（§7.2b 的
// `0x16F6E90` 只接 (node, std::string)），这里暂时用"重建节点"以外的最省做法 ——
// 先只做一次创建（M1 的目标是"能看到我们的节点"，不是"能改字"）。
//
// 说明：自 `AttachTextTo(uintptr_t)` 版本加入后，这个 `void*` 重载已无用，
// 保留会造成 `NodeVirtual` 调用歧义 ⇒ 删除。

} // namespace

// hook 本体：放在匿名命名空间之外（要按名字注册给 HookManager）。
// 语义：先让引擎自己把暂停菜单建好，再往它的 CSB 根节点（`self + 0x2F0`）上挂我们的节点。
bool PauseLayerInitHook(void *self, void *delegate, void *game_model, int style) {
    const bool ok = CALL_ORIG(PauseLayerInitHook, self, delegate, game_model, style);
    auto &dialog = B3Dialog::Instance();
    dialog.NotePauseInit();

    bool expected = false;
    if (g_probe_logged.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        ARC_LOGI("B3-UI 探针：**PauseLayer::init 确实被调用了**（self=%p ok=%d）"
                 "⇒ 暂停菜单走的就是这条路", self, ok ? 1 : 0);
    }

    // ⚠️ 引擎在父类 init 失败时会提前返回（`0xab6c6c`），那时 `+0x2F0` 还没赋值 ⇒ 必须判空。
    // ⚠️ 另外：**这条路已实测会崩**（见 Install 里的说明），只在实验开关打开时才走到这里。
    if (!ok || !self) return ok;
    if (!mem::ProcMaps::IsReadable(reinterpret_cast<uintptr_t>(self) + 0x2F0, sizeof(void *))) {
        ARC_LOGW("B3-UI：self+0x2F0 不可读，跳过插入");
        return ok;
    }
    const uintptr_t root = mem::Read<uintptr_t>(reinterpret_cast<uintptr_t>(self) + 0x2F0);
    if (!root) {
        ARC_LOGW("B3-UI：CSB 根节点为空（init 提前返回？），跳过插入");
        return ok;
    }
    AttachTextTo(root);
    return ok;
}

// ★ 零钩子路线：从引擎单例 `s_SharedDirector` 读"当前运行的场景"。
//
// 依据（见 CustomChartConfig.h 里的常量注释与交接文档 §7.10）：
//   dir   = Read(lib_base + 0x1BC4478)
//   scene = Read(dir + 0x140)        // Director::_runningScene
// 这只是**读引擎自己维护的全局**，不改任何代码、不新增钩子 ⇒ 从根上避开
// ShadowHook 蹦床那一系列崩溃。
uintptr_t CurrentRunningScene() {
    const uintptr_t base = GameManager::Instance().GetOrFindGameLibBase();
    if (!base || !mem::ProcMaps::IsReadable(base + cfg::custom_charts::kSharedDirectorGlobal,
                                           sizeof(uintptr_t))) {
        return 0;
    }
    const uintptr_t dir = mem::Read<uintptr_t>(base + cfg::custom_charts::kSharedDirectorGlobal);
    if (!dir || !mem::ProcMaps::IsReadable(dir + cfg::custom_charts::kDirectorRunningScene,
                                          sizeof(uintptr_t))) {
        return 0;
    }
    return mem::Read<uintptr_t>(dir + cfg::custom_charts::kDirectorRunningScene);
}

// ★ 在子树里按 `TopBar` 的 vptr 找到顶层栏（子 agent 给的 vptr 真值 `0x1AF87F8`）。
//
// 为什么要找它：需求方要"练习按钮放在 Arcaea 字样和头像中间、样式照设定按钮"，
// 最稳的做法是**挂到设定按钮的父节点下**（层级/坐标系/显隐/销毁全自动跟随）。
// `TopBar` 的 vptr 来自 RTTI 反查（`_ZTV` = `0x1AF87E8`、typeinfo `0x1AD8CE0`）。
uintptr_t FindTopBarNode(uintptr_t node, int depth, int *visited) {
    if (!node || depth > 12 || !visited) return 0;
    if (++(*visited) > 4000) return 0;
    if (!LooksLikeObject(node)) return 0;

    const uintptr_t base = g_code_range.begin ? g_code_range.begin - 0x777000 : 0;
    if (base) {
        const uintptr_t vptr = mem::Read<uintptr_t>(node);
        if (vptr == base + cfg::custom_charts::kVtableTopBar) {
            return node;
        }
        // ★ 硬判据（子 agent 给的"一击定位"）：`TopBar` vtable 的 `+0x4D8` 槽 = `Node::init()`
        // = `0xF127D4`。只比 vtable 值容易因基线偏差 8 字节而误判（我就踩过），
        // 多比一个独特槽位就稳了。同时要求 `+0x2B8`（CSB 根）非 0 —— 那正是我们要的东西。
        if (mem::ProcMaps::IsReadable(vptr + 0x4D8, 8) &&
            mem::Read<uintptr_t>(vptr + 0x4D8) == base + 0xF127D4) {
            const uintptr_t csb_root = mem::Read<uintptr_t>(node + cfg::custom_charts::kTopBarCsbRoot);
            if (csb_root && LooksLikeObject(csb_root)) {
                ARC_LOGI("B3-UI：硬判据命中 TopBar=%p（vtable+0x4D8==Node::init，CSB根=%p）",
                         reinterpret_cast<void *>(node), reinterpret_cast<void *>(csb_root));
                return node;
            }
        }
    }

    // children：`+0x140` 是**指向容器的指针**，begin/end 在容器里（见 `getChildByName` 反汇编）。
    constexpr size_t kContainer = 0x140;
    if (!mem::ProcMaps::IsReadable(node + kContainer, 8)) return 0;
    const uintptr_t cont = mem::Read<uintptr_t>(node + kContainer);
    if (!cont || !mem::ProcMaps::IsReadable(cont, 16)) return 0;
    const uintptr_t first = mem::Read<uintptr_t>(cont);
    const uintptr_t last = mem::Read<uintptr_t>(cont + 8);
    if (!first || last < first || (last - first) > 4000 * 8) return 0;
    for (uintptr_t p = first; p < last; p += 8) {
        if (!mem::ProcMaps::IsReadable(p, 8)) break;
        const uintptr_t child = mem::Read<uintptr_t>(p);
        if (!child) continue;
        if (const uintptr_t hit = FindTopBarNode(child, depth + 1, visited)) return hit;
    }
    return 0;
}

// 把我们的节点挂到"当前正在显示的界面"上（**全程安全检查**，认不出就什么都不做）。
void B3Dialog::AttachToCurrentScene() {
    if (attached_) return;
    if (!g_text_create) {
        ARC_LOGW("B3-UI：`ui::Text::create` 没解析到，放弃");
        return;
    }
    if (!g_code_range.begin) {
        g_code_range = DeriveCodeRange(reinterpret_cast<const void *>(g_text_create));
    }

    const uintptr_t scene = CurrentRunningScene();
    if (!scene) {
        ARC_LOGW("B3-UI：没读到当前场景（Director 全局还没建立？）");
        return;
    }
    // ── 诊断：逐级打印并做 vtable 指纹校验 ─────────────────────────────────
    // 真机第一次实测的教训：`dir` 读到了、`scene` 也非 0，但 `scene` 的首指针是 **0**
    // ⇒ 说明是**前一步取错了对象**，而不是 `_runningScene` 偏移的问题
    // （`Director::init` 里确有 `stp xzr, xzr, [x19, #0x140]`）。
    // 所以这里不能只用"非空"判断，必须逐级校验。
    const uintptr_t base = GameManager::Instance().GetOrFindGameLibBase();
    const uintptr_t dir =
        mem::Read<uintptr_t>(base + cfg::custom_charts::kSharedDirectorGlobal);
    const uintptr_t dir_vptr =
        (dir && mem::ProcMaps::IsReadable(dir, 8)) ? mem::Read<uintptr_t>(dir) : 0;
    // `Director::init` 调用者写进 Director 的 vtable（`DisplayLinkDirector`）。
    constexpr uintptr_t kDirectorVtableExpected = cfg::custom_charts::kDirectorVtable;
    const uintptr_t scene_vptr =
        mem::ProcMaps::IsReadable(scene, 8) ? mem::Read<uintptr_t>(scene) : 0;
    ARC_LOGI("B3-UI 诊断：base=%p dir=%p dir.vptr=%p(期望 %p%s) scene=%p scene.vptr=%p",
             reinterpret_cast<void *>(base), reinterpret_cast<void *>(dir),
             reinterpret_cast<void *>(dir_vptr),
             reinterpret_cast<void *>(base + kDirectorVtableExpected),
             dir_vptr == base + kDirectorVtableExpected ? " ✅" : " ❌",
             reinterpret_cast<void *>(scene), reinterpret_cast<void *>(scene_vptr));
    // 注：**不再**拿 scene 的 vptr 去比写死的 `Scene` vtable —— `_runningScene` 是 `Scene` 的
    // **派生类**（MainMenuScene / SongSelectScene / GameScene…），vptr 本来就不同，
    // 比了只会打印误导性的 ❌（子 agent 复核指出）。场景是否可用，改为按
    // "能不能取到 `addChild`" 判断（下面那段就是）。
    if (dir && mem::ProcMaps::IsReadable(dir + 0x140, 16)) {
        ARC_LOGI("B3-UI 诊断：dir+0x140=%p dir+0x148=%p（应为 _runningScene/_nextScene）",
                 reinterpret_cast<void *>(mem::Read<uintptr_t>(dir + 0x140)),
                 reinterpret_cast<void *>(mem::Read<uintptr_t>(dir + 0x148)));
    }

    // ── 诊断（**只在这里做一次**）：把当前场景整棵树打出来 ────────────────────
    // 需求方要"练习按钮放在 Arcaea 字样和头像中间、样式照设定按钮"，所以必须看清
    // 真实节点树（`TopBar` / `settingsButton` 的父层）。放在 `AttachToCurrentScene`
    // 里而不是 `AttachTextTo` 里，是为了**只跑一次**、日志不重复。
    if (DumpTree()) {
        int visited = 0;
        DumpNodeTree(scene, 0, &visited);
        ARC_LOGI("B3-UI 树：遍历结束，共 %d 个节点", visited);
    }

    // ── 判据放宽（2026-10-05 真机教训）──────────────────────────────────
    //
    // 之前要求"首指针必须等于 `Scene` 的 vtable（`0x1A9A4F0`）"，结果真机上
    // `_runningScene` 的 vptr 是**另一个合法 vtable** ⇒ 我把自己劝退了。
    // 事实：`dir.vptr` 与期望值**完全匹配**（`DisplayLinkDirector`）、`dir+0x140`
    // 确实有对象、`_nextScene`(`+0x148`) 为 0 —— 这条链是**对的**。
    //
    // 所以判据改成"**能不能真的 `addChild`**"（这才是我们唯一需要的）：
    //   ① 指针可读；② 首指针指向引擎的 `.data.rel.ro` 或 `.text`（像个真 vtable）；
    //   ③ `+0x1E8` 槽是合法代码指针。三条都过才动，否则只打日志。
    const bool vptr_plausible = IsDataRelRoPointer(scene_vptr) || IsCodePointer(scene_vptr);
    if (!vptr_plausible) {
        ARC_LOGW("B3-UI：场景 %p 的首指针 %p 不像 vtable，放弃插入",
                 reinterpret_cast<void *>(scene), reinterpret_cast<void *>(scene_vptr));
        return;
    }
    const uintptr_t add_child = VirtualSlot(scene, 0x1E8);
    if (!add_child) {
        // ── 细化诊断：把 vtable 附近槽位全打出来，直接看真相 ──────────────
        // 真机实测：`scene` 有合法 vtable，但 `+0x1E8` 不是代码指针
        // ⇒ 要么这个对象不是 Node 派生，要么此刻场景还没建好、`+0x140` 指向别的东西。
        // 所以不猜，直接把槽位摊开看。
        if (mem::ProcMaps::IsReadable(scene_vptr, 0x240)) {
            char line[512];
            int n = 0;
            n += snprintf(line + n, sizeof(line) - n, "B3-UI vtable 槽位：");
            for (size_t off = 0x1C0; off <= 0x230 && n < 460; off += 8) {
                const uintptr_t slot = mem::Read<uintptr_t>(scene_vptr + off);
                const bool code = IsCodePointer(slot);
                n += snprintf(line + n, sizeof(line) - n, " +%zX=%p%s", off,
                              reinterpret_cast<void *>(slot), code ? "*" : "");
            }
            ARC_LOGI("%s", line);
        }
        ARC_LOGW("B3-UI：场景 %p 取不到 addChild（虚槽 +0x1E8），放弃",
                 reinterpret_cast<void *>(scene));
        return;
    }

    ARC_LOGI("B3-UI：场景可用（vptr=%p，addChild=%p）", reinterpret_cast<void *>(scene_vptr),
             reinterpret_cast<void *>(add_child));

    // ★★★ 过场处理（子 agent 的关键发现）：`_runningScene` 在**切屏期间**是
    // `TransitionShutter` —— 它故意不渲染 `_inScene`/`_outScene`，而且过场一结束
    // 它自己就被析构（挂上去的节点会跟着消失）。所以：
    //   · 如果在过场中：若 `_inScene` 已经就绪就挂到它上面；否则**这次放弃、下次再试**。
    uintptr_t target_scene = scene;
    if (scene_vptr == base + cfg::custom_charts::kVtableTransitionShutter) {
        const uintptr_t in_scene = mem::Read<uintptr_t>(scene + cfg::custom_charts::kTransitionInScene);
        const uintptr_t out_scene =
            mem::Read<uintptr_t>(scene + cfg::custom_charts::kTransitionOutScene);
        ARC_LOGI("B3-UI：当前是**过场快门**（TransitionShutter）—— inScene=%p outScene=%p",
                 reinterpret_cast<void *>(in_scene), reinterpret_cast<void *>(out_scene));
        if (!in_scene) {
            ARC_LOGI("B3-UI：过场中的 inScene 还没就绪 ⇒ 本次不插，等下一次触发");
            return;   // 注意：**不置 attached_**，下次触发会再试
        }
        target_scene = in_scene;
    }

    AttachTextTo(target_scene);
    attached_ = g_text_node != nullptr;

    // ── 找顶层栏 → 设定按钮 → 把我们的按钮挂到**同一个父节点**下 ──────────────
    //
    // 子 agent C 给的配方（每步都有指令级证据）：
    //   topBar = 子树里 vptr == base+0x1AF87F8 的节点
    //   topBarRoot = *(topBar + 0x2B8)            // CSB 根（TopBar::init 写的）
    //   settingsButton = topBarRoot->getChildByName("settingsButton")   // 虚槽 +0x210
    //   挂到 settingsButton 的**父节点**（虚槽 +0x240 = getParent）下，位置照抄它的后面。
    {
        int visited = 0;
        const uintptr_t top_bar = FindTopBarNode(target_scene, 0, &visited);
        ARC_LOGI("B3-UI：找 TopBar（访问 %d 个节点）⇒ %p", visited,
                 reinterpret_cast<void *>(top_bar));
        if (top_bar) {
            const uintptr_t top_root = mem::Read<uintptr_t>(top_bar + cfg::custom_charts::kTopBarCsbRoot);
            ARC_LOGI("B3-UI：TopBar CSB 根节点（+0x2B8）= %p", reinterpret_cast<void *>(top_root));
            if (top_root && LooksLikeObject(top_root)) {
                using GetChildFn = uintptr_t (*)(uintptr_t, const std::string &);
                using GetParentFn = uintptr_t (*)(uintptr_t);
                const std::string want = cfg::custom_charts::kSettingsButtonName;
                if (auto get_child =
                        NodeVirtual<GetChildFn>(reinterpret_cast<void *>(top_root), 0x210)) {
                    const uintptr_t settings_btn = get_child(top_root, want);
                    ARC_LOGI("B3-UI：getChildByName(\"%s\") = %p", want.c_str(),
                             reinterpret_cast<void *>(settings_btn));
                    if (settings_btn) {
                        g_settings_button = settings_btn;
                        // ★★ 关键：**读设定按钮自己的位置**（引擎摆的）——用**虚函数 getPosition**。
                        // 这一条能把坐标系钉死：知道设定按钮在哪，就知道"头像左边"该填什么数。
                        // 另外读它的 contentSize / anchor / 父容器尺寸，用来推算间距。
                        {
                            const auto s = settings_btn;
                            using GetPosFn = const void *(*)(void *);
                            float px = -9999, py = -9999;
                            if (auto gp = NodeVirtual<GetPosFn>(
                                    reinterpret_cast<void *>(s), 0xA0)) {
                                const void *pv = gp(reinterpret_cast<void *>(s));
                                if (pv && mem::ProcMaps::IsReadable(
                                              reinterpret_cast<uintptr_t>(pv), 8)) {
                                    px = mem::Read<float>(reinterpret_cast<uintptr_t>(pv));
                                    py = mem::Read<float>(reinterpret_cast<uintptr_t>(pv) + 4);
                                }
                            }
                            const float scw =
                                mem::Read<float>(s + 0x5C);
                            const float sch = mem::Read<float>(s + 0x60);
                            ARC_LOGI("B3-UI 坐标标定：设定按钮 position=(%.1f, %.1f) "
                                     "contentSize=(%.1f x %.1f) anchor=(%.2f, %.2f)",
                                     px, py, scw, sch, mem::Read<float>(s + 0x54),
                                     mem::Read<float>(s + 0x58));
                        }
                        if (auto get_parent =
                                NodeVirtual<GetParentFn>(reinterpret_cast<void *>(settings_btn), 0x240)) {
                            const uintptr_t p = get_parent(settings_btn);
                            ARC_LOGI("B3-UI：设定按钮的父节点 = %p", reinterpret_cast<void *>(p));
                            if (p && LooksLikeObject(p) && VirtualSlot(p, 0x1E8)) {
                                // 允许"二次附着"：先把节点从旧的父节点摘掉，再挂到设定按钮那一层。
                                // （`AttachTextTo` 里有 `g_text_node` 幂等保护，这里显式清掉表示
                                //  "我要搬到更好的位置"。）
                                if (g_text_node) {
                                    if (auto remove_self = NodeVirtual<void (*)(void *, bool)>(
                                            g_text_node, 0x248)) {
                                        remove_self(g_text_node, false);   // +0x248 = removeFromParent
                                    }
                                    g_text_node = nullptr;
                                }
                                ARC_LOGI("B3-UI：把按钮挂到设定按钮的父节点 %p 下",
                                         reinterpret_cast<void *>(p));
                                AttachTextTo(p);
                                attached_ = g_text_node != nullptr;
                            }
                        }
                    }
                }
            }
        }
        if (!attached_) {
            ARC_LOGI("B3-UI：没找到顶层栏/设定按钮 ⇒ 本次已挂在场景根上（位置可能不准）");
        }
    }
}


// 把我们的节点挂到游戏场景上（**全程安全检查**：不像活对象就放弃，绝不乱写内存）。
void B3Dialog::AttachToScene(uintptr_t scene) {    if (attached_) return;
    if (!g_text_create) {
        ARC_LOGW("B3-UI：`ui::Text::create` 没解析到，放弃");
        return;
    }
    if (!g_code_range.begin) {
        g_code_range = DeriveCodeRange(reinterpret_cast<const void *>(g_text_create));
    }
    if (!g_code_range.begin) {
        ARC_LOGW("B3-UI：推不出引擎代码段范围，放弃");
        return;
    }

    // ① 这个指针得像一个含 vtable 的活对象（首指针落在引擎代码段）；
    if (!LooksLikeObject(scene)) {
        ARC_LOGW("B3-UI：场景指针 %p 不像活对象（首指针不在引擎代码段），放弃插入",
                 reinterpret_cast<void *>(scene));
        return;
    }
    // ② 还得拿得到 `addChild`（虚槽 +0x1E8），否则挂不上。
    const uintptr_t add_child = VirtualSlot(scene, 0x1E8);
    if (!add_child) {
        ARC_LOGW("B3-UI：场景对象 %p 没有 addChild（虚槽 +0x1E8），放弃插入",
                 reinterpret_cast<void *>(scene));
        return;
    }

    ARC_LOGI("B3-UI：场景对象 %p 可用（widget=%s，addChild=%p）—— 开始插入我们的节点",
             reinterpret_cast<void *>(scene), LooksLikeWidget(scene) ? "是" : "否",
             reinterpret_cast<void *>(add_child));
    AttachTextTo(scene);
    attached_ = g_text_node != nullptr;
}

// ★ 主入口：跑在模块**已有**的每帧钩子里（Autoplay 的 `gameplay_processLogicNotes`）。
//
// 默认行为是**只读**：扫描 `Gameplay` 对象里"像节点"的字段偏移，逐个验证后打日志。
// 验证标准（三条都要过）：
//   ① 该偏移可读；
//   ② 取出的指针指向一个"首指针落在引擎代码段"的对象（= 像个含 vtable 的活对象）；
//   ③ 从这个对象能取到 `Node` 的虚函数（`addChild` 虚槽 +0x1E8）。
// 只打日志、**一个字节都不写**。确认过偏移之后，才允许把 `insert_node` 打开真正插入。
void B3Dialog::OnUiTick() {
    // 注：设定页签那一路（`SettingsPage`）**不再挂在这里**。
    // 真机实证：本函数的触发点是"曲库资产读取"，设定对话框打开期间**不会跑**
    // ⇒ 靠它去挂设定页永远等不到那一帧。现在 `SettingsPage` 由自己的
    // `SettingsLayerV2::create` 钩子在**同栈**完成挂载。

    if (attached_) return;
    if (!insert_node_) return;
    if (!g_text_create) return;   // Text 工厂没解析到就没必要继续
    if (ui_tick_attempts_++ > 100000) return;   // 上限保护（次数很便宜，放宽以便慢慢等 GL 线程触发）

    // ★★ **线程铁律**：cocos 的 UI 只能在 GL 线程碰。
    // 真机教训（2026-10-05）：我一开始把触发器挂在 `songlist_parser` 上，
    // 而它跑在后台 `Thread-14` ⇒ 直接 SIGSEGV（`fault addr` 是 ASCII 垃圾指针）。
    // 所以这里**先用线程名自证**，不是 GL 线程就立刻返回、什么都不做。
    char name[32] = {0};
    if (prctl(PR_GET_NAME, name) == 0) {
        thread_local std::string cached;
        if (cached.empty()) cached = name;
        // cocos 的渲染线程在本引擎里叫 "GLThread <n>"（见 tombstone 记录）。
        if (cached.find("GLThread") == std::string::npos) {
            if (ui_tick_attempts_ <= 2) {
                ARC_LOGW("B3-UI：忽略非 GL 线程的触发（当前线程 = %s）—— UI 只能在 GL 线程碰",
                         cached.c_str());
            }
            return;
        }
    }

    if (ui_tick_attempts_ <= 3) {
        ARC_LOGI("B3-UI：第 %zu 次尝试插入（线程 = %s）",
                 static_cast<size_t>(ui_tick_attempts_), name);
    }
    AttachToCurrentScene();
}

void B3Dialog::OnButtonClicked() {
    ++button_clicks_;
    ARC_LOGI("B3-UI：按钮点击计数 = %llu（下一步：在这里弹出练习面板）",
             static_cast<unsigned long long>(button_clicks_));
}

B3Dialog &B3Dialog::Instance() {
    static B3Dialog feature;
    return feature;
}

B3Dialog::B3Dialog() : Feature("B3Dialog") {}

void B3Dialog::SetText(std::string text) {
    std::scoped_lock lock(g_text_mutex);
    g_pending_text = std::move(text);
}

void B3Dialog::SetVisible(bool visible) {
    visible_ = visible;
    ARC_LOGI("B3-UI：%s（attached=%s）", visible ? "显示" : "隐藏",
             attached_ ? "是" : "否");
}

void B3Dialog::Install(const cfg::GameProfile &profile) {
    if (installed_) return;
    installed_ = true;
    if (!enabled_) {
        ARC_LOGI("B3-UI：默认关闭（配置 B3Dialog.enabled=true 可开启）");
        return;
    }

    auto &hook_manager = HookManager::Instance();

    // ① 解析 `ui::Text::create` —— ★ 必须用**真入口**，不能用签名偏移！
    //
    // 2026-10-05 真机崩溃的根因：`kTextCreateHint`（`0x18258D0`）是**函数体内 +0x10**，
    // 拿它当调用地址就会从指令中间开始执行 ⇒ `trying to execute non-executable memory`
    // （`#00 pc 0x101f80 [anon:stack_and_tls]`）。**真入口是 `0x18258C0`**。
    // 签名只用于"校验/定位"，调用必须回到入口 —— 这里直接用真入口按地址取。
    {
        const uintptr_t base = GameManager::Instance().GetOrFindGameLibBase();
        const uintptr_t entry = base + cfg::custom_charts::kTextCreateEntry;
        if (base && mem::ProcMaps::IsReadable(entry, 16)) {
            g_text_create = reinterpret_cast<TextCreateFn>(entry);
            ARC_LOGI("B3-UI：ui::Text::create 真入口 = %p（base+0x%zx）",
                     reinterpret_cast<void *>(entry),
                     static_cast<size_t>(cfg::custom_charts::kTextCreateEntry));
        } else {
            ARC_LOGE("B3-UI：取不到 ui::Text::create 入口（base=%p）",
                     reinterpret_cast<void *>(base));
        }
    }

    // `CSLoader::createNode`（**首选路线**）：按地址直接调用，不参与 hook。
    // 它加载现成 `.csb`，里面的 Text 由引擎自己创建 ⇒ 完全绕开字体逻辑。
    {
        const uintptr_t base = GameManager::Instance().GetOrFindGameLibBase();
        const uintptr_t addr = base + cfg::custom_charts::kCsLoaderCreateNode;
        if (base && mem::ProcMaps::IsReadable(addr, 16)) {
            g_csb_create = reinterpret_cast<CsbCreateFn>(addr);
            ARC_LOGI("B3-UI：CSLoader::createNode = %p（现成布局路线可用）",
                     reinterpret_cast<void *>(addr));
        } else {
            ARC_LOGW("B3-UI：取不到 CSLoader::createNode（base=%p）",
                     reinterpret_cast<void *>(base));
        }
    }

    // `ui::Button::create()` / `loadTextureNormal` —— 照"设定按钮"的做法做外观。
    {
        const uintptr_t base = GameManager::Instance().GetOrFindGameLibBase();
        const uintptr_t btn_addr = base + 0x1007338;         // ui::Button::create()（无参版）
        const uintptr_t tex_addr = base + 0x189ED4C;         // Button::loadTextureNormal
        if (base && mem::ProcMaps::IsReadable(btn_addr, 16) &&
            mem::ProcMaps::IsReadable(tex_addr, 16)) {
            g_button_create = reinterpret_cast<ButtonCreateFn>(btn_addr);
            g_load_texture_normal = reinterpret_cast<LoadTextureFn>(tex_addr);
            ARC_LOGI("B3-UI：Button::create = %p、loadTextureNormal = %p（照设定做外观可用）",
                     reinterpret_cast<void *>(btn_addr), reinterpret_cast<void *>(tex_addr));
        } else {
            ARC_LOGW("B3-UI：取不到 Button/loadTextureNormal（base=%p）",
                     reinterpret_cast<void *>(base));
        }
    }

    // ② **实验开关（默认关）**：hook `PauseLayer::init` 当挂载点。
    //
    // ⚠️ 真机实测已否决（2026-10-05，两次 tombstone 同栈、换歌也崩）：
    // 该函数入口是 `stp d9, d8, [sp, #-0x70]!`（SIMD 预索引写），ShadowHook 的蹦床
    // 重定位后，函数体内 `str x0,[x20,#0x2F0]`（存 CSB 根节点）会崩：
    //   #00 pc 0xab61b4 / #01 pc 0xab6178（fault addr 0x300 等）
    // 保留代码只为"以后想单独验证蹦床行为"时能一键打开。
    if (hook_pause_layer_init_) {
        ARC_LOGW("B3-UI：已启用**实验性** PauseLayer::init 挂载（曾导致进歌/暂停崩溃，勿随手开）");
        uintptr_t pause_addr = 0;
        void *unused_original = nullptr;
        hook_manager.ResolveFunctionPtr(pause_addr, profile.custom_charts.pause_layer_init,
                                       cfg::custom_charts::kSigPauseLayerInit,
                                       unused_original, "PauseLayer::init");
        if (pause_addr) {
            auto registration = hook_manager.RegisterInlineHook(
                pause_addr, profile.custom_charts.pause_layer_init,
                cfg::custom_charts::kSigPauseLayerInit, PauseLayerInitHook,
                "PauseLayer::init");
            if (!registration || !hook_manager.CommitInlineHook(registration)) {
                ARC_LOGE("B3-UI：PauseLayer::init 钩子安装失败");
            }
        }
    }

    // ③ 稳定挂载点：hook **`GameScene` 帧处理**（每帧跑，**第一个参数就是 `GameScene*`**）。
    //
    //    为什么不用常见的 `Gameplay::update`：`Gameplay` 的内部布局我们并不清楚
    //    （只确认了 `+0x30` 是 `Timer*`），按偏移去猜"哪个字段是节点"就是赌命。
    //    而 `GameScene*` **本身就是节点树里的一层** ⇒ 可以**直接** `addChild`。
    //    另外它的序言是普通 `stp`，没有 §7.9 那种 SIMD 预索引写。
    if (hook_scene_frame_ && profile.custom_charts.scene_frame) {
        uintptr_t scene_addr = 0;
        void *unused_original = nullptr;
        hook_manager.ResolveFunctionPtr(scene_addr, profile.custom_charts.scene_frame,
                                       cfg::custom_charts::kSigSceneFrame, unused_original,
                                       "GameScene::frame");
        if (!scene_addr) {
            ARC_LOGE("B3-UI：GameScene 帧入口定位失败");
            return;
        }
        auto registration = hook_manager.RegisterInlineHook(
            scene_addr, profile.custom_charts.scene_frame, cfg::custom_charts::kSigSceneFrame,
            SceneFrameHook, "GameScene::frame(B3-UI)");
        if (!registration || !hook_manager.CommitInlineHook(registration)) {
            ARC_LOGE("B3-UI：GameScene 帧入口钩子安装失败");
            return;
        }
        ARC_LOGI("B3-UI：已挂钩 GameScene 帧入口 @%p（开局后把节点挂到场景上）",
                 reinterpret_cast<void *>(scene_addr));
        return;
    }

    // ★★★ 主路径（零钩子）：不装任何钩子，靠 `Director` 单例读当前场景。
    //
    // 触发点借用**模块已有的**每帧钩子（Autoplay 的 `gameplay_processLogicNotes`，
    // 它在 GL 线程）；见 `OnGameplayFrame`。这样既不新增钩子（避开 ShadowHook 蹦床），
    // 也保证 UI 调用落在 cocos 的 GL 线程上。
    ARC_LOGI("B3-UI：采用**零钩子**路线（读 Director 单例拿当前场景；"
             "`ui::Text::create` 已解析 @%p）—— 等已有钩子第一次触发时插入",
             reinterpret_cast<void *>(g_text_create));
}

// hook 本体：`x0` 就是 `GameScene*`（节点树里的一层）⇒ 直接把我们的节点挂上去。
void SceneFrameHook(uintptr_t scene, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4) {
    CALL_ORIG(SceneFrameHook, scene, a1, a2, a3, a4);

    // 只做一次（第一帧）；失败也置位，避免每帧刷日志。
    static std::atomic<int> g_probe_count{0};
    if (g_probe_count.fetch_add(1, std::memory_order_relaxed) != 0) return;
    if (!scene) return;
    B3Dialog::Instance().AttachToScene(scene);
}

} // namespace arc_helper
