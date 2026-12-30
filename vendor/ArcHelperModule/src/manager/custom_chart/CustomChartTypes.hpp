#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>

#include "config/CustomChartConfig.h"

namespace arc_helper {

struct ImportedChart {
    int slot = -1;
    std::string chart_path;
    std::string source_name;
    std::string charter;
    std::string jacket_designer;
    int rating = 0;
    bool rating_plus = false;
    // Display class echoed from songlist metadata (`ratingClassAlias`). The
    // engine keeps the runtime slot from `ratingClass`; a nonzero value only
    // re-styles it, e.g. slot 3 renders as Inscribed instead of Beyond.
    int rating_class_alias = 0;
};

struct ImportedSong {
    std::string id;
    std::string source_id;
    // 来源包的 sha256（导入器派生 id 时用的那个）。
    // "删除当前选中曲目"要能从包名反推 id，就需要它 —— 见
    // `CustomChartManager::FindSong`。
    std::string hash;
    // 来源包文件的完整路径（`<charts_dir>/<name>.zip`）。
    //
    // ⚠️ 删除功能必须靠它：真机上实测踩过 —— 曲目在引擎里的缓存目录
    // （`cache/<hash>/<id>/`）**可能是老包留下的孤儿**（包被移出 `charts/` 后
    // 缓存仍在，只有重扫的清理步骤才会顺带删掉）。删这种孤儿**曲目数不会变**，
    // 用户看到的就是"显示删除、其实没删"。要真的少一首，必须删**源包文件**。
    std::string package_path;
    std::string title;
    std::string artist;
    std::string bpm;
    // Pack this song belongs to (`set` in the runtime songlist). Empty means
    // "use the configured default" (`cfg::custom_charts::kSongSet`), which is
    // what every package built before this field existed relies on.
    std::string set;
    double bpm_base = 0.0;
    int side = 0;
    std::string bg;
    std::string bg_path;
    int64_t preview_start = 0;
    int64_t preview_end = 0;
    std::string audio_path;
    std::string jacket_path;
    std::string jacket_256_path;
    std::array<ImportedChart, cfg::custom_charts::kDifficultyCount> charts{};
    std::array<bool, cfg::custom_charts::kDifficultyCount> has_chart{};
};

struct CustomChartSettings {
    std::string root_dir;
    std::string charts_dir;
    std::string cache_dir;
    std::string default_artist;
    std::string default_designer;
    double default_bpm = 0.0;
    int default_side = 0;
    std::string default_background;
    int64_t default_preview_start_ms = 0;
    int64_t default_preview_duration_ms = 0;
    int default_chart_difficulty = 0;
    int default_rating = 0;
    std::string fallback_song_id;
    int rating_plus_minimum_rating = 0;
    double rating_plus_threshold = 0.0;
    std::optional<int> override_side;
    std::optional<std::string> override_background;
};

struct ImportDiagnostic {
    std::string package;
    std::string item;
    std::string status;
    std::string detail;
};

// One custom song, as reported to the practice panel's "delete generated chart"
// screen. Only songs that came out of this import appear here, so the panel can
// never be handed an official song id to delete.
struct CustomSongInfo {
    std::string id;
    // Official song this one was cut/slowed from (`source_id` in the package
    // metadata). Non-empty means "produced by our own tooling" rather than an
    // imported third-party package.
    std::string source_id;
    std::string title;
    // Pack the song currently belongs to (`set`).
    std::string set;
    // 源包文件路径；**空 = 孤儿缓存**（包早被移出 charts/，缓存还在）——
    // 这种条目删了曲目数不会变，面板要标出来，别让用户以为删了。
    std::string package_path;
};

} // namespace arc_helper
