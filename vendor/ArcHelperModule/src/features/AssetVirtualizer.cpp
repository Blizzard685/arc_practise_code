#include "features/AssetVirtualizer.hpp"

#include "features/B3Dialog.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <new>
#include <limits>
#include <list>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include <android/asset_manager.h>
#include <sys/mman.h>
#include <jni.h>
#include <nlohmann/json.hpp>

#include "config/CustomChartConfig.h"
#include "config/ModuleConfig.h"
#include "config/PartnerConfig.h"
#include "features/Autoplay.hpp"
#include "features/B1Proof.hpp"
#include "features/CustomCharts.hpp"
#include "features/CustomPartners.hpp"
#include "features/LoadingVeil.hpp"
#include "manager/CustomChartManager.hpp"
#include "manager/custom_chart/CustomChartPacks.hpp"
#include "manager/GameManager.hpp"
#include "manager/HookManager.hpp"
#include "manager/custom_chart/CustomChartGameplaySession.hpp"
#include <lsplt.hpp>
#include "utils/Log.h"
#include "utils/MemoryUtils.hpp"
#include "utils/PackTileImage.hpp"

namespace arc_helper {
namespace {

using Json = nlohmann::json;

struct VirtualAsset {
    std::shared_ptr<std::vector<uint8_t>> data;
    size_t position = 0;
    std::string logical_path;
};

struct VirtualDirectory {
    std::vector<std::string> entries;
    size_t position = 0;
};

std::mutex g_assets_mutex;
std::unordered_map<AAsset *, VirtualAsset> g_assets;
std::unordered_map<AAsset *, std::string> g_asset_paths;
std::unordered_map<AAssetDir *, std::unique_ptr<VirtualDirectory>> g_directories;
uintptr_t g_lib_base = 0;
cfg::CustomChartsOffsets g_offsets{};
mem::PatchTransaction g_songlist_patch_transaction;
mem::PatchTransaction g_scenecontrol_patch_transaction;

// The merged songlist is rebuilt by parsing the official songlist, appending the
// imported songs and re-serialising the whole document. With a large import that
// is tens of milliseconds of work on the calling thread, and the game opens this
// asset repeatedly -- including from the main thread during startup, where the
// repeated cost is enough to trip the system's ANR watchdog. The official bytes
// are immutable for the process lifetime and the import set only changes on a
// restart, so the result is cached and the cache is reset whenever a fresh
// virtualizer install begins.
std::mutex g_songlist_cache_mutex;
std::shared_ptr<std::vector<uint8_t>> g_songlist_cache;

// Small LRU for custom-chart files (jackets, audio, charts).
//
// Every open used to hit the file system, and the whole import lives under
// Android/data on FUSE, where each read is comparatively expensive. Switching
// scenes makes the game re-open the jackets of the songs it is about to show,
// so without a cache the same few MB are read over and over on the main thread.
//
// 实测（计划 A5，2026-10-01）：567 首自制曲、每张曲绘 100~500 KB，
// 原来 48 MB 的预算只装得下约 150 个文件 ⇒ 每次切界面（主菜单/选曲）都要在
// FUSE 上重读几百个文件，单个 35~60 ms ⇒ 需求方反馈"切界面卡"。
// 现在：① 预算提到 128 MB；② 单文件超过 1 MB 的不进缓存（音频 3~4 MB，
// 只在开局读一次，塞进来只会把曲绘挤出去）；③ 逐条 "Mapped" 日志改成汇总。
constexpr size_t kFileCacheBudgetBytes = 128ull * 1024 * 1024;
constexpr size_t kFileCacheMaxEntryBytes = 1ull * 1024 * 1024;

struct FileCache {
    std::mutex mutex;
    std::list<std::string> order;   // most recently used first
    std::unordered_map<std::string, std::pair<std::shared_ptr<std::vector<uint8_t>>,
                                              std::list<std::string>::iterator>> entries;
    size_t bytes = 0;
};

FileCache g_file_cache;

std::shared_ptr<std::vector<uint8_t>> FileCacheGet(const std::string &path) {
    std::scoped_lock lock(g_file_cache.mutex);
    const auto it = g_file_cache.entries.find(path);
    if (it == g_file_cache.entries.end()) return {};
    g_file_cache.order.splice(g_file_cache.order.begin(), g_file_cache.order, it->second.second);
    return it->second.first;
}

void FileCachePut(const std::string &path, std::shared_ptr<std::vector<uint8_t>> data) {
    if (!data || data->size() > kFileCacheMaxEntryBytes) return;
    std::scoped_lock lock(g_file_cache.mutex);
    if (g_file_cache.entries.contains(path)) return;
    g_file_cache.order.push_front(path);
    g_file_cache.entries.emplace(path, std::make_pair(data, g_file_cache.order.begin()));
    g_file_cache.bytes += data->size();
    while (g_file_cache.bytes > kFileCacheBudgetBytes && !g_file_cache.order.empty()) {
        const std::string victim = g_file_cache.order.back();
        g_file_cache.order.pop_back();
        const auto it = g_file_cache.entries.find(victim);
        if (it == g_file_cache.entries.end()) continue;
        g_file_cache.bytes -= it->second.first->size();
        g_file_cache.entries.erase(it);
    }
}

using OpenFn = AAsset *(*)(AAssetManager *, const char *, int);
using OpenDirFn = AAssetDir *(*)(AAssetManager *, const char *);
using NextFileNameFn = const char *(*)(AAssetDir *);
using CloseDirFn = void (*)(AAssetDir *);
using ReadFn = int (*)(AAsset *, void *, size_t);
using LengthFn = off_t (*)(AAsset *);
using CloseFn = void (*)(AAsset *);
using FindSongByIdFn = uintptr_t (*)(uintptr_t, const std::string *);

OpenFn g_open_original = nullptr;
OpenDirFn g_open_dir_original = nullptr;
NextFileNameFn g_next_file_name_original = nullptr;
CloseDirFn g_close_dir_original = nullptr;
ReadFn g_read_original = nullptr;
LengthFn g_length_original = nullptr;
CloseFn g_close_original = nullptr;
FindSongByIdFn g_find_song_by_id = nullptr;

// The two songlist digest guards are the only profile targets a repackaged host
// is known to have already neutralised: some host builds ship with both
// failure branches pre-patched to NOP. That is precisely the state this module
// wants, so treat it as satisfied instead of refusing to install. Every other
// target below is still validated strictly against its expected bytes.
bool IsDigestGuardSatisfied(uintptr_t address, uint32_t expected_word) {
    if (!mem::ProcMaps::IsReadable(address, sizeof(uint32_t))) return false;
    const uint32_t current = mem::Read<uint32_t>(address);
    return current == expected_word || current == cfg::custom_charts::kNopInstruction;
}

bool ValidateInstallTargets() {
    if (!g_offsets.songlist_asset_loader_caller || !g_offsets.songlist_digest_size_guard ||
        !g_offsets.songlist_digest_compare_guard || !g_offsets.songlist_difficulty_filter ||
        !g_offsets.difficulty_availability ||
        !g_offsets.song_unlock_mask_check ||
        !g_offsets.content_availability ||
        !g_offsets.play_launcher ||
        !g_offsets.chart_path ||
        !g_offsets.song_registry_global || !g_offsets.find_song_by_id) {
        ARC_LOGE("Incomplete custom-chart profile");
        return false;
    }

    const uintptr_t loader_call = g_lib_base + g_offsets.songlist_asset_loader_caller - sizeof(uint32_t);
    const uintptr_t size_guard = g_lib_base + g_offsets.songlist_digest_size_guard;
    const uintptr_t compare_guard = g_lib_base + g_offsets.songlist_digest_compare_guard;
    if (!g_offsets.expected_songlist_loader_call ||
        !mem::ProcMaps::IsReadable(loader_call, sizeof(uint32_t)) ||
        !mem::ProcMaps::IsReadable(size_guard, sizeof(uint32_t)) ||
        !mem::ProcMaps::IsReadable(compare_guard, sizeof(uint32_t)) ||
        mem::Read<uint32_t>(loader_call) != g_offsets.expected_songlist_loader_call ||
        !IsDigestGuardSatisfied(size_guard, cfg::custom_charts::kExpectedDigestSizeGuard) ||
        !IsDigestGuardSatisfied(compare_guard, cfg::custom_charts::kExpectedDigestCompareGuard)) {
        ARC_LOGE("Install target signature mismatch");
        return false;
    }
    return true;
}

std::shared_ptr<std::vector<uint8_t>> ReadFile(const std::string &path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return {};
    const auto size = file.tellg();
    if (size < 0 || static_cast<uint64_t>(size) > cfg::custom_charts::kMaxVirtualAssetBytes) return {};
    auto data = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(size));
    file.seekg(0);
    if (!data->empty() && !file.read(reinterpret_cast<char *>(data->data()), data->size())) return {};
    return data;
}

std::shared_ptr<std::vector<uint8_t>> ReadFileCached(const std::string &path) {
    if (auto hit = FileCacheGet(path)) return hit;
    auto bytes = ReadFile(path);
    if (bytes) FileCachePut(path, bytes);
    return bytes;
}

std::shared_ptr<std::vector<uint8_t>> ReadOfficialAsset(AAsset *asset) {
    if (!asset || !g_length_original || !g_read_original) return {};
    const off_t length = g_length_original(asset);
    if (length <= 0 || static_cast<uint64_t>(length) > cfg::custom_charts::kMaxOfficialAssetBytes) return {};
    auto data = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(length));
    size_t done = 0;
    while (done < data->size()) {
        const int count = g_read_original(asset, data->data() + done, data->size() - done);
        if (count <= 0) return {};
        done += static_cast<size_t>(count);
    }
    return data;
}

// 把一条**已经被我们读过的**官方资产"原样交回"引擎的唯一正确写法。
//
// `ReadOfficialAsset` 是用**原** `AAsset_read` 一路读到 EOF 的（失败时也可能读到一半），
// 句柄内部的读位置已经走完 ⇒ 直接 `return asset` 会让引擎下一次读出 **0 字节**，
// 于是"原样交回"变成"交回一个空文件"。所以必须先 close 再 open，拿一条位置归零的新句柄。
// 曲库分支里 merge 失败那条路（`OpenHook`）早就是这个写法；本函数只是把同一个动作
// 收到一处，别再各抄一遍、各漏一遍。
AAsset *ServeOfficialAssetFresh(AAssetManager *manager, AAsset *asset,
                                const char *filename, int mode) {
    if (asset && g_close_original && g_open_original) {
        g_close_original(asset);
        return g_open_original(manager, filename, mode);
    }
    return asset;
}

bool IsParserCaller(uintptr_t return_address) {
    if (!g_lib_base || !g_offsets.songlist_asset_loader_caller || return_address < g_lib_base) return false;
    const uintptr_t offset = return_address - g_lib_base;
    // 6.16.2c has two songlist open callers. 0xB5E244 only probes existence;
    // 0x142CFB0 is the caller that obtains length and reads the bytes.
    return offset == g_offsets.songlist_asset_loader_caller;
}

// ---------------------------------------------------------------- B1：解析器探针
//
// 启动链实证（模块日志"B1 定位"的 fp 链，可复核）：
//   0x1636CD8 → 0x928590 → 0x11A7430 → 0xCCE050（解析器） → 0x105EEF4（读资产）
// 解析器是 profile 里的 `songlist_parser`（入口地址无误）。要"重新解析一次曲库"，
// 最稳的办法不是猜它的 ABI，而是**抄下引擎启动时自己传的那组参数**，之后原样再调一次。
using SonglistParserFn = uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
constexpr size_t kParserArgCount = 4;
std::atomic<bool> g_parser_args_ready{false};
uintptr_t g_parser_args[kParserArgCount] = {0, 0, 0, 0};

uintptr_t SonglistParserHook(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    if (!g_parser_args_ready.load(std::memory_order_acquire)) {
        const uintptr_t args[kParserArgCount] = {a0, a1, a2, a3};
        for (size_t i = 0; i < kParserArgCount; ++i) g_parser_args[i] = args[i];
        g_parser_args_ready.store(true, std::memory_order_release);
        ARC_LOGI("B1：曲库解析器被引擎调用，参数已记下 (x0=%p x1=%p x2=%p x3=%p)",
                 reinterpret_cast<void *>(a0), reinterpret_cast<void *>(a1),
                 reinterpret_cast<void *>(a2), reinterpret_cast<void *>(a3));
    }
    // ⚠️ **不要在这里调 `B3Dialog::OnUiTick()`**（2026-10-05 真机崩溃的教训）：
    // 曲库解析器 `songlist_parser` 跑在**后台工作线程**（tombstone 显示 `Thread-14`），
    // 而 cocos 的 UI（`ui::Text::create` / `addChild`）**只能在 GL 线程碰**
    // ⇒ 从这里插 UI 会直接 SIGSEGV（`fault addr` 是个 ASCII 垃圾指针，
    // `#00 pc 0x…654d2d6f78` = "xo-Mdei"）。
    // 所以 UI 触发点放在**确定在 GL 线程**的钩子里（`songlist_difficulty_filter`，
    // 它由渲染线程建曲目列表时调用）。下面这行留作对照说明，不要启用。
    // B3Dialog::Instance().OnUiTick();

    return CALL_ORIG(SonglistParserHook, a0, a1, a2, a3);
}

// 用引擎自己示范过的参数再解析一次曲库（生成新谱之后调用）。
bool RequestEngineSonglistReparse(const char *why) {
    if (!g_offsets.songlist_parser) return false;
    if (!g_parser_args_ready.load(std::memory_order_acquire)) {
        ARC_LOGW("B1 重解析：还没见过引擎调用解析器，无法重放参数（%s）", why);
        return false;
    }
    void *orig = HookManager::GetOriginalForHook(
        reinterpret_cast<void *>(SonglistParserHook));
    if (!orig) {
        ARC_LOGW("B1 重解析：拿不到解析器原函数指针（%s）", why);
        return false;
    }
    const uintptr_t *args = g_parser_args;
    const uintptr_t result = reinterpret_cast<SonglistParserFn>(orig)(
        args[0], args[1], args[2], args[3]);
    ARC_LOGI("B1 重解析：用引擎的参数再解析一次曲库（%s）→ 返回 0x%zx",
             why, static_cast<size_t>(result));
    B1Proof::Instance().NoteEngineReparse(args, result);
    return true;
}


//
// 问题（B1）：引擎只在**启动时**把 `songs/songlist` 解析进内存，之后不再读资产。
// 所以"面板生成完 → 不重启"时，新谱虽然已写进合并后的 songlist（模块侧热重载成功、
// 也已经在引擎注册表里），但选曲界面的曲目数据集仍是启动时那一份 —— 实测往
// `难度筛选` 钩子返回的列表里追加条目（成功追加 109 首）也不会让 UI 画出新曲。
//
// 解法（本轮实证后的两条路，按优先级）：
//   ① **重放解析器**（在用）：钩住 `songlist_parser`（`0xCCE050`，启动链实证），
//      抄下引擎自己传进来的那组参数；面板生成后原样再调一次 ⇒ 引擎用自己的代码、
//      自己的参数把合并后的曲库重新解析一遍。不猜 ABI、不猜结构布局。
//   ② 装载器清零守卫（备用，本文档保留分析）：`0x1057FAC` 体内
//      `ldrb w8,[x0,#0x20]` 非 0 就立即返回 -1 ⇒ 清零后再调一次可让它重装载。
//      ⚠️ 实测**引擎在整个启动过程里从不调用它**，所以这条路的触发时机未知；
//      本模块仍钩着它，只为在它被调用时留一条日志（确认它到底在什么场景下跑）。
//
// 红线：只改引擎自己的状态、不改代码；任何检查不过就什么都不做并如实记日志（C3）。
std::atomic<uintptr_t> g_reload_context{0};

uintptr_t SonglistReloadHook(uintptr_t context) {
    // 第一次被调用时把引擎的曲库对象记下来（如果它真的被调用的话）。
    // 只记一次，避免刷日志。
    uintptr_t expected = 0;
    if (g_reload_context.compare_exchange_strong(expected, context, std::memory_order_acq_rel)) {
        ARC_LOGI("B1：曲库装载器 0x%zx 被引擎调用，this=%p",
                 static_cast<size_t>(g_offsets.songlist_reload),
                 reinterpret_cast<void *>(context));
    }
    return CALL_ORIG(SonglistReloadHook, context);
}


bool PatchSonglistDigestGuards() {
    const uintptr_t size_guard = g_lib_base + g_offsets.songlist_digest_size_guard;
    const uintptr_t compare_guard = g_lib_base + g_offsets.songlist_digest_compare_guard;
    if (!g_offsets.songlist_digest_size_guard || !g_offsets.songlist_digest_compare_guard ||
        !mem::ProcMaps::IsReadable(size_guard, sizeof(uint32_t)) ||
        !mem::ProcMaps::IsReadable(compare_guard, sizeof(uint32_t))) {
        ARC_LOGE("Songlist digest guard signature mismatch");
        return false;
    }
    const auto current_size = mem::Read<uint32_t>(size_guard);
    const auto current_compare = mem::Read<uint32_t>(compare_guard);

    // A repackaged host may already ship both guards as NOP. Both are then
    // already in the state this module wants, so record them as patched and
    // skip the write rather than failing the transaction.
    if (current_size == cfg::custom_charts::kNopInstruction &&
        current_compare == cfg::custom_charts::kNopInstruction) {
        ARC_LOGI("Songlist digest guards already NOP; nothing to patch");
        return true;
    }

    if (current_size != cfg::custom_charts::kExpectedDigestSizeGuard ||
        current_compare != cfg::custom_charts::kExpectedDigestCompareGuard) {
        ARC_LOGE("Songlist digest guard signature mismatch");
        return false;
    }

    std::array<std::byte, sizeof(uint32_t)> expected_size{};
    std::array<std::byte, sizeof(uint32_t)> expected_compare{};
    std::array<std::byte, sizeof(uint32_t)> nop{};
    std::memcpy(expected_size.data(),
                &cfg::custom_charts::kExpectedDigestSizeGuard,
                expected_size.size());
    std::memcpy(expected_compare.data(),
                &cfg::custom_charts::kExpectedDigestCompareGuard,
                expected_compare.size());
    std::memcpy(nop.data(), &cfg::custom_charts::kNopInstruction, nop.size());
    const std::array<mem::PatchDescriptor, 2> patches = {{
        {size_guard,
         std::span<const std::byte>(expected_size),
         std::span<const std::byte>(nop)},
        {compare_guard,
         std::span<const std::byte>(expected_compare),
         std::span<const std::byte>(nop)},
    }};
    if (!g_songlist_patch_transaction.Apply(patches)) {
        if (g_songlist_patch_transaction.IsDegraded() &&
            !g_songlist_patch_transaction.Rollback()) {
            ARC_LOGE("Degraded digest rollback failed");
        }
        ARC_LOGE("Digest guard transaction failed");
        return false;
    }
    ARC_LOGI("Songlist digest guards patched");
    return true;
}

bool RestoreSonglistDigestGuards() {
    if (g_songlist_patch_transaction.State() == mem::PatchState::Ready ||
        g_songlist_patch_transaction.State() == mem::PatchState::RolledBack) {
        return true;
    }
    const bool restored = g_songlist_patch_transaction.Rollback().has_value();
    ARC_LOGI("Songlist digest rollback %s",
             restored ? "OK" : "FAILED");
    return restored;
}

