#include "features/CustomPartners.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <format>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include <dlfcn.h>

#include "config/ModuleConfig.h"
#include "config/PartnerConfig.h"
#include "data/PartnerArtBytes.inc"
// 必须在素材字节之后：这份生成物里的 `kEmbeddedArt` 直接引用 `kChar<id>Mp` 符号。
#include "data/CustomPartnerRoster.inc"
#include "manager/HookManager.hpp"
#include "utils/Log.h"
#include "utils/memory/MemoryPrimitives.hpp"
#include "utils/memory/ProcMaps.hpp"

namespace arc_helper {
namespace {

using Json = nlohmann::json;

// 我们的角色记录 + 内嵌素材表：`data/CustomPartnerRoster.inc`（生成物，来源
// `configs/custom_partners.json`）。每个键的官方出处、以及"这个 id 能不能被造出来"
// 的判定，都由生成器 `tools/gen_custom_partners.py` 在写文件之前逐条检查：
//   id 必须落在跳板表的定义域 0..99、不在官方名册、不在选人页那 13 个写死排除 id 里；
//   该 id 的跳板格若是 0x08（全表唯一"返回 false"的臂）就需要运行时闸门补丁，
//   其余臂本来就能造 ⇒ 一个字节都不用改；
//   记录键必须覆盖官方 99 条共有的 16 个必填键，且不得使用官方 27 键之外的键；
//   三张 PNG 的画布必须是 895×873 / 170×170 / 1800×1800（详情立绘缺了会 WARN 不拦）；
//   名册合并必须做得成等长交付。
// 加角色请用 `python tools/add_character.py`（流程见 evidence/round25/新增角色工具链.md）。

// 官方命名（实测发货包 `assets/char/` 284 个文件）：`<数字id><变体字母>_mp.png` 与
// `..._icon.png`，变体字母见过 空/`l`/`u`/`o`/`a`；详情立绘在子目录里直接 `<id><变体>.png`
// （`assets/char/1080/` 140 张，画布 1800×1800）。
// 目录前缀对 `_mp` / `_icon` 一律不管（引擎给曲包瓦片试过 4 种前缀，角色图同一套拼法，
// 实测日志里 `char/1080/98_icon.png` 也会来要头像）；但**裸 `<id>.png` 只在 `1080/` 下认领**
// —— `assets/char/` 根里另有 `79.png`/`80.png` 这种官方自己的散图，不认领错的那一个。
enum PartnerArtSlot : int { kArtMp = 0, kArtIcon = 1, kArtBig = 2 };

bool ParsePartnerArtName(std::string_view game_path, int &character_id, int &slot) {
    character_id = -1;
    slot = kArtMp;
    const size_t slash = game_path.rfind('/');
    const std::string_view file =
        slash == std::string_view::npos ? game_path : game_path.substr(slash + 1);
    if (!file.ends_with(".png") || file.size() <= 4) return false;
    std::string_view stem = file.substr(0, file.size() - 4);
    if (stem.ends_with("_icon")) {
        stem.remove_suffix(std::string_view("_icon").size());
        slot = kArtIcon;
    } else if (stem.ends_with("_mp")) {
        stem.remove_suffix(std::string_view("_mp").size());
    } else {
        const std::string_view dir =
            slash == std::string_view::npos ? std::string_view{} : game_path.substr(0, slash);
        if (!dir.ends_with("1080")) return false;
        slot = kArtBig;
    }

    // stem 现在必须是"数字id + 只含小写字母的变体"；任何别的形式都不认（宁可不给图，
    // 也不要把官方的某张角色图换成我们的 —— 那会真的改变别人账号里的画面）。
    size_t digits = 0;
    while (digits < stem.size() && std::isdigit(static_cast<unsigned char>(stem[digits])) != 0) {
        ++digits;
    }
    if (digits == 0 || digits > 6) return false;
    for (size_t i = digits; i < stem.size(); ++i) {
        if (std::isalpha(static_cast<unsigned char>(stem[i])) == 0) return false;
    }
    int parsed = 0;
    const auto [ptr, ec] = std::from_chars(stem.data(), stem.data() + digits, parsed);
    if (ec != std::errc{} || ptr != stem.data() + digits) return false;
    character_id = parsed;
    return true;
}

bool HasRosterId(const Json &roster, int character_id) {
    return std::ranges::any_of(roster, [character_id](const Json &record) {
        return record.is_object() && record.contains("character_id") &&
               record.at("character_id").is_number_integer() &&
               record.at("character_id").get<int>() == character_id;
    });
}

bool IsSpaceChar(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

// 两个 token 之间如果只隔空白，删空整段会让它们粘成一个新的 token（`-` 贴上数字、
// `true` 贴上 `false` 之类），所以这种段落一律保留 1 个字节。
bool MightGlue(const std::string &text, size_t start, size_t end) {
    if (start == 0 || end >= text.size()) return false;
    const auto glueable = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '.' ||
               c == '+' || c == '"';
    };
    return glueable(text[start - 1]) && glueable(text[end]);
}

// 只在**字符串字面量以外**的空白里腾字节 —— `"大肥鱼"`、`"search_strings"` 这些引号里的
// 空格一个都不碰。从后往前删，索引不会错位。返回实际腾出的字节数。
size_t ReclaimWhitespace(std::string &text, size_t wanted) {
    if (wanted == 0) return 0;
    struct Run {
        size_t start;
        size_t len;
        bool glue;
    };
    std::vector<Run> runs;
    bool in_string = false;
    bool escaped = false;
    for (size_t i = 0; i < text.size();) {
        const char c = text[i];
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
            ++i;
            continue;
        }
        if (c == '"') {
            in_string = true;
            ++i;
            continue;
        }
        if (!IsSpaceChar(c)) {
            ++i;
            continue;
        }
        const size_t start = i;
        while (i < text.size() && IsSpaceChar(text[i])) ++i;
        runs.push_back({start, i - start, MightGlue(text, start, i)});
    }

