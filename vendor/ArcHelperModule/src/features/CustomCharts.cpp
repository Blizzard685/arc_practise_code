#include "features/CustomCharts.hpp"

#include <filesystem>
#include <format>
#include <mutex>
#include <vector>

#include "features/AssetVirtualizer.hpp"
#include "manager/ConfigManager.hpp"
#include "manager/CustomChartManager.hpp"
#include "manager/custom_chart/CustomChartPacks.hpp"
#include "manager/custom_chart/PendingDeletions.hpp"
#include "utils/Log.h"

namespace arc_helper {

namespace {

// ★ 批量流程的筛选**只做一次**：预览与登记都调这同一个函数 ⇒ 两处看到的 N 不可能
//   因为"各写一遍判据"而分叉（纪律 N1：判据唯一落点 `IsDeletablePractice`）。
std::vector<PracticeDeleteEntry> CollectDeletablePractice() {
    std::vector<PracticeDeleteEntry> entries;
    auto &manager = CustomChartManager::Instance();
    for (const CustomSongInfo &song : manager.ListCustomSongs()) {
        if (!custom_charts::IsDeletablePractice(song.set, song.id, song.source_id)) continue;
        PracticeDeleteEntry entry;
        entry.id = song.id;
        entry.title = song.title;
        // 清单条目要靠包名 + hash 定位，而 `CustomSongInfo`（给面板的投影）里没有 hash
        // ⇒ 命中判据后再回快照补。包名的取法与单删**逐字一致**（同一个 filename 规则）：
        // 两边写成两种样子，清单去重就会失效（同名不同串 = 登记两遍）。
        const ImportedSong *full = manager.FindSong(song.id);
        const std::string package_path = (full != nullptr && !full->package_path.empty())
                                             ? full->package_path
                                             : song.package_path;
        if (!package_path.empty()) {
            entry.package_name = std::filesystem::path(package_path).filename().string();
        }
        if (full != nullptr) entry.hash = full->hash;
        entry.registrable = !entry.package_name.empty() && !entry.hash.empty();
        if (!entry.registrable) {
            // 缺信息是**老索引**的历史遗留（重扫一次就补全），不是错误，但必须可见：
            // 用户要的"全删"少了几首时，这是唯一能查的线索。
            ARC_LOGW("批量：「%s」缺源包信息（包名=%s hash=%s）⇒ 计入跳过，不登记",
                     song.id.c_str(), entry.package_name.empty() ? "<空>" : "有",
                     entry.hash.empty() ? "<空>" : "有");
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}

} // namespace

CustomCharts &CustomCharts::Instance() {
    static CustomCharts feature;
    return feature;
}

CustomCharts::CustomCharts() : Feature("CustomCharts") {
    ConfigManager::Instance().EnsureObject(Name(), "overrides");
}

bool CustomCharts::Enabled() const {
    return enabled_ && ConfigManager::Instance().RootAvailable();
}

void CustomCharts::Install(const cfg::GameProfile &profile) {
    if (hooks_installed_) return;

    if (!Enabled() || !profile.capabilities.custom_charts) {
        ARC_LOGI("Disabled or unavailable for %s", profile.version_name);
        return;
    }

    bool valid = false;
    const CustomChartSettings settings = BuildSettings(valid);
    if (!valid) return;

    auto &manager = CustomChartManager::Instance();
    // B2：把"是否隐藏源曲包"告诉 manager —— 它决定快照里 `hidden_sets` 的内容，
    // 而后者同时约束 songlist 合并、packlist 合并与难度筛选钩子的追加。
    manager.SetHideSourcePack(hide_source_pack_);
    // ★ 导入结果只决定"合并进曲库的内容"，**不决定钩子装不装**（2026-10-21 干净机实测）：
    //   原来这里 `!HasSongs()` 就 return，于是 `charts/` 为空的新装机一个钩子都不装，
    //   光标没有写入者 ⇒ Practice 页永远"未读到" ⇒ 生成被拒、练习瓦片也不出现。
    //   空快照本来就是各钩子设计内的透传状态（见 AssetVirtualizer.cpp:1425-1427、:1827-1859）。
    if (!manager.EnsureImported(settings)) {
        ARC_LOGW("导入失败，仍继续安装钩子（曲库按引擎原始资产服务）");
    }

    hooks_installed_ = AssetVirtualizer::Instance().Install(profile);
    ARC_LOGI("songs=%zu assets=%zu hooks=%s",
             manager.SongCount(), manager.AssetCount(),
             hooks_installed_ ? "OK" : "FAILED");
}

bool CustomCharts::ReloadCharts() {
    // L1 登记互斥（见 `registrar_mutex_` 注释）：生成尾部热重载与单删/批量排队执行。
    std::lock_guard<std::mutex> lock(registrar_mutex_);
    if (!Enabled()) {
        ARC_LOGW("热重载：功能不可用");
        return false;
    }
    bool valid = false;
    const CustomChartSettings settings = BuildSettings(valid);
    if (!valid) return false;
    auto &manager = CustomChartManager::Instance();
    // ⚠️ 必须**在 Reimport 之前**重新设一遍：`Reimport()` 会把快照整个重置，
    // 隐藏集合是快照的一部分 ⇒ 不重设就会"藏了又出现"（生成一次热重载后就复活）。
    manager.SetHideSourcePack(hide_source_pack_);
    if (!manager.Reimport(settings)) {
        ARC_LOGW("热重载：重新导入失败");
        return false;
    }
    ARC_LOGI("热重载完成：songs=%zu assets=%zu", manager.SongCount(), manager.AssetCount());
    return true;
}

std::vector<CustomSongInfo> CustomCharts::ListCustomSongs() const {
    if (!Enabled()) return {};
    return CustomChartManager::Instance().ListCustomSongs();
}

bool CustomCharts::DeleteSong(const std::string &song_id, std::string &error) {
    // L1 登记互斥：整段（重扫 → 筛选 → 写清单）串行执行，顺带修掉"单删连点互踩重扫"。
    // ⚠️ 锁内不得回调 Java；本函数只碰数据层与清单文件，Java 侧的框在调用方。
    std::lock_guard<std::mutex> lock(registrar_mutex_);
    error.clear();
    if (!Enabled()) {
        error = "功能不可用（模块未启用或数据目录不可用）";
        return false;
    }
    bool valid = false;
    const CustomChartSettings settings = BuildSettings(valid);
    if (!valid) {
        error = "模块配置不可用，无法删除";
        return false;
    }
    auto &manager = CustomChartManager::Instance();
    // 先重扫一次：`package_path` / `hash` 要重扫后才最新（缓存命中的启动走索引，
    // 老索引可能没有 package_path）。**注意这一步不删任何东西**。
    if (!manager.Reimport(settings)) {
        error = "重扫失败，无法登记删除";
        return false;
    }
    const ImportedSong *song = manager.FindSong(song_id);
    if (song == nullptr) {
        error = "不是本模块导入的自制曲，拒绝删除（官谱与未导入的曲目一律不动）";
        return false;
    }
    // ★★ 2026-10-18 收紧（需求方批准的"同一把尺"）：**在快照里 ≠ 可删**——
    //   源曲包 552 也在导入快照里（红线②绝不能碰），第三方还能自封 `set="generated"`。
    //   判据唯一落点 `custom_charts::IsDeletablePractice`（native 一处，N1）；
    //   所有入口（面板指定 id、删当前选中、未来的批量）都经过这个底层 ⇒ 自动同尺。
    if (!custom_charts::IsDeletablePractice(song->set, song->id, song->source_id)) {
        ARC_LOGW("登记删除被拒：「%s」在快照里但不是面板生成的练习谱"
                 "（set=%s source_id=%s）⇒ 按源曲/第三方包处理，一律不动",
                 song->id.c_str(), song->set.empty() ? "<空>" : song->set.c_str(),
                 song->source_id.c_str());
        error = std::format("「{}」不是我们生成的练习谱面（源曲包与第三方包一律不删）。"
                            "请光标停到「Practice」包里我们生成的谱面再删。",
                            song->id);
        return false;
    }
    // 记一条诊断：这首歌的定位信息全貌（hash 有没有、缓存目录在不在）。
    // 之前"显示删除失败"就是因为 package_path 空，而光看 id 根本看不出它从哪来。
    ARC_LOGI("待删定位：id=%s hash=%s package_path=%s audio_path=%s", song->id.c_str(),
             song->hash.empty() ? "<空>" : song->hash.c_str(),
             song->package_path.empty() ? "<空>" : song->package_path.c_str(),
             song->audio_path.c_str());
    if (song->package_path.empty() || song->hash.empty()) {
        // 记下这首歌的全部定位信息，便于定"它到底从哪来"（不靠猜）。
        ARC_LOGW("待删曲目缺源包信息：id=%s package_path=<空> hash=<空> "
                 "audio_path=%s set=%s source_id=%s",
                 song->id.c_str(), song->audio_path.c_str(), song->set.c_str(),
                 song->source_id.c_str());
        error = std::format(
            "这首歌没有记下源包信息（老索引）id={}：请重启一次游戏让它补全，再删。",
            song->id);
        return false;
    }

    // ⚠️ **只登记，不删文件**：游戏跑着的时候删会被引擎已持有的引用撞上
    // （实测：删掉正在试听的 base.ogg ⇒ AudioProvider_error ⇒ 未捕获 ⇒ SIGABRT）。
    // 真正删除发生在下次启动、曲库建立之前 —— 见 PendingDeletions.hpp。
    const std::string pending_path =
        (std::filesystem::path(settings.cache_dir) / "pending-deletes.txt").string();
    const custom_chart_paths::PendingDeletion entry{
        .package_name = std::filesystem::path(song->package_path).filename().string(),
        .hash = song->hash,
    };
    if (!custom_chart_paths::AppendPendingDeletion(pending_path, entry, error)) {
        return false;
    }
    error = std::format(
        "已登记删除（包 {}）。为了不把游戏正在用的资源删掉，真正删除放在下次启动时执行。",
        entry.package_name);
    ARC_LOGI("登记删除：id=%s 包=%s hash=%s", song->id.c_str(), entry.package_name.c_str(),
             entry.hash.c_str());
    return true;
}

bool CustomCharts::DeleteCurrentSelection(std::string &error) {
    error.clear();
    // 与「添加练习曲」同一个信号：模块记下的"游戏当前选中的曲子"
    const std::string selected = AssetVirtualizer::Instance().LastSelectedSongId();
    if (selected.empty()) {
        error = "还没识别到当前选中的曲子：先在选曲界面把光标停到要删的曲子上，再回来点一次";
        return false;
    }
    if (!CustomChartManager::Instance().ContainsSongId(selected)) {
        // 官谱（以及未导入的曲目）走到这里 —— 一律不动，并把原因说清楚。
        // 日志里记下**模块当时到底认到哪首**：这条线是排查"明明是自制谱却被判官谱"
        // 的唯一证据（面板侧的判定也是问模块要的，所以两边必须能对上）。
        ARC_LOGW("删除当前选中被拒：模块认到的是「%s」，它不在导入快照里 ⇒ 按官谱处理",
                 selected.c_str());
        error = std::format("「{}」不是自制谱，官谱不能删。"
                            "请把光标停到我们生成的练习谱面上再删。", selected);
        return false;
    }
    return DeleteSong(selected, error);
}

bool CustomCharts::PreviewDeleteAllPractice(PracticeBatchResult &out) {
    out = PracticeBatchResult{};
    if (!Enabled()) {
        out.note = "功能不可用（模块未启用或数据目录不可用）";
        return false;
    }
    // ⚠️ 只读：**不重扫、不拿 L1 锁**（见头文件注释）。预览要的是"现在认到的这些"，
    //   真实数字以登记那一次为准；两者之间新增/消失的谱，由登记侧的整批预检兜住。
    out.entries = CollectDeletablePractice();
    for (const auto &entry : out.entries) {
        if (!entry.registrable) ++out.skipped;
    }
    out.remaining = CustomChartManager::Instance().SongCount();
    ARC_LOGI("批量预览：判据命中 %zu 首（其中 %zu 首缺源包信息登记不了），快照共 %zu 首",
             out.entries.size(), out.skipped, out.remaining);
    return true;
}

bool CustomCharts::DeleteAllPractice(PracticeBatchResult &out) {
    // L1 登记互斥：整段（重扫 → 筛选 → 写清单）串行执行，与单首登记、生成尾部热重载排队。
    // ⚠️ 锁内不得回调 Java；这里只碰数据层与清单文件，确认框在 Java 侧早就弹完了。
    std::lock_guard<std::mutex> lock(registrar_mutex_);
    out = PracticeBatchResult{};
    if (!Enabled()) {
        out.note = "功能不可用（模块未启用或数据目录不可用）";
        return false;
    }
    bool valid = false;
    const CustomChartSettings settings = BuildSettings(valid);
    if (!valid) {
        out.note = "模块配置不可用，无法登记删除";
        return false;
    }
    auto &manager = CustomChartManager::Instance();
    // 与 ReloadCharts 同一个坑：`Reimport()` 整份重置快照，隐藏集合属于快照 ⇒ 重扫前重设。
    manager.SetHideSourcePack(hide_source_pack_);
    // **一次**重扫（绝不能循环调 DeleteSong：那等于把 552 首的重扫跑 N 遍）。
    if (!manager.Reimport(settings)) {
        out.note = "重扫失败，没能登记删除";
        return false;
    }
    out.entries = CollectDeletablePractice();
    out.remaining = manager.SongCount();

    std::vector<custom_chart_paths::PendingDeletion> pending;
    pending.reserve(out.entries.size());
    for (const auto &entry : out.entries) {
        if (!entry.registrable) {
            ++out.skipped;
            continue;
        }
        pending.push_back(custom_chart_paths::PendingDeletion{
            .package_name = entry.package_name, .hash = entry.hash});
    }
    if (pending.empty()) {
        // N=0 或全缺信息：**不写任何东西**，但这不是失败（没有半截状态）。
        out.note = out.entries.empty()
                       ? "当前没有可删除的练习谱面，一条记录也没写。"
                       : "命中的练习谱全都缺源包信息，一条也没写；重启一次游戏后再删。";
        ARC_LOGW("批量登记没写任何记录：%s", out.note.c_str());
        return true;
    }

    // ⚠️ 和单删一样**只登记、不删文件**（运行期删正在使用的资源 ⇒ SIGABRT，实测）。
    const std::string pending_path =
        (std::filesystem::path(settings.cache_dir) / "pending-deletes.txt").string();
    std::string error;
    if (!custom_chart_paths::BatchAppendPendingDeletions(pending_path, pending, error)) {
        // 整批拒绝 ⇒ 清单一个字节也没动 ⇒ 登记数归零，原因（含具体数字）如实带出。
        out.note = error;
        ARC_LOGW("批量登记失败：%s（清单=%s）", error.c_str(), pending_path.c_str());
        return false;
    }
    out.registered = pending.size();
    out.note = std::format("已整批登记 {} 条待删记录。真正删除在下次启动、曲库建立之前执行。",
                           pending.size());
    ARC_LOGI("批量登记完成：提交 %zu 条 / 跳过 %zu 条 / 快照共 %zu 首（清单=%s）",
             out.registered, out.skipped, out.remaining, pending_path.c_str());
    return true;
}

CustomChartSettings CustomCharts::BuildSettings(bool &valid) const {
    valid = false;

    int64_t preview_duration = defaults_preview_duration_ms_;
    if (defaults_preview_start_ms_ >
        cfg::custom_charts::kMaximumPreviewEndMs - preview_duration) {
        preview_duration = cfg::custom_charts::kDefaultPreviewDurationMs;
        if (defaults_preview_start_ms_ >
            cfg::custom_charts::kMaximumPreviewEndMs - preview_duration) {
            ARC_LOGE("Preview range overflow; feature disabled");
            return {};
        }
    }

    auto &config = ConfigManager::Instance();
    valid = true;
    return CustomChartSettings{
        .root_dir = config.RootDir(),
        .charts_dir = config.ChartsDir(),
        .cache_dir = config.CacheDir(),
        .default_artist = defaults_artist_,
        .default_designer = defaults_designer_,
        .default_bpm = defaults_bpm_,
        .default_side = defaults_side_,
        .default_background = defaults_background_,
        .default_preview_start_ms = defaults_preview_start_ms_,
        .default_preview_duration_ms = preview_duration,
        .default_chart_difficulty = defaults_chart_difficulty_,
        .default_rating = defaults_rating_,
        .fallback_song_id = fallback_song_id_,
        .rating_plus_minimum_rating = rating_plus_minimum_rating_,
        .rating_plus_threshold = rating_plus_threshold_,
        .override_side = overrides_side_,
        .override_background = overrides_background_,
    };
}

} // namespace arc_helper
