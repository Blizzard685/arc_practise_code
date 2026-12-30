#pragma once

#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "config/CustomChartConfig.h"
#include "game/GameProfile.hpp"
#include "features/Feature.hpp"
#include "manager/custom_chart/CustomChartTypes.hpp"

namespace arc_helper {

// ★ A1「一键删除全部练习谱」批量流程里的一条（预览与登记共用同一份筛选结果）。
//   `CustomSongInfo` 是给面板看的投影，里面**没有 hash**，而登记待删清单必须
//   同时有包名和 hash ⇒ 命中判据后再回快照补齐这两个字段。
struct PracticeDeleteEntry {
    std::string id;
    std::string title;
    // 待删清单用的两个定位字段（取自 `ImportedSong`，与单删同源同规则）。
    std::string package_name;
    std::string hash;
    // 包名与 hash 都齐 ⇒ 能登记。缺任一（老索引）= 计入跳过数，不写清单。
    bool registrable = false;
};

// 批量预览/登记的一次性结果。两个数字的含义在两条调用链上严格一致：
//   `entries.size()` = 判据命中的练习谱数（N），`skipped` = 其中登记不了的条数。
struct PracticeBatchResult {
    std::vector<PracticeDeleteEntry> entries;
    size_t skipped = 0;
    // 整批登记成功时 = **提交条数**（幂等：已在清单上的也算"这批都在清单上了"）。
    size_t registered = 0;
    // 导入快照的曲目总数（与单删回复里的"剩余曲目数"同一含义）。
    // ⚠️ 登记阶段还没删文件，所以这个数**不会因为登记而变小** —— 重启后才少。
    size_t remaining = 0;
    // 失败原因，或成功时的补充说明。给用户看的文本，**不含制表符/换行**。
    std::string note;
};

// Feature-level lifecycle for custom charts. Importing and asset indexing live
// in CustomChartManager; this class only decides whether the feature is
// available for the active runtime and installs its hooks.
class CustomCharts : public Feature {
public:
    static CustomCharts &Instance();

    void Install(const cfg::GameProfile &profile);
    bool Enabled() const;

    // 练习面板刚生成完一条新谱时调用：清掉导入状态重扫一遍（导入器自带索引缓存，
    // 重扫只处理新增/变更的包），让引擎在**不重启游戏**的情况下看到新曲目。
    bool ReloadCharts();

    // 列出可删除的自制曲（练习面板的"删掉不要的生成物"）。
    // 只会列出本模块导入的曲目 ⇒ 官谱不可能出现在里面。
    std::vector<CustomSongInfo> ListCustomSongs() const;

    // 删除一首自制曲：先删缓存资源，再重扫让曲库立刻变小。
    // 官谱会被 manager 结构性拒绝（不在导入快照里）。
    bool DeleteSong(const std::string &song_id, std::string &error);

    // 删除"游戏里当前光标选中的那首"（需求方要的用法，与「添加练习曲」同一套信号）：
    // 读取模块记下的当前选曲，交给 DeleteSong。没选中过、或选中的是官谱，
    // 都会失败并给出可读原因（官谱一律不动）。
    bool DeleteCurrentSelection(std::string &error);

    // ★ A1「一键删除全部练习谱」。两个方法**共用一份筛选**（判据仍然只有
    //   `custom_charts::IsDeletablePractice` 一处落点，纪律 N1：判据只在 native 一处，
    //   Java 只展示）。都是"登记，不立刻删"（两段式，见 PendingDeletions.hpp）。
    //
    // 预览：**只读陈旧快照、不加 L1 锁、不重扫**（A1 §2.2 死锁红线的另一半：锁是给
    // 登记用的，预览绝不能拿，否则面板线程排队等锁时若锁内回调 Java 就死锁）。
    // 返回 false 只在"功能不可用"这类根本问不到的情况，`out.note` 给原因；
    // `entries` 为空 = 当前没有练习谱（N=0），那是**正常结果**、返回 true。
    bool PreviewDeleteAllPractice(PracticeBatchResult &out);