    size_t freed = 0;
    for (size_t index = runs.size(); index > 0 && freed < wanted; --index) {
        const Run &run = runs[index - 1];
        const size_t usable = run.glue ? run.len - 1 : run.len;
        if (usable == 0) continue;
        const size_t take = std::min(usable, wanted - freed);
        text.erase(run.start, take);
        freed += take;
    }
    return freed;
}

// ── 只读自证（round-23 复盘加）──────────────────────────────────────────────
// 平板实测：合并名册**整份读完、日志里一条 WARN 都没有**（pid 31165），选人界面却
// 仍然看不到新角色。"交进去的字节没问题"不等于"引擎把它认下来了"，所以这一条链只能
// 去引擎自己的容器里看。以下偏移全部是本轮从 `libcocos2dcpp.so` 静态量出来的
// （取证见 evidence/round23/报告.md §7）：
//
//   `0x12afa64` 单例 getter：`adrp x8, 0x1bc2000` + `ldr x8, [x8, #0x8f0]`
//              ⇒ 单例指针放在 模块基址 + 0x1bc28f0
//   `+0x78` → 名册数据源；`+0x18` → 名册持有者
//   持有者 `+0x18/+0x20` = 记录指针数组的 begin/end
//              （选人筛选函数 `0x14a0870` 入口那条 `ldp x21, x22, [x0, #0x18]`）
//   记录本体 `+0xc` = character_id（`0x14a08e8` 拿它和 -1 比、`0x14a0a80` 拿它和 1 比）
//
// 同一个持有者里还并排放着第二份容器 —— **按 id 查的那张哈希表**，它才是崩溃与
// 不显示的现场：懒装载函数 `0x185207c` 里 `add x21, x0, #0x30` 把持有者 +0x30 当
// `unordered_map` 本体，`ldr x8,[x0,#0x48] / cbnz` 是"空表才去装载"，`ldr x1,[x20,#0x40]`
// 取节点链，`ldr s0,[x20,#0x50]` 抄的是装载因子（对端那份临时表的 +0x20 正是那个
// float，`mov w8,#0x3f800000` = 1.0f）⇒ 表在 +0x30、桶计数 +0x38、哨兵节点 +0x40、
// 元素数 +0x48、装载因子 +0x50。筛选函数把这份表抄到栈上后手写了 find：
// `ldr x14,[x12,#0x8]` 比对缓存哈希、`ldr w14,[x12,#0x10]` 比对键 ⇒
// 节点 = 下一条 +0x00 ／ 缓存哈希 +0x08 ／ 键(int id) +0x10 ／ 值(指针) +0x18。
// 查不到 ⇒ `0x14a09f4 mov x22, xzr`，紧接着 `0x14a0a8c ldr w8,[x22,#0x5c]` **不做空判**
// （`0x14a0a80` 只对 id==1 那条例外）⇒ 故障地址 0x5c，与 tombstone_25 逐字对上：
// "记录数组里有某个 id、哈希表里却没有"就是原生崩溃本身，不是别的。
//
// 所以两条都读：数组告诉我们"引擎解析到几条"，表告诉我们"认下来几条"，
// 两者之差同时解释闪退与不显示。一个字节都不写：每次解引用之前先过 `IsReadable`，
// 取不到就只写一行"取不到"，不猜、不重试。真在拆卸中读到野指针时，最坏结果只是
// 日志里一个没意义的整数。
constexpr uintptr_t kSingletonSlotOffset = 0x1bc28f0;
constexpr size_t kDataSourceOffset = 0x78;
constexpr size_t kRosterHolderOffset = 0x18;
constexpr size_t kRecordsBeginOffset = 0x18;
constexpr size_t kRecordsEndOffset = 0x20;
constexpr size_t kRecordIdOffset = 0xc;
// 25i 模式 4 的"改写落点"：那条 `str w1,[x0,#0xc]` 被换成 `str w1,[x0,#0x1c]` 之后，
// 98 只会出现在这里 ⇒ 看得见它 = 我们改的那条字节确实被执行了。
constexpr size_t kRecordAltIdOffset = 0x1c;
constexpr size_t kMapHeadOffset = 0x40;
constexpr size_t kMapCountOffset = 0x48;
constexpr size_t kMapLoadFactorOffset = 0x50;
constexpr size_t kNodeNextOffset = 0x00;
constexpr size_t kNodeKeyOffset = 0x10;
constexpr size_t kMaxProbedRecords = 4096;
// 引擎给搭档挂技能对象时写的那一格（`0x1314064: str x0,[x19,#0xd0]`）。
constexpr size_t kPartnerAbilityOffset = 0xd0;

// ── 选人页那枚锁头：判定式是 `orr w9,w25,w24`，**两个条件"或"起来**（逐条指令取证见
// evidence/round25/报告.md §16.11、§16.15）。
//
// 条件一（`w24`）= **唯一活着的那一半**：`0x821404` 起那段读的是 `bl 0x12afa64` 的返回值，而那条
//   getter 只有 `adrp x8,0x1bc2000 / ldr x8,[x8,#0x8f0] / cbz / ldr x8,[x8,#0x78] / ldr x0,[x8,#0x18] / ret`
//   ⇒ 返回的就是**上面那个名册持有者本身**；调用方接 `ldp x9,x10,[x0]` 再每次 +4 线性扫
//   ⇒ 这是一条 **int32 向量**，begin/end 在持有者的 +0x0/+0x8，容量在 +0x10（记录数组在
//   +0x18/+0x20，同一个对象的另一个成员）。扫到我们的 id ⇒ `w24=0`，扫完没有 ⇒ `w24=1`（上锁）。
//   这一条已经在机上读实过：99 条、首 0 末 97、98 命中 0 次 ⇒ 锁就是它按住的。
//
// 条件二（`w25`）= **已证伪为恒 0，不可能是锁**：`0x8213e0 ldrb w8,[x20,#0x160]` 为 0 就跳过、
//   `0x8212e4 b 0x821404` 更是整段绕开；即便跑进去，`0x107e554` 那次 find 的**每一条出口**
//   （含"没找到"经 `0x107e6d4 mov x20,xzr` 那条）都汇到 `0x107e6e8 mov x0,#1`，包装层
//   `0x184d25c` = `add x0,x0,#0x2b8 / bl 0x107e554 / cmp x0,#0 / cset w0,ne` ⇒ 恒为真，
//   回来 `0x8213f8 eor w25,w0,#1` ⇒ **w25 恒 0**。上一版探针在这个位置读出乱数
//   （`元素数 -7781683874293152832`）是因为漏了 `0x8213e8 ldr x8,[x25]` 那一次解引用：
//   真实链条是 `Q = *(*(模块+0x1b595c0))` → `manager = *(Q+0x38)` → 表 = `manager+0x2b8`。
//   所以这一半不再读、也不再提：它查的那张表按字符串建，键与搭档无关。
//
// 下面那个全局槽位现在只剩一件事在用（读引擎此刻的语言，见 `EngineLanguage`）。
constexpr uintptr_t kEngineGlobalSlotOffset = 0x1b595c0;
constexpr size_t kIdVectorBeginOffset = 0x0;
constexpr size_t kIdVectorEndOffset = 0x8;
constexpr size_t kIdVectorCapacityOffset = 0x10;
// 剪枝那道闸的三个输入（`0xb083ec..0xb08454`，逐条取自取证文件；机制见 §16.15）。
// 整段只在 `0xe3a39c` 返回真时才跑，它读两字节做一个 `orr`：一个全局字节 + 一条对象上的字节。
constexpr uintptr_t kPruneGlobalByteSlotOffset = 0x1b59aa8;  // 0xe3a3a0 `ldr x8,[x8,#0xaa8]`
constexpr size_t kPruneGateDerefOffset = 0x28;               // 0xb083fc `ldr x8,[x8,#0x28]`
constexpr size_t kPruneGateBaseOffset = 0x30;                // 0xb08400 `add x0,x8,#0x30`
constexpr size_t kPruneGateByteOffset = 0x67;                // 0xe3a3a4 `ldrb w9,[x0,#0x67]`
constexpr size_t kRecordPruneFlagOffset = 0x10;              // 0x961ddc `ldr w8,[x19,#0x10]`

bool ReadPointerAt(uintptr_t address, uintptr_t &out) {
    out = 0;
    if (address == 0 || !mem::ProcMaps::IsReadable(address, sizeof(uintptr_t))) return false;
    out = *reinterpret_cast<const uintptr_t *>(address);
    return out != 0;
}

bool ReadIntAt(uintptr_t address, int32_t &out) {
    if (address == 0 || !mem::ProcMaps::IsReadable(address, sizeof(int32_t))) return false;
    out = *reinterpret_cast<const int32_t *>(address);
    return true;
}

bool ReadLongAt(uintptr_t address, int64_t &out) {
    if (address == 0 || !mem::ProcMaps::IsReadable(address, sizeof(int64_t))) return false;
    out = *reinterpret_cast<const int64_t *>(address);
    return true;
}

bool ReadByteAt(uintptr_t address, uint8_t &out) {
    if (address == 0 || !mem::ProcMaps::IsReadable(address, sizeof(uint8_t))) return false;
    out = *reinterpret_cast<const volatile uint8_t *>(address);
    return true;
}

bool ReadFloatAt(uintptr_t address, float &out) {
    if (address == 0 || !mem::ProcMaps::IsReadable(address, sizeof(float))) return false;
    out = *reinterpret_cast<const float *>(address);
    return true;
}

// 把内存里连续的一段原样抄成 hex，交给主机与取证文件逐字节对比。
// 任何一格读不到就整体作废（返回空串）—— 半份转储比没有转储更容易骗人。
std::string LiveBytesHex(uintptr_t address, size_t length) {
    std::string out;
    out.reserve(length * 2);
    for (size_t i = 0; i < length; ++i) {
        uint8_t byte = 0;
        if (!ReadByteAt(address + i, byte)) return {};
        out += std::format("{:02x}", byte);
    }
    return out;
}

// 读引擎里一个 libc++ `std::string`：短串（首字节最低位为 0）长度 = 首字节>>1、数据就在 +1；
// 长串（最低位为 1）长度在 +8、数据指针在 +0x10。逐字节先过 `IsReadable`；任一字节读不到
// 就整体作废返回 false —— 打半截的名字比不打更容易骗人。超过 48 字节只截前 48。
bool ReadEngineString(uintptr_t address, std::string &out) {
    out.clear();
    uint8_t tag = 0;
    if (address == 0 || !ReadByteAt(address, tag)) return false;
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
    if (length > 48) length = 48;
    out.reserve(length);
    for (size_t i = 0; i < length; ++i) {
        uint8_t byte = 0;
        if (!ReadByteAt(data + i, byte)) return false;
        out.push_back(static_cast<char>(byte));
    }
    return true;
}

// ── 引擎此刻用的语言 ───────────────────────────────────────────────────────
// 显示链按语言分两份来源（见上面 `PartnerNameProbe` 那段与 §16.15），所以名字钩子要先问
// "引擎现在是哪种语言"。这一格不是猜的，是三条指令读出来的：
//   `0x81073c adrp x24,0x1b59000` / `0x810748 ldr x24,[x24,#0x5c0]` ⇒ x24 = 全局总管槽
//   `0x8107e4 ldr x8,[x24]` ⇒ 再解一层才是那个对象
//   `0x8107f0 add x1,x8,#0xe8` ⇒ 交给 `0x1a329d0`（std::string 拷贝构造）
// 同一条链在 `0x810824` 又走一次，`0x79e46c..0x79e470` 是第三个见证（`ldr x8,[x8,#0x5c0]`
// ⇒ `ldr x8,[x8]` ⇒ 取 `+0x10`）⇒ 语言码 = `*(*(模块+0x1b595c0) + 0xe8)` 那条 std::string。
// 取值就是 `assets/tl/` 那四个目录名加英文本体：`en / ja / ko / zh-Hans / zh-Hant` ——
// `0x810854..0x810864` 那条兜底在栈上就地拼了一个短串 `"en"`（`strb w8=4` 即标签 4 =
// 长度 2、`mov w9,#0x6e65` 即 'e','n'），这正是"查不到就是英文"的官方写法。
constexpr size_t kLanguageStringOffset = 0xe8;

// 读不到（全局槽还没建 / 那条串读不出）⇒ 返回空串，由调用方决定退成哪一份。
std::string EngineLanguage() {
    const uintptr_t base = HookManager::Instance().GetLibBase();
    uintptr_t global = 0;
    uintptr_t object = 0;
    if (base == 0 || !ReadPointerAt(base + kEngineGlobalSlotOffset, global) ||
        !ReadPointerAt(global, object)) {
        return {};
    }
    std::string language;
    return ReadEngineString(object + kLanguageStringOffset, language) ? language : std::string();
}

// ── 逐只暂停（#137 的退路）─────────────────────────────────────────────────────
// `disabled_ids` = 逗号分隔的 id 串（`104` / `102,104`），空串 = 一只都不停（默认，
// 与上一版逐字节一致）。只解析一次：这一格与其余开关同一口径 = 只在装钩子那一刻读一次，
// 改完要重启本进程才生效。
//
// **写错不猜**：任何一个片段不是纯十进制数字、或越出引擎会问的那一段
// （`kPartnerAskIdMin..kPartnerAskIdMax`）⇒ 整串作废（返回空表 = 一只都不停）并 warn 一次。
// 这一格是退路，把"104"误读成"停掉了 14"或者停错别的角色，比"根本没停"糟得多。
const std::vector<int> &DisabledIds() {
    static const std::vector<int> ids = [] {
        std::vector<int> out;
        const std::string_view value = CustomPartners::Instance().DisabledIdsConfig();
        if (value.empty()) return out;
        std::vector<int> parsed;
        size_t cursor = 0;
        while (cursor <= value.size()) {
            const size_t comma = value.find(',', cursor);
            const std::string_view token =
                value.substr(cursor, comma == std::string_view::npos ? std::string_view::npos
                                                                    : comma - cursor);
            cursor = comma == std::string_view::npos ? value.size() + 1 : comma + 1;
            if (token.empty()) continue;  // `102,,104` 这种空片段当作没写
            int id = 0;
            const auto *first = token.data();
            const auto *last = token.data() + token.size();
            const auto result = std::from_chars(first, last, id);
            if (result.ec != std::errc{} || result.ptr != last ||
                id < cfg::partners::kPartnerAskIdMin || id > cfg::partners::kPartnerAskIdMax) {
                ARC_LOGW("逐只暂停：`disabled_ids`=%.*s 里这一段 %.*s 不是 0..%d 的数字"
                         " ⇒ 整串作废、一只都不停（宁可不停，也不要停错角色）。"
                         "要停某一只请写成 `104` 或 `102,104` 这种纯数字",
                         static_cast<int>(value.size()), value.data(),
                         static_cast<int>(token.size()), token.data(),
                         cfg::partners::kPartnerAskIdMax);
                return out;
            }
            if (std::find(parsed.begin(), parsed.end(), id) == parsed.end()) {
                parsed.push_back(id);
            }
        }
        return parsed;
    }();
    return ids;
}

// 名册里我们那几条记录的 id —— 闸门按 id 逐格开，所以这份列表就是"要动哪几格"。
//
// 这一份同时是**逐只暂停的落点**（`disabled_ids`，#137）：停用的那一号在这里就被筛掉，
// 于是名册不追加它的记录、闸门不为它写字节、构造不抬升、名字不注入、解锁名单不注、
// 能力表也不认它 —— 角色整个不出现，回到"我们没有这只"的样子。判据只在这一处筛，
// 八个调用点自动一起生效，不留"记录还在但名字没了"那种半停状态。
const std::vector<int> &CustomIds() {
    static const std::vector<int> ids = [] {
        std::vector<int> out;
        const Json extras = Json::parse(kExtraPartnerRecords, nullptr, false);
        if (!extras.is_array()) return out;
        const auto &disabled = DisabledIds();
        for (const Json &record : extras) {
            if (!record.is_object() || !record.contains("character_id") ||
                !record.at("character_id").is_number_integer()) {
                continue;
            }
            const int id = record.at("character_id").get<int>();
            if (std::find(disabled.begin(), disabled.end(), id) != disabled.end()) {
                ARC_LOGI("新增角色：id %d 被配置里的 `disabled_ids` 停用 ⇒ 这一号整个不出现"
                         "（名册/闸门/构造/名字/解锁名单/能力都不带它），其余角色照旧",
                         id);
                continue;
            }
            out.push_back(id);
        }
        return out;
    }();
    return ids;
}

// 自证要盯的那个 id（取第一条）；同样从内嵌记录里取，不留第二份字面量。
int ProbeWantedId() {
    const auto &ids = CustomIds();
    return ids.empty() ? -1 : ids.front();
}

// 这个 id 是不是我们内嵌的那几条记录之一 —— 功能路径（抬返回值、注解锁名单）都用它做
// 判据，官方那 99 个 id 一个都不碰。同样从内嵌记录里取，不留第二份字面量。
bool IsCustomId(int id) {
    const auto &ids = CustomIds();
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

// ── 能力标记（#136）：这一号自己声明"选中我时要跑哪几项**我们实现**的能力"────────
// 表由生成器从 manifest 的 `abilities` 落成（`data/CustomPartnerRoster.inc` 里
// `kEmbeddedAbilities`），一条都没标就是空表 ⇒ 下面两问对任何 id 都答"没有"，
// 自动播放与自制血条就都回到各自配置里那颗单 id 开关（= 这一版之前的行为）。
//
// 为什么只认 `CustomIds()` 里还在的那些号：被 `disabled_ids` 停用的那一号整个不出现，
// 能力跟着归零，免得留下"角色没了但选中它还在开自动播放"这种说不清的中间态。
// 而官方那 99 个 id 既不在表里、也不在 `CustomIds()` 里 ⇒ 恒为 false，一个字都不碰。
constexpr uint32_t kKnownAbilityBits = cfg::partners::kAbilityAutoplay |
                                       cfg::partners::kAbilityCustomGauge |
                                       cfg::partners::kAbilityCustomGaugeHard;

uint32_t AbilityFlags(int id) {
    if (!IsCustomId(id)) return 0;
    uint32_t flags = 0;
    for (const auto &entry : ::kEmbeddedAbilities) {
        if (entry.character_id != id) continue;
        // 生成表里出现了我们不认识的位 ⇒ 生成器与这两个常量对过账了，这里只兜"手改生成物"
        // 那种事故：warn 一次、把不认识的位丢掉，按"没有这个能力"走（宁可不 Effect，
        // 也不要凭一个说不清的位去动引擎）。
        const uint32_t unknown = entry.flags & ~kKnownAbilityBits;
        if (unknown != 0) {
            static std::atomic<bool> warned{false};
            if (!warned.exchange(true, std::memory_order_relaxed)) {
                ARC_LOGW("能力表：id %d 带了我们不认识的位 0x%x（只认 0x%x=自动播放、"
                         "0x%x=自制血条（融合）、0x%x=自制血条（困难））"
                         " ⇒ 这一位按『没有这个能力』处理，其余位照旧。"
                         "生成表是 `tools/gen_custom_partners.py` 从 manifest 落的，请核对生成物",
                         id, unknown, cfg::partners::kAbilityAutoplay,
                         cfg::partners::kAbilityCustomGauge,
                         cfg::partners::kAbilityCustomGaugeHard);
            }
        }
        flags |= (entry.flags & kKnownAbilityBits);
    }
    return flags;
}

// 那几位能力的人话名字（只给日志用，判据一律走下面那两条成员函数）。
std::string AbilityNames(uint32_t flags) {
    std::string out;
    if (flags & cfg::partners::kAbilityAutoplay) out += "autoplay";
    if (flags & cfg::partners::kAbilityCustomGauge) {
        if (!out.empty()) out += "+";
        out += "custom_gauge";
    }
    if (flags & cfg::partners::kAbilityCustomGaugeHard) {
        if (!out.empty()) out += "+";
        out += "custom_gauge_hard";
    }
    return out;
}

// ── 语言锁（#132）────────────────────────────────────────────────────────────
// 这张表由生成器从 manifest 的 `require_language` 生成（`data/CustomPartnerRoster.inc`），
// 一条都没标就是空表 ⇒ 下面两问对任何 id 都答"不锁"，行为与今天逐字节一致。
std::string_view RequiredLanguage(int id) {
    for (const auto &entry : ::kEmbeddedLanguageLocks) {
        if (entry.character_id == id) return entry.require_language;
    }
    return {};
}

bool EqualIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

// 主语言那一小段：`zh-Hans` ⇒ `zh`、`en_US` ⇒ `en`。
std::string_view PrimarySubtag(std::string_view text) {
    const size_t cut = text.find_first_of("-_");
    return cut == std::string_view::npos ? text : text.substr(0, cut);
}

bool MatchesLanguage(std::string_view language, std::string_view required) {
    if (language == required) return true;
    // 要求那一格自己带了地区（`zh-Hans`）⇒ 只认整串相等：繁体的机器不能算命中简体的要求。
    if (required.find_first_of("-_") != std::string_view::npos) return false;
    return EqualIgnoreCase(PrimarySubtag(language), required);
}

// 这一颗此刻是不是被语言挡着。**三层都不成立才动手**：
//   ① 这条 id 自己标了 `require_language`（没标 ⇒ 与今天一样，注入）；
//   ② config 的 `allow_language_lock` 开着（关掉 ⇒ 整张表不看，这是退路）；
//   ③ 引擎语言**读到了**而且对不上那一份。
// 「对不上」这一步以前是 `language != required` 的精确相等，那是缺陷 a 的一种可能形状：
// 档案里那一格写的是 `"en"`，而英文那一份我们**从没在真机读到过**（APK 里没有
// `assets/tl/en.mo`，`0x810854..0x810864` 那条兜底合成的才是 `"en"`；`+0xe8` 真机上
// 到底躺着 `en` 还是 `en-US`、`EN`，没人看过）。要求是 `en` 而读到 `en-US` ⇒ 英文机器
// 照样被判成"不是英文"⇒ 切了语言还是点不动，与他报的那句一字不差。
// 现在只在**要求那一格没写地区**时去掉地区尾巴比（并忽略大小写）：
//   `en` ← `en` / `en-US` / `EN` / `en_GB` 都算对上（英文就是英文）；
//   `zh-Hans` / `zh-Hant` 这种带了地区的仍按整串精确比 —— 引擎给得出这两份，
//   都比到 `zh` 就等于繁体能解锁简体的要求，那是往"该锁的没锁"方向错。
// 仍然不猜同义词（`english` 这种串不认）：认出来的错法是"锁没生效"，认不出来的错法是
// "点不动"，后者才是他已经在报的那一侧；要放宽就改档案那一格，不改判据。
// 为什么 ③ 读不到要放行（fail-open，这条没变）：`EngineLanguage` 走"全局槽 → 解一层 →
// +0xe8 那条串"，解锁名单这一次赋值完全可能跑在装载之前。把"读不到"当成"非英文"，代价是
// 角色在一台语言正常的机器上永远点不动 —— 比"锁没生效"严重得多，所以宁可当"没锁"，
// 并把这一格单独 warn 出来（只 warn 一次，别每次赋值都刷）。
bool LockedByLanguage(int id) {
    const std::string_view required = RequiredLanguage(id);
    if (required.empty() || !CustomPartners::Instance().AllowLanguageLock()) return false;
    const std::string language = EngineLanguage();
    if (language.empty()) {
        static std::atomic<bool> warned{false};
        if (!warned.exchange(true, std::memory_order_relaxed)) {
            const std::string want(required);
            ARC_LOGW("语言锁：id %d 标了「只在 %s 解锁」，但引擎此刻的语言没读到 ⇒ 按『不锁』处理"
                     "（角色照常可用）。读到语言之后这一判据会自动生效。",
                     id, want.c_str());
        }
        return false;
    }
    // 每个进程第一次判的时候把**原串**抄一行出来：光看"锁没锁"分不出归一有没有起作用，
    // 而这一串正是上面那条取证缺口。限量一条，不刷日志。
    static std::atomic<bool> reported{false};
    if (!reported.exchange(true, std::memory_order_relaxed)) {
        const std::string want(required);
        ARC_LOGI("语言锁：引擎此刻语言读到原串=「%s」，档案要求=「%s」⇒ %s"
                 "（这一行每个进程只打一次，用来核英文那一份到底写成什么形状）",
                 language.c_str(), want.c_str(),
                 MatchesLanguage(language, required) ? "对得上（不锁）" : "对不上（扣下）");
    }
    return !MatchesLanguage(language, required);
}
// 我们那几条记录的**显示名来源**。官方 99 条的 `search_strings` 顺序口径是
// `[zh-Hans, ja, ko]`（round23 档案逐条数过），所以这三份就是中文/日文/韩文那三份；
// **英文名不在记录里** —— 它在显示链那条 switch 的 msgid 上，而 `assets/tl/` 里没有
// 我们这个 id 的 msgid（也不该硬塞：`.mo` 是官方资产）⇒ 英文那一份由生成器单独内嵌
// 成 `kEmbeddedDisplayNamesEn`，manifest 少填 `display_name_en` 会在生成阶段直接 FAIL。
// 取不到就是空 ⇒ 名字钩子对那个 id 不生效，回到官方那份空白。
const std::vector<std::pair<int, std::vector<std::string>>> &CustomNameVariants() {
    static const std::vector<std::pair<int, std::vector<std::string>>> names = [] {
        std::vector<std::pair<int, std::vector<std::string>>> out;
        const Json extras = Json::parse(kExtraPartnerRecords, nullptr, false);
        if (!extras.is_array()) return out;
        for (const Json &record : extras) {
            if (!record.is_object() || !record.contains("search_strings")) continue;
            const Json &strings = record.at("search_strings");
            if (!strings.is_array()) continue;
            std::vector<std::string> texts;
            for (const Json &text : strings) {
                if (text.is_string()) texts.push_back(text.get<std::string>());
            }
            if (!texts.empty()) {
                out.emplace_back(record.at("character_id").get<int>(), std::move(texts));
            }
        }
        return out;
    }();
    return names;
}

// `index` 越界或那份是空串 ⇒ 空串视图。
std::string_view CustomNameIn(int id, size_t index) {
    for (const auto &[name_id, texts] : CustomNameVariants()) {
        if (name_id != id) continue;
        return index < texts.size() ? std::string_view(texts[index]) : std::string_view();
    }
    return {};
}

std::string_view CustomNameEn(int id) {
    for (const auto &entry : ::kEmbeddedDisplayNamesEn) {
        if (entry.character_id == id) return entry.text;
    }
    return {};
}

// 按引擎此刻的语言挑那一份。`en` 与任何我们不认识的语言 ⇒ 英文名，这与官方一致
// （`.mo` 缺译文时引擎就交回 msgid 本体，而本体是英文）。
// **语言读不到 ⇒ 中文那一份**：这不是随手选的 —— 上一版在真机上交回的就是它，
// 万一这条链在某个时刻还没建起来，最坏情况是"看起来和昨天一样"，不会新造一个读数。
std::string_view CustomNameForLanguage(int id, std::string_view language) {
    if (language.empty()) return CustomNameIn(id, 0);
    if (language.starts_with("zh")) return CustomNameIn(id, 0);
    if (language == "ja") return CustomNameIn(id, 1);
    if (language == "ko") return CustomNameIn(id, 2);
    return CustomNameEn(id);
}

// ── 显示名钩子 ─────────────────────────────────────────────────────────────
// 引擎里"这个 id 叫什么"就是 `模块+0x17810A4` 这一张按 id 分派的表：入口
// `cmp w0,#0x63` 划定义域 0..99，半字跳表 `0x4ABB42` 选臂，每条臂把一条 msgid 字面量
// 交给本地化 `0x144B09C` 造出一个 std::string（x8 = 返回缓冲、w0 = id ⇒ C++ 侧签名
// 就是 `std::string f(int)`）。取证见 evidence/round25/报告.md §14.9：这张表 100 格里
// **只有 id 98 那一格是空串**，而且它和"id 越界"共用同一条臂 `0x178185C`
// （`assign("")`，连本地化都不走）⇒ 名册里那条 `search_strings` 喂不进这条显示链。
// 所以这一层不做数据注入、只换那一个 id 的返回值：是我们的 id ⇒ 按引擎此刻的语言交回
// 那一份名字（中文「大肥鱼」/ 英文 "DeepSeek flash"，来源与选择规则见 `CustomNameVariants`
// 与 `EngineLanguage`），其余 99 个 id 一个字节都不动、原函数照常执行。
//
// 装之前的指纹（逐条取自取证文件 `libcocos2dcpp.so`，sha256 143e1c8b…3bb23）：
//   +0x00 `sub sp,sp,#0x40` ／ +0x1c `cmp w0,#0x63` ／ +0x30 `adrp x9,0x4ab000`
//   +0x40 `ldrh w11,[x9,x8,lsl #1]`
// 四条里任何一条对不上 ⇒ 内存里跑的不是我们取证的这段 ⇒ 一个字节都不动、钩子不装。
constexpr std::array<uint32_t, 4> kNameEntrySignature{0xd10103ff, 0x71018c1f, 0xd0ff6949,
                                                      0x7868792b};
constexpr std::array<uint32_t, 4> kNameEntrySignatureOffsets{0x00, 0x1c, 0x30, 0x40};

std::atomic<unsigned> g_name_total{0};
std::atomic<unsigned> g_name_custom{0};
std::atomic<unsigned> g_name_no_language_reads{0};

// 定义在解锁名单那一段之后（它要拿 `UnlockListSetterProbe` 的原函数指针去交回名单）。
bool SyncUnlockListForLanguage(const char *reason, const std::string &language);
// 定义在名册哈希表那一段之后（它要 `UnlockListVectorAddress()` 与那套节点偏移）。
uintptr_t RecordPointerForId(int id);

std::string PartnerNameProbe(int id) {
    // 先问语言再挑那一份 —— 官方每个名字都是这么分的（`.mo` 按语言把同一条 msgid 译成
    // 五份），我们不动 `.mo`，所以这一层自己按 `+0xe8` 那个语言码选。
    const std::string language = EngineLanguage();
    // 语言切过之后把解锁名单同步过去（判据与退路见 `SyncUnlockListForLanguage`）。
    // 选这里当触发点是因为它跑在引擎自己的线程上、而且每次画选人页都会被问到；
    // 语言没变时那一条第一句就返回，一个字节都不写。
    SyncUnlockListForLanguage("显示名钩子", language);
    std::string_view custom = CustomNameForLanguage(id, language);
    if (custom.empty()) {
        // 这一份缺（比如 manifest 只填了中文却切到韩文）⇒ 退回英文，再退回第一条，
        // 都空才算"这个 id 我们不接管"。宁可给一个错语言的真名字，也不给空白。
        custom = CustomNameEn(id);
        if (custom.empty()) custom = CustomNameIn(id, 0);
    }
    const unsigned total = g_name_total.fetch_add(1, std::memory_order_relaxed) + 1;
    if (custom.empty()) {
        return CALL_ORIG(PartnerNameProbe, id);
    }
    const unsigned n = g_name_custom.fetch_add(1, std::memory_order_relaxed) + 1;
    const std::string out(custom);
    // 调用次数很多（选人页每格、每次刷新都要），只在前 3 次打一行，避免刷日志。
    if (n <= 3) {
        ARC_LOGI("显示名钩子：id=%d 第%u次（本进程共问过 %u 次）｜ 语言=%s ⇒ 交回「%s」｜ "
                 "调用者偏移=模块+0x%x",
                 id, n, total, language.empty() ? "(读不到，退回名册第一条)" : language.c_str(),
                 out.c_str(),
                 static_cast<unsigned>(reinterpret_cast<uintptr_t>(
                     __builtin_return_address(0)) -
                     HookManager::Instance().GetLibBase()));
    }
    // 语言链读不通是"名字会一直停在中文那一份"的那种慢性故障，只在头三次喊，
    // 免得每格都刷。
    if (language.empty()) {
        const unsigned misses = g_name_no_language_reads.fetch_add(1, std::memory_order_relaxed) + 1;
        if (misses <= 3) {
            ARC_LOGW("显示名钩子：语言链（模块+0x%zx → 解一层 → +%zx）读不到 ⇒ 名字先按中文那一份交"
                     "（第%u次）",
                     kEngineGlobalSlotOffset, kLanguageStringOffset, misses);
        }
    }
    return out;
}

// ── 已解锁名单：把我们的 id 注进引擎**自己的那一次写入** ──────────────────────
// 选人页那枚锁头的唯一活输入是"当前选中的 id 在不在一条 int32 向量里"（`0x821450
// orr w9,w25,w24`，`w25` 恒 0 的证明见上面条件常量的注释）。这条向量全库只有一个
// 写入 API：`模块+0xB08360(dst, src)`（取证 evidence/round25/报告.md §16.15）：
//
//   `+0x20 mov x20,x1` ／ `+0x24 mov x19,x0` ／ `+0x28 cmp x0,x1`（自赋值短路）
//   `+0x34 ldp x1,x2,[x20]` ／ `+0x3c bl 0x151E638`  ⇒ `dst->assign(src->begin, src->end)`
//   `+0x40 ldp x21,x8,[x19] / sub / asr #2 / cmp #1 / b.hi` ⇒ assign 完**元素数 ≤ 1 就
//     整条重写成种子 `{0,1}`**（`+0x54 mov w0,#8 / bl _Znwm`，一格两元 ⇒ size==capacity）
//   `+0x160 add x0,sp,#0x20 / +0x164 mov x1,x20 / +0x168 bl 0x1525218` ⇒ 从 **src** 复制
//     一份临时副本，交给 `0x18EE348`（同一次调用还配了 `*(模块+0x1b595c0)+0x8` 和由
//     `*(模块+0x1bc0458)` 推出的一个 id）。
//   这一条**只证明"注进 src 的东西会被引擎自己带走"**；它最终落不落存档、那两个键是不是
//   `ac_v`/`ac_k`，本轮没有复算 ⇒ 记为未证实。
//
// "持久化"那半句为什么收回（上一版注释里写着"引擎自己写成 UserDefault 的 ac_v/ac_k"）：
// 两条串确实在模块里各有一份（`模块+0x57a11b` 的 `ac_v`、`+0x554b8d` 的 `ac_k`，都带自己的
// NUL），但全量反汇编里**没有任何一条 adrp+add / adrp+ldr 指向这两个 VA**，各自只被一个重
// 定位指针项引用（文件偏移 `0x313f90`、`0x30e308`）。扫描器本身是可信的：同一次扫描里
// `Tairitsu`（`模块+0x53b787`）命中 17 次。⇒ 键名到 `0x18EE348` 那一跳是**推断**，不是读到的。
// 这一条不影响注入的正确性（tail 用 src 造副本是逐字节读到的），只影响"重开之后还在不在"
// ——那由真机日志那行 `seen_call/injected` 判：第二次开机若 `seen_call=false` 而 98 仍在名单
// 里，就是引擎自己读回来的；反之就得我们每趟注。
//
// 为什么注 src 而不是就地 append dst：`assign` 走的是"新元素数 > 容量 ⇒ `_Znwm` 恰好
// 那么多个字节 + memcpy + `_ZdlPv` 旧的"（逐条读 `0x151E638` 头 40 条），而两个生产者
// 写完就是 size==capacity ⇒ 任何一次 `push_back` 都会换掉引擎正在用的那块缓冲。
// 反过来 `assign` **只读 src、不接管 src 的缓冲**（复制），所以我们可以在栈上给一份
// 临时向量，用完自己析构 —— 不存在跨分配器释放。
//
// 三条护栏，逐条对应上面读到的事实：
//   ① dst 必须是选人页读的那一条：按 getter `0x12AFA64` 同一条链
//      `*(*(*(模块+0x1bc28f0)+0x78)+0x18)` 算一遍，算不到同一个地址就原样交回。
//      （8 个调用点里能定源的 6 个都把这条链的返回值直接当 dst，另两个是转发。）
//   ② src 空 ⇒ 一动不动：那是重置路径，不注也是 `{0,1}`，注了反而变成"98 独自解锁"。
//   ③ 名册预检没过 ⇒ 一动不动：98 的记录还没送到，名单里先有 98 就是"能解锁一个
//      造不出来的角色"，与我们已经钉住的那条顺序不变量（名册严格先于开闸）相反。
// 退路：`allow_unlock_list=false` ⇒ 这个钩子一个都不装，与上一版逐字节一致。
//
// libc++ 的 `std::vector<int32_t>` 在内存里就是三个指针（begin / end / end_capacity），
// 与 `+0x34 ldp x1,x2,[x20]` 的读法逐字对上。装钩子之前先用我们自己的 vector 现场验一次
// 这个布局（`UnlockVectorLayoutOk`），验不过就不装 —— 布局错了注进去的是野指针。
//
// 装之前的指纹（逐条取自取证文件 `libcocos2dcpp.so`，sha256 143e1c8b…3bb23）：
//   +0x00 `sub sp,sp,#0x80`   ／ +0x20 `mov x20,x1`（留下 src）
//   +0x24 `mov x19,x0`        ／ +0x28 `cmp x0,x1`（自赋值短路）
//   +0x34 `ldp x1,x2,[x20]`   ／ +0x3c `bl #0x151e638`（= 拿 src 的 begin/end 去 assign dst）
// 后两条是这一层最关键的两条：它们把这格钉成"确实是把 src 的两个指针喂给 assign 的那
// 个入口"，而不是恰好同址的别的什么函数。任何一条对不上 ⇒ 内存里跑的不是取证的那个入口
// ⇒ 一个字节都不动、钩子不装，代价只是角色仍然带锁（= 上一版的行为）。
constexpr std::array<uint32_t, 6> kUnlockSetterSignature{
    0xd10203ff, 0xaa0103f4, 0xaa0003f3, 0xeb01001f, 0xa9400a81, 0x942858a7};
constexpr std::array<uint32_t, 6> kUnlockSetterSignatureOffsets{0x00, 0x20, 0x24,
                                                               0x28, 0x34, 0x3c};

// round42：补挂引擎技能对象的那个入口 `0x1314030`。头 8 条（`sub sp,sp,#0x40` /
// `stp x29,x30,[sp,#0x20]` / `stp x20,x19,[sp,#0x30]` / `add x29,sp,#0x20` /
// `mrs x20,TPIDR_EL0` / `ldr x8,[x20,#0x28]` / `mov x19,x0` / `mov x0,sp`）钉死
// "x0 是记录、x1 是 std::string 引用"；另外三格钉死落点（`+0x34` 是
// `str x0,[x19,#0xd0]`）与工厂（`+0x2c` 是 `bl 0x908268`）。
constexpr std::array<uint32_t, 8> kAbilityAttachSignature{
    0xd10103ff, 0xa9027bfd, 0xa9034ff4, 0x910083fd,
    0xd53bd054, 0xf9401688, 0xaa0003f3, 0x910003e0};
constexpr std::array<uint32_t, 3> kAbilityAttachExtra{0x941c7a5f, 0x97d7d083, 0xf9006a60};
constexpr std::array<uint32_t, 3> kAbilityAttachExtraOffsets{0x24, 0x2c, 0x34};
// 补挂入口的绝对地址（0 = 本版本未取证/指纹对不上 ⇒ 一个技能都不挂）与被走过几次。
std::atomic<uintptr_t> g_ability_attach_va{0};
std::atomic<unsigned> g_ability_attach_calls{0};
std::atomic<unsigned> g_ability_attached{0};
// 补挂总次数的上限。正常情况下一只角色挂一次就稳了（`+0xd0` 从此非 0）；给一个上限是为了
// 万一有东西反复把它清回 0 时不会无限漏对象 —— 那时宁可没技能，也不要把内存吃光。
constexpr unsigned kAbilityAttachBudget = 32;

struct RawIdVector {
    const int32_t *begin;
    const int32_t *end;
    const int32_t *capacity;
};

static_assert(sizeof(std::vector<int32_t>) == sizeof(RawIdVector));

std::atomic<unsigned> g_unlock_injected{0};
std::atomic<bool> g_unlock_seen_call{false};
// 语言锁（#132）扣下过几次：这一格非零 = "有一次赋值确实是因为语言对不上才没注"，
// 与"注入 0 次"那种静默的早退分开数，真机上才能一眼看出锁到底是我们给的还是引擎本来就没解锁。
std::atomic<unsigned> g_unlock_language_locked{0};
// 补号被走过几次（判据在下面 `RepairRecordIdsByMap` 那一段）。补没补上都由那一条自己报；
// 这一格只回答"日志被限量截掉之后，它总共还来过几次"。
std::atomic<unsigned> g_record_id_repair{0};

// 解锁名单钩子是否真的挂上了（指纹、布局、注册三关都过）。语言变了之后要**主动**把名单
// 同步回去，那一步走的是原函数，所以得先知道原函数是不是我们手里这一份。
std::atomic<bool> g_unlock_hook_installed{false};
// 最近一次「名单与引擎语言对齐」时的语言。哨兵值保证第一次比较必然不等。
std::mutex g_unlock_sync_mutex;
std::string g_unlock_synced_language = "\x01";
std::atomic<unsigned> g_unlock_synced{0};
std::atomic<unsigned> g_unlock_sync_skipped{0};

// ── 早退路一条一个计数器 ─────────────────────────────────────────────────────
// 为什么不能再只留"被护栏拦下"这一个数：25q 真机日志上那行是
// `本进程被叫到过 ｜ 注入 0 次 ｜ 被护栏拦下 0 次` —— 这一格**同时**兼容两种完全相反的来路：
//   ① dst 根本不是选人页那条向量（那我们的注入永远不会发生，角色带锁是**我们没注**）；
//   ② src 已经含 98（引擎自己把它带回来了 ⇒ 锁不在是**本该如此**，且说明活得过重开）。
// 分开数之后，同一条日志就能把这两支判掉，不用再花一轮真机。
enum UnlockEarlyReturn {
    // dst 不是选人页那条 —— 含"链条还没建起来（算不出地址）"与"指针参数是空的"：
    // 一个空 dst 同样不可能是选人页那条向量，归到这里最省。
    kReturnDstNotSelectPage = 0,
    kReturnSrcShapeRejected = 1,
    kReturnSrcEmpty = 2,
    kReturnRosterNotReady = 3,
    // src 已经含我们的 id ⇒ 不需要注。这一条是**好消息**，不是护栏：它意味着名单里
    // 已经有 98 了，只是这一次不是我们补的。
    kReturnSrcAlreadyHasOurs = 4,
    kUnlockEarlyReturnCount = 5,
};
constexpr std::array<const char *, kUnlockEarlyReturnCount> kUnlockEarlyReturnNames{
    "dst 不是选人页那条", "src 三个指针读法不成立", "src 是空的（重置路径）",
    "名册预检还没过", "src 已经含我们的 id"};
std::array<std::atomic<unsigned>, kUnlockEarlyReturnCount> g_unlock_early_returns{};

// 数一次，返回"这是这条路第几次"。日志只打每条路的前 3 次：这一格在开机时被叫到的次数
// 由引擎自己的装载顺序决定（8 个调用点），全打会淹掉后面几行。
unsigned NoteUnlockEarlyReturn(UnlockEarlyReturn path) {
    return g_unlock_early_returns[static_cast<size_t>(path)]
               .fetch_add(1, std::memory_order_relaxed) +
           1;
}

// 选人页读的那条向量在内存里的地址；链条没建起来 ⇒ 0。
uintptr_t UnlockListVectorAddress() {
    const uintptr_t base = HookManager::Instance().GetLibBase();
    uintptr_t singleton = 0;
    uintptr_t source = 0;
    uintptr_t holder = 0;
    if (base == 0 || !ReadPointerAt(base + kSingletonSlotOffset, singleton) ||
        !ReadPointerAt(singleton + kDataSourceOffset, source) ||
        !ReadPointerAt(source + kRosterHolderOffset, holder)) {
        return 0;
    }
    return holder;
}

// 引擎的记录数组里 `+0xc` **实际读到过**的那些号（定义在下面 `WalkRecordArray` 旁边）。
// 同时回答"这张表能不能用来筛"（`usable`）：只有走通**并且**数组已经认下我们第一号的时候
// 才可用 —— 那意味着装载已经过完我们这一批。开机头几次赋值不是这种状态（round28 实测：
// 第一次赋值在 41.6s，那会儿连名册数据源都还没建，44.4s 才轮到构造抬升）⇒ 那时不筛，
// 照老规矩全补。筛错方向的代价不对称：多一块白块可以再来一轮，把已经能玩的 98 摘掉是倒退。
std::vector<int> RosterPresentIds(bool &usable);

// 把我们那几条记录自己那一格 `+0xc` 补成它在名册里带的那个号（判据与退路定义在下面
// 哈希表走查旁边，取证见 `evidence/round24/引擎机制调研.md` §3.3）。要写的那条记录是从
// **名册那张"按 id 查记录"的表**里拿的，不是从数组下标猜的 ⇒ 写完引擎按这个号查表一定还
// 查得到同一颗，不会把 `0x14a0a8c` 那次空指针闪退的路打开。补不成就是白块留着，官方那
// 99 颗一个字节都不动。
void RepairRecordIdsByMap(const char *reason);

// round42：按 id 从**引擎的记录数组**（`holder+0x18/+0x20`）里取记录指针（只读）。
// 与 `RecordPointerForId`（名册哈希表）不是同一层：引擎给搭档挂技能时走的是**数组**这一层
// （解析函数 `0xFEC678` 在 `0xFEC780` 起 `ldp x8,x9,[x0,#0x18]` 线性扫、比较 `[记录+0xc]`），
// 所以我们补挂技能必须用这一层，数组里没有就是"引擎会退到哨兵"，那时一个字节都不动。
uintptr_t ArrayRecordForId(int id);

// round42：给名册里带着引擎技能键的那几号补挂技能对象（判据、退路与日志见定义处）。
void AttachEngineAbilities(const char *reason);

// round31：把 `Partner::Init` 真身最前面那两件事按引擎自己的写法补做到对象上 ——
// `+0xc = id`，再跑一次「按 id 拼六条立绘路径」的构建器（模块+0x19eefc8）。真机跑的那份
// 旧实现是"先查范围、不合法直接返回"，所以 id≥100 这两件事一件都没做过：数组里那几条
// `+0xc` 全是 0（round30 日志尾巴 `#100=0…`），六条立绘路径也从来没拼过 ⇒ 选人页按 id
// 认领不到素材，画成白块（不是官方那种"未知头像"，是空路径）。
// round33：r31 拿"名册表里这个键自洽"当闸门，真机上一次都没过 —— 时间线（r30 日志）是
// 搭档池构造在 22:42:38.797、`char/characters.json` 第一次打开在 22:43:02.174 ⇒ Init 那
// 一刻表必然还不存在，`map_count == 0` 直接返回。这一版把闸门换成顺序保证：`feature_lift`
// 已要求 `RosterPreflightOk()`（合并后的名册已备好、我们的号都在里面），选人页过滤器查表前
// 那条 `bl 0x185207c` 才把表建起来 ⇒ 等到按 `+0xc` 查的时候键一定在。`map_ok` 只留作观测。
// 判据与退路定义在下面 `FillPartnerIdentity` 旁边，这里只给出形状。
struct PartnerIdentityFill {
    bool map_ok = false;      // 观测：Init 那一刻名册表是否已建且这个键自洽（通常还没建）
    bool id_changed = false;  // 这一趟把 `+0xc` 改写成了 id
    bool id_ok = false;       // 写后复读 `+0xc == id`
    bool reset_called = false;
    bool first_path_ok = false;
    std::string first_path;   // 构建器跑完后 `+0x18` 那条字符串的实读
};
PartnerIdentityFill FillPartnerIdentity(void *self, int id, uintptr_t module_base,
                                        uint32_t reset_va);

// 名单的合并规则只有一份：引擎自己赋值时走它，语言变了之后我们主动同步时也走它。两处口径
// 必须逐字相同，否则「注入时按中文扣掉」与「同步时按英文补回」会算出两份不一样的名单。
struct UnlockMerge {
    std::vector<int32_t> merged;
    std::string added;    // 这一趟补进去的 id
    std::string locked;   // 被语言锁摘掉的 id
    std::string skipped;  // 被白块保险摘掉的 id
    bool roster_usable = false;
};

void BuildUnlockMerge(const int32_t *begin, const int32_t *end, UnlockMerge &out) {
    out.merged.reserve(static_cast<size_t>(end - begin) + CustomIds().size());
    out.merged.assign(begin, end);
    // 白块保险（#144）：只把"引擎记录数组里确实有一条 `+0xc` 就是这个号"的号留在名单里。
    // 走查这一格有两个用处：① 补号到底落没落，看这一格的实读；② 落不下就别把这个号当
    // "已解锁"交给引擎（选人页那颗格子认领不到素材，只会是块白块）。
    // 数组还没轮到我们的时候不筛（判据在 `RosterPresentIds` 上面那一段）。
    const std::vector<int> roster_ids = RosterPresentIds(out.roster_usable);
    for (const int id : CustomIds()) {
        // 定义域 = 引擎会问的那些 id（0..199），**不是**跳板表那 101 格。
        // 拿表长当上界是 27 轮之前的一处真错：100 号往后引擎照样问、照样能抬进数组，
        // 但这一句会把它们从"可玩名单"里跳过 ⇒ 上屏了却永远挂着锁（选人页点不动）。
        if (id < cfg::partners::kPartnerAskIdMin || id > cfg::partners::kPartnerAskIdMax) {
            continue;
        }
        if (LockedByLanguage(id)) {
            // 不只是"这一轮不注"：名单里要是已经有我们那颗（上一轮持久化回来的），
            // 也得摘掉 —— 否则语言锁只挡新的，锁不住已经进过名单的那一颗。
            out.merged.erase(std::remove(out.merged.begin(), out.merged.end(), id),
                             out.merged.end());
            out.locked += out.locked.empty() ? "" : ",";
            out.locked += std::to_string(id);
            continue;
        }
        if (out.roster_usable &&
            std::find(roster_ids.begin(), roster_ids.end(), id) == roster_ids.end()) {
            // 同一条口径：已经进过名单的那些颗，这一轮认领不到就一并摘掉。
            out.merged.erase(std::remove(out.merged.begin(), out.merged.end(), id),
                             out.merged.end());
            out.skipped += out.skipped.empty() ? "" : ",";
            out.skipped += std::to_string(id);
            continue;
        }
        if (std::find(out.merged.begin(), out.merged.end(), id) != out.merged.end()) continue;
        out.merged.push_back(id);
        out.added += out.added.empty() ? "" : ",";
        out.added += std::to_string(id);
    }
}

void UnlockListSetterProbe(void *dst, const RawIdVector *src) {
    const auto pass_through = [&] { CALL_ORIG(UnlockListSetterProbe, dst, src); };
    if (dst == nullptr || src == nullptr) {
        // 空指针参数不可能是"选人页那条向量"，并进第一条路；单独开一格数只会让日志更啰嗦。
        const unsigned n = NoteUnlockEarlyReturn(kReturnDstNotSelectPage);
        if (n <= 3) {
            ARC_LOGW("解锁名单钩子：dst/src 里有空指针（第%u次）⇒ 判作不是选人页那条，原样交回",
                     n);
        }
        pass_through();
        return;
    }
    g_unlock_seen_call.store(true, std::memory_order_relaxed);
    const uintptr_t wanted_vector = UnlockListVectorAddress();
    if (wanted_vector == 0 || dst != reinterpret_cast<void *>(wanted_vector)) {
        const unsigned n = NoteUnlockEarlyReturn(kReturnDstNotSelectPage);
        if (n <= 3) {
            ARC_LOGI("解锁名单钩子：dst=%p 不是选人页那条（%s，第%u次）⇒ 原样交回，不注",
                     dst, wanted_vector == 0 ? "链条还没建起来，算不出地址" : "算出来是另一个对象",
                     n);
        }
        pass_through();
        return;
    }
    // src 的形状按 assign 自己的读法核一遍：`begin <= end`、元素数不失控、缓冲真读得到。
    const size_t count = static_cast<size_t>(src->end - src->begin);
    if (src->end < src->begin || count > kMaxProbedRecords ||
        (src->capacity != nullptr && src->capacity < src->end) ||
        (count != 0 && !mem::ProcMaps::IsReadable(reinterpret_cast<uintptr_t>(src->begin),
                                                  count * sizeof(int32_t)))) {
        const unsigned n = NoteUnlockEarlyReturn(kReturnSrcShapeRejected);
        if (n <= 3) {
            ARC_LOGW("解锁名单钩子：src 的三个指针按 `ldp x1,x2,[x20]` 的读法不成立"
                     "（begin=%p end=%p capacity=%p，第%u次）⇒ 一动不动，免得给 assign 喂野指针",
                     reinterpret_cast<const void *>(src->begin),
                     reinterpret_cast<const void *>(src->end),
                     reinterpret_cast<const void *>(src->capacity), n);
        }
        pass_through();
        return;
    }
    if (count == 0) {
        // 重置路径：一动不动（护栏②）。
        const unsigned n = NoteUnlockEarlyReturn(kReturnSrcEmpty);
        if (n <= 3) {
            ARC_LOGI("解锁名单钩子：src 是空的（第%u次）⇒ 判作重置路径，一个字节都不注", n);
        }
        pass_through();
        return;
    }
    if (!CustomPartners::Instance().RosterPreflightOk()) {
        // 护栏③：名册里还没有我们那条记录 ⇒ 名单里先有 98 就是"能解锁一个造不出来的角色"。
        const unsigned n = NoteUnlockEarlyReturn(kReturnRosterNotReady);
        if (n <= 3) {
            ARC_LOGW("解锁名单钩子：名册预检还没过（第%u次，src %zu 条）⇒ 一个 id 都不注，"
                     "原样交回（这一格如果一直出现，说明装载比第一次资产打开还早）",
                     n, count);
        }
        pass_through();
        return;
    }
    UnlockMerge merge;
    // 先补号、再走查：白块保险只认 `+0xc` 的实读，而补号写的就是这一格。顺序反了 ⇒ 号写得
    // 对、名单却被自己的保险掏空，等于白改。
    RepairRecordIdsByMap("解锁名单赋值");
    AttachEngineAbilities("解锁名单赋值");
    BuildUnlockMerge(src->begin, src->end, merge);
    const std::vector<int32_t> &merged = merge.merged;
    const std::string &added = merge.added;
    const std::string &locked = merge.locked;
    const std::string &skipped = merge.skipped;
    const bool roster_usable = merge.roster_usable;
    // 这一次赋值算出来的名单就是「按此刻语言该有的样子」⇒ 记成已对齐，
    // 免得显示名钩子紧接着又重算一遍。
    {
        std::lock_guard lock(g_unlock_sync_mutex);
        g_unlock_synced_language = EngineLanguage();
    }
    if (!locked.empty()) {
        // 每次赋值都会走到这里，所以只报前 3 次（与其余早退路同一限量口径）。
        const unsigned n = g_unlock_language_locked.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 3) {
            const std::string language = EngineLanguage();
            ARC_LOGI("语言锁：引擎此刻语言=%s ≠ 要求 ⇒ id %s 不进解锁名单（第%u次）。"
                     "角色仍然出现在选人页，但带锁、点不动 —— 锁是引擎自己画的，"
                     "引擎里一个字节都没改",
                     language.c_str(), locked.c_str(), n);
        }
    }
    if (added.empty() && locked.empty() && skipped.empty()) {
        // 引擎这一次给的 src 已经含我们的 id（比如上一轮持久化回来的）⇒ 不重复注。
        const unsigned n = NoteUnlockEarlyReturn(kReturnSrcAlreadyHasOurs);
        if (n <= 3) {
            ARC_LOGI("解锁名单钩子：src 里已经有我们的 id（第%u次，src %zu 条）⇒ 不重复注；"
                     "这一格非零就是「98 活过了这一次开机」的直接证据",
                     n, count);
        }
        pass_through();
        return;
    }
    const unsigned injected = g_unlock_injected.fetch_add(1, std::memory_order_relaxed) + 1;
    if (injected <= 5) {
        const std::string appended = added.empty() ? std::string("无（只摘不补）") : added;
        const std::string note = locked.empty() ? std::string() : "，语言锁扣下 " + locked;
        const std::string dropped = skipped.empty() ? std::string() : "，白块保险扣下 " + skipped;
        ARC_LOGI("解锁名单钩子：第%u次注入 ｜ src %zu 条 ⇒ 交给 assign 的 %zu 条（补 id %s%s%s）｜ "
                 "dst=%p 与选人页那条同址 ｜ 记录数组走查%s",
                 injected, count, merged.size(), appended.c_str(), note.c_str(), dropped.c_str(),
                 dst, roster_usable ? "已认下我们第一号（按 +0xc 实读筛过）"
                                    : "还没轮到我们的记录（这一轮不筛，照旧全补）");
    }
    CALL_ORIG(UnlockListSetterProbe, dst, reinterpret_cast<const RawIdVector *>(&merged));
}

// ── 语言变了之后：把名单同步成「按此刻语言该有的样子」────────────────────────
// 为什么需要这一条：解锁名单在引擎里只有一个写入 API（`模块+0xB08360`），而引擎**只在
// 选人页构建那几次**叫它。r40 真机日志（evidence/round40）里它整趟只被叫到 2 次，两次都在
// 中文；随后把语言切成英文，引擎再没有问过这份名单 ⇒ 104 仍被引擎当成未解锁：那一格还是
// 暗的、还挂着锁，点了之后选中不落定、自己跳回上一个角色。我们这边是放行的（点击读数写了
// 「放行」），探针也看到引擎当前选中确实变成了 104 —— 两边不一致的根因就是名单没跟着语言走。
//
// 做法：把引擎此刻那条向量按**现在的语言**重算一遍，再走引擎自己那个写入 API 交回去。
// 交回去用的是原函数（`CALL_ORIG`），所以不会回到我们这个钩子、不会重复计数；算出来与现状
// 逐字节相同就一个字节都不写 —— 语言没切的时候这条路径完全空转。
std::atomic<unsigned> g_unlock_sync_backoff{0};

void NoteUnlockSyncSkipped(const char *reason, const char *why) {
    const unsigned n = g_unlock_sync_skipped.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 3) {
        ARC_LOGW("解锁名单·语言同步：%s触发，但%s ⇒ 名单原样不动（第%u次）", reason, why, n);
    }
}

