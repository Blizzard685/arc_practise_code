#include "features/PartnerGate.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <dlfcn.h>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "features/Autoplay.hpp"
#include "features/CustomAbility.hpp"
#include "features/CustomPartners.hpp"
#include "manager/HookManager.hpp"
#include "utils/Log.h"
#include "utils/MemoryUtils.hpp"

namespace arc_helper {

// 往引擎自己的 `ui::Text` 节点写一句可见文字的**唯一确认过的入口**（定义在
// `SettingsPage.cpp` 的 `UiTextSetString`：内部走 `0x16F6E90` 那条非虚函数，并且先确认
// 内层 `_labelRenderer`（`+0x4B8`）非空 ⇒ 空节点它自己不判空，会崩）。
// 为什么这里要用它而不是自己解虚槽：`ui::Text` 的 `+0x560` **不是** `setString`，是一个
// 取 bool 的开关（2026-10-16 那次"日志全对、屏幕上什么都没有"就是踩在这一格上）。
// 这一条路真机确认过是**看得见**的（practice 页那两个数字就是它写上去的）。
bool UiTextSetString(uintptr_t node, const std::string &text);

// 把一个 `ui::Text` **当前显示的那句话**读回来（定义在 `SettingsPage.cpp`；走的是引擎自己
// 在 `0x16F6E90` 里用的那个虚槽 `+0x568`）。nullptr = 读不到。
const std::string *UiTextGetString(uintptr_t node);

namespace {

// body 里取第一个 `<key>` 后面的整数：表单（`value=98`）与 JSON（`"value":98`）
// 两种写法都能吃。命中前要求 key 的左邻不是名字字符，免得 `reward_value`
// 这种同尾巴的键被误当成"选中了谁"。
std::optional<int> ExtractFirstInt(std::string_view body, std::string_view key) {
    if (body.empty() || key.empty()) return std::nullopt;

    const auto is_name_char = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
    };
    size_t at = 0;
    while ((at = body.find(key, at)) != std::string_view::npos) {
        const bool left_ok = at == 0 || !is_name_char(body[at - 1]);
        const size_t after = at + key.size();
        const bool right_ok = after == body.size() || !is_name_char(body[after]);
        if (left_ok && right_ok) break;
        at = after;
    }
    if (at == std::string_view::npos) return std::nullopt;

    size_t i = at + key.size();
    while (i < body.size() && (body[i] == '"' || body[i] == '\'' || body[i] == '=' ||
                               body[i] == ':' || body[i] == ' ' || body[i] == '\t')) {
        ++i;
    }
    const bool negative = i < body.size() && body[i] == '-';
    if (negative) ++i;
    const size_t digits_start = i;
    while (i < body.size() && std::isdigit(static_cast<unsigned char>(body[i])) != 0) ++i;
    if (i == digits_start) return std::nullopt;

    int value = 0;
    const auto [ptr, ec] = std::from_chars(body.data() + digits_start, body.data() + i, value);
    if (ec != std::errc{} || ptr != body.data() + i) return std::nullopt;
    return negative ? -value : value;
}

std::string_view BodyWindow(const NetworkManager::BufferView &body) {
    if (body.status != NetworkManager::BufferViewStatus::Ok || !body.data) return {};
    const std::string_view view(reinterpret_cast<const char *>(body.data), body.show_len);
    return view.substr(0, std::min(view.size(), cfg::partners::kMaxBodyScanBytes));
}

// "看到了这个 URL，但 body 不是预期的形状"只记前几条，并把前 48 字节转义打出来 ——
// 下一轮真机日志就靠这几行确定游戏自己写的到底是 `value=98` 还是 `{"value":98}`。
void NoteUnexpectedBody(std::string_view body, const char *phase) {
    static std::atomic<int> g_notes{0};
    const int n = g_notes.fetch_add(1, std::memory_order_relaxed);
    if (n >= 4) return;
    const auto escaped = NetworkManager::EscapeBytesForLog(
        reinterpret_cast<const uint8_t *>(body.data()), std::min(body.size(), std::size_t{48}));
    ARC_LOGI("角色门：%s 看到了 favorite_character，但 body 里没有 value=<数字>"
             "（len=%zu，前 48 字节=%s）",
             phase, body.size(), escaped.c_str());
}

// ── 离线选中那条钩子 ────────────────────────────────────────────────────────
//
// `profile.partners.partner_select_notify` 那一格（取证全在那两个字段的注释上）在内存里
// 的头 6 条指令，逐条取自取证文件 `libcocos2dcpp.so`（sha256 143e1c8b…3bb23）：
//   `stp x29,x30,[sp,#-0x30]!` / `stp x22,x21,[sp,#0x10]` / `stp x20,x19,[sp,#0x20]` /
//   `mov x29,sp` / `ldr x21,[x0,#0x8d8]` / `ldr x22,[x0,#0x8e0]`
// 前四条是这个入口能安全被蹦床重定位的依据（全是指针寄存器的 stp，**没有** SIMD 预索引写
// ——那种序言真机崩过两次，见 GameProfile.hpp 里 `scene_frame` 那段），后两条把它钉成
// "按 begin/end 遍历观察者向量的那一个函数"，而不是恰好同址的别的什么。任何一条对不上 ⇒
// 不装，代价只是自动播放仍然只跟服务端那条通道（= round25q 及之前的行为）。
constexpr std::array<uint32_t, 6> kSelectNotifySignature{
    0xa9bd7bfd, 0xa90157f6, 0xa9024ff4, 0x910003fd, 0xf9446c15, 0xf9447016};

// 「记录点那条 `bl` 的返回地址」，装钩子之前从 profile 抄进来；0 = 还没装。
// 用 atomic 不是为了计数正确，是为了别的线程第一次撞进钩子时不会读到半发布的老值。
std::atomic<uintptr_t> g_select_record_lr{0};

bool ReadInstructionWordAt(uintptr_t address, uint32_t &out) {
    if (address == 0 || !mem::ProcMaps::IsReadable(address, sizeof(uint32_t))) return false;
    out = *reinterpret_cast<const volatile uint32_t *>(address);
    return true;
}

// 逐条核「入口头几条 + 若干偏移处必须存在的指令字」。
// true ⇒ 全部对上；false ⇒ `out` 里写的是**第一个不成立的那一格**（偏移 + 内存值 + 期望值）。
// 为什么要把断点报出来而不是只打印第 0 条：r36 那次文案探针真机报「头几条对不上
// （第一条 = a9bd7bfd）」，而第 0 条其实是对的 —— 断的是 `+0x2c` 那一格（期望值抄成了字节序），
// 于是日志把人引去怀疑入口，白烧一趟装机。
bool CheckEngineWords(uintptr_t entry, std::span<const uint32_t> signature,
                      std::span<const std::pair<uintptr_t, uint32_t>> words, char *out,
                      size_t out_size) {
    out[0] = '\0';
    uint32_t live = 0;
    // 只在**第一次**不成立时写原因（后面再断的不报：一处序言错位通常会让后面全部对不上，
    // 报第一个才有指向性）。
    const auto note = [&](const char *what, uintptr_t from_entry, uint32_t want) {
        if (out[0] != '\0') return;
        // 报**绝对地址**而不是只报入口相对偏移：r37 那句"模块+0x0"其实是
        // `模块+0xb67398` 处的第 0 条，日志里既看不见基址也看不见入口 ⇒ 那一格
        // `内存=58000050` 到底是谁，只能靠人离线猜。
        std::snprintf(out, out_size, "%s 入口=0x%lx 处 +0x%x：内存=%08x 期望=%08x", what,
                      static_cast<unsigned long>(entry), static_cast<unsigned>(from_entry), live,
                      want);
    };
    for (size_t i = 0; i < signature.size(); ++i) {
        const uintptr_t at = i * sizeof(uint32_t);
        if (!ReadInstructionWordAt(entry + at, live)) {
            if (out[0] == '\0') {
                std::snprintf(out, out_size, "入口 +0x%x 读不到（不可读）", static_cast<unsigned>(at));
            }
            return false;
        }
        if (live != signature[i]) {
            note("入口头一条", at, signature[i]);
            return false;
        }
    }
    for (const auto &[at, want] : words) {
        if (!ReadInstructionWordAt(entry + at, live)) {
            if (out[0] == '\0') {
                std::snprintf(out, out_size, "入口+0x%x 读不到（不可读）", static_cast<unsigned>(at));
            }
            return false;
        }
        if (live != want) {
            note("臂体指令", at, want);
            return false;
        }
    }
    return true;
}

// 静态已经数到 4 个引用点（`0x7788B0` 是记录点的尾跳，另三条是把 `[mgr+0x310]` 里的旧值
// **重新通知**一遍的来路）。真机日志里出现第三个不一样的值，就等于"这一版有个没取证到的
// 来路"——那一行是唯一能看见它的地方，所以限量打出来，不参与判定。
void NoteOtherNotifySite(unsigned lr_offset, int partner_id) {
    static std::atomic<int> g_notes{0};
    const int n = g_notes.fetch_add(1, std::memory_order_relaxed);
    if (n >= 6) return;
    ARC_LOGI("角色门：选中通知来自**别的**来路（模块+0x%x，id=%d）⇒ 只记，不动自动播放",
             lr_offset, partner_id);
}

// ── 缺陷 a 的只读探针：那一格到底有没有派发 ──────────────────────────────────
//
// `0x81C0D8(page, cell_slot)` 体内那三格的来路（逐条钉进 tests/verify_profile.py，
// 装钩子前还要在内存里再对一次）：
//   `0x81c108 ldr x19,[x0,#0x8]`  ⇒ 页面宿主的 +0x8 是那个"选人页数据"对象；
//   `0x81c10c ldr x20,[x1]`       ⇒ 传进来的 x1 是**指向那一格的指针**，取出来才是 Character；
//   `0x81c124 ldr w8,[x20,#0xc]`  ⇒ 这一格的 id（引擎自己也在 +0x10 比过一号 72）；
//   `0x81c198 ldr x11,[x19,#0x310]` + `0x81c19c ldr w11,[x11,#0xc]` ⇒ 引擎此刻的"当前选中"。
constexpr uintptr_t kCellTapPageDataOffset = 0x8;
constexpr uintptr_t kCellTapSlotObjectOffset = 0x0;
constexpr uintptr_t kCharacterIdOffset = 0xc;
constexpr uintptr_t kCharacterSecondWordOffset = 0x10;
constexpr uintptr_t kCurrentPartnerOffset = 0x310;

// 通知钩子收到的第一个参（观察者 holder）在面板对象身上的偏移：`0x77889c` 的第 2 条就是
// `007788a0: ldr x0,[x0,#0x448]`，它把这个值原样交给 `0x815d88`（= 我们挂的通知函数）。
// 用途见 `HandleSelectNotify` 末尾那一段 —— 只用来反推面板对象，且必须过三道判据才用。
constexpr uintptr_t kSelectNotifyHolderOffset = 0x448;

// ── 语言锁收尾（#138）：把选中从「被语言锁扣下的号」切走 ─────────────────────────
//
// 引擎自己换选中走的是记录点 `0x77889C`（全库唯一一条 `bl` 在 `0x1604644`），逐条指令：
//   `0077889c: mov x8, x0` / `007788a0: ldr x0,[x0,#0x448]` / `007788a4: str x1,[x8,#0x310]` /
//   `007788a8: cbz x0, 0x7788b4` / `007788ac: ldr w1,[x1,#0xc]` / `007788b0: b 0x815d88`。
// 它把「当前选中」那一格写成 x1，再**尾跳**进通知函数（我们挂在那里的钩子会照常跑一遍）。
// 我们不 hook 它、不改它，只是**在需要时调它一次** ⇒ 屏幕上的表现与玩家自己点了一格完全一样。
//
// 调它之前必须先核这 6 条指令字：它们同时钉死「x1 会被写进 +0x310」和「w1 取的是 [x1+0xc]」，
// 任何一条不在原位就说明内存里跑的不是这个函数 ⇒ 宁可停在 claude，也不去调一个没核过的地址。
constexpr std::array<uint32_t, 6> kSetCurrentSignature{
    0xaa0003e8, 0xf9422400, 0xf9018901, 0xb4000060, 0xb9400c21, 0x14027536};

// 选中被踢走时按这个顺序找替代者：0 = 光（官方第一号）、1 = 对立、2 = 紅。都是官方号，
// 不在语言锁表里 ⇒ `ExcludedByLanguageLock` 恒 false。取第一条「名册哈希表里拿得到、且
// 此刻没被语言锁扣下」的记录。
constexpr std::array<int, 3> kKickFallbackIds{0, 1, 2};

std::atomic<unsigned> g_kick_notes{0};
std::atomic<bool> g_kick_in_progress{false};

// ── 彩蛋弹窗（#138 的另一半）：用引擎自己的对话框 ──────────────────────────────
//
// 引擎「造一个带文案 + 一个确定按钮的对话框」用的是 `0x11ED300`（全库 285 个调用方），
// 「造完就显示」那 77 处的三步完全一致：`Director::getInstance()` → `_runningScene`(+0x140)
// → `addChild`（虚槽 +0x1E8）→ `show`（虚槽 +0x628）。这两段我们照抄，一个字节都不改引擎。
//
// 文案是需求方给的原句 `Your IP address is located in China. This region is currently not
// supported` —— 一整句、不带换行；而那个文本框宽 392.5、高 40·换行数+70，**不会自动折行**
// ⇒ 必须自己在句号后面断一次。断完每一个词都还在（这一句只有 78 个字符，两行都装得下）。
// 标题与按钮用官方自己的字面量 `Error` / `OK`（`0x56CBF6` / `0x55ECDC`，引擎这一层不查本地化表）。
//
// 回调：工厂 `0x162F24C` 对回调对象只看 `+0x20` 那一格 —— 0 = 没有回调；指回自己 = 走虚表
// `+0x18`（原地克隆）；否则走 `+0x10`（`new(0x10)` + 写虚表）。我们用「指回自己」这一条，
// 它**不分配任何堆内存**，所以不必像引擎那些调用方一样在事后析构临时对象。
// 空回调绝对不行：按钮按下那条路 `0x17851CC cbz x0` 之后是 `0x9A7DCC` =
// `std::__throw_bad_function_call()`，会**抛异常**。
// 复用引擎那张虚表（`0x1A922B0`）而不是自己造一张：它的 `+0x30` 就是
// `ldr x0,[x1]` + `b 0xFCA890`（关掉这个对话框），正是「确定」该做的事；而这张表其余 6 个槽
// 会不会被引擎别处调到我们不知道，所以不自己造 —— 装之前逐格核那三格仍然指向原处。
constexpr std::array<uint32_t, 8> kDialogHelperSignature{
    0xd10503ff, 0xa90e7bfd, 0xa90f6ffc, 0xa91067fa, 0xa9115ff8, 0xa91257f6, 0xa9134ff4,
    0x910383fd};
constexpr std::array<uint32_t, 4> kDialogDirectorSignature{
    0xa9be7bfd, 0xa9014ff4, 0x910003fd, 0xb00074d4};
constexpr std::array<uint32_t, 4> kDialogCbCloneSignature{
    0x90006da8, 0x910ac108, 0xf9000028, 0xd65f03c0};
constexpr std::array<uint32_t, 2> kDialogCbInvokeSignature{0xf9400020, 0x1403dff1};
constexpr std::array<uint32_t, 1> kDialogCbDtorSignature{0xd65f03c0};

// `Director::_runningScene` 与那两个虚槽 —— 77 个「造完就显示」调用方里逐条一致的那几格。
// `+0x628` 那颗 show 之外的 `+0x340` 标志只有 13 处会置 1，64 处不置 ⇒ 我们跟多数，不置。
constexpr uintptr_t kDirectorRunningSceneOffset = 0x140;
constexpr uintptr_t kNodeAddChildSlot = 0x1E8;
constexpr uintptr_t kDialogShowSlot = 0x628;

// 引擎的回调对象（CbObj）布局：`+0x00` 虚表、`+0x20` 载荷指针。中间那三格引擎自己也不初始化
// （`007f66e8 stur x8,[x29,#-0x40]` 之后直接就 `stur x9,[x29,#-0x20]`，中间没人写）——
// 只有带捕获的那个变体会用 `+0x08`（`007f678c stp x8,x19,[x29,#-0x40]` 把上一个对话框存在那儿）。
// 我们用的是**无捕获**那张虚表（它的原地克隆全身只写 out 的第一个字，调用槽只读实参），
// 所以中间与尾部全零就是对的。0x30 这个尺寸不是猜的：调用方把两个临时对象排在
// `[x29-0x70, x29-0x40)` 与 `[x29-0x40, x29-0x10)`，正好首尾相接、中间没有空隙。
struct EngineCallback {
    uintptr_t vtable;
    uintptr_t reserved[3];
    uintptr_t payload;
    uintptr_t tail;
};
static_assert(sizeof(EngineCallback) == 0x30, "引擎的 CbObj 是 0x30 字节");
static_assert(offsetof(EngineCallback, payload) == 0x20, "载荷指针在 +0x20");

// 每次进程只弹一次：彩蛋是玩笑，不该刷屏；也顺带保证「切选中没成功」时不会每次点击都弹一遍。
std::atomic<bool> g_region_dialog_shown{false};

// 入口头 6 条：`sub sp,sp,#0x70` / `stp x29,x30,[sp,#0x40]` / `stp x22,x21,[sp,#0x50]` /
// `stp x20,x19,[sp,#0x60]` / `add x29,sp,#0x40` / `mrs x21,TPIDR_EL0`。全是整寄存器、
// **没有 SIMD 预索引写**（那种序言真机崩过两次，见 GameProfile.hpp 的 scene_frame 注释），
// 所以这一处蹦床重定位是安全的；对不上就一个字节都不动。
constexpr std::array<uint32_t, 6> kCellTapSignature{
    0xd101c3ff, 0xa9047bfd, 0xa90557f6, 0xa9064ff4, 0x910103fd, 0xd53bd055};
// 上面那三格的**指令本身**（偏移从入口起算）：解引用之前先确认"内存里跑的确实是按
// 这个形状取格子的这一个函数"，而不是恰好同址的别的什么。
constexpr std::array<std::pair<uintptr_t, uint32_t>, 3> kCellTapShapeWords{
    std::pair<uintptr_t, uint32_t>{0x30, 0xf9400413},   // ldr x19,[x0,#0x8]
    std::pair<uintptr_t, uint32_t>{0x34, 0xf9400034},   // ldr x20,[x1]
    std::pair<uintptr_t, uint32_t>{0x4c, 0xb9400e88}};  // ldr w8,[x20,#0xc]

bool ReadPointerAt(uintptr_t address, uintptr_t &out) {
    out = 0;
    if (address == 0 || !mem::ProcMaps::IsReadable(address, sizeof(uintptr_t))) return false;
    out = *reinterpret_cast<const volatile uintptr_t *>(address);
    return true;
}

bool ReadInt32At(uintptr_t address, int &out) {
    out = -1;
    if (address == 0 || !mem::ProcMaps::IsReadable(address, sizeof(uint32_t))) return false;
    out = static_cast<int>(*reinterpret_cast<const volatile uint32_t *>(address));
    return true;
}

// ── 「入口被上一代钩子改道」这件事的认法 ──────────────────────────────────────
//
// 装机版里，底座 APK 自带的补丁库 `libarcinf.so` 会在它要接管的引擎函数头上放一具
// **16 字节绝对跳转桩**：`ldr x16,#8` / `br x16` / `.quad 目标`。于是内存里那一格的
// 第 0 条永远不是文件里那条序言 —— 但**它仍然是那个函数**，只是被改道了。
//
// 这条路不是猜的：`Partner::Init`（模块+0xe1a0bc）从 round25 起就是这么挂的，取证写在
// `CustomPartners.cpp:2057-2063` —— 我们这一代只盖掉桩的头一条指令，身子留在原地，
// 而 shadowhook 那份"调用原函数"的跳板顺着身子走（把 +0x08 那个指针读进 x16，
// 再跳回 +0x04 执行 `br x16`）⇒ `CALL_ORIG` 进的是底座那份实现，出来时它已经写完了。
//
// 所以「序言对不上」有两种完全不同的结论：**改道了**（能挂，挂上去动的是底座那份）
// 和 **真不是那个函数**（不能挂）。这一支就是把两者分开的那一眼。
constexpr uint32_t kStubLoadTargetWord = 0x58000050;  // ldr x16, #8
constexpr uint32_t kStubBranchWord = 0xd61f0200;      // br x16

// true ⇒ 入口那 16 字节是一具跳转桩（`out` 里写它把控制权交给谁）；false ⇒ 不是桩。
bool DescribeEntryStub(uintptr_t entry, char *out, size_t out_size) {
    uint32_t word = 0;
    if (!ReadInstructionWordAt(entry, word) || word != kStubLoadTargetWord) return false;
    if (!ReadInstructionWordAt(entry + sizeof(uint32_t), word) || word != kStubBranchWord) {
        return false;
    }
    uintptr_t jump = 0;
    if (!ReadPointerAt(entry + 2 * sizeof(uint32_t), jump) || jump == 0) {
        std::snprintf(out, out_size, "桩的指针（入口+0x8）读不到或是 0 ⇒ 目的地不明");
        return true;
    }
    Dl_info info{};
    if (dladdr(reinterpret_cast<void *>(jump), &info) != 0 && info.dli_fname != nullptr) {
        std::snprintf(out, out_size, "目的地=0x%lx（%s +0x%lx）",
                      static_cast<unsigned long>(jump), info.dli_fname,
                      static_cast<unsigned long>(
                          jump - reinterpret_cast<uintptr_t>(info.dli_fbase)));
    } else {
        std::snprintf(out, out_size, "目的地=0x%lx（dladdr 认不出 ⇒ 匿名可执行段里的那份）",
                      static_cast<unsigned long>(jump));
    }
    return true;
}

// 一次快照 = 探针要抄的那四个数。读不到就留 -1（并把那一格标成"没读到"）：**空指针也是答案**
// （页面对象还没建），只有"地址读不到"才说明链条断了。
struct CellTapSnapshot {
    uintptr_t page_data = 0;
    uintptr_t record = 0;
    int tapped_id = -1;
    int tapped_word = -1;
    int current_id = -1;
    char missing[64] = {};

