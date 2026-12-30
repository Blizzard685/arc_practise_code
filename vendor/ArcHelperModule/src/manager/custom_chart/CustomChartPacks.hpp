#pragma once

// 曲包归属判据（B2）。
//
// ## 背景（为什么需要一套显式判据）
//
// 自制/生成曲在游戏里落在哪个曲包，由 `songlist.json` 的 `set` 字段决定；`set` 指向的包
// 必须在 `songs/packlist` 里有定义，否则曲子会落进一个引擎不认识的分组 —— 历史上就是
// 因此全被塞进官方 `extend_4`，而我们自己的包永远是空的。
//
// 两类曲目要分开（需求方 2026-10-05 口径）：
//   · **练习谱**（练习面板离线生成的切片/变速谱）→ 包 `generated`；
//   · **源曲**（需求方导入的第三方 arcpkg，即"练习素材"）→ 包 `source`；
//   · 包里**显式写了 `set`** 的，一律尊重原值（第三方包作者自己的分组意图）。
//
// ## ⚠️ 踩过的坑：`source_id` 不能当"是不是我们生成的"判据
//
// 第一版判据是"`source_id` 非空 ⇒ 我们的生成物"，**实测错了**：导入器对每个包都会写
// `source_id`（第三方 arcpkg 用的是曲名，如 `abstrusedilemma`），于是 552 首第三方包
// 全被判成生成物、一起归进了 `generated`。
//
// 正确的判据是**包的 id 形态**：面板生成物由 `PracticeGenerator` 拼成
// `<源曲id>_<难度字母>_<mode>_<起>-<止>_<倍率>`（例：`cyaegha_FTR_n_1-1141_090`），
// 而第三方 arcpkg 的 id 是 `<包内的 id>`（例：`abstrusedilemma`）——
// 后者**不可能**长得像前者。实测 563 首按此判据分成 11 / 552，与人工核对一致。
//
// ⚠️ 第二个坑：这个面板 id 在运行期落在 **`source_id`** 字段里（`id` 被导入器改写成了
// `ah_<名字>_<hash8>`）⇒ 判据必须**同时看 `id` 与 `source_id`**，见 `EffectivePackId`。

#include <array>
#include <cctype>
#include <charconv>
#include <string_view>

#include "config/CustomChartConfig.h"

namespace arc_helper::custom_charts {

// 练习面板生成物的 id 形态：`<名字>_<难度字母>_<mode>_<起>-<止>_<倍率>`。
// 严格解析（而不是宽松的"含 _t_ 就算"）：误判会把用户自己的源曲挪进练习包。
inline bool IsPanelGeneratedId(std::string_view id) {
    if (id.size() < 8 || id.size() > 160) return false;

    // 1) 倍率：最后一个 '_' 之后必须是数字（可带一位小数）
    const size_t speed_sep = id.rfind('_');
    if (speed_sep == std::string_view::npos || speed_sep + 1 >= id.size()) return false;
    const std::string_view speed = id.substr(speed_sep + 1);
    bool speed_digits = false;
    bool speed_dot = false;
    for (const char c : speed) {
        if (c >= '0' && c <= '9') {
            speed_digits = true;
        } else if (c == '.' && !speed_dot) {
            speed_dot = true;
        } else {
            return false;
        }
    }
    if (!speed_digits) return false;

    // 2) 区间：`<起>-<止>`，正数
    const size_t end_sep = id.rfind('_', speed_sep - 1);
    if (end_sep == std::string_view::npos || end_sep + 1 >= speed_sep) return false;
    const std::string_view interval = id.substr(end_sep + 1, speed_sep - end_sep - 1);
    const size_t dash = interval.find('-');
    if (dash == std::string_view::npos || dash == 0 || dash + 1 >= interval.size()) return false;
    for (const std::string_view part :
         {interval.substr(0, dash), interval.substr(dash + 1)}) {
        if (part.empty()) return false;
        for (const char c : part) {
            if (c < '0' || c > '9') return false;
        }
    }

    // 3) mode：紧挨着区间之前的 `_t_`（按时间切片）或 `_n_`（按物量切片）
    const size_t mode_sep = id.rfind('_', end_sep - 1);
    if (mode_sep == std::string_view::npos) return false;
    const std::string_view mode = id.substr(mode_sep + 1, end_sep - mode_sep - 1);
    if (mode != "t" && mode != "n") return false;

    // 4) 难度字母：紧挨着 mode 之前，必须是 PST/PRS/FTR/BYD/ETR 之一
    const size_t diff_sep = id.rfind('_', mode_sep - 1);
    if (diff_sep == std::string_view::npos || diff_sep == 0) return false;
    const std::string_view difficulty = id.substr(diff_sep + 1, mode_sep - diff_sep - 1);
    constexpr std::array<std::string_view, 5> kLetters = {"PST", "PRS", "FTR", "BYD", "ETR"};
    bool letter_ok = false;
    for (const auto letter : kLetters) {
        if (difficulty == letter) {
            letter_ok = true;
            break;
        }
    }
    if (!letter_ok) return false;

    // 5) 名字部分必须非空
    return diff_sep > 0;
}

// 这首歌最终该落在哪个包。判据顺序与"两个 id 都要看"的原因见函数内注释。
inline std::string_view EffectivePackId(std::string_view song_id, std::string_view source_id,
                                        std::string_view explicit_set) {
    // 顺序很关键（实测教训）：**先认"是不是我们面板生成的"，再看显式 `set`**。
    //
    // 为什么不能"显式 set 优先"：早期面板把 `set` 硬编码成官方 `extend_4`，
    // 那些旧生成物的包元数据里至今写着 `extend_4`。若让显式 set 优先，它们就会
    // 继续挂在 World Extend 4 上（实测：练习谱只剩 2 首，9 首旧生成物留在 extend_4）。
    // 我们自己生成的东西，归属应当由**生成者**决定，而不是由包里那个历史遗留字段决定。
    //
    // 第三方包的显式 `set` 仍然被尊重（它们的 id 不匹配面板形态）。
    if (IsPanelGeneratedId(song_id) || IsPanelGeneratedId(source_id)) {
        return std::string_view(cfg::custom_charts::kPracticePackId);
    }
    if (!explicit_set.empty()) return explicit_set;
    return std::string_view(cfg::custom_charts::kSourcePackId);
}

// ★★ 「可删」判据的**唯一落点**（2026-10-18；纪律 N1：判据只留 native 一处，Java 只展示）。
//   = 归在练习包 **AND** id 形态是面板生成物。**两条都要**，缺一不可：
//   · 只看 `set`：导入快照里同样躺着 552 首**源曲**（source 包）与任何第三方
//     自封 `set="generated"` 的包 ⇒ 单删会误删源曲包（红线②，W5 报告 §2.2/R4）。
//   · `song.set` 在快照层已是 `EffectivePackId(...)` 的结果（`CustomChartImporter.cpp:668`），
//     所以 set 维挡住"源曲"；id 形态维再挡"自封包"（自封包的 id 几乎不可能长成面板形态，
//     若第三方**刻意模仿** `xxx_FTR_t_1-100_090` 且自封 generated，native 层无法区分——
//     这是 W5 §2.2 认可的判据边界，与本仓库 Java 侧 `looksGenerated` 同源同限）。
inline bool IsDeletablePractice(std::string_view set, std::string_view id,
                                std::string_view source_id) {
    return set == cfg::custom_charts::kPracticePackId &&
           (IsPanelGeneratedId(id) || IsPanelGeneratedId(source_id));
}

} // namespace arc_helper::custom_charts
