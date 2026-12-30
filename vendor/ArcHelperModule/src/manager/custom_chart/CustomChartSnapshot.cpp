#include "manager/custom_chart/CustomChartSnapshot.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <unordered_set>

#include <nlohmann/json.hpp>

#include "config/CustomChartConfig.h"
#include "utils/Log.h"

namespace arc_helper {
namespace {

using Json = nlohmann::json;

} // namespace

std::string ImportSnapshot::SongsJson() const {
    Json result = Json::array();
    for (const auto &song : songs) {
        Json item = {
            {"id", song.id},
            {"title_localized", {{"en", song.title}}},
            {"artist", song.artist},
            {"bpm", song.bpm},
            {"bpm_base", song.bpm_base},
            {"set", song.set.empty() ? cfg::custom_charts::kSongSet : song.set},
            {"purchase", cfg::custom_charts::kSongPurchase},
            {"audioPreview", song.preview_start},
            {"audioPreviewEnd", song.preview_end},
            {"side", song.side},
            {"bg", song.bg},
            {"date", cfg::custom_charts::kSongDate},
            {"version", cfg::custom_charts::kSongVersion},
            {"difficulties", Json::array()},
        };
        for (size_t slot = 0; slot < cfg::custom_charts::kDifficultyCount; ++slot) {
            const bool present = song.has_chart[slot];
            const bool placeholder = !present && slot <= cfg::custom_charts::kFutureDifficulty;
            if (!present && !placeholder) continue;
            Json difficulty = {
                {"ratingClass", slot},
                {"chartDesigner", present ? song.charts[slot].charter : std::string{}},
                {"jacketDesigner", present ? song.charts[slot].jacket_designer : std::string{}},
                {"rating", present ? song.charts[slot].rating
                                   : cfg::custom_charts::kPlaceholderRating},
            };
            if (present && song.charts[slot].rating_plus) difficulty["ratingPlus"] = true;
            // The engine derives the runtime slot from ratingClass alone
            // (`sub_1194380`); ratingClassAlias only restyles the entry, so it
            // is emitted solely when metadata carried one (Inscribed).
            if (present && song.charts[slot].rating_class_alias > 0) {
                difficulty["ratingClassAlias"] = song.charts[slot].rating_class_alias;
            }
            item["difficulties"].push_back(std::move(difficulty));
        }
        // The 6.16.2c parser treats Beyond as locally locked unless this
        // song-level flag is present. Custom charts are local assets, so a
        // song with a Beyond chart must opt into the same local-unlock path.
        if (song.has_chart[cfg::custom_charts::kBeyondDifficulty]) {
            item["byd_local_unlock"] = true;
        }
        result.push_back(std::move(item));
    }
    return result.dump(-1, ' ', false, Json::error_handler_t::replace);
}

std::string ImportSnapshot::MergeOfficialSonglist(std::string_view official_json,
                                                  std::string &error) const {
    error.clear();
    Json merged = Json::parse(official_json, nullptr, false);
    if (merged.is_discarded() || !merged.is_object()) {
        error = "official songlist is invalid";
        return {};
    }
    if (!merged.contains("songs") || !merged.at("songs").is_array()) {
        error = "songs array missing";
        return {};
    }
    Json &songs_value = merged.at("songs");
    RecordOfficialSets(songs_value);
    Json custom = Json::parse(SongsJson(), nullptr, false);
    if (custom.is_discarded() || !custom.is_array()) {
        error = "generated custom songs are invalid";
        return {};
    }

    // B2：被隐藏的包（例如与官方 100% 重复的源曲包）不进 songlist。
    size_t hidden = 0;
    if (!hidden_sets.empty()) {
        Json kept = Json::array();
        for (auto &song : custom) {
            const auto set = song.find("set");
            if (set != song.end() && set->is_string() &&
                IsSetHidden(set->get_ref<const std::string &>())) {
                ++hidden;
                continue;
            }
            kept.push_back(std::move(song));
        }
        custom = std::move(kept);
    }

    // ★★ 空表短路（对齐同文件 `MergeOfficialPacklist` 开头那句 `packs.empty()`）：
    //   没有任何自定义曲要并入时，把**官方字节原样**交回，不做 dump。
    //   上面那次 `Json::parse` 是**必须保留**的：`RecordOfficialSets` 记下的
    //   song id → set 账本是 `DetectListPack` / `SetOfSong` 判"自制曲属于哪个包"的唯一
    //   来源，不是序列化的副产品。这里只是不再把解析结果重新输出。
    //   为什么这不是"省一次序列化"的性能优化：原写法在**一张练习谱都没有**时也会把整份
    //   官方曲库重排一遍交回引擎 —— 实测 1 060 684 B → 466 892 B，差异只有两件事
    //   （去掉缩进、每个对象的键改成字母序；复算见 `evidence/round21/报告.md` §3.5）。
    //   我们没有必要在无事可并时改写引擎的曲库文本，而选曲首帧闪退的排查里，这是唯一
    //   一条"我们确实在动、而且没必要动"的路径。
    if (custom.empty()) {
        if (hidden) {
            ARC_LOGI("曲包隐藏：%zu 首属于被隐藏的包，未并入 songlist", hidden);
        }
        return std::string(official_json);
    }

    // Official entries keep their own idx and the custom block is appended
    // after the highest one. Entries without a usable integer idx are skipped
    // rather than fatal: one malformed row must not derail the whole merge.
    int64_t next_idx = 0;
    for (const auto &song : songs_value) {
        if (!song.is_object() || !song.contains("idx")) continue;
        const Json &idx = song.at("idx");
        if (!idx.is_number_integer()) continue;
        const int64_t value = idx.get<int64_t>();
        if (value == std::numeric_limits<int64_t>::max()) {
            error = "official songlist index exhausted";
            return {};
        }
        next_idx = std::max(next_idx, value + 1);
    }
    for (auto &song : custom) {
        if (next_idx == std::numeric_limits<int64_t>::max()) {
            error = "custom songlist index exhausted";
            return {};
        }
        song["idx"] = next_idx++;
    }
    songs_value.insert(songs_value.end(), custom.begin(), custom.end());
    if (hidden) {
        ARC_LOGI("曲包隐藏：%zu 首属于被隐藏的包，未并入 songlist", hidden);
    }
    return merged.dump(-1, ' ', false, Json::error_handler_t::replace);
}

std::string ImportSnapshot::MergeOfficialPacklist(std::string_view official_json,
                                                  std::string &error) const {
    error.clear();
    if (packs.empty()) return std::string(official_json);
    Json merged = Json::parse(official_json, nullptr, false);
    if (merged.is_discarded() || !merged.is_object()) {
        error = "official packlist is invalid";
        return {};
    }
    if (!merged.contains("packs") || !merged.at("packs").is_array()) {
        error = "packs array missing";
        return {};
    }
    Json &packs_value = merged.at("packs");
    std::unordered_set<std::string> known;
    known.reserve(packs_value.size() + packs.size());
    for (const auto &pack : packs_value) {
        if (!pack.is_object()) continue;
        const auto id = pack.find("id");
        if (id != pack.end() && id->is_string()) known.insert(id->get<std::string>());
    }
    size_t appended = 0;
    size_t hidden = 0;
    for (const auto &pack : packs) {
        // B2：被隐藏的包连定义也不交上去（否则界面上会多一个点不进去的空瓦片）。
        if (IsSetHidden(pack.id)) {
            ++hidden;
            continue;
        }
        // Official data wins: a generated id that collides is skipped instead
        // of replacing the real pack's name and artwork.
        if (!known.insert(pack.id).second) continue;
        packs_value.push_back(pack.entry);
        ++appended;
    }
    if (hidden) {
        ARC_LOGI("曲包隐藏：%zu 个被隐藏的包定义未并入 packlist", hidden);
    }
    if (appended == 0) return std::string(official_json);
    return merged.dump(-1, ' ', false, Json::error_handler_t::replace);
}

void ImportSnapshot::RecordOfficialSets(const Json &songs_array) const {
    if (!songs_array.is_array()) return;
    std::scoped_lock lock(official_sets_->mutex);
    for (const auto &song : songs_array) {
        if (!song.is_object()) continue;
        const auto id = song.find("id");
        if (id == song.end() || !id->is_string()) continue;
        const auto set = song.find("set");
        if (set == song.end() || !set->is_string()) continue;
        const std::string &set_text = set->get_ref<const std::string &>();
        if (set_text.empty() || set_text.size() > cfg::custom_charts::kMaxSongSetBytes) continue;
        official_sets_->sets[id->get<std::string>()] = set_text;
    }
}

std::optional<std::string> ImportSnapshot::OfficialSetOf(std::string_view song_id) const {
    if (song_id.empty()) return std::nullopt;
    std::scoped_lock lock(official_sets_->mutex);
    const auto it = official_sets_->sets.find(std::string(song_id));
    if (it == official_sets_->sets.end()) return std::nullopt;
    return it->second;
}

std::optional<std::string> ImportSnapshot::SetOfSong(std::string_view song_id) const {
    if (song_id.empty()) return std::nullopt;
    for (const auto &song : songs) {
        if (song.id == song_id) {
            return song.set.empty() ? std::string(cfg::custom_charts::kSongSet) : song.set;
        }
    }
    return OfficialSetOf(song_id);
}

} // namespace arc_helper