// 语言**真的切了**那一刻的通知（由 `PartnerGate` 登记）。切语言本身不经过任何"点格子"的
// 钩子，r42 真机上「英文选中 104 → 切回中文」那一趟里，解锁名单同步完之后一直到玩家自己
// 点下一格之前，一个钩子都没响 ⇒ 收尾（弹彩蛋 + 换选中）只能等那一下点击才发生。
// 这里是切语言那一刻唯一必经、且跑在引擎自己线程上的地方。
std::atomic<CustomPartners::LanguageChangeObserver> g_language_change_observer{nullptr};

void NotifyLanguageChanged(const char *reason) {
    const auto observer = g_language_change_observer.load(std::memory_order_acquire);
    if (observer != nullptr) observer(reason);
}

bool SyncUnlockListForLanguage(const char *reason, const std::string &language) {
    if (!g_unlock_hook_installed.load(std::memory_order_relaxed)) return false;
    {
        std::lock_guard lock(g_unlock_sync_mutex);
        if (language == g_unlock_synced_language) return true;
    }
    // 上一次没做成（向量还没建好之类）：退避几十次触发再试，免得每次问名字都重算一遍名单。
    if (g_unlock_sync_backoff.load(std::memory_order_relaxed) > 0) {
        g_unlock_sync_backoff.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }
    const auto give_up = [&](const char *why) {
        NoteUnlockSyncSkipped(reason, why);
        g_unlock_sync_backoff.store(64, std::memory_order_relaxed);
        return false;
    };
    const uintptr_t vector_address = UnlockListVectorAddress();
    uintptr_t begin = 0;
    uintptr_t end = 0;
    uintptr_t capacity = 0;
    if (vector_address == 0 || !ReadPointerAt(vector_address, begin) ||
        !ReadPointerAt(vector_address + sizeof(uintptr_t), end) ||
        !ReadPointerAt(vector_address + 2 * sizeof(uintptr_t), capacity)) {
        return give_up("选人页那条向量读不出来（链条还没建起来，或它是空的）");
    }
    const RawIdVector current{reinterpret_cast<const int32_t *>(begin),
                              reinterpret_cast<const int32_t *>(end),
                              reinterpret_cast<const int32_t *>(capacity)};
    const size_t count = static_cast<size_t>(current.end - current.begin);
    if (current.end < current.begin || count > kMaxProbedRecords ||
        (current.capacity != nullptr && current.capacity < current.end) ||
        (count != 0 && !mem::ProcMaps::IsReadable(begin, count * sizeof(int32_t)))) {
        return give_up("向量形状不成立（begin/end/capacity 按 assign 的读法对不上）");
    }
    if (count == 0) {
        // 与钩子同一条护栏：重置路径一个字节都不写，引擎自己那次赋值会重新走钩子。
        return give_up("向量是空的（重置路径）");
    }
    if (!CustomPartners::Instance().RosterPreflightOk()) {
        return give_up("名册预检还没过");
    }
    UnlockMerge merge;
    BuildUnlockMerge(current.begin, current.end, merge);
    g_unlock_sync_backoff.store(0, std::memory_order_relaxed);
    {
        std::lock_guard lock(g_unlock_sync_mutex);
        g_unlock_synced_language = language;
    }
    if (merge.merged.size() == count &&
        std::equal(merge.merged.begin(), merge.merged.end(), current.begin)) {
        // 语言切了，但算出来的名单与现状一模一样（这一号两种语言下都该在、或都不该在）。
        // 不写内存，只记成已对齐。
        g_unlock_sync_skipped.fetch_add(1, std::memory_order_relaxed);
        NotifyLanguageChanged(reason);
        return true;
    }
    CALL_ORIG(UnlockListSetterProbe, reinterpret_cast<void *>(vector_address),
              reinterpret_cast<const RawIdVector *>(&merge.merged));
    const unsigned n = g_unlock_synced.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 8) {
        const std::string appended = merge.added.empty() ? std::string("无（只摘不补）")
                                                         : merge.added;
        const std::string note =
            merge.locked.empty() ? std::string() : "，语言锁扣下 " + merge.locked;
        const std::string dropped =
            merge.skipped.empty() ? std::string() : "，白块保险扣下 " + merge.skipped;
        ARC_LOGI("解锁名单·语言同步：%s触发 ｜ 引擎此刻语言=%s ｜ %zu 条 ⇒ %zu 条（补 id %s%s%s）｜ "
                 "第%u次（走引擎自己那个写入 API 交回去，锁头按新名单重画）",
                 reason, language.empty() ? "(读不到)" : language.c_str(), count,
                 merge.merged.size(), appended.c_str(), note.c_str(), dropped.c_str(), n);
    }
    NotifyLanguageChanged(reason);
    return true;
}

// 现场验证 `std::vector<int32_t>` 与 `RawIdVector` 是同一份布局（三个指针、同序）。
// 不靠"我以为 NDK 的 libc++ 长这样"：填两个元素，按 RawIdVector 读出来，和 vector
// 自己给的 data()/size() 对一遍。
bool UnlockVectorLayoutOk() {
    std::vector<int32_t> probe;
    probe.push_back(7);
    probe.push_back(9);
    const RawIdVector view = *reinterpret_cast<const RawIdVector *>(&probe);
    return view.begin == probe.data() && view.end == probe.data() + probe.size() &&
           view.capacity >= view.end && view.begin != nullptr;
}

// ── 引擎问 `Partner::Init` 要某个 id 时：读数 + 一条功能改写 ────────────────────
// 这个钩子**不是**纯观察：诊断开关（`probe_*`）默认全关，但功能路径的"抬升返回值"默认就开
// ——见下面 `feature_lift` 那一段的三条判据与退路。除此之外原函数照常执行、别的 id 的答复
// 一个字都不改。它挂在 `cfg::partners::PartnerOffsets::partner_init` 上，只有取证过的版本才装
// ⇒ 未取证的那个版本连抬升也不发生，角色不出现（方向是安全的：名册里有、数组里没有）。
// 已经量到的按包名记（不记第几轮，免得数错）：
//   arc_r25 / arc_r25b：那一格写成 0x00 之后，开机 1.2s 与 3.7s 两次实读都是 0x00，
//     名册哈希表走通 100 条、我们的 id 98 在=是，而搭档数组 100 条里独独缺 98。
//   arc_r25c：「顺序」这条划掉了 —— 闸门写在 19:17:10.782，装载循环问 98 在
//     19:17:12.699，晚了 1.9 秒，循环确实赶在开闸之后跑，可它仍然只造出 0..97、99；
//     构造请求共 201 次（id 0..199 + id −1 哨兵 = 正好一遍），问 98 恰 1 次、true 0 次。
//   arc_r25d：id 0 / 97 / 99 的对象指纹和取证预测对不上，当时写的结论是
//     "我们读的那 101 字节 ≠ 引擎 `ldrb` 读的那 101 字节"。
//   arc_r25e：这条结论**也作废了**。同一轮把派发区 96 字节和整张表 117 字节原样抄回来
//     逐字节比对：除钩子占用的头 16 字节外**全部等于取证文件** ⇒ 我们读的就是那张表；
//     同时那 99 个 id 的实测摆出「格值 0x00 却交出 (+0xa8,+0x118) = (0,0)、(1,1)、(2,1)
//     三种字段」⇒ `+0xa8/+0x118` 根本由不了这条派发，用它对表必然一片"不自洽"。
//     现场还多了一条硬事实：写闸门与问 98 在同一条线程（21363）、同一个 VA，问前问后
//     都读到 0x00 —— 而 `Init(98)` 返回 false。
// ⇒ 上游全对了，只剩最后一环从没抄回来比过：`br x11` 之后那 196 字节臂体在内存里
//   是不是我们静态拆的那 196 字节。这一版就抄它（外加 `bl` 目的函数的开头、
//   以及不截断的 ELF 头枚举），并且把判定改成"只让返回值当证据"。
constexpr size_t kPartnerModeOffset = 0xa8;
constexpr size_t kPartnerUnlockedFlagOffset = 0x118;

std::atomic<unsigned> g_init_total{0};
std::atomic<unsigned> g_init_wanted_calls{0};
std::atomic<unsigned> g_init_wanted_true{0};
// 功能路径抬升过返回值的次数（round26）。为什么单独记一个数：`g_init_wanted_true` 里既有
// 引擎自己答 true 的、也有我们抬上去的，只看它分不出"闸门那条路走通了"还是"抬升在起作用"，
// 而这两种情况下一轮该动哪里完全不同（前者可以撤掉抬升，后者绝不能撤）。
std::atomic<unsigned> g_construct_lift{0};
std::atomic<uintptr_t> g_init_probe_base{0};

// 引擎那条派发指令的真实编码（取自 libcocos2dcpp.so 的 `0xe1a104` / `0xe1a10c`，
// 逐字节核对于本轮的探针自检行）。
constexpr uint32_t kInitTableAddressWord = 0x911d054a; // add x10, x10, #0x741
constexpr uint32_t kInitTableLoadByteWord = 0x3869694c; // ldrb w12, [x10, x9]

// 一个映射的起始 4 字节若是 `\x7fELF`（小端读回），这段就是某个库的 0 号段本身，
// 而不是同一个库被 mprotect 劈开的中间段 —— 用来数"这份引擎在进程里有几份"。
constexpr uint32_t kElfMagic = 0x464c457f;

// 被调函数（跳表之前那条 `bl` 的目的）抄多少字节回来对账：它的序言就在那 64 字节里
// ——`stp x20, x19, [sp, ...]` 在不在，决定"`w20=id` 能不能跨过这条调用活下来"，
// 而 `x9=id+1` 成立与否全看这一点。
constexpr std::size_t kResetHeadDumpBytes = 64;

bool ReadIntWordAt(uintptr_t address, uint32_t &out) {
    if (address == 0 || !mem::ProcMaps::IsReadable(address, sizeof(uint32_t))) return false;
    out = *reinterpret_cast<const volatile uint32_t *>(address);
    return true;
}

// `bl`（编码 `010101` + imm26，目标 = 本指令地址 + sign_extend(imm26)*4）的目标地址。
// 从**内存里那条指令自己**算目的，不拿主机反汇编的结论当真值：算出来和被调函数的
// 取证值对得上，才允许抄它 —— 万一这台机器上的库和我们那份不一样，这一步就会先喊出来。
bool DecodeBlTarget(uint32_t word, uintptr_t pc, uintptr_t &out) {
    if ((word & 0xFC000000u) != 0x94000000u) return false;
    const int64_t raw = word & 0x03FFFFFFu;
    const int64_t signed_imm = (raw ^ 0x02000000) - 0x02000000;
    out = pc + (signed_imm << 2);
    return true;
}

// 一个映射的起始 4 字节是不是 `\x7fELF`（= 某个库的 0 号段本身，不是被 mprotect
// 劈开的中间段）。用来回答"这份引擎在这个进程里有几份"。
bool IsElfHead(uintptr_t address) {
    uint32_t magic = 0;
    return ReadIntWordAt(address, magic) && magic == kElfMagic;
}

// 这个库里所有"带 ELF 头的映像基址"。上一轮数它的时候循环被 `i < 8` 截断（这台机器
// 实测 50 段可执行映射），"到底有几份引擎映像"这一格其实没答 ⇒ 这一版不截断，
// 而且开闸时对**每一个**基址都试一次。写不写仍然只由三格指纹决定：对不上指纹的那份
// 一个字节都不动 ⇒ 多写不会写坏别人的内存，少写只是角色不出现（退路不变）。
// 上限 8 个基址：真再多就说明读数不可信，宁可停下来也不要在脏地址上改页保护。
std::vector<uintptr_t> ElfHeadBases(uintptr_t primary_base) {
    std::vector<uintptr_t> out;
    std::array<mem::MemRange, 64> ranges{};
    size_t count = 0;
    if (mem::ProcMaps::GetLibraryExecRanges(cfg::module::kLibName, ranges, count)) {
        for (size_t i = 0; i < count && out.size() < 8; ++i) {
            if (IsElfHead(ranges[i].start)) out.push_back(ranges[i].start);
        }
    }
    // 我们一直用的那个基址必须在列：拿不到映射时也要保留它，否则这一版会连原来
    // 那一格都写不上（行为退步）。放在最前面，日志里第一个读数就是我们原来的那份。
    if (primary_base != 0 && std::find(out.begin(), out.end(), primary_base) == out.end()) {
        out.insert(out.begin(), primary_base);
    }
    return out;
}

// 臂字节 → 那条臂**实际写的字段**（逐条拆到 `ret`，见 `ArmOfByte` 上面的说明）。
// 只用于日志：闸门写的每一个字节都必须在这里有名有姓，写不出名字的值一律不写。
const char *ArmByteName(uint32_t byte) {
    switch (byte) {
        case 0x00: return "官方 59 个在售角色同一条（+0x118=1、+0xa8=2、返回 true）";
        case 0x02: return "官方 id 2,3,4,5 同一条（+0x118=0、+0xa8=2、返回 true）";
        case 0x04: return "官方 29 个 id 同一条（+0x118=1、+0xa8=1、返回 true）";
        case 0x06: return "官方 id −1 与 id 1 同一条（两字段留 0、返回 true）";
        case 0x11: return "官方 id 72/78/97 同一条（+0x118=0、+0xa8=2、返回 true）";
        case 0x13: return "官方 id 0 同一条（额外取一份素材，两字段留 0、返回 true）";
        case 0x29: return "官方 id 91 同一条（两字段留 0、返回 true）";
        default: return "";
    }
}

// 一跳 `Partner::Init` 留在对象上的指纹；任何一格读不到就整体作废（不猜 0）。
struct InitFingerprint {
    int32_t stored_id = 0;
    int32_t mode = 0;
    uint8_t unlocked_flag = 0;
    bool ok = false;
    // 25i 模式 4 的读数位：`+0xc` 是那条 `str w1` 的原落点，`+0x1c` 是改写后的落点。
    // 这一格单独带一个 `alt_ok`——它读不到不代表整份指纹作废（默认根本不该有值）。
    int32_t alt_id = 0;
    bool alt_ok = false;
};

InitFingerprint ObjectFingerprint(void *self) {
    const uintptr_t obj = reinterpret_cast<uintptr_t>(self);
    InitFingerprint fp;
    const bool id_ok = ReadIntAt(obj + kRecordIdOffset, fp.stored_id);
    const bool mode_ok = ReadIntAt(obj + kPartnerModeOffset, fp.mode);
    const bool flag_ok = ReadByteAt(obj + kPartnerUnlockedFlagOffset, fp.unlocked_flag);
    fp.alt_ok = ReadIntAt(obj + kRecordAltIdOffset, fp.alt_id);
    fp.ok = id_ok && mode_ok && flag_ok;
    return fp;
}

// 把记录自己那一格 `+0xc` 补成它该带的号 —— 官方臂里那条 `str w1,[x0,#0xc]` 的等价动作。
// 写的是引擎自己的堆对象（`RuntimeMemory` 在落笔之前先过 `ProcMaps::IsWritable`），一个代码页
// 都不碰。已经等于这个号 ⇒ 不动；写完复读一遍、读到才算成（拿"写没写成"当结论是这个项目不许的）。
bool WriteRecordId(void *self, int32_t id) {
    if (self == nullptr) return false;
    const uintptr_t cell = reinterpret_cast<uintptr_t>(self) + kRecordIdOffset;
    int32_t now = 0;
    if (!ReadIntAt(cell, now)) return false;
    if (now == id) return false;
    if (!mem::WriteChecked<int32_t>(cell, id)) return false;
    int32_t after = 0;
    return ReadIntAt(cell, after) && after == id;
}

// 那一格的字节按规定应当留下什么指纹 —— 逐条由 `0xe1a120 + 4*臂号` 的实际写法翻译，
// 每条都读到 `ret` 为止（`0xe1a0f0 mov w0,wzr` 是全函数的默认返回值，臂里再改）：
//   0x00 ⇒ `strb #1,[+0x118]`、`str #2,[+0xa8]`、true
//   0x01/0x02/0x11/0x12 ⇒ 标志留 0、mode=2、true
//   0x03/0x05/0x06/0x13/0x27/0x29/0x2a/0x2b ⇒ 两个字段都留 0、true（0x13 还额外取素材）
//   0x04 ⇒ 标志 1、mode=1、true     0x2c ⇒ 标志 1、mode=0、true
//   0x07..0x10 ⇒ 一律落不进 `0xe1a138 mov w0,#1` ⇒ w0 仍是 0 ⇒ false，两字段都是 0
//     （0x07 是 `0xe1a13c` 那条 `str w8,[x19,#0xa8]` 起跳，跳过 `mov w0,#1`；
//       0x08 起是函数尾部 `0xe1a140` 之后各条指令的中点）
// 其余字节落在别的指令中间（参数没设、寄存器是脏的）⇒ 不作数（known=false），不拿它下结论。
// 判定只用 `ret`：`flag/mode` 这两个字段是这张**静态臂图**的产物，arc_r25e 实测同一格
// 值能交出三种字段（见上面探针说明），所以它们从这一版起不参与对表，只随日志记一行。
struct ArmExpectation {
    uint8_t flag = 0;
    int32_t mode = 0;
    bool ret = false;
    bool known = false;
};

constexpr ArmExpectation ArmOfByte(uint8_t byte) {
    switch (byte) {
        case 0x00: return {1, 2, true, true};
        case 0x01:
        case 0x02:
        case 0x11:
        case 0x12: return {0, 2, true, true};
        case 0x03:
        case 0x05:
        case 0x06:
        case 0x13:
        case 0x27:
        case 0x29:
        case 0x2a:
        case 0x2b: return {0, 0, true, true};
        case 0x04: return {1, 1, true, true};
        case 0x2c: return {1, 0, true, true};
        case 0x07:
        case 0x08:
        case 0x09:
        case 0x0a:
        case 0x0b:
        case 0x0c:
        case 0x0d:
        case 0x0e:
        case 0x0f:
        case 0x10: return {0, 0, false, true};
        default: return {};
    }
}

// 一次判定能给出的**唯一证据**是返回值，另两样字段只是对照。理由是真机 arc_r25e
// 的实测：格值相同的 id 留出的字段配对不止一种 —— 那 59 格都是 `0x00` 的在售角色
// 实际交出过 (+0xa8=0,+0x118=0)、(1,1) 与 (2,1) 三种组合。⇒ `+0xa8/+0x118` 不是
// 这条派发写死的（对象在 Init 之后还被别人改过），拿它对表就会把"对得上"读成
// "对不上"。反过来，返回值只有这一条链能决定：`w0` 在 `0xe1a0f0` 预置成 0，
// 只有跳表选中的臂会把它改成 1 —— 臂体没跑就一定是 false。所以：
//   返回 ≠ 该格规定 ⇒ 我们读的那格**不是**引擎 `ldrb` 读的那格（这是要的答案）；
//   返回 = 该格规定 ⇒ 该格读对了；字段对不对只记下来，不参与判定。
const char *RetVerdict(bool measurable, bool match) {
    if (!measurable) return "数据不全，不判定";
    return match ? "返回=该格规定（该格读对了）" : "返回≠该格规定 ⇒ 我们读的不是引擎读的那格";
}

// 调用前后对象字段的差：只有"这一趟臂体到底写没写过这两个字段"才是想看的信息。
// 用整数表达（0=读不到，1=没变，2=变了），日志里再翻成中文。
int FieldDelta(int64_t before, bool before_ok, int64_t after, bool after_ok) {
    if (!before_ok || !after_ok) return 0;
    return before == after ? 1 : 2;
}

const char *DeltaName(int delta) {
    switch (delta) {
        case 1: return "没写";
        case 2: return "写了";
        default: return "读不到";
    }
}

// ── round-25h：一次性"把派发指令临时换掉"的窗口 ────────────────────────────
// 上面那三行注释就是它存在的理由：那一格用两个值各写过一次、每次都在同一线程同一
// 地址读回我们写的值，引擎却回同一个"拒绝" ⇒ 只剩"改那条指令自己"能分 ①②③。
// 规矩和闸门同一条：先核现场、对不上一个字都不动；动完立刻读回；用完必须复原并
// 再读回。默认两个开关都是 -1 ⇒ 这个函数在第一行就返回 false，行为与上一版逐字节
// 相同。
//
// 被改的这两条指令（`evidence/round25/闸门补丁.md` 里逐字节核过的编码）：
//   模块+0xe1a0ec（Init+0x30）`add w9,w20,#1`   = 0x11000689 —— 下标由 w20(=id) 算
//   模块+0xe1a10c（Init+0x50）`ldrb w12,[x10,x9]` = 0x3869694c —— 臂号由那张表读
constexpr uint32_t kInitIndexAddWord = 0x11000689;
constexpr uint32_t kInitIndexOffset = 0x30;
constexpr uint32_t kInitLoadByteOffset = 0x50;

// ── round-25i：`probe_patch_mode` 的取值 3—6，各自只改一条指令 ───────────────
// 25h 那两趟（换臂号、换下标）都是"改了没反应"，而那两条改的正是**决定返回值**的
// 指令 ⇒ 光靠它们永远分不清 ④"我们写的字节没被执行"与 ⑤"执行流没走到那一条"。
// 这一版的四条各自把证据换成一个**直接看得见**的东西：
//   3 改 `+0x34`：这一条只要被执行，返回值必为 true（后面的表、臂号、w9 全都无关）；
//   4 改 `+0x28`：同一条 `str w1`，只把落点从 `+0xc` 挪到 `+0x1c`。`+0x1c=98` 是
//     只有"我们那条改写过的指令真的被执行"才会出现的读数（`+0xc` 那格留 0）；
//   5 改 `+0x2c`：跳过跳表前那次调用 ⇒ 若 98 因此造得出来，⑤ 就是答案；
//   6 改 `+0x40`：堵死这一整段唯一的条件逃路（`b.hi`）。
// `from` 全部是本轮从宿主那份 .so 里用 capstone 重新抄下来的现场编码（现场不是这一条
// 就一个字节都不动），`to` 的编码逐条对上有据可查的指令：`mov w0,#1` = 0x52800020
// （臂体 `0xe1a138` 里就有这条，字节 `20008052`）、`str w1,[x0,#0x1c]` = 0xb9001c01
// （`+0x28` 现场 0xb9000c01，只把 imm12 从 3 改成 7）、`nop` = 0xd503203f。
//
// ── round-25j 追加（两条 + 一处改错）──────────────────────────────────────
// 25i mode 3 的实测把圈子收到了最紧的一步：`+0x34` 换成 `mov w0,#1`、写后实读就是
// 那一条，98 仍然 false；而**同一张表里同为 0x00 的 99 是 true**。同一段代码、同一个
// 臂号、只差一个 id ⇒ 结论只能来自"这次改的到底有没有被执行"这一类问题，所以下面
// 两条各自把证据换成一个不需要相信任何推断的东西：
//   7 改 `+0x40`：把唯一的条件逃路换成**无条件** `b #0xe1a140`（编码 0x14000011，
//     从 0xe1a0fc 起跳 +17*4=0x44 ⇒ 正好落在 epilogue）。这一条被执行 ⇒ 那个 id 必
//     返回 false。拿它去开在一个**平时返回 true 的正常 id** 上（`probe_window_id`），
//     true→false 一翻就证明"我们写的字节确实被执行"，翻不了就是 ④/⑥，整条改字节
//     的路当场作废。方向选 false 而不选 true：少造一个搭档不会伤到引擎。
//   8 改两条：`+0x34`→`mov w0,#1`（想要 true）＋ `+0x58`→`str w20,[x19,#0x1c]`
//     （见证）。`+0x58` 是 `br x11` 前必经的一条（`mov w8,wzr`，0x2a1f03e8），把它
//     换成对 `+0x1c` 的写：`+0x1c` 平时是跳表前那次调用写进来的路径碎片（25i mode 4
//     实测 0x30312F72 = "r/10"），**臂体里没有任何一条写 `+0x1c`** ⇒ 事后读到
//     `+0x1c == id` 就等于"这一趟走到了派发"，读到碎片就等于"没走到"。见证放在
//     `+0x58` 而不是 `+0x34`：`+0x34` 的位置要让给 mode 3 那条决定返回值的改写，
//     两条同开才能同时问"走没走到"和"走到了为什么不 true"。
// 改错：`b.hi` 的现场编码是 **0x54000228**，不是 25i 里写的 0x54000288（末位 8 是
// cond=HI 那 4 位的一部分，我按 imm19 手推时漏了一位）。后果只是 mode 6 一直没被
// 真正试过 —— 现场核对把它挡下了，一个字节都没动过。这条正好从反面证明"先核现场
// 再动手"这道闸是有用的。
constexpr uint32_t kNopWord = 0xd503203f;
constexpr uint32_t kInitW0ZeroWord = 0x2a1f03e0;      // mov w0, wzr  (+0x34)
constexpr uint32_t kInitW0OneWord = 0x52800020;       // mov w0, #1
constexpr uint32_t kInitStoreIdWord = 0xb9000c01;     // str w1, [x0, #0xc]  (+0x28)
constexpr uint32_t kInitStoreAltWord = 0xb9001c01;    // str w1, [x0, #0x1c]
constexpr uint32_t kInitBlWord = 0x942f53b8;          // bl #0x19eefc8  (+0x2c)
constexpr uint32_t kInitBhiWord = 0x54000228;         // b.hi #0xe1a140  (+0x40)
constexpr uint32_t kInitBToEpilogueWord = 0x14000011; // b #0xe1a140     (+0x40)
constexpr uint32_t kInitW8ZeroWord = 0x2a1f03e8;      // mov w8, wzr  (+0x58)
// `str w20,[x19,#0x1c]`：STR 立即数(32 位) = 0xb9000000 | imm12<<10 | Rn<<5 | Rt，
// imm12 = 0x1c/4 = 7、Rn=x19、Rt=w20 ⇒ 0xb9001e74。同一公式对 `+0x28` 现场
// 0xb9000c01（imm12=3、Rn=x0、Rt=w1）复核过。
constexpr uint32_t kInitWitnessStoreWord = 0xb9001e74; // str w20, [x19, #0x1c]
constexpr uint32_t kInitStoreIdOffset = 0x28;
constexpr uint32_t kInitBlOffset = 0x2c;
constexpr uint32_t kInitW0DefaultOffset = 0x34;
constexpr uint32_t kInitBhiOffset = 0x40;
constexpr uint32_t kInitW8DefaultOffset = 0x58;

// 25k 要知道的第一件事：**跑的那份代码在不在我们改的那个映像里**。这件事不用改任何
// 字节就能问：整个库里指向 `Partner::Init`（模块+0xe1a0bc）的 `bl` 只有一条，在
// 模块+0x902644（用"逐字扫 `bl` 编码、解出目标 == 0xe1a0bc"过完 0x0..文件尾，命中
// 1 处；这份 so 里 VA 与文件偏移同一套，取证文件也是这么读的）⇒ 正常回来的话，
// 我们包装层入口处的 LR 必然是 **模块+0x902648**。shadowhook 进桩用的是 `br`
// （不改 x30），所以 `__builtin_return_address(0)` 抄到的就是引擎那位调用者的现场
// 返回地址。它落在 [基址, 基址+映像大小) 内、且等于这个偏移 ⇒ 执行的就是我们改的
// 那份，"改指令没反应"只能往别处解释；落外面 ⇒ 直接抓到第二份映像。只读。
constexpr uint32_t kInitCallerReturnSite = 0x902648;

struct InitPatchSite {
    uint32_t offset;
    uint32_t from;
    uint32_t to;
    const char *name;
};

// 一个模式最多同时改两条（mode 8），站点之间不重叠 ⇒ 窗口里四个位子够放
// "本模式的站点 + 25h 那两条"。
struct InitPatchMode {
    InitPatchSite first;
    // `count == 1` 时这一条是占位，不会被引用。用两个具名成员而不是 `std::array`：
    // 后者在这张表里要写三层花括号，ndk-build 的 -Wmissing-braces 直接当错误。
    InitPatchSite second;
    size_t count;
    const InitPatchSite &site(size_t index) const { return index == 0 ? first : second; }
};

// 下标 = `probe_patch_mode` - 3 ⇒ 越界取值一律按"不动"处理。
constexpr InitPatchMode kPatchModes[] = {
    {{kInitW0DefaultOffset, kInitW0ZeroWord, kInitW0OneWord,
      "默认返回 w0←true（执行到就必须 true）"},
     {0, 0, 0, ""},
     1},
    {{kInitStoreIdOffset, kInitStoreIdWord, kInitStoreAltWord,
      "id 落点改到 +0x1c（改写自己的凭据）"},
     {0, 0, 0, ""},
     1},
    {{kInitBlOffset, kInitBlWord, kNopWord,
      "跳过跳表前那次调用（+0x1c 还写不写）"},
     {0, 0, 0, ""},
     1},
    {{kInitBhiOffset, kInitBhiWord, kNopWord,
      "堵死 b.hi 那条逃路"},
     {0, 0, 0, ""},
     1},
    {{kInitBhiOffset, kInitBhiWord, kInitBToEpilogueWord,
      "无条件跳 epilogue（执行到就必须 false）"},
     {0, 0, 0, ""},
     1},
    {{kInitW0DefaultOffset, kInitW0ZeroWord, kInitW0OneWord,
      "默认返回 w0←true"},
     {kInitW8DefaultOffset, kInitW8ZeroWord, kInitWitnessStoreWord,
      "派发前见证：+0x1c←id"},
     2},
};