    // 登记：拿 L1 锁 → **一次** Reimport（循环调 DeleteSong 会把重扫跑 N 遍，
    // W5 §5 的性能陷阱）→ 同判据筛选 → `BatchAppendPendingDeletions` 整批落清单。
    // 整批预检不过（超 512 / 包名不合法）时**一条也没写**并返回 false，`out.note`
    // 带具体数字；缺源包信息的条目计入 `skipped`，不阻断其余登记。
    bool DeleteAllPractice(PracticeBatchResult &out);

private:
    CustomCharts();

    CustomChartSettings BuildSettings(bool &valid) const;

    static bool NonEmpty(const std::string &value) { return !value.empty(); }

    bool hooks_installed_ = false;

    // ★ L1「登记互斥」锁。为什么需要它：`CustomChartManager::Reimport()` 会先
    //   `imported_=false; snapshot_={}` 再重扫，**整个过程非线程安全**，而有三类
    //   worker 线程入口都会调它（单首登记 `DeleteSong`、生成尾部热重载 `ReloadCharts`、
    //   批量登记）。锁盖住"重扫 + 筛选 + 写清单"整段，把互踩重扫变成排队执行。
    //   ⚠️ **锁内禁止回调 Java**（死锁红线）；只读预览走陈旧快照，**不拿这把锁**。
    //   裸 mutex 成员在这里不会删掉赋值运算符：本类只作为 `Instance()` 里的 static
    //   局部存在、无人拷贝（`CustomChartSnapshot.hpp:26-31` 提醒的情形不适用）。
    mutable std::mutex registrar_mutex_;

    AH_CFG(enabled, true);
    // B2：把"源曲包"（导入的第三方 arcpkg）从**界面**上隐藏。
    //
    // 为什么默认开：实测需求方导入的 552 首源曲与官方曲库**完全重复**
    // （`source_id` 与官方 id 552/552 同名），两个都显示等于每首歌出现两遍。
    // 隐藏只影响交给引擎的 songlist / packlist，**不动磁盘、不动导入结果**：
    // 关掉这个开关重启一次就全部回来。
    AH_CFG(hide_source_pack, true);
    AH_CFG(fallback_song_id, "chart",
           [](std::string_view value) { return !value.empty(); });
    AH_CFG(rating_plus_minimum_rating, 7, 0, 20);
    AH_CFG(rating_plus_threshold, 0.69999, 0.0, 1.0);

    AH_CFG_SECTION(defaults, artist, "Unknown", NonEmpty);
    AH_CFG_SECTION(defaults, designer, "Unknown", NonEmpty);
    AH_CFG_SECTION(defaults, bpm, 120.0, cfg::custom_charts::kMinimumBpm,
                   cfg::custom_charts::kMaximumBpm);
    AH_CFG_SECTION(defaults, side, 1, cfg::custom_charts::kMinimumSide,
                   cfg::custom_charts::kMaximumSide);
    AH_CFG_SECTION(defaults, background, cfg::custom_charts::kConflictBackground,
                   NonEmpty);
    AH_CFG_SECTION(defaults, preview_start_ms, int64_t{0}, int64_t{0},
                   cfg::custom_charts::kMaximumPreviewEndMs -
                       cfg::custom_charts::kDefaultPreviewDurationMs);
    AH_CFG_SECTION(defaults, preview_duration_ms,
                   cfg::custom_charts::kDefaultPreviewDurationMs,
                   [this](const int64_t &value) {
                       return value > 0 &&
                              value <= cfg::custom_charts::kMaximumPreviewEndMs -
                                           defaults_preview_start_ms_;
                   });
    AH_CFG_SECTION(defaults, chart_difficulty, 2, 0, 4);
    AH_CFG_SECTION(defaults, rating, 0, cfg::custom_charts::kMinimumRating,
                   cfg::custom_charts::kMaximumRating);

    AH_CFG_SECTION_OPT(overrides, side, int, cfg::custom_charts::kMinimumSide,
                       cfg::custom_charts::kMaximumSide);
    AH_CFG_SECTION_OPT(overrides, background, std::string, NonEmpty);
};

} // namespace arc_helper
