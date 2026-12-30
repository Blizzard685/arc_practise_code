#include "features/B1Proof.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>

#include "manager/ConfigManager.hpp"
#include "utils/Log.h"

namespace arc_helper {
namespace {

std::mutex g_proof_mutex;

std::string Timestamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return std::string(buf);
}

} // namespace

B1Proof &B1Proof::Instance() {
    static B1Proof proof;
    return proof;
}

void B1Proof::Append(const std::string &line) {
    const std::string root = ConfigManager::Instance().RootDir();
    if (root.empty()) return;
    std::lock_guard<std::mutex> lock(g_proof_mutex);
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    std::ofstream file((std::filesystem::path(root) / "b1-proof.log").string(),
                       std::ios::binary | std::ios::app);
    if (!file) return;
    file << "[" << Timestamp() << "] " << line << "\n";
}

void B1Proof::NotePanelGenerated(size_t song_count) {
    ++generation_;
    // 每次生成都记一行：这是"用户刚刚生成过"的时间锚点。
    Append("面板登记：生成+热重载 第 " + std::to_string(generation_) +
           " 次（模块曲目数=" + std::to_string(song_count) + "）");
    ARC_LOGI("B1 账本：面板生成登记 第 %llu 次（songs=%zu）", generation_, song_count);
}

void B1Proof::NoteEngineRebuild(unsigned int difficulty, size_t incoming, size_t added) {
    // 只在"面板登记过、且这一代还没记过"时写，避免每次切难度都刷盘。
    if (generation_ == 0) return;
    if (last_logged_generation_ == generation_) {
        // 同一代内只记第一条：它就是"生成之后引擎第一次重建列表"的那一刻。
        return;
    }
    last_logged_generation_ = generation_;
    Append("引擎重建：生成后第 1 次按难度建列表 → difficulty=" + std::to_string(difficulty) +
           " 传入 " + std::to_string(incoming) + " 首，追加 " + std::to_string(added) +
           " 首自制曲");
    ARC_LOGI("B1 账本：**生成之后引擎重建了列表**（difficulty=%u 传入 %zu 追加 %zu）"
             " ⇒ 新谱已被追加进引擎列表", difficulty, incoming, added);
}

unsigned long long B1Proof::Generation() const {
    std::lock_guard<std::mutex> lock(g_proof_mutex);
    return generation_;
}

void B1Proof::NoteEngineReload(bool flag_cleared, uintptr_t result) {
    // 与 NoteEngineRebuild 同一套"同一代只记第一条"的口径：只在面板登记之后写，
    // 而且只写第一条 —— 它就是"生成之后引擎第一次真正重新装载曲库"的那一刻。
    if (generation_ == 0) return;
    if (reload_logged_generation_ == generation_) return;
    reload_logged_generation_ = generation_;
    Append(std::string("引擎重载：生成后引擎调用曲库装载器 → 守卫字节") +
           (flag_cleared ? "已清零" : "未清零") + "，装载器返回 " +
           (result == 0 ? "0（真正重新装载了一遍曲库）" : "非 0（提前返回，未重装载）"));
    ARC_LOGI("B1 账本：引擎重载记录（守卫字节%s，返回 %s）",
             flag_cleared ? "已清零" : "未清零", result == 0 ? "0" : "非 0");
}

void B1Proof::NoteEngineReparse(const uintptr_t args[4], uintptr_t result) {
    // 每次生成后只记一条：它就是"面板登记之后，模块请引擎重解析的那一次"。
    if (generation_ == 0) return;
    if (reparse_logged_generation_ == generation_) return;
    reparse_logged_generation_ = generation_;
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "引擎重解析：生成后请引擎重放解析器（x0=%p x1=%p x2=%p x3=%p）→ 返回 0x%zx",
                  reinterpret_cast<void *>(args[0]), reinterpret_cast<void *>(args[1]),
                  reinterpret_cast<void *>(args[2]), reinterpret_cast<void *>(args[3]),
                  static_cast<size_t>(result));
    Append(buf);
    ARC_LOGI("B1 账本：%s", buf);
}

} // namespace arc_helper