// Forces the play-context "dynamic event chart" flag getter to return true so
// scenecontrol/timing commands drive camera/track effects for imported charts
// (see kExpectedScenecontrolGateGetter). Best-effort: a failure only leaves the
// effects dormant; older profiles without the offset skip the patch entirely.
bool PatchScenecontrolGate() {
    if (!g_offsets.scenecontrol_gate_getter) {
        ARC_LOGI("No scenecontrol gate offset for this profile");
        return true;
    }
    const uintptr_t getter = g_lib_base + g_offsets.scenecontrol_gate_getter;
    constexpr size_t kGateBytes = cfg::custom_charts::kExpectedScenecontrolGateGetter.size();
    if (!mem::ProcMaps::IsReadable(getter, kGateBytes)) {
        ARC_LOGE("Scenecontrol gate not readable at %p", reinterpret_cast<void *>(getter));
        return false;
    }
    std::array<std::byte, kGateBytes> expected{};
    std::array<std::byte, kGateBytes> replacement{};
    std::memcpy(expected.data(),
                cfg::custom_charts::kExpectedScenecontrolGateGetter.data(),
                expected.size());
    std::memcpy(replacement.data(),
                cfg::custom_charts::kScenecontrolGateAlwaysTrue.data(),
                replacement.size());
    const std::array<mem::PatchDescriptor, 1> patches = {{
        {getter,
         std::span<const std::byte>(expected),
         std::span<const std::byte>(replacement)},
    }};
    if (!g_scenecontrol_patch_transaction.Apply(patches)) {
        if (g_scenecontrol_patch_transaction.IsDegraded() &&
            !g_scenecontrol_patch_transaction.Rollback()) {
            ARC_LOGE("Degraded scenecontrol rollback failed");
        }
        ARC_LOGE("Scenecontrol gate transaction failed");
        return false;
    }
    ARC_LOGI("Scenecontrol gate patched");
    return true;
}

bool RestoreScenecontrolGate() {
    if (g_scenecontrol_patch_transaction.State() == mem::PatchState::Ready ||
        g_scenecontrol_patch_transaction.State() == mem::PatchState::RolledBack) {
        return true;
    }
    const bool restored = g_scenecontrol_patch_transaction.Rollback().has_value();
    ARC_LOGI("Scenecontrol gate rollback %s",
             restored ? "OK" : "FAILED");
    return restored;
}

bool RestoreAssetHooks(dev_t dev, ino_t inode) {
    bool queued = false;
    bool registered = true;
    const auto restore = [&](const char *symbol, auto original) {
        if (!original) return;
        queued = true;
        registered = lsplt::RegisterHook(dev, inode, symbol, reinterpret_cast<void *>(original), nullptr) &&
                     registered;
    };
    restore("AAssetManager_open", g_open_original);
    restore("AAssetManager_openDir", g_open_dir_original);
    restore("AAssetDir_getNextFileName", g_next_file_name_original);
    restore("AAssetDir_close", g_close_dir_original);
    restore("AAsset_read", g_read_original);
    restore("AAsset_getLength", g_length_original);
    restore("AAsset_close", g_close_original);
    const bool committed = !queued || lsplt::CommitHook();
    const bool restored = registered && committed;
    ARC_LOGI("PLT rollback %s", restored ? "OK" : "FAILED");
    return restored;
}

struct RuntimeSongDifficultyPair {
    uintptr_t song = 0;
    uint32_t difficulty = 0;
    uint32_t padding = 0;
};

struct RuntimeSongDifficultyList {
    RuntimeSongDifficultyPair *begin = nullptr;
    RuntimeSongDifficultyPair *end = nullptr;
    RuntimeSongDifficultyPair *capacity = nullptr;
};

static_assert(sizeof(RuntimeSongDifficultyPair) == 16);
static_assert(sizeof(RuntimeSongDifficultyList) == 24);

bool IsValidRuntimeList(const RuntimeSongDifficultyList &list) {
    const uintptr_t begin = reinterpret_cast<uintptr_t>(list.begin);
    const uintptr_t end = reinterpret_cast<uintptr_t>(list.end);
    const uintptr_t capacity = reinterpret_cast<uintptr_t>(list.capacity);
    if (!begin) return !end && !capacity;
    if (end < begin || capacity < end) return false;
    if ((end - begin) % sizeof(RuntimeSongDifficultyPair) != 0 ||
        (capacity - begin) % sizeof(RuntimeSongDifficultyPair) != 0) {
        return false;
    }
    const size_t count = static_cast<size_t>((end - begin) / sizeof(RuntimeSongDifficultyPair));
    const size_t capacity_count = static_cast<size_t>((capacity - begin) /
                                                       sizeof(RuntimeSongDifficultyPair));
    return count <= cfg::custom_charts::kMaxRuntimeDifficultyPairs &&
           capacity_count <= cfg::custom_charts::kMaxRuntimeDifficultyPairs * 2 &&
           (count == 0 || mem::ProcMaps::IsReadable(begin, count * sizeof(RuntimeSongDifficultyPair)));
}

bool ReadSongId(uintptr_t song, std::string_view &out) {
    if (!song || !mem::ProcMaps::IsReadable(song, 24)) return false;
    const auto *raw = reinterpret_cast<const uint8_t *>(song);
    const char *data = nullptr;
    size_t size = 0;
    if ((raw[0] & 1) == 0) {
        size = raw[0] >> 1;
        data = reinterpret_cast<const char *>(raw + 1);
    } else {
        std::memcpy(&size, raw + 8, sizeof(size));
        std::memcpy(&data, raw + 16, sizeof(data));
        if (!data || size == 0 ||
            !mem::ProcMaps::IsReadable(reinterpret_cast<uintptr_t>(data), size)) {
            return false;
        }
    }
    if (size == 0 || size > cfg::custom_charts::kMaxSanitizedIdLength) return false;
    out = std::string_view(data, size);
    return true;
}

bool IsCustomRuntimeSong(uintptr_t song) {
    std::string_view id;
    return ReadSongId(song, id) && CustomChartManager::Instance().ContainsSongId(id);
}

// ---------------------------------------------------------------- song id 解析器
//
// ★★ 根因修法（2026-10-14 真机铁证）：**从资产路径推出来的 id 不能直接当真**。
//
// 症状：真机日志出现
//   `20:18:04.114 SET：光标 = pack / ?2（官方没有这一档） / 定数 0 / 物量 0 / 全长 60000 ms`
// `pack` 不是任何一首歌，而是**曲包瓦片**路径
// `songs/pack/1080/select_generated.png` 的第一段 —— 被 `RememberSelectedSong`
// 当成"用户选中了这首歌"，于是把面板的"当前选中"覆盖掉了。
//
// 旧判据（`openAsset` 里那段"官谱资产 ⇒ 记下当前选中"）是"路径以 `songs/` 开头 +
// 后缀是图片"，它**只排除了格式，没排除目录语义**，所以 `songs/pack/...`、以及以后任何
// `songs/<非歌曲目录>/...` 都会再次踩同一个坑（`songs/ah_<自制曲>/...` 同理）。
//   ⇒ 这里改成**语义校验**：id 必须能在**官方曲库或本模块导入的曲目**里查到才算数。
//
// 官方曲库来源：本模块在 `openAsset` 里已经会读同一份资产（`songs/songlist`），
// 这里只是把它的 id 集合缓存一次。
//
// ⚠️ 取 `AAssetManager*` 的办法：本文件里唯一能拿到它的地方是 `OpenHook`。所以
//    **第一次资产打开时把 manager 记下来**，之后懒加载一次 id 集合。
//    没拿到 manager 之前，`IsKnownSongId` 走**保守回退**（见函数实现），
//    不会把"曲包瓦片"重新放进来。
std::mutex g_asset_manager_mutex;
AAssetManager *g_asset_manager = nullptr;
std::once_flag g_official_ids_once;
std::shared_ptr<std::unordered_set<std::string>> g_official_ids;

void RememberAssetManager(AAssetManager *manager) {
    if (!manager) return;
    std::scoped_lock lock(g_asset_manager_mutex);
    if (!g_asset_manager) g_asset_manager = manager;
}

void LoadOfficialIds() {
    AAssetManager *manager = nullptr;
    {
        std::scoped_lock lock(g_asset_manager_mutex);
        manager = g_asset_manager;
    }
    if (!manager || !g_open_original || !g_close_original) {
        ARC_LOGW("song id 解析器：还没有 AAssetManager（回退到保守判据）");
        return;
    }
    AAsset *asset = g_open_original(manager, cfg::custom_charts::kSonglistAssetPath.data(),
                                    AASSET_MODE_BUFFER);
    if (!asset) {
        ARC_LOGW("song id 解析器：打不开官方 %s", cfg::custom_charts::kSonglistAssetPath.data());
        return;
    }
    const auto bytes = ReadOfficialAsset(asset);
    g_close_original(asset);
    if (!bytes) {
        ARC_LOGW("song id 解析器：读不到官方 songlist");
        return;
    }
    auto ids = std::make_shared<std::unordered_set<std::string>>();
    // ⚠️ 本模块是 `-fno-exceptions`（见 PracticeBridge.cpp 的说明）⇒ **不能用 try/catch**。
    //   nlohmann 的 `parse(first, last, cb, allow_exceptions=false)` 重载返回
    //   `is_discarded()` 的 JSON，不抛异常 —— 用这个。
    const auto json = nlohmann::json::parse(bytes->begin(), bytes->end(), nullptr, false);
    if (json.is_discarded() || !json.contains("songs") || !json["songs"].is_array()) {
        ARC_LOGW("song id 解析器：官方 songlist 解析失败或结构不对（没有 songs 数组）");
        return;
    }
    for (const auto &song : json["songs"]) {
        if (!song.is_object()) continue;
        const auto it = song.find("id");
        if (it == song.end() || !it->is_string()) continue;
        ids->insert(it->get<std::string>());
    }
    if (ids->empty()) {
        ARC_LOGW("song id 解析器：官方 songlist 里一个 id 都没解析出来");
        return;
    }
    g_official_ids = std::move(ids);
    ARC_LOGI("song id 解析器：官方曲库 id %zu 个已缓存（用于剔除曲包瓦片等非歌曲路径）",
             g_official_ids->size());
}

// id 是不是"真的存在的一首歌"？官方曲库或本模块导入的自制曲，二者之一即可。
//
// 保守回退（id 集合还没建起来时）：拒绝**结构性不可能**是歌曲的 id ——
// 曲包瓦片路径的第一段是 `pack`（实测 `songs/pack/1080/select_generated.png`），
// 它必须被拒；其余情况**暂时放行**并打一条 WARN，等缓存建好之后再按真集合判。
// 这样"宁可少拦、绝不误杀"：万一缓存建不起来，行为不会比改之前更差。
bool IsKnownSongId(std::string_view song_id) {
    if (song_id.empty()) return false;
    const std::string id(song_id);
    if (CustomChartManager::Instance().ContainsSongId(id)) return true;
    std::call_once(g_official_ids_once, LoadOfficialIds);
    const auto ids = g_official_ids;                 // 共享指针快照，避免并发读悬空
    if (ids) return ids->contains(id);
    if (id == "pack") return false;                  // 结构性排除：曲包瓦片目录
    ARC_LOGW("song id 解析器：官方 id 集合未就绪，暂时放行 id=%s", id.c_str());
    return true;
}

// The game hands us a bare [begin, end) pair rather than a container, so every
// lookup has to re-derive the extent first. Wrapping it in a span lets the
// ranges algorithms below do that once; an unmapped list is an empty span.
std::span<RuntimeSongDifficultyPair> EntriesOf(const RuntimeSongDifficultyList &list) {
    return list.begin ? std::span(list.begin, list.end)
                      : std::span<RuntimeSongDifficultyPair>{};
}

bool ContainsRuntimeSong(const RuntimeSongDifficultyList &list, uintptr_t song) {
    return std::ranges::any_of(EntriesOf(list),
                               [song](const auto &item) { return item.song == song; });
}

bool ContainsCustomRuntimeSong(const RuntimeSongDifficultyList &list) {
    return std::ranges::any_of(EntriesOf(list),
                               [](const auto &item) { return IsCustomRuntimeSong(item.song); });
}

uintptr_t FindRuntimeSong(std::string_view song_id) {
    if (!g_find_song_by_id) return 0;
    const uintptr_t owner_slot = g_lib_base + g_offsets.song_registry_global;
    if (!mem::ProcMaps::IsReadable(owner_slot, sizeof(uintptr_t))) return 0;
    const uintptr_t owner = mem::Read<uintptr_t>(owner_slot);
    if (!owner || !mem::ProcMaps::IsReadable(
                     owner + cfg::custom_charts::kSongRegistryOwnerRegistryOffset,
                     sizeof(uintptr_t))) {
        return 0;
    }
    const uintptr_t registry = mem::Read<uintptr_t>(
        owner + cfg::custom_charts::kSongRegistryOwnerRegistryOffset);
    if (!registry) return 0;
    const std::string id(song_id);
    return g_find_song_by_id(registry, &id);
}

// B1 诊断：生成之后，新谱到底有没有进引擎的曲目注册表？
//
// 为什么值得单独测（见 计划B-需要反汇编.md B1）：实测已经排除往难度筛选列表里追加
// 这条路 —— 引擎确实重建了列表、也追加了 109 首，但**从未请求新谱的任何资产**。
// 于是只剩两种可能：① 注册表里有记录但 UI 不画；② 注册表里根本没有记录。
// 本函数用引擎自己的按 id 查表函数（FindRuntimeSong）直接回答，不需要改引擎、不猜 ABI。
void ReportRegistryCoverage() {
    const auto songs = CustomChartManager::Instance().ListCustomSongs();
    std::vector<std::string> missing;
    missing.reserve(8);
    for (const auto &info : songs) {
        if (FindRuntimeSong(info.id) == 0) missing.push_back(info.id);
    }
    ARC_LOGI("注册表覆盖检查：自制曲 %zu 首，引擎注册表里查不到 %zu 首",
             songs.size(), missing.size());
    for (size_t i = 0; i < missing.size() && i < 20; ++i) {
        ARC_LOGW("  未登记：%s", missing[i].c_str());
    }
    if (!songs.empty() && missing.size() == songs.size()) {
        ARC_LOGW("  全部查不到 ⇒ 注册表在启动时建好后再未更新，B1 必须让它重建");
    } else if (missing.empty()) {
        ARC_LOGI("  全部登记在册 ⇒ 问题在渲染路径（UI 读的不是这张表）");
    }
}

void DumpRuntimeRecord(const char *label, uintptr_t song);
void DiffRuntimeRecords(const char *keep_id, const char *new_id);

// B1 诊断②入口：拿"最新导入的自制曲"和"同源旧曲"对比。
// 重点看两者的 `set`（包归属）：实测索引里新生成谱面的 set 是空串、而它能正常
// 打歌，所以嫌疑点是"引擎认为它不属于任何包 ⇒ 不画"。

void CompareNewestGeneratedSong() {
    const auto songs = CustomChartManager::Instance().ListCustomSongs();
    if (songs.size() < 2) {
        ARC_LOGW("记录对比：自制曲不足 2 首，跳过");
        return;
    }
    const auto &newest = songs.back();
    ARC_LOGI("最新自制曲：id=%s title=%s set=%s source_id=%s",
             newest.id.c_str(), newest.title.c_str(), newest.set.c_str(),
             newest.source_id.c_str());
    for (auto it = songs.rbegin() + 1; it != songs.rend(); ++it) {
        if (it->source_id.empty() || it->source_id != newest.source_id) continue;
        ARC_LOGI("同源旧曲：id=%s title=%s set=%s source_id=%s",
                 it->id.c_str(), it->title.c_str(), it->set.c_str(), it->source_id.c_str());
        DiffRuntimeRecords(it->id.c_str(), newest.id.c_str());
        return;
    }
    ARC_LOGW("记录对比：没找到同 source_id（%s）的旧曲，只转储新的",
             newest.source_id.c_str());
    DumpRuntimeRecord(newest.id.c_str(), FindRuntimeSong(newest.id));
}

// B1 诊断②：把曲目的**运行期记录原始字节**打出来，用于对比。
//
// 已知（实测）：559 首自制曲**全部**在引擎注册表里（`FindRuntimeSong` 查得到），
// 但新生成的谱面"登记在册却画不出来" ⇒ 问题在**记录内容**或**渲染路径**。
// 引擎按记录里的字段决定"归哪个包 / 显不显示 / 排在哪"，所以最直接的判据是
// 拿一首**已知能正常显示**的自制曲和出问题的那首逐字节对比。
void DumpRuntimeRecord(const char *label, uintptr_t song) {
    if (!song) {
        ARC_LOGW("记录转储[%s]：查找失败", label);
        return;
    }
    const size_t kBytes = cfg::custom_charts::kDifficultyPresenceOffset +
                          cfg::custom_charts::kDifficultyCount;
    if (!mem::ProcMaps::IsReadable(song, kBytes)) {
        ARC_LOGW("记录转储[%s]：%p 不可读（%zu 字节）", label,
                 reinterpret_cast<void *>(song), kBytes);
        return;
    }
    std::string out;
    out.reserve(kBytes * 3 + 8);
    char buf[8];
    for (size_t i = 0; i < kBytes; ++i) {
        std::snprintf(buf, sizeof(buf), "%02x", mem::Read<uint8_t>(song + i));
        out += buf;
        if ((i & 15) == 15) out += ' ';
    }
    ARC_LOGI("记录转储[%s] %p: %s", label, reinterpret_cast<void *>(song), out.c_str());
}

// B1 诊断②：同名（同 source_id）的两条记录逐字节差异。
// `keep_id` = 能正常显示的旧练习谱；`new_id` = 新生成、看不到的那首。
void DiffRuntimeRecords(const char *keep_id, const char *new_id) {
    const uintptr_t a = FindRuntimeSong(keep_id);
    const uintptr_t b = FindRuntimeSong(new_id);
    ARC_LOGI("记录对比：%s -> %p，%s -> %p", keep_id, reinterpret_cast<void *>(a),
             new_id, reinterpret_cast<void *>(b));
    DumpRuntimeRecord(keep_id, a);
    DumpRuntimeRecord(new_id, b);
    if (!a || !b) return;
    const size_t kBytes = cfg::custom_charts::kDifficultyPresenceOffset +
                          cfg::custom_charts::kDifficultyCount;
    if (!mem::ProcMaps::IsReadable(a, kBytes) || !mem::ProcMaps::IsReadable(b, kBytes)) return;
    std::string diff;
    size_t n = 0;
    for (size_t i = 0; i < kBytes; ++i) {
        const uint8_t va = mem::Read<uint8_t>(a + i);
        const uint8_t vb = mem::Read<uint8_t>(b + i);
        if (va == vb) continue;
        char buf[32];
        std::snprintf(buf, sizeof(buf), "+0x%02zx:%02x->%02x ", i, va, vb);
        diff += buf;
        if (++n >= 40) break;
    }
    ARC_LOGI("记录差异（共 %zu 处，最多列 40）：%s", n, diff.c_str());
}

bool IsValidDifficultyObject(uintptr_t difficulty_object) {
    return difficulty_object && (difficulty_object & (alignof(uintptr_t) - 1)) == 0 &&
           mem::ProcMaps::IsReadable(
               difficulty_object, cfg::custom_charts::kDifficultyObjectReadableBytes);
}

