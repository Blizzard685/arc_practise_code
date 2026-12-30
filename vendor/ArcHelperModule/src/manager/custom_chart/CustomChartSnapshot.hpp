#pragma once

#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

#include "manager/custom_chart/CustomChartAssetIndex.hpp"

namespace arc_helper {

// One extra pack registry entry, already normalised to the field set the
// runtime pack table reads.
struct PackDefinition {
    std::string id;
    nlohmann::json entry;
};

// Official song id -> pack (`set`), filled while the official songlist is
// merged. Kept behind a shared_ptr so ImportSnapshot stays copyable/movable
// (a bare std::mutex member would delete its assignment operators).
struct OfficialSetTable {
    mutable std::mutex mutex;
    std::unordered_map<std::string, std::string> sets;
};

// A completed import is published as one value.  Callers only receive const
// access, so hooks cannot observe a half-built song list or asset index.
struct ImportSnapshot {
    // 合并时要从**交给引擎的两份数据**里剔除哪些包（`set`）。
    //
    // 用途（B2 收尾）：需求方导入的 552 首源曲与官方曲库**完全重复**
    // （实测 source_id 与官方 id 552/552 同名），全留在界面上等于每首歌出现两遍。
    // 置位后这些包既不出现在 songlist、也不出现在 packlist ⇒ 界面只剩官方那一份。
    //
    // ⚠️ 剔除只影响"交给引擎的数据"，**不动磁盘、不动导入结果**：
    // 关掉开关（或重装旧配置）就完全恢复，`charts/` 里的包一个都不会少。
    std::unordered_set<std::string> hidden_sets;

    std::vector<ImportedSong> songs;
    CustomChartAssetIndex assets;
    std::vector<ImportDiagnostic> diagnostics;
    std::vector<PackDefinition> packs;

    bool IsSetHidden(std::string_view set) const {
        return !set.empty() && hidden_sets.contains(std::string(set));
    }

    bool HasSongs() const { return !songs.empty(); }
    size_t SongCount() const { return songs.size(); }
    size_t AssetCount() const { return assets.Size(); }

    std::string SongsJson() const;
    std::string MergeOfficialSonglist(std::string_view official_json,
                                      std::string &error) const;
    // Appends every entry in `packs` that the official registry does not
    // already define. A pack the official data owns keeps its official entry,
    // so a generated id can never shadow a real pack.
    std::string MergeOfficialPacklist(std::string_view official_json,
                                      std::string &error) const;

    // Official song id -> its `set` (pack), recorded while the official
    // songlist is merged: that is the only moment the raw official data passes
    // through this process. The song-list hook needs it to tell which pack the
    // engine is currently building.
    void RecordOfficialSets(const nlohmann::json &songs_array) const;
    std::optional<std::string> OfficialSetOf(std::string_view song_id) const;
    // Pack a song belongs to: a custom song uses its own `set` (empty means
    // the configured default), an official song comes from the table above.
    std::optional<std::string> SetOfSong(std::string_view song_id) const;

private:
    std::shared_ptr<OfficialSetTable> official_sets_ = std::make_shared<OfficialSetTable>();
};

} // namespace arc_helper
