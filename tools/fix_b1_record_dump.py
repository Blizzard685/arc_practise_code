# -*- coding: utf-8 -*-
"""给 AssetVirtualizer.cpp 插入 B1 诊断②：运行期记录转储 + 逐字节差异对比。

为什么需要（实测依据）：注册表覆盖检查给出"559 首自制曲全部登记在册（查不到 0 首）"，
说明新谱**已经在引擎注册表里**，问题是"登记在册却画不出来" ⇒ 症结在**记录内容**
（引擎按记录里的字段决定归哪个包/显不显示/排在哪）或**渲染路径**。
拿一首已知能正常显示的自制曲和出问题那首逐字节对比，差异字段就是嫌疑人。
"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(
    r"D:\vscode-Programs\ARC\vendor\ArcHelperModule\src\features\AssetVirtualizer.cpp")

PROBE = '''// B1 诊断②：把曲目的**运行期记录原始字节**打出来，用于对比。
//
// 已知（实测）：559 首自制曲**全部**在引擎注册表里（`FindRuntimeSong` 查得到），
// 但新生成的谱面"登记在册却画不出来" ⇒ 问题在**记录内容**或**渲染路径**。
// 引擎按记录里的字段决定"归哪个包 / 显不显示 / 排在哪"，所以最直接的判据是
// 拿一首**已知能正常显示**的自制曲和出问题的那首逐字节对比。
void DumpRuntimeRecord(const char *label, uintptr_t song) {
    if (!song) {
        ARC_LOGW("记录转储[%s]：查找失败", label);
        return;
    }
    const size_t kBytes = cfg::custom_charts::kDifficultyPresenceOffset +
                          cfg::custom_charts::kDifficultyCount;
    if (!mem::ProcMaps::IsReadable(song, kBytes)) {
        ARC_LOGW("记录转储[%s]：%p 不可读（%zu 字节）", label,
                 reinterpret_cast<void *>(song), kBytes);
        return;
    }
    std::string out;
    out.reserve(kBytes * 3 + 8);
    char buf[8];
    for (size_t i = 0; i < kBytes; ++i) {
        std::snprintf(buf, sizeof(buf), "%02x", mem::Read<uint8_t>(song + i));
        out += buf;
        if ((i & 15) == 15) out += ' ';
    }
    ARC_LOGI("记录转储[%s] %p: %s", label, reinterpret_cast<void *>(song), out.c_str());
}

// B1 诊断②：同名（同 source_id）的两条记录逐字节差异。
// `keep_id` = 能正常显示的旧练习谱；`new_id` = 新生成、看不到的那首。
void DiffRuntimeRecords(const char *keep_id, const char *new_id) {
    const uintptr_t a = FindRuntimeSong(keep_id);
    const uintptr_t b = FindRuntimeSong(new_id);
    ARC_LOGI("记录对比：%s -> %p，%s -> %p", keep_id, reinterpret_cast<void *>(a),
             new_id, reinterpret_cast<void *>(b));
    DumpRuntimeRecord(keep_id, a);
    DumpRuntimeRecord(new_id, b);
    if (!a || !b) return;
    const size_t kBytes = cfg::custom_charts::kDifficultyPresenceOffset +
                          cfg::custom_charts::kDifficultyCount;
    if (!mem::ProcMaps::IsReadable(a, kBytes) || !mem::ProcMaps::IsReadable(b, kBytes)) return;
    std::string diff;
    size_t n = 0;
    for (size_t i = 0; i < kBytes; ++i) {
        const uint8_t va = mem::Read<uint8_t>(a + i);
        const uint8_t vb = mem::Read<uint8_t>(b + i);
        if (va == vb) continue;
        char buf[32];
        std::snprintf(buf, sizeof(buf), "+0x%02zx:%02x->%02x ", i, va, vb);
        diff += buf;
        if (++n >= 40) break;
    }
    ARC_LOGI("记录差异（共 %zu 处，最多列 40）：%s", n, diff.c_str());
}

bool IsValidDifficultyObject(uintptr_t difficulty_object) {'''

ANCHOR = "bool IsValidDifficultyObject(uintptr_t difficulty_object) {"

# 入口：找"最新的自制曲"（就是我们刚生成的）与"同 source_id 的旧曲"做对比，
# 并把两者的 set/source_id 一起打出来 —— 包归属（set）是"画不出来"的头号嫌疑。
ENTRY = '''// B1 诊断②入口：拿"最新导入的自制曲"和"同源旧曲"对比。
// 重点看两者的 `set`（包归属）：实测索引里新生成谱面的 set 是空串、而它能正常
// 打歌，所以嫌疑点是"引擎认为它不属于任何包 ⇒ 不画"。
void CompareNewestGeneratedSong() {
    const auto songs = CustomChartManager::Instance().ListCustomSongs();
    if (songs.size() < 2) {
        ARC_LOGW("记录对比：自制曲不足 2 首，跳过");
        return;
    }
    const auto &newest = songs.back();
    ARC_LOGI("最新自制曲：id=%s title=%s set=%s source_id=%s",
             newest.id.c_str(), newest.title.c_str(), newest.set.c_str(),
             newest.source_id.c_str());
    for (auto it = songs.rbegin() + 1; it != songs.rend(); ++it) {
        if (it->source_id.empty() || it->source_id != newest.source_id) continue;
        ARC_LOGI("同源旧曲：id=%s title=%s set=%s source_id=%s",
                 it->id.c_str(), it->title.c_str(), it->set.c_str(), it->source_id.c_str());
        DiffRuntimeRecords(it->id.c_str(), newest.id.c_str());
        return;
    }
    ARC_LOGW("记录对比：没找到同 source_id（%s）的旧曲，只转储新的",
             newest.source_id.c_str());
    DumpRuntimeRecord(newest.id.c_str(), FindRuntimeSong(newest.id));
}

bool IsValidDifficultyObject(uintptr_t difficulty_object) {'''


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    if "DumpRuntimeRecord" in text:
        print("已经插过了，跳过")
        return 0
    if text.count(ANCHOR) != 1:
        print("锚点命中 %d 次（期望 1）" % text.count(ANCHOR))
        return 1
    text = text.replace(ANCHOR, ENTRY + "\n\n" + PROBE, 1)
    if "#include <cstdio>" not in text:
        text = text.replace("#include <cstring>", "#include <cstdio>\n#include <cstring>", 1)
    # 在第一次难度筛选时顺带跑对比
    old_call = "    if (call_no == 1) ReportRegistryCoverage();"
    if text.count(old_call) != 1:
        print("调用点命中 %d 次（期望 1）" % text.count(old_call))
        return 1
    text = text.replace(
        old_call,
        old_call + "\n    if (call_no == 1) CompareNewestGeneratedSong();", 1)
    PATH.write_text(text, encoding="utf-8", newline="\n")
    print("已插入 CompareNewestGeneratedSong / DumpRuntimeRecord / DiffRuntimeRecords")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