const InitPatchMode *PatchMode(int32_t mode) {
    constexpr int32_t kModeCount =
        static_cast<int32_t>(sizeof(kPatchModes) / sizeof(kPatchModes[0]));
    if (mode < 3 || mode > 3 + kModeCount - 1) {
        return nullptr;
    }
    return &kPatchModes[static_cast<size_t>(mode - 3)];
}

// `模块+0xe1a0ec` 起这 16 字节是这段派发的指纹：`add w9,w20,#1`／`mov w0,wzr`／
// `cmp w9,#0x64`／`strb wzr,[x19,#0x118]` —— 四个**连续**的字（25i 第一版把 +0x34
// 那一条漏了，指纹永远对不上 ⇒ 份数自检恒为 0，那个"命中 0 处"是我们的指纹写错，
// 不是引擎里只有一份）。用它在**本库每一段可执行映射**里找这段代码一共
// 有几份：多于一份 ⇒ 我们改的、写的那份可能根本不是被跑的那份（④），后面的推断要
// 全部挂到那一份上去重做。只读，不改任何东西。
constexpr std::array<uint32_t, 4> kDispatchSignature{0x11000689u, 0x2a1f03e0u, 0x7101913fu,
                                                     0x3904627fu};

// 在本库每一段可执行映射里找上面那 16 字节，返回找到几份、并把前 4 份的形状写成一行。
// 读法只用**范围本身**做边界（这些范围是 maps 里 READ+EXEC 的段，段内直接读是安全的），
// 不逐字节问 IsReadable —— 那会把一次开机自检变成几百万次查表。
size_t CountDispatchCopies(uintptr_t expected_address, uint32_t cell_index,
                           std::string &out_text) {
    out_text.clear();
    std::array<mem::MemRange, 64> ranges{};
    size_t range_count = 0;
    if (!mem::ProcMaps::GetLibraryExecRanges(cfg::module::kLibName, ranges, range_count)) {
        return 0;
    }
    constexpr size_t kSigBytes = kDispatchSignature.size() * 4;
    size_t hits = 0;
    for (size_t i = 0; i < range_count; ++i) {
        if (ranges[i].end <= ranges[i].start || ranges[i].end - ranges[i].start < kSigBytes) {
            continue;
        }
        const uintptr_t last = ranges[i].end - kSigBytes;
        for (uintptr_t p = ranges[i].start; p <= last; p += 4) {
            if (*reinterpret_cast<const volatile uint32_t *>(p) != kDispatchSignature[0]) {
                continue;
            }
            bool same = true;
            for (size_t k = 1; k < kDispatchSignature.size(); ++k) {
                if (*reinterpret_cast<const volatile uint32_t *>(p + k * 4) !=
                    kDispatchSignature[k]) {
                    same = false;
                    break;
                }
            }
            if (!same) continue;
            ++hits;
            if (hits > 4) continue;
            // 这一份自己会去哪儿读那张表。25k 第一版算错过一次：它把"表在模块里的偏移"
            // 直接加到了绝对入口上 ⇒ 报出来的那个"格"根本不在表里，读回来的 0x00 不作数。
            // 表地址是**两条 PC 相对指令**算出来的，所以换一份副本它就得跟着挪 —— 这里照
            // 本库那份的编码原样解码：
            //   入口+0x44 `adrp x10, #0x4e9000`（页对齐 PC + 符号扩展 imm21 << 12）
            //   入口+0x48 `add  x10, x10, #0x741`
            // 命中点 p = 入口+0x30 ⇒ adrp 在 p+0x14、add 在 p+0x18。这两条落在 25k 抄回
            // 来的 96 字节里、钩子没占用的那一段（+0x10 起逐字与取证文件相同），解得开。
            uint32_t adrp_word = 0;
            uint32_t add_word = 0;
            const uintptr_t adrp_pc = p + 0x14;
            const bool pair_ok = ReadIntWordAt(adrp_pc, adrp_word) &&
                                 ReadIntWordAt(p + 0x18, add_word) &&
                                 (adrp_word & 0x9F000000u) == 0x90000000u &&
                                 add_word == kInitTableAddressWord;
            std::string table_note = "这一份的表算不出（adrp/add 不是预期的那两条）";
            std::string cell_note = "读不到";
            if (pair_ok) {
                const uint64_t raw21 =
                    ((static_cast<uint64_t>(adrp_word >> 5) & 0x7FFFFu) << 2) |
                    ((adrp_word >> 29) & 0x3u);
                const int64_t page_delta =
                    (static_cast<int64_t>(raw21) - (raw21 >> 20 ? (1LL << 21) : 0)) << 12;
                const uintptr_t table =
                    (adrp_pc & ~0xFFFULL) + static_cast<uintptr_t>(page_delta) +
                    ((add_word >> 10) & 0xFFFu) * (((add_word >> 23) & 1u) ? 0x1000u : 1u);
                const uintptr_t copy_cell = table + cell_index;
                uint8_t cell = 0;
                table_note = std::format("这一份的表 = {}（模块+0x{:x}）",
                                         reinterpret_cast<void *>(table),
                                         static_cast<uint32_t>(table - g_init_probe_base.load(
                                             std::memory_order_relaxed)));
                cell_note = ReadByteAt(copy_cell, cell)
                                ? std::format("{} = 0x{:02x}", reinterpret_cast<void *>(copy_cell),
                                              cell)
                                : "那一格读不到";
            }
            // 25j 修：这一串是 std::format，不是 printf —— 上一版照抄 printf 的
            // `%zu/%p/%s` 当字面量打了出去（"命中 1 处"这个**数字**是对的，只是尾巴
            // 那半句没法读）。占位符换成 {}，指针照样用 reinterpret_cast<void *>。
            out_text += std::format(" #{} {}{} ｜ {} ｜ 那一格 {}", hits,
                                    reinterpret_cast<void *>(p),
                                    p == expected_address ? "（就是我们改的那份）"
                                                          : "**另一份**",
                                    table_note, cell_note);
        }
    }
    // 枚举器只有 64 个位子、而且只收 READ+EXEC 的段：坐满就要明说"没扫完"，
    // 不然"命中 1 处"会被当成"全进程只有一份"来用。
    if (range_count == ranges.size()) {
        out_text += std::format(" ｜ ⚠ 可执行段正好 %zu 个、枚举器被坐满 ⇒ 上面只扫了前这些段",
                                range_count);
    }
    return hits;
}

// `movz w<rd>, #imm16` 的整条编码。不靠"其余位本来就是 0"，因为它是要写进代码段的值。
// 自检（与 llvm-objdump 那份反汇编逐条对上）：`mov w12,#0` = 0x5280000c、
// `mov w9,#99` = 0x52800c69。
constexpr uint32_t MovWideW(uint32_t rd, uint32_t imm16) {
    return 0x52800000u | ((imm16 & 0xFFFFu) << 5u) | (rd & 0x1Fu);
}

std::array<std::byte, 4> LittleEndianWord(uint32_t word) {
    std::array<std::byte, 4> out{};
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<std::byte>((word >> (8u * i)) & 0xFFu);
    }
    return out;
}

// 改完/复原完都要做一遍这个。AArch64 上"数据段里的新字节"和"取指流水里的旧指令"
// 是两套缓存：不做这套维护，执行核可能继续跑它自己指令缓存里那条旧指令，于是我们
// 会把"我们改的字节没被取到"误判成"这一整段没跑"——那正是 ③，全本轮最要紧的一格。
// 顺序是 clean D → invalidate I → dsb → isb（compiler-rt `__aarch64_clear_cpu_cache`
// 同款；`ic ivau` 打到 PoU，对别的核也有效）。
void SyncInstructionCache(uintptr_t address) {
#if defined(__aarch64__)
    asm volatile("dc cvac, %0\n"
                 "ic ivau, %0\n"
                 "dsb ish\n"
                 "isb\n"
                 :
                 : "r"(address)
                 : "memory");
#else
    (void)address;
#endif
}

// 派发段的绝对地址与模块内偏移：偏移只为日志说得出"改的是哪一条"。
std::atomic<uintptr_t> g_init_dispatch_va{0};
std::atomic<uint32_t> g_init_dispatch_off{0};
// 同一时刻只允许一个窗口（改的是所有线程共用的一条指令，叠两个窗口就分不清哪次
// 调用看到的是哪份字节）。抢不到 ⇒ 这一趟一个字都不动，宁可少一次读数。
std::atomic<bool> g_force_busy{false};

struct ForceWindow {
    mem::PatchTransaction patch;
    // 最多四个站点：25j 的 mode 8 自己占两条（`+0x34`、`+0x58`），再加 25h 那两条
    // （`+0x30`、`+0x50`）。同一趟里它们改的是四条不同的指令，互不重叠。
    uintptr_t address[4] = {0, 0, 0, 0};
    uint32_t module_off[4] = {0, 0, 0, 0};
    uint32_t from[4] = {0, 0, 0, 0};
    uint32_t to[4] = {0, 0, 0, 0};
    // 日志里要说"改的是哪一条、改成什么"，这条说明由 std::format 现造 ⇒ 只能存串，
    // 交给 `%s` 时要写 `.c_str()`。
    std::string name[4];
    std::array<std::byte, 4> expected[4]{};
    std::array<std::byte, 4> replacement[4]{};
    size_t count = 0;
    bool active = false;
};

ForceWindow g_force_window;

void CloseForceWindow() {
    if (!g_force_window.active) return;
    const auto rolled = g_force_window.patch.Rollback();
    for (size_t i = 0; i < g_force_window.count; ++i) {
        SyncInstructionCache(g_force_window.address[i]);
        uint32_t live = 0;
        (void)ReadIntWordAt(g_force_window.address[i], live);
        const bool restored = live == g_force_window.from[i];
        ARC_LOGI("派发复原：%s 那一处（模块+0x%x）实读 %08x ｜ 取证原值 %08x ⇒ %s",
                 g_force_window.name[i].c_str(), g_force_window.module_off[i], live,
                 g_force_window.from[i], restored ? "已回到原指令" : "**还是改过的**");
    }
    if (!rolled) {
        ARC_LOGE("派发复原：事务报告没复原干净（错误码 %d）⇒ 上面的实读才是准的",
                 static_cast<int>(rolled.error().error));
    }
    g_force_window.active = false;
    g_force_window.count = 0;
    g_force_busy.store(false, std::memory_order_release);
}

// 把配置点名的那（一或两）条指令换成 `mov` 直给的立即数。返回 true = 窗口已开且
// 每个站点都读回确认过。任何一步不对 ⇒ 一个字节都不留（含已经写下的：当场复原）。
bool OpenForceWindow(uintptr_t dispatch) {
    const CustomPartners &feature = CustomPartners::Instance();
    const int32_t force_byte = feature.ProbeForceArmByte();
    const int32_t force_index = feature.ProbeForceIndex();
    const int32_t mode = feature.ProbePatchMode();
    if (force_byte < 0 && force_index < 0 && mode < 0) return false;
    if (dispatch == 0) {
        ARC_LOGW("派发改写：本版本没记下派发段地址 ⇒ 一条指令都不动");
        return false;
    }
    struct Site {
        uint32_t offset;
        uint32_t from;
        uint32_t to;
        std::string name;
    };
    std::vector<Site> sites;
    // 本模式的站点排在最前：它们要改的是 `+0x28..+0x58`，与 25h 那两条（`+0x30`、`+0x50`）
    // 不重叠，可以同时开 ⇒ 比如"跳过那次调用 + 直给臂号"一次跑完。
    if (const InitPatchMode *extra = PatchMode(mode)) {
        for (size_t i = 0; i < extra->count; ++i) {
            const InitPatchSite &site = extra->site(i);
            sites.push_back({site.offset, site.from, site.to,
                             extra->count > 1
                                 ? std::format("模式{}·{}：{}", mode, i + 1, site.name)
                                 : std::format("模式{}：{}", mode, site.name)});
        }
    } else if (mode >= 0) {
        ARC_LOGW("派发改写：模式 %d 没有对应的站点 ⇒ 一条指令都不动", mode);
        return false;
    }
    if (force_index >= 0) {
        sites.push_back({kInitIndexOffset, kInitIndexAddWord,
                         MovWideW(9u, static_cast<uint32_t>(force_index)),
                         std::format("下标 w9←{}", force_index)});
    }
    if (force_byte >= 0) {
        sites.push_back({kInitLoadByteOffset, kInitTableLoadByteWord,
                         MovWideW(12u, static_cast<uint32_t>(force_byte)),
                         std::format("臂号 w12←{:#x}", force_byte)});
    }
    if (sites.empty()) return false;
    constexpr size_t kWindowSlots = sizeof(g_force_window.address) / sizeof(g_force_window.address[0]);
    if (sites.size() > kWindowSlots) {
        ARC_LOGW("派发改写：站点要 %zu 个、窗口只有 %zu 个位子 ⇒ 一条指令都不动", sites.size(),
                 kWindowSlots);
        return false;
    }
    const size_t count = sites.size();
    bool idle = false;
    if (!g_force_busy.compare_exchange_strong(idle, true, std::memory_order_acq_rel)) {
        ARC_LOGW("派发改写：已有窗口开着 ⇒ 这一趟一条指令都不动");
        return false;
    }
    const uint32_t base_off = g_init_dispatch_off.load(std::memory_order_relaxed);
    // 先把**现场**全部核一遍：只要有一处不是取证那条指令，就一处都不动。
    for (size_t i = 0; i < count; ++i) {
        uint32_t live = 0;
        const bool readable = ReadIntWordAt(dispatch + sites[i].offset, live);
        if (!readable || live != sites[i].from) {
            const uint32_t site_off = base_off + sites[i].offset;
            ARC_LOGW("派发改写：%s 那一处（模块+0x%x）现场是 %s、期望 %08x ⇒ 一条都不动",
                     sites[i].name.c_str(), site_off,
                     readable ? std::format("%08x", live).c_str() : "读不到", sites[i].from);
            g_force_busy.store(false, std::memory_order_release);
            return false;
        }
    }
    std::vector<mem::PatchDescriptor> descriptors;
    for (size_t i = 0; i < count; ++i) {
        g_force_window.address[i] = dispatch + sites[i].offset;
        g_force_window.module_off[i] = base_off + sites[i].offset;
        g_force_window.from[i] = sites[i].from;
        g_force_window.to[i] = sites[i].to;
        g_force_window.name[i] = sites[i].name;
        g_force_window.expected[i] = LittleEndianWord(sites[i].from);
        g_force_window.replacement[i] = LittleEndianWord(sites[i].to);
        descriptors.push_back(mem::PatchDescriptor{
            g_force_window.address[i], std::span<const std::byte>(g_force_window.expected[i]),
            std::span<const std::byte>(g_force_window.replacement[i])});
    }
    g_force_window.count = count;
    const auto applied = g_force_window.patch.Apply(std::span(descriptors));
    if (!applied) {
        ARC_LOGE("派发改写：写入失败（错误码 %d，第 %zu 处，地址 %p）⇒ 一条都不动",
                 static_cast<int>(applied.error().error), applied.error().descriptor_index,
                 reinterpret_cast<void *>(applied.error().address));
        g_force_window.count = 0;
        g_force_busy.store(false, std::memory_order_release);
        return false;
    }
    // 事务一成功就登记为"开着"：后面无论哪一步不对，`CloseForceWindow` 都兜得住。
    g_force_window.active = true;
    bool all_ok = true;
    for (size_t i = 0; i < count; ++i) {
        SyncInstructionCache(g_force_window.address[i]);
        uint32_t live = 0;
        (void)ReadIntWordAt(g_force_window.address[i], live);
        const bool ok = live == g_force_window.to[i];
        all_ok = all_ok && ok;
        ARC_LOGI("派发改写：%s 那一处（模块+0x%x）%08x → %08x ｜ 写后实读 %08x ⇒ %s",
                 g_force_window.name[i].c_str(), g_force_window.module_off[i],
                 g_force_window.from[i], g_force_window.to[i], live,
                 ok ? "已是我们要的那条" : "**没写进去**");
    }
    if (!all_ok) {
        ARC_LOGW("派发改写：写后实读不符 ⇒ 这一趟按原样跑（已复原）");
        CloseForceWindow();
    }
    return all_ok;
}

// 出函数时无论如何都要复原：这条指令是所有线程共用的，晚一纳秒复原就多一纳秒
// 可能被别的 id 走到。
struct ForceWindowGuard {
    ~ForceWindowGuard() { CloseForceWindow(); }
};

bool PartnerInitProbe(void *self, int id) {
    const uintptr_t base = g_init_probe_base.load(std::memory_order_relaxed);
    // 25k：一进包装层就先抄调用者的返回地址（此时 x30 还是引擎那次 `bl` 留下的值，
    // 编译器会把它存进栈帧，`__builtin_return_address(0)` 读的就是这一格）。
    const int64_t lr_off =
        base != 0 ? static_cast<int64_t>(reinterpret_cast<uintptr_t>(
                        __builtin_return_address(0))) - static_cast<int64_t>(base)
                  : static_cast<int64_t>(0);
    const int wanted = ProbeWantedId();
    const uint32_t table_va = static_cast<uint32_t>(CustomPartners::Instance().GateTableVa());
    // 25j：窗口可以开在 `probe_window_id` 指定的那个 id 上 ⇒ "该格"跟着**这一趟真正被
    // 观察的那个 id**算，对照组才读得到自己那一格（两个 id 都在 0..100 内，越界值走不
    // 进这条线：`observed` 就是 false）。
    const int32_t window_id = CustomPartners::Instance().ProbeWindowId();
    const int window_target = window_id >= 0 ? static_cast<int>(window_id) : wanted;
    const bool observed = id == wanted || id == window_target;
    const uint32_t cell_va = static_cast<uint32_t>(
        table_va + static_cast<size_t>(id) + cfg::partners::kPartnerGateTableIndexBias);
    uint8_t before = 0;
    const bool before_ok = observed && base != 0 && ReadByteAt(base + cell_va, before);
    // round-25h/25j：窗口只对**一个** id 开（开关默认 -1 ⇒ 这里第一行就 false，一个
    // 字节都不动）。25j 起这个 id 可以由 `probe_window_id` 指定 —— "我们改的字节引擎
    // 吃不吃"这个问题不该只在 98 身上问，拿一个平时返回 true 的正常 id 当对照才分得开。
    const bool forced =
        observed && OpenForceWindow(g_init_dispatch_va.load(std::memory_order_relaxed));
    const ForceWindowGuard force_guard;
    // 指纹要在**调用之前**也抄一份：只有"前→后"的差才能回答"这一趟到底写没写"。
    const InitFingerprint before_fp = ObjectFingerprint(self);
    const bool raw_constructed = CALL_ORIG(PartnerInitProbe, self, id);
    // 出函数就复原：这条指令是所有 id、所有线程共用的，晚一步就多一步可能被别的
    // 构造走到。守卫只在异常路径上兜底（`CloseForceWindow` 幂等）。
    CloseForceWindow();
    // ── 25k 的诊断格 与 round26 的功能路径：同一层、两条来路 ─────────────────────
    // 诊断格 `probe_force_return`（默认 -1 = 不动）：25k 用它问"引擎要的那个返回值是不是
    // 98 上不了选人页的唯一原因"。显式开成 0/1 时**以它为准** —— 那是 A 测，开成什么就返
    // 什么，连 true→false 也压，故意的；也只作用在 `observed` 那一个 id 上。
    // 功能路径（round26，「不依赖配置」）：诊断格关着时，把引擎答的 **false 抬成 true**，
    // 三条同时成立才抬、且只抬不压：
    //   ① id ∈ 我们内嵌的那几条（`IsCustomId`）⇒ 官方那 99 个 id 的答复一个字都不改；
    //   ② 名册预检已过 ⇒ 选人页一定拿得到这个 id 的那条记录。这一条是**防闪退的**：
    //      数组里有这个 id、名册里没有，就是 `0x14a0a8c` 那次不判空的取值（tombstone_25）；
    //   ③ 引擎自己给的就是 false ⇒ 已经答 true 的那一趟原样交回，不替引擎点头。
    // 为什么非要抬：`Init` 对 98 的 false **不是那一格跳板字节决定的** —— 25e/25f 把同一格
    // 写成 0x00、0x04 两个值，返回的都是同一个 false；25g 起派发 96 字节、整张 101 字节表、
    // 臂区 196 字节、被调函数头 64 字节全部逐字节对回取证文件；25h/25i 连"临时把那条派发
    // 指令换成 mov"都做了，写后实读就是我们写的那条，返回照旧；25j 拿平时返回 true 的 id 99
    // 当对照，把唯一的逃路换成无条件跳，照样翻不动。25k2 给出物理解释：这个入口上挂着**两层
    // 钩子**（+0x04 还是上一代的 `br x16` + 8 字节指针，我们这代只盖了头一条指令），
    // `CALL_ORIG` 拿到的返回值是穿过上一代才得到的 ⇒ 我们改的那些字节根本不在被执行的链上。
    // 于是只剩我们这层包装的返回值可动。这一层的因果不是猜的，是两种开关状态各抄一遍量出来的
    // （§14.5 那张对照表）：交回 true ⇒ 引擎的记录数组 101 条、98 在；交回 false ⇒ 100 条、
    // 0..99 里独缺 98，而名册那份哈希表两种状态**都有** 98 ⇒ 数组有没有这一条，只取决于
    // `Init` 的返回值，别的一个都不参与。25k-A 真机走过一次抬升：98 上屏、立绘头像三围全对、
    // 不闪退（§14.2）；当时"有了但还是锁着"是名单那一半，见 §16.15 与上面的注入钩子。
    // 退路：`allow_force_construct=false` ⇒ 一个字都不抬，回到"引擎答 false 就 false"，
    // 其余（名册、立绘、闸门、名单钩子）照旧。
    const int32_t force_ret = CustomPartners::Instance().ProbeForceReturn();
    const bool diag_forced = observed && force_ret >= 0;
    const bool feature_lift =
        !diag_forced && !raw_constructed && IsCustomId(id) &&
        CustomPartners::Instance().AllowForceConstruct() &&
        CustomPartners::Instance().RosterPreflightOk();
    const bool ret_forced = diag_forced || feature_lift;
    const bool constructed =
        diag_forced ? (force_ret == 1) : (feature_lift || raw_constructed);
    // 抬升只改**返回值**，改不了记录自己那一格：官方那条 `str w1,[x0,#0xc]` 在 id≥100 的臂里
    // 根本不会跑（跳板表没有那一格，引擎走 `b.hi`）⇒ 记录进了数组却带不上自己的号 ⇒ 选人页按
    // id 认领不到素材，画成白块。round28 真机就是这么量的：数组 108 条、0..99 一条不缺、
    // 缺的正好是 [100..106]，而 98 靠闸门那一格走通了所以正常。
    // round29 试过"就在这一趟把这一格写上"，真机否证了这条路：抬起来的那几颗（100..106）在
    // 这一层连 `+0x1c`/`+0xa8`/`+0x118` 三格都读不到，而同一条 `bl` 上的 98 三格全读得到
    // （`arc_r29_a9869412` 日志：`构造抬升 … id 格补写：没写成` + `+0x1c 0→0（读不到）`）
    // ⇒ 包装层拿到的 `x0` **不是**数组里那条记录，写它等于往一个不是记录的东西上写。
    // 补号因此挪到名册那张"按 id 查记录"的表上去做（`RepairRecordIdsByMap`）；这一趟只留一个
    // `self` 读数，是为了下一轮还能问"这层的对象到底是不是记录"，不再拿它当下结论的地方。
    const unsigned total = g_init_total.fetch_add(1, std::memory_order_relaxed) + 1;
    const InitFingerprint fp = ObjectFingerprint(self);
    // round31：抬起来的这一趟，把 `Init` 真身最前面那两件事补做到对象上（写 `+0xc`、
    // 按 id 重拼六条立绘路径）。round28/29 的"白块"就是这两件事没做：真机执行的那份旧
    // 实现先查范围、id≥100 直接返回，号与路径一起落空；而 round29 证明包装层拿到的 `x0`
    // 读得到这三格（r30 日志 `那三格读得到`），当时写不进去是**时机**问题（落在引擎那次
    // 调用之前、被随后的清零盖掉）⇒ 这一版写在 `CALL_ORIG` 之后、并当场复读。
    // round33：r31 那层"名册表键自洽"的闸门在 Init 时永远过不了（表 22:43:02 才建、池
    // 22:42:38 就造完了）⇒ 去掉拦截，`map_ok` 只当观测值进日志；安全性由名册侧的顺序保证
    // （合并名册里必然有我们这几个号 + 过滤器查表前自己会把表建起来）。
    // 判据（写后复读 / 头四条核字节）与退路都在 `FillPartnerIdentity` 上面。
    PartnerIdentityFill identity;
    if (feature_lift) {
        identity = FillPartnerIdentity(self, id, base, CustomPartners::Instance().PartnerResetVa());
    }
    // 抬升这件事单独一行、并把抬之前那份对象指纹带上：这三个字段就是"引擎自己那几条臂会写
    // 的值"，抬完之后它们仍是 0/0（25j 实测），也就是说 98 是一颗"报称造好了、字段没走完
    // 初始化"的对象 —— 这一点必须留在日志里，因为选人页真机要是闪退，第一个怀疑的就是它。
    if (feature_lift) {
        const unsigned lifted = g_construct_lift.fetch_add(1, std::memory_order_relaxed) + 1;
        if (lifted <= 5) {
            const std::string identity_note =
                !identity.id_ok
                    ? std::string("号没补上（写后复读对不上）⇒ 路径也不拼")
                    : identity.reset_called
                        ? std::format("号已就位{}、路径已重拼，+0x18 读到「{}」",
                                      identity.id_changed ? "（这一趟补的）" : "（本来就在）",
                                      identity.first_path)
                        : std::format("号已就位{}、路径没重拼（+0x18 读到「{}」）",
                                      identity.id_changed ? "（这一趟补的）" : "（本来就在）",
                                      identity.first_path_ok ? identity.first_path : "空");
            ARC_LOGI("构造抬升（功能路径）：第%u次 ｜ id=%d 引擎答 false ⇒ 交回 true ｜ "
                     "抬之前 self=%p 那三格%s ｜ +0xc=%d +0xa8=%d +0x118=%u ｜ 抬完 +0xc=%d ｜ "
                     "身份补做：%s ｜ 名册表此刻：%s",
                     lifted, id, self, before_fp.ok ? "读得到" : "读不到",
                     before_fp.stored_id, before_fp.mode, before_fp.unlocked_flag,
                     fp.stored_id, identity_note.c_str(),
                     identity.map_ok ? "键已自洽" : "还没建（Init 早于名册，正常；1.2s 复核会再看）");
        }
    }
    // 开过窗口的那一趟也要走这条富线：mode 7/8 的判定要看返回、见证和该格读数，
    // `装载逐格` 那行没有这些字段。计数器仍只按 `wanted` 计，别让对照组污染统计。
    // 25k：只开返回值改写、没开指令窗口的那一趟也要走这条线，否则改写会被记到
    // `装载逐格` 上，那行的"实际返回"就成了我们给的数。
    if (id == wanted || forced || ret_forced) {
        const unsigned n = id == wanted
                               ? g_init_wanted_calls.fetch_add(1, std::memory_order_relaxed) + 1
                               : 0u;
        if (id == wanted && constructed) {
            g_init_wanted_true.fetch_add(1, std::memory_order_relaxed);
        }
        uint8_t after = 0;
        const bool after_ok = base != 0 && ReadByteAt(base + cell_va, after);
        const ArmExpectation arm = ArmOfByte(after_ok ? after : before);
        const bool cell_readable = before_ok || after_ok;
        const bool measurable = cell_readable && arm.known;
        const int mode_delta =
            FieldDelta(before_fp.mode, before_fp.ok, fp.mode, fp.ok);
        const int flag_delta =
            FieldDelta(before_fp.unlocked_flag, before_fp.ok, fp.unlocked_flag, fp.ok);
        // 见证读数单独说成人话：25j 的 mode 8 把 `+0x58`（`br x11` 前必经的一条）换成
        // 对 `+0x1c` 的写，而臂体里没有任何一条写 `+0x1c` ⇒ `+0x1c == id` 就是"这一趟
        // 走到了派发"。三种读数各说什么，写死在这里，省得回头再猜一遍。
        const std::string witness =
            !forced
                ? std::string("窗口没开 ⇒ 这一行的见证不作数")
                : fp.alt_id == id
                    ? std::format("见证读到（+0x1c=={}）⇒ 我们改的字节被执行、这一趟走到了派发",
                                  id)
                    : fp.alt_id == before_fp.alt_id
                        ? std::format("见证没读到（+0x1c 调前调后都是 {}）⇒ 要么没走到见证那一条、"
                                      "要么我们改的字节不是被执行的那一份",
                                      fp.alt_id)
                        : std::format("+0x1c 事后={}（既不是 id、也不等于调前的 {}）⇒ 见证那条之后还"
                                      "有别人写这一格（跳表前那次调用的碎片盖在后面）",
                                      fp.alt_id, before_fp.alt_id);
        // 25k 两问各自的答案，先各自说成人话，再进那条日志。
        const std::string ret_note =
            !ret_forced
                ? std::string("没开（默认或开关不合）⇒ 上面那个返回就是引擎自己给的")
                : feature_lift
                    ? std::string("功能路径抬升：引擎自己那趟是 false ⇒ 交回 true（判据与退路见上面 "
                                  "`feature_lift` 那段）⇒ 这一行出现 = 98 是靠抬升进数组的，"
                                  "不是闸门那一格走通了")
                    : std::format("诊断改写（`probe_force_return`）：我们把这趟交给引擎的值改成 {}"
                                  "（引擎自己那趟是 {}）⇒ 现在看的是\"这个返回值本身是不是 98 "
                                  "上不了选人页的唯一原因\"",
                                  constructed ? "true" : "false",
                                  raw_constructed ? "true" : "false");
        const std::string caller_note =
            lr_off == static_cast<int64_t>(kInitCallerReturnSite)
                ? std::format("模块+{:#x} ⇒ 就是库里指向 Init 的那唯一一条 bl 的下一字 ⇒ "
                              "跑的这一趟用的就是我们改的那份映像",
                              kInitCallerReturnSite)
                : std::format("模块+{:+x}（对不上唯一调用点 +{:#x}）⇒ 这一趟的调用者不在我们算的这份"
                              "映像的这个偏移上，第二份映像/别的入口这条要当场查",
                              lr_off, kInitCallerReturnSite);
        ARC_LOGI("搭档构造请求（id=%d）：第 %u 次（总第 %u 次）｜ 返回=%s ｜ 返回值改写：%s ｜ "
                 "闸门=%s ｜ 派发改写=%s ｜ 见证：%s ｜ "
                 "基址 %p ｜ 调用点：%s ｜ 模块+0x%x 问前=%s 问后=%s ｜ 该格规定返回=%s ｜ %s ｜ "
                 "字段（只对照，r25e 已证不作证据）+0xc %d→%d +0x1c %d→%d（%s）"
                 " +0xa8 %d→%d（%s） +0x118 %u→%u（%s）",
                 id, n, total, constructed ? "true（造得出来）" : "false（拒绝）",
                 ret_note.c_str(),
                 CustomPartners::Instance().GateApplied() ? "在" : "不在",
                 forced ? "开过 ⇒ 这一趟改的指令由我们直给，与表里写着什么无关"
                        : "没开（默认或条件不合）",
                 witness.c_str(),
                 reinterpret_cast<void *>(base), caller_note.c_str(), cell_va,
                 before_ok ? std::format("0x{:02x}", before).c_str() : "读不到",
                 after_ok ? std::format("0x{:02x}", after).c_str() : "读不到",
                 measurable ? (arm.ret ? "true" : "false") : "?",
                 // "该格规定 vs 实际返回"这一格比的必须是**引擎自己那趟**的返回：开了
                 // 25k 的返回值改写之后 `constructed` 是我们给的数，拿它去对表就是自欺。
                 RetVerdict(measurable, measurable && arm.ret == raw_constructed),
                 before_fp.stored_id, fp.stored_id, before_fp.alt_id, fp.alt_id,
                 DeltaName(FieldDelta(before_fp.alt_id, before_fp.alt_ok, fp.alt_id,
                                      fp.alt_ok)),
                 before_fp.mode, fp.mode, DeltaName(mode_delta),
                 before_fp.unlocked_flag, fp.unlocked_flag, DeltaName(flag_delta));
    } else if (id >= cfg::partners::kPartnerAskIdMin &&
               static_cast<size_t>(id) + cfg::partners::kPartnerGateTableIndexBias <
                   cfg::partners::kPartnerGateTableEntries) {
        // 上面那个条件钉的是"**表里有没有这一格**"，不是"id 合不合法"：下标 = id + 1，
        // 所以只有 id ≤ 99 读得到。25v 那版写成 `id < 101` ⇒ id=100 读到 `table[101]`
        // （越界一格，日志里那个 `该格=0x4e` 就是隔壁字节），把"引擎没这一格"误报成
        // "该格规定返回 false"。100 号往后的真情况是 `b.hi` 直接落 `0xe1a140`，见下面那条。
        // 这一版只让返回值当证据（理由见 `RetVerdict` 上面那段）。逐格记三样：我们读到
        // 的该格字节、该字节规定的返回、引擎实际的返回 —— 只要 99 格处处"返回=该格规定"，
        // 我们读的就是引擎那张表；有一格对不上，那张表就不是它。字段照旧抄一行，
        // 但只用来复核 r25e 那个"同一格值三种字段"的观测，不参与判定。
        uint8_t cell = 0;
        const bool cell_ok = base != 0 && table_va != 0 &&
                             ReadByteAt(base + table_va + static_cast<size_t>(id) +
                                            cfg::partners::kPartnerGateTableIndexBias,
                                        cell);
        const ArmExpectation arm = ArmOfByte(cell);
        const bool measurable = cell_ok && arm.known;
        ARC_LOGI("装载逐格：id=%d ｜ 该格=%s ｜ 该格规定返回=%s ｜ 实际返回=%s ｜ %s ｜ "
                 "字段对照 +0xa8=%d +0x118=%u",
                 id, cell_ok ? std::format("0x{:02x}", cell).c_str() : "读不到",
                 measurable ? (arm.ret ? "true" : "false") : "?",
                 constructed ? "true" : "false",
                 RetVerdict(measurable, measurable && arm.ret == constructed), fp.mode,
                 fp.unlocked_flag);
    } else if (IsCustomId(id) &&
               id >= static_cast<int>(cfg::partners::kPartnerGateTableEntries -
                                      cfg::partners::kPartnerGateTableIndexBias)) {
        // 100 号往后每一趟都要留这一行：它把"引擎问了这颗 id"和"表里没这格"两件事
        // 一次说清，免得像 25v 那样拿一个越界读数当"该格规定返回 false"。
        ARC_LOGI("装载逐格：id=%d ｜ 跳板表没有这一格（下标=%d，表长只有 %zu 格、从 0 数）｜ "
                 "引擎走 `cmp #0x64; b.hi` ⇒ 落点与 id 98 那格 0x08 同一条臂 ｜ "
                 "实际返回=%s ｜ 我们交回=%s ｜ 字段对照 +0xa8=%d +0x118=%u",
                 id, id + static_cast<int>(cfg::partners::kPartnerGateTableIndexBias),
                 cfg::partners::kPartnerGateTableEntries, raw_constructed ? "true" : "false",
                 constructed ? "true" : "false", fp.mode, fp.unlocked_flag);
    } else if (total == 1 || id == wanted - 1 || id == wanted + 1) {
        ARC_LOGI("搭档构造请求：总第 %u 次 ｜ id=%d ｜ 返回=%s ｜ 对象指纹 +0xc=%d +0xa8=%d "
                 "+0x118=%u（对照组）",
                 total, id, constructed ? "true" : "false", fp.stored_id, fp.mode,
                 fp.unlocked_flag);
    }
    return constructed;
}

} // namespace

