#include "utils/UiNodeApi.hpp"

#include <cstdio>

namespace arc_helper::uiapi {

namespace {
// 由 `B3Dialog.cpp` 在解析 `ui::Text::create` 真入口时推出并缓存。
// 跨 TU 引用（`B3Dialog.cpp` 用 `ui_node_api::g_code_range` 定义）。
CodeRange g_range{};
} // namespace

CodeRange GetCodeRange() { return g_range; }

void SetCodeRange(uintptr_t begin, uintptr_t end) {
    g_range.begin = begin;
    g_range.end = end;
}

CodeRange DeriveCodeRange(const void *known_fn) {
    // 已知 `known_fn` 的 VA = 0x18258C0（`config/CustomChartConfig.h` 的 kTextCreateEntry）。
    constexpr uintptr_t kKnownVa = 0x18258C0;
    CodeRange r;
    const auto base = reinterpret_cast<uintptr_t>(known_fn) - kKnownVa;
    r.begin = base + 0x777000;      // .text 起（见交接文档 §2 段表）
    r.end = base + 0x1A328E4;       // .text 止
    SetCodeRange(r.begin, r.end);
    return r;
}

void DumpTree(uintptr_t node, int depth, int *visited, int max_depth) {
    if (!node || !visited) return;
    if (depth > max_depth) return;
    if (++(*visited) > 600) return;
    if (!LooksLikeObject(node)) return;

    const std::string name = ReadNodeName(node);
    const Vec2 size = ReadContentSize(node);
    const Vec2 pos = ReadPosition(node);
    const uintptr_t vptr = mem::Read<uintptr_t>(node);
    const CodeRange range = GetCodeRange();
    const uintptr_t base = range.begin ? range.begin - 0x777000 : 0;

    ARC_LOGI("SET 树：%*s%p vptr=+0x%zx name=\"%s\" pos=(%.0f,%.0f) size=(%.0f x %.0f) vis=%d",
             depth * 2, "", reinterpret_cast<void *>(node),
             static_cast<size_t>(base ? vptr - base : 0), name.c_str(), pos.x, pos.y, size.x,
             size.y, IsVisible(node) ? 1 : 0);

    if (!mem::ProcMaps::IsReadable(node + kNodeChildren, sizeof(uintptr_t))) return;
    const uintptr_t container = mem::Read<uintptr_t>(node + kNodeChildren);
    if (!container || !mem::ProcMaps::IsReadable(container, 16)) return;
    const uintptr_t first = mem::Read<uintptr_t>(container);
    const uintptr_t last = mem::Read<uintptr_t>(container + 8);
    if (!first || last < first || (last - first) > 400 * 8) return;
    for (uintptr_t p = first; p < last; p += 8) {
        if (!mem::ProcMaps::IsReadable(p, 8)) break;
        const uintptr_t child = mem::Read<uintptr_t>(p);
        if (!child) continue;
        DumpTree(child, depth + 1, visited, max_depth);
    }
}

} // namespace arc_helper::uiapi