void TrackAssetPath(AAsset *asset, std::string_view logical_path) {
    if (!asset) return;
    std::scoped_lock lock(g_assets_mutex);
    g_asset_paths[asset] = std::string(logical_path);
}

bool UnlockCustomDifficulty(uintptr_t song, unsigned int requested_difficulty) {
    if (!IsCustomRuntimeSong(song) ||
        requested_difficulty >= cfg::custom_charts::kDifficultyCount) {
        return false;
    }

    const uintptr_t slot = song + cfg::custom_charts::kDifficultyPointersOffset +
                           requested_difficulty * sizeof(uintptr_t);
    const uintptr_t difficulty_object = mem::Read<uintptr_t>(slot);
    if (!IsValidDifficultyObject(difficulty_object)) return false;

    const uintptr_t lock = difficulty_object + cfg::custom_charts::kDifficultyLockOffset;
    if (lock < difficulty_object || !mem::ProcMaps::IsWritable(lock, sizeof(uint8_t))) {
        ARC_LOGE("Custom difficulty lock field is not writable for %p",
                 reinterpret_cast<void *>(song));
        return false;
    }
    const auto current = mem::RuntimeMemory::Process().Read<uint8_t>(lock);
    if (!current) return false;
    if (*current == 0) return true;
    if (!mem::RuntimeMemory::Process().Write<uint8_t>(lock, 0)) {
        ARC_LOGE("Failed to clear custom difficulty lock for %p class %u",
                 reinterpret_cast<void *>(song),
                 requested_difficulty);
        return false;
    }
    ARC_LOGI("Cleared custom difficulty lock for %p class %u",
             reinterpret_cast<void *>(song),
             requested_difficulty);
    return true;
}

uint64_t DifficultyAvailabilityHook(uintptr_t song, uint64_t difficulty) {
    // B3-UI 触发点之一（线程守卫在 OnUiTick 内部：非 GL 线程直接返回）。
    B3Dialog::Instance().OnUiTick();
    if (IsCustomRuntimeSong(song)) {
        std::string_view id;
        if (difficulty >= cfg::custom_charts::kDifficultyCount || !ReadSongId(song, id)) {
            return CALL_ORIG(DifficultyAvailabilityHook, song, difficulty);
        }
        const std::string path = cfg::custom_charts::LocalChartAssetPath(id, difficulty);
        if (!CustomChartManager::Instance().ResolveAsset(path)) return 0;
        if (difficulty == cfg::custom_charts::kBeyondDifficulty &&
            UnlockCustomDifficulty(song, static_cast<unsigned int>(difficulty))) {
            return 1;
        }
    }
    return CALL_ORIG(DifficultyAvailabilityHook, song, difficulty);
}

uint64_t SongUnlockMaskCheckHook(uintptr_t state, uintptr_t song) {
    const uint64_t unlocked = CALL_ORIG(SongUnlockMaskCheckHook, state, song);
    return unlocked || IsCustomRuntimeSong(song);
}

bool CustomDifficultyHasChart(uintptr_t song, uint32_t difficulty) {
    std::string_view id;
    if (difficulty >= cfg::custom_charts::kDifficultyCount || !ReadSongId(song, id)) {
        return false;
    }
    return CustomChartManager::Instance().ResolveAsset(
               cfg::custom_charts::LocalChartAssetPath(id, difficulty)) != nullptr;
}

// song+0x1C0 is a song-level "remote download pack" bit. Preview BGM
// (sub_9BCE10) prefixes the id with dl_ when it is set, and FMOD then
// throws AudioProvider_error on the missing file. The play launcher
// (C987A8) also uses it, together with ContentAvailability==1, to take
// loc_C9940C immediately for PST/PRS placeholders. Raise the bit only
// for that call and put the previous value back before returning.
class ScopedCustomRemotePackFlag {
public:
    explicit ScopedCustomRemotePackFlag(uintptr_t song) {
        if (!song) return;
        const uintptr_t flag = song + cfg::custom_charts::kRemotePackFlagOffset;
        if (flag < song || !mem::ProcMaps::IsWritable(flag, sizeof(uint8_t))) return;
        const auto current = mem::RuntimeMemory::Process().Read<uint8_t>(flag);
        if (!current) return;
        saved_ = *current;
        addr_ = flag;
        if (saved_ != 1 &&
            !mem::RuntimeMemory::Process().Write<uint8_t>(flag, 1).has_value()) {
            addr_ = 0;
            return;
        }
        active_ = true;
    }

    ~ScopedCustomRemotePackFlag() {
        if (!active_ || !addr_) return;
        if (saved_ != 1) {
            mem::RuntimeMemory::Process().Write<uint8_t>(addr_, saved_);
        }
    }

    ScopedCustomRemotePackFlag(const ScopedCustomRemotePackFlag &) = delete;
    ScopedCustomRemotePackFlag &operator=(const ScopedCustomRemotePackFlag &) = delete;

private:
    uintptr_t addr_ = 0;
    uint8_t saved_ = 0;
    bool active_ = false;
};

uint64_t ContentAvailabilityHook(uintptr_t song,
                                 uint32_t difficulty,
                                 uint32_t state,
                                 uint32_t flags) {
    // B3-UI 触发点之一（线程守卫在 OnUiTick 内部：非 GL 线程直接返回）。
    B3Dialog::Instance().OnUiTick();
    // Playable custom charts return 0 so SongCell keeps start.png and the
    // play launcher continues into the local chart. Placeholders return 1
    // so Beyond (class 3) takes loc_C9940C. PST/PRS placeholders get that
    // same dialog from PlayLauncherHook without leaving song+0x1C0 set.
    if (!IsCustomRuntimeSong(song)) {
        return CALL_ORIG(ContentAvailabilityHook, song, difficulty, state, flags);
    }
    if (CustomDifficultyHasChart(song, difficulty)) return 0;
    return 1;
}

// ★★ 2026-10-19 光标信号**来源打标** + 据此定下的采用规则（`AdoptedSelectionLocked`）。
//
// 为什么要它：真机日志（`.tmp/timer-baseline/cursor-regression-ArcHelper-20261018-230428-5985.log`）
//   14:31:45.365  换歌 → 曲=testify                       ← 孤立一次，多半就是光标
//   14:31:45.956–.986  换歌 **16 次 / 30 ms**（arcanaeden、pentiment、worldender、testify、
//                                             last、defection、infinitestrife、callimakarma、
//                                             lovelessdress，其中好几首出现两次）  ← 列表重建
//   14:31:47.495  SET：光标 = lovelessdress                ← 需求方说的"在本曲包内乱选"
// ⇒ 四个来源写的是**同一个变量**、谁最后写谁赢，而"曲绘"这个来源在列表重建时会为
//   每一行各写一次。所以先给每个来源记一本账（最后一次说的是谁、离现在多久、
//   是不是批量里的第几首），再按那本账定"该信谁"。
enum class SelectionSource : uint32_t {
    Jacket = 0,     // 曲绘：`AAssetManager::open` 里的 `songs/<id>/*base*.jpg`
    Audio = 1,      // 试听/BGM：`FmodLoadBgmHook` 里的 `songs/<id>/base.ogg`
    ChartPath = 2,  // 引擎来问谱面路径：`ChartPathHook`
    Launcher = 3,   // 玩家按了 START：`PlayLauncherHook`
};
constexpr uint32_t kSelectionSourceCount = 4;
// 同一来源、两次**不同歌**的写入间隔小于这个数 ⇒ 算同一批。
// 出处：真机批量实测 ≤30 ms（一次 16 首），用户自己挪光标是孤立一次（间隔 >500 ms）。
constexpr int64_t kSourceBurstMs = 100;

const char *SelectionSourceName(SelectionSource source) {
    switch (source) {
        case SelectionSource::Jacket: return "曲绘";
        case SelectionSource::Audio: return "试听";
        case SelectionSource::ChartPath: return "谱面路径";
        case SelectionSource::Launcher: return "START";
    }
    return "未知";
}

struct SourceRecord {
    std::string song;                                // 该来源最后一次报的歌
    std::chrono::steady_clock::time_point when{};    // 该来源最后一次写入的时刻
    uint64_t writes = 0;                             // 累计写过几次（0=这个来源还没开过口）
    uint64_t burst = 0;                              // 这次是同一批里的第几首（0=孤立）
};
SourceRecord g_source_records[kSelectionSourceCount];

// 记一笔"某来源说某首歌"。⚠️ **调用方必须已持有 `g_last_chart_mutex`**。
void NoteSourceWrite(SelectionSource source, std::string_view song_id) {
    const uint32_t slot = static_cast<uint32_t>(source);
    if (slot >= kSelectionSourceCount) return;
    SourceRecord &rec = g_source_records[slot];
    const auto now = std::chrono::steady_clock::now();
    const int64_t gap_ms = static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now - rec.when).count());
    const bool same_song = rec.writes != 0 && rec.song == song_id;
    // 只有"不同的歌"才算批量：同一首歌被反复打开（重选/换难度/重新预加载）不算。
    rec.burst = (rec.writes != 0 && !same_song && gap_ms >= 0 && gap_ms < kSourceBurstMs)
                    ? rec.burst + 1
                    : 0;
    if (!same_song) rec.song.assign(song_id);
    rec.when = now;
    ++rec.writes;
}

// 把"四个来源各说了谁"拼成一行。⚠️ **调用方必须已持有 `g_last_chart_mutex`**。
std::string DescribeSourceRecords() {
    const auto now = std::chrono::steady_clock::now();
    std::string text;
    for (uint32_t i = 0; i < kSelectionSourceCount; ++i) {
        if (i > 0) text += " ｜ ";
        const SourceRecord &rec = g_source_records[i];
        text += SelectionSourceName(static_cast<SelectionSource>(i));
        text += "=";
        if (rec.writes == 0) {
            text += "（从没写过）";
            continue;
        }
        const int64_t age_ms = static_cast<int64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(now - rec.when).count());
        text += rec.song;
        text += "（";
        text += std::to_string(age_ms);
        text += " ms 前";
        if (rec.burst > 0) {
            text += "，同批第 ";
            text += std::to_string(rec.burst + 1);
            text += " 首";
        }
        text += "）";
    }
    return text;
}

// ★★ 2026-10-19 **采用规则**（上一轮只打标，这一轮按打标数据定案）。
//
// 判据 = 真机三次读光标（`evidence/round15/forensics/cursor-adopt-rule-20261019-145441-21800.log`）：
//   14:54:58.021 采用 ifi         ｜ 曲绘=ifi（778 ms 前，**同批第 9 首**）｜ 试听=tempestissimo（2266 ms 前）
//   14:54:58.047 SET：光标 = ifi / ?3（官方没有这一档）/ 定数 0            ← 需求方报的两个症状同时出现
//   14:56:12.673 采用 qualia      ｜ 曲绘=qualia（1880 ms 前，孤立一次）   → FTR / 定数 9  ✓
//   14:57:11.839 采用 vainspire   ｜ 曲绘=vainspire（9572 ms 前，孤立一次） → FTR / 定数 8  ✓
// 官方 songlist 里 `ifi`（idx 159）**只有三档**（ratingClass 0/1/2）⇒ 光标不可能停在它的第 4 个
// 页签；那个"难度 3"属于**上一首**（tempestissimo 确实有 class 3）。所以"官方没有这一档"
// 从来不是官方缺档，而是**曲配错了代**：A 时刻的档配到了 B 时刻的曲上。
//
// 规则（只作用在"读的那一刻"，四条写入路径与三本账照旧）：
//   · 试听 / 谱面路径 / START 三个来源任何时候都有资格被采用（它们只会孤立出现）；
//   · 曲绘在列表重建时会为**每一行各写一次**（实测一次 16 首 / 30 ms）⇒ 只有孤立一次
//     （burst=0）时才算光标；
//   · 有资格的来源里取**时刻最新**的那一个；
//   · 一个都没有（刚进界面、光标还没落过）才退回批量曲绘 —— 与旧行为一致，页面不能空。
//
// ⚠️ 调用方必须已持有 `g_last_chart_mutex`。
bool AdoptedSelectionLocked(std::string &song_id, uint32_t &source_slot) {
    int best = -1;
    for (uint32_t i = 0; i < kSelectionSourceCount; ++i) {
        const SourceRecord &rec = g_source_records[i];
        if (rec.writes == 0) continue;
        if (i == static_cast<uint32_t>(SelectionSource::Jacket) && rec.burst > 0) continue;
        if (best < 0 || rec.when > g_source_records[static_cast<uint32_t>(best)].when) {
            best = static_cast<int>(i);
        }
    }
    if (best < 0) best = static_cast<int>(SelectionSource::Jacket);
    const SourceRecord &rec = g_source_records[static_cast<uint32_t>(best)];
    if (rec.writes == 0) return false;
    song_id = rec.song;
    source_slot = static_cast<uint32_t>(best);
    return true;
}

// 前向声明：PlayLauncherHook 在 RememberChartRequest 之前，两个钩子都要记录"当前选中"。
void RememberChartRequest(uintptr_t song, uint32_t difficulty, SelectionSource source);

// 只打日志、不改状态：把"引擎到底在什么时候报了哪个难度"记下来
// （2026-10-09 的标签 bug 就是靠这条链定案的 —— 设置页只读一次，必须知道那一刻读到了什么）。
void LogChartRequest(uintptr_t song, uint32_t difficulty, const char *where) {
    std::string_view id;
    if (!ReadSongId(song, id) || id.empty()) return;
    ARC_LOGI("选中记录：%s 上报 曲=%s 难度=%u", where, std::string(id).c_str(),
             static_cast<unsigned int>(difficulty));
}

void PlayLauncherHook(uintptr_t context,
                      uintptr_t song,
                      uint32_t difficulty,
                      uintptr_t extra,
                      uint32_t flags,
                      uintptr_t extra2) {
    // 玩家按 START 的那一首最可靠（选曲界面里"当前选中"不一定触发 chart path），
    // 练习面板用它做默认曲目。
    LogChartRequest(song, difficulty, "play launcher（按了 START）");
    RememberChartRequest(song, difficulty, SelectionSource::Launcher);
    const bool placeholder = IsCustomRuntimeSong(song) &&
                             !CustomDifficultyHasChart(song, difficulty);
    const ScopedCustomRemotePackFlag dialog_gate(placeholder ? song : 0);
    CALL_ORIG(PlayLauncherHook, context, song, difficulty, extra, flags, extra2);
}

// 最近一次被引擎请求的谱面（选曲界面选中哪首、哪个难度，引擎就会来问这个路径）。
// 练习面板用它把"当前选中的曲子/难度"作为默认值 —— 需求方反馈过
// "在 552 首的下拉里找歌太难找"。
// 前向声明：这两个在下面的"song id 解析器"一节里定义，但 `RememberSelectedSong`
// 在这之前就要用（`IsKnownSongId` 做语义校验、`RememberAssetManager` 缓存 manager）。
bool IsKnownSongId(std::string_view song_id);
void RememberAssetManager(AAssetManager *manager);

std::mutex g_last_chart_mutex;
std::string g_last_chart_song;
std::atomic<uint32_t> g_last_chart_difficulty{0};
std::atomic<bool> g_last_chart_valid{false};
// 只在"难度真的变了"时打一条日志用的去重值（避免把日志刷爆）。
uint32_t logged_difficulty = 0;
// 上一次收到"按难度建列表"信号的时间 —— 用来把同一批连发（真机实测间隔 ≤6 ms）与
// 用户的新一次操作（≥1 s）分开，见 RememberDifficultyFromList 的闸门规则。
std::chrono::steady_clock::time_point g_last_difficulty_signal{};
// ★ 2026-10-18：「当前选中」换过几首歌的序号 + 上一次拿它去校验难度时用的是第几号。
//   只有时间闸门的话，"用户先把光标落到新歌、紧接着引擎在同一批里建列表"这种
//   <300 ms 的组合会被整批丢掉（真机：deinosphainein 连读三次都是 PST/7）。
//   序号让"换光标之后的第一次钩子"永远有资格被校验，同批后续仍然照旧丢掉。
uint64_t g_selection_serial = 0;
uint64_t g_difficulty_checked_serial = ~0ULL;