    void MarkMissing(const char *what) {
        if (missing[0] != '\0') return;
        std::snprintf(missing, sizeof(missing), "%s", what);
    }
};

CellTapSnapshot ReadCellTap(void *page, void *cell_slot) {
    CellTapSnapshot snap;
    uintptr_t page_address = reinterpret_cast<uintptr_t>(page);
    if (!ReadPointerAt(page_address + kCellTapPageDataOffset, snap.page_data)) {
        snap.MarkMissing("页面宿主 +0x8");
        return snap;
    }
    uintptr_t record = 0;
    if (!ReadPointerAt(reinterpret_cast<uintptr_t>(cell_slot) + kCellTapSlotObjectOffset,
                       record)) {
        snap.MarkMissing("格子槽里的对象指针");
    } else {
        snap.record = record;
        if (!ReadInt32At(record + kCharacterIdOffset, snap.tapped_id))
            snap.MarkMissing("这格的 id");
        if (!ReadInt32At(record + kCharacterSecondWordOffset, snap.tapped_word))
            snap.MarkMissing("这格的 +0x10");
    }
    uintptr_t current = 0;
    if (!ReadPointerAt(snap.page_data + kCurrentPartnerOffset, current)) {
        snap.MarkMissing("当前选中那一格");
    } else if (current != 0) {
        if (!ReadInt32At(current + kCharacterIdOffset, snap.current_id))
            snap.MarkMissing("当前选中的 id");
    }
    return snap;
}

// 限量的目的是防"每帧派发一次"把日志刷爆，不是省字节：一次真机走查里点格子的次数本来就在
// 这个量级，超出之后再补一条汇总，免得需求方以为后面没发生。
std::atomic<int> g_cell_tap_notes{0};
constexpr int kCellTapNoteLimit = 24;

// 「选中通知」被叫到的总次数。探针要的不是这个总数，是**同一次派发前后那一差**：
// 差 = 0 且引擎的"当前选中"却变了 ⇒ 改选择不走 `0x815D88` 那条通知（我们的角色门就没有
// 触发点）；差 ≥ 1 而日志里只有"别的来路" ⇒ lr 判别值过期了。
std::atomic<uint64_t> g_select_notify_calls{0};

// ── 缺陷 b 的只读探针：详情面板读到的那颗能力对象在不在 ───────────────────────
//
// `0x1171F04(row, id)` 体内那四格的来路（逐条钉进 tests/verify_profile.py，装钩子之前
// 还要在内存里再对一次）：
//   `0x1171f34 ldr w9,[x0,#0x10]`   ⇒ 这一行自己缓存的那一号；
//   `0x1171f38 ldp x19,x8,[x0]`     ⇒ x8 = `[row+8]`，就是这一行对应的**记录**；
//   `0x1171f44 ldr w9,[x8,#0xc4]`   ⇒ 记录自己的那一号（与 w1 对不上就走 `0x11725c4` 那段
//                                     epilogue 直接返回 ⇒ 这一格能证明"引擎眼里这一号有没有"）；
//   `0x1171f6c ldr x22,[x8,#0xd0]`  ⇒ 那颗**能力对象**：`0x117212c cbz x22` 一跳就走到
//                                     `0x1172210 sturh wzr,[x29,#-0x20]`（= 空串），
//                                     再 `0x1172214 b 0x1172264` 把空串交给面板 ⇒
//                                     「+0xd0 空 ⇒ 技能描述那一格空白」是引擎自己的形状。
constexpr uintptr_t kPanelRowCachedIdOffset = 0x10;
constexpr uintptr_t kPanelRecordOffset = 0x8;
constexpr uintptr_t kPanelRecordIdOffset = 0xc4;
constexpr uintptr_t kPanelRecordAbilityOffset = 0xd0;

// 入口头 6 条 = `sub sp,sp,#0xe0` / `stp x29,x30,[sp,#0x90]` / `str x25,[sp,#0xa0]` /
// `stp x24,x23,[sp,#0xb0]` / `stp x22,x21,[sp,#0xc0]` / `stp x20,x19,[sp,#0xd0]`：全是整
// 寄存器、**没有 SIMD 预索引写**（那种序言真机崩过两次）⇒ 蹦床重定位是安全的。
constexpr std::array<uint32_t, 6> kPanelSignature{
    0xd10383ff, 0xa9097bfd, 0xf90053f9, 0xa90b5ff8, 0xa90c57f6, 0xa90d4ff4};
// 探针要复用的那四次取数，**指令本身**也得在原位（偏移从入口起算）：对不上就说明这一处
// 不是我们取证的那个入口，解引用就成了猜。
constexpr std::array<std::pair<uintptr_t, uint32_t>, 4> kPanelShapeWords{
    std::pair<uintptr_t, uint32_t>{0x30, 0xb9401009},  // ldr w9,[x0,#0x10]
    std::pair<uintptr_t, uint32_t>{0x34, 0xa9402013},  // ldp x19,x8,[x0]
    std::pair<uintptr_t, uint32_t>{0x40, 0xb940c509},  // ldr w9,[x8,#0xc4]
    std::pair<uintptr_t, uint32_t>{0x68, 0xf9406916}}; // ldr x22,[x8,#0xd0]

struct PanelSnapshot {
    uintptr_t record = 0;
    uintptr_t ability = 0;
    int row_cached_id = -1;
    int record_id = -1;
    bool ability_read = false;
    char missing[64] = {};

