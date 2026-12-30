#pragma once

// 删除自制曲 / 辨认自制曲时用到的**纯函数**（不碰游戏状态、不碰全局量）。
//
// 为什么单独放一个头文件：AGENTS.md 要求"只碰调用方内存的纯算法"能被 host 覆盖。
// 这里几个函数决定了"删哪个目录"与"这个 id 是不是我们的"，一旦算错就会删错东西
// —— 必须能离线逐例验证（`tools/DeletePathVerify.cpp` 直接 include 本文件）。

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace arc_helper::custom_chart_paths {

// 与 `CustomChartImporter.cpp` 里的同名函数**必须逐字等价**（同一套 id 派生规则）。
// `max_length` 由调用方传 `cfg::custom_charts::kMaxSanitizedIdLength`。
inline std::string SanitizeId(std::string_view input, std::string_view fallback,
                              size_t max_length) {
    std::string out;
    out.reserve(std::min(input.size(), max_length));
    for (const unsigned char c : input) {
        if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
        } else if ((c == '_' || c == '-') && !out.empty() && out.back() != '_') {
            out.push_back('_');
        }
        if (out.size() == max_length) break;
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out.empty() ? std::string(fallback) : out;
}

// `<cache_dir>/<包hash>/<song_id>/...` 里的歌曲资源目录（不含结尾 '/'）。
//
// 靠**从右往左**找 `/<song_id>/`：song_id 自己是 `ah_<简称>_<hash8>` 形态，
// 也可能出现在别的路径片段里，所以取最后一次出现的位置最稳。
// 找不到时返回空串 —— 调用方必须当成失败处理，不许拿空串当路径删。
inline std::string SongCacheDirOf(std::string_view audio_path, std::string_view song_id) {
    if (song_id.empty()) return {};
    const std::string needle = "/" + std::string(song_id) + "/";
    const size_t at = audio_path.rfind(needle);
    if (at == std::string_view::npos) return {};
    return std::string(audio_path.substr(0, at + needle.size() - 1));
}

// 目录是否为空（不存在也算空）。用于判断"该包只剩这一首"时能否连包目录一起删。
inline bool DirectoryIsEmpty(const std::string &dir) {
    std::error_code exists_error;
    if (!std::filesystem::exists(dir, exists_error)) return true;
    std::error_code iterate_error;
    std::filesystem::directory_iterator it(dir, iterate_error);
    if (iterate_error) return false;
    return it == std::filesystem::directory_iterator{};
}

// `cache/<包hash>` 这个包缓存目录（不含结尾 '/'）。
//
// 用途：删掉源包之后，把这个包的缓存整目录清掉（留着没用，而且下次重扫的
// 清理步骤本来也会删它）。找不到返回空串 —— 调用方**不许**拿空串当路径删，
// 否则会误删 `cache/` 本身。
inline std::string CacheDirOf(std::string_view audio_path, std::string_view package_hash) {
    if (package_hash.empty()) return {};
    const std::string needle = "/" + std::string(package_hash);
    const size_t at = audio_path.rfind(needle);
    if (at == std::string_view::npos) return {};
    const std::string candidate(audio_path.substr(0, at));
    // 只在它确实像缓存目录时才接受（防御：audio_path 结构变了也不能删上层目录）
    const size_t slash = candidate.rfind('/');
    if (slash == std::string::npos) return {};
    return slash == 0 ? std::string{} : candidate;
}

} // namespace arc_helper::custom_chart_paths