void RememberChartRequest(uintptr_t song, uint32_t difficulty, SelectionSource source) {
    std::string_view id;
    if (!ReadSongId(song, id) || id.empty()) return;
    std::lock_guard<std::mutex> lock(g_last_chart_mutex);
    NoteSourceWrite(source, id);
    ARC_LOGI("选中记录：%s 上报 曲=%s 难度=%u（覆盖旧值 曲=%s 难度=%u，同批第 %llu 首）",
             SelectionSourceName(source), std::string(id).c_str(),
             static_cast<unsigned int>(difficulty), g_last_chart_song.c_str(),
             static_cast<unsigned int>(g_last_chart_difficulty.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(
                 g_source_records[static_cast<uint32_t>(source)].burst + 1));
    g_last_chart_song.assign(id);
    g_last_chart_difficulty.store(difficulty, std::memory_order_relaxed);
    g_last_chart_valid.store(true, std::memory_order_release);
}

// 只更新"当前选中的曲子"，不动难度（**除非确实换了另一首**）。
// 用途：选曲界面里换歌时，`chart path` 钩子**不会**触发，但游戏一定要加载那首歌的曲绘
// ⇒ 我们从资产打开里认出 `songs/<id>/...jpg` 就够了（实测这是唯一在选曲阶段就能拿到的信号）。
//
// ⚠️⚠️ 2026-10-09 修正（需求方实测：给 deinosphainein 选了 class-3 那一档
//   ——官方叫 **INSCRIBED**（`ratingClass:3` + `ratingClassAlias:1` + `rating:12`），
//   练习页却显示成 FTR / 定数 10）。
//   真机日志坐实（`evidence/crash-1009b/ArcHelper-20261009-200506-29730.log`）：
//     · 20:10:09.989  难度筛选第 45 次：difficulty=3 传入 4 首   ← 用户切到了 class-3 档
//     · 20:10:13.869  SET：光标 = deinosphainein / FTR / 定数 10 ← 4 秒后练习页读到的是 2
//   这两条之间**没有任何** chart path / play launcher 动作 ⇒ 那一次"切难度"根本没有
//   重新记录过难度（记录停在此前"换歌那一刻"写下的 2）。
//   ⇒ 本函数改成：**只换歌**才把难度丢弃回 2（旧值属于别的歌，留着没意义）；
//     同一首歌的资产再开一次（列表预加载/重选/换难度都会开）**保留**已记录的真实难度。
//
//   ⚠️ 【未查到】"切难度会不会重新打开该曲的曲绘"这条我**没有证据**（别当已确认用）。
//      所以本函数只是**止血**（不再主动写错值），把难度纠正回来的责任在
//      `RememberDifficultyFromList`（那里有真机日志支撑的突发闸门）。
//      最低成本证伪实验：在本函数的调用点加一条 `ARC_LOGI("曲绘请求 %s", path)`，
//      停在无 `jacketOverride` 的曲子上只切难度，看有没有新行。
//
// @param source 这次写入是哪个信号带来的（**只记账**，见上面的 SelectionSource）。
void RememberSelectedSong(std::string_view song_id, SelectionSource source) {
    if (song_id.empty()) return;
    // ★★ 语义校验（2026-10-14 根因修法）：路径推出来的 id 必须**确实是一首歌**。
    //   否则曲包瓦片（`songs/pack/1080/select_generated.png` → `pack`）之类的
    //   非歌曲目录会把"当前选中"覆盖成一首不存在的歌（真机日志 `光标 = pack / ?2`）。
    if (!IsKnownSongId(song_id)) {
        ARC_LOGI("选中记录：忽略非歌曲路径推出来的 id=%s（曲包瓦片/其它非歌曲资产）",
                 std::string(song_id).c_str());
        return;
    }
    std::lock_guard<std::mutex> lock(g_last_chart_mutex);
    // 2026-10-19：写自己那本账（哪个来源、第几首、离现在多久）。**本函数不判定该信谁** ——
    // 判定在读的那一刻做，见 `AdoptedSelectionLocked`。
    NoteSourceWrite(source, song_id);
    const uint64_t burst_index = g_source_records[static_cast<uint32_t>(source)].burst;
    // 同一首歌的资产又开了一次（切难度/重选/预加载都会走到这里）⇒ **不要动难度**。
    // 只在"难度真的变了"时打一条日志，避免把日志刷爆。
    if (!g_last_chart_song.empty() && g_last_chart_song == song_id) {
        if (logged_difficulty != g_last_chart_difficulty.load(std::memory_order_relaxed)) {
            logged_difficulty = g_last_chart_difficulty.load(std::memory_order_relaxed);
            ARC_LOGI("选中记录：曲=%s 被再次打开（来源=%s），保留难度 %u（不再重置成 2）",
                     g_last_chart_song.c_str(), SelectionSourceName(source),
                     static_cast<unsigned int>(logged_difficulty));
        }
        return;
    }
    g_last_chart_song.assign(song_id);
    // ★★ 2026-10-18 光标延迟的正面修法：光标**真的换了一首歌**时给"当前选中"打一个新序号。
    //   闸门（RememberDifficultyFromList）原本只按"距上次钩子 <300 ms ⇒ 同一批、只看批内第一次"
    //   放行，而"批内第一次"校验的是**上一首歌**，于是新光标这次操作整批被丢掉。
    //   真机铁证（`evidence/round14/forensics/after-restart-ArcHelper-20261018-195245-27020.log`）：
    //     19:52:56.957 换歌 → 曲=deinosphainein          ← 光标落到这首歌
    //     19:52:56.992 难度筛选第 5 次：difficulty=3 传入 4 首｜列表含 deinosphainein
    //                  ← 距第 4 次只有 70 ms ⇒ 判成同一批 ⇒ 不校正
    //     19:52:59.052 SET：光标 = deinosphainein / PST / 定数 7   ← 需求方看到的"识别不准+延迟"
    //   现在：换过光标 ⇒ 下一次钩子**一定**被拿去校验（`present` 判据和"0 不许盖真实档"
    //   两条规则原样保留，同一批里的后续调用照样丢掉，所以不会把 10-09 那个
    //   "FTR 盖掉 INS"的 bug 放回来）。
    ++g_selection_serial;
    // ★★ 2026-10-18 回归修复（ff0a50b 的连带损伤）：删"换歌把难度写回 2"那几行时，
    //   把同一分支里的**有效位**也一起删了 ⇒ 此后只有 chart path / START 才置 valid，
    //   而需求方的正常用法（停光标→进设定页/悬浮面板）根本不触发那两个钩子
    //   （真机铁证 10-18 09:32：`换歌 → 曲=…`几十条，`chart path 请求`/`play launcher`
    //   一条没有，四次全是"引擎还没报过当前选中"）。
    //   注释原文（:950-951）本就写着曲绘是"唯一在选曲阶段就能拿到的信号"。
    //   **只恢复有效位**：ff0a50b"换歌不重置难度"的主修复原样保留。
    g_last_chart_valid.store(true, std::memory_order_release);
    // ⚠️⚠️ 2026-10-14 第二次修正：**这里不能再把难度写回 2**。
    //
    //   上一版（2026-10-09）留了一句"换歌后难度先按未知处理，统一回到 FTR(2)"。
    //   真机日志证明它是错的（`evidence/round8/batch1-ArcHelper-20261014-203949-9300.log`）：
    //     20:46:36.442  难度筛选把 曲=deinosphainein 的难度校正为 3（原 2）   ← 记录**已经对了**
    //     20:46:36.498  选中记录：**换歌** → 曲=balor，难度先记 2(FTR)          ← 56 ms 后被冲掉
    //     20:46:36.499  选中记录：**换歌** → 曲=ember / un / cataclysmcry …
    //     20:46:37.738  SET：光标 = deinosphainein / **FTR+ / 定数 10**        ← 面板读到 2
    //   而"换歌"是**曲绘预加载**触发的：一次列表滚动就会为几十首歌各开一次曲绘，
    //   每次都把难度打回 2 ⇒ 用户在选曲界面**无论选哪一档**，记录都停在 2。
    //
    //   为什么"不重置"才是对的：**"当前选中的歌"和"引擎当前显示的难度档"是两个独立事实**。
    //   · 歌曲身份由曲绘/试听给出（本条）；
    //   · 难度档由引擎"按难度建列表"给出（`RememberDifficultyFromList`，有突发闸门），
    //     用户切档时引擎必然会用新难度重建列表 ⇒ 那里会把难度刷新成用户的选择。
    //   两者都只覆盖自己的那一维，记录就始终是"最后一次观察到的真实档位"。
    //
    //   唯一残留风险：换了歌、但用户还没切难度 ⇒ 难度是**上一首**的档位。可接受：
    //   官方 552 首都有 PST/PRS/FTR（`evidence/slice-full/official-difficulties.tsv`），
    //   所以显示成 FTR 永远是一个**合法**档位；而用户一旦切档，下一次列表重建就会纠正。
    logged_difficulty = g_last_chart_difficulty.load(std::memory_order_relaxed);
    ARC_LOGI("选中记录：**换歌** → 曲=%s（难度保持 %u，等引擎按难度建列表时刷新；来源=%s，"
             "同批第 %llu 首）",
             g_last_chart_song.c_str(), static_cast<unsigned int>(logged_difficulty),
             SelectionSourceName(source), static_cast<unsigned long long>(burst_index + 1));
}

/**
 * 用"引擎按难度建曲目列表"这个信号把**当前选中曲的难度**校正回来。
 *
 * <h3>为什么需要闸门（真机实锤，2026-10-09）</h3>
 * 这个钩子在**一次用户操作里会连着跑好几次**，而且同一批里 `difficulty` 会在 2 与 0 之间跳。
 * 真机日志（`evidence/crash-1009b/ArcHelper-20261009-200506-29730.log`）：
 * <pre>
 *   20:10:05.194 difficulty=2 传入 5 首
 *   20:10:05.195 difficulty=0 传入 5 首     ← 同一批，隔 1 ms
 *   20:10:06.707 difficulty=2 传入 7 首
 *   20:10:06.707 difficulty=0 传入 7 首     ← 同一批，隔 0 ms
 *   20:10:08.376 difficulty=2 传入 7 首
 *   20:10:08.377 difficulty=0 传入 7 首     ← 同一批，隔 1 ms
 *   20:11:44.792 difficulty=0 34 首 → .793 difficulty=2 → 20:11:46.407 difficulty=1 → .832 difficulty=0
 * </pre>
 * 官方 552 首**每首都有 PST/PRS/FTR** ⇒ "当前曲在这次列表里"这个判据**挡不住**这些调用：
 * 每次调用都校正的话，用户选的 FTR 会被后面那条 `difficulty=0` 改写成 PST。
 *
 * <h3>闸门规则（写在数据上，不靠猜）</h3>
 * <ol>
 *   <li><b>突发判定</b>：距上一次本钩子调用 **≥ 300 ms** 才算"新的一次用户操作"，
 *       只在这一批的**第一次**校正。真机实测同一批间隔 ≤ 6 ms、跨操作间隔 ≥ 1 s
 *       ⇒ 300 ms 这个门槛把两者干净分开。</li>
 *   <li><b>同一批内永不把非 0 覆盖成 0</b>：`difficulty == 0` 只在当前记录本来就是 0 时接受。
 *       （PST 是引擎建列表时的"默认档"，不是用户意图的可靠信号。）</li>
 *   <li><b>当前曲必须真的在这次列表里</b>：否则就是拿别的曲子的难度污染记录。</li>
 * </ol>
 */
void RememberDifficultyFromList(unsigned int difficulty, const RuntimeSongDifficultyList &list) {
    std::lock_guard<std::mutex> lock(g_last_chart_mutex);
    const auto now = std::chrono::steady_clock::now();
    const bool new_burst = (now - g_last_difficulty_signal) > std::chrono::milliseconds(300);
    const bool cursor_moved = g_selection_serial != g_difficulty_checked_serial;
    g_last_difficulty_signal = now;
    g_difficulty_checked_serial = g_selection_serial;
    // 同一批里的后续调用一律忽略 —— 除非这一批里光标还一次都没被校验过。
    if (!new_burst && !cursor_moved) return;
    // ★ 2026-10-19：`present` 判据要看**采用规则挑中的那一首**，不是"最后一个开口的来源"写下的歌。
    //   列表重建时曲绘给每一行各写一次，`g_last_chart_song` 此刻是批量里的最后一首（真机
    //   14:54:58 = ifi），拿它去判"在这张列表里吗"就会让**上一首**的档（class 3）留在记录里，
    //   于是页面上出现"官方没有这一档"。判据见 `AdoptedSelectionLocked`。
    std::string adopted;
    uint32_t adopted_source = 0;
    if (!AdoptedSelectionLocked(adopted, adopted_source) || adopted.empty()) return;
    bool present = false;
    for (const auto &item : EntriesOf(list)) {
        std::string_view id;
        if (ReadSongId(item.song, id) && id == adopted) {
            present = true;
            break;
        }
    }
    if (!present) return;
    const uint32_t old = g_last_chart_difficulty.load(std::memory_order_relaxed);
    if (old == difficulty) return;
    if (difficulty == 0 && old != 0) return;     // 规则 2：同一批的 PST 默认档不许覆盖真实档
    g_last_chart_difficulty.store(difficulty, std::memory_order_relaxed);
    g_last_chart_valid.store(true, std::memory_order_release);
    logged_difficulty = difficulty;
    ARC_LOGI("选中记录：难度筛选把 曲=%s 的难度校正为 %u（原 %u，采用来源=%s）",
             adopted.c_str(), difficulty, static_cast<unsigned int>(old),
             SelectionSourceName(static_cast<SelectionSource>(adopted_source)));
}

// 记录"引擎来问谱面路径"的每一次请求（真实难度就从这里来）。
std::string ChartPathHook(uintptr_t song, uint32_t difficulty) {
    LogChartRequest(song, difficulty, "chart path（引擎问谱面路径）");
    RememberChartRequest(song, difficulty, SelectionSource::ChartPath);
    // Official songs, including official Beyond packs, always use the
    // original builder. Membership is the import-success id set. The
    // rewritten path is emitted only when that difficulty was imported.
    std::string_view id;
    if (!IsCustomRuntimeSong(song) ||
        difficulty >= cfg::custom_charts::kDifficultyCount ||
        !ReadSongId(song, id)) {
        return CALL_ORIG(ChartPathHook, song, difficulty);
    }
    std::string path = cfg::custom_charts::LocalChartAssetPath(id, difficulty);
    if (!CustomChartManager::Instance().ResolveAsset(path)) {
        return CALL_ORIG(ChartPathHook, song, difficulty);
    }
    ARC_LOGI("Custom chart path %s", path.c_str());
    return path;
}

bool NormalizeMissingDifficultySlots(uintptr_t song, unsigned int requested_difficulty) {
    if (requested_difficulty >= cfg::custom_charts::kDifficultyCount ||
        !mem::ProcMaps::IsReadable(
            song,
            cfg::custom_charts::kDifficultyPresenceOffset + cfg::custom_charts::kDifficultyCount)) {
        return false;
    }

    const uintptr_t pointer_base = song + cfg::custom_charts::kDifficultyPointersOffset;
    if (pointer_base < song ||
        !mem::ProcMaps::IsWritable(pointer_base,
                                    cfg::custom_charts::kDifficultyCount * sizeof(uintptr_t))) {
        return false;
    }

    const uintptr_t requested_presence = song + cfg::custom_charts::kDifficultyPresenceOffset +
                                         requested_difficulty;
    if (mem::Read<uint8_t>(requested_presence) == 0) return false;

    const uintptr_t requested_slot = song + cfg::custom_charts::kDifficultyPointersOffset +
                                     requested_difficulty * sizeof(uintptr_t);
    const uintptr_t fallback = mem::Read<uintptr_t>(requested_slot);
    if (!IsValidDifficultyObject(fallback)) return false;

    size_t normalized = 0;
    for (size_t difficulty = 0; difficulty < cfg::custom_charts::kDifficultyCount; ++difficulty) {
        const bool present = mem::Read<uint8_t>(
                                  song + cfg::custom_charts::kDifficultyPresenceOffset + difficulty) != 0;
        const uintptr_t slot = song + cfg::custom_charts::kDifficultyPointersOffset +
                               difficulty * sizeof(uintptr_t);
        const uintptr_t value = mem::Read<uintptr_t>(slot);
        if (present) {
            if (!IsValidDifficultyObject(value)) return false;
            continue;
        }
        if (value == fallback) continue;
        if (!mem::RuntimeMemory::Process().Write<uintptr_t>(slot, fallback)) return false;
        ++normalized;
    }
    if (normalized) {
        ARC_LOGI("Normalized %zu missing difficulty slots for %p using class %u",
                 normalized,
                 reinterpret_cast<void *>(song),
                 requested_difficulty);
    }
    return true;
}

// Which pack is the engine currently building a song list for?
//
// The hook only receives the already-built list, so the pack has to be inferred
// from it: every official entry carries its `set` in the official songlist,
// which RecordOfficialSets() captured while merging. One distinct set across
// the list means that set is the pack being shown. Ambiguous lists ("All
// Songs", or a list the engine built from scratch) return nullopt, and the
// caller then keeps the old behaviour of appending everything.
std::optional<std::string> DetectListPack(const RuntimeSongDifficultyList &list) {
    std::optional<std::string> found;
    for (const auto &item : EntriesOf(list)) {
        std::string_view id;
        if (!ReadSongId(item.song, id)) continue;
        const auto set = CustomChartManager::Instance().SetOfSong(id);
        if (!set) continue;
        if (!found) {
            found = set;
        } else if (*found != *set) {
            return std::nullopt;   // mixed packs -> not a single-pack view
        }
    }
    return found;
}

RuntimeSongDifficultyList SonglistDifficultyFilterHook(void *context,
                                                       unsigned int mode,
                                                       void *song_ids,
                                                       unsigned int difficulty,
                                                       const void *group) {
    // 计划 A5：切界面卡顿的嫌疑点之一就是这里（引擎每次建曲目列表都会按难度调它，
    // 里面要对每个自制曲做一次运行期查找，可能是 O(n²)）。先计时，>5 ms 就记一条。
    const auto t_begin = std::chrono::steady_clock::now();
    auto result = CALL_ORIG(SonglistDifficultyFilterHook, context, mode, song_ids, difficulty, group);

    // B3-UI：借这个**已经在跑**的钩子当"UI 插入的触发点"。
    //
    // 为什么选它（需求方 2026-10-05 明确要求）：
    // "练习按钮是主菜单的东西，跟打歌没关系" ⇒ 触发点**不能**是打歌时才跑的钩子。
    // 这个钩子**每次引擎按难度建曲目列表都会被调用**（选曲界面/主菜单就会跑），
    // 而且它在 **cocos GL 线程**上（建列表是渲染线程的事）⇒ 满足"碰 UI 必须在 GL 线程"。
    // 一旦插入成功，B3Dialog 内部自己会置位，不再重复。
    B3Dialog::Instance().OnUiTick();
    // W4 原生遮罩：同一个点位也用来装"每帧回调"。装不上（不是 GL 线程 / Director 还没建
    // Scheduler）就静默等下一次 —— 但**不能只指望这里**，所以 `BuildNativePage` 尾部还有一次。
    loading_veil::Install();
    struct SlowHookLog {
        std::chrono::steady_clock::time_point begin;
        unsigned int difficulty;
        ~SlowHookLog() {
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - begin).count();
            if (us > 5000) {
                ARC_LOGW("慢钩子 难度筛选 %.1f ms (difficulty=%u)", us / 1000.0, difficulty);
            }
        }
    } slow_log{t_begin, difficulty};
    // B1 观测点：这个钩子**每次引擎按难度建列表**都会被调用 —— 也就是"曲库重建"的
    // 可观测信号。B1 的关键问题正是"生成新谱后引擎到底会不会重建列表"：
    //   · 若生成→回选曲界面时这里又跑了一次 ⇒ 自制曲会**立刻**被追加进去，不重启就能看到；
    //   · 若一直只有启动那几次 ⇒ 必须找到"让引擎重建列表"的办法。
    // 计数 + 每次列表规模都打出来（Info 级，量很小），用于定性，不靠猜。
    static std::atomic<uint64_t> g_filter_calls{0};
    const auto call_no = g_filter_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    // B1 诊断：难度筛选只在"选曲界面建列表"时跑，此时曲库/注册表铁定已就绪 ——
    // 在这里问一次"自制曲在不在引擎注册表里"，读数才可信。
    if (call_no == 1) ReportRegistryCoverage();
    if (call_no == 1) CompareNewestGeneratedSong();
    const size_t incoming = IsValidRuntimeList(result)
                                ? static_cast<size_t>(result.end - result.begin)
                                : 0;
    // ★ 取证增强（2026-10-14，纯日志）：把"这次 difficulty 是哪首歌/哪些歌"一起打出来。
    //   需求方点名要"重新捕获游戏请求以获取精确元数据"，这条就是那个捕获点。
    //   算力代价：只有前 40 首会被取 id（`ReadSongId` 是一次内存读），列表通常几十到几百首，
    //   40 次的增量在 10 ms 量级（本钩子已有 >5 ms 慢日志在盯）。
    {
        std::lock_guard<std::mutex> lock(g_last_chart_mutex);
        std::string sample;
        if (IsValidRuntimeList(result)) {
            size_t taken = 0;
            for (const auto &item : EntriesOf(result)) {
                if (taken >= 40) break;
                std::string_view id;
                if (!ReadSongId(item.song, id)) continue;
                if (!sample.empty()) sample.push_back(',');
                sample.append(id);
                ++taken;
            }
            if (incoming > taken) sample += ",…";
        }
        ARC_LOGI("难度筛选第 %llu 次：difficulty=%u 传入 %zu 首｜当前记录 曲=%s 难度=%u｜列表前若干=%s",
                 static_cast<unsigned long long>(call_no), difficulty, incoming,
                 g_last_chart_song.empty() ? "(无)" : g_last_chart_song.c_str(),
                 static_cast<unsigned int>(g_last_chart_difficulty.load(std::memory_order_relaxed)),
                 sample.empty() ? "(空)" : sample.c_str());
    }

    // ★★ 2026-10-09 标签 bug 的正面修法（**必须在下面那些提前 return 之前**）：
    //   需求方实测：给 deinosphainein 选了 class-3 那一档，练习页显示成 FTR / 定数 10。
    //   真机日志坐实（`evidence/crash-1009b/ArcHelper-20261009-200506-29730.log`）：
    //     20:10:09.989  难度筛选第 45 次：difficulty=3 传入 4 首     ← 用户切到了 class-3 档
    //     20:10:13.869  SET：光标 = deinosphainein / FTR / 定数 10   ← 4 秒后练习页读到的是 2
    //   原因是"当前选中难度"当时只由 **chart path / play launcher** 两个钩子写，
    //   而"切难度"这一步只触发本钩子（引擎按难度重建列表）⇒ 记录停在旧值（或 FTR 兜底 2）。
    //   ⇒ 用本钩子把难度**校正回来**，但只认"当前这首曲确实在这次列表里"的情况
    //     （见 RememberDifficultyFromList 里的 present 判据）。
    if (IsValidRuntimeList(result)) RememberDifficultyFromList(difficulty, result);

    if (difficulty >= static_cast<unsigned int>(cfg::custom_charts::kDifficultyCount) ||
        !IsValidRuntimeList(result)) {
        return result;
    }

    bool custom_scope = ContainsCustomRuntimeSong(result) ||
                        CustomChartManager::Instance().HasSongs();
    if (!custom_scope) return result;

    // Keep custom songs inside the pack they were assigned to. Without this the
    // list of every pack contains every custom song (the engine's own set-based
    // filtering never sees them, because these entries are appended afterwards).
    const auto list_pack = DetectListPack(result);

    std::vector<RuntimeSongDifficultyPair> additions;
    for (const auto &song_id :
         CustomChartManager::Instance().ListSongIdsForDifficulty(static_cast<int>(difficulty))) {
        if (list_pack) {
            const auto song_pack = CustomChartManager::Instance().SetOfSong(song_id);
            if (!song_pack || *song_pack != *list_pack) continue;
        }
        const uintptr_t song = FindRuntimeSong(song_id);
        // ⚠️ 这里曾经少一个换行，把 `if (!NormalizeMissingDifficultySlots(...))`
        //    挤到了同一行（编译得过去，但可读性差、易漏看）—— 顺手修掉。
        if (!song || !IsCustomRuntimeSong(song) || ContainsRuntimeSong(result, song)) continue;
        if (!NormalizeMissingDifficultySlots(song, difficulty)) {
            ARC_LOGE("Invalid runtime difficulty layout for %s class %u",
                     song_id.c_str(),
                     difficulty);
            continue;
        }
        // In 6.16.2c the local-lock decision is made from difficulty +0xF0;
        // the song-level byd_local_unlock JSON field is not consulted here.
        if (!UnlockCustomDifficulty(song, difficulty)) {
            ARC_LOGE("Unable to unlock custom difficulty for %s class %u",
                     song_id.c_str(),
                     difficulty);
            continue;
        }
        additions.push_back({song, difficulty, 0});
    }
    if (additions.empty()) return result;

    const size_t old_count = result.begin ? static_cast<size_t>(result.end - result.begin) : 0;
    if (additions.size() > std::numeric_limits<size_t>::max() - old_count ||
        old_count + additions.size() > cfg::custom_charts::kMaxRuntimeDifficultyPairs) {
        ARC_LOGE("Runtime difficulty list capacity exceeded");
        return result;
    }
    const size_t new_count = old_count + additions.size();
    auto *merged = static_cast<RuntimeSongDifficultyPair *>(
        ::operator new(new_count * sizeof(RuntimeSongDifficultyPair)));
    if (old_count) std::memcpy(merged, result.begin, old_count * sizeof(*merged));
    std::ranges::copy(additions, merged + old_count);
    ::operator delete(result.begin);
    result = {merged, merged + new_count, merged + new_count};
    ARC_LOGI("Added %zu custom songs for difficulty %u",
             additions.size(), difficulty);
    // B1 自证：把"生成之后引擎是否重建了列表"记进账本（见 B1Proof.hpp）
    B1Proof::Instance().NoteEngineRebuild(difficulty, old_count, additions.size());
    return result;
}