    void MarkMissing(const char *what) {
        if (missing[0] != '\0') return;
        std::snprintf(missing, sizeof(missing), "%s", what);
    }
};

PanelSnapshot ReadDetailPanel(void *row) {
    PanelSnapshot snap;
    const uintptr_t row_address = reinterpret_cast<uintptr_t>(row);
    if (!ReadInt32At(row_address + kPanelRowCachedIdOffset, snap.row_cached_id)) {
        snap.MarkMissing("面板那一行 +0x10");
    }
    uintptr_t record = 0;
    if (!ReadPointerAt(row_address + kPanelRecordOffset, record)) {
        snap.MarkMissing("面板那一行 +0x8 的记录指针");
        return snap;
    }
    snap.record = record;
    if (!ReadInt32At(record + kPanelRecordIdOffset, snap.record_id)) {
        snap.MarkMissing("记录 +0xc4 那一号");
    }
    uintptr_t ability = 0;
    if (!ReadPointerAt(record + kPanelRecordAbilityOffset, ability)) {
        snap.MarkMissing("记录 +0xd0 那颗指针");
    } else {
        snap.ability = ability;
        snap.ability_read = true;
    }
    return snap;
}

// 打卡片的口径：**一号只打第一次**。"+0xd0 空不空"对同一号是稳定的（名册那一份不会变），
// 面板每刷新一次就重打一行，只会把日志刷爆、不会多告诉我们任何事。表 64 号足够盖过
// 官方那 27 号 + 我们的 100..106；满了之后的新号并进最后那行汇总里报个数。
constexpr int kPanelTrackIds = 64;

enum class PanelNote { kFirst, kRepeat, kOverflow };

std::atomic<int> g_panel_overflow{0};

PanelNote NotePanelId(int id) {
    static std::mutex mutex;
    static std::array<int, kPanelTrackIds> seen{};
    static int used = 0;
    std::lock_guard lock(mutex);
    for (int i = 0; i < used; ++i) {
        if (seen[i] == id) return PanelNote::kRepeat;
    }
    if (used >= kPanelTrackIds) return PanelNote::kOverflow;
    seen[used++] = id;
    return PanelNote::kFirst;
}

// ── 缺陷 b 的只读探针：文案分派器进的是什么、出的是什么 ─────────────────────────
//
// 每一号的技能描述都要经过 `0x13E0C04(skill_id, flag)` 这一层（三条臂逐条钉进
// tests/verify_profile.py，机制写在 `game/GameProfile.hpp` 那一条字段注释上）。这一层往下
// 我们一个字节都不改：把**进来的那一串**抄下来，让原函数照常跑，再把**它交回的那一串**抄下来。
// 两种读数要的是两种修法，而这一行是唯一能分清它们的东西 ——
//   进来就是空串 ⇒ 名册里 `skill.id` 留空，`0x13e0d6c` 那条臂必然写空返回（我们的
//     98/102/103/104/106 属于这一类，修法只有需求方给句子）；
//   进来的是官方那批名字却仍出去空 ⇒ 看 flag：`0x13e0c94` 那三条要求 `flag==0`。
constexpr std::array<uint32_t, 4> kSkillTextSignature{
    0xa9bd7bfd, 0xa90157f6, 0xa9024ff4, 0x910003fd};
// 那两个活输入与返回缓冲的**指令本身**（偏移从入口起算）也得在原位：对不上就说明这一段
// 不是取证的那个入口，那时连"解引用 x0"都成了猜。
// ⚠️ 这里每一格写的都是**数值指令字**（`ReadInstructionWordAt` 按小端取出来的那个 uint32，
// 也就是反汇编打印出来的那串），不是文件里的字节序。r36 在这一格踩过：`mov x19,x8` 的数值字
// 是 `0xaa0803f3`，当时抄成了字节序 `0xf30308aa` ⇒ 真机那一条臂永远"对不上" ⇒ **整个文案探针
// 一个字节都没装**，而它报的那一行只打印第 0 条（`第一条 = a9bd7bfd`，那条其实是对的），
// 于是把一次装机白白花掉了。`tests/verify_profile.py` 那边按**字节**钉，同一个数从两头写，
// 所以那份 PASS 挡不住这一处。
constexpr std::array<std::pair<uintptr_t, uint32_t>, 3> kSkillTextShapeWords{
    std::pair<uintptr_t, uint32_t>{0x18, 0x2a0103f5},   // mov w21,w1  ⇒ w1 是那个标志
    std::pair<uintptr_t, uint32_t>{0x1c, 0xaa0003f4},   // mov x20,x0  ⇒ x0 是那一串 skill_id
    std::pair<uintptr_t, uint32_t>{0x2c, 0xaa0803f3}};  // mov x19,x8  ⇒ x8 是隐藏返回缓冲
// 「flag 必须为 0」与「空串直接写进返回缓冲」那两条臂也在原位 —— 探针那一行的判据就建在
// 这两条上，它们变了，读数的解释就得跟着重算。
constexpr std::array<std::pair<uintptr_t, uint32_t>, 2> kSkillTextArmWords{
    std::pair<uintptr_t, uint32_t>{0x90, 0x710002bf},    // cmp w21,#0
    std::pair<uintptr_t, uint32_t>{0x168, 0x7900027f}};  // strh wzr,[x19]

bool ReadByteAt(uintptr_t address, uint8_t &out) {
    out = 0;
    if (address == 0 || !mem::ProcMaps::IsReadable(address, sizeof(uint8_t))) return false;
    out = *reinterpret_cast<const volatile uint8_t *>(address);
    return true;
}

bool ReadLongAt(uintptr_t address, int64_t &out) {
    out = 0;
    if (address == 0 || !mem::ProcMaps::IsReadable(address, sizeof(int64_t))) return false;
    out = static_cast<int64_t>(*reinterpret_cast<const volatile int64_t *>(address));
    return true;
}

// 读引擎内存里一个 libc++ `std::string`：短串（首字节最低位为 0）长度 = 首字节>>1、
// 数据就在 +1；长串（最低位为 1）长度在 +8、数据指针在 +0x10。逐字节先过 `IsReadable`，
// 任一字节读不到就整体作废（返回 false）—— 半截的文案比不打更容易骗人。
bool ReadEngineStringAt(uintptr_t address, std::string &out) {
    out.clear();
    uint8_t tag = 0;
    if (!ReadByteAt(address, tag)) return false;
    uintptr_t data = 0;
    size_t length = 0;
    if ((tag & 1) != 0) {
        int64_t size = 0;
        if (!ReadLongAt(address + sizeof(uintptr_t), size) || size < 0) return false;
        length = static_cast<size_t>(size);
        if (length == 0) return true;
        if (!ReadPointerAt(address + 2 * sizeof(uintptr_t), data)) return false;
    } else {
        length = tag >> 1;
        data = address + 1;
    }
    constexpr size_t kKeep = 56;
    const bool clipped = length > kKeep;
    if (clipped) length = kKeep;
    out.reserve(length + 1);
    for (size_t i = 0; i < length; ++i) {
        uint8_t byte = 0;
        if (!ReadByteAt(data + i, byte)) return false;
        out.push_back(static_cast<char>(byte));
    }
    if (clipped) out += "…";
    return true;
}

// 日志一行只放得下一句话：官方那批描述里带换行与 `%@`，控制字符原样打出来会把一条记录
// 拆成好几行，之后数行数就数错了。这里把 `\n`/`\r` 写成可见的两个字符，其余控制字符换成
// 空格；截断处退回 UTF-8 边界再补省略号（把一个汉字切半个字节塞进日志，读的人只会看到乱码）。
std::string ToOneLine(std::string_view text) {
    constexpr size_t kKeep = 56;
    std::string out;
    size_t i = 0;
    for (; i < text.size() && out.size() < kKeep; ++i) {
        const char c = text[i];
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (static_cast<unsigned char>(c) < 0x20) out += ' ';
        else out += c;
    }
    if (i < text.size()) {
        while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) {
            out.pop_back();
        }
        out += "…";
    }
    return out;
}

// 这一层全库 28 条来路（19 个函数），面板每刷新一次就把当前那一号重问一遍 ⇒ 重复的行
// 不会多告诉我们任何事，只会把日志刷爆。打卡片的口径：**同一 (进来的串, flag, 调用者偏移)
// 只打第一次**；表满 24 格之后新的组合不静默丢弃 —— 计数照走，每一行末尾报出已抑制几种。
constexpr size_t kSkillTextNoteLimit = 24;
std::atomic<uint64_t> g_skill_text_calls{0};
std::atomic<uint64_t> g_skill_text_suppressed{0};

