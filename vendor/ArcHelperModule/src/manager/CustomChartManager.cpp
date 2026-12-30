#include "manager/CustomChartManager.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <ranges>
#include <system_error>
#include <utility>

#include "manager/custom_chart/CustomChartImporter.hpp"
#include "manager/custom_chart/CustomChartPaths.hpp"
#include "utils/Log.h"

namespace arc_helper {

CustomChartManager &CustomChartManager::Instance() {
    static CustomChartManager manager;
    return manager;
}

bool CustomChartManager::EnsureImported(const CustomChartSettings &settings) {
    if (imported_) return true;
    if (settings.root_dir.empty() || settings.charts_dir.empty() || settings.cache_dir.empty()) {
        ARC_LOGE("Importer paths unavailable");
        return false;
    }

    CustomChartImporter importer(settings);
    auto result = importer.Import();
    if (!result) {
        ARC_LOGE("Importer failed: %s", result.error().c_str());
        return false;
    }

    // Publish only after importer and report writer have completed.  A
    // failed retry therefore cannot expose a half-built snapshot.
    snapshot_ = std::move(*result);
    // B2：隐藏集合在这里落地（导入器不认识"界面要不要显示"这件事，
    // 它只负责把曲目与包定义准备好；**显示与否是快照的过滤条件**）。
    if (hide_source_pack_) {
        snapshot_.hidden_sets.insert(cfg::custom_charts::kSourcePackId);
        ARC_LOGI("曲包隐藏：%s（与官方重复的源曲）不在界面上显示；"
                 "配置 CustomCharts.hide_source_pack 可恢复",
                 cfg::custom_charts::kSourcePackId);
    }
    imported_ = true;
    ARC_LOGI("songs=%zu assets=%zu state=READY",
             snapshot_.SongCount(), snapshot_.AssetCount());
    return true;
}

std::string CustomChartManager::MergeSonglist(std::string_view official_json,
                                              std::string &error) const {
    return snapshot_.MergeOfficialSonglist(official_json, error);
}

std::string CustomChartManager::MergePacklist(std::string_view official_json,
                                              std::string &error) const {
    return snapshot_.MergeOfficialPacklist(official_json, error);
}

const std::string *CustomChartManager::ResolveAsset(std::string_view game_path) const {
    return snapshot_.assets.Resolve(game_path);
}

bool CustomChartManager::ContainsSongId(std::string_view song_id) const {
    return snapshot_.assets.ContainsSongId(song_id);
}

std::vector<std::string> CustomChartManager::ListAssetDirectory(std::string_view game_path) const {
    return snapshot_.assets.ListDirectory(game_path);
}

std::vector<std::string> CustomChartManager::ListSongIdsForDifficulty(int difficulty) const {
    // in_range rejects a negative difficulty and anything that will not fit in
    // a size_t in one step, so the slot index needs no further guarding.
    if (!std::in_range<size_t>(difficulty) ||
        static_cast<size_t>(difficulty) >= cfg::custom_charts::kDifficultyCount) {
        return {};
    }
    const size_t slot = static_cast<size_t>(difficulty);
    // B2：被隐藏的包不参与"按难度追加"。
    // 这一点必须做：难度筛选钩子会把这些条目**再塞回**引擎的列表，
    // 只在 songlist/packlist 里隐藏是不够的（实测那样会"藏了又出现"）。
    return snapshot_.songs |
           std::views::filter([this, slot](const auto &song) {
               return song.has_chart[slot] && !snapshot_.IsSetHidden(song.set);
           }) |
           std::views::transform([](const auto &song) { return song.id; }) |
           std::ranges::to<std::vector>();
}

bool CustomChartManager::IsCustomChartPath(std::string_view game_path,
                                           std::string *song_id) const {
    return snapshot_.assets.IsCustomChartPath(game_path, song_id);
}

// ---------------------------------------------------------------- 删除自制谱

std::vector<CustomSongInfo> CustomChartManager::ListCustomSongs() const {
    AuditDeleteTargets();
    return snapshot_.songs | std::views::transform([](const ImportedSong &song) {
               return CustomSongInfo{
                   .id = song.id,
                   .source_id = song.source_id,
                   .title = song.title,
                   .set = song.set,
                   .package_path = song.package_path,
               };
           }) |
           std::ranges::to<std::vector>();
}

void CustomChartManager::AuditDeleteTargets() const {
    if (delete_audit_done_) return;
    delete_audit_done_ = true;

    size_t ok = 0;
    size_t unresolvable = 0;
    size_t missing = 0;
    // 逐首**只推导、不删除**地核对"删除会删到哪个目录"。
    //
    // 为什么需要（AGENTS.md：读真实路径的逻辑无法 host 覆盖，必须生产验证 + 人工复核）：
    // 本机装不了 Visual Studio / Windows SDK，`tests/toolchain_probe.py` 直接报
    // "no Visual Studio install"，所以 host 用例跑不了。退而求其次把核对做成
    // **运行期 dry-run**：在真机上按真实 audio_path 推导一遍，把"推导不出目录"
    // 或"目录不存在"的条数打进日志。这两个数必须是 0 —— 不是 0 就说明删除会删错。
    for (const ImportedSong &song : snapshot_.songs) {
        const std::string dir = custom_chart_paths::SongCacheDirOf(song.audio_path, song.id);
        if (dir.empty()) {
            unresolvable++;
            ARC_LOGW("删除前核对：推导不出缓存目录 id=%s audio_path=%s", song.id.c_str(),
                     song.audio_path.c_str());
            continue;
        }
        std::error_code ec;
        if (!std::filesystem::exists(dir, ec)) {
            missing++;
            ARC_LOGW("删除前核对：目录不存在 id=%s dir=%s", song.id.c_str(), dir.c_str());
            continue;
        }
        ok++;
    }
    ARC_LOGI("删除前核对（dry-run，未删任何东西）：可删 %zu / 推导不出 %zu / 目录不存在 %zu",
             ok, unresolvable, missing);
}

namespace {

// 路径推导与"目录是否为空"都在 CustomChartPaths.hpp 里（纯函数，可离线验证）

} // namespace

const ImportedSong *CustomChartManager::FindSong(std::string_view song_id) const {
    if (song_id.empty()) return nullptr;
    // ① 精确匹配：面板列表、谱面路径钩子给的就是快照里的 id
    const auto exact = std::ranges::find_if(snapshot_.songs, [song_id](const ImportedSong &s) {
        return s.id == song_id;
    });
    if (exact != snapshot_.songs.end()) return &*exact;

    // ② "包名 → 派生 id"匹配：需求方要的是**删掉当前光标选中的那首**。
    //    这时 id 来自引擎曲库，形态是 songlist 条目里的 `id`
    //    （我们生成时写的是包名，例 `cyaegha_FTR_n_1-120_090`），
    //    而快照里存的是导入器派生的 `ah_<sanitized>_<hash8>`。
    //
    //    比对用"核心段"：把快照 id 去掉 `ah_` 前缀与结尾 `_<hash8>`，
    //    再看它是不是候选包名 sanitize 之后的前缀 —— 这样即使派生时
    //    因长度上限被截断，也仍然匹配得上（截断只会让核心段更短）。
    const std::string wanted =
        std::string(cfg::custom_charts::kCustomSongIdPrefix) +
        custom_chart_paths::SanitizeId(
            song_id, song_id, cfg::custom_charts::kMaxSanitizedIdLength);
    const auto derived = std::ranges::find_if(snapshot_.songs, [&wanted](const ImportedSong &s) {
        std::string_view core = s.id;
        if (core.starts_with(cfg::custom_charts::kCustomSongIdPrefix)) {
            core.remove_prefix(cfg::custom_charts::kCustomSongIdPrefix.size());
        }
        const size_t cut = core.rfind('_');
        if (cut != std::string_view::npos) core = core.substr(0, cut);
        if (core.empty()) return false;
        return wanted.starts_with(core);
    });
    return derived == snapshot_.songs.end() ? nullptr : &*derived;
}

bool CustomChartManager::DeleteSong(std::string_view song_id, std::string &error) {
    error.clear();
    // ⚠️ 本方法**直接删文件**，只允许在"引擎还没有引用这些资源"时调用
    // （当前唯一调用者是启动阶段 — 运行期删除必须走登记，见头文件注释）。
    //
    // ① 结构性保证"官谱删不掉"：只认本模块导入进来的曲目
    const ImportedSong *song = FindSong(song_id);
    if (song == nullptr) {
        error = "不是本模块导入的自制曲，拒绝删除（官谱与未导入的曲目一律不动）";
        return false;
    }

    const std::string song_dir =
        custom_chart_paths::SongCacheDirOf(song->audio_path, song->id);
    const std::string package_path = song->package_path;
    const std::string package_hash = song->hash;

    std::size_t removed_files = 0;
    // ① **删源包文件** —— 这一步才真正让曲目少一首。
    //    ⚠️ 真机实测踩过：只删缓存目录时，用户看到的是"显示删除、其实没删"，
    //    因为那些缓存可能是**孤儿**（包早被移出 `charts/`，缓存还在），
    //    删它曲目数一点不变。
    if (!package_path.empty()) {
        std::error_code pack_file_ec;
        const bool existed = std::filesystem::exists(package_path, pack_file_ec);
        if (existed) {
            std::filesystem::remove(package_path, pack_file_ec);
            if (pack_file_ec) {
                error = std::format("删源包 {} 失败：{}", package_path,
                                    pack_file_ec.message());
                return false;
            }
            ARC_LOGI("已删除源包：%s", package_path.c_str());
        } else {
            ARC_LOGW("源包不在了（可能是老包留下的缓存），只清缓存：%s",
                     package_path.c_str());
        }
    } else {
        ARC_LOGW("这首歌没有记下源包路径（老索引）id=%s：只清缓存，曲目数可能不变",
                 song->id.c_str());
    }
    // ② 清掉这首歌的缓存资源（连同整个包缓存目录 —— 曲目已删，留着没用）
    if (!package_hash.empty() && package_hash.size() >= 8 &&
        package_hash.find('/') == std::string::npos &&
        package_hash.find('\\') == std::string::npos) {
        std::error_code ec;
        const std::string hash_dir =
            custom_chart_paths::CacheDirOf(song->audio_path, package_hash);
        if (!hash_dir.empty()) {
            removed_files = std::filesystem::remove_all(hash_dir, ec);
            if (ec) {
                ARC_LOGW("清包缓存 %s 失败：%s", hash_dir.c_str(), ec.message().c_str());
            } else {
                ARC_LOGI("清包缓存：%s（%zu 个文件/目录）", hash_dir.c_str(), removed_files);
            }
        }
    }
    if (song_dir.empty() && package_path.empty()) {
        error = std::format("既没有源包路径也定位不到缓存目录（audio_path={}）",
                            song->audio_path);
        return false;
    }
    ARC_LOGI("删除自制曲 %s（问的是 %s）完成：源包=%s 清理 %zu 项", song->id.c_str(),
             std::string(song_id).c_str(),
             package_path.empty() ? "<未记录>" : package_path.c_str(), removed_files);

    // ④ 清掉导入状态重扫：曲库与资产索引立刻反映删除结果。
    //    ⚠️ 配置由调用方给（`CustomCharts` 是唯一知道当前 settings 的地方），
    //    manager 不反向依赖 feature 层。
    return true;
}

} // namespace arc_helper
