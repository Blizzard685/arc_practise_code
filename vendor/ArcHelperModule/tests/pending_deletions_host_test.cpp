// 待删清单批量路径的离线验证 —— W5 报告 §10 尾列"可离线先做"的五件套：
//   ① 安全 token ② 去重 ③ 512 整批拒绝 ④ 批量写入行数 ⑤ 启动真删。
// 外加两条回归：单条 `AppendPendingDeletion` 行为不变（DoD-10）、
// 读端 512 上限的**返回值**与改造前一致（只是多一条告警日志）。
// 纯文件逻辑，不需要设备。
#include <cassert>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "manager/custom_chart/PendingDeletions.hpp"
#include "utils/Log.h"

namespace {

using arc_helper::custom_chart_paths::AppendPendingDeletion;
using arc_helper::custom_chart_paths::ApplyPendingDeletions;
using arc_helper::custom_chart_paths::BatchAppendPendingDeletions;
using arc_helper::custom_chart_paths::ClearPendingDeletions;
using arc_helper::custom_chart_paths::PendingDeletion;
using arc_helper::custom_chart_paths::ReadPendingDeletions;

bool Contains(std::string_view text, std::string_view needle) {
    return text.find(needle) != std::string_view::npos;
}

// 抓模块日志：批量拒绝与读端截断都要求"留下可见证据"，光看返回值证明不了。
std::vector<std::string> g_logs;

void CaptureLogcat(int, const char *line) { g_logs.emplace_back(line ? line : ""); }

bool AnyLogContains(std::string_view needle) {
    for (const auto &line : g_logs) {
        if (Contains(line, needle)) return true;
    }
    return false;
}

PendingDeletion Entry(std::string package_name, std::string hash) {
    return PendingDeletion{.package_name = std::move(package_name), .hash = std::move(hash)};
}

// 真机练习谱包名的形态（W5 报告 §7：`deinosphainein_FTR_t_0-164526_050.zip`）。
std::vector<PendingDeletion> PracticeBatch(size_t count) {
    std::vector<PendingDeletion> entries;
    entries.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        entries.push_back(Entry("deinosphainein_FTR_t_" + std::to_string(i) + "-164526_050.zip",
                                std::string(16, char('a' + (i % 26))) + std::to_string(i)));
    }
    return entries;
}

std::vector<PendingDeletion> NumberedBatch(size_t count, std::string_view prefix) {
    std::vector<PendingDeletion> entries;
    entries.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        entries.push_back(Entry(std::string(prefix) + std::to_string(i) + ".zip",
                                std::string(prefix) + "_hash_" + std::to_string(i)));
    }
    return entries;
}

