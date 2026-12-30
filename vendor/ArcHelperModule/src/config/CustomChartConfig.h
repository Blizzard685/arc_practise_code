#pragma once

#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <string>
#include <string_view>

#include "game/GameStructs.hpp"

namespace arc_helper::cfg::custom_charts {

// Bounded parser values. User-facing defaults are owned by CustomCharts.
// Song side values come straight from official songlist data, which has been
// widening the enum: 2 since v4.0 (epilogue), 3 since v6.0 (lephon/designant),
// and 4 first in 7.0.0c (konzetsu). Anything outside this domain falls back to
// the configured default.
inline constexpr double kMinimumBpm = 1.0;
inline constexpr double kMaximumBpm = 10000.0;
inline constexpr int kMinimumSide = 0;
inline constexpr int kMaximumSide = 4;
inline constexpr const char *kLightBackground = "base_light";
inline constexpr const char *kConflictBackground = "base_conflict";
inline constexpr double kDefaultChartConstant = -1.0;
inline constexpr int64_t kMaximumPreviewEndMs = INT32_MAX;
inline constexpr int64_t kDefaultPreviewDurationMs = 30000;
inline constexpr int kMinimumRating = 0;
inline constexpr int kMaximumRating = 20;
inline constexpr int kPlaceholderRating = -1;
// Display-class echo (`ratingClassAlias`). Officially observed values are
// 0/absent and 1 (Inscribed styling on a ratingClass-3 slot); the bound
// mirrors the difficulty-class domain the game funnels through
// `sub_1194380`.
inline constexpr int kMinimumRatingClassAlias = 0;
inline constexpr int kMaximumRatingClassAlias = 4;
inline constexpr int kMinimumChartConstant = 0;
inline constexpr int kMaxAffIncludeDepth = 8;

inline constexpr size_t kDifficultyCount = layouts::kSongDifficultySlotCount;
inline constexpr size_t kPastDifficulty = 0;
inline constexpr size_t kPresentDifficulty = 1;
inline constexpr size_t kFutureDifficulty = 2;
inline constexpr size_t kBeyondDifficulty = 3;
inline constexpr size_t kEternalDifficulty = 4;
inline constexpr size_t kSongIdHashChars = 8;
inline constexpr size_t kMaxSongIdLength = 21;
inline constexpr size_t kMaxSanitizedIdLength = 48;
inline constexpr size_t kMaxTextEntryBytes = 8 * 1024 * 1024;
inline constexpr size_t kMaxMetadataStringBytes = 256;
inline constexpr uint64_t kMaxVirtualAssetBytes = 128ull * 1024 * 1024;
inline constexpr uint64_t kMaxOfficialAssetBytes = 64ull * 1024 * 1024;

// Offsets computed from `layouts::*` mirror structs (see `GameStructs.hpp`).
// Confirmed shared through 6.16.8c, and re-verified on 7.0.0c against the
// matched chart-path/play-launcher bodies (`song+0x1C0`, slot table at
// `song+0x228`, lock at diff+0xF0).
constexpr GameVersionId kLayoutVer = GameVersionId::k6162c;
inline constexpr size_t kDifficultyPointersOffset =
    offsetof(layouts::Song<kLayoutVer>, difficulty_pointers);
inline constexpr size_t kDifficultyPresenceOffset =
    offsetof(layouts::Song<kLayoutVer>, difficulty_presence);
inline constexpr size_t kRemotePackFlagOffset =
    offsetof(layouts::Song<kLayoutVer>, remote_pack);
inline constexpr int kOfficialBackgroundWidth = 1920;
inline constexpr int kOfficialBackgroundHeight = 1440;
inline constexpr size_t kDifficultyLockOffset =
    offsetof(layouts::SongDifficulty<kLayoutVer>, lock);
inline constexpr size_t kDifficultyObjectReadableBytes =
    sizeof(layouts::SongDifficulty<kLayoutVer>);
inline constexpr size_t kSongRegistryOwnerRegistryOffset =
    offsetof(layouts::SongRegistryOwner<kLayoutVer>, registry);
inline constexpr size_t kMaxRuntimeDifficultyPairs = 4096;

// Asset namespaces and importer-generated aliases.
inline constexpr std::string_view kSongsPrefix = "songs/";
inline constexpr std::string_view kSonglistAssetPath = "songs/songlist";
// Pack registry. Custom songs land in `kSongSet` unless their metadata names a
// set of its own (see ImportedSong::set); sets that are not part of the
// official registry get their display entry merged in from `kPacksFileName`.
inline constexpr std::string_view kPacklistAssetPath = "songs/packlist";
inline constexpr const char *kPacksFileName = "packs.json";
inline constexpr std::string_view kOfficialAssetPrefix = "@official:";
inline constexpr std::string_view kCustomSongIdPrefix = "ah_";
inline constexpr std::string_view kCustomBackgroundPrefix = "ahbg_";
inline constexpr std::string_view kBackgroundAssetPrefix = "img/bg/1080/";
inline constexpr std::array<std::string_view, 3> kAssetPathPrefixes = {
    "file:///android_asset/", "Resources/", "assets/",
};
inline constexpr std::array<std::string_view, 2> kAudioFileNames = {"base.ogg", "base.wav"};
inline constexpr std::array<std::string_view, 3> kJacketFileNames = {
    "base.jpg", "base.png", "base.jpeg",
};
inline constexpr const char *kAudioAssetName = "base.ogg";
inline constexpr const char *kJacketAssetName = "base.jpg";
inline constexpr const char *kJacket256AssetName = "base_256.jpg";

// Extension sets shared by the importer's asset discovery. Array order is the
// probe order, so an `.ogg` beats a `.wav` and a `.jpg` beats a `.jpeg`.
inline constexpr std::string_view kChartFileExtension = ".aff";
inline constexpr std::array<std::string_view, 1> kChartFileExtensions = {".aff"};
inline constexpr std::array<std::string_view, 2> kAudioFileExtensions = {".ogg", ".wav"};
inline constexpr std::array<std::string_view, 3> kImageFileExtensions = {".jpg", ".jpeg", ".png"};

// Raw chart packages carry song metadata either as `songlist` (the name the
// game itself uses for its own asset) or as `songlist.json`. The extension-less
// spelling wins when a package ships both.
inline constexpr std::string_view kSonglistMetadataFile = "songlist";
inline constexpr std::string_view kSonglistMetadataJsonFile = "songlist.json";

// Logical AAsset path used by PST/PRS/FTR and by the custom Beyond hook
// that replaces sub_A74680's writable-dir {id}_{n} pack name.
inline std::string LocalChartAssetPath(std::string_view song_id, size_t difficulty) {
    std::string path;
    path.reserve(kSongsPrefix.size() + song_id.size() + 8);
    path.append(kSongsPrefix);
    path.append(song_id);
    // format_to appends straight into the reserved buffer, so the difficulty
    // never round-trips through a temporary std::string the way to_string would.
    std::format_to(std::back_inserter(path), "/{}.aff", difficulty);
    return path;
}
inline constexpr const char *kExtractedAudioStem = "/base";
inline constexpr const char *kExtractedJacketStem = "/jacket";
inline constexpr const char *kExtractedBackgroundStem = "/bg";
inline constexpr const char *kDefaultJacketAsset = "@official:img/default_jacket.jpg";
inline constexpr const char *kDefaultJacket256Asset = "@official:img/default_jacket_256.jpg";
inline constexpr const char *kSongSet = "base";
inline constexpr const char *kSongPurchase = "";
inline constexpr const char *kSongVersion = "4.0.0";
inline constexpr int kSongDate = 0;
// Bound for a metadata-provided `set` value. The official registry uses short
// lowercase slugs (`base`, `single`, `finale`, …); this only guards against
// absurd input reaching the runtime song table.
inline constexpr size_t kMaxSongSetBytes = 32;

// 练习谱自己的曲包。
//
// 练习谱（离线生成的切片/变速谱）应当聚在一个**自己的包**里，而不是塞进官方包
// （历史上 `set` 被硬编码成 `extend_4`，于是全挤进 World Extend 4，我们自己的包
// 永远是空的 ⇒ 界面上既没有瓦片、也没法"点进去只看练习谱"）。
//
// * `kPracticePackId`：写进 `songlist.json` 的 `set` 值，同时是 `packs.json` 里的包 id；
// * `kPracticePackName`：包在游戏里的显示名（`name_localized` 的 en/ja/zh 都写它）。
//
// ⚠️ 改名只影响**界面显示**；id 一改，旧生成物的归属就对不上了（要重新生成或重扫）。
//
// ⚠️ **包名必须是 ASCII**（真机实测：写中文在界面上显示成乱码）。
// 原因：引擎画瓦片标题用它自带的字体图集，官方 62 个包的 `name_localized` 全是
// ASCII（"World Extend 4" / "Memory Archive" …），图集里没有中文字形。
// 需求方 2026-10-05 反馈"曲包名字是乱码" ⇒ 一律 ASCII；中文名只作注释保留。
inline constexpr const char *kPracticePackId = "generated";
inline constexpr const char *kPracticePackName = "Practice";   // 中文名：练习谱
inline constexpr const char *kPracticePackDescription =
    "Slices and speed changes generated offline";              // 离线生成的练习谱

// 源曲包：需求方导入的第三方 arcpkg（练习素材的原曲）聚在这里，而不是混进官方 `base`。
// 判据与"练习谱 vs 源曲"的分流见 `manager/custom_chart/CustomChartPacks.hpp`。
inline constexpr const char *kSourcePackId = "source";
inline constexpr const char *kSourcePackName = "Source";       // 中文名：源曲
inline constexpr const char *kSourcePackDescription =
    "Imported source packages";                                // 导入的源曲包

// `packs.json` 的**定义版本**：模块写进去的一个内部标记。
// 需求方改过包名/描述时不覆盖（见 EnsurePracticePackFile）；只有"版本对不上"时才重写，
// 这样升级模块后包名/文案能自动跟上，不需要用户手动删文件。
// 改包名/描述/字段 ⇒ 把这个版本号 +1。
inline constexpr int kPackDefinitionsVersion = 3;

// 练习面板生成物在 `songlist.json` 里多写的一个标记字段 `"practice": true`。
//
// 为什么需要它（实测教训）：生成物与第三方 arcpkg 的**包名形态可能撞车**
// （`<源曲>_<难度>_<mode>_<起>-<止>_<倍率>.zip` 这种名字，别的工具也会生成），
// 所以"按文件名猜"会把别人的包也挪进练习包。用显式字段判断才是可靠的（C4）。
//
// 兼容：没有这个字段的**旧生成物**（本字段引入之前生成的）一律不挪，
// 只影响"以后生成的" —— 宁可少挪，也不误挪别人的包。
inline constexpr const char *kPracticePackMarkerField = "practice";

// B3-UI · 原生 UI 节点（M1 地基能力）。
//
// `ui::Text::create(text, font, size)` = 0x18258C0（Text 节点工厂）。
// 签名取函数体内 `0x18258D0` 起 16 字节（**全库唯一命中 1 处**；入口前 16 字节是通用序言）。
inline constexpr uintptr_t kTextCreateHint = 0x18258D0;
// ★★ 真入口！kTextCreateHint 是**函数体内 +0x10**，只能用于签名校验；
// **调用必须用这个真入口**（2026-10-05 真机崩溃：拿 hint 当调用地址 ⇒
// 	rying to execute non-executable memory、#00 pc 0x101f80 [anon:stack_and_tls]）。
inline constexpr uintptr_t kTextCreateEntry = 0x18258C0;
// `cocos2d::Sprite::create(const std::string&)` 真入口 = **0xD80FC4**（子 agent 指令级确认：
// 体内 `mov w0,#0x4b0` → `bl 0xA44E50`(ctor 写 vptr `0x1A9AD10` = `N7cocos2d6SpriteE`) →
// 虚槽 `+0x5D8` init → `bl 0xF7F194` autorelease；**入口起 28 字节全库唯一**）。
// 用途：当"页面根节点"。它比 `ui::Button` 可控 —— Sprite 的内容尺寸由贴图自动决定，
// 而 Button 实测 `getContentSize()` 停留在 (1×1)，且 `Node::setContentSize`（+0x140）
// 对 Widget 派生类未必生效（Widget 的尺寸走自己的 `setContentSizeInternal`）。
inline constexpr uintptr_t kSpriteCreateEntry = 0xD80FC4;
// `cocos2d::Node::create()` 真入口 = **0x18A9E58**（子 agent 指令级确认：体内
// `mov w0,#0x2a0` → `_Znwm` → ctor `0xC1E5CC`（`str x8,[x19]`，x8 = `0x1A7E318`）
// → 虚槽 `+0x4D8` init → `bl 0xF7F194` autorelease）。
// ★ 引擎自己的"设定内容容器"就是它造的（`create` 内 `12CDB98 bl 0x18A9E58`）
//   ⇒ 我方页面根用同一种对象，Node 级虚槽（`setContentSize` 等）行为才一致。
//   （`ui::Button` 是 Widget 派生，实测尺寸改不动；`Sprite` 尺寸由贴图决定。）
inline constexpr uintptr_t kNodeCreateEntry = 0x18A9E58;
// ── 设定界面的"工厂"真入口（照抄引擎自己的调用序列，**不再自己猜坐标**）──────────
//
// 需求方口径（2026-10-06）：**停止猜位置，直接用引擎自己的页签/页工厂**。
//
// 引擎在 `createMainContentBase`(0x12E4A50) 里的做法（逐指令已核，见下）：
//   ① 行：`SettingsLayerV2TextToggle::create`(0x11E3BE4) 等工厂造行 widget，
//      再用 `std::vector<Widget*>::push_back`(0x184E640) 收集；
//      行的 contentSize/anchor 由工厂内部的 `0x18A8BD0` 设定（837.5/3 × 382、anchor(0,0)）。
//   ② 页：`SettingsLayerTabContent::create`(**0x863E68**) 收那个 vector，返回"页"对象
//      （对象 0x790 字节，vptr 0x1AF6080）；
//   ③ 挂页：`0x156FD60(PageView, 页)`；
//   ④ 配置页：`0xE666FC(页, nullptr, nullptr, false)`；
//   ⑤ 页签按钮：`0x15341BC(&{this, 70.0f}, &std::string(分类名))`，
//      内部走 `ui::Button::create`(**0x100CEE4**，4 参：normal/selected/disabled/texType)
//      再把按钮包进一个 `SettingsLayerV2Widget`(0xF8202C) 并挂进 ListView(+0x308)。
//   ⑥ 切页：`ListView::setCurSelectedIndex`(**0x1653AF8**) + 页切换 `0x13A23E8(this, idx)`。
//
// 我方策略：**只用 ②③④ 造一个页 + 把自己的控件挂到页上**，
// 页内位置由引擎的 `SettingsLayerTabContent` 内部 PageView 排版（`0xDC0540` 那套），
// 因此**我方代码里不再出现任何"抄来的坐标数字"**。
// 页签按钮（⑤）留到下一步（需要 3 个 std::string 模板，正在解析）。
inline constexpr uintptr_t kTabContentCreate = 0x863E68;    // SettingsLayerTabContent::create
// 「页」对象的 vptr（`:213-214` 那条逐指令核对的产物）。建完页之后**只读核对类对不对**用，
// 与 `kVptrRowTextToggle` 同一口径。⚠️ 它在 `.data.rel.ro`（0x1A46440..0x1B57E40），
// **不是** `.text` ⇒ 判据必须"与 `base+本常量` 比"或 `IsDataRelRoPointer`，
// 用 `IsCodePointer` 会恒假（本项目真机踩过 421 条假警报）。
inline constexpr uintptr_t kVptrTabContent = 0x1AF6080;       // SettingsLayerTabContent
inline constexpr uintptr_t kPageAttach = 0x156FD60;         // PageView->addChild(页) 封装
inline constexpr uintptr_t kPageConfigure = 0xE666FC;       // 页配置(页, nullptr, nullptr, false)
inline constexpr uintptr_t kTabHeaderCreate = 0x15341BC;    // 建页签按钮（下一步用）
inline constexpr uintptr_t kListSelectIndex = 0x1653AF8;    // ListView::setCurSelectedIndex
inline constexpr uintptr_t kUiButtonCreate4 = 0x100CEE4;    // ui::Button::create(n,s,d,texType)
inline constexpr uintptr_t kSettingsWidgetCreate = 0xF8202C;
// `ui::Widget::create()` —— 引擎自己的"容器"工厂（页签头 `0x153440C` 用它把按钮+文字包成一项）。
// 我方用它在 `page` 下做一个**独立容器**放两个按钮，**不碰 PageView 的内部记账**。
inline constexpr uintptr_t kWidgetCreate = 0xF8202C;
// `Node::addChild(Node*, int localZOrder, const std::string& name)` = **vtable+0x200**
// （`vptr` 本身已指向第一个虚函数槽 ⇒ `vptr+0x200`）。
// 为什么要带 name：引擎的 `focus`/`scrollRight` 会按 name/tag 找回节点。
inline constexpr size_t kSlotAddChildNamed = 0x200; // SettingsLayerV2Widget::create
inline constexpr uintptr_t kSwitchPage = 0x13A23E8;         // SettingsLayerV2 切页(this, idx)
inline constexpr uintptr_t kPageFocus = 0xE666FC;
// ★ `SettingsLayerTabContent::setCurrentPage(int)` —— 子 agent 逐指令确认：
//   0x12119B8，**660 字节、非虚、单一签名**（4 个调用点：init 末尾 / scrollRight / 跳页 / 同族）。
//   它对 `this+0x760`（**分页圆点池** `cocos2d::Vector<Sprite*>`）只读，
//   然后对每个圆点调 `vptr+0x518`（换贴图）⇒ **元素不是有效对象就必崩**。
//   我加防御钩：进真函数前校验圆点池，损坏就跳过（详见 SettingsPage.cpp 的钩子注释）。
inline constexpr uintptr_t kTabSetCurrentPageEntry = 0x12119B8;
// 签名：`0x12119B8` 真入口前 40 字节（从真机 .so 直接读出，未经过任何缓存文本）：
//   FF 43 02 D1  = sub  sp, sp, #0x90
//   FD 7B 05 A9  = stp  x29, x30, [sp, #0x50]
//   F8 5F 06 A9  = stp  x24, x23, [sp, #0x60]
//   F6 57 07 A9  = stp  x22, x21, [sp, #0x70]
//   F4 4F 08 A9  = stp  x20, x19, [sp, #0x80]
//   FD 43 01 91  = add  x29, sp, #0x50
//   56 D0 3B D5  = mrs  x22, TPIDR_EL0
//   C8 16 40 F9  = ldr  x8, [x22, #0x28]
//   F3 03 00 AA  = mov  x19, x0        ← this
// ⚠️ 子 agent 提醒：`tools/re-notes/text.disasm.txt` 在本函数多处指令识别有误
//    （把 `cset w1,gt` 误标成 ADRP）⇒ 这里的字节是**直接从 .so 读的**，不经缓存文本。
inline constexpr std::array<uint8_t, 40> kSigTabSetCurrentPage = {
    0xFF, 0x43, 0x02, 0xD1, 0xFD, 0x7B, 0x05, 0xA9, 0xF8, 0x5F, 0x06, 0xA9, 0xF6, 0x57,
    0x07, 0xA9, 0xF4, 0x4F, 0x08, 0xA9, 0xFD, 0x43, 0x01, 0x91, 0x56, 0xD0, 0x3B, 0xD5,
    0xC8, 0x16, 0x40, 0xF9, 0xF3, 0x03, 0x00, 0xAA, 0x3F, 0x00, 0x00, 0xF1,
};
// ★★ **正判据**：`cocos2d::Sprite` 的唯一正确 vptr。
//    出处（子 agent 逐指令）：`Sprite::Sprite()` 里
//      `a44e64 adrp x8,0x1a9a000` / `a44e68 add x8,x8,#0xd10` / `a44e6c str x8,[x19]`
//    ⇒ `vptr = base + 0x1A9AD10`。比 `LooksLikeObject`（弱判据）可靠得多。
inline constexpr uintptr_t kSpriteVptr = 0x1A9AD10;
// 4 个已知调用点（用于 E1：从返回地址判定"是谁调的 setCurrentPage"）
inline constexpr uintptr_t kCallerInitEnd = 0xDC0F78;      // init 末尾
inline constexpr uintptr_t kCallerJumpPage = 0x14260F0;    // 带非 0 页号的跳页
inline constexpr uintptr_t kCallerScrollRight = 0x1546614; // scrollRight
inline constexpr uintptr_t kCallerSameFamily = 0x184A0A4;  // 同族
inline constexpr size_t kTabDotsBegin = 0x760;   // Vector<Sprite*> begin
inline constexpr size_t kTabDotsEnd = 0x768;
inline constexpr size_t kTabDotsCap = 0x770;
inline constexpr size_t kTabCurrentPageIndex = 0x780;           // SettingsLayerTabContent::focus(idx,sub,side)
// `SettingsLayerV2TextToggle::create` = **0x11E3BE4** —— "真行"工厂（7 寄存器参数，无栈参）。
// 它是引擎建 Gameplay/Audio/Visual 三页时**实际用的**那个工厂（17 个调用点）。
// 行对象 0x5E0 字节、vptr 0x1B46708；`init` = 0x18A8BD0。
// ⚠️ 硬约束：`SettingsLayerTabContent::create` 要求 rows 非空且是真行（见 SettingsPage.cpp 的长注释）。
inline constexpr uintptr_t kRowTextToggleCreate = 0x11E3BE4;
// `SettingsLayerV2Button2Float` —— **"可调数值"行（−/＋ 步进 + 按住连发）**。
// 游戏自己用它做 "Note Speed" 行（调用点 0x12E4DE0，手写 11 参）。
// ⚠️ **它没有 create 工厂**，必须直接调 ctor；调完还要自己调虚槽 `+0x678` 建行 UI。
inline constexpr uintptr_t kRowButton2FloatCtor = 0xE8CEF4;
inline constexpr size_t kRowButton2FloatSize = 0x5E0;
// 两种"行"的 vptr —— 用于建完行之后**只读核对类对不对**
// （这类自检在本项目救过多次：vptr 不对说明调到的工厂/工厂参数有问题）。
inline constexpr uintptr_t kVptrRowTextToggle = 0x1B46708;    // SettingsLayerV2TextToggle
inline constexpr uintptr_t kVptrRowButton2Float = 0x1A5FAE8;  // SettingsLayerV2Button2Float
// ── 「生成」按钮（需求方选择：做我们自己的按钮，不改引擎的「完成」）──────────────
// `ui::Button::create(normal, selected, disabled, texType)` = **0x100CEE4**（4 参版，177 处调用）。
// ⚠️ 无参版 `0x1007338` 造出来**完全不可见**（4 个渲染器全 NULL）⇒ 必须给底图。
//    （常量本体在文件上方已定义 = `kUiButtonCreate4`，这里只留说明，避免重复定义。）
// `ui::Widget::addClickEventListener(const std::function<void(Ref*)>&)` = **0x8237B0**。
// ⚠️ `addTouchEventListener`(0xFA9464) **只存回调、不注册**；注册发生在
//    `setTouchEnabled(true)`（虚槽 +0x560），且 `+0x314` 已为 1 时是 no-op。
//    `addClickEventListener` 走另一条路（写 `widget+0x3E0`）。
inline constexpr uintptr_t kAddClickEventListener = 0x8237B0;   // 未采用（点了没用，见 SettingsPage.cpp）
// ★ 实际采用的那条（引擎自己的行与箭头都用它）：
inline constexpr uintptr_t kAddTouchEventListener = 0xFA9464;
// ★★ ui::Button **自带的标题机制**（子 agent 逐指令确认）。
//    _titleRenderer(Label*) 在按钮 +0x4A8；由 setter 首次调用时惰性建 Label；
//    setTitleText 末尾**由引擎自己居中**（_contentSize*0.5），
//    而 _contentSize = 正面贴图尺寸 ⇒ **我方不需要算任何文字坐标**。
//    ⚠️ 必须 fontName → fontSize → text 三个都调（+0x55C 字号初值 0 ⇒ 只调 text 不可见）。
//    ⚠️ setTitleFontSize 的 float 走 **s0**。
inline constexpr uintptr_t kButtonSetTitleText = 0x12DF168;
// 引擎自己的"按钮行" `SettingsLayerV2Simple2Button`（替代自造按钮）。
// 出处：子 agent 逐指令逆向（报告 arc-work/re/sub2btn/REPORT.md）。
// **它没有 create**；引擎自己的工厂是 `NoteVolume::create`(0xCE095C)，
// 只把 vptr 换成 NoteVolume 的 ⇒ 我方照抄 ctor + init，再把两个 vptr 设成 Simple2Button 的。
// 注意：`init` 是**非虚**函数，必须直接 bl（不是虚槽）；对象大小 0x5F0。
// 两个 vptr 必须从 **GOT 槽**读（`.data.rel.ro` 里是重定位，不能写死立即数）；
// 槽里放的是 **vtable 符号**（= vptr − 0x10）⇒ 用时要 +0x10（本项目 7/7 类已验证）。
inline constexpr uintptr_t kNoteVolumeCreate = 0xCE095C;   // NoteVolume::create（引擎自己的按钮行工厂）
inline constexpr uintptr_t kSimple2ButtonCtor = 0x10384D4;
inline constexpr uintptr_t kSimple2ButtonInit = 0x1455030;
inline constexpr uintptr_t kSimple2ButtonSetValue = 0xF56DCC;
inline constexpr size_t kSimple2ButtonSize = 0x5F0;
inline constexpr uintptr_t kGotS2BVtableMain = 0x1B5A008;
inline constexpr uintptr_t kRefAutorelease = 0xF7F194;

// 照抄「完成」按钮的真实构造路径（子 agent 逐指令，DialogLayerV2::init @0x1848280）。
// **引擎从不把文字塞进按钮**：一律 Button(仅贴图) + 另建 Label 当兄弟节点。
// 这也是中文能显示的出处：0xDB56CC 的字体表在 zh-Hans 下给
// Fonts/NotoSansCJKsc-Bold.otf（变体 2 = Bold）。
inline constexpr uintptr_t kMakeLabel = 0xF983F4;        // Label*(ignored,text,size,variant,0,shadow)
inline constexpr uintptr_t kLabelMakeEasy = 0xB17D20;    // 页签头用的等价入口（未采用）
// 自检用：ui::Widget 的回调字段（addClickEventListener 把回调存这里）
inline constexpr size_t kWidgetClickEventListenerField = 0x3E0;
// 「完成」按钮用的贴图与文字参数（全部来自 0x1848388-0x18486B8 的指令原文）
inline constexpr const char *kDoneButtonTexNormal = "img/dialog_v2/Button-single.png";
inline constexpr const char *kDoneButtonTexPressed = "img/dialog_v2/Button-single_pressed.png";
inline constexpr int kDoneButtonFontSize = 24;      // 1848610: mov w2,#0x18
inline constexpr int kDoneButtonFontVariant = 2;    // 1848620: mov w3,#0x2
inline constexpr int kDoneButtonShadow = 1;         // 1848628: mov w5,#0x1
// Simple2Button 家族成员偏移（与 TextToggle 家族**不同**，混用会踩坏 __f_ 指针）：
inline constexpr size_t kS2BOnChangeF = 0x560;   // onChange.__f_（+0x540 是 __buf_）
inline constexpr size_t kS2BGetterF = 0x590;     // getter.__f_（+0x570 是 __buf_）
inline constexpr size_t kS2BValueLabel = 0x5C8;  // 取值 Label（我此前误用 +0x4F0）
inline constexpr size_t kS2BValue = 0x5A0;       // 当前值
inline constexpr size_t kS2BArrowLeft = 0x5D0;   // 行内左 Arrow ui::Button*
inline constexpr size_t kS2BArrowRight = 0x5D8;  // 行内右 Arrow ui::Button*       // (this, const std::string&)
inline constexpr uintptr_t kButtonSetTitleFontSize = 0x14353DC;   // (this, float s0)
inline constexpr uintptr_t kButtonSetTitleFontName = 0xECDD48;    // (this, const std::string&)   // Widget::addTouchEventListener
inline constexpr size_t kSlotSetTouchEnabled = 0x560;           // Widget::setTouchEnabled(bool)
// 按钮底图（设定界面自己的按钮图，观感同源）
// UI 用的中文字体（引擎图集**没有**中文字形；这个 otf 已真机验证能出中文）。
inline constexpr const char *kFontForUi = "Fonts/NotoSansCJKsc-Regular.otf";
inline constexpr const char *kButtonTexNormal = "img/dialog_v2/Button-single.png";
inline constexpr const char *kButtonTexPressed = "img/dialog_v2/Button-single_pressed.png";
// 我方按钮的标题字号：**22** 出自真机验证可见的那一版（commit `8342c25` 的
// `g_set_title_font_size(btn, 22.0F)`；`now1.png` 里 "生成" 就是它）。
inline constexpr float kButtonTextFontSize = 22.0F;
// 我方按钮的显示尺寸：**160x46** 同样出自那一版（`SetContentSize(btn, 160, 46)`）。
inline constexpr float kButtonWidth = 160.0F;
inline constexpr float kButtonHeight = 46.0F;
inline constexpr size_t kRowSlotInit = 0x678;         // Button2Float::init(int)（虚槽）
inline constexpr uintptr_t kRowButton2FloatSetValue = 0x18DFD7C;  // setValue(this, int)
// 行成员偏移（用于"换了难度就地改上限"—— 悬浮面板的 diffButton 回调正是重算这些）
inline constexpr size_t kRowMin = 0x5AC;
inline constexpr size_t kRowMax = 0x5B0;
inline constexpr size_t kRowStep = 0x5A4;
// 显示除数：`setValue` 的 decimal 分支里 `sdiv 整数部分, |值|, divisor`（0x18DFE50），
// 余数再拼成 `"." + to_string(余数)`（**不补零**）。
// ⚠️ 2026-10-16 之前本项目**从没写过这个字段** ⇒ 换口径后显示 `1.xxx`（序号 1183 被 ÷1000）。
inline constexpr size_t kRowDivisor = 0x5A8;
// decimal 开关（`setValue` 里 `+0x5B4 != 0` 才走"小数"那条格式化分支，否则只 `to_string(值)`）。
inline constexpr size_t kRowDecimal = 0x5B4;
inline constexpr size_t kRowValue = 0x5A0;
// `SettingsLayerV2Button2Float` 行内的两个 Arrow（**不是** Simple2Button 的 0x5D0/0x5D8）
inline constexpr size_t kRowArrowLeft = 0x5B8;
inline constexpr size_t kRowArrowRight = 0x5C0;

// ⚠️⚠️ **两个"行家族"的成员偏移完全不同，混用会踩坏 `std::function` 的 `__f_` 指针 ⇒ 必崩**
//   （子 agent 逐指令复核 `TextToggle` ctor `0x163530C` 与 `Simple2Button` ctor `0x10384D4`）
//
//   TextToggle 家族：
//     +0x530/+0x550 onChange(void(int const&, vector<string> const&))
//     +0x560/+0x580 getter(int())      +0x590 当前值      +0x4F0 取值 Label
//   Simple2Button / Button2Float / NoteVolume 家族：
//     +0x540/+0x560 onChange(void(int const&))   ← 在 +0x560，不是 +0x550
//     +0x570/+0x590 getter(int())                ← ★ +0x590 是 getter.__f_，不是当前值
//     +0x5A0 当前值      +0x5C8 取值 Label
//     步进/范围：Button2Float = step(+0x5A4)/divisor(+0x5A8)/min(+0x5AC)/max(+0x5B0)
//                Simple2Button = step(+0x5A4)/min(+0x5A8)/max(+0x5AC)（无 divisor）
inline constexpr size_t kRowValueLabel4F0 = 0x4F0;   // TextToggle 家族的取值 Label
inline constexpr size_t kRowValueLabel5C8 = 0x5C8;   // Simple2Button/Button2Float 家族
// 慢速倍率的范围与步进（与 Java 悬浮面板的滑条**完全一致**：0.50–1.00 步进 0.01）。
// 为什么强调"一致"：悬浮面板的滑条是 `rateBar.setMax(50)` + `speed=(p+50)/100.0` ⇒ 51 档；
// 而实际生成物里存在 0.63 / 0.75 这类值（`tools/LooksGeneratedVerify.java` 里有样本）。
// 需求方口径是"功能必须保留" ⇒ 原生页**不能缩水成 7 档**。
inline constexpr int kRateMinX100 = 50;
inline constexpr int kRateMaxX100 = 100;  // 需求方 2026-12-09：0.50-1.00，1.00 = 单纯切片
inline constexpr int kRateStepX100 = 1;
inline constexpr int kRateDefaultX100 = 100;  // 默认 1.00x（= 不变速）
inline constexpr std::array<uint8_t, 16> kSigTextCreate = {
    0xFD, 0x23, 0x00, 0x91, 0xF4, 0x03, 0x01, 0xAA,
    0xA1, 0x19, 0x00, 0x90, 0x21, 0x80, 0x43, 0xF9,
};

// `PauseLayer::init(delegate, gameModel, style)` = 0xAB60F8（vtable 字节偏移 +0x628）。
// 签名取体内 `0xAB6180` 起 16 字节（**全库唯一命中 1 处**）。
//
// ⚠️ **这个函数只作为"实验性挂载点"保留**（`B3Dialog.hook_pause_layer_init`，默认关）。
// 真机实测：hook 它会让引擎在 `+0xBC`（写 CSB 根节点）处崩溃 ——
// `#00 pc 0xab61b4 / #01 pc 0xab6178`，换歌也崩。原因是该函数入口为
// `stp d9, d8, [sp, #-0x70]!`（SIMD 预索引写），ShadowHook 蹦床重定位它会出错。
inline constexpr uintptr_t kPauseLayerInitHint = 0xAB6180;
inline constexpr std::array<uint8_t, 16> kSigPauseLayerInit = {
    0xC8, 0xD6, 0xFF, 0xD0, 0x29, 0x29, 0x35, 0x91,
    0x00, 0x81, 0xC3, 0x3D, 0x21, 0x01, 0xC0, 0x3D,
};

// `GameScene` 的帧处理函数 = `0xA0AB4C`（**每帧都会跑**），**第一个参数就是 `GameScene*`**。
//
// 为什么用它当挂载点（而不是 `Gameplay::update`）：
// ① 子 agent A 已确认 `0xA0AB4C` 的第一个参数是 `GameScene*`（体内 `ldr x0,[x19,#0x3e0]`
//    取 `Gameplay*` 再调 `0x198BED0`），**它本身就是节点树里的一层** ⇒ 可以**直接**
//    `addChild`，不需要按偏移去猜 `Gameplay` 里哪个字段是节点（那个布局我们并不清楚）；
// ② 它的序言是普通 `stp x29,x30,[sp,#-0x50]!` + 若干 `stp`，**没有 SIMD 预索引写** ⇒
//    避开 §7.9 那个让 ShadowHook 蹦床出错的形态。
//
// 签名取体内 `0xA0AB60` 起 16 字节（**全库唯一命中 1 处**）。
inline constexpr uintptr_t kSceneFrameHint = 0xA0AB60;
inline constexpr std::array<uint8_t, 16> kSigSceneFrame = {
    0xFD, 0x03, 0x00, 0x91, 0x08, 0x00, 0x40, 0xF9,
    0xF4, 0x03, 0x04, 0x2A, 0xF5, 0x03, 0x03, 0x2A,
};

// ★★★ B3-UI 的**正路**：直接从引擎单例拿"当前运行的场景"，**不需要任何新钩子**。
//
// 2026-10-05 由子 agent 查证（三条独立证据），并经我方 FDE 复核：
//   · `Director::getInstance()` = `0xD2B370`（体内读全局 `0x1BC4478`，空则 `new(nothrow,0x230)`；
//     全库 **3071 处** `bl` 它）⇒ 也可以**直接读全局**，连函数都不用调；
//   · `s_SharedDirector` 全局 = `0x1BC4478`（在 `.bss`，第 3 个 PT_LOAD 覆盖到 `0x1BC6640`）；
//   · `Director::_runningScene` = 对象 **`+0x140`**（`Director::init` 里 `stp xzr,xzr,[x19,#0x140]`；
//     全库 322 处 `bl getInstance` 后紧跟 `ldr x0,[x0,#0x140]`，其后虚槽分布
//     `+0x1F0`(241)/`+0x1E8`(47) 正是 `Node::addChild` 两族）。
//
// 用法（在任一**已在 GL 线程**的稳定钩子里，或我们自己的按钮回调里）：
//   dir   = Read(base + 0x1BC4478);
//   scene = dir ? Read(dir + 0x140) : 0;
//   scene->vt[+0x1E8](scene, my_node);      // Node::addChild
//
// ★ 为什么彻底放弃"hook 顶层栏构建函数"：我把 `0x15A6840` 当成签名偏移用了，
//   而它落在函数 `0x15A6814..0x15A7940` 的 **+0x2C**（不是入口）⇒ 从函数中部下钩会改写
//   `cbz` 这类 **PC 相关指令**（ShadowHook 要展开成 `LDR X17,#8; BR X17`），
//   不是入口处"原样拷贝"的安全形态。真正建栏的是 `TopBar::init = 0x7CDEF4`
//   （`+0x70` 引用 `layouts/topbar/TopBar.csb`、`+0x98` `bl CSLoader::createNode`、
//   `+0xA4` `str x0,[x20,#0x2b8]`）。**但既然零钩子路线已通，就不再新增钩子。**
//   见交接文档 §7.10。
inline constexpr uintptr_t kSharedDirectorGlobal = 0x1BC4478;
inline constexpr size_t kDirectorRunningScene = 0x140;

// 引擎的"每帧时钟"偏移。W4 探针先在真机核过（空闲 80.6 Hz、生成期间 119.9 Hz，
// `evidence/round16/probe/读数-20261019-第二次.md`），探针本身随路线改动删除；
// 现在由 `features/LoadingVeil.cpp` 重新接线，签名 `(x0 this, x1 &function, x2 target,
// s0 interval, w3 repeat, s1 delay, w4 paused, x5 &key)` 指令级定案于
// `evidence/round16/W4-调研报告.md` §5.1，`Director+0xA0` 的归属有两条独立证据（同 §11.1/§11.4）。
inline constexpr size_t kDirectorScheduler = 0xA0;
inline constexpr uintptr_t kSchedulerVtable = 0x1AC7A18;
inline constexpr uintptr_t kSchedulerScheduleEntry = 0x16F3250;
inline constexpr uintptr_t kSchedulerUnscheduleEntry = 0x7C665C;
// `Scheduler::REPEAT_FOREVER`（引擎自己在 `0xED2CA0` 用的就是这个值，见 §5.2）。
inline constexpr unsigned int kSchedulerRepeatForever = 0xFFFFFFFE;

// `DisplayLinkDirector` 的 vtable（`Director::init` 的调用者写进 Director 首槽）。
// 与 `features/B3Dialog.cpp` 里已在真机核过的 `kDirectorVtableExpected` 是同一个数。
inline constexpr uintptr_t kDirectorVtable = 0x1A99528;

// ── 生成期间的原生"加载中"遮罩（`features/LoadingVeil.cpp`，2026-10-20）────────────
// 整条配方是从 `StartScene` 的建场函数 `0x8FB6E4..0x8FD8F4` 里**逐条抄**出来的
// （白色徽记 `0x8FCAFC..0x8FCB7C`、粉色/白色二选一在 `0x8FC938: cmp w8,#2`）；
// 动作工厂与虚槽的交叉验证见 `evidence/round16/glyph/原生遮罩-离线缺口.md` D2/D3。
// ⚠️ 本轮**未经真机验证**（设备离线）。

// 游戏所有弹窗框外那层"压暗 + 吞触摸、无边框"的裸层工厂：`new` → ctor `0x113599C` →
// 虚槽 `+0x4D8` init（体内自带 `LayerColor::create` + `setOpacity(80)` + `setScale(2.0)` +
// `setTouchEnabled(1)`）→ `bl 0xF7F194` autorelease ⇒ **无参、别再 release**。
// 证据：调用点 `0x1587BD4`（DialogLayer 用它存进 `+0x310`）与本体起手式；全库 218 个调用点。
// 选它而不是选 `DialogLayer`：后者带自己的标题与按钮框，正是需求方否掉的"白框"。
inline constexpr uintptr_t kTouchDisableLayerCreate = 0xC30700;

// 白色登录徽记（542×541，引擎自己的贴图）。**只用 icon**：`start_wreath.png` 把
// "Two young girls explore a shattered world…" 那行标语**烧进了像素**，挂上就违反"不要文字"。
inline constexpr const char *kLoadingGlyphTexture = "startup/start_icon.png";

// 动作链（全部按 `StartScene` 的调用点定案；参数寄存器形状见调研报告 §3 的逐条反汇编）。
// RTTI 实测：`0xF9D460→N7cocos2d6FadeInE`、`0x94A844→N7cocos2d7ScaleToE`、
// `0x15247E8→Sequence`、`0x111879C→Spawn`、`0xEA6D44→Repeat`，
// 两个 Ease 是 `0xA799F8→N7cocos2d17EaseExponentialInE`（vptr 0x1A66068）与
// `0x162DCEC→N7cocos2d18EaseExponentialOutE`（vptr 0x1A987E0）——
// ⚠️ 二进制里**没有 "S"**：头文件写的 `EaseSExponentialIn/Out` 只是这两个类的 typedef，
//    地址与形状都按二进制这边（引擎用的就是这两个），别照着名字去库里找第三个工厂。
inline constexpr uintptr_t kActionFadeInCreate = 0xF9D460;        // (s0 时长)
inline constexpr uintptr_t kActionScaleToCreate = 0x94A844;       // (s0 时长, s1 scaleX, s2 scaleY)
inline constexpr uintptr_t kActionEaseExpInCreate = 0xA799F8;     // (x0 被包动作)
inline constexpr uintptr_t kActionEaseExpOutCreate = 0x162DCEC;   // (x0 被包动作)
inline constexpr uintptr_t kActionSequenceCreate = 0x15247E8;     // (x0, x1, …, x_n=0 变参)
inline constexpr uintptr_t kActionRepeatCreate = 0xEA6D44;        // (x0 动作, w1 次数)
inline constexpr uintptr_t kActionSpawnCreate = 0x111879C;        // (x0, x1, …, x_n=0 变参)
// 徽记的"立体感"就是这两个数：X 缩放在 0.5 与 0.01 之间来回，Y 恒 0.5，各 0.5 s。
inline constexpr float kGlyphScaleBase = 0.5F;
inline constexpr float kGlyphScaleSquash = 0.01F;
inline constexpr float kGlyphHalfCycleSec = 0.5F;

// `Director::_openGLView` 与 GLView 的"取尺寸"虚槽。证据：`0xD2DEB4` 体内
// `ldr x0,[x9,#0xf0]` → `ldr x8,[x0]; ldr x8,[x8,#0xb0]; blr x8` → `mov x1,x0`
// ⇒ **返回的是指针**（`const Size&`，两个 float），不是 `x8` 间接返回，所以能用普通 C 原型表达。
// ⚠️ 它是 GLView 的 **visible size**，与 `Scene::init` 从 `Director+0x180` 拷进 `_contentSize`
//    的那个（win size）是**两个字段**，只在无黑边/无刘海裁剪时相等 ⇒ 遮罩把两对数字都打出来，
//    装机一比就知道该用哪个矩形（离线钉不死，见 `原生遮罩-离线缺口.md` A6）。
inline constexpr size_t kDirectorOpenGLView = 0xF0;
inline constexpr size_t kGlViewSizeSlot = 0xB0;

// 引擎通用对话框工厂（游戏所有弹窗都走它，24 个调用点）：
//   DialogLayer* f(const std::string& 标题, Node* 内容, int 纵向偏移,
//                  const std::string& 按钮1文本, const std::string& 按钮2文本,
//                  std::function 回调1, std::function 回调2);
// 空文本 ⇒ 该按钮隐藏；返回对象**已 autorelease**（只 addChild，不要再 release）。
// 显示：`scene->addChild(dlg)` 后调 `dlg->vt[+0x628]()`（= show，播 SE + 入场动画）。
// 模态（遮罩 + 吞触摸）由 `DialogLayer::init` 自己建 `TouchDisableLayer` 完成，免费获得。
inline constexpr uintptr_t kDialogFactory = 0x162F24C;

// CSLoader::createNode(const std::string&) = 0xBAD5D0。
// 加载现成 .csb 布局；布局里的 Text 由**引擎自己**创建 ⇒ 完全绕开字体逻辑。
// 这是 ui::Text::create 崩在字体处理里之后的**首选路线**。
inline constexpr uintptr_t kCsLoaderCreateNode = 0xBAD5D0;
inline constexpr size_t kDialogShowSlot = 0x628;
// `DialogLayer::init`（"外观 = Dialog.csb" 那条路）与 `Dialog.csb` 路径串地址。
inline constexpr uintptr_t kDialogLayerInit = 0x1587B74;
inline constexpr uintptr_t kDialogCsbStringVa = 0x579776;
// ★★ `TopBar::init` 的真入口（**不是** 0x15A6840，那是别的函数体内 +0x2C）。
// 仅作记录；当前策略是**不 hook**。
inline constexpr uintptr_t kTopBarInitTrueEntry = 0x7CDEF4;

// 特征 vtable（用于"这个指针是不是某类节点"的指纹校验）。
inline constexpr uintptr_t kVtableScene = 0x1A9A4F0;   // 真机实测场景 vptr = +0x1B18618（派生类，仅参考）
inline constexpr uintptr_t kVtableNode = 0x1A7E318;
inline constexpr uintptr_t kVtableLayer = 0x1B4A150;
inline constexpr uintptr_t kVtableWidget = 0x1AA0490;
inline constexpr uintptr_t kVtableText = 0x1A795C0;
inline constexpr uintptr_t kVtableButton = 0x1AB4940;

// ★ 顶层栏（TopBar）：用来把"练习"按钮摆到**设定按钮左边**。
//
// 思路（不新增钩子）：在场景子节点里按 vtable 指纹认出 `TopBar`，再用它
// `+0x2B8` 拿到 `TopBar.csb` 的根节点（该偏移来自 `TopBar::init`(`0x7CDEF4`) 的反汇编：
// `+0x98 bl CSLoader::createNode` → `+0xA4 str x0,[x20,#0x2b8]`），
// 然后 `getChildByName("settingsButton")` 取设定按钮、读它的位置来摆我们的按钮。
//
// ★★ 2026-10-05 子 agent 的 RTTI 反查 + 真机自检（**最终定案**）：
//   · **真 `TopBar` vptr = `0x1AF87F8`**（`_ZTV` = `0x1AF87E8`、typeinfo `0x1AD8CE0`、对象 0x390 字节）；
//     `TopBar::create` = `0x7F57E0`，`TopBar::init` = `0x7CDEF4`，
//     CSB 根节点确实写在 `TopBar + 0x2B8`（`7cdf98: str x0,[x20,#0x2b8]`）。
//   · 我先前写的 `0x1AC07F8` **不是 vptr**，而是 `TouchDisableLayer` 的 **typeinfo 槽**；
//     那个对象根本不是 TopBar —— 这正是"读 `+0x2B8` 得到 0"的原因。
inline constexpr uintptr_t kVtableTopBar = 0x1AF87F8;
inline constexpr size_t kTopBarCsbRoot = 0x2B8;

// ★★★ 过场快门（本轮最重要的发现）：
//   `_runningScene`(`Director+0x140`) 在**切屏期间**是 `TransitionShutter`
//   （vptr `0x1B18628`，继承链 `TransitionShutter : TransitionScene : Scene : Node`）。
//   它的 `draw` 被覆盖成空函数 ⇒ **故意不渲染** `_inScene`/`_outScene`；
//   它的 `_children` 只有「Camera + 2 条 shutter Sprite + TouchDisableLayer」——
//   这就是"树里只有 6 个空名节点、屏幕上却满是 UI"的**全部原因**。
//   可见 UI 在它的**成员指针**上，不在子节点里：
//     · `_inScene`  = `+0x2E8`（要切过去的屏）
//     · `_outScene` = `+0x2F0`（正在退场的屏）
//   过场结束后 `replaceScene(_inScene)`，快门对象被析构 ⇒
//   **挂到 `_runningScene` 上的节点会跟着一起消失**（我们之前"插上了但看不到"就是这个）。
inline constexpr uintptr_t kVtableTransitionShutter = 0x1B18628;
inline constexpr size_t kTransitionInScene = 0x2E8;
inline constexpr size_t kTransitionOutScene = 0x2F0;
// 真屏 vtable（用来确认"过场结束、手上拿到的是真屏"）。
inline constexpr uintptr_t kVtableMainMenuScene = 0x1AEA0B0;
inline constexpr uintptr_t kVtableSongSelectScene = 0x1B2E830;
inline constexpr uintptr_t kVtableGameScene = 0x1AD5C18;

inline constexpr const char *kSettingsButtonName = "settingsButton";
// 取现成字：`ui::Text::setString`（引擎自己用它给 `button1text` 之类设字）。
inline constexpr uintptr_t kTextSetString = 0x16F6E90;

// ---------------------------------------------------------------------------
// ★ 设定对话框（SettingsLayerV2）—— 把练习面板搬进"设定里的新页签"这一轮新增。
//
// 已确认事实（静态反汇编 + 重定位 + 资产交叉扫描，2026-10-05）：
//   · `SettingsLayerV2::create(SettingsDelegate*, bool, bool)` 真入口 = **0x12CDB64**；
//     它先在栈上拼 "Settings"（标题）与 "Done"（按钮字），再调**唯一**内层工厂 0x18E4C2C。
//   · 内层工厂 = `new(0x330)` + memset + ctor + 写 vptr `0x1A59D08` ⇒ 返回一个 **DialogLayer 派生对象**；
//     它**只有 1 个调用者**（就是 create 内的 `bl 0x18e4c2c`）。
//   · `SettingsLayerV2::init(Node* 容器, SettingsDelegate*, bool, bool)` = **0xBDB8A8**，只有一个调用者
//     （create 内 `bl 0xbdb8a8`）。它把 `x1`(容器) 存进 `this+0x300`、`x2` 存进 `this+0x328`，
//     并 NEW 出一个背景 `Sprite(img/white.png)` 存进 `this+0x308`、再 getChildByName("base") 存进 `this+0x318`。
//   · **`SettingsLayerV2` 本身没有 vtable**（442 个已识别 vtable 里没有它）⇒ 不是多态类；
//     运行期不能靠 vptr 认它，只能靠钩 create 拿返回指针。
//   · `assets/layouts/songselect/Settings.csb` 虽然含 3 页签结构（scroll_visual/audio/gameplay +
//     category_label_left/center/right + button_category_left/right），但**本 build 的 .so 里没有它的
//     路径字面量**（172/199 个布局都有，就它没有）⇒ 强证据是**死布局**，现行设定界面是代码构建的。
//   · 活的页签外观贴图在 `assets/img/dialog_v2/`（40 张被 .so 按名引用）。
//
// ⚠️ 为什么这一个钩子是必要的：本轮要求"优先零新增 inline hook"。我复查了模块**已有**的 17 个钩子，
//   没有任何一个在"设定对话框打开期间"还会触发（资产读取类钩子在主菜单/选曲一次性跑完；
//   曲库重载钩子只在重载时触发）⇒ 零钩子路线**拿不到"设定打开了"这个时刻**，也就无法把页面插进去。
//   故新增**唯一 1 个**钩子，且入口序言已核对为安全形态（见下）。
//
// 入口序言安全性核对（`0x12CDB64`）：
//   12cdb64  sub sp, sp, #0xd0        ← ShadowHook backup_len=4 只搬这一条（纯 SP 调整，独立成立）
//   12cdb68  stp x29,x30,[sp,#0x80]   ← 在**原位置**执行，未参与重定位
//   12cdb80  mrs x24, TPIDR_EL0       ← 栈保护读，靠原位置指令，不依赖被搬移的序言
//   函数体直到 `bl` 之前就把 w0..w4 存进了 x19..x22（callee-saved）⇒ 钩子 clobber x0..x7 无害。
//   ★ 与那两个"真机实测必崩"的钩子形态不同：`PauseLayer::init` 是 `stp d9,d8,[sp,#-0x70]!`
//     （SIMD **预索引写**，会改 SP），本函数没有这种指令。
// ⚠️⚠️ **签名偏移 = 下钩地址**（`AddressResolver::ResolveBySignature` 的语义：
//   若 `lib_base + hint` 处的字节等于签名就**直接返回 hint**）⇒ 这里**必须填真入口**，
//   绝不能像 `timer_update_signature_at` 那样填"函数体内某个好认的位置"。
//   我第一次填了 `0x12CDB80`（函数体内 +0x1C，正好是 `mrs x24,TPIDR_EL0` 那段唯一特征），
//   结果钩子被打在**函数体中间**：ShadowHook 的 `backup_len=4` 把 `+0x1C` 那条指令搬走、
//   原地写跳转，函数**自己的栈帧布局**（紧随其后的 `stp x23..x19` 与 `add x29,sp,#0x80`）
//   被打乱 ⇒ 真机表现为 `SIGBUS BUS_ADRALN` / `pc` 与 `lr` 都是垃圾值、
//   backtrace 只有 2~3 帧、`x29=0`。**这正是 `交接文档.md` §9.7 记的"不要 hook 函数体中间"。**
//   ⇒ 现在：hint = 真入口 `0x12CDB64`，签名取**入口起 40 字节**（16 字节在全库有 9 处重复、
//     32 字节仍有 4 处，**40 字节唯一**；这也是 `HookManager` 的签名参数从
//     `std::array<uint8_t,16>` 放宽到 `std::span<const uint8_t>` 的直接原因）。
inline constexpr uintptr_t kSettingsLayerCreateHint = 0x12CDB64;
inline constexpr std::array<uint8_t, 40> kSigSettingsLayerCreate = {
    0xFF, 0x43, 0x03, 0xD1,   // sub  sp, sp, #0xd0        ← 入口第 1 条（纯 SP 调整，独立成立）
    0xFD, 0x7B, 0x08, 0xA9,   // stp  x29, x30, [sp, #0x80]
    0xF9, 0x4B, 0x00, 0xF9,   // str  x25, [sp, #0x90]
    0xF8, 0x5F, 0x0A, 0xA9,   // stp  x24, x23, [sp, #0xa0]
    0xF6, 0x57, 0x0B, 0xA9,   // stp  x22, x21, [sp, #0xb0]
    0xF4, 0x4F, 0x0C, 0xA9,   // stp  x20, x19, [sp, #0xc0]
    0xFD, 0x03, 0x02, 0x91,   // add  x29, sp, #0x80
    0x58, 0xD0, 0x3B, 0xD5,   // mrs  x24, TPIDR_EL0
    0x08, 0x17, 0x40, 0xF9,   // ldr  x8, [x24, #0x28]
    0xF4, 0x03, 0x02, 0x2A,   // mov  w20, w2
};
// 内层工厂（记录用；不 hook）。
inline constexpr uintptr_t kSettingsDialogFactory = 0x18E4C2C;
// `SettingsLayerV2::create` 的**真入口**（自检基准；见上面的长注释）。
// 与 `kSettingsLayerCreateHint` 必须**恒等** —— `SettingsPage::Install` 会硬比一次，
// 不等就拒绝下钩（宁可功能不做，也不要再崩一次）。
inline constexpr uintptr_t kSettingsLayerCreateEntry = 0x12CDB64;

// ★★ 真正用来"插页面"的钩子：`SettingsLayerV2::init(Node* 容器, SettingsDelegate*, bool, bool)`
//   真入口 = **0xBDB8A8**（唯一调用者：`create` 内 `bl 0xbdb8a8`）。
//
// **为什么要改钩 `init` 而不是 `create`**（真机日志实证，2026-10-05 23:05:42）：
//   钩 `create` 拿到了返回指针、vtable 也校验通过，但
//   **`DialogLayer` 派生对象里 `_children`（+0x140）是空的** ——
//   `DumpTree(dialog)` 只遍历到 **1 个节点**、也找不到 `settingsButton`
//   ⇒ `create` 的返回值**不是**一个普通 `Node`（它的内容层不在标准 children 容器里）。
//   而 `init` 的 **x1 就是"内容容器 Node*"**，函数入口第一条存储
//   `str x2,[x0,#0x328]` / `str x1,[x0,#0x300]` 就把它记下来了
//   ⇒ 直接拿 x1，**不需要猜任何结构**。这比"在对话框树里找容器"可靠得多。
//
// 入口序言安全性：`sub sp,sp,#0xe0` + `stp d9,d8,[sp,#0x70]`（**非预索引写**）
//   + 普通 `stp` —— 与那两个崩过的钩子形态不同。
// 签名同样取**入口起 40 字节**（16~36 字节在全库有 2 处重复，40 字节唯一）。
inline constexpr uintptr_t kSettingsLayerInitEntry = 0xBDB8A8;
inline constexpr std::array<uint8_t, 40> kSigSettingsLayerInit = {
    0xFF, 0x83, 0x03, 0xD1,   // sub  sp, sp, #0xe0
    0xE9, 0x23, 0x07, 0x6D,   // stp  d9, d8, [sp, #0x70]   ← 非预索引，安全
    0xFD, 0x7B, 0x08, 0xA9,   // stp  x29, x30, [sp, #0x80]
    0xFB, 0x4B, 0x00, 0xF9,   // str  x27, [sp, #0x90]
    0xFA, 0x67, 0x0A, 0xA9,   // stp  x26, x25, [sp, #0xa0]
    0xF8, 0x5F, 0x0B, 0xA9,   // stp  x24, x23, [sp, #0xb0]
    0xF6, 0x57, 0x0C, 0xA9,   // stp  x22, x21, [sp, #0xc0]
    0xF4, 0x4F, 0x0D, 0xA9,   // stp  x20, x19, [sp, #0xd0]
    0xFD, 0x03, 0x02, 0x91,   // add  x29, sp, #0x80
    0x5A, 0xD0, 0x3B, 0xD5,   // mrs  x26, TPIDR_EL0
};
// `SettingsLayerV2::init` 的真入口已在上面与签名一起定义（`kSettingsLayerInitEntry`）。
// 设定对话框对象（DialogLayer 派生）的 vtable —— 运行期指纹，用来确认"我们拿到的是设定对话框"。
inline constexpr uintptr_t kVtableSettingsDialog = 0x1A59D08;
// SettingsLayerV2 的成员偏移（来自 init 体内写入点）。
inline constexpr size_t kSettingsV2Node = 0x300;      // x1：传进来的容器 Node*
inline constexpr size_t kSettingsV2List = 0x308;      // 这个其实是 ui::ListView（反汇编 + 真机双证）
inline constexpr size_t kSettingsV2Content = 0x310;
// ⚠️ **别把这两个搞混**（我方 2026-10-06 真机踩到）：
//   `+0x300` = `SettingsLayerV2::init` 的 **x1 = 内容容器（普通 `cocos2d::Node`）**
//               （入口第一条就 `str x1,[x0,#0x300]`）⇒ **放自定义节点的正确层级**
//   `+0x310` = `createMainContentBase` 的返回值 = **`ui::PageView`（页容器）**
//               ⇒ 往它里面塞非 `SettingsLayerV2Widget` 会被 `focus` 在切页时崩
inline constexpr size_t kSettingsV2Container = 0x300;
// ★★ 「完成按钮」生产源码的成员偏移（`DialogLayerV2`；`SettingsLayerV2` 继承它
//    ⇒ 这些偏移直接在我方 `self` 上可用）。全部来自 `DialogLayerV2::init`(0x1848280) 逐指令：
//      18483E8 str x0,[x19,#0x2c8]  → 「完成」按钮
//      89B8A4  str x0,[x19,#0x2e8]  → 底部条 Sprite（img/dialog_v2/bottom.png）
//      89B798  str x0,[x19,#0x2f0]  → 内容容器（按钮与文字都 addChild 到它）
inline constexpr size_t kDialogButtonDone = 0x2C8;
// `DialogLayerV2` 的标题 `std::string`（`18482xx` 里存进来的 dialog title）。
// 我方用它**读回**「完成」的原文/或作为定位线索 —— 不硬编码文案。
inline constexpr size_t kDialogTitleString = 0x2A8;
// 「完成」按钮文字 Label 的定位方式：它是 `+0x2F0` 下**与按钮同坐标**的那个 Label
// （引擎 `18486C0-18486DC:` 读按钮 getPosition 再 `label->setPosition(...)`）⇒
// 用"坐标与按钮相等 + 不是按钮自己"来认它，**不猜偏移**。

inline constexpr size_t kDialogBottomBar = 0x2E8;
inline constexpr size_t kDialogContent = 0x2F0;
// 位置公式里的常量：`184848C mov w8,#0x42900000` = 72.0f
inline constexpr float kDoneButtonYOffset = 72.0F;
// `1848674 bl 0xA7F694(label, 1, *(int*)(label+0x414))` —— 语义未定名，
// 但引擎对每个标题 Label 都调；我方照抄（传"保持原样"，即读回 label+0x414）。
inline constexpr uintptr_t kLabelPostSetup = 0xA7F694;
inline constexpr size_t kLabelFontSizeField = 0x414;   // 普通 Node 容器（挂自定义节点用这个）
   // ★ createMainContentBase(...) 的返回值
                                                      //   = 引擎自己的"内置内容节点"（真机节点树里
                                                      //   是 vptr=+0x1aa3518 pos=(0,-38) size=(838x382)
                                                      //   那个）。我方页面**照抄它的 position /
                                                      //   anchor / contentSize**，位置就不会错 ——
                                                      //   这是"不猜坐标"的关键。
inline constexpr size_t kSettingsV2LeftArrow = 0x318;  // 左箭头隐形 ui::Button
inline constexpr size_t kSettingsV2RightArrow = 0x320; // 右箭头隐形 ui::Button
inline constexpr size_t kSettingsV2Delegate = 0x328;   // x2：SettingsDelegate*

// Runtime patch and hook signatures.
inline constexpr uint32_t kNopInstruction = 0xD503201F;
inline constexpr uint32_t kExpectedDigestSizeGuard = 0x540013A1;
inline constexpr uint32_t kExpectedDigestCompareGuard = 0x350012C0;

// IDA sub_E6F768 (7.0.0c): `return play->flags_0x110 & 1`. The retired
// April-Fools dynamix_conflict chart is the only setter of that byte, so
// timing/scenecontrol commands parsed from every other chart stay dormant
// (static lane geometry, no camera/track scheduling) in ~10 consumers,
// including play setup, touch->lane mapping and tap judgement. Swapping the
// getter for an always-true return arms those effects; with empty transform
// schedules the consumers reduce to vanilla behavior, so official charts are
// unaffected. Same gate family as the 4.x +0x108/264 fix documented by the
// custom-chart community.
inline constexpr std::array<uint8_t, 8> kExpectedScenecontrolGateGetter = {
    0x00, 0x40, 0x44, 0x39,  // LDRB W0, [X0, #0x110]
    0xC0, 0x03, 0x5F, 0xD6,  // RET
};
inline constexpr std::array<uint8_t, 8> kScenecontrolGateAlwaysTrue = {
    0x20, 0x00, 0x80, 0x52,  // MOV W0, #1
    0xC0, 0x03, 0x5F, 0xD6,  // RET
};
static_assert(kExpectedScenecontrolGateGetter.size() == kScenecontrolGateAlwaysTrue.size());

inline constexpr std::array<uint8_t, 16> kSigSonglistDifficultyFilter = {
    0xFF, 0x83, 0x03, 0xD1, 0xFD, 0x7B, 0x08, 0xA9,
    0xFC, 0x6F, 0x09, 0xA9, 0xFA, 0x67, 0x0A, 0xA9,
};

inline constexpr std::array<uint8_t, 16> kSigDifficultyAvailability = {
    0xFF, 0x83, 0x01, 0xD1, 0xFD, 0x7B, 0x02, 0xA9,
    0xF8, 0x5F, 0x03, 0xA9, 0xF6, 0x57, 0x04, 0xA9,
};

inline constexpr std::array<uint8_t, 16> kSigSongUnlockMaskCheck = {
    0xFF, 0xC3, 0x01, 0xD1, 0xFD, 0x7B, 0x04, 0xA9,
    0xF6, 0x57, 0x05, 0xA9, 0xF4, 0x4F, 0x06, 0xA9,
};

// IDA: sub_B87620 / sub_C987A8 treat a 1 from sub_121E9FC as "remote
// download present". Beyond (class 3) then selects img/download.png.
inline constexpr std::array<uint8_t, 16> kSigContentAvailability = {
    0xFD, 0x7B, 0xBD, 0xA9, 0xF6, 0x57, 0x01, 0xA9,
    0xF4, 0x4F, 0x02, 0xA9, 0xFD, 0x03, 0x00, 0x91,
};

// IDA: sub_C987A8. loc_C9940C (Download song?) if avail==1 and
// (difficulty==3 or song+0x1C0). song+0x1C0 also switches preview BGM
// to dl_{id}/base.ogg, so custom songs only raise it for this call.
inline constexpr std::array<uint8_t, 16> kSigPlayLauncher = {
    0xFD, 0x7B, 0xBA, 0xA9, 0xFC, 0x6F, 0x01, 0xA9,
    0xFA, 0x67, 0x02, 0xA9, 0xF8, 0x5F, 0x03, 0xA9,
};

// IDA: sub_A74680. PST/PRS/FTR build songs/{id}/{n}.aff; Beyond (class 3)
// or song+0x1C0 builds writablePath + {id}_{n} (a download pack, not AAsset).
inline constexpr std::array<uint8_t, 16> kSigChartPath = {
    0xFF, 0x83, 0x03, 0xD1, 0xFD, 0x7B, 0x0B, 0xA9,
    0xF6, 0x57, 0x0C, 0xA9, 0xF4, 0x4F, 0x0D, 0xA9,
};

inline constexpr std::array<uint8_t, 16> kSigFindSongById = {
    0xFD, 0x7B, 0xBE, 0xA9, 0xF3, 0x0B, 0x00, 0xF9,
    0xFD, 0x03, 0x00, 0x91, 0xF3, 0x03, 0x00, 0xAA,
};

inline constexpr std::array<uint8_t, 16> kSigFmodLoadBgm = {
    0xFF, 0x03, 0x04, 0xD1, 0xFD, 0x7B, 0x0A, 0xA9,
    0xFC, 0x6F, 0x0B, 0xA9, 0xFA, 0x67, 0x0C, 0xA9,
};

// B1：曲库装载器入口（`songs/songlist` → `songs/packlist` → `songs/unlocks`
// 三次读取都在它体内完成，并调用解析器 `songlist_parser`）。
//
// 定位证据（2026-10-04，llvm-objdump 原始反汇编 + .eh_frame FDE 表，两条独立证据）：
//   · 唯一的两处调用点是 `bl` 0x11F1110 与 `bl` 0x121796C；
//     后者就在 `CustomChartsOffsets::asset_bundle_loader` 里，并且把
//     `(*(0x1B595C0))+0x50` 取出来当 `this` 传进来 ⇒ 这是引擎自己在启动时
//     调用的那条路径（"读一次就再也不读"的那个）。
//   · .eh_frame FDE 起于 0x1057FAC 本身（1340 字节），即它是真函数入口；
//     0x1057FB0 只是个 +4 偏移（上一轮文档里的地址就是这个错值）。
// 本签名就是它的前 16 字节，`ResolveAddress` 会逐字节校验。
inline constexpr std::array<uint8_t, 16> kSigSonglistReload = {
    0xFF, 0x43, 0x06, 0xD1, 0xFD, 0x7B, 0x13, 0xA9,
    0xFC, 0x6F, 0x14, 0xA9, 0xFA, 0x67, 0x15, 0xA9,
};

// 装载器 `this` 的"已加载"守卫字节：体内最早的判断是
//   `ldrb w8, [x0, #0x20]` / `cbz w8, <继续装载>` / `mov w19, #-1` / `b <收尾>`
// ⇒ 该字节非 0 时它**立即返回 -1、什么都不做**；为 0 才真正装载。
// 所以"重新装载" = 先把它清零再调一次这个函数（模块侧只做这一件事，不碰其它字段）。
inline constexpr size_t kSonglistReloadLoadedFlagOffset = 0x20;
// 钩子侧用来识别"这一字节看起来确实是个已加载标志"的白名单值。
// 5.x/6.x 的同一函数（0x165A204 / 0xD27880 等）也是同一形态，但本模块只在
// 明确给出 reload 偏移的 profile 上装这个钩子。
inline constexpr uint8_t kSonglistReloadLoadedFlagSentinel = 0x1D;

inline constexpr const char *kFmodProviderLibrary = "libfmodProvider.so";
inline constexpr const char *kFmodLoadBgmSymbol =
    "_ZN24AudioProviderFMODAndroid7loadBGMEPKci";

// B3 · 运行时倍率：`Timer::update(Timer*)` 的定位签名。
//
// 为什么钩这个函数（见 计划B3-运行时练习模式.md §7.1）：游戏内时间
// `t = Timer.msA(+0x20) − Timer.msB(+0x28)`，而这是**每帧唯一**刷新它的地方
// （全库 `bl` 到它只有 4 处，且都不在 vtable 里）。在它的**后置**位置把 msB 改成
// `msA − 缩放时间`，即可一次性改变全库 ≥13 个读取点看到的 t。
// 不能改"累加点"（那是非活分支），也不能改读取点（是内联副本）。
//
// ⚠️ **签名取的是函数体内 0xD6FA70 起的 16 字节，不是函数入口**（入口前 16 字节是
// 通用序言 `stp x29,x30,[sp,#-0x30]! / str / stp / mov x29,sp`，全库命中 50 处，无法定位）。
// 从 `0xD6FA70` 起含"读 [x0,#0x2d]（is-audio-timer）"那段特征 ⇒ **全库唯一命中 1 处**。
// `HookManager` 的语义正是"签名在 `lib_base + hint_offset` 处比对、钩子打在
// `lib_base + timer_update` 上"，所以两者配套：hint 用 `timer_update`，
// 而 hint 必须写成**签名所在的那个偏移**。
inline constexpr std::array<uint8_t, 16> kSigTimerUpdate = {
    0xFD, 0x03, 0x00, 0x91, 0x08, 0xB4, 0x40, 0x39,
    0xF3, 0x03, 0x00, 0xAA, 0x28, 0x02, 0x00, 0x34,
};

} // namespace arc_helper::cfg::custom_charts