// 见 .hpp 的声明：把上面那份逐指令取证过的读法交出去，只留这一个出口。
// 匿名命名空间里的 `EngineLanguage` 不搬 —— 搬动它会打乱上面那段的取证上下文。
std::string ReadEngineLanguage() { return EngineLanguage(); }

CustomPartners &CustomPartners::Instance() {
    static CustomPartners feature;
    return feature;
}

// 能力标记的两问（#136）。判据本体在上面的文件作用域（`AbilityFlags` 走生成表 +
// `CustomIds()`），这里只把它接到成员接口上 —— 角色门与自制血条各问各的那一位。
bool CustomPartners::HasAbility(int id, uint32_t flag) const {
    return (AbilityFlags(id) & flag) != 0;
}

bool CustomPartners::AbilityDeclared(uint32_t flag) const {
    for (const auto &entry : ::kEmbeddedAbilities) {
        if ((entry.flags & flag) != 0 && IsCustomId(entry.character_id)) return true;
    }
    return false;
}

// 技能描述那一格的我们那份句子（#137）。选语言的口径与显示名钩子一致：先问引擎此刻那份，
// 英文就交 `text_en`（表里没填英文 ⇒ 宁可给中文，也比屏幕上是一个「-」强）。
// 返回空 = 这一号**不在表里** ⇒ 调用方不要覆盖，引擎那一格写什么就显示什么（官方那 99 号
// 一条都不在表里，我们不动它们；100/105 带着官方键，也交给引擎自己那句真话）。
std::string CustomPartners::SkillTextFor(int id) const {
    for (const auto &entry : ::kEmbeddedSkillTexts) {
        if (entry.character_id != id) continue;
        const std::string language = EngineLanguage();
        const bool english = language.compare(0, 2, "en") == 0 || language.compare(0, 2, "EN") == 0;
        if (english && entry.text_en != nullptr && entry.text_en[0] != '\0') {
            return std::string(entry.text_en);
        }
        return std::string(entry.text_zh);
    }
    return {};
}

// 见 .hpp 的声明：出口只有一个，判据本体与解锁名单那一处**共用**上面的 `LockedByLanguage`
// （在那里它决定"要不要把这一号扣下"，在这里它决定"这一号被扣下了就别动手"）。
// 两处必须同源，否则会出现"名单里没这一号、角色门却当它是选中状态"的错法。
bool CustomPartners::ExcludedByLanguageLock(int id) const {
    return LockedByLanguage(id);
}

// 语言锁那一判据的**读数**，不是第二套判据：两个串都现抄（引擎那颗 `+0xe8` 的活字段 +
// 名册表里那一格），归不归一、锁不锁仍由 `LockedByLanguage` 一个人说。
std::string CustomPartners::LanguageLockSnapshot(int id) const {
    const std::string_view required = RequiredLanguage(id);
    const std::string language = EngineLanguage();
    std::string out = "引擎此刻语言=「";
    out += language.empty() ? "(读不到)" : language;
    out += "」";
    if (!required.empty()) {
        out += " / 档案要求=「";
        out += std::string(required);
        out += "」";
    }
    return out;
}

// 与 `IsCustomId` 同一份判据，只是把它递到门外（角色门那一层要知道"这是不是我们的一号"，
// 而它不该自己再数一遍内嵌记录）。
bool CustomPartners::IsOurId(int id) const { return IsCustomId(id); }

// 「这一号有没有语言要求」——**只问名册，不看引擎、也不看总开关**。角色门那一层拿它决定
// "这次点击要不要抄一行读数"：判据本体（锁不锁）仍在 `ExcludedByLanguageLock` 里，这一条只
// 是把"没打行"和"打了行但放行"分开，否则「锁没生效」和「引擎语言字段压根没变」在日志上
// 都是一行都没有。
bool CustomPartners::HasLanguageRequirement(int id) const {
    return !RequiredLanguage(id).empty();
}

uintptr_t CustomPartners::RosterRecordForId(int id) const { return RecordPointerForId(id); }

std::string CustomPartners::SkillKeyFor(int id) const {
    // 配置里那一格显式填了 ⇒ 所有号都顶成那一把（与 `MergeRoster` 同一份判据）。
    if (!skill_id_.empty()) return skill_id_;
    static const std::vector<std::pair<int, std::string>> table = [] {
        std::vector<std::pair<int, std::string>> out;
        const Json extras = Json::parse(kExtraPartnerRecords, nullptr, false);
        if (!extras.is_array()) return out;
        for (const Json &record : extras) {
            if (!record.is_object() || !record.contains("character_id") ||
                !record.at("character_id").is_number_integer() ||
                !record.contains("skill_id") || !record.at("skill_id").is_string()) {
                continue;
            }
            out.emplace_back(record.at("character_id").get<int>(),
                             record.at("skill_id").get<std::string>());
        }
        return out;
    }();
    for (const auto &[key_id, key] : table) {
        if (key_id == id) return key;
    }
    return {};
}

void CustomPartners::SetLanguageChangeObserver(LanguageChangeObserver observer) {
    g_language_change_observer.store(observer, std::memory_order_release);
}

bool CustomPartners::EnsureEngineAbilities(const char *reason) const {
    if (!enabled_ || !allow_engine_abilities_) return false;
    AttachEngineAbilities(reason);
    return true;
}

void CustomPartners::SyncUnlockListWithLanguage() {
    SyncUnlockListForLanguage("格子点击", EngineLanguage());
}

CustomPartners::CustomPartners() : Feature("CustomPartners") {}

void CustomPartners::Install(const cfg::GameProfile &profile) {
    gate_table_va_ = profile.partners.partner_gate_table;
    partner_reset_va_ = profile.partners.partner_reset;
    gate_enabled_version_ = profile.capabilities.partner_gate;
    if (!enabled_) {
        ARC_LOGI("新增角色：开关关闭，名册与图片全部按官方资产处理");
        return;
    }
    const Json extras = Json::parse(kExtraPartnerRecords, nullptr, false);
    const size_t count = extras.is_array() ? extras.size() : 0;
    std::string ids;
    for (const int id : CustomIds()) ids += (ids.empty() ? "" : ",") + std::to_string(id);
    // 能力标记逐号打出来（#136）：这一行是真机验收单上"选中这一号该发生什么"的唯一出处，
    // 也是对回 manifest 的最快一眼（没打出来的那一号就是没标，或被 `disabled_ids` 停了）。
    std::string abilities;
    for (const int id : CustomIds()) {
        const std::string names = AbilityNames(AbilityFlags(id));
        if (names.empty()) continue;
        abilities += abilities.empty() ? "" : "、";
        abilities += std::format("{}[{}]", id, names);
    }
    const std::string gate =
        gate_enabled_version_ && gate_table_va_ != 0
            ? std::format("本版本已取证（表 模块+0x{:x}）", gate_table_va_)
            : "本版本未取证 ⇒ 一个字节都不写";
    ARC_LOGI("新增角色：%zu 条待追加（id=%s）｜ 技能名=%s（空=各号按名册自己带的那份）｜ "
             "能力标记=%s ｜ 停用=%s ｜ 引擎闸门：%s",
             count, ids.empty() ? "(无)" : ids.c_str(),
             skill_id_.empty() ? "(空)" : skill_id_.c_str(),
             abilities.empty() ? "(没标：自动播放/血条都回到配置里那两颗单 id 开关)"
                               : abilities.c_str(),
             disabled_ids_.empty() ? "(无)" : disabled_ids_.c_str(), gate.c_str());

    // 真机上闸门已开、名册也有那条记录、装载循环也确实在开闸之后跑，数组里却独缺 98
    // （见探针函数上面的说明）。这个钩子承担两件事：① 把"引擎问我们要某个 id 时到底发生了什么"
    // 逐趟抄回日志（只读）；② 功能路径的**抬升返回值**（`feature_lift`，默认开 —— 这一版之前
    // 那一格靠手工 `probe_force_return=1`，重装就失效，是 #109 要还的账）。抬升只在三条判据
    // 同时成立时对我们那几个 id 生效，官方 id 一个字都不改；profile 没给 `partner_init` 偏移、
    // 或本版本未取证的 ⇒ 钩子不装 ⇒ 抬升也不发生，角色不出现（安全方向）。
    // 退路：`allow_force_construct=false`。
    if (gate_enabled_version_ && profile.partners.partner_init != 0) {
        auto &hook_manager = HookManager::Instance();
        if (hook_manager.EnsureReady()) {
            const uintptr_t lib_base = hook_manager.GetLibBase();
            g_init_probe_base.store(lib_base, std::memory_order_relaxed);
            // 自检：内存里那三条派发指令是不是我们静态反汇编读到的那三条。对不上 ⇒
            // 我们推的那段派发根本不是引擎执行的代码，后面所有推断一起作废。
            // `+0x30` = `add w9, w20, #1`（25h 要临时换掉的"下标"那条），
            // `+0x48` = `add x10, x10, #0x741`，
            // `+0x50` = `ldrb w12, [x10, x9]`（25h 要临时换掉的"臂号"那条）。
            const uintptr_t dispatch = lib_base + profile.partners.partner_init;
            // 25h 那个"临时改派发指令"的窗口要知道去哪儿改、日志里怎么说得出改的是
            // 第几条。这两个值只服务诊断路径（两个开关默认关 ⇒ 一个字节都不动）。
            g_init_dispatch_va.store(dispatch, std::memory_order_relaxed);
            g_init_dispatch_off.store(static_cast<uint32_t>(profile.partners.partner_init),
                                      std::memory_order_relaxed);
            uint32_t addr_word = 0;
            uint32_t load_word = 0;
            uint32_t index_word = 0;
            const bool code_ok = ReadIntWordAt(dispatch + kInitIndexOffset, index_word) &&
                                 ReadIntWordAt(dispatch + 0x48, addr_word) &&
                                 ReadIntWordAt(dispatch + 0x50, load_word) &&
                                 index_word == kInitIndexAddWord &&
                                 addr_word == kInitTableAddressWord &&
                                 load_word == kInitTableLoadByteWord;
            ARC_LOGI("构造探针自检：基址 %p ｜ 派发三条指令 = %08x %08x %08x ｜ "
                     "期望 %08x %08x %08x ⇒ %s",
                     reinterpret_cast<void *>(lib_base), index_word, addr_word, load_word,
                     kInitIndexAddWord, kInitTableAddressWord, kInitTableLoadByteWord,
                     code_ok ? "内存里的代码就是我们读的那段" : "对不上（推断作废）");
            static constexpr std::array<uint8_t, 16> kProbeNoSignature{};
            uintptr_t target = 0;
            auto registration = hook_manager.RegisterInlineHook(
                target, profile.partners.partner_init,
                std::span<const uint8_t>(kProbeNoSignature), PartnerInitProbe,
                "partner init probe", /*allow_offset_if_sig_empty=*/true);
            if (registration && hook_manager.CommitInlineHook(registration)) {
                const int32_t force_byte = ProbeForceArmByte();
                const int32_t force_index = ProbeForceIndex();
                const int32_t mode = ProbePatchMode();
                const int32_t window_id = ProbeWindowId();
                const int32_t force_ret = ProbeForceReturn();
                // 抬升这一格单独说：装机日志里"角色到底出没出现"直接由它决定，而它是默认开着的
                // ⇒ 每一版都必须在日志里看得见"这次是功能路径 / 还是被诊断格压了 / 还是被关掉了"。
                const std::string lift =
                    force_ret >= 0
                        ? std::format("诊断格压着（`probe_force_return={}`）⇒ 这一趟以诊断格为准，"
                                      "功能路径不介入",
                                      force_ret)
                        : allow_force_construct_
                              ? std::format("功能路径开着（id={} ｜ 只在引擎答 false 时抬 ｜ 名册预检"
                                            "没过就不抬）⇒ 装机无需调任何东西",
                                            ids.empty() ? "(无)" : ids.c_str())
                              : std::string("关着（`allow_force_construct=false`）⇒ 引擎答 false 就"
                                            " false，选人页不会出现我们的角色");
                ARC_LOGI("构造探针：已挂在 模块+0x%x ｜ 抬升返回值：%s ｜ 派发改写：%s",
                         static_cast<uint32_t>(profile.partners.partner_init), lift.c_str(),
                         (force_byte < 0 && force_index < 0 && mode < 0 && force_ret < 0)
                             ? "四个开关都关着 ⇒ 除了上面那条抬升，探针只观察、不动任何指令"
                             : std::format("本轮开着（模式={}、臂号 w12={}、下标 w9={}、窗口 "
                                           "id={}、返回值改写={})⇒ 只对那一个 id、只在进出"
                                           "函数的那一趟生效，出来就复原",
                                           mode, force_byte, force_index,
                                           window_id >= 0 ? static_cast<int>(window_id)
                                                          : ProbeWantedId(),
                                           force_ret)
                                   .c_str());
                // 25k 顺带把钩子自己的那份副本抄回来（只读）。`orig_handler` 是
                // shadowhook 用来"调用原函数"的那块跳板：开头是被**搬走**的原指令
                // （arm64 每条分支会被展开成 20~32 字节），最后一跳回到本库某个偏移。
                // 这一份决定一件事：引擎从入口往后，**第一个还在本库里执行的偏移**是哪
                // 一条 —— 我们 25j 那几个站点（+0x34/+0x40/+0x58）要是全落在被搬走的
                // 那一段里，"改了没反应"就有了物理解释；落在外面，⑥ 这一支也一起作废。
                const uintptr_t tramp = reinterpret_cast<uintptr_t>(
                    HookManager::GetOriginalForHook(reinterpret_cast<void *>(PartnerInitProbe)));
                const std::string tramp_hex = LiveBytesHex(tramp, 40);
                ARC_LOGI("钩子跳板：orig_handler=%p ｜ 前 40 字节=%s ｜ 挂载点=模块+0x%x 基址 %p ｜ "
                         "%s",
                         reinterpret_cast<void *>(tramp),
                         tramp_hex.empty() ? "读不到 ⇒ 这一行不作数" : tramp_hex.c_str(),
                         static_cast<uint32_t>(profile.partners.partner_init),
                         reinterpret_cast<void *>(lib_base),
                         tramp == 0 ? "跳板地址是 0 ⇒ 拿不到原函数，本轮所有\"调用原函数\"的读数都要重看"
                                    : "跳板在库外（匿名可执行段）⇒ 派发份数自检本来就看不见它");
                // 25k2：上面那份 40 字节跳板 + 真机第一次抄回来的入口 96 字节，两样一对，
                // 看出**入口被钩子占的不止我们那 4 字节**：+0x00 是一条 `b`（我们这一代
                // 写的），+0x04 还是 `br x16`、+0x08 还是一个 8 字节指针 —— 那是**上一代
                // 钩子**的绝对跳转（`ldr x16,#8 / br x16 / .quad 目标`，16 字节），我们
                // 这一代只盖掉了它头一条指令，身子留在原地。而我们"调用原函数"的跳板正好
                // 顺着这具身子走：头两条 = 把 +0x08 那个指针读进 x16，最后一跳回到 +0x04
                // 执行 `br x16` ⇒ 跳到那个指针指的地方。
                // 也就是说：引擎那次 `bl` 走进来的调用链上**挂着两层钩子**，我们看到的返回
                // 值是穿过上一代之后才拿到的。这一行只问一句"上一代是谁"——`dladdr` 只查
                // 符号表，一个字节都不改，退路和其它探针一样：不装钩子就一行都不打。
                uint32_t head_entry_word = 0;
                uint32_t head_br_word = 0;
                uint32_t prev_lo = 0;
                uint32_t prev_hi = 0;
                (void)ReadIntWordAt(dispatch, head_entry_word);
                (void)ReadIntWordAt(dispatch + 4, head_br_word);
                const bool prev_read = ReadIntWordAt(dispatch + 8, prev_lo) &&
                                       ReadIntWordAt(dispatch + 12, prev_hi);
                const uintptr_t prev_jump = static_cast<uintptr_t>(prev_lo) |
                                            (static_cast<uintptr_t>(prev_hi) << 32);
                std::string prev_note;
                if (!prev_read) {
                    prev_note = "指针读不到 ⇒ 这一行不作数";
                } else if (prev_jump == 0) {
                    prev_note = "指针是 0 ⇒ 入口那 16 字节不是钩子，上面那段读法要重看";
                } else {
                    Dl_info prev_info{};
                    if (dladdr(reinterpret_cast<void *>(prev_jump), &prev_info) != 0) {
                        prev_note = std::format(
                            "落在 {}（该模块基址 {}，偏移 +0x{:x}）｜ 最近符号 {}",
                            prev_info.dli_fname != nullptr ? prev_info.dli_fname : "(没有文件名)",
                            reinterpret_cast<void *>(prev_info.dli_fbase),
                            prev_jump - reinterpret_cast<uintptr_t>(prev_info.dli_fbase),
                            prev_info.dli_sname != nullptr ? prev_info.dli_sname : "(没有符号名)");
                    } else {
                        prev_note = "dladdr 认不出 ⇒ 不在任何已登记映射里（匿名可执行段）";
                    }
                }
                ARC_LOGI("入口头 16 字节：+0x00=%08x ｜ +0x04=%08x ｜ +0x08 的指针=%p ｜ %s",
                         head_entry_word, head_br_word,
                         reinterpret_cast<void *>(prev_jump), prev_note.c_str());
                // 25k3：光知道"上一代跳到哪"还不够，得知道**那里是什么**。两种可能各有
                // 完全不同的后果：
                //   A) 那里是 `Partner::Init` 自己的**搬家副本**（钩子框架把被盖掉的头几
                //      条指令重定位到别处，再跳回本库 +0x10 继续）⇒ 引擎真正执行的头 16
                //      字节不在我们反汇编的那个地址上，但 +0x10 之后仍在原地 ⇒ 我们 25j
                //      那几个站点（+0x34/+0x40/+0x58）照旧作数，只是"入口"这一条要重看。
                //   B) 那里是**另一个函数**（比如整条 Init 被重定向到别处的实现）⇒ 我们改
                //      的那张表和那段派发，引擎一趟都没走过 ⇒ 25g/25i/25j/25k 全部"改了
                //      没反应"一次性有了物理解释，且必须改到 B 那份上才算。
                // 分辨法只要一眼：把 `prev_jump` 开头 64 字节原样抄回来，和本库文件里
                // Init 的头（d1 01 43 ff）、+0x10 的头（fd 83 00 91）以及 Init 往后 16
                // 字节的原文逐字对。纯只读，一个字节都不改。
                if (prev_jump != 0) {
                    const std::string prev_body = LiveBytesHex(prev_jump, 64);
                    const bool same_as_head = prev_body.rfind("ff4301d1", 0) == 0;
                    const bool same_as_resume = prev_body.rfind("fd830091", 0) == 0;
                    ARC_LOGI("上一代目的地内容：前 64 字节=%s ｜ 距入口=%+td 字节 ｜ %s",
                             prev_body.empty() ? "读不到 ⇒ 这一行不作数" : prev_body.c_str(),
                             static_cast<std::ptrdiff_t>(prev_jump - dispatch),
                             same_as_head ? "开头就是 Init 的头一条指令 ⇒ 这是一条绕回自己的"
                                            "绝对跳转，引擎执行的仍是原地代码"
                                          : same_as_resume
                                                ? "开头就是 Init+0x10 那条 `add x29,sp,#0x20` ⇒ "
                                                  "头 16 字节被搬到这里执行，取指路径这一条重开"
                                                : "开头既不是 Init 的头也不是 +0x10 ⇒ "
                                                  "入口这一趟被交给了另一段代码");
                }
                // 25l：`+0x00` 那条 `b` 的目的地**只能在现场解**，不能照抄文档里的地址。
                // 本轮复核把先前那句"它落在库里 模块+0xE1B000"推翻了：25k 抄回的头 4 字节
                // = `d1030016`，小端拼成词是 0x160003d1；`b` 的立即数是 bits25-0，所以最高
                // 那个 0x16 里还剩 bit25=1 属于立即数 ⇒ imm26 = 0x020003d1，`<<2` 得到
                // 0x08000f44，第 27 位是 1 ⇒ 位移 = **−0x7fff0bc**（向后 127.98 MB），
                // 不是 +0xF44。capstone 按运行期地址反汇编给 `b #0x772063c000`，与手工解
                // 一致（复跑见报告.md §11-12）⇒ 目的在本库之外（基址 −0x71e5000）。
                // 但 |位移| = 134,213,820 < shadowhook 的 `b` 窗口 134,217,724
                // （sh_inst.c:177-178 `B: [-128M, +128M-4]`）⇒ 它**正好能**是一条分支岛，
                // 于是"对不上岛的来路"那条作废，两种解释重新并列。抄回来一眼定：
                //   · 开头 f0477fa9 = `LDP X16,X17,[SP,#-0x10]`（sh_a64.c:390 岛的序言）
                //     ⇒ 这一跳是我们自己那套设施，引擎执行的仍是原地代码；
                //   · 开头 50000058 = `LDR X16,#8` ⇒ 目的地又是一条绝对跳，真下一跳写在 +8
                //     那个 .quad 里 ⇒ 下面第二行把它也抄回来；
                //   · 开头 ff4301d1 / fd830091 = Init 的头 / Init+0x10 ⇒ 搬家副本；
                //   · 四条都不是 ⇒ 入口这一趟交给了段我们没见过的代码。
                const bool entry_is_b = (head_entry_word >> 26) == 0x05U;
                std::ptrdiff_t b_span = 0;
                uintptr_t b_dest = 0;
                if (entry_is_b) {
                    int64_t raw = static_cast<int64_t>(head_entry_word & 0x03FFFFFFU) << 2;
                    if ((raw & 0x08000000) != 0) raw -= 0x10000000;   // imm26<<2 是 28 位有符号
                    b_span = static_cast<std::ptrdiff_t>(raw);
                    b_dest = static_cast<uintptr_t>(static_cast<int64_t>(dispatch) + raw);
                }
                const std::string b_body = b_dest != 0 ? LiveBytesHex(b_dest, 64) : std::string{};
                Dl_info b_info{};
                const bool b_known = b_dest != 0 && dladdr(reinterpret_cast<void *>(b_dest), &b_info) != 0;
                const bool b_in_this_lib = b_known && reinterpret_cast<uintptr_t>(b_info.dli_fbase) == lib_base;
                const bool b_in_branch_window =
                    b_dest != 0 &&
                    static_cast<uint64_t>(b_span < 0 ? -b_span : b_span) <= 134217724ULL;
                ARC_LOGI("`b` 目的地：+0x00 词=%08x ｜ 位移=%+td ｜ 目的=%p（基址%+td）｜ 本库内=%s ｜ "
                         "dladdr=%s ｜ 落在 `b` 窗口内=%s ｜ 前 64 字节=%s ｜ %s",
                         head_entry_word, b_span, reinterpret_cast<void *>(b_dest),
                         static_cast<std::ptrdiff_t>(b_dest - lib_base),
                         b_in_this_lib ? "是" : "否",
                         b_known ? (b_info.dli_fname != nullptr ? b_info.dli_fname : "(没有文件名)")
                                 : "认不出（匿名可执行段 ⇒ 岛的来路）",
                         b_in_branch_window ? "是（≤128MB，够得着岛）" : "否",
                         b_body.empty() ? "读不到 ⇒ 这一行不作数" : b_body.c_str(),
                         b_body.empty() ? "读不到"
                         : b_body.rfind("f0477fa9", 0) == 0 ? "开头是 `LDP X16,X17,[SP,#-0x10]` ⇒ 分支岛序言，"
                                                            "这一跳是我们自己的设施，引擎执行的仍是原地代码"
                         : b_body.rfind("50000058", 0) == 0 ? "开头是 `LDR X16,#8` ⇒ 目的地又是一条绝对跳，"
                                                            "真下一跳的地址在 +8 那个 .quad（见下一行）"
                         : b_body.rfind("ff4301d1", 0) == 0 ? "开头就是 Init 的头 ⇒ 这一跳绕回原地，"
                                                            "\"改表无效\"必须另找原因"
                         : b_body.rfind("fd830091", 0) == 0 ? "开头是 Init+0x10 ⇒ 头 16 字节被搬到这里执行"
                                                            : "四条签名都不是 ⇒ 入口这一趟交给了陌生的代码");
                // 只有上一条认出"又是一条绝对跳"时才有意义：把那个 .quad 也解出来，一次到底。
                if (b_body.rfind("50000058", 0) == 0) {
                    uint32_t hop_lo = 0;
                    uint32_t hop_hi = 0;
                    const bool hop_ok = ReadIntWordAt(b_dest + 8, hop_lo) && ReadIntWordAt(b_dest + 12, hop_hi);
                    const uintptr_t hop =
                        hop_ok ? static_cast<uintptr_t>(hop_lo) |
                                     (static_cast<uintptr_t>(hop_hi) << 32)
                               : 0;
                    Dl_info hop_info{};
                    const bool hop_known = hop != 0 && dladdr(reinterpret_cast<void *>(hop), &hop_info) != 0;
                    const std::string hop_body = hop != 0 ? LiveBytesHex(hop, 32) : std::string{};
                    ARC_LOGI("岛的下一跳：+.quad=%p ｜ %s ｜ 最近符号 %s ｜ 前 32 字节=%s",
                             reinterpret_cast<void *>(hop),
                             hop_known ? (hop_info.dli_fname != nullptr ? hop_info.dli_fname
                                                                        : "(没有文件名)")
                                       : "dladdr 认不出（匿名可执行段）",
                             hop_known && hop_info.dli_sname != nullptr ? hop_info.dli_sname
                                                                        : "(没有符号名)",
                             hop_body.empty() ? "读不到 ⇒ 这一行不作数" : hop_body.c_str());
                }

                // 25i：④"我们写的字节不是被执行的那份"这一条，只靠读回自己改的那一格
                // 是证不掉的（读回的是我们写的那一份，本来就该是我们写的值）。所以先把
                // 这段派发的 16 字节指纹在本库**每一段**可执行映射里找一遍：出现两份以上
                // ⇒ 后面所有"改了没反应"都要挂到"改错了份"上去重做；只有一份 ⇒ ④ 里"另有
                // 一份代码"这支被排除，剩下的只能是取指路径或控制流。纯只读，不改任何字节。
                std::string copies;
                const int copy_wanted = ProbeWantedId();
                // 只给"表里的第几格"这个**下标**：表地址本身由每一份副本自己的
                // adrp/add 算（25k 第一版在这里传了"表在模块里的偏移"，被当成绝对地址
                // 用，报出来的那一格不在表里 ⇒ 那个 0x00 不作数，见 CountDispatchCopies）。
                const uint32_t copy_cell_index = static_cast<uint32_t>(
                    (copy_wanted >= 0 ? static_cast<uint32_t>(copy_wanted) : 0U) +
                    cfg::partners::kPartnerGateTableIndexBias);
                const size_t hit_count =
                    CountDispatchCopies(dispatch + kInitIndexOffset, copy_cell_index, copies);
                ARC_LOGI("派发份数自检：本库可执行段里这段派发指纹命中 %zu 处 ｜ 我们改的那份 = "
                         "%p ｜%s",
                         hit_count, reinterpret_cast<void *>(dispatch + kInitIndexOffset),
                         copies.empty() ? " 一处也没有 ⇒ 自检失败，本轮读数全部作废"
                                        : copies.c_str());
                // 本轮要定案的那一件事，用四份原样转储来判（全部只读）：
                //   1) 派发区 96 字节 —— 和取证文件的同一 96 字节逐字比；不一致 ⇒
                //      跑在内存里的根本不是我们反汇编的那段代码，所有推断一起作废。
                //      （arc_r25e 已比过：除钩子占用的头 16 字节之外逐字节相同。）
                //   2) 整张跳板表（连前面 16 字节上下文一起）—— 与文件同一段逐字比；
                //      （arc_r25e 也已比过：117 字节全同，含那一格的官方值 0x08 ⇒
                //      既没有重定位，也没有"第二个 101 字节"在那个地址上。）
                //   3) **臂体本身** `br x11` 起 196 字节 —— 前两份转储把"读的不是同一
                //      份字节"这条路堵死之后，唯一还没抄回来比过的就是它：表说这一格
                //      是 0x00，那就必然跳进 `0xe1a120` 那四条指令，而 `Init(98)` 实测
                //      返回 false。那四条指令在内存里究竟是不是我们读到的那四条，
                //      这一轮第一次有答案。
                //   4) 跳表之前唯一那条 `bl` 的**被调函数**开头 64 字节 —— `w20=id`
                //      要跨过它活下来，`x9=id+1` 才成立；它的目标地址由内存里那条
                //      `bl` 自己算出，和取证值对上才抄。
                //   5) `libcocos2dcpp.so` 的**每一段**可执行映射的 ELF 头 —— 上一轮只在
                //      前 8 段里数（这台机器实测 50 段），剩下 42 段没看过。
                const std::string live_code = LiveBytesHex(dispatch, 96);
                ARC_LOGI("派发区转储：模块+0x%x 起 96 字节 = %s",
                         static_cast<uint32_t>(profile.partners.partner_init),
                         live_code.empty() ? "读不到" : live_code.c_str());
                const std::string live_table = LiveBytesHex(
                    lib_base + gate_table_va_ - 16, cfg::partners::kPartnerGateTableEntries + 16);
                ARC_LOGI("实表转储：模块+0x%x 起 %zu 字节（前 16 字节是上下文）= %s",
                         static_cast<uint32_t>(gate_table_va_ - 16),
                         cfg::partners::kPartnerGateTableEntries + 16,
                         live_table.empty() ? "读不到" : live_table.c_str());
                if (profile.partners.partner_init_arms != 0 &&
                    profile.partners.partner_init_arms_size != 0) {
                    const std::string arms =
                        LiveBytesHex(lib_base + profile.partners.partner_init_arms,
                                     profile.partners.partner_init_arms_size);
                    ARC_LOGI("臂区转储：模块+0x%x 起 %zu 字节（br x11 + 全部臂体 + 函数尾）= %s",
                             static_cast<uint32_t>(profile.partners.partner_init_arms),
                             profile.partners.partner_init_arms_size,
                             arms.empty() ? "读不到" : arms.c_str());
                } else {
                    ARC_LOGW("臂区转储：本版本未取证 ⇒ 不抄（本轮无法判臂体字节）");
                }
                if (profile.partners.partner_init_bl != 0) {
                    const uintptr_t bl_pc = lib_base + profile.partners.partner_init_bl;
                    uint32_t bl_word = 0;
                    uintptr_t bl_target = 0;
                    const bool decoded =
                        ReadIntWordAt(bl_pc, bl_word) &&
                        DecodeBlTarget(bl_word, bl_pc, bl_target);
                    const bool matches =
                        decoded && bl_target == lib_base + profile.partners.partner_reset;
                    ARC_LOGI("跳表前那条调用：模块+0x%x 的指令 = %08x ｜ 由它自己算出的目的 = %s"
                             " ｜ 取证值 模块+0x%x ⇒ %s",
                             static_cast<uint32_t>(profile.partners.partner_init_bl), bl_word,
                             decoded ? std::format("{:x}", bl_target).c_str()
                                     : "算不出（那条指令不是 bl ⇒ 派发区不可信）",
                             static_cast<uint32_t>(profile.partners.partner_reset),
                             matches ? "同一个函数" : "对不上（推断作废）");
                    if (matches) {
                        const std::string head = LiveBytesHex(bl_target, kResetHeadDumpBytes);
                        ARC_LOGI("被调函数头转储：%zu 字节 = %s", kResetHeadDumpBytes,
                                 head.empty() ? "读不到" : head.c_str());
                    }
                }
                std::array<mem::MemRange, 64> ranges{};
                size_t range_count = 0;
                if (mem::ProcMaps::GetLibraryExecRanges(cfg::module::kLibName, ranges,
                                                        range_count)) {
                    std::string text;
                    for (size_t i = 0; i < range_count && i < 8; ++i) {
                        text += std::format(" {}[{:x}-{:x}{}]", i, ranges[i].start,
                                            ranges[i].end,
                                            IsElfHead(ranges[i].start) ? "*ELF" : "");
                    }
                    ARC_LOGI("引擎映射：%zu 段可执行（下面逐段数过，这里只列前 8 段的形状）｜"
                             " 基址 %p ｜%s",
                             range_count, reinterpret_cast<void *>(lib_base), text.c_str());
                    // **每一段**都读头 4 字节：上一轮这个循环被 `i < 8` 截断，50 段里
                    // 只数了 8 段，"有没有第二份"这一格其实没答。这里不截断。
                    const int wanted = ProbeWantedId();
                    size_t elf_heads = 0;
                    for (size_t i = 0; i < range_count; ++i) {
                        if (!IsElfHead(ranges[i].start)) continue;
                        ++elf_heads;
                        if (elf_heads > 8) continue;
                        const uintptr_t head = ranges[i].start;
                        uint32_t dispatch_word = 0;
                        (void)ReadIntWordAt(head + profile.partners.partner_init + 0x48,
                                            dispatch_word);
                        std::string cell_text = "这一格读不到";
                        if (wanted >= 0 &&
                            wanted < static_cast<int>(cfg::partners::kPartnerGateTableEntries)) {
                            // 同一个偏移在这一份映像里的那一格 —— 两份映像若有区别，
                            // 这一列是唯一能看出差别的读数。
                            uint8_t cell = 0;
                            if (ReadByteAt(head + gate_table_va_ +
                                               static_cast<uintptr_t>(
                                                   static_cast<size_t>(wanted) +
                                                   cfg::partners::kPartnerGateTableIndexBias),
                                           cell)) {
                                cell_text =
                                    std::format("id {} 那一格 = 0x{:02x}", wanted, cell);
                            }
                        }
                        ARC_LOGI("ELF 头 #%zu：0x%llx（段 %zu，%zu 字节）｜ 与我们的基址 %s ｜"
                                 " 派发 add 指令 = %08x ｜ %s",
                                 elf_heads, static_cast<unsigned long long>(head), i,
                                 static_cast<size_t>(ranges[i].end - head),
                                 head == lib_base ? "相同" : "**不同（第二份）**", dispatch_word,
                                 cell_text.c_str());
                    }
                    ARC_LOGI("引擎映射计数（全段核过）：%zu 段可执行，其中带 ELF 头 %zu 个 ⇒ %s",
                             range_count, elf_heads,
                             elf_heads <= 1 ? "只有一份引擎映像，\"第二张表\"这条解释到此为止"
                                            : "出现多份 ⇒ 我们写的可能不是被读的那一份");
                } else {
                    ARC_LOGW("引擎映射：一段都枚举不到 ⇒ 本轮无从判断有无第二份");
                }
            } else {
                ARC_LOGW("构造探针：挂不上 ⇒ 装载先后这一格本轮测不到（闸门本身不受影响）");
            }
        }
    }

    // 显示名：上面 `PartnerNameProbe` 那张分派表里我们那个 id 注定是空串，数据喂不进去，
    // 所以换的是**返回值**这一层。装之前先核四条指令的指纹；对不上 ⇒ 不装，代价只是名字
    // 仍然空白（与不装探针的上一版行为一致）。退路 = `allow_display_name=false`。
    if (allow_display_name_ && profile.partners.partner_name_by_id != 0 &&
        !CustomNameVariants().empty()) {
        auto &hook_manager = HookManager::Instance();
        if (hook_manager.EnsureReady()) {
            const uintptr_t name_entry = hook_manager.GetLibBase() +
                                         profile.partners.partner_name_by_id;
            std::array<uint32_t, kNameEntrySignature.size()> live{};
            bool code_ok = true;
            for (size_t i = 0; i < live.size(); ++i) {
                code_ok = ReadIntWordAt(name_entry + kNameEntrySignatureOffsets[i], live[i]) &&
                          live[i] == kNameEntrySignature[i] && code_ok;
            }
            std::string text;
            for (const auto &[id, texts] : CustomNameVariants()) {
                text += std::format(" id{}=名册「{}」/英文「{}」", id,
                                    texts.empty() ? "(空)" : texts.front(),
                                    CustomNameEn(id).empty() ? "(缺)" : CustomNameEn(id));
            }
            if (!code_ok) {
                ARC_LOGW("显示名钩子：入口 模块+0x%x 的指纹 = %08x %08x %08x %08x ｜ 期望"
                         " %08x %08x %08x %08x ⇒ 对不上（这段代码已被别人占走/不是取证那份）"
                         "⇒ 一个字节都不动，名字仍按官方空白",
                         static_cast<uint32_t>(profile.partners.partner_name_by_id), live[0],
                         live[1], live[2], live[3], kNameEntrySignature[0],
                         kNameEntrySignature[1], kNameEntrySignature[2],
                         kNameEntrySignature[3]);
            } else {
                static constexpr std::array<uint8_t, 16> kNameNoSignature{};
                uintptr_t target = 0;
                auto registration = hook_manager.RegisterInlineHook(
                    target, profile.partners.partner_name_by_id,
                    std::span<const uint8_t>(kNameNoSignature), PartnerNameProbe,
                    "partner display name", /*allow_offset_if_sig_empty=*/true);
                if (registration && hook_manager.CommitInlineHook(registration)) {
                    ARC_LOGI("显示名钩子：已挂在 模块+0x%x（入口指纹四条全对上）｜ 名字表：%s",
                             static_cast<uint32_t>(profile.partners.partner_name_by_id),
                             text.empty() ? "(无)" : text.c_str());
                } else {
                    ARC_LOGW("显示名钩子：指纹对得上但挂不上 ⇒ 名字仍按官方空白（其余一切照旧）");
                }
            }
        }
    }

    // 解锁名单（选人页那枚锁头的唯一活输入）：不写名单文件、不写引擎内存里的向量，
    // 只在**引擎自己给这条名单赋值的那一瞬间**把我们的 id 补进它拿到的那份 src ——
    // 之后 assign、把 src 那份副本交给引擎自己的持久化入口，全是引擎自己的代码
    // （取证与三条护栏见上面 `UnlockListSetterProbe` 的注释，机制见
    // evidence/round25/报告.md §16.15）。
    // 装之前两件事必须都成立：入口 6 条指令指纹全对上，且本进程里 `std::vector<int32_t>`
    // 的布局和引擎 `+0x34` 那条 `ldp` 的读法现场验过一致。任一条不成立 ⇒ 不装，
    // 代价只是角色仍然带锁、点不动（= 这一版之前的行为）。退路 = `allow_unlock_list=false`。
    if (allow_unlock_list_ && profile.partners.partner_unlock_list_setter != 0 &&
        !CustomIds().empty()) {
        auto &hook_manager = HookManager::Instance();
        if (hook_manager.EnsureReady()) {
            const uintptr_t setter_entry = hook_manager.GetLibBase() +
                                           profile.partners.partner_unlock_list_setter;
            std::array<uint32_t, kUnlockSetterSignature.size()> live{};
            bool code_ok = true;
            for (size_t i = 0; i < live.size(); ++i) {
                code_ok =
                    ReadIntWordAt(setter_entry + kUnlockSetterSignatureOffsets[i], live[i]) &&
                    live[i] == kUnlockSetterSignature[i] && code_ok;
            }
            const bool layout_ok = UnlockVectorLayoutOk();
            if (!code_ok) {
                ARC_LOGW("解锁名单钩子：入口 模块+0x%x 的指纹 = %08x %08x %08x %08x %08x %08x ｜ "
                         "期望 %08x %08x %08x %08x %08x %08x ⇒ 对不上（不是取证那个入口）"
                         "⇒ 一个字节都不动，角色保持官方那种带锁的样子",
                         static_cast<uint32_t>(profile.partners.partner_unlock_list_setter),
                         live[0], live[1], live[2], live[3], live[4], live[5],
                         kUnlockSetterSignature[0], kUnlockSetterSignature[1],
                         kUnlockSetterSignature[2], kUnlockSetterSignature[3],
                         kUnlockSetterSignature[4], kUnlockSetterSignature[5]);
            } else if (!layout_ok) {
                ARC_LOGW("解锁名单钩子：入口指纹对上了，但本进程里 `vector<int32_t>` 的三个指针"
                         "布局和引擎 `ldp x1,x2,[x20]` 的读法验不过 ⇒ 不装（装了就是给 assign "
                         "喂野指针），角色保持带锁");
            } else {
                static constexpr std::array<uint8_t, 16> kUnlockNoSignature{};
                uintptr_t target = 0;
                auto registration = hook_manager.RegisterInlineHook(
                    target, profile.partners.partner_unlock_list_setter,
                    std::span<const uint8_t>(kUnlockNoSignature), UnlockListSetterProbe,
                    "partner unlock list", /*allow_offset_if_sig_empty=*/true);
                if (registration && hook_manager.CommitInlineHook(registration)) {
                    g_unlock_hook_installed.store(true, std::memory_order_relaxed);
                    ARC_LOGI("解锁名单钩子：已挂在 模块+0x%x（入口 6 条指纹全对上、向量布局现场验过）"
                             "⇒ 引擎下一次给名单赋值时，把我们那几个 id 补在它拿到的那份里；"
                             "语言变了之后由「语言同步」那条路径主动交回一份新的",
                             static_cast<uint32_t>(profile.partners.partner_unlock_list_setter));
                } else {
                    ARC_LOGW("解锁名单钩子：指纹对得上但挂不上 ⇒ 名单原样（角色仍带锁，其余照旧）");
                }
            }
        }
    }

    // ── round42：补挂引擎技能对象的那个入口 ──────────────────────────────────
    // 装之前先核 11 条指令：入口 8 条（`sub sp,#0x40` 那一串）钉死"x0 是记录、x1 是 string"，
    // 另外 3 条钉死 `+0x24` 拷贝 string、`+0x2c` 调工厂、`+0x34` 落在 `+0xd0`。
    // 任一条对不上 ⇒ 不记地址 ⇒ 一个技能都不挂（= r41 及之前的行为，不会崩）。
    // 退路：`allow_engine_abilities=false`。
    if (allow_engine_abilities_ && profile.partners.partner_ability_attach != 0) {
        auto &hook_manager = HookManager::Instance();
        if (hook_manager.EnsureReady()) {
            const uintptr_t entry =
                hook_manager.GetLibBase() + profile.partners.partner_ability_attach;
            std::array<uint32_t, kAbilityAttachSignature.size()> live{};
            bool code_ok = true;
            for (size_t i = 0; i < live.size(); ++i) {
                code_ok = ReadIntWordAt(entry + i * 4, live[i]) &&
                          live[i] == kAbilityAttachSignature[i] && code_ok;
            }
            for (size_t i = 0; i < kAbilityAttachExtra.size(); ++i) {
                uint32_t word = 0;
                code_ok = ReadIntWordAt(entry + kAbilityAttachExtraOffsets[i], word) &&
                          word == kAbilityAttachExtra[i] && code_ok;
            }
            if (!code_ok) {
                ARC_LOGW("技能补挂：入口 模块+0x%x 的指纹 = %08x %08x %08x %08x ｜ 期望 "
                         "%08x %08x %08x %08x ⇒ 对不上（不是取证那个入口）⇒ 一个技能都不挂",
                         static_cast<uint32_t>(profile.partners.partner_ability_attach),
                         live[0], live[1], live[2], live[3], kAbilityAttachSignature[0],
                         kAbilityAttachSignature[1], kAbilityAttachSignature[2],
                         kAbilityAttachSignature[3]);
            } else {
                g_ability_attach_va.store(entry, std::memory_order_relaxed);
                std::string keys;
                for (const int id : CustomIds()) {
                    const std::string key = SkillKeyFor(id);
                    if (key.empty()) continue;
                    keys += keys.empty() ? "" : "、";
                    keys += std::format("{}=「{}」", id, key);
                }
                ARC_LOGI("技能补挂：入口 模块+0x%x 的 11 条指纹全对上 ⇒ 解锁名单每次赋值之后"
                         "按名册给这几号补挂：%s（空=这一轮一个都没有）",
                         static_cast<uint32_t>(profile.partners.partner_ability_attach),
                         keys.empty() ? "(无)" : keys.c_str());
            }
        }
    }
}