// 选曲界面放试听时会 loadBGM（一次只为一首），这是"当前选中哪首"最可靠的信号。
// 曲绘钩子会被列表预加载污染（需求方实测：面板一直显示成另一首歌），所以这里也记一份。
// 注意引擎传进来的可能是 `file:///android_asset/songs/<id>/base.ogg`（实测就是这个形态），
// 所以按 "/songs/" 找而不是要求以 "songs/" 开头。
void RememberSelectedSongFromAudio(const char *path) {
    if (!path) return;
    const std::string_view view(path);
    constexpr std::string_view marker = "/songs/";
    size_t at = view.find(marker);
    if (at == std::string_view::npos) {
        if (view.starts_with("songs/")) {
            at = 0;
        } else {
            return;
        }
    }
    const std::string_view rest = view.substr(at + marker.size() - (at == 0 ? 1 : 0));
    const size_t slash = rest.find('/');
    if (slash == std::string_view::npos) return;
    const std::string_view file = rest.substr(slash + 1);
    if (file.find("base.") == std::string_view::npos) return;   // base.ogg / base.wav
    RememberSelectedSong(rest.substr(0, slash), SelectionSource::Audio);
}

// ---------------------------------------------------------------- 资产打开计时
//
// 用途：定位"从后台切回前台卡顿"（计划 A5）。只记**慢**的那些（>20 ms），
// 并每 200 次打一条汇总，避免把日志刷爆。日志级别是 Info（ARC_LOGD 不落盘），
// 所以用 WARN/INFO 两条：能定到位，又不像逐条 DEBUG 那样拖慢。
constexpr int kSlowOpenMs = 20;
constexpr uint64_t kOpenSummaryEvery = 200;
std::atomic<uint64_t> g_open_count{0};
std::atomic<uint64_t> g_open_total_us{0};
std::atomic<uint64_t> g_open_slow{0};

struct OpenTimer {
    const char *path;
    std::chrono::steady_clock::time_point begin;
    explicit OpenTimer(const char *p) : path(p), begin(std::chrono::steady_clock::now()) {}
    OpenTimer(const OpenTimer &) = delete;
    OpenTimer &operator=(const OpenTimer &) = delete;
    ~OpenTimer() {
        const auto us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - begin).count());
        g_open_total_us.fetch_add(us, std::memory_order_relaxed);
        if (us > static_cast<uint64_t>(kSlowOpenMs) * 1000) {
            g_open_slow.fetch_add(1, std::memory_order_relaxed);
            ARC_LOGW("慢资产 %.1f ms: %s", us / 1000.0, path ? path : "(null)");
        }
        const uint64_t n = g_open_count.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n % kOpenSummaryEvery == 0) {
            ARC_LOGI("资产统计：%llu 次，累计 %.1f ms，慢(>%d ms) %llu 次",
                     static_cast<unsigned long long>(n),
                     g_open_total_us.load(std::memory_order_relaxed) / 1000.0, kSlowOpenMs,
                     static_cast<unsigned long long>(
                         g_open_slow.load(std::memory_order_relaxed)));
        }
    }
};

void FmodLoadBgmHook(void *provider, const char *path, int channel) {    OpenTimer timer(path);
    RememberSelectedSongFromAudio(path);
    if (path) {
        const auto *source = CustomChartManager::Instance().ResolveAsset(path);
        if (source && !source->starts_with(cfg::custom_charts::kOfficialAssetPrefix)) {
            ARC_LOGI("FMOD remapped %s -> %s", path, source->c_str());
            CALL_ORIG(FmodLoadBgmHook, provider, source->c_str(), channel);
            return;
        }
    }
    CALL_ORIG(FmodLoadBgmHook, provider, path, channel);
}

// 读取**当前栈帧**的帧记录：[fp] = 上一帧 fp，[fp+8] = 返回地址。
// AArch64 上 `stp x29, x30, [sp, #N]` 存的就是这一对，所以 fp 链可以逐级回溯。
uintptr_t ReadFramePrevFp(uintptr_t frame) {
    uintptr_t value = 0;
    __asm__ volatile("ldr %0, [%1]" : "=r"(value) : "r"(frame));
    return value;
}

inline uintptr_t ReadFrameReturnAddress(uintptr_t frame) {
    return mem::Read<uintptr_t>(frame + sizeof(uintptr_t));
}