// 直接落盘 N 行合法记录（模拟"清单里已有存量"）。
void SeedLines(const std::string &path, size_t count) {
    std::filesystem::create_directories(std::filesystem::path(path).parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    for (size_t i = 0; i < count; ++i) {
        out << "seed_" << i << ".zip\tseedhash_" << i << '\n';
    }
}

size_t LineCount(const std::string &path) {
    std::ifstream input(path, std::ios::binary);
    size_t lines = 0;
    std::string line;
    while (std::getline(input, line)) ++lines;
    return lines;
}

} // namespace

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const std::filesystem::path root(argv[1]);
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const std::filesystem::path cache_dir = root / "cache";
    std::string error;
    arc_helper::Logger::Instance().SetLogcatWriterForTesting(&CaptureLogcat);

    // ① 安全 token：一条不合法 ⇒ **整批**拒绝，合法的那条也不写（防路径穿越）。
    {
        const std::string path = (cache_dir / "token" / "pending-deletes.txt").string();
        const std::vector<PendingDeletion> batch{
            Entry("fine.zip", "hash_ok"), Entry("../escape.zip", "hash_x"),
        };
        assert(!BatchAppendPendingDeletions(path, batch, error));
        assert(Contains(error, "escape.zip"));
        assert(!std::filesystem::exists(path));  // ★ 连合法条目都没落盘
        assert(ReadPendingDeletions(path, nullptr).empty());

        const std::vector<PendingDeletion> bad_hash{Entry("a.zip", "has/slash")};
        assert(!BatchAppendPendingDeletions(path, bad_hash, error));
        const std::vector<PendingDeletion> empty_hash{Entry("a.zip", "")};
        assert(!BatchAppendPendingDeletions(path, empty_hash, error));
        assert(!std::filesystem::exists(path));
        assert(AnyLogContains("整批拒绝登记"));
    }

    // ② 去重：批内重复只写一次；已在清单上的不重复写；整批都已存在 ⇒ 幂等成功。
    {
        const std::string path = (cache_dir / "dedup" / "pending-deletes.txt").string();
        assert(AppendPendingDeletion(path, Entry("a.zip", "ha"), error));
        const std::vector<PendingDeletion> batch{
            Entry("a.zip", "ha"), Entry("b.zip", "hb"), Entry("b.zip", "hb"),
        };
        assert(BatchAppendPendingDeletions(path, batch, error));
        assert(LineCount(path) == 2);
        assert(BatchAppendPendingDeletions(path, {Entry("a.zip", "ha"), Entry("b.zip", "hb")},
                                           error));
        assert(LineCount(path) == 2);  // 幂等：没有重复行
        const auto read_back = ReadPendingDeletions(path, nullptr);
        assert(read_back.size() == 2);
        assert(read_back[0].package_name == "a.zip" && read_back[1].package_name == "b.zip");
    }

    // ③ 512 上限：越界 ⇒ 整批拒绝、**不写半截**；恰好补到 512 ⇒ 允许；再写 ⇒ 拒。
    {
        const std::string path = (cache_dir / "cap" / "pending-deletes.txt").string();
        SeedLines(path, 500);
        assert(!BatchAppendPendingDeletions(path, NumberedBatch(20, "over"), error));
        assert(Contains(error, "20") && Contains(error, "500") && Contains(error, "512"));
        assert(LineCount(path) == 500);  // ★ 一条也没写
        // 拒绝还得留下可见证据：调用方拿到 error，日志里也要能查到是哪一批。
        assert(AnyLogContains("超过 512 条上限"));

        assert(BatchAppendPendingDeletions(path, NumberedBatch(12, "edge"), error));
        assert(LineCount(path) == 512);  // 恰好到上限，允许

        assert(!BatchAppendPendingDeletions(path, NumberedBatch(1, "one"), error));
        assert(LineCount(path) == 512);

        // 同一条记录已在清单上时 ⇒ 幂等成功，不因"越界"误判为拒绝。
        assert(BatchAppendPendingDeletions(path, {Entry("seed_0.zip", "seedhash_0")}, error));
        assert(LineCount(path) == 512);
    }

    // ④ 批量写入行数正确 + 读回内容与顺序一致（空批 = 什么都不做、返回成功）。
    {
        const std::string path = (cache_dir / "rows" / "pending-deletes.txt").string();
        assert(BatchAppendPendingDeletions(path, {}, error));
        assert(!std::filesystem::exists(path));

        assert(BatchAppendPendingDeletions(path, PracticeBatch(7), error));
        assert(LineCount(path) == 7);
        size_t bad = 1;
        const auto read_back = ReadPendingDeletions(path, &bad);
        assert(bad == 0);
        assert(read_back.size() == 7);
        const auto submitted = PracticeBatch(7);
        for (size_t i = 0; i < 7; ++i) {
            assert(read_back[i].package_name == submitted[i].package_name);
            assert(read_back[i].hash == submitted[i].hash);
        }
    }

    // ⑤ 启动真删：登记 → 读回 → ApplyPendingDeletions 删包文件与缓存目录 → 清单清空。
    {
        const std::filesystem::path apply_root = root / "apply";
        const std::filesystem::path charts = apply_root / "charts";
        const std::filesystem::path cache = apply_root / "cache";
        std::filesystem::create_directories(charts);
        std::filesystem::create_directories(cache);
        const std::string path = (cache / "pending-deletes.txt").string();

        const auto batch = PracticeBatch(7);
        for (const auto &entry : batch) {
            std::ofstream(charts / entry.package_name) << "zip-bytes";
            const auto song_dir = cache / entry.hash / "song";
            std::filesystem::create_directories(song_dir);
            std::ofstream(song_dir / "base.ogg") << "ogg";
        }
        assert(BatchAppendPendingDeletions(path, batch, error));
        assert(LineCount(path) == 7);

        const auto pending = ReadPendingDeletions(path, nullptr);
        assert(pending.size() == 7);
        // 真删只应发生在启动阶段（曲库建立之前）——这里模拟的就是那一次调用。
        const size_t removed =
            ApplyPendingDeletions(path, charts.string(), cache.string(), pending);
        assert(removed == 7);
        for (const auto &entry : batch) {
            assert(!std::filesystem::exists(charts / entry.package_name));
            assert(!std::filesystem::exists(cache / entry.hash));
        }
        // 没被登记的包不能被动过（这里用源曲包名模拟红线②）。
        std::ofstream(charts / "cyaegha.zip") << "source-pack";
        const size_t nothing = ApplyPendingDeletions(path, charts.string(), cache.string(), {});
        assert(nothing == 0);
        assert(std::filesystem::exists(charts / "cyaegha.zip"));

        ClearPendingDeletions(path);
        assert(!std::filesystem::exists(path));
    }

    // ⑥ 回归：单条 `AppendPendingDeletion` 的既有语义一字未改（DoD-10）。
    {
        const std::string path = (cache_dir / "single" / "pending-deletes.txt").string();
        assert(AppendPendingDeletion(path, Entry("x.zip", "h1"), error));
        assert(error.empty());
        assert(AppendPendingDeletion(path, Entry("x.zip", "h1"), error));  // 幂等
        assert(LineCount(path) == 1);
        assert(!AppendPendingDeletion(path, Entry("../x.zip", "h2"), error));
        assert(!error.empty());
        assert(LineCount(path) == 1);
    }

    // 读端上限的返回值保持不变：600 行仍然只回 512 条（改造后多的是**告警日志**）。
    {
        const std::string path = (cache_dir / "overflow" / "pending-deletes.txt").string();
        SeedLines(path, 600);
        size_t bad = 1;
        const auto read_back = ReadPendingDeletions(path, &bad);
        assert(read_back.size() == 512);
        assert(bad == 0);
        assert(read_back.front().package_name == "seed_0.zip");
        assert(read_back.back().package_name == "seed_511.zip");
        // 静默丢 88 条是本轮要修掉的存量隐患：现在必须能在日志里看到。
        assert(AnyLogContains("待删清单超过 512 条上限"));
        assert(AnyLogContains("另有 88 条未收录"));
    }

    arc_helper::Logger::Instance().ResetForTesting();
    return 0;
}