bool CustomPartners::GateApplied() const {
    std::scoped_lock lock(gate_mutex_);
    return gate_patch_.IsApplied();
}

std::string CustomPartners::MergeRoster(std::string_view official_json,
                                        std::string &error) const {
    error.clear();
    if (!enabled_) return std::string(official_json);

    const Json official = Json::parse(official_json, nullptr, false);
    if (official.is_discarded() || !official.is_array()) {
        error = "官方名册不是 JSON 数组";
        return {};
    }
    const Json extras = Json::parse(kExtraPartnerRecords, nullptr, false);
    if (extras.is_discarded() || !extras.is_array()) {
        error = "内嵌角色记录解析失败";
        return {};
    }

    // 尾部插入，而不是"解析整份再 dump"：官方那 99 条解析出来的内容**一个都不动**。
    // 曲库/包列表那边整体重排过（缩进去掉、键按字母序），引擎确实吃得下，但名册
    // 没有实测证据；只动尾巴把风险面压到最小（C4：tools/check_roster_merge.py 逐条复算）。
    std::string merged(official_json);
    const size_t close = merged.rfind(']');
    if (close == std::string::npos) {
        error = "官方名册结尾没有 ]";
        return {};
    }
    size_t insert_at = close;
    while (insert_at > 0 && (merged[insert_at - 1] == '\n' || merged[insert_at - 1] == '\r' ||
                             merged[insert_at - 1] == ' ' || merged[insert_at - 1] == '\t')) {
        --insert_at;
    }
    if (insert_at == 0) {
        error = "官方名册结尾形状异常（没有元素收尾符）";
        return {};
    }

    std::string addition;
    size_t appended = 0;
    for (const Json &source_record : extras) {
        if (!source_record.is_object() || !source_record.contains("character_id") ||
            !source_record.at("character_id").is_number_integer()) {
            error = "内嵌角色记录缺少 character_id";
            return {};
        }
        const int id = source_record.at("character_id").get<int>();
        if (HasRosterId(official, id)) {
            // 官方以后真的发行这个 id ⇒ 我们让路，不改写官方角色。
            ARC_LOGI("新增角色：id %d 已在官方名册里，我们的记录不追加（让位给官方）", id);
            continue;
        }
        if (!IsCustomId(id)) {
            // 被 `disabled_ids` 停用 ⇒ 记录也不追加（判据与闸门/构造/名字那几路同一个，
            // 都是从 `CustomIds()` 走）。这一号在引擎里就当作没有：不追加正好让名册与
            // 数组两边对齐，不会留下"数组里有这颗、名册里没这条记录"那种
            // `0x14a0a8c` 空指针的形状。
            continue;
        }
        Json record = source_record;
        // 技能名：默认**用生成物里这一号自己带的那份**（多条角色各带各的 —— 豆包挂
        // `frags_kou`、哈基米挂 `skill_saya_konzetsu`，谁也不顶谁）。配置里那一格显式填了
        // 才顶掉（手动挡，给真机那一轮试客户端自己实现的翻倍技能用）：空串 = 不顶。
        if (!skill_id_.empty()) record["skill_id"] = skill_id_;
        addition += appended == 0 && merged[insert_at - 1] == '[' ? "" : ",";
        addition += "\n";
        addition += record.dump(-1, ' ', false, Json::error_handler_t::replace);
        ++appended;
    }
    if (appended == 0) return merged;

    // **等长交付**（round-23 真机实测的教训，取证见 evidence/round23/报告.md §6）：
    // 引擎全库只有一个 `AAsset_read` 调用点，它按我们报的长度分配缓冲区，并且
    // "读到的字节 < 报的长度"就判整份资产失败 ⇒ 名册只要比官方长，任何一次读失手都会
    // 变成"空名册 → 原生崩溃"。所以合并版必须和官方**一样长**：多出来的字节从官方文本里
    // 字符串外面的空白腾；腾不出来就交回官方（角色不出现，但不崩）。
    std::string prefix = merged.substr(0, insert_at);
    std::string suffix = merged.substr(insert_at);
    const size_t freed = ReclaimWhitespace(prefix, addition.size());
    if (freed != addition.size()) {
        error = "官方名册里没有足够的字符串外空白来等长交付";
        return {};
    }
    merged = prefix + addition + suffix;

    // 自检：这是"把改写过的字节交给引擎"的边界。三条都要过 —— 能解析、是数组、
    // 条数正好等于官方 + 我们追加的，**而且官方那 %zu 条逐条比对必须一字不改**
    // （腾空白只许动分隔符之间的空白）。任何一条不对就交回官方原文。
    const Json check = Json::parse(merged, nullptr, false);
    if (check.is_discarded() || !check.is_array() ||
        check.size() != official.size() + appended ||
        merged.size() != official_json.size()) {
        ARC_LOGE("名册合并自检失败（重解析不通过 / 条数不对 / 长度不等），本次交回官方名册");
        return std::string(official_json);
    }
    for (size_t i = 0; i < official.size(); ++i) {
        if (check[i] != official[i]) {
            ARC_LOGE("名册合并自检失败（官方第 %zu 条被改动），本次交回官方名册", i);
            return std::string(official_json);
        }
    }
    ARC_LOGI("名册合并：追加 %zu 条自定义角色（官方 %zu 条 → 共 %zu 条 ｜ 等长交付 %zu 字节 ｜ "
             "腾出 %zu 字节分隔空白 ｜ 官方 %zu 条逐条比对未变）",
             appended, official.size(), check.size(), merged.size(), freed, official.size());
    return merged;
}

