#pragma once

// cocos2d 节点访问的**薄封装**（B3-UI 系列共用）。
//
// 为什么单独提出来：这组函数原先长在 `B3Dialog.cpp` 的匿名命名空间里（跨 TU 用不了），
// 而"设定页签"这一轮要在**另一个 TU** 里造控件、挂节点、量尺寸 ⇒ 必须共享同一套
// 校验逻辑，否则两处各写一份，早晚在"哪个偏移是真的"上再吵一次。
//
// ⚠️ 纪律：这里**只做只读探测与虚槽调用**，任何"写游戏内存"都不在本文件。
//    所有偏移都来自 `交接文档.md` §7 与 `config/CustomChartConfig.h` 的注释，
//    拿不准的一律**先可读校验再读**，绝不盲读指针。

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include "utils/Log.h"
#include "utils/memory/MemoryPrimitives.hpp"
#include "utils/memory/ProcMaps.hpp"

namespace arc_helper::uiapi {

// 引擎代码段范围（由 `B3Dialog::DeriveCodeRange` 一次性推出；判定"指针像不像 vtable"用）。
struct CodeRange {
    uintptr_t begin = 0;
    uintptr_t end = 0;
};
CodeRange GetCodeRange();

// 由 `B3Dialog` 在推出引擎代码段范围后回填（两个 TU 共用同一份判定）。
void SetCodeRange(uintptr_t begin, uintptr_t end);

// 由"已知函数的真入口地址"反推代码段范围（`ui::Text::create` = 0x18258C0 是锚点）。
// 提出来的原因：`B3Dialog` 与 `SettingsPage` 都要这一份，各写一遍必然漂移。
CodeRange DeriveCodeRange(const void *known_fn);

// `cocos2d::Node` 的成员偏移（**已确认**，见交接文档 §7.3；我读错过两个，这里是真的）。
inline constexpr size_t kNodePositionX = 0x38;
inline constexpr size_t kNodePositionY = 0x3C;
inline constexpr size_t kNodeScaleX = 0x2C;
inline constexpr size_t kNodeScaleY = 0x30;
inline constexpr size_t kNodeAnchorX = 0x54;
inline constexpr size_t kNodeAnchorY = 0x58;
inline constexpr size_t kNodeContentW = 0x5C;
inline constexpr size_t kNodeContentH = 0x60;
inline constexpr size_t kNodeLocalZ = 0x134;
// `_children` 是**指向容器的指针**，容器内 `[0]=begin`、`[8]=end`（多一层间接）。
inline constexpr size_t kNodeChildren = 0x140;
// `Node::_parent`。两处独立证据钉死同一个偏移：`removeFromParentAndCleanup`（`+0x258` 的实现
// `0x17009C4`）起手 `ldr x0,[x0,#0x148]` 取父节点再转 `parent->vtable[+0x260]`；
// 而 `+0x240`/`+0x248` 两个槽的体都是 `ldr x0,[x0,#0x148]; ret`（= `getParent`）。
inline constexpr size_t kNodeParent = 0x148;
// `_name` 是 std::string（libc++ 布局：bit0 判长串）；**+0x178 是名字哈希缓存，别用**。
inline constexpr size_t kNodeName = 0x160;
// `Node::runAction` 的实现 `0x17AAC28` 自己就读这两个：
// `ldr x0,[x0,#0x1b0]`（_actionManager）、`ldrb w8,[x0,#0x1c0]`（_isRunning，
// 以 `paused = !running` 传给 `ActionManager::addAction`）⇒ 装机自检读的就是这两个字段。
inline constexpr size_t kNodeActionManager = 0x1B0;
inline constexpr size_t kNodeIsRunning = 0x1C0;

// 常用虚槽（与 `交接文档.md` §7.2 一致）。
inline constexpr size_t kSlotSetPosition = 0x98;
inline constexpr size_t kSlotGetPosition = 0xA0;
inline constexpr size_t kSlotSetAnchorPoint = 0x128;
inline constexpr size_t kSlotSetContentSize = 0x140;
inline constexpr size_t kSlotGetContentSize = 0x148;
inline constexpr size_t kSlotSetVisible = 0x150;
inline constexpr size_t kSlotIsVisible = 0x158;
inline constexpr size_t kSlotAddChild = 0x1E8;
inline constexpr size_t kSlotAddChildZ = 0x1F0;
inline constexpr size_t kSlotGetChildByName = 0x210;
inline constexpr size_t kSlotGetParent = 0x240;
// ⚠️ **不要把 +0x248 当 removeFromParent**（2026-10-06 子 agent 指令级纠正）：
//   实测 `+0x248` 与 `+0x240` 的**函数体完全相同**（都是 `ldr x0,[x0,#0x148]; ret`），
//   两者都指向"取父节点"。原先这里写着 `kSlotRemoveFromParent = 0x248` 是**错误结论**；
//   照它调用只会拿到父节点、**不会移除任何东西**（静默失败，比崩溃更难查）。
//   ⚠️ `features/B3Dialog.cpp:761` 目前仍在按 +0x248 调它（已登记，未改）；
//      对照写法见 `features/LoadingVeil.cpp:259` 的 `Detach` —— 它按 +0x250 调、且只调一次。
// 2026-10-20 更新：真正的移除接口**已经定位**（下面两个，见 `原生遮罩-离线缺口.md` D2/A3）。
// ✅ 默认参数的坑**只存在于带 bool 的那个重载**：`+0x250` 的实现 `0xD5F154` 全文只有四条
//   （`ldr x8,[x0] / mov w1,#1 / ldr x2,[x8,#0x258] / br x2`）⇒ 它是**无参 thunk**，
//   cleanup 由它自己写死成 1，`w1` 传什么都会被覆盖；真正读 `w1` 的是 `+0x258`。
//   ⇒ 按 `void(uintptr_t)` 的原型调 `+0x250` 是**正确**的；对它传 bool 结果也一样，但别把
//     "默认值由调用方补"当成这条槽的理由（那是 2026-10-20 我写错、当天被对抗复核改掉的说法）。
inline constexpr size_t kSlotRemoveFromParent = 0x250;
inline constexpr size_t kSlotRemoveFromParentAndCleanup = 0x258;
inline constexpr size_t kSlotRemoveChild = 0x260;
inline constexpr size_t kSlotCleanup = 0x320;
// `Node::runAction`：`StartScene` 建场时把动作链交给徽记就是这一槽（`0x8FCB70`），
// 且 260 张 vtable 都含它 ⇒ 基类 `Node` 槽，`Sprite*` 上可直接用。
inline constexpr size_t kSlotRunAction = 0x388;
// `Node::setScale(float)`（`0x8B60BC`，206 张表共有 ⇒ 同样是基类槽）。
// 注：`Sprite` 表 `0x1A9AD10` **覆盖**了 `+0x080→0x1A2B148`、`+0x098→0xE11FA8`，
//   但两者起手都是 `mov x19,x0; bl 0x8B60BC`（包一层基类实现）⇒ **参数形状不变**，
//   `NodeVirtual` 从对象自己的 vptr 取槽 ⇒ 拿到的就是 Sprite 的覆盖版，正确。
//   引用文档时别说 `0x8B60BC`/`0xCBD45C` 是"徽记（Sprite）的实现"，它们是 **Node** 的实现。
// 注：`setScaleX/Y` 是 `+0x050/+0x060`（由 `ScaleTo::updateScaleTo 0x1444930` 反证），
// 但**遮罩不用直接调它们** —— 挤压动画整个交给 `ScaleTo`，与引擎写法保持一致。
inline constexpr size_t kSlotSetScale = 0x080;
// 注：下面这个是**真入口地址**（不是"槽偏移"），命名故意与 kSlot* 区分。
inline constexpr uintptr_t kAddClickEventListenerFn = 0x8237B0;  // ui::Widget::addClickEventListener

inline bool IsCodePointer(uintptr_t p) {
    const CodeRange range = GetCodeRange();
    return range.begin && p >= range.begin && p < range.end;
}

// vtable 在 `.data.rel.ro` —— 不是 `.text`！早期我按 `.text` 判，全判错。
// 段范围（`交接文档.md` §2）：`.text` 0x777000..0x1A328E4、`.data.rel.ro` 0x1A46440..0x1B57E40。
// vtable 槽在文件里全是 0，运行期由 `R_AARCH64_RELATIVE` 填 ⇒ 只能按段范围判，不能读文件。
inline bool IsDataRelRoPointer(uintptr_t p) {
    const CodeRange range = GetCodeRange();
    if (!range.begin) return false;
    const uintptr_t base = range.begin - 0x777000;   // 由 `.text` 起点反推加载基址
    return p >= base + 0x1A46440 && p < base + 0x1B57E40;
}

inline bool LooksLikeObject(uintptr_t addr) {
    if (!addr || (addr & 0x7) != 0) return false;
    if (!mem::ProcMaps::IsReadable(addr, sizeof(uintptr_t))) return false;
    const uintptr_t first = mem::Read<uintptr_t>(addr);
    return IsCodePointer(first) || IsDataRelRoPointer(first);
}

// 对象 vptr 相对**加载基址**的偏移 —— 日志里要打的是这个偏移而不是绝对地址：ASLR 每次开机都
// 不一样，只有偏移能直接和 `evidence/` 里的静态地址（Node 表 `0x1A7E318` 那批）对上、比。
inline uintptr_t VptrOffset(uintptr_t obj) {
    const CodeRange range = GetCodeRange();
    if (!range.begin || !LooksLikeObject(obj)) return 0;
    const uintptr_t base = range.begin - 0x777000;   // 由 `.text` 起点反推基址（同 DumpTree）
    const uintptr_t vptr = mem::Read<uintptr_t>(obj);
    return vptr > base ? vptr - base : 0;
}

// 取虚槽地址（含两级校验：对象可读 + 槽位可读 + 槽值是代码指针）。
inline uintptr_t VirtualSlot(uintptr_t obj, size_t byte_offset) {
    if (!LooksLikeObject(obj)) return 0;
    const uintptr_t vptr = mem::Read<uintptr_t>(obj);
    if (!vptr || !mem::ProcMaps::IsReadable(vptr + byte_offset, sizeof(uintptr_t))) return 0;
    const uintptr_t slot = mem::Read<uintptr_t>(vptr + byte_offset);
    return IsCodePointer(slot) ? slot : 0;
}

template <typename Fn>
Fn NodeVirtual(uintptr_t node, size_t byte_offset) {
    const uintptr_t slot = VirtualSlot(node, byte_offset);
    return slot ? reinterpret_cast<Fn>(slot) : nullptr;
}

struct Vec2 {
    float x;
    float y;
};

inline Vec2 ReadPosition(uintptr_t node) {
    Vec2 out{0.0F, 0.0F};
    if (!mem::ProcMaps::IsReadable(node + kNodePositionX, 8)) return out;
    out.x = mem::Read<float>(node + kNodePositionX);
    out.y = mem::Read<float>(node + kNodePositionY);
    return out;
}

inline Vec2 ReadContentSize(uintptr_t node) {
    Vec2 out{0.0F, 0.0F};
    if (!mem::ProcMaps::IsReadable(node + kNodeContentW, 8)) return out;
    out.x = mem::Read<float>(node + kNodeContentW);
    out.y = mem::Read<float>(node + kNodeContentH);
    return out;
}

// 读 `Node::_name`。**必须用 +0x160**（+0x178 是名字哈希缓存 —— 用它得到"名字全空"）。
inline std::string ReadNodeName(uintptr_t node, size_t max_len = 64) {
    std::string out;
    if (!mem::ProcMaps::IsReadable(node + kNodeName, 24)) return out;
    const uint64_t first = mem::Read<uint64_t>(node + kNodeName);
    const uint64_t size = mem::Read<uint64_t>(node + kNodeName + 8);
    const uint64_t cap_or_ptr = mem::Read<uint64_t>(node + kNodeName + 16);
    const bool is_long = (first & 1ULL) != 0;
    const uintptr_t text_va = is_long ? static_cast<uintptr_t>(cap_or_ptr)
                                      : (node + kNodeName + 1);
    const size_t text_len = is_long ? static_cast<size_t>(size)
                                    : static_cast<size_t>(first >> 1);
    if (text_len == 0 || text_len > max_len) return out;
    if (!mem::ProcMaps::IsReadable(text_va, text_len)) return out;
    out.resize(text_len);
    for (size_t i = 0; i < text_len; ++i) {
        out[i] = static_cast<char>(mem::Read<uint8_t>(text_va + i));
    }
    return out;
}

inline bool IsVisible(uintptr_t node) {
    if (auto fn = NodeVirtual<bool (*)(uintptr_t)>(node, kSlotIsVisible)) return fn(node);
    return false;
}

inline bool SetVisible(uintptr_t node, bool visible) {
    if (auto fn = NodeVirtual<void (*)(uintptr_t, bool)>(node, kSlotSetVisible)) {
        fn(node, visible);
        return true;
    }
    return false;
}

inline bool SetPosition(uintptr_t node, float x, float y) {
    if (auto fn = NodeVirtual<void (*)(uintptr_t, const Vec2 *)>(node, kSlotSetPosition)) {
        const Vec2 p{x, y};
        fn(node, &p);
        return true;
    }
    return false;
}

inline bool SetAnchorPoint(uintptr_t node, float x, float y) {
    if (auto fn = NodeVirtual<void (*)(uintptr_t, const Vec2 *)>(node, kSlotSetAnchorPoint)) {
        const Vec2 p{x, y};
        fn(node, &p);
        return true;
    }
    return false;
}

inline bool SetContentSize(uintptr_t node, float w, float h) {
    if (auto fn = NodeVirtual<void (*)(uintptr_t, const Vec2 *)>(node, kSlotSetContentSize)) {
        const Vec2 s{w, h};
        fn(node, &s);
        return true;
    }
    return false;
}

// ★ 加子节点**必须用带 z 的版本**（`+0x1F0`）。真机教训：单参数版 z=0，
//   会被 z>0 的节点盖住 ⇒ 日志全对、屏幕上没有。
inline bool AddChild(uintptr_t parent, uintptr_t child, int z = 0) {
    if (auto fn = NodeVirtual<void (*)(uintptr_t, uintptr_t, int)>(parent, kSlotAddChildZ)) {
        fn(parent, child, z);
        return true;
    }
    if (auto fn = NodeVirtual<void (*)(uintptr_t, uintptr_t)>(parent, kSlotAddChild)) {
        ARC_LOGW("uiapi：取不到带 z 的 addChild，退回单参数版（z=0，可能被盖住）");
        fn(parent, child);
        return true;
    }
    return false;
}

inline uintptr_t GetParent(uintptr_t node) {
    if (auto fn = NodeVirtual<uintptr_t (*)(uintptr_t)>(node, kSlotGetParent)) return fn(node);
    return 0;
}

// "child 现在真的挂在 parent 的子节点容器里吗" —— **两个独立字段都要对得上**才算，纯只读、不发虚调用。
// 为什么不能只比 `RunningScene() == 建时记的那个指针`：遮罩建到收之间会换场景，旧场景连同子节点一起
// 析构之后，分配器把**同一地址**原样回给同类新对象很常见，那时地址相等照样成立，而
// `LooksLikeObject` 只看"首槽像不像合法 vtable"（正在析构的对象也满足）⇒ 拿野对象发虚调用。
// 现在的判据：(1) `child` 出现在 **当前** parent 自己的子节点容器里（`+0x140` 是容器指针，
// `[0]=begin`、`[8]=end` —— 与已在真机跑通的 `DumpTree` 同一口径），且
// (2) `child` 的 `_parent`（`+0x148`）就是同一个 parent。容器里存的都是活对象，
// 两个字段同时指向 parent ⇒ 这个地址上现在就是一个真挂在该场景下的活节点。
// ⚠️ 两个字段必须都取自**当前**那个对象：`+0x140` 与 `+0x148` 相邻，如果只凭"地址还在旧场景的
//    容器里"就够（旧场景的 `+0x140` 没被清）会产生假阳性。两道一起 ⇒ 假阳性只剩"同类对象被复用、
//    且真的挂在同一场景下"这一种，那时摘掉的是别人建的一层（屏幕上少一层），不是崩溃。
//    它挡住的仍然是最贵的那种：**对已经析构的对象发虚调用 = 跳到任意地址**。
inline bool IsChildOf(uintptr_t parent, uintptr_t child) {
    if (!parent || !child || !LooksLikeObject(child)) return false;
    if (!mem::ProcMaps::IsReadable(child + kNodeParent, sizeof(uintptr_t))) return false;
    if (mem::Read<uintptr_t>(child + kNodeParent) != parent) return false;
    if (!LooksLikeObject(parent)) return false;
    if (!mem::ProcMaps::IsReadable(parent + kNodeChildren, sizeof(uintptr_t))) return false;
    const uintptr_t container = mem::Read<uintptr_t>(parent + kNodeChildren);
    if (!container || !mem::ProcMaps::IsReadable(container, 16)) return false;
    const uintptr_t first = mem::Read<uintptr_t>(container);
    const uintptr_t last = mem::Read<uintptr_t>(container + 8);
    if (!first || last < first || (last - first) > 400 * 8) return false;
    for (uintptr_t p = first; p < last; p += 8) {
        if (!mem::ProcMaps::IsReadable(p, 8)) break;
        if (mem::Read<uintptr_t>(p) == child) return true;
    }
    return false;
}

inline uintptr_t GetChildByName(uintptr_t node, const std::string &name) {
    if (auto fn = NodeVirtual<uintptr_t (*)(uintptr_t, const std::string &)>(
            node, kSlotGetChildByName)) {
        return fn(node, name);
    }
    return 0;
}

// 只读遍历子树，把"深度/地址/vptr/名字/尺寸/可见/子节点数"打进日志。
// 用途：把"页面到底挂在哪、容器有多大、页签真实长什么样"从推断变成事实。
void DumpTree(uintptr_t node, int depth, int *visited, int max_depth);

} // namespace arc_helper::uiapi
