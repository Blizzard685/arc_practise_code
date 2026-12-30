#include "manager/custom_chart/PendingDeletions.hpp"

#include <filesystem>
#include <format>
#include <fstream>
#include <system_error>
#include <unordered_set>

#include "utils/Log.h"

namespace arc_helper::custom_chart_paths {
namespace {

// 安全阀：清单最多这么多行（防止坏文件导致启动时删太多东西）。
constexpr size_t kMaxPendingEntries = 512;

// 包名与 hash 都必须"看起来干净"才允许参与删除 —— 这是**防误删**的关键：
// 一旦有人往清单里塞了 `..` 或 `/`，就绝不能拿去拼路径。
bool IsSafeToken(std::string_view value) {
    if (value.empty() || value.size() > 256) return false;
    for (const char c : value) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return value != "." && value != "..";
}

std::string Trim(std::string_view value) {
    size_t b = 0;
    size_t e = value.size();
    while (b < e && (value[b] == ' ' || value[b] == '\t' || value[b] == '\r')) ++b;
    while (e > b && (value[e - 1] == ' ' || value[e - 1] == '\t' || value[e - 1] == '\r')) --e;
    return std::string(value.substr(b, e - b));
}

} // namespace

bool AppendPendingDeletion(const std::string &path, const PendingDeletion &entry,
                           std::string &error) {
    error.clear();
    if (!IsSafeToken(entry.package_name) || !IsSafeToken(entry.hash)) {
        error = "包名或 hash 不合法，拒绝登记（防误删）";
        return false;
    }
    // 去重：同包名 + 同 hash 已经登记过就不再写
    size_t bad = 0;
    for (const auto &existing : ReadPendingDeletions(path, &bad)) {
        if (existing.package_name == entry.package_name && existing.hash == entry.hash) {
            return true;
        }
    }
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    std::ofstream file(path, std::ios::binary | std::ios::app);
    if (!file) {
        ARC_LOGW("待删清单打不开（单条追加）：%s", path.c_str());
        error = "打不开待删清单（存储空间或权限问题）";
        return false;
    }
    file << entry.package_name << '\t' << entry.hash << '\n';
    if (!file) {
        ARC_LOGW("待删清单写入失败（单条追加）：%s", path.c_str());
        error = "写待删清单失败（存储空间或权限问题）";
        return false;
    }
    return true;
}

bool BatchAppendPendingDeletions(const std::string &path,
                                 const std::vector<PendingDeletion> &entries,
                                 std::string &error) {
    error.clear();
    if (entries.empty()) return true;

    // ① 安全预检：任何一条不过 `IsSafeToken` 就整批不写（与单条版同一把尺）。
    for (const auto &entry : entries) {
        if (!IsSafeToken(entry.package_name) || !IsSafeToken(entry.hash)) {
            error = "包名或 hash 不合法，整批拒绝登记（防误删）：" + entry.package_name;
            ARC_LOGW("批量登记被拒：%s", error.c_str());
            return false;
        }
    }

    // ② 现有清单只读一次；去重键 = 包名 + NUL + hash（同单条版"同名同 hash"的判据，
    //    NUL 不可能出现在安全 token 里，所以拼接不会产生歧义）。
    size_t bad = 0;
    const auto existing = ReadPendingDeletions(path, &bad);
    std::unordered_set<std::string> seen;
    seen.reserve(existing.size() + entries.size());
    for (const auto &entry : existing) {
        seen.insert(entry.package_name + '\0' + entry.hash);
    }
    std::vector<PendingDeletion> fresh;
    fresh.reserve(entries.size());
    for (const auto &entry : entries) {
        if (seen.insert(entry.package_name + '\0' + entry.hash).second) {
            fresh.push_back(entry);
        }
    }

    // ③ 整批预检：越界就等于"写了也会被读端静默丢掉"，所以一条都不写。
    if (existing.size() + fresh.size() > kMaxPendingEntries) {
        error = std::format("待新增 {} 条 + 清单已有 {} 条，超过 {} 条上限，一条也没写。"
                            "请分批删除（先删一部分、重启生效后再删剩下的）。",
                            fresh.size(), existing.size(), kMaxPendingEntries);
        ARC_LOGW("批量登记被拒：%s", error.c_str());
        return false;
    }
    // 全部已在清单上 ⇒ 幂等成功（不重复写，也不算失败）。
    if (fresh.empty()) return true;

    // ④ 内存里拼好，一次落盘（写完 close 再查状态，才拿得到 flush 的失败）。
    std::string blob;
    for (const auto &entry : fresh) {
        blob += entry.package_name;
        blob += '\t';
        blob += entry.hash;
        blob += '\n';
    }
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    std::ofstream file(path, std::ios::binary | std::ios::app);
    if (!file) {
        ARC_LOGW("待删清单打不开（批量追加）：%s", path.c_str());
        error = "打不开待删清单（存储空间或权限问题）";
        return false;
    }
    file << blob;
    file.close();
    if (!file) {
        ARC_LOGW("待删清单写入失败（批量追加）：%s", path.c_str());
        error = "写待删清单失败（存储空间或权限问题）";
        return false;
    }
    ARC_LOGI("批量登记：新增 %zu 条待删记录（清单原有 %zu 条，本批提交 %zu 条）",
             fresh.size(), existing.size(), entries.size());
    return true;
}

std::vector<PendingDeletion> ReadPendingDeletions(const std::string &path, size_t *bad_lines) {
    std::vector<PendingDeletion> out;
    if (bad_lines) *bad_lines = 0;
    std::ifstream file(path, std::ios::binary);
    if (!file) return out;
    std::string line;
    // 超出上限、没能收录的行数。**返回内容与改造前一致**（依旧最多 512 条、坏行依旧跳过），
    // 改的只是"循环到 EOF 而不是到 512 就停"，好让残留风险在日志里可见：
    // 写入端已有整批预检，这里防的是别的写者绕过预检。
    size_t overflow = 0;
    while (std::getline(file, line)) {
        if (line.empty()) continue;
        if (out.size() >= kMaxPendingEntries) {
            ++overflow;
            continue;
        }
        const size_t tab = line.find('\t');
        PendingDeletion entry;
        if (tab == std::string::npos) {
            entry.package_name = Trim(line);
        } else {
            entry.package_name = Trim(line.substr(0, tab));
            entry.hash = Trim(line.substr(tab + 1));
        }
        if (!IsSafeToken(entry.package_name) || !IsSafeToken(entry.hash)) {
            if (bad_lines) ++*bad_lines;
            continue;
        }
        out.push_back(std::move(entry));
    }
    if (overflow > 0) {
        ARC_LOGW("待删清单超过 %zu 条上限：另有 %zu 条未收录，它们会在清单清空时永久丢失"
                 "（写入端预检被绕过了？）：%s",
                 kMaxPendingEntries, overflow, path.c_str());
    }
    return out;
}

size_t ApplyPendingDeletions(const std::string &pending_path, const std::string &charts_dir,
                             const std::string &cache_dir,
                             const std::vector<PendingDeletion> &entries) {
    size_t removed = 0;
    for (const auto &entry : entries) {
        bool did_something = false;
        // ① 包文件
        const std::filesystem::path package = std::filesystem::path(charts_dir) /
                                              entry.package_name;
        std::error_code ec;
        if (std::filesystem::exists(package, ec)) {
            std::error_code rm_ec;
            std::filesystem::remove(package, rm_ec);
            if (rm_ec) {
                ARC_LOGW("启动清理：删包失败 %s：%s", package.string().c_str(),
                         rm_ec.message().c_str());
            } else {
                did_something = true;
                ARC_LOGI("启动清理：已删除源包 %s", package.string().c_str());
            }
        }
        // ② 包缓存目录
        const std::filesystem::path hash_dir = std::filesystem::path(cache_dir) / entry.hash;
        std::error_code exists_ec;
        if (std::filesystem::exists(hash_dir, exists_ec)) {
            std::error_code rm_ec;
            const auto n = std::filesystem::remove_all(hash_dir, rm_ec);
            if (rm_ec) {
                ARC_LOGW("启动清理：清缓存失败 %s：%s", hash_dir.string().c_str(),
                         rm_ec.message().c_str());
            } else {
                did_something = true;
                ARC_LOGI("启动清理：已清包缓存 %s（%zu 项）", hash_dir.string().c_str(),
                         static_cast<size_t>(n));
            }
        }
        if (did_something) ++removed;
    }
    (void)pending_path;
    return removed;
}

void ClearPendingDeletions(const std::string &path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
    if (ec) {
        ARC_LOGW("清空待删清单失败 %s：%s", path.c_str(), ec.message().c_str());
    }
}

} // namespace arc_helper::custom_chart_paths