namespace {

// 尾巴抄几条、以及"这一条读不到"用哪个记号（-1 是官方数组真会出现的值，不能拿来当记号）。
constexpr size_t kTailDumpRecords = 12;
constexpr int32_t kUnreadIdMark = std::numeric_limits<int32_t>::min();

// 走到"引擎的搭档记录数组"那一层，把数组的实际情况取出来。
// 链条（全部是静态量出来的，取证见 evidence/round23/报告.md §7、evidence/round25/闸门补丁.md）：
//   模块+0x1bc28f0 → 单例 → +0x78 数据源 → +0x18 持有者 → +0x18/+0x20 数组 begin/end
//   → 每个元素是指向记录的指针，记录 +0xc = character_id。
// 每一跳都先过 `IsReadable`；任何一跳取不到就返回 false，并把卡住的位置写进 `stage`
// —— 调用方只打一行"取不到"，不猜。
struct RecordArray {
    uintptr_t holder = 0;
    size_t count = 0;
    size_t readable = 0;
    size_t unreadable = 0;
    size_t hits = 0;
    int32_t first_id = 0;
    int32_t last_id = 0;
    // 0..99 里**没出现**的那些号（逗号分隔）。官方名册自己就缺 98，所以"缺 98"
    // 是官方形状；只有当 98 出现在数组里、而名册里没有它时才是事故方向。
    std::string missing;
    // 每一条记录 `+0xc` 的读数里，数组末尾那几条（`#下标=读数`，读不到记成 `读不到`）。
    // 有了它，"末尾那几条到底带着哪个 id"就是能直接看一眼的东西，而不是从"缺哪些"倒推。
    std::string tail;
    // `+0xc` 读到过的那些号（0..199）。这是"引擎按 id 能不能认领到一条真记录"的**实测**
    // 口径 —— 白块保险只认这一格：这一格没这个号，就不把号交给解锁名单。
    std::array<bool, static_cast<size_t>(cfg::partners::kPartnerAskIdMax) + 1> present{};
    // 同一个 id 出现了不止一次 ⇒ 多出来的那几条十有八九是"记录没被填成它该带的 id"
    // （round28：末尾 7 条的 `+0xc` 都不是 100..106，而数组里 0..99 一条不缺）。
    size_t duplicate_records = 0;
};

bool WalkRecordArray(uintptr_t module_base, int wanted, RecordArray &out, const char *&stage) {
    stage = "";
    out = {};
    uintptr_t singleton = 0;
    if (module_base == 0 || !ReadPointerAt(module_base + kSingletonSlotOffset, singleton)) {
        stage = "单例槽读不到/为空";
        return false;
    }
    uintptr_t source = 0;
    if (!ReadPointerAt(singleton + kDataSourceOffset, source)) {
        stage = "名册数据源还没建";
        return false;
    }
    uintptr_t holder = 0;
    if (!ReadPointerAt(source + kRosterHolderOffset, holder)) {
        stage = "名册持有者还没建";
        return false;
    }
    uintptr_t begin = 0;
    if (!ReadPointerAt(holder + kRecordsBeginOffset, begin)) {
        stage = "记录数组 begin 读不到/为空";
        return false;
    }
    uintptr_t end = 0;
    const bool end_readable = ReadPointerAt(holder + kRecordsEndOffset, end);
    // begin==end==空向量刚默认构造时的那种 0：数组还没建立，这是合法状态，不是"读不到"。
    if (!end_readable && begin == 0) {
        stage = "";
        out.holder = holder;
        return true;
    }
    if (!end_readable || end < begin || (end - begin) % sizeof(uintptr_t) != 0 ||
        (end - begin) / sizeof(uintptr_t) > kMaxProbedRecords ||
        (begin != 0 && !mem::ProcMaps::IsReadable(begin, end - begin))) {
        stage = "记录数组区间不成立";
        return false;
    }
    out.holder = holder;
    out.count = (end - begin) / sizeof(uintptr_t);
    // 末尾这几条要按原样抄回来（round28 的白块就出在末尾：数组比官方多出来的那几条
    // 确实在，但 `+0xc` 不是我们给的那些号）。只抄尾巴，不抄整条 108 格。
    std::vector<int32_t> ids;
    ids.reserve(out.count);
    const size_t tail_from =
        out.count > kTailDumpRecords ? out.count - kTailDumpRecords : 0;
    for (size_t i = 0; i < out.count; ++i) {
        uintptr_t record = 0;
        int32_t id = 0;
        if (!ReadPointerAt(begin + i * sizeof(uintptr_t), record) ||
            !ReadIntAt(record + kRecordIdOffset, id)) {
            ++out.unreadable;
            ids.push_back(kUnreadIdMark);
            continue;
        }
        if (out.readable == 0) out.first_id = id;
        out.last_id = id;
        ++out.readable;
        ids.push_back(id);
        if (id == wanted) ++out.hits;
        if (id >= cfg::partners::kPartnerAskIdMin && id <= cfg::partners::kPartnerAskIdMax) {
            bool &cell = out.present[static_cast<size_t>(id)];
            if (cell) ++out.duplicate_records;
            cell = true;
        }
    }
    for (size_t i = tail_from; i < ids.size(); ++i) {
        out.tail += i == tail_from ? "" : ",";
        out.tail += "#" + std::to_string(i) + "=";
        if (ids[i] == kUnreadIdMark) out.tail += "读不到";
        else out.tail += std::to_string(ids[i]);
    }
    // "缺哪几格"分两段拼，别让它变成一条 300 字的串（100..199 官方本来就没有）：
    //   ① 官方那 0..99 —— 跳板表覆盖得到、引擎本来就该一条条有；
    //   ② 我们自己的 id —— 落在 100 号往后时，数组里有没有这一颗**只取决于抬升成没成**，
    //      所以它才是"上没上屏"的那条硬证据，单独带一个「(我们的)」尾巴标出来。
    constexpr int kOfficialIdMax =
        static_cast<int>(cfg::partners::kPartnerGateTableEntries) - 2;   // = 99
    for (int id = cfg::partners::kPartnerAskIdMin; id <= kOfficialIdMax; ++id) {
        if (out.present[static_cast<size_t>(id)]) continue;
        out.missing += out.missing.empty() ? "" : ",";
        out.missing += std::to_string(id);
    }
    for (const int id : CustomIds()) {
        if (id < cfg::partners::kPartnerAskIdMin || id > cfg::partners::kPartnerAskIdMax) continue;
        if (out.present[static_cast<size_t>(id)]) continue;
        out.missing += out.missing.empty() ? "" : ",";
        out.missing += std::to_string(id) + "(我们的)";
    }
    return true;
}

std::vector<int> RosterPresentIds(bool &usable) {
    usable = false;
    RecordArray array;
    const char *stage = "";
    // `wanted` 传一个不可能当 id 用的值：这一趟只要 `present`，不关心命中次数。
    if (!WalkRecordArray(HookManager::Instance().GetLibBase(), kUnreadIdMark, array, stage)) {
        return {};
    }
    std::vector<int> out;
    for (size_t id = 0; id < array.present.size(); ++id) {
        if (array.present[id]) out.push_back(static_cast<int>(id));
    }
    // 「我们的第一号已经被数组认下」= 装载这一趟已经过完我们这一批（我们那几条是最后追加的）。
    // 到这一步才有资格筛；没到这一步，调用方按老规矩全补。
    const std::vector<int> &ours = CustomIds();
    usable = !ours.empty() && ours.front() >= cfg::partners::kPartnerAskIdMin &&
             ours.front() <= cfg::partners::kPartnerAskIdMax &&
             array.present[static_cast<size_t>(ours.front())];
    return out;
}

// 名册那张「按 id 查记录」的哈希表里，载荷格就挨着键：选人页的过滤器 `0x14a0870` 在这张表上
// 命中之后做的是 `14a0b60: x22 = [node+0x18]`，之后一路把 `x22` 当那条记录用（取证见
// `evidence/round24/引擎机制调研.md` §3.3；`node+0x0` 是 next、`node+0x10` 是键，就是我们
// 已经在走的那条链）。⇒ **表里那个键指向的对象，就是引擎按 id 认领时要读 `+0xc` 的那个对象**，
// 补号只从这一格走：键是谁就写成谁，不拿数组下标猜"这条大概是几号"。
constexpr size_t kNodeValueOffset = 0x18;
// 官方那 99 颗（连我们那颗走通了臂的 98）都落在跳板表覆盖得到的号段里 ⇒ 拿它们当对照。
constexpr int kMapLayoutProbeIdMax =
    static_cast<int>(cfg::partners::kPartnerGateTableEntries) - 2;  // = 99

void RepairRecordIdsByMap(const char *reason) {
    // 选人页那条向量就在持有者 +0x0 ⇒ 这个函数返回的正是那张表的宿主。
    const uintptr_t holder = UnlockListVectorAddress();
    int64_t map_count = 0;
    uintptr_t node = 0;
    if (holder == 0 || !ReadLongAt(holder + kMapCountOffset, map_count) || map_count <= 0 ||
        map_count > static_cast<int64_t>(kMaxProbedRecords) ||
        !ReadPointerAt(holder + kMapHeadOffset, node)) {
        return;
    }
    const std::vector<int> &ours = CustomIds();
    size_t walked = 0;
    size_t probe_checked = 0;
    size_t probe_mismatch = 0;
    std::string targets;
    std::vector<std::pair<uintptr_t, int32_t>> todo;
    while (node != 0 && static_cast<int64_t>(walked) < map_count) {
        int32_t key = 0;
        if (!ReadIntAt(node + kNodeKeyOffset, key)) break;
        ++walked;
        uintptr_t record = 0;
        int32_t stored = 0;
        const bool record_ok = ReadPointerAt(node + kNodeValueOffset, record);
        const bool stored_ok = record_ok && ReadIntAt(record + kRecordIdOffset, stored);
        if (std::find(ours.begin(), ours.end(), key) != ours.end()) {
            if (record_ok && stored_ok && stored != key) {
                todo.emplace_back(record, key);
                targets += targets.empty() ? "" : ",";
                targets += std::to_string(key);
            }
        } else if (key >= cfg::partners::kPartnerAskIdMin && key <= kMapLayoutProbeIdMax) {
            // 对照：官方那些键要满足「键 == 它指的那条记录的 `+0xc`」。差一条就说明 +0x18
            // 不是那条记录的落点（或者这张表根本不是那个形状）⇒ 一颗都不写。
            ++probe_checked;
            if (!(record_ok && stored_ok && stored == key)) ++probe_mismatch;
        }
        uintptr_t next = 0;
        if (!ReadPointerAt(node + kNodeNextOffset, next)) break;
        node = next;
    }
    const unsigned call = g_record_id_repair.fetch_add(1, std::memory_order_relaxed) + 1;
    if (todo.empty()) {
        // 「要补 0 颗」也要留一次：它同时兼容"补过了、已经全对"和"表里还没有我们的键"，
        // 靠对照那两格分开说。报两次封顶，别刷屏。
        if (call <= 2) {
            ARC_LOGI("名册补号（%s）：第%u次 ｜ 表走通 %zu/%lld 格 ｜ 对照 %zu 格（其中错位 %zu 格）｜ "
                     "要补 0 颗（表里没有『我们的键带着别的号』这一格）",
                     reason, call, walked, static_cast<long long>(map_count), probe_checked,
                     probe_mismatch);
        }
        return;
    }
    if (probe_checked < 90 || probe_mismatch != 0) {
        ARC_LOGW("名册补号（%s）：第%u次 ｜ 想补的是 id %s ｜ 但对照只走通 %zu 格、其中错位 %zu 格 "
                 "⇒ `node+0x18` 不是那条记录的落点，一颗都不写",
                 reason, call, targets.c_str(), probe_checked, probe_mismatch);
        return;
    }
    size_t wrote = 0;
    std::string detail;
    for (const auto &[record, key] : todo) {
        int32_t before = 0;
        ReadIntAt(record + kRecordIdOffset, before);
        (void)WriteRecordId(reinterpret_cast<void *>(record), key);
        int32_t after = 0;
        const bool after_ok = ReadIntAt(record + kRecordIdOffset, after);
        if (after_ok && after == key) ++wrote;
        detail += detail.empty() ? "" : "、";
        detail += std::format("{}@{:x}：{}→{}（{}）", key, record, before, after,
                              after_ok && after == key ? "写了" : "没写成");
    }
    // 写完立刻从记录数组那一侧复查：补到的那颗是不是引擎画格子用的那一条，只有这一层能答。
    bool usable_after = false;
    const std::vector<int> present_after = RosterPresentIds(usable_after);
    size_t ours_present = 0;
    for (const int id : ours) {
        if (std::find(present_after.begin(), present_after.end(), id) != present_after.end()) {
            ++ours_present;
        }
    }
    ARC_LOGI("名册补号（%s）：第%u次 ｜ 表走通 %zu/%lld 格 ｜ 对照 %zu 格全对（键＝它指的那条记录的 "
             "+0xc）⇒ 落点是 +0x18 ｜ 补上 %zu/%zu 颗：%s ｜ 补后记录数组认到我们 %zu/%zu 颗",
             reason, call, walked, static_cast<long long>(map_count), probe_checked, wrote,
             todo.size(), detail.c_str(), ours_present, ours.size());
}

// 按 id 从名册那张哈希表里取**记录指针**（只读，一个字节都不写）。
// 与 `RepairRecordIdsByMap` 走的是同一张表、同一套偏移，所以拿到的那颗指针就是引擎自己按 id
// 认领时要读 `+0xc` 的那个对象。找不到 / 形状不成立 / `+0xc` 对不上都返回 0 —— 调用方必须把 0
// 当成"这一号现在拿不到"，绝不能拿它去调引擎的函数。
uintptr_t RecordPointerForId(int id) {
    if (id < 0) return 0;
    const uintptr_t holder = UnlockListVectorAddress();
    int64_t map_count = 0;
    uintptr_t node = 0;
    if (holder == 0 || !ReadLongAt(holder + kMapCountOffset, map_count) || map_count <= 0 ||
        map_count > static_cast<int64_t>(kMaxProbedRecords) ||
        !ReadPointerAt(holder + kMapHeadOffset, node)) {
        return 0;
    }
    int64_t walked = 0;
    while (node != 0 && walked < map_count) {
        int32_t key = 0;
        if (!ReadIntAt(node + kNodeKeyOffset, key)) return 0;
        ++walked;
        if (key == id) {
            uintptr_t record = 0;
            int32_t stored = 0;
            if (!ReadPointerAt(node + kNodeValueOffset, record) || record == 0 ||
                !ReadIntAt(record + kRecordIdOffset, stored) || stored != id) {
                return 0;
            }
            return record;
        }
        uintptr_t next = 0;
        if (!ReadPointerAt(node + kNodeNextOffset, next)) return 0;
        node = next;
    }
    return 0;
}

// ── round42：给自定义角色补挂「引擎自己的技能对象」────────────────────────────
// 引擎给搭档挂技能只有一个入口（全库仅 2 个调用方 `0xFED908`/`0xFED98C`，都在解析函数
// `0xFEC678` 里）：
//   `void f(Partner* /*x0*/, const std::string& skill_id /*x1*/)`
// 它把 x1 拷成局部 string、交给按字符串键取对象的工厂 `0x908268`，然后**无条件**
// `str x0,[x19,#0xd0]`（`0x1314064`）、非空就 retain —— **不释放旧值**，所以我们只在
// `+0xd0` 还是 0 的时候调它（否则每调一次漏一个对象）。
//
// x0 必须是**引擎自己会挑的那一条**。解析函数挑的办法（`0xFEC780` 起，逐条取证）：
//   `ldp x8,x9,[x0,#0x18]` → 线性扫 8 字节指针 → `ldr w10,[x11,#0xc]` → `cmp w10,w20`
//   命中就 `mov x20,x11`；扫完没命中就 `ldr x20,[x0,#0x68]`（= id -1 的哨兵）。
// ⇒ 我们照抄同一套找法（`ArrayRecordForId`）。**数组里没有这一号就一个字节都不动**：
//   哨兵绝对不能碰 —— 碰了等于把所有角色都换成我们的技能。
//
// 用哪把键 = 名册里这一号自己带的 `skill_id`（与引擎解析时读的是同一份），所以我们挂上去的
// 与引擎本来该挂的是同一个对象；空串 = 这一号没有引擎技能，不挂。
//
// 这一步是**兜底**：引擎解析时如果已经自己挂上了，`+0xd0` 就不是 0，我们什么都不做，
// 只在日志里说"引擎已经挂过"。所以无论引擎的解析跑在我们前面还是后面，行为都一样，
// 日志会把到底是哪一种写出来。
uintptr_t ArrayRecordForId(int id) {
    if (id < 0) return 0;
    const uintptr_t holder = UnlockListVectorAddress();
    uintptr_t begin = 0;
    uintptr_t end = 0;
    if (holder == 0 || !ReadPointerAt(holder + kRecordsBeginOffset, begin) ||
        !ReadPointerAt(holder + kRecordsEndOffset, end)) {
        return 0;
    }
    if (end < begin || (end - begin) % sizeof(uintptr_t) != 0 ||
        (end - begin) / sizeof(uintptr_t) > kMaxProbedRecords ||
        (begin != 0 && !mem::ProcMaps::IsReadable(begin, end - begin))) {
        return 0;
    }
    const size_t count = (end - begin) / sizeof(uintptr_t);
    for (size_t i = 0; i < count; ++i) {
        uintptr_t record = 0;
        int32_t stored = 0;
        if (!ReadPointerAt(begin + i * sizeof(uintptr_t), record) || record == 0 ||
            !ReadIntAt(record + kRecordIdOffset, stored)) {
            continue;
        }
        if (stored == id) return record;
    }
    return 0;
}

void AttachEngineAbilities(const char *reason) {
    const uintptr_t attach_va = g_ability_attach_va.load(std::memory_order_relaxed);
    if (attach_va == 0) return;
    const unsigned call = g_ability_attach_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    std::string detail;
    size_t attached = 0;
    size_t already = 0;
    size_t absent = 0;
    size_t nokey = 0;
    for (const int id : CustomIds()) {
        const std::string key = CustomPartners::Instance().SkillKeyFor(id);
        std::string note;
        const uint32_t flags = AbilityFlags(id);
        // 自动播放那两只（98 / 102）的机制**完全归我们自己** ⇒ 一个字节都不动。
        // 血条那两只（101 / 104）r46 起**也要补挂**：`gauge_hard` / `gauge_tempest` 都是引擎
        // 自己认的键（`0x9082ec` / `0x909580` 两条比较），挂上去之后卡面「技能」那一格是官方
        // 文案、引擎自己也认这一局是哪种血条（`CharacterAbilityTempestGauge::+0x58` =
        // `0x182db78` 就是 `mov w0,#6; ret`）。我们自己的钩子只补官方**没有**的那一笔
        // （困难条的 FAR 不回血、融合条的宿命光下限），两套不打架。
        const bool ours_only =
            flags != 0 &&
            (flags & (cfg::partners::kAbilityCustomGauge | cfg::partners::kAbilityCustomGaugeHard)) == 0;
        if (ours_only) {
            ++nokey;
            note = "归我们自己的机制（不碰）";
        } else if (key.empty()) {
            ++nokey;
            note = "无键";
        } else {
            const uintptr_t record = ArrayRecordForId(id);
            if (record == 0) {
                ++absent;
                note = "数组里没有（引擎会退哨兵，我们不碰）";
            } else {
                // ⚠️ 不能用 `ReadPointerAt`：它读到 0 会返回 false（那是"空"而不是"读不到"），
                // 于是这一格永远是"+0xd0 读不到"、一次都挂不上。r42 真机就是这么空转的。
                int64_t before = 0;
                if (!ReadLongAt(record + kPartnerAbilityOffset, before)) {
                    ++absent;
                    note = "+0xd0 读不到";
                } else if (before != 0) {
                    ++already;
                    note = std::format("引擎已挂@{:x}", before);
                } else if (g_ability_attached.fetch_add(1, std::memory_order_relaxed) >=
                           kAbilityAttachBudget) {
                    // 挂过这么多次还没稳下来 ⇒ 有东西在反复把 `+0xd0` 清回 0。继续挂只会一直漏
                    // 对象（那个入口无条件覆盖、不释放旧的），所以到此为止并说清楚。
                    note = "已达补挂上限，不再挂（+0xd0 一直被清零）";
                } else {
                    reinterpret_cast<void (*)(void *, const std::string &)>(attach_va)(
                        reinterpret_cast<void *>(record), key);
                    uintptr_t after = 0;
                    if (ReadPointerAt(record + kPartnerAbilityOffset, after) && after != 0) {
                        ++attached;
                        note = std::format("挂上「{}」@{:x}", key, after);
                    } else {
                        note = std::format("挂了但 +0xd0 仍是 0（工厂不认「{}」这把键）", key);
                    }
                }
            }
        }
        detail += detail.empty() ? "" : "、";
        detail += std::format("{}={}", id, note);
    }
    // 每次赋值都会走到这里，所以只报前 3 次（与其余早退路同一限量口径）。
    if (call <= 3) {
        ARC_LOGI("技能补挂（%s）：第%u次 ｜ 挂上 %zu ｜ 引擎已挂 %zu ｜ 数组里没有 %zu ｜ 无键 %zu ｜ %s",
                 reason, call, attached, already, absent, nokey,
                 detail.empty() ? "(一个都没有)" : detail.c_str());
    }
}

// ── round31：把 `Init` 真身最前面那两件事补做到对象上 ─────────────────────────
// 取证（`evidence/round31` 与 .tmp 下 `r31_artpath.txt`）：
//   `Partner::Init`（模块+0xe1a0bc）开头两条：`0xe1a0e4 str w1,[x0,#0xc]`、`0xe1a0e8 bl
//   #0x19eefc8`（= 按 `[x0+0xc]` 拼六条立绘路径写回 `+0x18/+0x30/+0x48/+0x60/+0x78/+0x90`）。
//   真机跑的那份旧实现是"先查 `cmp #0x64; b.hi`、不合法直接返回"⇒ id≥100 这**两条**都没跑，
//   而 98（≤99）两条都跑了、只是闸门那一格答 false。⇒ 白块 = 六条路径全是空串，不是图片缺。
constexpr size_t kPartnerArtFirstOffset = 0x18;  // 六条立绘路径的第一条（每条 24 字节）
// 构建器（`0x19eefc8`）头四条指令，逐字取自取证文件：`sub sp,sp,#0x1d0` 起。
// 跳进一个引擎函数之前先核这四条 —— 对不上就一个字节都不动（宁可继续白块，不能跳错地址）。
constexpr std::array<uint32_t, 4> kPartnerResetHead{0xd10743ff, 0xa9177bfd, 0xa9186ffc,
                                                    0xa91967fa};

// 名册那张"按 id 查记录"的表里，这个键指着的记录是不是自带同一个号（键 == 记录 `+0xc`）。
// 写号之前必须先问这一句：选人页的过滤器拿 `[p+0xc]` 当键去这张表里查（`0x14a08e0` 起），
// 查到才有记录可读；查不到就是 `0x14a0a8c` 那次不判空的取值 = tombstone_25。
bool MapRecordSelfConsistent(int id) {
    const uintptr_t holder = UnlockListVectorAddress();
    int64_t map_count = 0;
    uintptr_t node = 0;
    if (holder == 0 || !ReadLongAt(holder + kMapCountOffset, map_count) || map_count <= 0 ||
        map_count > static_cast<int64_t>(kMaxProbedRecords) ||
        !ReadPointerAt(holder + kMapHeadOffset, node)) {
        return false;
    }
    for (int64_t walked = 0; node != 0 && walked < map_count; ++walked) {
        int32_t key = 0;
        if (!ReadIntAt(node + kNodeKeyOffset, key)) return false;
        if (key == id) {
            uintptr_t record = 0;
            int32_t stored = 0;
            return ReadPointerAt(node + kNodeValueOffset, record) &&
                   ReadIntAt(record + kRecordIdOffset, stored) && stored == id;
        }
        uintptr_t next = 0;
        if (!ReadPointerAt(node + kNodeNextOffset, next)) return false;
        node = next;
    }
    return false;
}

// 三件事按顺序做、任何一步不成立就停在那里（调用方只记日志，不改返回值）：
//   ① 名册表里这个键自洽 —— **只观测、不拦**（round33）：Init 发生在名册表建立之前，
//      `map_count == 0` 是正常时序，不是"表有问题"；键一定存在的保证在 `feature_lift`
//      的 `RosterPreflightOk()`（合并名册已备好）与过滤器自己的建表调用上。
//   ② 把对象自己的 `+0xc` 写成 id（复读通过才算）；
//   ③ `+0x18` 还是空的（= 从来没拼过路径）⇒ 核完构建器头四条后调一次 `0x19eefc8` 重拼。
//      已经拼过的（98）不重拼：那一颗是验收过的样子，不动。
PartnerIdentityFill FillPartnerIdentity(void *self, int id, uintptr_t module_base,
                                        uint32_t reset_va) {
    PartnerIdentityFill out;
    if (self == nullptr) return out;
    out.map_ok = MapRecordSelfConsistent(id);
    const uintptr_t obj = reinterpret_cast<uintptr_t>(self);
    int32_t now = 0;
    if (!ReadIntAt(obj + kRecordIdOffset, now)) return out;
    if (now != id) {
        if (!WriteRecordId(self, id)) return out;
        out.id_changed = true;
    }
    int32_t after = 0;
    out.id_ok = ReadIntAt(obj + kRecordIdOffset, after) && after == id;
    if (!out.id_ok || reset_va == 0 || module_base == 0) return out;
    std::string existing;
    const bool existing_ok = ReadEngineString(obj + kPartnerArtFirstOffset, existing);
    if (existing_ok && !existing.empty()) {
        out.first_path = std::move(existing);
        out.first_path_ok = true;
        return out;
    }
    const uintptr_t reset = module_base + reset_va;
    for (size_t i = 0; i < kPartnerResetHead.size(); ++i) {
        uint32_t live = 0;
        if (!ReadIntWordAt(reset + i * sizeof(uint32_t), live) || live != kPartnerResetHead[i]) {
            return out;
        }
    }
    reinterpret_cast<void (*)(void *)>(reset)(self);
    out.reset_called = true;
    out.first_path_ok =
        ReadEngineString(obj + kPartnerArtFirstOffset, out.first_path) && !out.first_path.empty();
    return out;
}

// round33：把 Init 那一趟写的两件事在**名册建好之后**复核一遍（只读，一个字节都不写）。
// 为什么不在 Init 那趟判：表 22:43:02 才建、池 22:42:38 就造完了（r30 日志时间线）。
// 这条日志是这一轮唯一的判卷线：
//   · 池对象带真号 N/8 —— 写 `+0xc` 成没成（选人页按这个号查表、认领）；
//   · 第一条立绘路径非空 N/8 —— 构建器跑没跑（白块直接的因）；
//   · 名册表键自洽 N/8 —— 过滤器按这个号查得到记录（`0x14a0a8c` 的安全前提）。
void VerifyCustomIdentity(const char *reason, uintptr_t holder) {
    if (holder == 0) return;
    const std::vector<int> &ours = CustomIds();
    if (ours.empty()) return;
    std::vector<uintptr_t> pool;
    uintptr_t begin = 0;
    uintptr_t end = 0;
    if (ReadPointerAt(holder + kRecordsBeginOffset, begin) &&
        ReadPointerAt(holder + kRecordsEndOffset, end) && end > begin &&
        (end - begin) % sizeof(uintptr_t) == 0 &&
        (end - begin) / sizeof(uintptr_t) <= kMaxProbedRecords &&
        mem::ProcMaps::IsReadable(begin, end - begin)) {
        const size_t n = (end - begin) / sizeof(uintptr_t);
        pool.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            uintptr_t record = 0;
            if (ReadPointerAt(begin + i * sizeof(uintptr_t), record)) pool.push_back(record);
        }
    }
    int64_t map_count = 0;
    uintptr_t map_node = 0;
    const bool map_built = ReadLongAt(holder + kMapCountOffset, map_count) && map_count > 0 &&
                           map_count <= static_cast<int64_t>(kMaxProbedRecords) &&
                           ReadPointerAt(holder + kMapHeadOffset, map_node);
    size_t id_ok = 0;
    size_t art_ok = 0;
    size_t map_ok = 0;
    std::string detail;
    for (const int id : ours) {
        uintptr_t found = 0;
        for (const uintptr_t record : pool) {
            int32_t value = 0;
            if (ReadIntAt(record + kRecordIdOffset, value) && value == id) {
                found = record;
                break;
            }
        }
        if (found != 0) ++id_ok;
        std::string first;
        const bool art_ok_one =
            found != 0 && ReadEngineString(found + kPartnerArtFirstOffset, first) && !first.empty();
        if (art_ok_one) ++art_ok;
        const bool map_ok_one = map_built && MapRecordSelfConsistent(id);
        if (map_ok_one) ++map_ok;
        detail += detail.empty() ? "" : "；";
        detail += std::format("{}: {} 图={} 表={}", id, found != 0 ? "号对" : "池里没有这个号",
                              art_ok_one ? first : "空",
                              !map_built ? "未建" : (map_ok_one ? "对" : "不对"));
    }
    ARC_LOGI("名册键复核（%s）：我们 %zu 个号 ｜ 池对象带真号 %zu/%zu ｜ 第一条立绘路径非空 %zu/%zu ｜ "
             "%s ｜ 明细：%s",
             reason, ours.size(), id_ok, ours.size(), art_ok, ours.size(),
             map_built ? std::format("名册表键自洽 {}/{}", map_ok, ours.size()).c_str()
                       : "名册表还没建（这一格留给下一趟）",
             detail.c_str());
}

} // namespace

void CustomPartners::ProbeRosterContainer(uintptr_t module_base, const char *reason) const {
    if (!enabled_) return;
    // 先把号补齐再出自证：下面"缺 […]"和尾巴那几格读数要回答的是"补完之后引擎认不认"，
    // 不是"我们落笔之前是什么形状"。补号自己会报它写没写、写了几颗。
    RepairRecordIdsByMap(reason);
    const int wanted = ProbeWantedId();
    RecordArray array;
    const char *stage = "";
    if (!WalkRecordArray(module_base, wanted, array, stage)) {
        ARC_LOGW("名册自证（%s）：%s ⇒ 整条链放弃（模块基址 %p）", reason,
                 stage[0] ? stage : "链条某一跳读不到", reinterpret_cast<void *>(module_base));
        return;
    }
    const uintptr_t holder = array.holder;
    const size_t count = array.count;
    const size_t readable = array.readable;
    const size_t hits = array.hits;
    // 判据一：记录数组里有几条、我们的 id 在不在。
    ARC_LOGI("名册自证（%s）：引擎记录数组 %zu 条（首 id=%d 末 id=%d ｜ 读不到 %zu 条）｜ "
             "我们的 id %d 在=%s ｜ 缺 [%s] ｜ 持有者 %p ｜ "
             "构造请求共 %u 次（问 %d 共 %u 次 ⇒ 它说 true %u 次）",
             reason, count, array.first_id, array.last_id, array.unreadable, wanted,
             readable == 0 ? "读不到" : (hits != 0 ? "是" : "否"), array.missing.c_str(),
             reinterpret_cast<void *>(holder), g_init_total.load(std::memory_order_relaxed),
             wanted, g_init_wanted_calls.load(std::memory_order_relaxed),
             g_init_wanted_true.load(std::memory_order_relaxed));

    // 判据一之二：数组**末尾那几条的 `+0xc` 原样读数**。round28 的白块就出在这里 —— 数组比
    // 官方多出来的那几条确实在（108 条）、0..99 一条不缺，缺的是"尾巴上那几条自己带的号"，
    // 而从"缺 [100..106]"倒推不出它到底写成了什么。重复计数顺手回答"是不是全塌成同一个号"。
    if (!array.tail.empty()) {
        const size_t dumped = array.count > kTailDumpRecords ? kTailDumpRecords : array.count;
        ARC_LOGI("名册尾证（%s）：末尾 %zu 条 [#下标=+0xc 读数]：[%s] ｜ 同一条号重复出现的记录 %zu 条",
                 reason, dumped, array.tail.c_str(), array.duplicate_records);
    }

    // round33：Init 那趟写的号与六条路径，到这一步（名册已建）才是能判的时候。
    VerifyCustomIdentity(reason, holder);

    // 判据一之二：**运行时把那一格跳板字节再读一次**。写成功不等于引擎看见的是这个值
    // （页可能被还原、地址可能不是它执行时 adrp 算出的那一页）⇒ 这里读到的值才是
    // "装载循环当时看见的东西"。数组里没有我们的 id 而这格是 0x00 ⇒ 断点不在这格。
    if (gate_table_va_ != 0) {
        const uint32_t cell_va = static_cast<uint32_t>(
            gate_table_va_ + static_cast<size_t>(wanted) +
            cfg::partners::kPartnerGateTableIndexBias);
        const uintptr_t cell = module_base + cell_va;
        uint8_t live = 0;
        if (ReadByteAt(cell, live)) {
            ARC_LOGI("闸门实读（%s）：模块+0x%x 此刻 = 0x%02x ｜ 事务=%s ｜ 开关要的是 0x%02x（%s）",
                     reason, cell_va, live,
                     gate_patch_.IsApplied() ? "在" : "不在", gate_byte_,
                     ArmByteName(gate_byte_));
        } else {
            ARC_LOGW("闸门实读（%s）：%p 读不到 ⇒ 无法判定引擎看见的是哪个值", reason,
                     reinterpret_cast<void *>(cell));
        }
    }

    // 判据二：按 id 查的那张哈希表。表比数组少一条，就是 `0x14a0a8c ldr w8,[x22,#0x5c]`
    // 那次空指针（tombstone_25）；表里有而页面没有，闸门就在更下游的显示筛选里。
    int64_t map_count = -1;
    if (!ReadLongAt(holder + kMapCountOffset, map_count)) {
        ARC_LOGW("名册自证（%s）：哈希表元素数（持有者 +0x%zx）读不到", reason, kMapCountOffset);
        return;
    }
    if (map_count < 0 || map_count > static_cast<int64_t>(kMaxProbedRecords)) {
        ARC_LOGW("名册自证（%s）：哈希表元素数 %lld 不像名册（0..%zu）⇒ 偏移或对象判错，只报不猜",
                 reason, static_cast<long long>(map_count), kMaxProbedRecords);
        return;
    }
    float load_factor = 0.0f;
    const bool factor_ok = ReadFloatAt(holder + kMapLoadFactorOffset, load_factor);
    uintptr_t node = 0;
    size_t walked = 0;
    size_t map_hits = 0;
    // 先读**当前**节点的键，再走 next；原来先走后读会把表头那条漏掉，
    // 于是永远"走不完"（少一条），判据二就永远给不出"在/不在"。
    if (ReadPointerAt(holder + kMapHeadOffset, node)) {
        while (node != 0 && static_cast<int64_t>(walked) < map_count) {
            int32_t key = 0;
            if (!ReadIntAt(node + kNodeKeyOffset, key)) break;
            ++walked;
            if (key == wanted) ++map_hits;
            uintptr_t next = 0;
            if (!ReadPointerAt(node + kNodeNextOffset, next)) break;
            node = next;
        }
    }
    // 装载因子那格是这套偏移的自检：读出来该是个 0.5..2.0 的小数（引擎那份临时表里
    // 就是 1.0f）；对不上说明表的位置量错了，日志里直接写明，不拿它当结论。
    const char *verdict = map_count == 0 ? "表是空的（此刻还没装载）"
                          : walked != static_cast<size_t>(map_count) ? "走不完"
                          : map_hits != 0 ? "是"
                                          : "否";
    ARC_LOGI("名册自证（%s）：引擎哈希表 %lld 条（走通 %zu 条 ｜ 装载因子%s%.3f）｜ "
             "我们的 id %d 在=%s ｜ 表比记录数组%s%lld 条",
             reason, static_cast<long long>(map_count), walked,
             factor_ok ? "" : "(读不到)", load_factor, wanted, verdict,
             map_count >= static_cast<int64_t>(count) ? "多" : "少",
             static_cast<long long>(map_count >= static_cast<int64_t>(count)
                                        ? map_count - static_cast<int64_t>(count)
                                        : static_cast<int64_t>(count) - map_count));
}