// B2：把"练习谱 / 源曲"这两个曲包的定义交给引擎。
//
// 为什么必须由模块**写入文件**（而不是只在内存里合并）：包定义来自
// `<root>/packs.json`，导入器在**导入快照**阶段读它、并进 packlist 交给引擎。
// 所以这个文件要么由需求方手放，要么由我们保证它存在 —— 后者才叫"开箱可用"。
//
// 合并语义：**合并进已有文件，不删别人的条目**。两个包的定义由本模块负责，
// 但需求方可能自己加过别的包、或改过这两个包的显示名 —— 所以：
//   · 文件里没有这个包  ⇒ 追加；
//   · 有、且是我们写的旧版本（`_packdef_version` 对不上）⇒ 刷新成新版；
//   · 有、且版本已是当前值 ⇒ 不动（尊重用户可能做过的改动）。
// `_packdef_version` 是本模块的内部标记，引擎不认识也不需要它（多余字段会被忽略）。
bool EnsurePracticePackFile() {
    const std::string root = ConfigManager::Instance().RootDir();
    if (root.empty()) return false;
    const std::string path = (std::filesystem::path(root) /
                              cfg::custom_charts::kPacksFileName).string();
    std::error_code ec;
    const bool exists = std::filesystem::is_regular_file(path, ec);

    Json merged;
    if (exists) {
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        const std::string text((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
        merged = Json::parse(text, nullptr, false);
        if (merged.is_discarded() || !merged.is_object() ||
            !merged.contains("packs") || !merged.at("packs").is_array()) {
            // 坏文件**不动**：宁可不写，也不要把别人的内容覆盖掉（C1 精神：别人的东西只读）。
            ARC_LOGW("packs.json 结构不对，跳过写入（%s）", path.c_str());
            return false;
        }
    } else {
        merged = Json::object();
        merged["packs"] = Json::array();
    }

    struct PackSpec {
        const char *id;
        const char *name;
        const char *description;
    };
    constexpr std::array<PackSpec, 2> kSpecs = {{
        {cfg::custom_charts::kPracticePackId, cfg::custom_charts::kPracticePackName,
         cfg::custom_charts::kPracticePackDescription},
        {cfg::custom_charts::kSourcePackId, cfg::custom_charts::kSourcePackName,
         cfg::custom_charts::kSourcePackDescription},
    }};

    const Json *current_version = nullptr;
    const auto version_it = merged.find("_packdef_version");
    if (version_it != merged.end() && version_it->is_number_integer()) {
        current_version = &*version_it;
    }
    const bool need_refresh =
        current_version == nullptr ||
        current_version->get<int>() != cfg::custom_charts::kPackDefinitionsVersion;

    Json &packs = merged.at("packs");
    size_t appended = 0;
    size_t refreshed = 0;
    for (const auto &spec : kSpecs) {
        const Json name = {{"en", spec.name}, {"ja", spec.name}, {"zh", spec.name}};
        const Json description = {
            {"en", spec.description}, {"ja", spec.description}, {"zh", spec.description}};
        // 与官方 World Extend 一族同形态（`is_extend_pack: true` = 曲目按单曲解锁；
        // 我们的曲子本来就是逐首生成的，不去碰引擎的解锁掩码）。
        Json entry = {
            {"id", spec.id},
            {"section", "arcaea"},
            {"plus_character", -1},
            {"is_extend_pack", true},
            {"name_localized", name},
            {"description_localized", description},
        };

        bool found = false;
        for (auto &pack : packs) {
            if (!pack.is_object()) continue;
            const auto id = pack.find("id");
            if (id == pack.end() || !id->is_string() ||
                id->get<std::string>() != spec.id) {
                continue;
            }
            found = true;
            if (need_refresh) {
                pack = std::move(entry);
                ++refreshed;
            }
            break;
        }
        if (!found) {
            packs.push_back(std::move(entry));
            ++appended;
        }
    }

    if (appended == 0 && refreshed == 0) return false;   // 已是最新，不写盘
    merged["_packdef_version"] = cfg::custom_charts::kPackDefinitionsVersion;

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        ARC_LOGW("packs.json 写不进去（%s）", path.c_str());
        return false;
    }
    out << merged.dump(2, ' ', false, Json::error_handler_t::replace) << "\n";
    ARC_LOGI("已写入曲包定义：%s（追加 %zu、刷新 %zu；版本 %d）", path.c_str(), appended,
             refreshed, cfg::custom_charts::kPackDefinitionsVersion);
    return true;
}

// 每个进程只尝试写一次（失败也不再刷屏）；真正的合并由导入器在快照阶段做。
std::atomic<bool> g_practice_pack_ensured{false};

void EnsurePracticePackOnce() {
    bool expected = false;
    if (!g_practice_pack_ensured.compare_exchange_strong(expected, true,
                                                         std::memory_order_acq_rel)) {
        return;
    }
    EnsurePracticePackFile();
    // B2：顺手把两张包瓦片准备好。**这是瓦片能不能画出来的唯一前提**：
    // 实测引擎会来要 `…/select_<包id>.png`（见下面的资产分支），拿不到就画空白。
    const std::string root = ConfigManager::Instance().RootDir();
    EnsurePackTileFile(root, cfg::custom_charts::kPracticePackId, PackTilePalette::kPractice);
    EnsurePackTileFile(root, cfg::custom_charts::kSourcePackId, PackTilePalette::kSource);
}


// B1 定位用：把 fp 链上的调用链打出来（最多 12 级），每级附带"模块内偏移"。
// 目的：上一轮是靠 find_function.py（按序言猜边界）猜调用者，猜错了；这里让
// **引擎自己**把调用链报出来（C4：实测优先于推定，且可复核）。
std::string DescribeCallChain(uintptr_t fp) {
    constexpr int kMaxFrames = 12;
    constexpr uintptr_t kMaxFrameSpan = 64 * 1024;
    std::string out;
    char buf[64];
    for (int i = 0; i < kMaxFrames && fp; ++i) {
        if ((fp & (sizeof(uintptr_t) - 1)) != 0 ||
            !mem::ProcMaps::IsReadable(fp, 2 * sizeof(uintptr_t))) {
            break;
        }
        const uintptr_t previous = ReadFramePrevFp(fp);
        const uintptr_t lr = ReadFrameReturnAddress(fp);
        std::snprintf(buf, sizeof(buf), " <- %p", reinterpret_cast<void *>(lr));
        out += buf;
        if (g_lib_base && lr >= g_lib_base) {
            std::snprintf(buf, sizeof(buf), "(+0x%zx)", lr - g_lib_base);
            out += buf;
        }
        if (previous <= fp || previous - fp > kMaxFrameSpan) break;
        fp = previous;
    }
    return out;
}

// 计划I · 引擎侧闸门的预检（每进程一次，落在本进程第一次资产打开上）。
//
// 为什么不能等到名册交付时再开闸（round-23 的教训，两条依据都是硬的）：
//   * 静态：搭档数组由 `0x19956ac` 建立（数据装载 `0x885128` 里的一跳，一次锁
//     全局 `0x1ba8880`），它遍历 id 0..99、按 `Partner::Init` 的跳板表决定每个 id
//     造不造得出来 —— 闸门读的就是这张表，而且**只在这一次读**；
//   * 实测：`char/characters.json` 是选人页才懒读的（round-23 平板日志里那条
//     调用链 `…+0x14a094c ← +0x185207c ← +0x875b5c`，距开机 11.9 秒）。
//   ⇒ 名册送到引擎时数组早就建完了，那一格改成什么都不会有人再读。
// 所以：**在引擎还没开始装载之前**自己去读那份官方名册、把合并跑一遍，
// 合并过了才开闸；开闸之后交付路径就不允许再交回官方名册（用预检那份兜底），
// 否则就是"数组里有这个 id、名册里没有"⇒ `0x14a0a8c` 那次不判空的取值。
void ArmPartnerGateOnce(AAssetManager *manager, int mode) {
    // 引擎基址还没量到 ⇒ 这一轮不做，留给下一次资产打开（闸门晚开只是角色不出现，
    // 早开错版本才是事故）。
    if (!g_lib_base) return;
    static std::atomic<bool> attempted{false};
    if (attempted.exchange(true, std::memory_order_relaxed)) return;
    auto &partners = CustomPartners::Instance();
    if (!partners.Enabled() || !g_open_original) return;
    AAsset *asset = g_open_original(manager, cfg::partners::kRosterAssetPath.data(), mode);
    if (!asset) {
        ARC_LOGW("闸门预检：官方 %s 打不开 ⇒ 闸门不开（角色不出现，游戏行为与官方一致）",
                 cfg::partners::kRosterAssetPath.data());
        return;
    }
    const auto official = ReadOfficialAsset(asset);
    if (g_close_original) g_close_original(asset);
    if (!official) {
        ARC_LOGW("闸门预检：官方 %s 一个字节都没读到 ⇒ 闸门不开",
                 cfg::partners::kRosterAssetPath.data());
        return;
    }
    partners.ArmGateFromOfficial(
        std::string_view(reinterpret_cast<const char *>(official->data()), official->size()),
        g_lib_base, "开机第一次资产打开");
}

AAsset *OpenHook(AAssetManager *manager, const char *filename, int mode) {
    // ★ 缓存 AAssetManager：`IsKnownSongId` 要用它去读官方 songlist 建 id 集合。
    //   本文件里只有这里能拿到 manager（见"song id 解析器"一节的说明）。
    RememberAssetManager(manager);
    OpenTimer timer(filename);
    if (!g_open_original) return nullptr;
    if (!filename) return g_open_original(manager, filename, mode);

    ARC_LOGD("AAssetManager_open %s", filename);

    // 计划I · 闸门预检：趁引擎还没建立搭档数组，先把官方名册自己读一遍、合并、验过，
    // 通过了才改那一格跳板字节（为什么必须在这里，见函数注释里的两条依据）。
    ArmPartnerGateOnce(manager, mode);

    // B2 定位：把引擎对**曲包瓦片贴图**的请求原样记下来。
    //
    // 为什么需要（实测教训）：静态反汇编只能看到"引擎会拼 `songs/pack/select_<包id>.png`"
    // 这一段（`0xC23328`），但**实际请求的字符串**（有没有 `1080_` 前缀、有没有 `assets/`、
    // 大小瓦片分别叫什么）无法从那段代码断定；而模块日志里此前 `songs/pack/` 一条都没有
    // ⇒ 连"引擎到底来不来要"都不确定。所以直接把真实请求打出来，按它喂资源（C4）。
    if (std::string_view(filename).find("pack") != std::string_view::npos) {
        static std::atomic<int> g_pack_asset_logs{0};
        if (g_pack_asset_logs.fetch_add(1, std::memory_order_relaxed) < 24) {
            ARC_LOGI("B2 定位：引擎请求包相关资产 %s", filename);
        }
    }

    const std::string_view path(filename);
    auto &charts = CustomChartManager::Instance();

    // B2：练习曲包的瓦片贴图。
    //
    // 为什么在这里拦（实测依据）：引擎给包瓦片拼的路径有 4 种变体，它**依次都试**
    // （模块日志 `B2 定位` 原样记下过）：`songs/pack/1080/select_<id>.png`、
    // `Resources/songs/pack/1080/select_<id>.png`、`songs/pack/1080_select_<id>.png`、
    // `songs/pack/select_<id>.png`。官方 APK 里当然没有我们的包图 ⇒ 瓦片画成空白，
    // 用户看到的现象就是"界面上没有这个包"。这里对**任意变体**返回我们自己生成的那张，
    // 瓦片就出来了（包定义与曲子归属早就是对的）。
    // B2：练习谱 / 源曲 两个包的瓦片贴图（见 EnsurePracticePackOnce 的说明）。
    for (const auto &pack_id : {cfg::custom_charts::kPracticePackId,
                                cfg::custom_charts::kSourcePackId}) {
        if (!IsManagedPackTilePath(path, pack_id)) continue;
        const std::string tile_path =
            (std::filesystem::path(ConfigManager::Instance().RootDir()) /
             ("pack-tile-" + std::string(pack_id) + ".png")).string();
        const auto bytes = ReadFileCached(tile_path);
        if (!bytes) {
            ARC_LOGW("曲包瓦片：贴图文件不在（%s），本变体按官方资产处理", tile_path.c_str());
            break;
        }
        // 载体（AAsset 句柄）必须**真实存在**：AAssetManager 里没有我们的文件，
        // 直接 open 会拿到 nullptr（实测第一版就是这样，四条 WARN 全是"拿不到载体"）。
        // 这里借一张**存在的**官方瓦片当载体，再把内容换成我们的字节 ——
        // 与曲库合并（songlist）用的是同一手法：句柄来自真实资产，内容由我们提供。
        constexpr std::array<const char *, 4> kCarriers = {
            "songs/pack/1080_select_base.png",
            "songs/pack/1080/select_base.png",
            "songs/pack/select_base.png",
            "songs/pack/1080_select_extend_4.png",
        };
        AAsset *asset = nullptr;
        for (const char *carrier : kCarriers) {
            asset = g_open_original(manager, carrier, mode);
            if (asset) break;
        }
        if (!asset) {
            ARC_LOGW("曲包瓦片：借不到载体资产，本次按官方资产处理（%s）", filename);
            break;
        }
        {
            std::scoped_lock lock(g_assets_mutex);
            g_assets[asset] = {bytes, 0, std::string(path)};
            g_asset_paths[asset] = std::string(path);
        }
        ARC_LOGI("曲包瓦片：已提供 %s（包 %s，来自 %s）", filename, pack_id,
                 tile_path.c_str());
        return asset;
    }

    if (path == cfg::custom_charts::kSonglistAssetPath) {
        // B1 自定位：把**真实读取曲库的调用点**打出来（每次进程只记前几条）。
        // 用途：上一轮把 `songlist_asset_loader_caller` 之外的那条路（启动时的
        // 静态初始化）当成了"装载器"，结果钩错了函数。记下调用点就能直接反查
        // "到底是谁在读曲库"，不用再靠边界推定工具猜。
        static std::atomic<int> g_songlist_open_logs{0};
        if (g_songlist_open_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
            const uintptr_t caller =
                reinterpret_cast<uintptr_t>(__builtin_return_address(0));
            uintptr_t frame = 0;
            __asm__ volatile("mov %0, x29" : "=r"(frame));
            const std::string chain = DescribeCallChain(frame);
            if (g_lib_base) {
                ARC_LOGI("B1 定位：引擎读 %s 的调用点 = %p（模块内偏移 0x%zx）；调用链%s",
                         filename, reinterpret_cast<void *>(caller),
                         caller >= g_lib_base ? caller - g_lib_base : 0, chain.c_str());
            } else {
                ARC_LOGI("B1 定位：引擎读 %s 的调用点 = %p；调用链%s", filename,
                         reinterpret_cast<void *>(caller), chain.c_str());
            }
        }
        AAsset *asset = g_open_original(manager, filename, mode);
        if (!asset || !IsParserCaller(reinterpret_cast<uintptr_t>(__builtin_return_address(0)))) {
            TrackAssetPath(asset, path);
            return asset;
        }
        const auto official = ReadOfficialAsset(asset);
        if (!official) {
            ARC_LOGE("Failed to read official songlist");
            g_close_original(asset);
            asset = g_open_original(manager, filename, mode);
            TrackAssetPath(asset, path);
            return asset;
        }

        // Reuse the previous merge when the official bytes are unchanged -- the
        // official songlist is a fixed APK asset, so this normally hits every
        // time after the first open.
        std::shared_ptr<std::vector<uint8_t>> bytes;
        {
            std::scoped_lock lock(g_songlist_cache_mutex);
            if (g_songlist_cache &&
                g_songlist_cache->size() == official->size() &&
                std::memcmp(g_songlist_cache->data(), official->data(), official->size()) == 0) {
                bytes = g_songlist_cache;
            }
        }

        if (!bytes) {
            std::string error;
            const std::string merged = charts.MergeSonglist(
                std::string_view(reinterpret_cast<const char *>(official->data()), official->size()), error);
            if (merged.empty()) {
                ARC_LOGE("Songlist merge failed: %s", error.c_str());
                g_close_original(asset);
                asset = g_open_original(manager, filename, mode);
                TrackAssetPath(asset, path);
                return asset;
            }
            // ★ 空表短路的落地（2026-10-23，v2base）：合并结果与官方字节**逐字节相同**
            //   （一张练习谱都没有、或谱全被隐藏时必然如此）⇒ 连虚拟化用的 1 MB 内存副本
            //   都不建，把官方曲库原样交回，让引擎读它自己的文件。
            //   判据用 memcmp 而不是只比长度：本分支交回的是"引擎自己的曲库"，内容必须
            //   一个字都不差；packlist 那边（下面 `merged.size() == official->size()`）
            //   只比了长度，本轮没去动它的行为，只补了"读尽的句柄要重开"这一条。
            //   日志留一条 Info：真机对照"有没有改写曲库"就看这行和下面那行谁会出现在
            //   选曲界面建列表之前 —— 出现这行 = 我们没碰引擎曲库；出现 Serving merged
            //   songlist = 确实并了自定义曲。
            if (merged.size() == official->size() &&
                std::memcmp(merged.data(), official->data(), official->size()) == 0) {
                ARC_LOGI("曲库无事可并：官方 songlist 原样交回（%zu 字节，未改写）",
                         official->size());
                asset = ServeOfficialAssetFresh(manager, asset, filename, mode);
                TrackAssetPath(asset, path);
                return asset;
            }
            bytes = std::make_shared<std::vector<uint8_t>>(merged.begin(), merged.end());
            {
                std::scoped_lock lock(g_songlist_cache_mutex);
                g_songlist_cache = bytes;
            }
            ARC_LOGI("Serving merged songlist (%zu -> %zu bytes)", official->size(), bytes->size());
        }

        {
            std::scoped_lock lock(g_assets_mutex);
            g_assets[asset] = {std::move(bytes), 0, std::string(path)};
            g_asset_paths[asset] = std::string(path);
        }
        return asset;
    }

    // Pack registry: custom songs may name a set of their own (`set` in the
    // package metadata). Sets the official registry does not know about get
    // their display entry appended here, so they show up as a real pack
    // instead of an unnamed group. The switch is `<root>/packs.json` itself:
    // with no such file the merge is a no-op and the official asset is served
    // untouched, byte for byte.
    if (path == cfg::custom_charts::kPacklistAssetPath) {
        // B2：引擎（以及随后的导入器快照）要读包定义之前，先保证我们的练习包定义存在
        // —— 这一行就是"练习谱有自己的曲包"的前提条件：包定义缺了，曲子会被归进一个
        // 引擎不认识的 set，界面上不会有那个包的瓦片。
        EnsurePracticePackOnce();
        AAsset *asset = g_open_original(manager, filename, mode);
        if (!asset) {
            TrackAssetPath(asset, path);
            return asset;
        }
        const auto official = ReadOfficialAsset(asset);
        if (!official) {
            ARC_LOGE("Failed to read official packlist");
            asset = ServeOfficialAssetFresh(manager, asset, filename, mode);
            TrackAssetPath(asset, path);
            return asset;
        }
        std::string error;
        const std::string merged = charts.MergePacklist(
            std::string_view(reinterpret_cast<const char *>(official->data()), official->size()),
            error);
        if (merged.empty()) {
            ARC_LOGE("Packlist merge failed: %s", error.c_str());
            asset = ServeOfficialAssetFresh(manager, asset, filename, mode);
            TrackAssetPath(asset, path);
            return asset;
        }
        if (merged.size() == official->size()) {
            // 无事可并 —— 上面已经把这条 AAsset 读到 EOF 了，必须重开再交回，
            // 否则引擎拿到的是一个"读完位置的句柄"，下一次 read 直接给 0 字节。
            asset = ServeOfficialAssetFresh(manager, asset, filename, mode);
            TrackAssetPath(asset, path);
            return asset;
        }
        auto bytes = std::make_shared<std::vector<uint8_t>>(merged.begin(), merged.end());
        {
            std::scoped_lock lock(g_assets_mutex);
            g_assets[asset] = {std::move(bytes), 0, std::string(path)};
            g_asset_paths[asset] = std::string(path);
        }
        // 读数说明（别被吓到）：这条日志里 `merged` **比 `official` 小是正常的**。
        // 官方 `packlist` 在 APK 里是带缩进的 21993 字节，而合并走
        // `nlohmann::dump(-1, ' ')` ⇒ **紧凑重排**成 11043 字节，再追加我们的包
        // （+183 字节）= 11226。已在本机用同一份 JSON 复算过，三个数完全对上
        // （复算过程见交接文档 §4D）。所以"变小"是排版差异，不是丢包。
        // B2 定位：包列表的可见性规则还未知（实测：包定义交上去了，但界面不画我们的包）。
        // 先把"谁在读 packlist、以及我们追加后的**包条数**"记下来 —— 与 B1 同一招：
        // 让证据来自引擎自己，而不是猜函数边界。
        {
            static std::atomic<int> g_packlist_read_logs{0};
            if (g_packlist_read_logs.fetch_add(1, std::memory_order_relaxed) < 4) {
                const uintptr_t caller =
                    reinterpret_cast<uintptr_t>(__builtin_return_address(0));
                uintptr_t frame = 0;
                __asm__ volatile("mov %0, x29" : "=r"(frame));
                const Json parsed = Json::parse(merged, nullptr, false);
                size_t pack_count = 0;
                bool ours_present = false;
                if (!parsed.is_discarded() && parsed.is_object() &&
                    parsed.contains("packs") && parsed.at("packs").is_array()) {
                    const Json &packs = parsed.at("packs");
                    pack_count = packs.size();
                    for (const auto &pack : packs) {
                        if (!pack.is_object()) continue;
                        const auto id = pack.find("id");
                        if (id != pack.end() && id->is_string() &&
                            id->get<std::string>() == cfg::custom_charts::kPracticePackId) {
                            ours_present = true;
                        }
                    }
                }
                ARC_LOGI("B2 定位：引擎读 songs/packlist 的调用点 = %p（模块内偏移 0x%zx）；"
                         "合并后 %zu 个包，含我们的包=%s；调用链%s",
                         reinterpret_cast<void *>(caller),
                         g_lib_base && caller >= g_lib_base ? caller - g_lib_base : 0,
                         pack_count, ours_present ? "是" : "否",
                         DescribeCallChain(frame).c_str());
            }
        }
        ARC_LOGI("Serving merged packlist (%zu -> %zu bytes)", official->size(),
                 merged.size());
        return asset;
    }

    // 计划I 阶段2 · 新增角色的名册合并（CustomPartners）。
    //
    // 为什么这条通道不需要新钩子：静态闭合到 `AAssetManager_open` —— 名册装载函数
    // `0x875b5c`（路径串 VA `0x51edcf` 的唯一取值点 `0x875bec`）取内容的最后一跳
    // `0x105f0f4` 就是我们 PLT hook 的这个函数，与曲库 `songs/songlist` 用的
    // 是同一个单例的同一个槽（+0x28）。
    //
    // 与曲库那条的两处不同：
    //   * **不做整体重排**，只在官方文本的最后一个 `]` 之前插我们的记录 ⇒
    //     官方那 99 条字节一个都不动（曲库/packlist 那边 dump 过，引擎吃得下，
    //     但名册没有实测证据，把风险面压到最小）；
    //   * **不带 IsParserCaller 守卫**：曲库那条要防的是"非解析器读取也被改写 +
    //     digest 校验"，名册这边合并结果对任何读取者都同样成立（就是一份更大的名册）。
    if (path == cfg::partners::kRosterAssetPath) {
        auto &partners = CustomPartners::Instance();
        // 自定位（每进程最多 4 条）：名册究竟是不是从这个串进来的、由谁读的。
        // 手册 §8 把这条记为"静态没闭合到字符串本身"的三件事之一，日志一 grep 就有。
        static std::atomic<int> g_roster_open_logs{0};
        if (g_roster_open_logs.fetch_add(1, std::memory_order_relaxed) < 4) {
            uintptr_t frame = 0;
            __asm__ volatile("mov %0, x29" : "=r"(frame));
            const uintptr_t caller =
                reinterpret_cast<uintptr_t>(__builtin_return_address(0));
            ARC_LOGI("名册定位：引擎读 %s 的调用点 = %p（模块内偏移 0x%zx）；调用链%s",
                     filename, reinterpret_cast<void *>(caller),
                     g_lib_base && caller >= g_lib_base ? caller - g_lib_base : 0,
                     DescribeCallChain(frame).c_str());
        }
        AAsset *asset = g_open_original(manager, filename, mode);
        if (!asset || !partners.Enabled()) {
            TrackAssetPath(asset, path);
            return asset;
        }
        const auto official = ReadOfficialAsset(asset);
        if (!official) {
            ARC_LOGE("名册合并：读不到官方 %s", filename);
            asset = ServeOfficialAssetFresh(manager, asset, filename, mode);
            TrackAssetPath(asset, path);
            return asset;
        }
        const std::string_view official_text(
            reinterpret_cast<const char *>(official->data()), official->size());
        std::string error;
        std::string delivered = partners.MergeRoster(official_text, error);
        // 等长交付 ⇒ "有没有并进去"只能逐字节比，不能比长度。
        const bool merged_something =
            !delivered.empty() &&
            !(delivered.size() == official->size() &&
              std::memcmp(delivered.data(), official->data(), official->size()) == 0);
        if (!merged_something) {
            // 实时合并没产出（失败，或官方名册本来就有这个 id）。闸门是开机预检时
            // 打开的，而开闸的唯一前提就是"预检那次合并成功过"——那种情况下交回官方
            // 名册等于"搭档数组里有这个 id、名册里没有"，正是 `0x14a0a8c` 那次
            // 不判空的取值（tombstone_25）。预检那份逐字节对得上就用它兜底。
            std::string cached;
            if (partners.CachedRoster(official_text, cached)) {
                ARC_LOGW("名册合并这次没产出（%s）⇒ 改用开机预检那份（%zu 字节，闸门已开，"
                         "不能交回官方）",
                         error.empty() ? "官方名册里没有可追加的" : error.c_str(),
                         cached.size());
                delivered = std::move(cached);
            } else {
                // 没预检过 = 闸门没开 = 数组里根本没有这个 id ⇒ 交回官方只是角色不出现。
                ARC_LOGI("名册无事可并：官方 characters.json 原样交回（%zu 字节，未改写；%s）",
                         official->size(),
                         error.empty() ? "官方已有这个 id 或没有可腾的空白" : error.c_str());
                asset = ServeOfficialAssetFresh(manager, asset, filename, mode);
                TrackAssetPath(asset, path);
                return asset;
            }
        }
        auto bytes = std::make_shared<std::vector<uint8_t>>(delivered.begin(), delivered.end());
        {
            std::scoped_lock lock(g_assets_mutex);
            g_assets[asset] = {std::move(bytes), 0, std::string(path)};
            g_asset_paths[asset] = std::string(path);
        }
        ARC_LOGI("名册合并：已提供合并版 %s（%zu → %zu 字节）", filename, official->size(),
                 delivered.size());
        // 一次性只读自证（round-23 复盘加）：**交付一致 ≠ 引擎认下来** —— 上一轮就死在
        // 这一步（名册读到了、日志一条 WARN 都没有、选人页仍然没有新角色）。名册装载发生
        // 在本次返回之后，所以延后两次采样。全程只读、每步先验权限（见
        // `CustomPartners::ProbeRosterContainer`）；每进程只排一次，最多各两轮日志
        // （名册一份、锁头的两个条件各一份）。
        static std::atomic<bool> g_roster_probe_scheduled{false};
        if (!g_roster_probe_scheduled.exchange(true, std::memory_order_relaxed)) {
            const uintptr_t probe_base = g_lib_base;
            std::thread([probe_base] {
                using namespace std::chrono_literals;
                std::this_thread::sleep_for(1200ms);
                CustomPartners::Instance().ProbeRosterContainer(probe_base, "开机后 1.2s");
                CustomPartners::Instance().ProbeLockSources(probe_base, "开机后 1.2s");
                std::this_thread::sleep_for(2500ms);
                CustomPartners::Instance().ProbeRosterContainer(probe_base, "开机后 3.7s");
                CustomPartners::Instance().ProbeLockSources(probe_base, "开机后 3.7s");
            }).detach();
        }
        return asset;
    }

    // 计划I 阶段2 · 我们角色的立绘/头像（官方包里根本没有这张图）。
    //
    // 按**目录 + 文件名**认领三个槽位（`CustomPartners.cpp` 的 `ParsePartnerArtName`）：
    // `char/NN_mp.png` 选人页立绘卡、`char/NN_icon.png` 头像、`char/1080/NN.png` 详情立绘
    // （1800×1800；真机 2026-10-24 日志证明引擎确实按第三条来要图，当时我们把 `_mp` 的字节
    // 顶了上去 ⇒ 需求方看到的「立绘里角色偏左上角」）。载体也照曲包瓦片那条借（`char/0_mp.png`
    // 实测存在，申报长度用我们自己的字节数，与载体大小无关）。
    if (const auto art = CustomPartners::Instance().MatchArt(path)) {
        constexpr std::array<const char *, 3> kCarriers = {
            "char/0_mp.png",
            "char/0_icon.png",
            "char/unknown_icon.png",
        };
        AAsset *asset = nullptr;
        for (const char *carrier : kCarriers) {
            asset = g_open_original(manager, carrier, mode);
            if (asset) break;
        }
        if (!asset) {
            ARC_LOGW("角色图：借不到载体资产，本次按官方资产处理（%s）", filename);
        } else {
            {
                std::scoped_lock lock(g_assets_mutex);
                g_assets[asset] = {art.bytes, 0, std::string(path)};
                g_asset_paths[asset] = std::string(path);
            }
            ARC_LOGI("角色图：已提供 %s（角色 id %d，%zu 字节）", filename,
                     art.character_id, art.bytes->size());
            return asset;
        }
    }

    const std::string *source = charts.ResolveAsset(path);
    if (!source) {
        // 官谱：选曲界面加载曲绘时顺手记下"当前选中的是哪首"（练习面板要用）。
        // 形如 songs/<id>/1080_base.jpg 或 songs/<id>/base.jpg。
        if (path.starts_with(cfg::custom_charts::kSongsPrefix) &&
            (path.ends_with(".jpg") || path.ends_with(".png") || path.ends_with(".jpeg"))) {
            const std::string_view rest = path.substr(cfg::custom_charts::kSongsPrefix.size());
            const size_t slash = rest.find('/');
            if (slash != std::string_view::npos) {
                const std::string_view dir = rest.substr(0, slash);
                const std::string_view file = rest.substr(slash + 1);
                if (file.find("base") != std::string_view::npos ||
                    file.find("jacket") != std::string_view::npos) {
                    RememberSelectedSong(dir, SelectionSource::Jacket);
                }
            }
        }
        AAsset *asset = g_open_original(manager, filename, mode);
        TrackAssetPath(asset, path);
        return asset;
    }
    if (source->starts_with(cfg::custom_charts::kOfficialAssetPrefix)) {
        AAsset *asset = g_open_original(manager,
                                        source->c_str() + cfg::custom_charts::kOfficialAssetPrefix.size(),
                                        mode);
        TrackAssetPath(asset, path);
        return asset;
    }

    const auto bytes = ReadFileCached(*source);
    if (!bytes) {
        ARC_LOGE("Failed to read %s -> %s", filename, source->c_str());
        return nullptr;
    }
    AAsset *asset = g_open_original(manager, cfg::custom_charts::kSonglistAssetPath.data(), mode);
    if (!asset) {
        return nullptr;
    }
    {
        std::scoped_lock lock(g_assets_mutex);
        g_assets[asset] = {bytes, 0, std::string(path)};
        g_asset_paths[asset] = std::string(path);
    }
    if (charts.IsCustomChartPath(path)) {
        CustomChartGameplaySession::Instance().OnCustomChartMapped(path);
    }
    // 逐条 "Mapped" 会写几百行（切一次界面就几百个曲绘）⇒ 改成每 100 条汇总一次，
    // 既保留可观测性，又不在主线程上做几百次文件日志写盘（计划 A5）。
    {
        static std::atomic<uint64_t> s_mapped{0};
        static std::atomic<uint64_t> s_mapped_bytes{0};
        const uint64_t n = s_mapped.fetch_add(1, std::memory_order_relaxed) + 1;
        const uint64_t total =
            s_mapped_bytes.fetch_add(bytes->size(), std::memory_order_relaxed) + bytes->size();
        if (n % 100 == 0) {
            ARC_LOGI("自制资产映射汇总：%llu 个，累计 %.1f MB（最近一个 %s，%zu B）",
                     static_cast<unsigned long long>(n), total / 1048576.0, filename,
                     bytes->size());
        }
    }
    return asset;
}

AAssetDir *OpenDirHook(AAssetManager *manager, const char *dirname) {
    if (!g_open_dir_original) return nullptr;
    if (!dirname) return g_open_dir_original(manager, dirname);

    auto entries = CustomChartManager::Instance().ListAssetDirectory(dirname);
    if (entries.empty()) return g_open_dir_original(manager, dirname);

    auto directory = std::make_unique<VirtualDirectory>();
    directory->entries = std::move(entries);
    auto *handle = reinterpret_cast<AAssetDir *>(directory.get());
    {
        std::scoped_lock lock(g_assets_mutex);
        g_directories.emplace(handle, std::move(directory));
    }
    ARC_LOGI("Mapped directory %s", dirname);
    return handle;
}

const char *NextFileNameHook(AAssetDir *asset_dir) {
    {
        std::scoped_lock lock(g_assets_mutex);
        const auto it = g_directories.find(asset_dir);
        if (it != g_directories.end()) {
            auto &directory = *it->second;
            if (directory.position >= directory.entries.size()) return nullptr;
            return directory.entries[directory.position++].c_str();
        }
    }
    return g_next_file_name_original ? g_next_file_name_original(asset_dir) : nullptr;
}

void CloseDirHook(AAssetDir *asset_dir) {
    bool virtual_directory = false;
    {
        std::scoped_lock lock(g_assets_mutex);
        virtual_directory = g_directories.erase(asset_dir) != 0;
    }
    if (virtual_directory) return;
    if (g_close_dir_original) g_close_dir_original(asset_dir);
}

// 门判假时的退路：按登记的逻辑路径**重新开一条官方句柄**（`ReadOfficialAsset` 已经把原句柄
// 读到 EOF，位置不归零 ⇒ 必须重开，见 `ServeOfficialAssetFresh` 的注释），让 libc 把原版字节
// 写进引擎给的缓冲区。名册那条因此最多退化成"没有新角色"，绝不再交 -1 出去。
// 自制资产挂在"载体"名下，载体路径开出来的是官方的另一份文件，长度也对不上 —— 但那是
// #15 那条老路早已存在的行为，本次只保证一件事：**不再返回 -1 制造空表**。
int ServeOfficialBytes(const std::string &logical_path, void *buffer, size_t count) {
    AAssetManager *manager = nullptr;
    {
        std::scoped_lock lock(g_asset_manager_mutex);
        manager = g_asset_manager;
    }
    if (!manager || !g_open_original || !g_read_original || !buffer || logical_path.empty()) {
        return -1;
    }
    AAsset *official = g_open_original(manager, logical_path.c_str(), AASSET_MODE_BUFFER);
    if (!official) return -1;
    const int result = g_read_original(official, buffer, count);
    if (g_close_original) g_close_original(official);
    return result;
}

int ReadHook(AAsset *asset, void *buffer, size_t count) {
    std::string logical_path;
    bool virtual_asset = false;
    int virtual_result = -1;
    // ★ 2026-10-24（round-23 真机复盘，取证见 evidence/round23/报告.md §6）：
    //   这条线以前**一条日志都不写**（#15 / P0），2026-10-20 补了观测但行为没变 —— 门判假就把
    //   -1 交给引擎。真机证明"返回 -1"本身才是那颗雷：引擎全库只有一个 `AAsset_read` 调用点，
    //   它按 `AAsset_getLength` 报回来的长度分配、且"读到的 < 报的"直接判整份资产失败，
    //   名册于是变成空表，后面一次查表拿到空哨兵 ⇒ 原生崩溃（tombstone_25，故障地址 0x5c）。
    //   现在两步：①先作废权限缓存再看一次（快照里没有刚 mmap 的新区域是这个门唯一的误判来源，
    //   药方和 SettingsPage 的 `RawReadU64` 一样，且只在已经判假时催，不动热路径）；
    //   ②仍然判不可写 ⇒ **交回官方那份字节**（重新开一条位置归零的句柄让 libc 写），
    //   最坏退化成"我们的功能没生效"，绝不再交 -1。
    uintptr_t unwritable_addr = 0;
    size_t unwritable_n = 0;
    size_t unwritable_remaining = 0;
    {
        std::scoped_lock lock(g_assets_mutex);
        const auto it = g_assets.find(asset);
        if (it != g_assets.end()) {
            virtual_asset = true;
            logical_path = it->second.logical_path;
            if (buffer && it->second.data) {
                const size_t remaining = it->second.position < it->second.data->size()
                                             ? it->second.data->size() - it->second.position : 0;
                const size_t n = std::min(count, remaining);
                const uintptr_t target = reinterpret_cast<uintptr_t>(buffer);
                bool writable = n == 0 || mem::ProcMaps::IsWritable(target, n);
                if (!writable) {
                    mem::ProcMaps::InvalidatePermissionCache();
                    writable = mem::ProcMaps::IsWritable(target, n);
                    if (!writable) {
                        unwritable_addr = target;
                        unwritable_n = n;
                        unwritable_remaining = remaining;
                    }
                }
                if (writable) {
                    if (n) std::memcpy(buffer, it->second.data->data() + it->second.position, n);
                    it->second.position += n;
                    virtual_result = static_cast<int>(n);
                }
            }
        } else if (const auto path_it = g_asset_paths.find(asset); path_it != g_asset_paths.end()) {
            logical_path = path_it->second;
        }
    }
    // 日志放在锁**外面**：`ARC_LOGW` 会写文件，不该持着全局资产表锁做 I/O。
    if (unwritable_n) {
        // 这条 WARN 只在"门作废缓存重试之后仍然判假"时出现：它出现的次数就是我们没能生效的
        // 次数。限量，免得真把它刷成性能问题。
        static std::atomic<int> g_unwritable_logs{0};
        const bool talk =
            g_unwritable_logs.fetch_add(1, std::memory_order_relaxed) < 4;
        if (talk) {
            int head_perms = 0;
            int tail_perms = 0;
            const bool head_found =
                mem::ProcMaps::GetPermissions(unwritable_addr, head_perms);
            const bool tail_found =
                mem::ProcMaps::GetPermissions(unwritable_addr + unwritable_n - 1, tail_perms);
            ARC_LOGW("虚拟化读取改交官方资产：%s ｜ 目标 %p 判为不可写 ｜ 要读 %zu 字节 ｜ 剩余 %zu ｜ "
                     "首字节%s（权限%c%c%c）｜ 末字节%s（权限%c%c%c）｜ 申报长度 %zd",
                     logical_path.c_str(), reinterpret_cast<void *>(unwritable_addr),
                     unwritable_n, unwritable_remaining, head_found ? "有映射" : "无映射",
                     head_found && (head_perms & PROT_READ) ? 'r' : '-',
                     head_found && (head_perms & PROT_WRITE) ? 'w' : '-',
                     head_found && (head_perms & PROT_EXEC) ? 'x' : '-',
                     tail_found ? "有映射" : "无映射",
                     tail_found && (tail_perms & PROT_READ) ? 'r' : '-',
                     tail_found && (tail_perms & PROT_WRITE) ? 'w' : '-',
                     tail_found && (tail_perms & PROT_EXEC) ? 'x' : '-',
                     g_length_original ? g_length_original(asset) : 0);
        }
        return ServeOfficialBytes(logical_path, buffer, count);
    }
    if (virtual_asset) {
        CustomChartGameplaySession::Instance().OnAssetRead(logical_path);
        return virtual_result;
    }
    const int result = g_read_original ? g_read_original(asset, buffer, count) : -1;
    if (!logical_path.empty()) {
        CustomChartGameplaySession::Instance().OnAssetRead(logical_path);
    }
    return result;
}

off_t LengthHook(AAsset *asset) {
    {
        std::scoped_lock lock(g_assets_mutex);
        const auto it = g_assets.find(asset);
        if (it != g_assets.end() && it->second.data)
            return static_cast<off_t>(it->second.data->size());
    }
    return g_length_original ? g_length_original(asset) : 0;
}

void CloseHook(AAsset *asset) {
    {
        std::scoped_lock lock(g_assets_mutex);
        g_assets.erase(asset);
        g_asset_paths.erase(asset);
    }
    if (g_close_original) g_close_original(asset);
}

} // namespace

