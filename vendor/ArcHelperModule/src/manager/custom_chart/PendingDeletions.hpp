#pragma once

// 删除自制谱的**安全通道**。
//
// ## 为什么需要"延迟删除"（真机实测踩出来的）
//
// 第一版是"点了就删文件 + 立刻重扫"。真机上直接闪退，tombstone 与模块日志给出完整因果：
//
// ```
// 11:37:54 删除自制曲 ah_cyaegha_f_ee64c8ca 完成：源包=<未记录> 清理 0 项
// 11:37:55 throw type=19AudioProvider_error        ← 引擎找不到音频
// 11:37:55 throw type=St9exception → 未捕获 → SIGABRT（GLThread 74）
// ```
//
// 原因是**引擎在选曲界面就已经持有那首歌的资源引用**（试听 BGM 已加载）：
// 我们把 `cache/<hash>/<id>/base.ogg` 一删，引擎下一次要用它就抛
// `AudioProvider_error`，而那个异常没人接 ⇒ abort。
//
// ⇒ 结论：**游戏跑着的时候不能删它正在引用的资源**。
// 所以改成两段式：
//   ① 用户在面板点删除 → 只把"要删的包"记进 `<cache_dir>/pending-deletes.txt`（不碰任何文件）；
//   ② **下次启动**时，在曲库还没建起来之前把它们真正删掉（那时引擎还没有任何引用）。
// 面板上明确告诉用户"重启后生效"，并提供「重启游戏」按钮。

#include <string>
#include <vector>

namespace arc_helper::custom_chart_paths {

struct PendingDeletion {
    // `<charts_dir>` 下的包文件名（优先按它删）。
    std::string package_name;
    // 包缓存目录名（sha256）。包文件不在时用它清缓存。
    std::string hash;
};

// 追加一条待删记录（已存在同名同 hash 的记录时不重复写）。
// `path` = `<cache_dir>/pending-deletes.txt`。
// 返回是否成功写入；`error` 给出原因。
bool AppendPendingDeletion(const std::string &path, const PendingDeletion &entry,
                           std::string &error);

// 批量追加待删记录（N 条一次搞定）。与单条版的三点区别，都是"批量必须有的把关"：
//   ① 现有清单**只读一次**（单条版每条全量重读 ⇒ N 条就是 O(N²) 次文件读）；
//   ② 写之前整批预检 `(清单已有 + 本批去重后) > 512 上限` ⇒ **整批拒绝、一条也不写**。
//      读端有 512 上限、且清单应用后无论成败都清空 ⇒ 写超的部分第 513 条起永久静默丢失
//      （离线实测 600 行读回 512、丢 88）。
//   ③ 逐条 `IsSafeToken` 预检全部通过后才一次性落盘。
// 幂等：同包名+同 hash 已在清单里的不会重复写；调用成功即表示"这批都在清单上了"，
// 所以调用方的登记数按**提交条数**计，不按新写行数计。
// 返回是否整批成功；`error` 给出原因（含数量与路径）。
bool BatchAppendPendingDeletions(const std::string &path,
                                 const std::vector<PendingDeletion> &entries,
                                 std::string &error);

// 读取全部待删记录（文件不存在返回空列表；坏行跳过）。
std::vector<PendingDeletion> ReadPendingDeletions(const std::string &path, size_t *bad_lines);

// 真正执行删除：包文件（`<charts_dir>/<package_name>`）与包缓存目录
// （`<cache_dir>/<hash>`）。返回删掉的条目数。
//
// ⚠️ 只应在**启动阶段、曲库建立之前**调用（`CustomChartImporter::Import()` 的开头）。
size_t ApplyPendingDeletions(const std::string &pending_path, const std::string &charts_dir,
                             const std::string &cache_dir,
                             const std::vector<PendingDeletion> &entries);

// 删完/放弃之后清掉清单文件。
void ClearPendingDeletions(const std::string &path);

} // namespace arc_helper::custom_chart_paths
