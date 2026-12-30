#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "manager/custom_chart/CustomChartSnapshot.hpp"

namespace arc_helper {

class CustomChartManager {
public:
    static CustomChartManager &Instance();

    bool EnsureImported(const CustomChartSettings &settings);

    // B2：是否把"源曲包"（与官方 100% 重复的导入曲）从界面上隐藏。
    // 必须在 `EnsureImported` **之前**设置（它决定快照里的 hidden_sets）。
    void SetHideSourcePack(bool hide) { hide_source_pack_ = hide; }

    // 练习面板生成完新谱后要求"立刻能看到"：清掉导入状态再扫一遍。
    // 导入器自带按包索引缓存（大小+mtime 校验），所以重扫只处理新增/变更的包。
    bool Reimport(const CustomChartSettings &settings) {
        imported_ = false;
        snapshot_ = {};
        return EnsureImported(settings);
    }
    bool IsReady() const { return imported_; }
    bool HasSongs() const { return snapshot_.HasSongs(); }
    size_t SongCount() const { return snapshot_.SongCount(); }
    size_t AssetCount() const { return snapshot_.AssetCount(); }

    std::string MergeSonglist(std::string_view official_json, std::string &error) const;
    // Merges the extra pack registry entries found at import time
    // (`<root>/packs.json`) into the official `songs/packlist`. Returns the
    // official text unchanged when there is nothing to add.
    std::string MergePacklist(std::string_view official_json, std::string &error) const;
    // Pack a song belongs to (custom `set` first, else the official table).
    std::optional<std::string> SetOfSong(std::string_view song_id) const {
        return snapshot_.SetOfSong(song_id);
    }
    const std::string *ResolveAsset(std::string_view game_path) const;
    bool ContainsSongId(std::string_view song_id) const;
    std::vector<std::string> ListAssetDirectory(std::string_view game_path) const;
    std::vector<std::string> ListSongIdsForDifficulty(int difficulty) const;
    bool IsCustomChartPath(std::string_view game_path, std::string *song_id = nullptr) const;

    // ---------------------------------------------------------- 删除自制谱
    //
    // 练习面板的"删掉不要的生成物"用它。**只可能删到本模块导入的曲目**：
    // 两个方法都先在 snapshot_ 里按 id 查找，找不到就直接失败 ——
    // 官谱的 id 不可能出现在 snapshot_ 里（那份数据只由 `<root>/charts` 下的
    // 包导入而来），所以"官谱不能删"是结构性保证，不是靠调用方自觉。
    //
    // 列出可删的曲目（文件顺序）。首次调用会先做一次**删除前核对**
    // （dry-run：只推导路径、不删任何东西，把结果打进日志；见 .cpp 里的说明）。
    std::vector<CustomSongInfo> ListCustomSongs() const;
    // 按 id 找一首自制曲，找不到返回 nullptr（官谱一定找不到）。
    // 先精确匹配 id；再按"包名 → 派生 id"匹配 —— 需求方要的是"删掉当前光标选中
    // 的那首"，此时引擎给的 id 是 songlist 里的包名，而快照里存的是导入器
    // 派生出来的 `ah_<sanitized>_<hash8>`。
    const ImportedSong *FindSong(std::string_view song_id) const;
    // 删除一首自制曲：删掉它的源包文件与 `<cache_dir>/<包hash>` 下的缓存资源。
    //
    // ⚠️ **只允许在"引擎还没有引用这些资源"的时候调用**（当前唯一调用者是启动阶段
    // 的延迟删除 `custom_chart_paths::ApplyPendingDeletions`）。
    // 游戏运行期间绝不能从 JNI/面板直接调它 —— 实测删掉正在试听的 `base.ogg` 会让
    // 引擎抛 `AudioProviderError` 且没人接 ⇒ SIGABRT（tombstone_26）。
    // 运行期删除必须走"登记 → 下次启动执行"：`CustomCharts::DeleteSong` +
    // `PendingDeletions.hpp`。
    // `error` 在失败时给出可读原因。
    bool DeleteSong(std::string_view song_id, std::string &error);

#ifdef ARC_HELPER_HOST_TEST
    bool ImportForTesting(const CustomChartSettings &settings) {
        imported_ = false;
        snapshot_ = {};
        return EnsureImported(settings);
    }
    size_t SongCountForTesting() const { return snapshot_.SongCount(); }
    size_t AssetCountForTesting() const { return snapshot_.AssetCount(); }
    std::string SongsJsonForTesting() const { return snapshot_.SongsJson(); }
    bool HasAssetPrefixForTesting(std::string_view prefix) const {
        return snapshot_.assets.HasPrefix(prefix);
    }
    bool HasAssetSuffixForTesting(std::string_view suffix) const {
        return snapshot_.assets.HasSuffix(suffix);
    }
    bool HasAssetValueForTesting(std::string_view value) const {
        return snapshot_.assets.HasValueContaining(value);
    }
#endif

private:
    CustomChartManager() = default;

    // 删除前核对（只读、只打日志，不删任何东西）。见 .cpp。
    void AuditDeleteTargets() const;

    ImportSnapshot snapshot_{};
    bool imported_ = false;
    bool hide_source_pack_ = false;
    // 核对只做一次（首次列出可删曲目时）。mutable：列表接口是 const。
    mutable bool delete_audit_done_ = false;
};

} // namespace arc_helper