bool NoteSkillTextCase(const std::string &key) {
    static std::mutex mutex;
    static std::vector<std::string> seen;
    std::lock_guard lock(mutex);
    for (const std::string &existing : seen) {
        if (existing == key) return false;
    }
    if (seen.size() >= kSkillTextNoteLimit) {
        g_skill_text_suppressed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    seen.push_back(key);
    return true;
}

// ── 缺陷 b 的**修法**：描述那一格的文案覆盖 ─────────────────────────────────
//
// 下面每一格都是从 `D:/arc-work/re/libcocos2dcpp.so`（7.0.1f，sha 143e1c8b…）当场重算的，
// 不是抄笔记 —— 函数入口 `0xB67398`，形状 `void f(void *this)`（`0xb673c8 mov x19,x0`）。
// 它就是把选人页那一片面板装配出来的那一个函数，三格都在它体内取：
//   `[this+0x310]` = 当前选中那一号的名册记录（`0xb673e0 ldr x8,[x19,#0x310]`；
//                    与格子探针读的 `kCurrentPartnerOffset` 是同一格），
//   `[record+0xc]` = 那一号的 id（`0xb673e4 ldr w8,[x8,#0xc]`，同 `kCharacterIdOffset`），
//   `[record+0xd0]` = 那颗能力对象（`0xb676dc ldr x24,[x8,#0xd0]`，同卡片探针那一格），
//   `[this+0x508]` = 屏幕上写描述的那一个 `ui::Text` 节点。
// 三条臂**都以同一个动作收尾** —— 把要显示的串交给非虚函数 `0x16F6E90`，第一个参就是 `[this+0x508]`：
//   · 能力对象为空（`0xb67878 cbnz x24` 掉下来）⇒ `0xb6787c..0xb67890` 在栈上当场造一个
//     SSO 串（`5285a048 mov w8,#0x2d02` + `781a03a8 sturh` ⇒ tag=0x02、数据 0x2d = 一个短横 `-`）
//     写进那一格 ⇒ 需求方看到的"没有描述"里，**带短横的这一种**；
//   · 能力对象在（`0xb67730 cbz x24,#0xb6787c` 没跳走）⇒ `0xb678ac..0xb678cc` 先调
//     `[vtable+0x50]`（= `0x145ecd4` → 文案分派器 `0x13E0C04`），把它交回的那串写进去；
//     分派器给空串就是**空白**，这一种与短横那一种修法不同 —— 而只有这一层分得清。
//   官方那批有句子的号走的都是第二条臂；我们的号之所以一条都没有，就是第一条：
//   名册里 `skill.id` 要么空、要么不在分派器写死的那 99 把键里 ⇒ 分派表给 NULL ⇒ `+0xd0` 是 0。
//
// ⇒ 修的地方只能是这一个函数，而且只能是**事后覆盖**：分派器那 99 把键是写死在臂体里的，
//   在那里加键等于改官方那 27 号的文案。所以先让引擎照原样写完（官方一个字不碰），
//   只有这一号在我们自己的表里有句子（`CustomPartners::SkillTextFor`）才把**同一格**重写成那句真话。
//   走的还是引擎自己那条 `0x16F6E90`（`SettingsPage.cpp` 的 `UiTextSetString`，真机确认可见），
//   不是虚槽 `+0x560` —— 那个是取 bool 的开关，2026-10-16"日志全对、屏幕上没有"踩的就是它。
constexpr std::array<uint32_t, 4> kSkillDescSignature{
    0xd10683ff, 0xfd0093ea, 0x6d1323e9, 0xa9147bfd};
// 两条臂的**指令本身**（偏移从入口起算，地址 = 入口 + 偏移）：覆盖要解引用 `[this+0x508]`
// 并把节点交给 `0x16F6E90`，这两件事的依据就是这四条在原位 —— 对不上就说明这一版
// 那一格根本不是 `ui::Text`，那时连"往哪写"都是猜，所以一个字节都不动。
constexpr std::array<std::pair<uintptr_t, uint32_t>, 4> kSkillDescArmWords{
    std::pair<uintptr_t, uint32_t>{0x4E4, 0xf9428660},  // 0xb6787c ldr x0,[x19,#0x508]
    std::pair<uintptr_t, uint32_t>{0x4E8, 0x5285a048},  // 0xb67880 mov w8,#0x2d02（那个 "-"）
    std::pair<uintptr_t, uint32_t>{0x514, 0xf9400308},  // 0xb678ac ldr x8,[x24]（能力对象虚表）
    std::pair<uintptr_t, uint32_t>{0x520, 0xf9402909}}; // 0xb678b8 ldr x9,[x8,#0x50]（问文案那一槽）
constexpr uintptr_t kAbilitySkillIdOffset = 0x20;
// 屏幕上那一格（`0xb6787c ldr x0,[x19,#0x508]` 之后直接进 `0x16F6E90` 的那个 `ui::Text`）。
constexpr uintptr_t kDescLabelOffset = 0x508;
// 判「面板对象还在不在」时一次要读穿的最大跨度（`+0x508` 那一格再往后一个指针）。
constexpr size_t kPanelValidateSize = 0x520;
// （这里原来是一颗 `kOurPartnerIdFloor = 100` 的号段门。它把**我们自己的 98**（大肥鱼）
// 一起挡在覆盖外面 —— 名册里 98 是追加的那八条之一，句子也在表里，屏幕上却永远是短横。
// 现在按"是不是我们内嵌的那几条"来挡（`CustomPartners::IsOurId`，与抬构造返回值、注解锁
// 名单同一份判据），官方那 99 号仍然一个字都不碰。）

// 这一层每换一次选中、每改一次口径都会重跑一遍 ⇒ 重复行不多告诉我们任何事。
// 口径与卡片探针一致：同一 (id, 能力对象在不在, 有没有真的写上, 写前那一格是什么) **只打第一次**；
// 表满之后不静默丢弃 —— 计数照走，每行末尾报出已抑制几种。
// （上限从 16 抬到 40：r41 起 key 里多了一格"写前是什么"，而我们要看的恰恰是
//  「下一次进来时写前变没变」—— 那是**新的组合**，不该被旧组合把表挤满。）
constexpr size_t kDescNoteLimit = 40;
std::atomic<uint64_t> g_desc_override_notes{0};
std::atomic<uint64_t> g_desc_override_suppressed{0};

bool NoteDescCase(const std::string &key) {
    static std::mutex mutex;
    static std::vector<std::string> seen;
    std::lock_guard lock(mutex);
    for (const std::string &existing : seen) {
        if (existing == key) return false;
    }
    if (seen.size() >= kDescNoteLimit) {
        g_desc_override_suppressed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    seen.push_back(key);
    return true;
}

// 语言锁在格子点击那一处的读数。判据本体在 `CustomPartners`（与解锁名单那一处同一个函数），
// 这里只把**那一刻**引擎的语言抄出来。
//
// 为什么放行的那一半也要打：r39 之前我们只打"拦下"，于是「锁没生效」有两种完全不同的形状
// —— ① 引擎那颗语言字段切完语言根本没变（读到的还是开机那一份）② 它变了、只是这一号没被
// 判成锁 —— 两种在日志上都表现为"一行都没有"。现在放行也打一行，同一个组合只打第一次，
// 一次测试就能把两者分开。
std::atomic<uint64_t> g_language_tap_hits{0};

void NoteLanguageTap(int id, bool vetoed) {
    constexpr size_t kLanguageTapNoteLimit = 12;
    static std::mutex mutex;
    static std::vector<std::string> seen;
    const uint64_t total = g_language_tap_hits.fetch_add(1, std::memory_order_relaxed) + 1;
    const std::string snapshot = CustomPartners::Instance().LanguageLockSnapshot(id);
    std::string key = std::to_string(id);
    key += '|';
    key += snapshot;
    key += vetoed ? "|veto" : "|pass";
    std::lock_guard lock(mutex);
    for (const std::string &known : seen) {
        if (known == key) return;
    }
    if (seen.size() >= kLanguageTapNoteLimit) return;
    seen.push_back(key);
    ARC_LOGI("语言锁·点击读数：点了 id=%d，%s ⇒ %s｜ 本进程这一处累计 %llu 次（同一组合只打第一次）",
             id, snapshot.c_str(),
             vetoed ? "拦下（这一次不派发，引擎不改当前选中，选中与那一格都停在原地）"
                    : "放行（语言对得上，或这一号没有语言要求）",
             static_cast<unsigned long long>(total));
}

// 「已经选中了、语言却被切走」那一格：锁在点击这一处只能拦**新的**点击，拦不住"先在英文下
// 选中、再切语言"这条老路。这里不做任何事（不动引擎的选中、不拦开局），只把现场抄一行 ——
// 它要是从来没出现过，就说明这条路没被走到；要出现了，下一轮再决定怎么处理。
void NoteSelectedButLocked(int id) {
    static std::atomic<bool> reported{false};
    if (reported.exchange(true, std::memory_order_relaxed)) return;
    ARC_LOGI("语言锁·已选中却对不上：当前选中 id=%d，%s ⇒ 锁在点击这一处拦不到它"
             "（它是在语言还匹配的时候选中的）｜ 本进程只打这一行",
             id, CustomPartners::Instance().LanguageLockSnapshot(id).c_str());
}

// 门这边最近一次「选中了谁」的读数（只有选中通知与服务端那两条路会写它）。探针那一行与它
// **不是一回事** —— 这一格只是把两行日志对到同一次点击上，所以标注成「门看到的」，
// 不是「引擎说现在是几号」。
std::atomic<int> g_last_observed_id{-1};

// 最近一次见过的选人页面板对象（`+0x310` 当前选中记录、`+0x448` 观察者 holder、
// `+0x508` 描述那一格）。切语言那一刻引擎不重建这个页面（r42 真机：切完中文之后
// `0xB67398` 一次都没再响），所以那一刻只能靠上一次留下的指针去收尾；指针还在不在由
// `KickOnLanguageChange` 里那几道判据说了算。
std::atomic<uintptr_t> g_last_partner_panel{0};

} // namespace

PartnerGate &PartnerGate::Instance() {
    static PartnerGate feature;
    return feature;
}

PartnerGate::PartnerGate() : Feature("PartnerGate") {}

void PartnerGate::Install(const cfg::GameProfile &profile) {
    if (installed_) return;
    if (!enabled_) {
        installed_ = true;
        ARC_LOGI("角色门：开关关闭，自动播放只跟随练习面板");
        return;
    }

    const bool ok = NetworkManager::Instance().RegisterHandler(
        Name(), cfg::partners::kHandlerPriorityPartnerGate, HandleNetworkRequest);
    installed_ = ok;
    ARC_LOGI("角色门：处理器登记 %s；目标角色 id=%d",
             ok ? "OK" : "FAILED", target_id_);
    // 切语言那一刻的唯一入口（见 `KickOnLanguageChange`）。
    CustomPartners::Instance().SetLanguageChangeObserver(&PartnerGate::KickOnLanguageChange);
    InstallSelectNotifyHook(profile);
    InstallCellTapProbe(profile);
    InstallDetailPanelProbe(profile);
    InstallSkillTextProbe(profile);
    InstallSkillDescOverride(profile);
    InstallSetCurrentCheck(profile);
    InstallRegionDialogCheck(profile);
}

void PartnerGate::InstallSelectNotifyHook(const cfg::GameProfile &profile) {
    if (!allow_select_notify_) {
        ARC_LOGI("角色门：allow_select_notify=false ⇒ 离线那条不挂钩，只跟服务端通道");
        return;
    }
    if (profile.partners.partner_select_notify == 0 ||
        profile.partners.partner_select_record_lr == 0) {
        ARC_LOGI("角色门：这一版没取到「离线选中通知」那两格 ⇒ 不挂钩（自动播放仍只跟"
                 "服务端那条通道；离线选角色不会有反应）");
        return;
    }

    auto &hook_manager = HookManager::Instance();
    if (!hook_manager.EnsureReady()) {
        ARC_LOGW("角色门：钩子层没就绪 ⇒ 离线那条不装");
        return;
    }
    const uintptr_t entry =
        hook_manager.GetLibBase() + profile.partners.partner_select_notify;
    std::array<uint32_t, kSelectNotifySignature.size()> live{};
    bool code_ok = true;
    for (size_t i = 0; i < live.size(); ++i) {
        code_ok = ReadInstructionWordAt(entry + i * sizeof(uint32_t), live[i]) &&
                  live[i] == kSelectNotifySignature[i] && code_ok;
    }
    if (!code_ok) {
        ARC_LOGW("角色门：选中通知入口 模块+0x%x 的头 6 条 = %08x %08x %08x %08x %08x %08x ｜ "
                 "期望 %08x %08x %08x %08x %08x %08x ⇒ 对不上（内存里跑的不是取证那个入口）"
                 "⇒ 一个字节都不动，自动播放只跟服务端那条通道",
                 static_cast<unsigned>(profile.partners.partner_select_notify),
                 live[0], live[1], live[2], live[3], live[4], live[5],
                 kSelectNotifySignature[0], kSelectNotifySignature[1],
                 kSelectNotifySignature[2], kSelectNotifySignature[3],
                 kSelectNotifySignature[4], kSelectNotifySignature[5]);
        return;
    }

    // 空签名 + 按偏移定位：入口指纹已经在上面逐条核过了，这里再让 HookManager 拿这 24 字节
    // 去全库扫一遍只会多一种"匹配到别处"的失败模式（解锁名单那格用的是同一个做法）。
    static constexpr std::array<uint8_t, 16> kNoSignature{};
    uintptr_t target = 0;
    auto registration = hook_manager.RegisterInlineHook(
        target, profile.partners.partner_select_notify,
        std::span<const uint8_t>(kNoSignature), HandleSelectNotify, "partner select notify",
        /*allow_offset_if_sig_empty=*/true);
    if (!registration || !hook_manager.CommitInlineHook(registration)) {
        ARC_LOGW("角色门：入口指纹对得上但钩子挂不上 ⇒ 离线选角色不动自动播放（其余照旧）");
        return;
    }
    g_select_record_lr.store(profile.partners.partner_select_record_lr,
                             std::memory_order_release);
    ARC_LOGI("角色门：离线选中通知已挂在 模块+0x%x（头 6 条逐条核过）；只对 x30=模块+0x%x 那一次"
             "动手 ⇒ 目标角色 %d 被选中就开自动播放，选中别的就关回去",
             static_cast<unsigned>(profile.partners.partner_select_notify),
             static_cast<unsigned>(profile.partners.partner_select_record_lr), target_id_);
}

// 缺陷 a 的探针。装法与上面那条选中通知一模一样（逐条核入口 + 空签名按偏移定位），差别只在
// 这一处**什么都不判、什么都不改**：它的产出只有一行日志，而那一行是这一版唯一能分清
// 「这一格没派发」和「派发了但引擎没改成选中」的东西。
void PartnerGate::InstallCellTapProbe(const cfg::GameProfile &profile) {
    if (!probe_cell_tap_) {
        ARC_LOGI("选人格探针：probe_cell_tap=false ⇒ 不挂钩（缺陷 a 只能从别处取证）");
        return;
    }
    if (profile.partners.partner_cell_tap == 0) {
        ARC_LOGI("选人格探针：这一版没取到「格子被点下去」那个入口 ⇒ 不挂钩（其余照旧）");
        return;
    }

    auto &hook_manager = HookManager::Instance();
    if (!hook_manager.EnsureReady()) {
        ARC_LOGW("选人格探针：钩子层没就绪 ⇒ 不装");
        return;
    }
    const uintptr_t entry = hook_manager.GetLibBase() + profile.partners.partner_cell_tap;
    uint32_t word = 0;
    bool code_ok = true;
    for (size_t i = 0; i < kCellTapSignature.size(); ++i) {
        code_ok = ReadInstructionWordAt(entry + i * sizeof(uint32_t), word) &&
                  word == kCellTapSignature[i] && code_ok;
    }
    // 入口对上了还不够：探针要解引用 x0/x1，那三格取指针的指令必须也在原位。
    for (const auto &[at, want] : kCellTapShapeWords) {
        code_ok = ReadInstructionWordAt(entry + at, word) && word == want && code_ok;
    }
    if (!code_ok) {
        ReadInstructionWordAt(entry, word);
        ARC_LOGW("选人格探针：入口 模块+0x%x 的头几条对不上（第一条 = %08x）⇒ 一个字节都不动，"
                 "缺陷 a 改从别处取证",
                 static_cast<unsigned>(profile.partners.partner_cell_tap), word);
        return;
    }

    static constexpr std::array<uint8_t, 16> kNoSignature{};
    uintptr_t target = 0;
    auto registration = hook_manager.RegisterInlineHook(
        target, profile.partners.partner_cell_tap, std::span<const uint8_t>(kNoSignature),
        HandleCellTap, "partner cell tap", /*allow_offset_if_sig_empty=*/true);
    if (!registration || !hook_manager.CommitInlineHook(registration)) {
        ARC_LOGW("选人格探针：入口对上了但钩子挂不上 ⇒ 这一格没有现场读数（其余照旧）");
        return;
    }
    ARC_LOGI("选人格探针：已挂在 模块+0x%x（头 6 条 + 取指针那 3 条逐条核过）⇒ 只抄「点了哪一格"
             "」和「引擎改没改当前选中」，不参与派发",
             static_cast<unsigned>(profile.partners.partner_cell_tap));
}

// 缺陷 c 的探针。装法与上面那条格子探针一模一样（逐条核入口 + 核那四次取数的指令本身 +
// 空签名按偏移定位），这一处同样**什么都不判、什么都不改**：产出只有一行读数。
// ⚠️ r35 把它当成"选人页详情面板"装的，r36 复算证明 `0x1171F04` 属于**结算界面**那条
// 碎片/等级带（调用方 `0x7aeff8` 在 `0x7ae7a0` 体内，literals 是 `fragment_label` /
// `level_value` / `result_stats_bg_easy.png`）⇒ 缺陷 b 改由下面的文案探针取证，这一处留着
// 专门答"结算那一段走到没走到"：r35 真机它一行都没打，而他报的是打完一首歌结算卡住。
void PartnerGate::InstallDetailPanelProbe(const cfg::GameProfile &profile) {
    if (!probe_detail_panel_) {
        ARC_LOGI("详情面板探针：probe_detail_panel=false ⇒ 不挂钩（缺陷 c 少一条负证据）");
        return;
    }
    if (profile.partners.partner_detail_panel == 0) {
        ARC_LOGI("详情面板探针：这一版没取到「结算碎片/等级带」那个入口 ⇒ 不挂钩（其余照旧）");
        return;
    }

    auto &hook_manager = HookManager::Instance();
    if (!hook_manager.EnsureReady()) {
        ARC_LOGW("详情面板探针：钩子层没就绪 ⇒ 不装");
        return;
    }
    const uintptr_t entry = hook_manager.GetLibBase() + profile.partners.partner_detail_panel;
    uint32_t word = 0;
    bool code_ok = true;
    for (size_t i = 0; i < kPanelSignature.size(); ++i) {
        code_ok = ReadInstructionWordAt(entry + i * sizeof(uint32_t), word) &&
                  word == kPanelSignature[i] && code_ok;
    }
    // 入口对上了还不够：探针要替引擎解三次引用，那四条取数指令必须也在原位。
    for (const auto &[at, want] : kPanelShapeWords) {
        code_ok = ReadInstructionWordAt(entry + at, word) && word == want && code_ok;
    }
    if (!code_ok) {
        ReadInstructionWordAt(entry, word);
        ARC_LOGW("详情面板探针：入口 模块+0x%x 的头几条对不上（第一条 = %08x）⇒ 一个字节都不动，"
                 "缺陷 c 少这一条负证据",
                 static_cast<unsigned>(profile.partners.partner_detail_panel), word);
        return;
    }

    static constexpr std::array<uint8_t, 16> kNoSignature{};
    uintptr_t target = 0;
    auto registration = hook_manager.RegisterInlineHook(
        target, profile.partners.partner_detail_panel, std::span<const uint8_t>(kNoSignature),
        HandleDetailPanel, "partner detail panel", /*allow_offset_if_sig_empty=*/true);
    if (!registration || !hook_manager.CommitInlineHook(registration)) {
        ARC_LOGW("详情面板探针：入口对上了但钩子挂不上 ⇒ 结算那一段没有现场读数（其余照旧）");
        return;
    }
    ARC_LOGI("详情面板探针：已挂在 模块+0x%x（头 6 条 + 那四次取数逐条核过）⇒ 这一处是**结算界面**"
             "那条碎片/等级带，只抄「走到没走到」与「记录 +0xd0 那颗能力对象在不在」",
             static_cast<unsigned>(profile.partners.partner_detail_panel));
}

// 缺陷 b 的探针：技能文案那一层。装法与上面两条一模一样（逐条核入口 + 核那三条取数指令
// 本身 + 空签名按偏移定位），差别只在**这一处要收回返回值**：引擎用它那隐藏的返回缓冲交回
// 造好的那串，我们让原函数照常跑、把那串原封不动再交回去，只在中间抄一行。
void PartnerGate::InstallSkillTextProbe(const cfg::GameProfile &profile) {
    if (!probe_skill_text_) {
        ARC_LOGI("技能文案探针：probe_skill_text=false ⇒ 不挂钩（缺陷 b 只能从名册那一侧取证）");
        return;
    }
    if (profile.partners.partner_skill_text == 0) {
        ARC_LOGI("技能文案探针：这一版没取到「文案分派器」那个入口 ⇒ 不挂钩（其余照旧）");
        return;
    }

    auto &hook_manager = HookManager::Instance();
    if (!hook_manager.EnsureReady()) {
        ARC_LOGW("技能文案探针：钩子层没就绪 ⇒ 不装");
        return;
    }
    const uintptr_t entry = hook_manager.GetLibBase() + profile.partners.partner_skill_text;
    // 入口对上了还不够：探针要替引擎解引用 x0，那三条"把两个活输入与返回缓冲各存一份"
    // 的指令必须也在原位；两条判据臂同理（它们不在，读数的解释就得重算）。
    char mismatch[128] = {};
    bool code_ok = CheckEngineWords(entry, kSkillTextSignature, kSkillTextShapeWords, mismatch,
                                    sizeof(mismatch));
    if (code_ok) {
        code_ok = CheckEngineWords(entry, std::span<const uint32_t>{}, kSkillTextArmWords,
                                   mismatch, sizeof(mismatch));
    }
    if (!code_ok) {
        ARC_LOGW("技能文案探针：%s ⇒ 一个字节都不动，缺陷 b 只能从名册那一侧取证", mismatch);
        return;
    }

    static constexpr std::array<uint8_t, 16> kSkillTextNoSignature{};
    uintptr_t target = 0;
    auto registration = hook_manager.RegisterInlineHook(
        target, profile.partners.partner_skill_text,
        std::span<const uint8_t>(kSkillTextNoSignature), HandleSkillText, "partner skill text",
        /*allow_offset_if_sig_empty=*/true);
    if (!registration || !hook_manager.CommitInlineHook(registration)) {
        ARC_LOGW("技能文案探针：入口对上了但钩子挂不上 ⇒ 这一层没有现场读数（其余照旧）");
        return;
    }
    ARC_LOGI("技能文案探针：已挂在 模块+0x%x（头 4 条 + 那三条取数 + 两条判据臂逐条核过）⇒ "
             "只抄「进来那一串 skill_id / flag」与「出去那一串」，返回值原样交回",
             static_cast<unsigned>(profile.partners.partner_skill_text));
}

// 缺陷 b 的**修法**（与上面那条只读的探针是两层，各挂各的）：装配描述那一格的函数跑完之后，
// 把「我们表里有句子的号」那一格重写成那句真话。装法照旧（逐条核入口 + 核那四条臂体指令，
// 空签名按偏移定位），差别只在两处：① 这是**写**，不是抄；② 它只在 `CALL_ORIG` 之后动，
// 引擎自己那三条形同往常 —— 官方那批号从这里出去的句子我们不改一个字。
void PartnerGate::InstallSkillDescOverride(const cfg::GameProfile &profile) {
    if (!allow_skill_text_override_) {
        ARC_LOGI("技能描述覆盖：allow_skill_text_override=false ⇒ 那一格不挂钩"
                 "（我们的号继续显示引擎自己写的短横/空白）");
        return;
    }
    if (profile.partners.partner_desc_ui == 0) {
        ARC_LOGI("技能描述覆盖：这一版没取到「描述那一格」的装配函数 ⇒ 不挂钩（其余照旧）");
        return;
    }

    auto &hook_manager = HookManager::Instance();
    if (!hook_manager.EnsureReady()) {
        ARC_LOGW("技能描述覆盖：钩子层没就绪 ⇒ 不装");
        return;
    }
    const uintptr_t entry = hook_manager.GetLibBase() + profile.partners.partner_desc_ui;
    // 入口这一格有两种"能用"：① 内存里就是文件那四条序言（引擎自己那份活着）；
    // ② 序言不在，但那一格是**底座的跳转桩** ⇒ 函数还是这个函数，只是被改道了，
    //    我们照样能盖住桩头，`CALL_ORIG` 顺着身子进底座那份实现（见 `DescribeEntryStub`）。
    // 两种都要再过一道"那两条臂的 4 条指令还在原位"：覆盖写的是 `[ui+0x508]` 那个
    // `ui::Text`，这四条不在，"那一格是 ui::Text"这个前提就没了，宁可不写。
    char mismatch[192] = {};
    bool code_ok =
        CheckEngineWords(entry, kSkillDescSignature, kSkillDescArmWords, mismatch, sizeof(mismatch));
    char stub_note[192] = {};
    bool via_stub = false;
    if (!code_ok && DescribeEntryStub(entry, stub_note, sizeof(stub_note))) {
        via_stub = true;
        code_ok = CheckEngineWords(entry, std::span<const uint32_t>{}, kSkillDescArmWords,
                                   mismatch, sizeof(mismatch));
        ARC_LOGI("技能描述覆盖：入口 0x%lx 的序言被上一代钩子改道（%s）⇒ 按「改道了的那个函数」挂；"
                 "臂体那 4 条%s",
                 static_cast<unsigned long>(entry), stub_note,
                 code_ok ? "仍在原位，照挂" : "也不在了 ⇒ 不挂");
        if (!code_ok) {
            ARC_LOGW("技能描述覆盖：%s ⇒ 一个字节都不动，我们的号继续显示那一格现在的样子",
                     mismatch);
            return;
        }
    }
    if (!code_ok) {
        ARC_LOGW("技能描述覆盖：%s ⇒ 一个字节都不动，我们的号继续显示引擎自己写的那个短横",
                 mismatch);
        return;
    }

    static constexpr std::array<uint8_t, 16> kSkillDescNoSignature{};
    uintptr_t target = 0;
    auto registration = hook_manager.RegisterInlineHook(
        target, profile.partners.partner_desc_ui, std::span<const uint8_t>(kSkillDescNoSignature),
        HandleSkillDescUi, "partner skill desc", /*allow_offset_if_sig_empty=*/true);
    if (!registration || !hook_manager.CommitInlineHook(registration)) {
        ARC_LOGW("技能描述覆盖：入口对上了但钩子挂不上 ⇒ 我们的号继续是短横（其余照旧）");
        return;
    }
    ARC_LOGI("技能描述覆盖：已挂在 模块+0x%x（入口=0x%lx，%s，两条臂的 4 条指令逐条核过）⇒ "
             "它写完之后再覆盖，只有我们表里那几号会被改写，官方那批一个字不碰",
             static_cast<unsigned>(profile.partners.partner_desc_ui),
             static_cast<unsigned long>(entry),
             via_stub ? "序言被底座改道，CALL_ORIG 进的是底座那份" : "序言=文件原样");
}

// 语言锁收尾要调的那个记录点：这里**只核指纹、只记地址**，一个字节都不改、也不挂钩。
// 核不过就不记 ⇒ 之后 `MaybeKickLanguageLockedSelection` 看到 `set_current_va_==0` 直接返回，
// 行为与这一版之前逐字节一致（选中照旧停在被锁的那一号上）。
void PartnerGate::InstallSetCurrentCheck(const cfg::GameProfile &profile) {
    set_current_va_ = 0;
    if (!allow_language_lock_kick_) {
        ARC_LOGI("语言锁收尾：allow_language_lock_kick=false ⇒ 语言切完后选中照旧停在被锁的号上");
        return;
    }
    if (profile.partners.partner_set_current == 0) {
        ARC_LOGI("语言锁收尾：这一版没取到「换当前选中」那个记录点 ⇒ 不切选中（其余照旧）");
        return;
    }
    auto &hook_manager = HookManager::Instance();
    if (!hook_manager.EnsureReady()) {
        ARC_LOGW("语言锁收尾：钩子层没就绪 ⇒ 不切选中");
        return;
    }
    const uintptr_t entry = hook_manager.GetLibBase() + profile.partners.partner_set_current;
    std::array<uint32_t, kSetCurrentSignature.size()> live{};
    bool code_ok = true;
    for (size_t i = 0; i < live.size(); ++i) {
        code_ok = ReadInstructionWordAt(entry + i * sizeof(uint32_t), live[i]) &&
                  live[i] == kSetCurrentSignature[i] && code_ok;
    }
    if (!code_ok) {
        ARC_LOGW("语言锁收尾：记录点 模块+0x%x 的头 6 条 = %08x %08x %08x %08x %08x %08x ｜ "
                 "期望 %08x %08x %08x %08x %08x %08x ⇒ 对不上 ⇒ 不切选中",
                 static_cast<unsigned>(profile.partners.partner_set_current), live[0], live[1],
                 live[2], live[3], live[4], live[5], kSetCurrentSignature[0],
                 kSetCurrentSignature[1], kSetCurrentSignature[2], kSetCurrentSignature[3],
                 kSetCurrentSignature[4], kSetCurrentSignature[5]);
        return;
    }
    set_current_va_ = entry;
    ARC_LOGI("语言锁收尾：记录点 模块+0x%x（入口=0x%lx，头 6 条逐条核过）⇒ 需要时调它把选中切走",
             static_cast<unsigned>(profile.partners.partner_set_current),
             static_cast<unsigned long>(entry));
}

// 彩蛋弹窗那几格：这里**只核、只记地址**，不挂钩、不改一个字节。
// 核不过就全留 0 ⇒ `ShowRegionDialog` 看到 0 直接返回，行为与这一版之前逐字节一致
// （选中照旧被切走，只是不弹窗）。
void PartnerGate::InstallRegionDialogCheck(const cfg::GameProfile &profile) {
    dialog_helper_va_ = 0;
    dialog_director_va_ = 0;
    dialog_cb_vtable_va_ = 0;
    dialog_layer_vtable_va_ = 0;
    if (!allow_region_dialog_) {
        ARC_LOGI("彩蛋弹窗：allow_region_dialog=false ⇒ 只切选中、不弹窗");
        return;
    }
    const auto &p = profile.partners;
    if (p.dialog_helper == 0 || p.dialog_director == 0 || p.dialog_cb_vtable == 0 ||
        p.dialog_cb_clone == 0 || p.dialog_cb_invoke == 0 || p.dialog_cb_dtor == 0 ||
        p.dialog_layer_vtable == 0) {
        ARC_LOGI("彩蛋弹窗：这一版没取到对话框那一族 ⇒ 不弹窗（选中照旧会被切走）");
        return;
    }
    auto &hook_manager = HookManager::Instance();
    if (!hook_manager.EnsureReady()) {
        ARC_LOGW("彩蛋弹窗：钩子层没就绪 ⇒ 不弹窗");
        return;
    }
    const uintptr_t base = hook_manager.GetLibBase();

    // ① 五处代码入口逐条核指令字。断在哪一条就把哪一条打出来 —— 上一轮文案探针就是靠这一句
    //    才发现「头几条对不上」其实是 `+0x2c` 那一格抄错了字节序。
    const auto verify_code = [&](uintptr_t offset, std::span<const uint32_t> want,
                                 const char *what) -> bool {
        const uintptr_t entry = base + offset;
        for (size_t i = 0; i < want.size(); ++i) {
            uint32_t live = 0;
            if (!ReadInstructionWordAt(entry + i * sizeof(uint32_t), live) || live != want[i]) {
                ARC_LOGW("彩蛋弹窗：%s 模块+0x%x 第 %zu 条 = %08x ｜ 期望 %08x ⇒ 对不上 ⇒ 不弹窗",
                         what, static_cast<unsigned>(offset), i, live, want[i]);
                return false;
            }
        }
        return true;
    };
    if (!verify_code(p.dialog_helper, kDialogHelperSignature, "对话框助手")) return;
    if (!verify_code(p.dialog_director, kDialogDirectorSignature, "Director::getInstance")) return;
    if (!verify_code(p.dialog_cb_clone, kDialogCbCloneSignature, "回调虚表 +0x18")) return;
    if (!verify_code(p.dialog_cb_invoke, kDialogCbInvokeSignature, "回调虚表 +0x30")) return;
    if (!verify_code(p.dialog_cb_dtor, kDialogCbDtorSignature, "回调虚表 +0x00")) return;

    // ② 回调虚表本身：它住在 `.data.rel.ro`，装载时按 R_AARCH64_RELATIVE 重定位过 ⇒ 内存里
    //    那三格必须是「模块基址 + 那条代码的偏移」，不是文件里那个 0。
    const uintptr_t vtable = base + p.dialog_cb_vtable;
    struct Slot {
        uintptr_t at;
        uintptr_t code;
        const char *what;
    };
    const Slot slots[3] = {
        {0x00, p.dialog_cb_dtor, "析构"},
        {0x18, p.dialog_cb_clone, "原地克隆"},
        {0x30, p.dialog_cb_invoke, "调用槽"},
    };
    for (const Slot &slot : slots) {
        uintptr_t live = 0;
        if (!ReadPointerAt(vtable + slot.at, live) || live != base + slot.code) {
            ARC_LOGW("彩蛋弹窗：回调虚表 模块+0x%x 的 %s（+0x%02lx）= 0x%lx ｜ 期望 0x%lx ⇒ "
                     "对不上 ⇒ 不弹窗",
                     static_cast<unsigned>(p.dialog_cb_vtable), slot.what,
                     static_cast<unsigned long>(slot.at), static_cast<unsigned long>(live),
                     static_cast<unsigned long>(base + slot.code));
            return;
        }
    }

    dialog_helper_va_ = base + p.dialog_helper;
    dialog_director_va_ = base + p.dialog_director;
    dialog_cb_vtable_va_ = vtable;
    dialog_layer_vtable_va_ = base + p.dialog_layer_vtable;
    ARC_LOGI("彩蛋弹窗：助手 模块+0x%x、Director 模块+0x%x、回调虚表 模块+0x%x、对话框虚表 "
             "模块+0x%x（5 处指令字 + 3 格虚表逐条核过）⇒ 需要时弹一次",
             static_cast<unsigned>(p.dialog_helper), static_cast<unsigned>(p.dialog_director),
             static_cast<unsigned>(p.dialog_cb_vtable),
             static_cast<unsigned>(p.dialog_layer_vtable));
}

// 见 .hpp 的声明。全部前置判据先过，最后才占掉那一次「每次进程只弹一次」的名额 ——
// 这样「这一版没核过」或「此刻没有运行中的场景」都不会把彩蛋白白烧掉。
bool PartnerGate::ShowRegionDialog() {
    const auto &self = Instance();
    if (self.dialog_helper_va_ == 0 || self.dialog_director_va_ == 0 ||
        self.dialog_cb_vtable_va_ == 0 || self.dialog_layer_vtable_va_ == 0) {
        return false;
    }

    // 先把场景那一侧核完（Director → `_runningScene` → `addChild` 虚槽），此刻还没碰任何东西。
    using DirectorFn = void *(*)();
    void *director = reinterpret_cast<DirectorFn>(self.dialog_director_va_)();
    uintptr_t scene = 0;
    uintptr_t scene_vtable = 0;
    uintptr_t add_child = 0;
    if (director == nullptr ||
        !ReadPointerAt(reinterpret_cast<uintptr_t>(director) + kDirectorRunningSceneOffset,
                       scene) ||
        scene == 0 || !ReadPointerAt(scene, scene_vtable) || scene_vtable == 0 ||
        !ReadPointerAt(scene_vtable + kNodeAddChildSlot, add_child) || add_child == 0) {
        ARC_LOGW("彩蛋弹窗：拿不到运行中的场景或它的 addChild 虚槽 ⇒ 这一次不弹（名额不占）");
        return false;
    }

    // 到这里所有便宜的前置判据都过了，占掉那一次。
    bool expected = false;
    if (!g_region_dialog_shown.compare_exchange_strong(expected, true,
                                                       std::memory_order_acq_rel)) {
        return false;
    }

    // 回调对象：虚表用引擎那张，`+0x20` 指回自己 ⇒ 工厂走 `+0x18`（原地克隆，不分配堆内存）。
    // 第二个按钮是空的，引擎自己那些调用方也是这么递的（`007f66f0 stur xzr,[x29,#-0x50]`）。
    EngineCallback ok_callback{};
    ok_callback.vtable = self.dialog_cb_vtable_va_;
    ok_callback.payload = reinterpret_cast<uintptr_t>(&ok_callback);
    EngineCallback no_callback{};

    const std::string title = "Error";
    // 句号后面自己断一次：那个文本框不会自动折行（宽 392.5 / 高 40·换行数+70）。
    const std::string message =
        "Your IP address is located in China.\nThis region is currently not supported";
    const std::string button1 = "OK";
    const std::string button2;

    using DialogHelperFn = void *(*)(const std::string &, const std::string &,
                                     const std::string &, const std::string &, void *, void *);
    void *dialog = reinterpret_cast<DialogHelperFn>(self.dialog_helper_va_)(
        title, message, button1, button2, &ok_callback, &no_callback);
    if (dialog == nullptr) {
        ARC_LOGW("彩蛋弹窗：对话框助手返回空（ErrorDialog.csb 没建起来）⇒ 不显示");
        return false;
    }

    // 挂上去之前先确认这真的是个 DialogLayer、且它的 show 虚槽读得到 —— 挂在场景上却永远
    // 显示不出来比不弹更糟（一个看不见的对话框会一直挡在那儿）。
    uintptr_t dialog_vtable = 0;
    uintptr_t show = 0;
    if (!ReadPointerAt(reinterpret_cast<uintptr_t>(dialog), dialog_vtable) ||
        dialog_vtable != self.dialog_layer_vtable_va_ ||
        !ReadPointerAt(dialog_vtable + kDialogShowSlot, show) || show == 0) {
        ARC_LOGW("彩蛋弹窗：助手返回的那颗指针 +0x00 = 0x%lx ｜ 期望对话框虚表 0x%lx ⇒ "
                 "不是 DialogLayer，不挂上场景",
                 static_cast<unsigned long>(dialog_vtable),
                 static_cast<unsigned long>(self.dialog_layer_vtable_va_));
        return false;
    }

    reinterpret_cast<void (*)(void *, void *)>(add_child)(reinterpret_cast<void *>(scene),
                                                          dialog);
    reinterpret_cast<void (*)(void *)>(show)(dialog);
    ARC_LOGI("彩蛋弹窗：已用引擎自己的对话框显示「地区不支持」那句（标题 Error / 按钮 OK，"
             "回调复用引擎自己那张虚表 ⇒ 按确定即关闭）");
    return true;
}

namespace {

// 派发之后只剩这一格还要读：那一格的对象指针（x1）已经被引擎用过了，再解一次可能读到
// 复用中的内存，所以事后只认「当前选中」这一格（它一定活着，选人页还在）。
int ReadCurrentPartnerId(void *page) {
    uintptr_t page_data = 0;
    uintptr_t current = 0;
    int id = -1;
    if (!ReadPointerAt(reinterpret_cast<uintptr_t>(page) + kCellTapPageDataOffset, page_data) ||
        !ReadPointerAt(page_data + kCurrentPartnerOffset, current) || current == 0 ||
        !ReadInt32At(current + kCharacterIdOffset, id)) {
        return -1;
    }
    return id;
}

} // namespace

void PartnerGate::HandleCellTap(void *page, void *cell_slot) {
    const int seq = g_cell_tap_notes.fetch_add(1, std::memory_order_relaxed) + 1;
    // 和选中通知那条同一个口径：LR 必须在进原函数**之前**取（原函数体一改 x30 就没意义了），
    // 而这一层不改任何寄存器，所以"先抄快照再交回引擎"读到的就是调用方递进来的原始两参。
    const uintptr_t base = HookManager::Instance().GetLibBase();
    const uintptr_t return_address = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    const unsigned lr_offset =
        base != 0 && return_address >= base ? static_cast<unsigned>(return_address - base) : 0;
    const CellTapSnapshot before = ReadCellTap(page, cell_slot);
    RememberPanel(before.page_data);
    const uint64_t notify_before = g_select_notify_calls.load(std::memory_order_relaxed);

    // ★ 语言锁真正生效的那一处（r39）。以前这条锁只在"引擎给解锁名单赋值"那一次算，而真机
    //   r38 那趟报的是「注入 1 次 ｜ 语言锁扣下 0 次」—— 名单一辈子只赋一次值，切语言不会
    //   重算；静态那边也核过点选那条路（`0x81c1f4 bl 0x16045fc`）不查解锁向量，所以"摘出名单"
    //   根本不等于"选不了"。这一处每次点击都跑，而语言是**现读**引擎那颗活字段 ⇒ 切完中文再点
    //   就是点不动，不用等重启。不派发 = 引擎不会改 `+0x310`，选中、立绘、那一格全停在原地。
    //   官方那批号不在语言锁表里 ⇒ `ExcludedByLanguageLock` 恒 false，一次都不拦；
    //   `allow_language_lock=false` 时它同样恒 false ⇒ 那颗总开关一关这里自动让路。
    //
    //   读数与行为分成两步：`HasLanguageRequirement` 只问"这一号有没有语言要求"（与总开关无关），
    //   所以就算锁被关掉、或者语言对得上，这一行照样打 —— 它答的是"引擎此刻读到的语言是什么"，
    //   不是"我们拦没拦"。
    //
    //   派发之前先把解锁名单同步成「按此刻语言该有的样子」：r40 真机上，英文下我们这一层放行了、
    //   引擎当前选中也被改成了 104，可引擎自己那把锁看的是**上次赋值时**那份名单（那一次是中文，
    //   104 不在里面）⇒ 那一格还是暗的、还挂着锁，选中不落定、自己跳回上一个角色。名单跟着语言
    //   走之后，这两种语言下的表现才一致：中文带锁点不动，英文正常选中。
    CustomPartners::Instance().SyncUnlockListWithLanguage();
    // 技能补挂的兜底：解锁名单那一次赋值如果跑在记录数组建好之前，那一趟补不上；
    // 这里是玩家每次点格子都会经过的地方，数组早就建好了 ⇒ 再问一次（已经挂上的会被
    // `+0xd0 != 0` 挡掉，所以这一行不会重复挂、也不会漏对象）。
    CustomPartners::Instance().EnsureEngineAbilities("格子点击");
    const bool has_language_requirement =
        before.tapped_id >= 0 && CustomPartners::Instance().HasLanguageRequirement(before.tapped_id);
    const bool language_locked =
        before.tapped_id >= 0 && CustomPartners::Instance().ExcludedByLanguageLock(before.tapped_id);
    if (has_language_requirement) NoteLanguageTap(before.tapped_id, language_locked);
    if (before.current_id >= 0 &&
        CustomPartners::Instance().HasLanguageRequirement(before.current_id) &&
        CustomPartners::Instance().ExcludedByLanguageLock(before.current_id)) {
        NoteSelectedButLocked(before.current_id);
    }
    // 语言锁收尾：切回中文之后当前选中若还停在被扣下的那一号上，先把它切走（判据与退路见
    // `MaybeKickLanguageLockedSelection`）。必须排在拦点击**之前** —— 被拦下的那一次不会派发，
    // 可玩家看到的仍然得是「已经换掉了」而不是「还停在 claude」。
    MaybeKickLanguageLockedSelection(before.page_data);
    if (Instance().enforce_language_lock_at_tap_ && language_locked) return;

    CALL_ORIG(HandleCellTap, page, cell_slot);

    // ★ 换选中真正重写那一格的是这一条链，所以覆盖跟着这里走一遍（装配那一处一个进程只响 1 次，
    //   证据见 `ApplySkillDescOverride` 上面那段注释）。`page_data` 就是装配函数眼里的那个 `ui`：
    //   `ReadCurrentPartnerId` 从它身上 `+0x310` 取到的正是「引擎当前选中」，同一格同一对象。
    uintptr_t page_data = 0;
    if (ReadPointerAt(reinterpret_cast<uintptr_t>(page) + kCellTapPageDataOffset, page_data) &&
        page_data != 0) {
        ApplySkillDescOverride(page_data);
    }

    const uint64_t notify_after = g_select_notify_calls.load(std::memory_order_relaxed);
    if (seq > kCellTapNoteLimit) {
        if ((seq - kCellTapNoteLimit) % 50 == 1) {
            ARC_LOGI("选人格探针：已记 %d 次派发（超过 %d 条不再逐条打）",
                     seq, kCellTapNoteLimit);
        }
        return;
    }
    const int current_after = ReadCurrentPartnerId(page);
    const bool tapped_already_current =
        before.tapped_id >= 0 && before.current_id == before.tapped_id;
    const char *verdict = "没改（引擎自己就回去了）";
    if (current_after < 0) {
        verdict = "事后读不到当前选中";
    } else if (before.tapped_id >= 0 && current_after == before.tapped_id) {
        verdict = tapped_already_current ? "点的本来就是当前选中" : "改成选中了";
    } else if (current_after != before.current_id) {
        verdict = "改成了别的号";
    }
    ARC_LOGI("选人格探针·第%d次：点了 id=%d（格子槽=%p 这格对象=0x%zx 这格+0x10=%d ｜ "
             "派发者=模块+0x%x ｜ 快照断在：%s）｜ 引擎当前选中 %d → %d ⇒ %s ｜ "
             "这一趟选中通知被叫到 %llu 次",
             seq, before.tapped_id, cell_slot, before.record, before.tapped_word, lr_offset,
             before.missing[0] ? before.missing : "无", before.current_id, current_after, verdict,
             static_cast<unsigned long long>(notify_after - notify_before));
}

void PartnerGate::HandleDetailPanel(void *row, int partner_id) {
    // 只抄第一次：面板每次刷新都会重跑这一处，而同号"能力对象在不在"是名册决定的稳定值
    // （`CheckRoster` 那一份不会在一次会话里变），重复抄只会刷爆日志。
    const PanelNote note = NotePanelId(partner_id);
    if (note == PanelNote::kOverflow) {
        // 见号表满了 ⇒ 说明这一版的号比预期多，后面只报一次数，不再逐号抄。
        const int overflowed = g_panel_overflow.fetch_add(1, std::memory_order_relaxed) + 1;
        if (overflowed == 1) {
            ARC_LOGW("详情面板探针：见号表（%d 格）已满 ⇒ 从 id=%d 起不再抄读数",
                     kPanelTrackIds, partner_id);
        }
    }
    const bool worth_reading = note == PanelNote::kFirst;
    const PanelSnapshot snap = worth_reading ? ReadDetailPanel(row) : PanelSnapshot{};

    // 快照必须在进原函数**之前**取：`row` 是调用方递进来的活对象，进了原函数之后这一行
    // 可能被它自己改写（面板装配就是来改这一行的）。这一层不改任何寄存器。
    CALL_ORIG(HandleDetailPanel, row, partner_id);

    if (!worth_reading) return;
    const char *verdict = "读不到那颗指针（无法判断）";
    if (snap.ability_read) {
        verdict = snap.ability == 0 ? "空 ⇒ 引擎这一段直接交白串（技能描述必为空白）"
                                   : "有 ⇒ 描述该由引擎自己填出来";
    }
    ARC_LOGI("详情面板探针：为 id=%d 装配面板 ｜ 这一行缓存 id=%d 记录+0xc4=%d ｜ "
             "记录=0x%zx 能力对象 +0xd0=0x%zx ｜ 判读：%s ｜ 快照断在：%s",
             partner_id, snap.row_cached_id, snap.record_id, snap.record, snap.ability, verdict,
             snap.missing[0] ? snap.missing : "无");
}

// 只读探针：把引擎那一层的**进**与**出**各抄一份，返回值一个字节都不动。
// 签名与引擎一致（`std::string f(const std::string &skill_id, int flag)`，x8 = 隐藏返回缓冲），
// 所以 `CALL_ORIG` 拿到的那串就是面板将要显示的那串 —— 这一行之所以值钱，是因为它同时
// 否掉/坐实两种解释：名册那格留空（`skill_id` 进来就是空串），还是来路把 `flag` 递了 1
// （`0x13e0c94` 那三条要求它为 0，否则 compare 命中也走不到产文案那一臂）。
std::string PartnerGate::HandleSkillText(const std::string &skill_id, int flag) {
    // 来路要在进原函数**之前**取（原函数体一跑，x30 就被它自己那份 epilogue 换掉了）。
    const uintptr_t return_address =
        reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    // 进来的那一串按引擎内存抄（逐字节过 `IsReadable`）：x0 指的是名册记录里那一格，
    // 原函数第一条就是 `ldrb w11,[x0]`，它自己也要读；我们读不到只是不打这一行，
    // 不影响把返回值原样交回。
    std::string in;
    const bool read_ok = ReadEngineStringAt(reinterpret_cast<uintptr_t>(&skill_id), in);

    const std::string out = CALL_ORIG(HandleSkillText, skill_id, flag);

    const uint64_t seq = g_skill_text_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    const uintptr_t base = HookManager::Instance().GetLibBase();
    const unsigned lr_offset =
        base != 0 && return_address >= base ? static_cast<unsigned>(return_address - base) : 0;
    std::string key = read_ok ? in : std::string("(读不到)");
    key += '\x01';
    key += std::to_string(flag);
    key += '\x01';
    key += std::to_string(lr_offset);
    if (!NoteSkillTextCase(key)) return out;
    ARC_LOGI("技能文案探针：skill_id=「%s」flag=%d ⇒ 出去「%s」（%s）｜ 调用者=模块+0x%x ｜ "
             "本进程这一层共问过 %llu 次（同组合只打第一次，已抑制 %llu 种）｜ "
             "门看到的最后选中=%d",
             read_ok ? ToOneLine(in).c_str() : "(读不到)", flag,
             out.empty() ? "(空)" : ToOneLine(out).c_str(),
             out.empty() ? "面板那一格就是空白" : "有文案", lr_offset,
             static_cast<unsigned long long>(seq),
             static_cast<unsigned long long>(g_skill_text_suppressed.load(std::memory_order_relaxed)),
             g_last_observed_id.load(std::memory_order_relaxed));
    return out;
}

// 缺陷 b 的修法那一层：引擎把这一格写完**之后**，把「我们表里有句子的号」重写成那句真话。
// `ui` 就是面板对象本身，`+0x310 / +0xc / +0xd0 / +0x508` 直接从它身上取。
// 不改任何寄存器、不看返回值 —— 官方那批号（id < 100）在第一道门就被挡住了，
// 它们看到的句子与不装这一层逐字节一致。
//
// ⚠️ 这一份现在**有两个入口**（同一个函数体，谁先到谁写，写的是同一句话，重复写无害）：
//   ① 装配函数 `0xB67398` 的事后 —— 真机 r38：一个进程只响 1 次（18:26:59，页面刚建好那一瞬）；
//   ② 格子点击 `0x81C0D8` 的事后 —— 真机 r38：15 次点击全响（`选人格探针·第1..15次`）。
//   ⇒ 换选中走的是②那一条链（`0x81c1f4 bl 0x16045fc` → `0x1604644 bl 0x77889c` 写 `+0x310`），
//   只挂①的话，除了页面刚建那一次，屏幕上那一格永远是我们没碰过的样子。
void PartnerGate::ApplySkillDescOverride(uintptr_t ui_address) {
    auto &feature = Instance();
    if (!feature.allow_skill_text_override_) return;
    uintptr_t record = 0;
    if (!ReadPointerAt(ui_address + kCurrentPartnerOffset, record) || record == 0) return;
    int id = -1;
    if (!ReadInt32At(record + kCharacterIdOffset, id)) return;
    if (!CustomPartners::Instance().IsOurId(id)) return;

    const std::string text = CustomPartners::Instance().SkillTextFor(id);
    // 下面三格**只进日志**（判读用）：能力对象在不在决定引擎那一格本来是短横还是空白，
    // 而覆盖不看它 —— 表里有句子就写，没有就一行都不动。
    uintptr_t ability = 0;
    const bool ability_read = ReadPointerAt(record + kPanelRecordAbilityOffset, ability);
    std::string skill_id;
    const bool skill_id_read =
        ability != 0 && ReadEngineStringAt(ability + kAbilitySkillIdOffset, skill_id);
    uintptr_t node = 0;
    const bool node_ok = ReadPointerAt(ui_address + kDescLabelOffset, node) && node != 0;

    // 写之前先把那一格**当前显示的东西**读回来：这一格到底是不是引擎自己刚写完"短横/官方句子"
    // 的那一个 `ui::Text`，只有读数能判（r40 只知道"我们写进去了"，不知道写的是不是屏幕上那一格）。
    const std::string *before = node_ok ? UiTextGetString(node) : nullptr;
    const std::string before_text = before ? *before : std::string();

    bool written = false;
    if (!text.empty() && node_ok) written = UiTextSetString(node, text);
    const std::string *after = (written && node_ok) ? UiTextGetString(node) : nullptr;
    const bool landed = after != nullptr && *after == text;

    const uint64_t seq = g_desc_override_notes.fetch_add(1, std::memory_order_relaxed) + 1;
    std::string key = std::to_string(id);
    key += ability_read ? (ability == 0 ? "|null" : "|obj") : "|unread";
    key += written ? "|written" : "|skip";
    // 「写前那一格是什么」也要进 key：我们要看的正是**下一次进来时写前有没有变回引擎的东西**
    // （= 引擎在我们之后又把它盖回去了）。同一种写前状态只打第一次。
    key += "|before=";
    key += before ? ToOneLine(before_text).substr(0, 24) : std::string("(unreadable)");
    if (!NoteDescCase(key)) return;
    ARC_LOGI("技能描述覆盖：id=%d ｜ 能力对象 +0xd0=%p（%s）｜ skill_id=「%s」｜ 表里句子=%s ｜ "
             "节点 +0x508=%p ｜ 覆盖：%s ｜ 这一层共走到 %llu 次"
             "（同组合只打第一次，已抑制 %llu 种）｜ 门看到的最后选中=%d",
             id, reinterpret_cast<void *>(ability),
             !ability_read ? "读不到" : (ability == 0 ? "空 ⇒ 引擎那一格原本是短横"
                                                      : "有 ⇒ 引擎问过分派器"),
             skill_id_read ? ToOneLine(skill_id).c_str() : "(读不到)",
             text.empty() ? "（无 ⇒ 不覆盖）" : "有", reinterpret_cast<void *>(node),
             written ? "已写入" : (text.empty() ? "不需要（表里没这句）" : "没写成"),
             static_cast<unsigned long long>(seq),
             static_cast<unsigned long long>(
                 g_desc_override_suppressed.load(std::memory_order_relaxed)),
             g_last_observed_id.load(std::memory_order_relaxed));
    // 回读那一行单独打（key 里带上"写前是什么" ⇒ 每一种新情况都会打一次，不会刷屏）：
    //   · 写前=「-」/官方句 ⇒ 这一格**就是**引擎写描述的那一个；
    //   · 写后≠我们那句 ⇒ `0x16F6E90` 之后有别人又动过它；
    //   · 下一次进来时写前=我们那句 ⇒ 我们写的活过了上一次（引擎没有在之后把它盖回去）。
    ARC_LOGI("技能描述回读：id=%d ｜ 写前=「%s」｜ 写后=「%s」｜ %s",
             id, before ? ToOneLine(before_text).c_str() : "(读不到)",
             after ? ToOneLine(*after).c_str() : "(没读)",
             !written ? "（本次没写）"
                      : (landed ? "写后回读=我们那句 ⇒ 写进去了"
                                : "写后回读≠我们那句 ⇒ 写完又被改/没写进去"));
}

void PartnerGate::HandleSkillDescUi(void *ui) {
    RememberPanel(reinterpret_cast<uintptr_t>(ui));
    // 语言锁收尾排在最前面：选中若还停在一个被语言锁扣下的号上，先让引擎把选中换掉，
    // 这样下面原函数装配的就是**新选中**那一号的描述，我们覆盖的也是它。
    MaybeKickLanguageLockedSelection(reinterpret_cast<uintptr_t>(ui));
    // 先让引擎照原样跑完它那几条臂（短横 / 问能力对象要句子 / 设透明度），我们只在它之后动那一格。
    // 形状与引擎一致（`void f(void *this)`，入口第 13 条 `0xb673c8 mov x19,x0` 就是它把 x0 存进
    // 那三格都依赖的 x19），所以 `ui` 就是面板对象本身。
    CALL_ORIG(HandleSkillDescUi, ui);
    ApplySkillDescOverride(reinterpret_cast<uintptr_t>(ui));
}

// 见 .hpp 的声明。三道判据全过才动：`set_current_va_` 核过、`+0x310` 那条记录此刻确实被
// 语言锁扣下、替代记录拿得到且它自己没被扣下。任何一道不过就一个字节都不碰。
void PartnerGate::MaybeKickLanguageLockedSelection(uintptr_t panel) {
    const uintptr_t target = Instance().set_current_va_;
    if (target == 0 || panel == 0) return;
    uintptr_t record = 0;
    int id = -1;
    if (!ReadPointerAt(panel + kCurrentPartnerOffset, record) || record == 0 ||
        !ReadInt32At(record + kCharacterIdOffset, id) || id < 0) {
        return;
    }
    if (!CustomPartners::Instance().ExcludedByLanguageLock(id)) return;

    // 记录点会尾跳进我们挂的通知钩子，钩子里又会回到这一层（那时 `+0x310` 已经是新记录，
    // 判据自己就不成立了）。这道闸只是别让同一趟里反复进出。
    bool expected = false;
    if (!g_kick_in_progress.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    struct Reset {
        ~Reset() { g_kick_in_progress.store(false, std::memory_order_release); }
    } reset;

    const unsigned seq = g_kick_notes.fetch_add(1, std::memory_order_relaxed) + 1;
    int fallback_id = -1;
    uintptr_t fallback = 0;
    for (const int candidate : kKickFallbackIds) {
        if (candidate == id) continue;
        const uintptr_t found = CustomPartners::Instance().RosterRecordForId(candidate);
        if (found == 0 || CustomPartners::Instance().ExcludedByLanguageLock(candidate)) continue;
        fallback = found;
        fallback_id = candidate;
        break;
    }
    if (fallback == 0) {
        if (seq <= 4) {
            ARC_LOGW("语言锁收尾：选中 id=%d 此刻被语言锁扣下，但名册哈希表里取不到任何替代记录"
                     "（试过 %d/%d/%d）⇒ 不切选中（第%u次）",
                     id, kKickFallbackIds[0], kKickFallbackIds[1], kKickFallbackIds[2], seq);
        }
        return;
    }

    using SetCurrentFn = void (*)(void *, void *);
    // 需求方的原话顺序：先弹窗，再切选中。弹窗排在切选中**之前**，而切选中那条记录点会尾跳
    // 进通知钩子、钩子里又回到这一层 —— 那时 `+0x310` 已经是新记录，判据自己就不成立了。
    // 所以这一趟里弹窗只可能发生在最外层这一处。
    const bool dialog_shown = ShowRegionDialog();
    reinterpret_cast<SetCurrentFn>(target)(reinterpret_cast<void *>(panel),
                                           reinterpret_cast<void *>(fallback));

    uintptr_t after_record = 0;
    int after_id = -1;
    const bool after_ok = ReadPointerAt(panel + kCurrentPartnerOffset, after_record) &&
                          after_record != 0 &&
                          ReadInt32At(after_record + kCharacterIdOffset, after_id);
    if (seq <= 8) {
        ARC_LOGI("语言锁收尾：选中 id=%d 此刻被语言锁扣下（%s）⇒ 调引擎自己的记录点把选中换成 "
                 "id=%d ｜ 事后 +0x310 读到 %s ｜ 彩蛋弹窗 %s ⇒ 第%u次",
                 id, CustomPartners::Instance().LanguageLockSnapshot(id).c_str(), fallback_id,
                 !after_ok ? "(读不到)" : std::to_string(after_id).c_str(),
                 dialog_shown ? "已弹出" : "这一次没弹（没核过/已弹过/没有运行中的场景）", seq);
    }
}

void PartnerGate::RememberPanel(uintptr_t panel) {
    if (panel == 0) return;
    g_last_partner_panel.store(panel, std::memory_order_release);
}

void PartnerGate::KickOnLanguageChange(const char *reason) {
    static std::atomic<unsigned> misses{0};
    const auto bail = [&](const char *why) {
        const unsigned n = misses.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 4) {
            ARC_LOGW("语言锁收尾·切语言那一刻（%s）：%s ⇒ 这一次不收尾（第%u次）", reason, why, n);
        }
    };
    const uintptr_t panel = g_last_partner_panel.load(std::memory_order_acquire);
    if (panel == 0) return bail("还没见过任何选人页面板对象");
    if (!mem::ProcMaps::IsReadable(panel, kPanelValidateSize)) {
        return bail("面板对象已经不在了");
    }
    uintptr_t record = 0;
    uintptr_t holder = 0;
    uintptr_t label = 0;
    int id = -1;
    if (!ReadPointerAt(panel + kCurrentPartnerOffset, record) || record == 0 ||
        !ReadInt32At(record + kCharacterIdOffset, id) || id < 0 ||
        !ReadPointerAt(panel + kSelectNotifyHolderOffset, holder) || holder == 0 ||
        !ReadPointerAt(panel + kDescLabelOffset, label) || label == 0) {
        return bail("面板身上那几格读不出选人页该有的形状");
    }
    // 「它还是不是那个选人页」的关键判据：面板指着的这条记录，必须正是名册哈希表里那一号的
    // 那一条。页面被回收、复用成别的对象时，这一格几乎不可能碰巧对上。
    if (CustomPartners::Instance().RosterRecordForId(id) != record) {
        return bail("面板指着的记录不是名册里那一号的那一条");
    }
    MaybeKickLanguageLockedSelection(panel);
}

void PartnerGate::HandleSelectNotify(void *observer_holder, int partner_id) {
    // 一进来就计：格子探针要的是"这一趟派发里通知被叫了几次"，而"别的来路"那几条臂
    // 同样是叫到，漏计会让格子探针那一行把"只走了别的来路"读成"一次都没走"。
    g_select_notify_calls.fetch_add(1, std::memory_order_relaxed);
    // x30 要在**调用原函数之前**取：原函数体里 `ldp x29,x30,[sp],#0x30` 之后它就没意义了，
    // 而我们这一层的整条判据就是"这一次是从哪条 `bl` 进来的"。
    const uintptr_t return_address =
        reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    // 先让引擎自己把观察者通知完（我们不参与它的分发），再在我们这一侧观测。
    CALL_ORIG(HandleSelectNotify, observer_holder, partner_id);

    auto &feature = Instance();
    if (!feature.enabled_) return;
    const uintptr_t base = HookManager::Instance().GetLibBase();
    if (base == 0 || return_address < base) return;
    const unsigned lr_offset = static_cast<unsigned>(return_address - base);
    // 25r 真机踩过一次：这里比的是**模块内偏移**（profile 里存的就是 `0x1604648` 这种偏移），
    // 拿绝对 `return_address` 去比 ⇒ 永远不等 ⇒ 每一次选中都被判成"别的来路"，
    // 现象是"钩子装上了、也跑到了、自动播放却不开"（`报告.md` §16.22）。
    if (lr_offset != static_cast<unsigned>(g_select_record_lr.load(std::memory_order_acquire))) {
        NoteOtherNotifySite(lr_offset, partner_id);
        return;
    }
    feature.ApplyObservedId(partner_id, "离线选中通知");

    // 第三个入口：从通知钩子反推面板对象（r41 加）。
    // 引擎换选中走 `0x77889c`，它的指令级形状是：
    //     0077889c: mov x8, x0            ; this = 面板
    //     007788a0: ldr x0, [x0, #0x448]  ; 观察者 holder
    //     007788a4: str x1, [x8, #0x310]  ; 写「当前选中记录」
    //     007788ac: ldr w1, [x1, #0xc]    ; 记录里的 id
    //     007788b0: b   0x815d88          ; 尾调到这个通知函数
    // ⇒ 传进来的 holder 就是 `面板+0x448`，减回去就是 `ApplySkillDescOverride` 要的那个 `ui`
    // （`+0x310` 当前记录、`+0x508` 描述那一格都在它身上）。
    //
    // ⚠️ 绝不用"减完就信"：三道判据全过才用 —— 记录可读、**记录里的 id 等于这次通知的 id**、
    // `+0x508` 非空且可读。任何一道不过就当没有这条入口，一个字节都不碰。
    // 这一条只加**读数与一次同文重写**（引擎的 `0x16F6E90` 自己会比对，相同就不重排）：
    // 它要回答的是「引擎在通知之前有没有已经把那一格刷成新角色」—— 决定下一轮把写入点放哪。
    const uintptr_t holder = reinterpret_cast<uintptr_t>(observer_holder);
    if (holder > kSelectNotifyHolderOffset) {
        const uintptr_t panel = holder - kSelectNotifyHolderOffset;
        uintptr_t record = 0;
        uintptr_t label = 0;
        int record_id = -1;
        if (ReadPointerAt(panel + kCurrentPartnerOffset, record) && record != 0 &&
            ReadInt32At(record + kCharacterIdOffset, record_id) && record_id == partner_id &&
            ReadPointerAt(panel + kDescLabelOffset, label) && label != 0) {
            RememberPanel(panel);
            ApplySkillDescOverride(panel);
        }
    }
}

bool PartnerGate::HandleNetworkRequest(NetworkManager::HandlerArgs &args) {
    auto &feature = Instance();
    if (!feature.enabled_) return false;

    const std::string_view path(args.url_path);
    if (path.find(cfg::partners::kFavoriteCharacterPathFragment) == std::string_view::npos) {
        return false;
    }

    // 纯观测：一个字段都不改 ⇒ 一律返回 false（改动不被接受），后面的处理器照常跑。
    if (args.phase == NetworkManager::Phase::BeforeRequest) {
        const auto body = BodyWindow(args.request_body_view);
        const auto id = ExtractFirstInt(body, "value");
        if (!id) {
            NoteUnexpectedBody(body, "请求");
            return false;
        }
        feature.ApplyObservedId(*id, "请求 value=");
        return false;
    }

    const auto body = BodyWindow(args.response_body_view);
    auto id = ExtractFirstInt(body, "value");
    if (!id) id = ExtractFirstInt(body, cfg::partners::kFavoriteCharacterKey);
    if (!id) {
        NoteUnexpectedBody(body, "响应");
        return false;
    }
    feature.ApplyObservedId(*id, "响应读回");
    return false;
}

void PartnerGate::ApplyObservedId(int partner_id, const char *source) {
    if (partner_id < cfg::partners::kMinimumPartnerId ||
        partner_id > cfg::partners::kMaximumPartnerId) {
        ARC_LOGW("角色门：观测到的 id %d 不在名册定义域内（%s），忽略", partner_id, source);
        return;
    }
    g_last_observed_id.store(partner_id, std::memory_order_relaxed);

    // 我们自己那份语言锁把这一号**扣在解锁名单外**时，点下去之后引擎会自己把那一格弹回
    // 当前选中 —— 但弹回之前它已经把"选中变了"通知跑过一遍了（r35 中文那趟：先看到
    // 「融合接管 104」，约 1.4 秒后格子探针记到"没改（引擎自己就回去了）"）。跟着那次
    // 通知把血条接管/自动播放装上，等于给一个玩家实际上没拿到的角色动了引擎状态；
    // 缺陷 c（结算界面卡住）要排除的正是这一类"引擎里两个状态对不上"的形状。
    // 判据与名单注入那一处**共用同一个函数** ⇒ 不会出现"这里说没锁、那里却扣下了"；
    // 语言锁整体关掉（`allow_language_lock=false`）时它一律返回 false ⇒ 这一段自动让路。
    if (CustomPartners::Instance().ExcludedByLanguageLock(partner_id)) {
        ARC_LOGI("角色门：观测到 %d（%s），但这一号被我们自己的语言锁扣在名单外 ⇒ 血条接管与"
                 "自动播放都不动（引擎随后会自己把它弹回当前选中）",
                 partner_id, source);
        return;
    }

    std::scoped_lock lock(state_mutex_);
    // 自制技能那一层听同一个"选中了谁"：它要在我们这一号被选中之后才接管血条
    // （流血 + 下限逐渐变高），换成别的角色就把血条交回引擎。放在自动播放那段之前，
    // 两条路各自按自己的 `partner_id` 判定，互不牵制。
    CustomAbility::Instance().OnPartnerSelected(partner_id, source);
    auto &autoplay = Autoplay::Instance();
    // 这一号要不要自动播放，两条路各答一半：
    //   ① **名册标记**（`kEmbeddedAbilities`，生成器从 manifest 的 `abilities` 落成）——
    //      多只角色各自声明，装上就有效果，需求方一格配置都不用碰（D11）。
    //      表里只要标过任何一号 autoplay，这一条就是唯一出处；
    //   ② 配置里那颗单 id 开关 `target_id` —— 只在①**一条都没标**时接管（= 这一版之前
    //      只有 98 那一只时的行为，也是"想临时手动指定一只"的退路）。
    // 两条都不认 ⇒ 走下面那段"不是我开的就不动"。
    auto &partners = CustomPartners::Instance();
    const bool marked =
        partners.HasAbility(partner_id, cfg::partners::kAbilityAutoplay);
    const bool by_target = !partners.AbilityDeclared(cfg::partners::kAbilityAutoplay) &&
                           partner_id == target_id_;
    const char *route = marked ? "名册标记" : (by_target ? "配置里的 target_id" : "都没认");
    if (marked || by_target) {
        if (autoplay.Enabled()) {
            ARC_LOGI("角色门：选中 %d（%s）= 目标角色（%s）⇒ 自动播放本来就开着，不动",
                     partner_id, source, route);
            return;
        }
        // 不是翻个原子量就完事：启动时 config 关着 ⇒ 六个钩子与判定补丁根本没装（见
        // `Autoplay::BringUp` 那段），所以这里要的是"补装 + 打开"。
        // 返回值只说明钩子就位没有；就位了也不代表这一局的音符一定被消掉，那一半以真机为准。
        const bool ready = autoplay.BringUp(source);
        gate_forced_on_ = true;
        ARC_LOGI("角色门：选中 %d（%s）= 目标角色（%s）⇒ 自动播放%s",
                 partner_id, source, route,
                 ready ? "开" : "开关翻了但**判定钩子没就位**");
        return;
    }

    if (!gate_forced_on_) {
        // 不是我们开着的，就绝不代游戏去关（用户可能自己用练习面板打开了自动播放）。
        ARC_LOGI("角色门：选中 %d（%s），%s（target_id=%d 只在名册没标任何一号时才看）；"
                 "自动播放不是角色门开的，不动",
                 partner_id, source, route, target_id_);
        return;
    }
    // 关回去必须是"撤干净"，不是翻个原子量：补丁和钩子留在引擎里 = 真人打到的键仍判
    // LOST + 帧率不回升（25s 真机就是只翻了原子量，`报告.md` §16.23）。
    const bool clean = autoplay.TearDown(source);
    gate_forced_on_ = false;
    ARC_LOGI("角色门：选中 %d（%s），%s ⇒ 自动播放关回去（引擎%s）",
             partner_id, source, route, clean ? "已回到原版" : "★还有残留，看上面那行 ERROR");
}

} // namespace arc_helper