// 模块记下的"当前选中曲目"，供练习面板的"删掉当前选中的谱面"使用
// （与「添加练习曲」同一个信号：都是引擎自己报出来的那首）。
// ★ 2026-10-19：与 `LastSelection` 走**同一条采用规则** —— 删除流程要是挑错了曲，
//   删掉的就是别人家的谱面，比显示错严重得多。
std::string AssetVirtualizer::LastSelectedSongId() const {
    if (!g_last_chart_valid.load(std::memory_order_acquire)) return {};
    std::lock_guard<std::mutex> lock(g_last_chart_mutex);
    std::string adopted;
    uint32_t adopted_source = 0;
    if (AdoptedSelectionLocked(adopted, adopted_source)) return adopted;
    return g_last_chart_song;
}

// ★ 「曲 + 难度」一起读 —— **与 Java 那条 `nativeCurrentSelection` 链共用同一份状态**。
//
// 为什么要这个（需求方 2026-10-06 的问题："光标能不能和悬浮窗一样判断"）：
//   悬浮窗的"当前选中"读的是 `g_last_chart_song|g_last_chart_difficulty`；
//   原生页签如果自己另读一份，两边就可能显示不一致。
//   所以这里把它做成**唯一入口**：JNI 导出与原生 UI 都调它。
//
// ⚠️ 调用方必须「读一次就冻结」（悬浮窗就是这么做的，见 `PracticeUi.java:921` 建面板时的
//   那一次 `currentSelection()`；2026-10-19 校准过行号）：
//   选曲界面的预加载/试听会**反复改写**这个状态（真机事故记录见本文件 2056-2061 行附近）。
bool AssetVirtualizer::LastSelection(std::string &song_id, uint32_t &difficulty) const {
    if (!g_last_chart_valid.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(g_last_chart_mutex);
    difficulty = g_last_chart_difficulty.load(std::memory_order_relaxed);
    // ★ 2026-10-19：曲走**采用规则**（批量曲绘不算光标），不再直接取"最后一个开口的来源"。
    std::string adopted;
    uint32_t adopted_source = 0;
    if (AdoptedSelectionLocked(adopted, adopted_source)) {
        song_id = adopted;
    } else {
        song_id = g_last_chart_song;
        adopted_source = static_cast<uint32_t>(SelectionSource::Jacket);
    }
    // 读光标的那一刻，把"四个来源各自最后一次说了谁"一起打出来 —— 采用来源就写在最前面，
    // 出问题时这一行能直接看出是"挑错了来源"还是"上游根本没报"。
    ARC_LOGI("选中候选：采用 曲=%s（来源=%s）难度=%u ｜ %s", song_id.c_str(),
             SelectionSourceName(static_cast<SelectionSource>(adopted_source)),
             static_cast<unsigned int>(difficulty), DescribeSourceRecords().c_str());
    return true;
}

AssetVirtualizer &AssetVirtualizer::Instance() {
    static AssetVirtualizer virtualizer;
    return virtualizer;
}

bool AssetVirtualizer::Install(const cfg::GameProfile &profile) {
    if (installed_) return true;
    lib_base_ = GameManager::Instance().GetOrFindGameLibBase();
    if (!lib_base_) return false;
    g_lib_base = lib_base_;
    offsets_ = profile.custom_charts;
    g_offsets = offsets_;
    cfg::SetRuntimeLayoutVersion(profile.id);
    if (!ValidateInstallTargets()) return false;

    dev_t dev = 0;
    ino_t inode = 0;
    for (const auto &map : lsplt::MapInfo::Scan()) {
        if (map.path.ends_with(cfg::module::kLibName)) {
            dev = map.dev;
            inode = map.inode;
        }
    }
    if (!inode) {
        ARC_LOGE("Target inode not found");
        return false;
    }

    const bool open_registered =
        lsplt::RegisterHook(dev, inode, "AAssetManager_open", reinterpret_cast<void *>(OpenHook),
                            reinterpret_cast<void **>(&g_open_original));
    const bool open_dir_registered =
        lsplt::RegisterHook(dev, inode, "AAssetManager_openDir", reinterpret_cast<void *>(OpenDirHook),
                            reinterpret_cast<void **>(&g_open_dir_original));
    const bool next_file_name_registered =
        lsplt::RegisterHook(dev, inode, "AAssetDir_getNextFileName",
                            reinterpret_cast<void *>(NextFileNameHook),
                            reinterpret_cast<void **>(&g_next_file_name_original));
    const bool close_dir_registered =
        lsplt::RegisterHook(dev, inode, "AAssetDir_close", reinterpret_cast<void *>(CloseDirHook),
                            reinterpret_cast<void **>(&g_close_dir_original));
    const bool read_registered =
        lsplt::RegisterHook(dev, inode, "AAsset_read", reinterpret_cast<void *>(ReadHook),
                            reinterpret_cast<void **>(&g_read_original));
    const bool length_registered =
        lsplt::RegisterHook(dev, inode, "AAsset_getLength", reinterpret_cast<void *>(LengthHook),
                            reinterpret_cast<void **>(&g_length_original));
    const bool close_registered =
        lsplt::RegisterHook(dev, inode, "AAsset_close", reinterpret_cast<void *>(CloseHook),
                            reinterpret_cast<void **>(&g_close_original));
    const bool registered = open_registered && open_dir_registered && next_file_name_registered &&
                            close_dir_registered && read_registered && length_registered && close_registered;
    if (!registered) {
        // Flush any successfully queued subset so its original pointers become
        // available, then immediately restore it.
        lsplt::CommitHook();
        RestoreAssetHooks(dev, inode);
        ARC_LOGE("PLT hook registration failed");
        return false;
    }
    const bool committed = lsplt::CommitHook();
    const bool plt_ready = committed && g_open_original && g_open_dir_original &&
                           g_next_file_name_original && g_close_dir_original && g_read_original &&
                           g_length_original && g_close_original;
    if (!plt_ready) {
        RestoreAssetHooks(dev, inode);
        ARC_LOGE("PLT hook commit failed");
        return false;
    }

    uintptr_t songlist_difficulty_filter = 0;
    uintptr_t difficulty_availability = 0;
    uintptr_t song_unlock_mask_check = 0;
    uintptr_t content_availability = 0;
    uintptr_t play_launcher = 0;
    uintptr_t chart_path = 0;
    uintptr_t fmod_load_bgm = 0;
    uintptr_t songlist_reload = 0;
    uintptr_t songlist_parser = 0;
    auto &hook_manager = HookManager::Instance();
    uintptr_t find_song_by_id = 0;
    hook_manager.ResolveFunctionPtr(find_song_by_id,
                                    offsets_.find_song_by_id,
                                    cfg::custom_charts::kSigFindSongById,
                                    g_find_song_by_id,
                                    "song registry lookup");
    if (!g_find_song_by_id) {
        RestoreAssetHooks(dev, inode);
        return false;
    }
    // B1 热重载钩子与 profile 偏移**成对**启用：没给偏移的版本一律不装，
    // 于是那些版本的行为和以前逐字节一致。
    HookManager::InlineHookRegistration songlist_reload_hook;
    if (offsets_.songlist_reload) {
        songlist_reload_hook = hook_manager.RegisterInlineHook(
            songlist_reload,
            offsets_.songlist_reload,
            cfg::custom_charts::kSigSonglistReload,
            SonglistReloadHook,
            "songlist library reload");
        if (!songlist_reload_hook) {
            RestoreAssetHooks(dev, inode);
            return false;
        }
    } else {
        ARC_LOGI("No songlist reload offset for this profile（B1 热重载不可用）");
    }
    // B1 解析器钩子：只用来**抄下引擎自己的参数**并在生成后重放一次。
    HookManager::InlineHookRegistration songlist_parser_hook;
    if (offsets_.songlist_parser) {
        songlist_parser_hook = hook_manager.RegisterInlineHook(
            songlist_parser,
            offsets_.songlist_parser,
            {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
              0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
            SonglistParserHook,
            "songlist parser",
            /*allow_offset_if_sig_empty=*/true);
        if (!songlist_parser_hook) {
            RestoreAssetHooks(dev, inode);
            return false;
        }
        ARC_LOGI("songlist parser hook registered @ %p",
                 reinterpret_cast<void *>(songlist_parser));
    }
    std::array<HookManager::InlineHookRegistration, 9> registrations = {
        std::move(songlist_reload_hook),
        std::move(songlist_parser_hook),
        hook_manager.RegisterInlineHookSymbol(fmod_load_bgm,
                                              cfg::custom_charts::kFmodProviderLibrary,
                                              cfg::custom_charts::kFmodLoadBgmSymbol,
                                              cfg::custom_charts::kSigFmodLoadBgm,
                                              FmodLoadBgmHook,
                                              "AudioProviderFMODAndroid::loadBGM"),
        hook_manager.RegisterInlineHook(songlist_difficulty_filter,
                                        offsets_.songlist_difficulty_filter,
                                        cfg::custom_charts::kSigSonglistDifficultyFilter,
                                        SonglistDifficultyFilterHook,
                                        "songlist difficulty filter"),
        hook_manager.RegisterInlineHook(difficulty_availability,
                                        offsets_.difficulty_availability,
                                        cfg::custom_charts::kSigDifficultyAvailability,
                                        DifficultyAvailabilityHook,
                                        "difficulty availability"),
        hook_manager.RegisterInlineHook(song_unlock_mask_check,
                                        offsets_.song_unlock_mask_check,
                                        cfg::custom_charts::kSigSongUnlockMaskCheck,
                                        SongUnlockMaskCheckHook,
                                        "song unlock mask check"),
        hook_manager.RegisterInlineHook(content_availability,
                                        offsets_.content_availability,
                                        cfg::custom_charts::kSigContentAvailability,
                                        ContentAvailabilityHook,
                                        "content availability"),
        hook_manager.RegisterInlineHook(play_launcher,
                                        offsets_.play_launcher,
                                        cfg::custom_charts::kSigPlayLauncher,
                                        PlayLauncherHook,
                                        "play launcher"),
        hook_manager.RegisterInlineHook(chart_path,
                                        offsets_.chart_path,
                                        cfg::custom_charts::kSigChartPath,
                                        ChartPathHook,
                                        "chart path"),
    };
    // 前两个槽位（曲库装载器 / 曲库解析器）在 profile 没给偏移时是**默认构造**的
    // 无效项，只提交有效的那些。
    size_t registration_count = registrations.size();
    if (!offsets_.songlist_parser) --registration_count;
    if (!offsets_.songlist_reload) --registration_count;
    if (std::ranges::any_of(registrations.begin(),
                            registrations.begin() +
                                static_cast<std::ptrdiff_t>(registration_count),
                            [](const auto &registration) { return !registration; })) {
        ARC_LOGE("Inline hook registration failed");
        RestoreAssetHooks(dev, inode);
        return false;
    }
    if (!PatchSonglistDigestGuards()) {
        RestoreAssetHooks(dev, inode);
        return false;
    }
    if (!PatchScenecontrolGate()) {
        ARC_LOGI("Continuing without scenecontrol/timing effects");
    }
    if (!hook_manager.CommitInlineHook(std::span<HookManager::InlineHookRegistration>(
            registrations.data(), registration_count))) {
        RestoreSonglistDigestGuards();
        RestoreScenecontrolGate();
        RestoreAssetHooks(dev, inode);
        return false;
    }

    // A fresh install starts from a clean merged-songlist cache: the import set
    // behind it may have changed since any previous install attempt.
    {
        std::scoped_lock lock(g_songlist_cache_mutex);
        g_songlist_cache.reset();
    }

    installed_ = true;
    // 注意：**不要**在这里问注册表 —— 装机发生在资产层初始化早期，那时 registry
    // (profile 的 song_registry_global) 还没被 songs/songlist 填好，实测会得到
    // "559/559 全查不到"的假结论。改在第一次难度筛选时问（那时曲库已就绪）。
    ARC_LOGI("Hook install OK");
    return installed_;
}

// ---------------------------------------------------------------- JNI: 练习面板
//
// 练习面板（classes4.dex 里的 com.arcpractice.PracticeUi）用它把"游戏当前选中的
// 曲子/难度"作为默认值，省得在 552 首的下拉里翻。返回值形如 "arcahv|2"，
// 引擎还没问过任何谱面路径时返回 null。
// 放在 arc_helper 命名空间里，才能访问上面匿名命名空间里的那几个全局量；
// extern "C" 保证符号名仍是 Java_com_arcpractice_PracticeUi_nativeCurrentSelection。
extern "C" JNIEXPORT jstring JNICALL
Java_com_arcpractice_PracticeUi_nativeCurrentSelection(JNIEnv *env, jclass clazz) {
    (void)clazz;
    if (!env) return nullptr;
    // ★ 走**唯一入口** `LastSelection()`（2026-10-06 抽取）：
    //   这样 Java 悬浮面板与原生 Practice 页签读的**永远是同一份状态**，
    //   不会出现"两边显示的当前曲/难度不一致"（需求方明确关心这一点）。
    std::string song;
    uint32_t difficulty = 0;
    if (!AssetVirtualizer::Instance().LastSelection(song, difficulty)) return nullptr;
    const std::string value = song + "|" + std::to_string(difficulty);
    return env->NewStringUTF(value.c_str());
}

// 生成完新谱后请求"热重载"：重扫曲包目录 + 丢掉合并 songlist 的缓存，
// 这样**不重启游戏**也能在曲库里看到刚生成的谱面。
// （需求方反馈："不要总是退出"。）
extern "C" JNIEXPORT jboolean JNICALL
Java_com_arcpractice_PracticeUi_nativeReloadCharts(JNIEnv *env, jclass clazz) {
    (void)env;
    (void)clazz;
    const bool ok = CustomCharts::Instance().ReloadCharts();
    {
        std::scoped_lock lock(g_songlist_cache_mutex);
        g_songlist_cache.reset();
    }
    ARC_LOGI("练习面板请求热重载曲库：%s（songlist 缓存已清）", ok ? "OK" : "FAILED");
    // B1 自证：把"面板刚生成过"记进账本（时间锚点）。之后引擎一旦重建曲目列表，
    // 钩子那边会记下"生成后第 1 次重建" —— 两份记录一对即可判定 B1 是否成立。
    if (ok) {
        B1Proof::Instance().NotePanelGenerated(CustomChartManager::Instance().SongCount());
        // B1 诊断：新谱进没进引擎注册表（每次进程只报一次）
        ReportRegistryCoverage();
        // B1 真解：请**引擎**重新解析一次合并后的曲库（详情见 RequestEngineSonglistReparse）。
        // **顺序要紧**：必须排在"模块侧热重载 + songlist 缓存已清"之后，
        // 这样引擎这次读到的是已经带上新曲的 songlist。
        const bool engine_reparsed = RequestEngineSonglistReparse("面板生成之后");
        // 重解析之后再看一眼注册表：对比上面那条读数，就能知道"重解析有没有把新曲
        // 登记进去"（这是 B1 是否真正生效的判据，不靠肉眼）。
        if (engine_reparsed) ReportRegistryCoverage();
        ARC_LOGI("练习面板请求引擎重解析曲库：%s", engine_reparsed ? "OK" : "未生效（见上一条 B1 日志）");
    }
    return ok ? JNI_TRUE : JNI_FALSE;
}

// 生成期间的需求方口径反馈（W4 原生路线）：压暗 + 吞触摸 + 白色登录徽记翻面转。
// 这两个入口挂在 `PracticeGenerator.generate` 的头尾 —— 那是**两条生成路唯一共用**的函数
// （悬浮面板直接调它；原生设定页经 `PracticeBridge::Generate` 也走它），
// 所以挂在这里 = 两个入口都有反馈，挂在哪一侧的调用方都只会覆盖一条路。
// 只写原子量、碰不到任何 cocos 对象 ⇒ 从生成 worker 线程调是安全的（见 LoadingVeil.hpp）。
extern "C" JNIEXPORT void JNICALL
Java_com_arcpractice_PracticeGenerator_nativeVeilShow(JNIEnv *env, jclass clazz) {
    (void)env;
    (void)clazz;
    loading_veil::RequestShow();
}

extern "C" JNIEXPORT void JNICALL
Java_com_arcpractice_PracticeGenerator_nativeVeilHide(JNIEnv *env, jclass clazz) {
    (void)env;
    (void)clazz;
    loading_veil::RequestHide();
}

// 练习面板问"当前选中的是不是自制谱"：是的话面板禁用生成（谱面套谱面会出未定义状态）。
extern "C" JNIEXPORT jboolean JNICALL
Java_com_arcpractice_PracticeUi_nativeSelectionIsCustom(JNIEnv *env, jclass clazz) {
    (void)env;
    (void)clazz;
    if (!g_last_chart_valid.load(std::memory_order_acquire)) return JNI_FALSE;
    std::string song;
    {
        std::lock_guard<std::mutex> lock(g_last_chart_mutex);
        song = g_last_chart_song;
    }
    const bool custom = CustomChartManager::Instance().ContainsSongId(song);
    ARC_LOGI("面板查询「%s」是否自制谱：%s", song.c_str(), custom ? "是" : "否");
    return custom ? JNI_TRUE : JNI_FALSE;
}

// 练习面板上的 autoplay 开关。
extern "C" JNIEXPORT jboolean JNICALL
Java_com_arcpractice_PracticeUi_nativeSetAutoplay(JNIEnv *env, jclass clazz, jboolean enabled) {
    (void)env;
    (void)clazz;
    const bool value = enabled == JNI_TRUE;
    Autoplay::Instance().SetEnabled(value);
    ARC_LOGI("练习面板设置 autoplay = %s", value ? "on" : "off");
    return value ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_arcpractice_PracticeUi_nativeGetAutoplay(JNIEnv *env, jclass clazz) {
    (void)env;
    (void)clazz;
    return Autoplay::Instance().Enabled() ? JNI_TRUE : JNI_FALSE;
}

// 练习面板问"有哪些自制谱可以删"。返回一行一首、字段用 \t 分隔：
//     <song_id>\t<source_id>\t<set>\t<title>\n
// `source_id` 非空 = 我们自己的工具切/变速出来的。官谱 id 不可能出现在这里，
// 因为这份列表只由 `<root>/charts` 下导入的包构成。
extern "C" JNIEXPORT jstring JNICALL
Java_com_arcpractice_PracticeUi_nativeListCustomSongs(JNIEnv *env, jclass clazz) {
    (void)clazz;
    if (!env) return nullptr;
    const std::vector<CustomSongInfo> songs = CustomCharts::Instance().ListCustomSongs();
    std::string out;
    out.reserve(songs.size() * 96);
    for (const auto &song : songs) {
        // 制表符/换行会破坏行协议，标题里的它们换成空格
        std::string title = song.title;
        for (char &ch : title) {
            if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
        }
        out += song.id;
        out += '\t';
        out += song.source_id;
        out += '\t';
        out += song.set;
        out += '\t';
        out += title;
        out += '\t';
        // 空 = 孤儿缓存（包已不在 charts/），面板会把这类条目标出来
        out += song.package_path;
        out += '\n';
    }
    ARC_LOGI("面板请求自制曲清单：%zu 首", songs.size());
    return env->NewStringUTF(out.c_str());
}

// 删除一首自制谱。只可能删到本模块导入的曲目 —— 官谱的 id 不在导入快照里，
// manager 的第一道检查就会拒绝（结构性保证，不靠调用方自觉）。
// 返回 "<OK|FAILED>\t<剩余曲目数>\t<说明>"。
extern "C" JNIEXPORT jstring JNICALL
Java_com_arcpractice_PracticeUi_nativeDeleteSong(JNIEnv *env, jclass clazz, jstring song_id) {
    (void)clazz;
    if (!env || !song_id) return nullptr;
    const char *raw = env->GetStringUTFChars(song_id, nullptr);
    if (!raw) return nullptr;
    const std::string id(raw);
    env->ReleaseStringUTFChars(song_id, raw);

    std::string error;
    const bool ok = CustomCharts::Instance().DeleteSong(id, error);
    const size_t remaining = CustomChartManager::Instance().SongCount();
    std::string reply = (ok ? "OK\t" : "FAILED\t") + std::to_string(remaining) + "\t" + error;
    ARC_LOGI("面板删除「%s」：%s（剩余 %zu 首）%s", id.c_str(), ok ? "OK" : "FAILED",
             remaining, error.c_str());
    return env->NewStringUTF(reply.c_str());
}

// 删除**游戏里当前光标选中的那首**（需求方口径：与「添加练习曲」同一套用法）。
// 返回 "<OK|FAILED>\t<剩余曲目数>\t<那首曲子的 id>\t<说明>"。
// 官谱会被拒绝（`ContainsSongId` 只认导入快照里的曲目），并说明原因。
extern "C" JNIEXPORT jstring JNICALL
Java_com_arcpractice_PracticeUi_nativeDeleteSelectedSong(JNIEnv *env, jclass clazz) {
    (void)clazz;
    if (!env) return nullptr;
    const std::string selected = AssetVirtualizer::Instance().LastSelectedSongId();
    std::string error;
    const bool ok = CustomCharts::Instance().DeleteCurrentSelection(error);
    const size_t remaining = CustomChartManager::Instance().SongCount();
    const std::string what = selected.empty() ? std::string("<未识别>") : selected;
    const std::string reply = (ok ? "OK\t" : "FAILED\t") + std::to_string(remaining) + "\t" +
                              what + "\t" + error;
    ARC_LOGI("删除当前选中「%s」：%s（剩余 %zu 首）%s", what.c_str(), ok ? "OK" : "FAILED",
             remaining, error.c_str());
    return env->NewStringUTF(reply.c_str());
}

// ★ A1「一键删除全部练习谱」的**预览**：只问"会删到哪些"，一个字也不写。
// 返回 `OK\t<N>\t<跳过数>\t<预览块>`
//   · N = 判据命中的练习谱数。判据与单删**同一个函数**（`IsDeletablePractice`），
//     而且整条筛选只在 `CustomCharts` 里做一次 ⇒ 面板显示的数字和真登记的数字不会分叉。
//   · 跳过数 = 其中缺源包信息（老索引）登记不了的条数。
//   · 预览块 = 前 10 条，每行 `<标题>\t<id>`，行间 `\n`；N=0 时是空串。
// 问不到（功能不可用/数据目录不可用）时返回 `FAILED\t<原因>`。
//
// ⚠️ **段数就是 Java 侧的解析约定**：C3 用 `split("\t", 4)`，预览块内部的 `\t` 留在第 4 段。
//    与现有两个删除 JNI 的 3 段 / 4 段各不相同 —— 动这里必须同时动 Java（F21 教训：
//    那两条线的段数已经漂过一次，别再制造第三条）。
extern "C" JNIEXPORT jstring JNICALL
Java_com_arcpractice_PracticeUi_nativePreviewDeleteAllPractice(JNIEnv *env, jclass clazz) {
    (void)clazz;
    if (!env) return nullptr;
    // 制表符/换行会破坏行协议（`nativeListCustomSongs` 同样在压它们）。
    const auto flat = [](std::string value) {
        for (char &ch : value) {
            if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
        }
        return value;
    };
    PracticeBatchResult result;
    const bool ok = CustomCharts::Instance().PreviewDeleteAllPractice(result);
    if (!ok) {
        const std::string reply = "FAILED\t" + flat(result.note);
        ARC_LOGW("批量预览失败：%s", reply.c_str());
        return env->NewStringUTF(reply.c_str());
    }
    std::string block;
    for (size_t i = 0; i < result.entries.size() && i < 10; ++i) {
        block += flat(result.entries[i].title);
        block += '\t';
        block += flat(result.entries[i].id);
        block += '\n';
    }
    const std::string reply = "OK\t" + std::to_string(result.entries.size()) + "\t" +
                              std::to_string(result.skipped) + "\t" + block;
    ARC_LOGI("批量预览回复：N=%zu 跳过=%zu 预览块=%zu 行", result.entries.size(), result.skipped,
             std::min<size_t>(result.entries.size(), 10));
    return env->NewStringUTF(reply.c_str());
}

// ★ A1「一键删除全部练习谱」的**登记**：把判据命中的练习谱整批写进待删清单。
// 返回 `OK\t<登记数>\t<跳过数>\t<剩余数>\t<说明>`
//   · 登记数 = 提交条数（清单写入幂等，见 `BatchAppendPendingDeletions` 注释）。
//   · 剩余数 = 导入快照曲目总数，与 `nativeDeleteSong` 第 2 段同一含义；
//     ⚠️ 登记阶段**还没删任何文件**，所以这个数不会因为登记而变小（重启后才少）。
//   · 整批预检不过（超 512 上限 / 包名不合法）时返回 `FAILED\t<原因>`，原因里带具体数字，
//     且清单**一个字节也没动**。
// Java 侧用 `split("\t", 5)`（第 5 段是给人看的纯文本）。
extern "C" JNIEXPORT jstring JNICALL
Java_com_arcpractice_PracticeUi_nativeDeleteAllPracticeSongs(JNIEnv *env, jclass clazz) {
    (void)clazz;
    if (!env) return nullptr;
    const auto flat = [](std::string value) {
        for (char &ch : value) {
            if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
        }
        return value;
    };
    PracticeBatchResult result;
    const bool ok = CustomCharts::Instance().DeleteAllPractice(result);
    std::string reply;
    if (ok) {
        reply = "OK\t" + std::to_string(result.registered) + "\t" + std::to_string(result.skipped) +
                "\t" + std::to_string(result.remaining) + "\t" + flat(result.note);
    } else {
        reply = "FAILED\t" + flat(result.note);
    }
    ARC_LOGI("批量登记回复：%s", reply.c_str());
    return env->NewStringUTF(reply.c_str());
}

// 练习面板要在"删当前选中"的确认框里显示**人看得懂的名字**，并且要能立刻判断
// "这条是不是我们的自制曲"。引擎给的是导入器派生的 id（`ah_<简称>_<hash8>`），
// 面板自己拼不出显示名，所以由模块查一次。
//
// 返回一行 `\t` 分隔：`<可删?0|1>\t<id>\t<标题>\t<来源官谱id>\t<包文件名>`
//   · 第 1 段 = 能不能删（1 = **面板生成的练习谱**：在快照 AND set==generated AND
//     id 形态命中（`IsDeletablePractice`，与 DeleteSong 同尺）；0 = 官谱/源曲/自封包/没选中）
//   · 没选中任何曲子时返回空串（面板据此提示"先去选曲界面停光标"）
//
// ⚠️ **为什么必须一次问完**（真机实测踩过）：面板原来分两次问
// （先 `nativeCurrentSelection()` 拿 id，再 `nativeSelectionIsCustom()` 判断），
// 两次之间引擎可能已经换过"当前选中"（选曲界面会预加载、试听，`RememberSelectedSong`
// 会被别的曲子改写）⇒ 面板拿 A 的 id、用 B 的判定 ⇒ **我们生成的 cyaegha 练习谱
// 被当成官谱拒绝**（用户看到"好几首 cyaegha_FTR_n_1-xx 都被标记成了官谱"）。
// 一次调用里读同一个 id 并当场判断，这两者就无法分叉。
extern "C" JNIEXPORT jstring JNICALL
Java_com_arcpractice_PracticeUi_nativeSelectedSongInfo(JNIEnv *env, jclass clazz) {
    (void)clazz;
    if (!env) return nullptr;
    const std::string selected = AssetVirtualizer::Instance().LastSelectedSongId();
    if (selected.empty()) return env->NewStringUTF("");
    auto &manager = CustomChartManager::Instance();
    const ImportedSong *song = manager.FindSong(selected);
    // ★ 2026-10-18："可删"与 `DeleteSong` 用**同一把尺**（判据唯一落点 native）：
    //   在快照里 ≠ 可删 —— 源曲/第三方自封包这里就得报 0，不能等点下去才被底层拒。
    const bool deletable = song != nullptr &&
                           custom_charts::IsDeletablePractice(song->set, song->id,
                                                              song->source_id);
    const auto clean = [](std::string value) {
        for (char &ch : value) {
            if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
        }
        return value;
    };
    const std::string reply =
        (deletable ? "1" : "0") + std::string("\t") + clean(selected) + "\t" +
        clean(song != nullptr ? song->title : std::string{}) + "\t" +
        clean(song != nullptr ? song->source_id : std::string{}) + "\t" +
        clean(song != nullptr && !song->package_path.empty()
                  ? std::filesystem::path(song->package_path).filename().string()
                  : std::string{});
    ARC_LOGI("面板查询当前选中：id=%s 可删=%s", selected.c_str(),
             deletable ? "是" : "否");
    return env->NewStringUTF(reply.c_str());
}

} // namespace arc_helper