// 选人页那枚锁头在机上读一遍（**只读**，一个字节都不写）。
// 为什么现在只读一条：判定式写作 `orr w9,w25,w24`，看着像"两半各管一半"，但 `w25`
// 那一半在指令级是恒 0 的死输入（证明见上面条件常量的注释与 §16.15）⇒ 活着的只有 `w24`
// = "这个 id 在不在引擎那条 int32 向量里"。这一轮的改法（注进那条向量的写入方）就建立
// 在这个读数上，所以这里要把**整条向量**抄下来，不只是"98 在不在"。
void CustomPartners::ProbeLockSources(uintptr_t module_base, const char *reason) const {
    if (!enabled_ || module_base == 0) return;
    const int wanted = ProbeWantedId();
    if (wanted < 0) return;
    // 与 `WalkRecordArray` 同一口径：每跳先过 `IsReadable`，取不到就一行"判不了"，不猜。
    // 这里要的是"槽里那个整数是多少"，空指针也是**答案**（向量还没建），所以自带一个
    // 不把 0 当失败的读法。
    auto slot = [](uintptr_t address, uintptr_t &value) {
        value = 0;
        if (address == 0 || !mem::ProcMaps::IsReadable(address, sizeof(uintptr_t))) return false;
        value = *reinterpret_cast<const uintptr_t *>(address);
        return true;
    };

    // ── 条件一（唯一活着的那一半）：`0x12afa64` 返回的那条 int32 向量 ──
    // 为什么这次把整条向量抄全（上一版只有首、末与前 12 格）：改法是注进它自己的写入方
    // （`0xb08360`，取证见 §16.15），要判断"注进去没有"和"有没有把引擎那一份搅乱"，
    // 光看 98 在不在不够 —— 还要看元素数、容量余量、有没有重复、有没有定义域外的值。
    // 容量余量那一格是**否证"就地 append"**用的：静态量到两个生产者 assign 完就是
    // `size == capacity`（`{0,1}` 那粒种子甚至是 `size == capacity == 2`），也就是说
    // 任何一次 `push_back` 都可能触发重分配、把引擎正在用的那块缓冲换掉 ⇒ 不能在本体上
    // 追加，只能把"源向量"换成我们的副本交给它自己 assign。真机读数如果显示 size<capacity，
    // 那条否证就要重开，所以留着逐格转储。
    uintptr_t singleton = 0;
    uintptr_t source = 0;
    uintptr_t holder = 0;
    if (!slot(module_base + kSingletonSlotOffset, singleton) ||
        !slot(singleton + kDataSourceOffset, source) || !slot(source + kRosterHolderOffset, holder)) {
        ARC_LOGW("锁自证（%s）·条件一：链条没建（模块+0x%zx → +0x%zx → +0x%zx）⇒ 判不了", reason,
                 kSingletonSlotOffset, kDataSourceOffset, kRosterHolderOffset);
        return;
    }
    uintptr_t begin = 0;
    uintptr_t end = 0;
    uintptr_t cap = 0;
    if (!slot(holder + kIdVectorBeginOffset, begin) || !slot(holder + kIdVectorEndOffset, end) ||
        !slot(holder + kIdVectorCapacityOffset, cap)) {
        ARC_LOGW("锁自证（%s）·条件一：id 向量三格（持有者 +0x0/+0x8/+0x10）读不到 ⇒ 判不了", reason);
        return;
    }
    if (begin == 0 && end == 0) {
        ARC_LOGW("锁自证（%s）·条件一：id 向量还是空的（begin=end=0）⇒ 此刻人人都算\"不在表里\"",
                 reason);
        return;
    }
    if (end < begin || cap < end || (end - begin) % sizeof(int32_t) != 0 ||
        (cap - begin) % sizeof(int32_t) != 0 ||
        (end - begin) / sizeof(int32_t) > kMaxProbedRecords ||
        !mem::ProcMaps::IsReadable(begin, cap - begin)) {
        ARC_LOGW("锁自证（%s）·条件一：id 向量区间不成立（begin=%p end=%p 容=%p）⇒ 偏移判错，只报不猜",
                 reason, reinterpret_cast<void *>(begin), reinterpret_cast<void *>(end),
                 reinterpret_cast<void *>(cap));
        return;
    }
    const size_t count = (end - begin) / sizeof(int32_t);
    const size_t capacity = (cap - begin) / sizeof(int32_t);
    std::vector<int32_t> ids;
    ids.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        int32_t id = 0;
        if (!ReadIntAt(begin + i * sizeof(int32_t), id)) break;
        ids.push_back(id);
    }
    // 定义域 = 引擎会问的那些 id（0..199，见 `PartnerConfig.h` 那段）。
    // 这里以前钉的是"跳板表 101 格 ⇒ 0..99"—— 那一版把两件事混成一件：表读不到 ≠ 引擎不问。
    // 100 号往后进了这份 id 向量就是正常现象，所以 `outside` 只用来抓**负数与 199 以上**，
    // 而"这颗 id 在表里有没有格子"另起一个计数器报，别把两个数揉成一条结论。
    const int id_max = cfg::partners::kPartnerAskIdMax + 1;
    // 跳板表只到 id 99（下标 = id+1、表长 101）⇒ id ≥ 100 没有格子，走的是 `b.hi`
    constexpr int kNoGateCellIdMin =
        static_cast<int>(cfg::partners::kPartnerGateTableEntries) -
        static_cast<int>(cfg::partners::kPartnerGateTableIndexBias);   // = 100
    size_t hits = 0;
    size_t outside = 0;
    size_t no_gate_cell = 0;
    std::string dup_ids;
    for (size_t i = 0; i < ids.size(); ++i) {
        if (ids[i] == wanted) ++hits;
        if (ids[i] < cfg::partners::kPartnerAskIdMin || ids[i] >= id_max) ++outside;
        if (ids[i] >= kNoGateCellIdMin) ++no_gate_cell;
        bool repeated = false;
        for (size_t j = 0; j < i; ++j) {
            if (ids[j] == ids[i]) { repeated = true; break; }
        }
        if (repeated && dup_ids.size() < 40) {
            dup_ids += dup_ids.empty() ? "" : ",";
            dup_ids += std::to_string(ids[i]);
        }
    }
    std::string dump;
    for (size_t i = 0; i < ids.size(); ++i) {
        dump += i == 0 ? "[" : " ";
        dump += std::to_string(ids[i]);
    }
    dump += ids.size() == count ? "]" : " …读断]";
    // 「我们的 id 在不在」不能只问 `wanted` 那一颗：`ProbeWantedId()` 取的是 ids 的第一个，
    // 八只角色的时候其余七颗就没人看了。这里逐颗点名，缺谁写谁。
    std::string our_missing_ids;
    size_t our_present = 0;
    for (const int id : CustomIds()) {
        if (std::find(ids.begin(), ids.end(), id) != ids.end()) {
            ++our_present;
            continue;
        }
        our_missing_ids += our_missing_ids.empty() ? "" : ",";
        our_missing_ids += std::to_string(id);
    }
    ARC_LOGI("锁自证（%s）·条件一：id 向量 %zu 条（容量 %zu ｜ 余量 %zu ｜ 抄回 %zu ｜ "
             "定义域（%d..%d）外 %zu ｜ 其中跳板表没格子的（id≥%d）%zu ｜ 重复 [%s]）｜ "
             "我们的 id %d 命中 %zu 次 ⇒ %s ｜ 我们共 %zu 颗、在表里 %zu 颗%s",
             reason, count, capacity, capacity - count, ids.size(),
             cfg::partners::kPartnerAskIdMin, cfg::partners::kPartnerAskIdMax, outside,
             kNoGateCellIdMin, no_gate_cell,
             dup_ids.empty() ? "无" : dup_ids.c_str(), wanted, hits,
             ids.empty() ? "一格都读不到，判不了"
             : ids.size() != count ? "没走完，判不了"
             : hits != 0 ? "不上锁（表里有我们）"
                         : "上锁（引擎说这个 id 不在表里）",
             CustomIds().size(), our_present,
             our_missing_ids.empty() ? "" : ("｜ 缺 [" + our_missing_ids + "]").c_str());
    ARC_LOGI("锁自证（%s）·条件一逐格：%s", reason, dump.c_str());

    // 注入这条链路自己的读数。为什么必须和上面那条同址出现：向量里"98 在不在"有四种来路，
    // 光看命中分不开 ——
    //   命中 + injected>0  ⇒ 我们这一轮注的，注成功了；
    //   命中 + seen_call=false ⇒ 这一趟是我们**上一次开机**注进去、引擎自己带回来的
    //     （引擎从它的存储读回这条名单；读回用的是哪个键未复算，所以这一格只是把
    //     "活过重开"这件事本身做实，不代表我们知道了它存在哪里）；
    //   不命中 + injected>0 ⇒ 注过但被剪掉/被后面的赋值覆盖（那就是 `0xb0840c` 那个剪枝
    //     循环在起作用，要去动 `0x961d84` 谓词读到的那条记录字段）；
    //   不命中 + seen_call=false ⇒ 这条路径本进程压根没走，改动没生效过，与不装钩子一致。
    //
    // 早退那五条各自一个数，是为了把 25q 真机日志上出现过的
    // `被叫到过 + 注入 0 次 + 被护栏拦下 0 次` 这一格判掉：旧的"被护栏拦下"只数了
    // `src 空` 与 `名册未就绪` 两条，剩下三条（dst 不对 / src 形状不成立 / src 已含我们的 id）
    // 是**静默**交回的，所以那一行同时兼容两种相反的来路 —— dst 一直不对（我们压根没注上，
    // 锁该在）与 src 已含 98（引擎自己带回来的，锁不该在）。分开数之后同一次开机就能分清。
    std::string early;
    for (size_t i = 0; i < g_unlock_early_returns.size(); ++i) {
        early += early.empty() ? "" : " ｜ ";
        early += kUnlockEarlyReturnNames[i];
        early += " ";
        early += std::to_string(g_unlock_early_returns[i].load(std::memory_order_relaxed));
    }
    ARC_LOGI("解锁名单钩子活动量（%s）：%s ｜ 注入 %u 次 ｜ 语言同步 %u 次（同步后没变 %u 次）｜ "
             "构造抬升 %u 次 ｜ 语言锁扣下 %u 次 ｜ 早退：%s",
             reason,
             g_unlock_seen_call.load(std::memory_order_relaxed)
                 ? "本进程被叫到过"
                 : "一次都没被叫到（钩子没装或这条路没走）",
             g_unlock_injected.load(std::memory_order_relaxed),
             g_unlock_synced.load(std::memory_order_relaxed),
             g_unlock_sync_skipped.load(std::memory_order_relaxed),
             g_construct_lift.load(std::memory_order_relaxed),
             g_unlock_language_locked.load(std::memory_order_relaxed),
             early.c_str());

    // ── 剪枝那道闸：注进去的 98 会不会在**同一次调用里**被引擎自己剪掉 ──────────────
    // `0xb083ec..0xb084a8`（逐条取证见 §16.15）：整段先过 `0xe3a39c` —— 它做一个 `orr`：
    //   `**(模块+0x1b59aa8) | [*(*(*(模块+0x1b595c0)+0x28)+0x30) + 0x67]` 非 0 ⇒ 会剪。
    // 然后逐格去 `持有者+0x18/+0x20` 那条**记录指针向量**里找 `[rec+0xc]==这个 id` 的那条，
    // 送进 `0x961d84`；谓词为真 ⇒ `memmove` 把这一格从 id 向量里删掉。谓词里能为真的只有
    //   `id==1` 或 `记录[+0x10]==1` ⇒ 我们的 98 只剩 `[+0x10]` 这一格可能把它按住。
    // 为什么要现在读：这一格是"注了但屏上还有锁"唯一还能自洽的解释，事前读一次比事后
    // 猜一轮便宜（D6 一轮一功能一次真机）。仍然只读，一个字节都不写。
    uintptr_t prune_mid = 0;
    uintptr_t prune_host = 0;
    uint8_t prune_gate_byte = 0;
    uint8_t prune_global_byte = 0;
    uintptr_t prune_global_slot = 0;
    const bool chain_ok =
        ReadPointerAt(module_base + kEngineGlobalSlotOffset, prune_mid) &&
        ReadPointerAt(prune_mid + kPruneGateDerefOffset, prune_host) &&
        ReadPointerAt(module_base + kPruneGlobalByteSlotOffset, prune_global_slot) &&
        ReadByteAt(prune_global_slot, prune_global_byte);
    if (chain_ok) {
        ReadByteAt(prune_host + kPruneGateBaseOffset + kPruneGateByteOffset, prune_gate_byte);
    }
    // 我们那条记录的 `[+0xc]`（应当 = wanted）与 `[+0x10]`（谓词读的那格）。
    uintptr_t rec_begin = 0;
    uintptr_t rec_end = 0;
    int32_t rec_flag = 0;
    int32_t rec_id_at_c = 0;
    size_t rec_index = 0;
    bool record_found = false;
    if (ReadPointerAt(holder + kRecordsBeginOffset, rec_begin) &&
        ReadPointerAt(holder + kRecordsEndOffset, rec_end) && rec_end > rec_begin &&
        (rec_end - rec_begin) % sizeof(uintptr_t) == 0 &&
        (rec_end - rec_begin) / sizeof(uintptr_t) <= kMaxProbedRecords &&
        mem::ProcMaps::IsReadable(rec_begin, rec_end - rec_begin)) {
        const size_t total = (rec_end - rec_begin) / sizeof(uintptr_t);
        for (size_t i = 0; i < total; ++i) {
            uintptr_t record = 0;
            int32_t id = 0;
            if (!ReadPointerAt(rec_begin + i * sizeof(uintptr_t), record) ||
                !ReadIntAt(record + kRecordIdOffset, id) || id != wanted) {
                continue;
            }
            record_found = ReadIntAt(record + kRecordPruneFlagOffset, rec_flag);
            rec_id_at_c = id;
            rec_index = i;
            break;
        }
    }
    const unsigned prune_will_run = chain_ok ? (prune_global_byte | prune_gate_byte) : 0;
    ARC_LOGI("剪枝闸（%s）：%s ｜ 全局字节=%u ｜ 对象字节=%u（模块+0x%zx→+%zx→+%zx→+%zx）｜ "
             "整段%s ｜ 我们那条记录（数组第 %zu 格）+0xc=%d +0x10=%d ⇒ %s",
             reason, chain_ok ? "链条走通" : "链条没建，判不了",
             static_cast<unsigned>(prune_global_byte), static_cast<unsigned>(prune_gate_byte),
             kEngineGlobalSlotOffset, kPruneGateDerefOffset, kPruneGateBaseOffset,
             kPruneGateByteOffset, prune_will_run != 0 ? "会跑" : "被那条 tbz 短路跳过",
             rec_index, rec_id_at_c, rec_flag,
             !chain_ok ? "判不了"
             : !record_found ? "记录向量里没找到我们那条（数组还没建，或记录没送到）"
             : prune_will_run == 0 ? "注进去的 id 不会被剪"
             : rec_flag == 1 ? "注进去的 id 会被剪（谓词读到的 +0x10 就是 1）"
                             : "注进去的 id 不会被剪（+0x10 不是 1）");

    // ── 条件二：不读。它在指令级已经被证成恒 0（`0x107e6e8 mov x0,#1` 是所有出口的汇点，
    // 包装层 `0x184d25c` 再 `cmp/cset`、回到页面 `eor w25,w0,#1`），上一版在这里读到的
    // 乱数来自漏掉 `0x8213e8 ldr x8,[x25]` 那一次解引用，不是"表偏移判错"。
    // 留着这段注释是为了不再有人去修它：这一半压根不参与上锁，那张表的键也不是搭档名。
}

// ── 引擎侧闸门：把我们的 id 从"造不出来"改成"造得出来"──────────────────────
// 唯一的写入点是一张 101 字节的跳板表（`Partner::Init` @ `0xe1a0bc` 用它选构造臂），
// 下标 = id + 1。取证与臂语义见 evidence/round25/闸门补丁.md；要点只有三条：
//
//   1. 官方 id 98 那一格是 `0x08` —— 全表**独一条**"返回 false ⇒ 工厂立刻析构"的臂，
//      所以这个 id 进不了引擎的 Partner 数组，选人页根本不可能出现它；
//   2. 要写成**哪一条臂**是运行时开关 `gate_byte`（默认 `0x00` = 人数最多的那条，
//      官方 59 个在售角色含最新的 id 99 都走它）。这一版之所以要让它可改：arc_r25e
//      实测"那一格我们写成 0x00、同线程同 VA 问前问后都读到 0x00，`Init(98)` 照旧
//      返回 false"—— 也就是说**改成 0x00 并没有让引擎认账**，剩下的候选只有 7 个
//      有真实官方使用者的臂，逐个试才是这一轮的做法；改机上那份 `config.json`
//      就能换，不必重推包。
//   3. 选人页对**每一个造得出来的搭档**都去名册哈希表查它的记录，查到才取值，
//      查不到就直接 `ldr w8,[x22,#0x5c]`（`0x14a0a8c`，只有 id==1 那条例外判过）
//      ⇒ "搭档数组里有这个 id"与"名册里有这个 id 的记录"必须同生同死。
//
// 所以这一格的开与关**只跟着名册交付走**：交进去的那份字节里有我们的记录 ⇒ 开；
// 交回官方（开关关掉 / 合并失败 / 官方已经占了这个号）⇒ 立刻退回原样。
// 写之前还要过三格指纹（表头 id −1 那格、目标格、表尾 id 99 那格）；版本对不上时
// 指纹必然不合 ⇒ 一个字节都不写，这就是退路本身。arc_r25e 还留下一格没答的题：
// 这台机器上 `libcocos2dcpp.so` 有 50 段可执行映射，我们只数过前 8 段的 ELF 头，
// "引擎读的那份表是不是我们写的那份"因此仍未证实 ⇒ 这一版对**每一个带 ELF 头的
// 基址**都单独过指纹，过了就一起写、没过就跳过。全程只改内存里那几格，
// 官方落盘的 `libcocos2dcpp.so` 一个字节都不动（C1 合规），也不需要重打包。
// 1 字节事务的"期望"端（也是回滚目标）：官方的"拒绝构造" `0x08`。放在函数外，是为了让
// `PatchDescriptor` 的 span 指向确定活到进程结束的对象，而不是靠 constexpr
// 块级变量的存储期规则。**写入端不在这里** —— 写成哪一条臂由运行时开关 `gate_byte`
// 决定（候选见 `cfg::partners::kPartnerGateByteChoices`），所以它是 `SetGate` 里的局部量。
constexpr std::array<std::byte, 1> kGateByteExpected{
    static_cast<std::byte>(cfg::partners::kPartnerGateByteRejected)};

void CustomPartners::SetGate(uintptr_t module_base, bool open, const char *reason) const {
    std::scoped_lock lock(gate_mutex_);
    const auto &ids = CustomIds();

    // 先把"该不该开"算清楚；任何一条不成立都走退回原样那条路。
    const bool version_ok =
        enabled_ && allow_id_gate_ && gate_enabled_version_ && gate_table_va_ != 0;
    const bool want_open = version_ok && open && module_base != 0 && !ids.empty();

    if (!want_open) {
        if (gate_patch_.IsApplied() || gate_patch_.IsDegraded()) {
            const auto rolled = gate_patch_.Rollback();
            // 退回去 = 把那一格还原成官方的"拒绝构造"。失败只有"页保护改不回来"
            // 这一种，发生就必须喊出来：那意味着引擎里留着一个我们写的字节。
            if (!rolled) {
                ARC_LOGE("闸门（%s）：要退回官方原字节但**失败**（错误码 %d）"
                         " ⇒ 那一格可能仍是改写后的值，请重启游戏",
                         reason, static_cast<int>(rolled.error().error));
                return;
            }
            ARC_LOGI("闸门（%s）：不开闸 ⇒ 已退回官方原字节", reason);
            return;
        }
        ARC_LOGI("闸门（%s）：不动任何字节（预检=%s ｜ 开关=%s ｜ 版本取证=%s）",
                 reason, open ? "通过" : "没过", allow_id_gate_ ? "开" : "关",
                 version_ok ? "有" : "无");
        return;
    }

    if (gate_patch_.IsApplied()) {
        ARC_LOGI("闸门（%s）：已经是打开的，不重复写", reason);
        return;
    }
    // Degraded = 上一次写/退只成了一半（事务自己判定无法复原）。它不允许再 Apply，
    // 所以这里先试一次复原；复原失败就停在这里报出去，不再往里叠写。
    if (gate_patch_.IsDegraded()) {
        if (gate_patch_.Rollback()) {
            ARC_LOGI("闸门（%s）：上次的半成品事务已复原，这次重新写入", reason);
        } else {
            ARC_LOGE("闸门（%s）：上一次的事务处于半成品状态且复原失败 ⇒ 这次不写，"
                     "避免在没复原的字节上叠写", reason);
            return;
        }
    }

    // 写入端 = 运行时开关 `gate_byte`。它只允许取"能拆到 `ret`、而且官方真有角色走
    // 它"的那 7 个值（`kPartnerGateByteChoices`）；这里的二次检查是为了让日志里
    // 说得出这条臂究竟写哪几个字段 —— 说不出名字的字节，我们不敢写进引擎。
    const uint32_t gate_byte = gate_byte_;
    const char *const arm_name = ArmByteName(gate_byte);
    if (arm_name[0] == '\0') {
        ARC_LOGW("闸门（%s）：gate_byte=0x%02x 这条臂没有逐条拆到过（或不是真实官方臂）"
                 " ⇒ 一个字节都不写；改回 0x00 即恢复上一版行为",
                 reason, gate_byte);
        return;
    }
    // PatchTransaction::Apply 会把 replacement 拷进它自己的记录 ⇒ 这份局部数组只要
    // 活过下面那一次调用即可；所有格子共用它。
    std::array<std::byte, 1> replacement{static_cast<std::byte>(gate_byte)};

    std::vector<int> targets;
    for (const int id : ids) {
        // 表只有 101 格（下标 = id+1 ⇒ id ∈ [0,99]）。越界的 id 不动表 ——
        // 但**不等于这个角色没用**：id ≥ 100 在 `Init` 里连表都读不到（`cmp #0x64; b.hi`
        // 直接落 `0xe1a140`），所以它不需要补丁、也补丁不到，能不能进数组全看返回值抬升。
        if (id < 0 || id > static_cast<int>(cfg::partners::kPartnerGateTableEntries) - 2) {
            ARC_LOGI("闸门（%s）：id %d 跳板表没有这一格（引擎问到 199，但 id≥100 走 `b.hi` 不读表）"
                     " ⇒ 不动任何字节，这一颗交给构造抬升",
                     reason, id);
            continue;
        }
        targets.push_back(id);
    }
    if (targets.empty()) {
        ARC_LOGI("闸门（%s）：没有落在跳板表定义域里的 id ⇒ 不动任何字节", reason);
        return;
    }

    const std::vector<uintptr_t> bases = ElfHeadBases(module_base);
    std::vector<mem::PatchDescriptor> patches;
    std::vector<uintptr_t> written_bases;
    std::string cells;
    for (const uintptr_t base : bases) {
        // 一份映像一次判定：表头那格（id −1）与表尾那格（id 99）都对上，才认为
        // "这份映像在这个偏移上的那 101 字节就是那张表"。任何一格不对 ⇒ 这一份跳过：
        // 不写只是角色不出现，写错是整个游戏起不来。
        uint8_t head = 0;
        uint8_t tail = 0;
        const bool ends_ok =
            mem::ProcMaps::IsReadable(base + gate_table_va_, sizeof(uint8_t)) &&
            ReadByteAt(base + gate_table_va_, head) &&
            ReadByteAt(base + gate_table_va_ + cfg::partners::kPartnerGateTableEntries - 1,
                       tail);
        if (!ends_ok) {
            ARC_LOGW("闸门（%s）：基址 %p 那份的表头/表尾读不到 ⇒ 这一份跳过", reason,
                     reinterpret_cast<void *>(base));
            continue;
        }
        if (head != cfg::partners::kPartnerGateFingerprintIdMinusOne ||
            tail != cfg::partners::kPartnerGateFingerprintId99) {
            ARC_LOGW("闸门（%s）：基址 %p 那份的表头/表尾 = 0x%02x/0x%02x，期望 0x%02x/0x%02x"
                     " ⇒ 这一份不是那张表，跳过",
                     reason, reinterpret_cast<void *>(base), head, tail,
                     cfg::partners::kPartnerGateFingerprintIdMinusOne,
                     cfg::partners::kPartnerGateFingerprintId99);
            continue;
        }
        const size_t before_this_base = patches.size();
        for (const int id : targets) {
            const uintptr_t cell =
                base + gate_table_va_ +
                static_cast<uintptr_t>(
                    static_cast<size_t>(id) + cfg::partners::kPartnerGateTableIndexBias);
            uint8_t current = 0;
            if (!mem::ProcMaps::IsReadable(cell, sizeof(uint8_t)) || !ReadByteAt(cell, current)) {
                ARC_LOGW("闸门（%s）：基址 %p 那份 id %d 的格子读不到 ⇒ 这一格不动", reason,
                         reinterpret_cast<void *>(base), id);
                continue;
            }
            if (current == gate_byte) {
                ARC_LOGI("闸门（%s）：基址 %p 那份 id %d 那一格已经是 0x%02x，不用写", reason,
                         reinterpret_cast<void *>(base), id, current);
                continue;
            }
            // 只把"官方那条拒绝构造"换成我们选的臂。别的值说明这张表不是我们取证那张
            // （或者上一轮写的还没退干净），一律不动。
            if (current != cfg::partners::kPartnerGateByteRejected) {
                ARC_LOGW("闸门（%s）：基址 %p 那份 id %d 那一格是 0x%02x，不是预期的"
                         "\"拒绝构造\"0x%02x ⇒ 不动",
                         reason, reinterpret_cast<void *>(base), id, current,
                         cfg::partners::kPartnerGateByteRejected);
                continue;
            }
            patches.push_back(mem::PatchDescriptor{
                cell, std::span<const std::byte>(kGateByteExpected),
                std::span<const std::byte>(replacement)});
            cells += std::format("{}基 {:#x} 模块+0x{:x}", cells.empty() ? "" : " ｜ ", base,
                                 cell - base);
        }
        if (patches.size() != before_this_base) written_bases.push_back(base);
    }

    if (patches.empty()) {
        ARC_LOGI("闸门（%s）：没有需要写的格子（试了 %zu 份映像）⇒ 不动", reason, bases.size());
        return;
    }

    const auto applied = gate_patch_.Apply(patches);
    if (applied) {
        ARC_LOGI("闸门（%s）：已写 %zu 格（%s ｜ 0x%02x → 0x%02x ｜ 共试 %zu 份映像）｜"
                 "这一格对应的臂 = %s",
                 reason, patches.size(), cells.c_str(),
                 cfg::partners::kPartnerGateByteRejected, gate_byte, bases.size(), arm_name);
        // 写后立刻把每份被写映像的那 101 字节原样抄回来：这是"写确实落在了这一页"
        // 的现场见证，也是这一轮要拿去和取证文件逐字节比对的第四份转储。
        for (size_t i = 0; i < written_bases.size() && i < 4; ++i) {
            const std::string now = LiveBytesHex(
                written_bases[i] + gate_table_va_, cfg::partners::kPartnerGateTableEntries);
            ARC_LOGI("闸门写后复抄 #%zu：基 %p 的 %zu 字节 = %s", i + 1,
                     reinterpret_cast<void *>(written_bases[i]),
                     cfg::partners::kPartnerGateTableEntries,
                     now.empty() ? "读不到" : now.c_str());
        }
        return;
    }
    ARC_LOGE("闸门（%s）：写入失败（错误码 %d，第 %zu 格，地址 %p）⇒ 保持官方原样",
             reason, static_cast<int>(applied.error().error), applied.error().descriptor_index,
             reinterpret_cast<void *>(applied.error().address));
}

bool CustomPartners::ArmGateFromOfficial(std::string_view official_json, uintptr_t module_base,
                                         const char *reason) const {
    if (!enabled_ || !allow_id_gate_) return false;
    if (official_json.empty()) {
        ARC_LOGW("闸门预检（%s）：官方名册一个字节都没读到 ⇒ 闸门不开（角色不出现，游戏行为不变）",
                 reason);
        return false;
    }
    std::string error;
    const std::string merged = MergeRoster(official_json, error);
    if (merged.empty()) {
        ARC_LOGE("闸门预检（%s）：名册合并失败（%s）⇒ 闸门不开，这一轮角色不出现，"
                 "但绝不会闪退（数组里根本没有这个 id）", reason, error.c_str());
        return false;
    }
    // 等长交付 ⇒ 不能只比长度；逐字节相同就是"没并进去"（官方已经发了这个 id，
    // 或开关让路）：那种情况不需要开闸，官有名册自己就带着这条记录。
    if (merged.size() == official_json.size() &&
        std::memcmp(merged.data(), official_json.data(), official_json.size()) == 0) {
        ARC_LOGI("闸门预检（%s）：这份官方名册里没有可追加的（我们的 id 官方已发行）⇒ 闸门不开",
                 reason);
        return false;
    }
    {
        std::scoped_lock lock(arm_mutex_);
        armed_official_.assign(official_json.begin(), official_json.end());
        armed_merged_ = merged;
        // 名册里已经有我们那条记录 ⇒ 允许解锁名单钩子注 id（顺序不变量：先有记录，
        // 再让选人页能选它；反过来就是 `0x14a0a8c`）。
        roster_preflight_ok_.store(true, std::memory_order_relaxed);
    }
    SetGate(module_base, true, reason);

    // 把"开闸到底赶没赶上装载"量出来，而不是假设它赶得上：数组此刻还是空的
    // ⇒ 装载还没开始，这一格它一定会看见；已经有内容 ⇒ 我们晚了，这一轮不会显示
    // （也不会崩：名册里有这条记录，数组里却没有它，方向是安全的）。
    RecordArray array;
    const char *stage = "";
    if (WalkRecordArray(module_base, ProbeWantedId(), array, stage)) {
        ARC_LOGI("闸门预检（%s）：引擎搭档数组此刻 %zu 条（0=装载还没开始 ⇒ 这次开闸会被它看见）",
                 reason, array.count);
    } else {
        ARC_LOGW("闸门预检（%s）：搭档数组读不到（%s）⇒ 顺序无法实测，等真机日志判定",
                 reason, stage[0] ? stage : "链条某一跳");
    }

    std::scoped_lock lock(gate_mutex_);
    return gate_patch_.IsApplied();
}

bool CustomPartners::CachedRoster(std::string_view official_json, std::string &out) const {
    std::scoped_lock lock(arm_mutex_);
    if (armed_merged_.empty() || armed_official_.empty()) return false;
    // 只对"与预检时逐字节相同的那份官方名册"生效：文件变了就说明我们验过的输入
    // 已经不成立了，那份合并结果不能继续冒充它。
    if (armed_official_.size() != official_json.size() ||
        std::memcmp(armed_official_.data(), official_json.data(), official_json.size()) != 0) {
        return false;
    }
    out = armed_merged_;
    return true;
}

CustomPartners::ArtMatch CustomPartners::MatchArt(std::string_view game_path) const {
    if (!enabled_) return {};
    // 只在角色图目录下认领（引擎拼的前缀变体 `Resources/`、`assets/` 都仍然带 `char/`）。
    // 这一刀是为了不去认领自制谱里可能同名的 `<数字>_icon.png` —— 那种图必须留给谱面自己。
    if (game_path.find("char/") == std::string_view::npos) return {};
    int character_id = -1;
    int slot = kArtMp;
    if (!ParsePartnerArtName(game_path, character_id, slot)) return {};

    size_t index = kEmbeddedArt.size();
    for (size_t i = 0; i < kEmbeddedArt.size(); ++i) {
        if (kEmbeddedArt[i].character_id == character_id && kEmbeddedArt[i].slot == slot) {
            index = i;
            break;
        }
    }
    if (index == kEmbeddedArt.size()) {
        // 这个 id 有素材、但缺这一种（例如只给了立绘卡没给详情立绘）⇒ 用有的那张，
        // 总比画成空白（官方包里根本没有这张图）好。
        for (size_t i = 0; i < kEmbeddedArt.size(); ++i) {
            if (kEmbeddedArt[i].character_id == character_id) {
                index = i;
                break;
            }
        }
    }
    if (index == kEmbeddedArt.size()) return {};

    const auto bytes = ArtBytes(index);
    // 空 vector 意味着素材没打进去（生成器漏跑），这时按官方资产处理，
    // 免得借了载体却交回 0 字节 —— 引擎会画一张空图。
    if (!bytes || bytes->empty()) return {};
    return ArtMatch{character_id, bytes};
}

std::shared_ptr<std::vector<uint8_t>> CustomPartners::ArtBytes(std::size_t index) const {
    std::scoped_lock lock(art_mutex_);
    if (art_cache_.empty()) {
        art_cache_.reserve(kEmbeddedArt.size());
        for (const auto &entry : kEmbeddedArt) {
            art_cache_.push_back(std::make_shared<std::vector<uint8_t>>(
                entry.data, entry.data + entry.size));
        }
    }
    if (index >= art_cache_.size()) return {};
    return art_cache_[index];
}

} // namespace arc_helper
