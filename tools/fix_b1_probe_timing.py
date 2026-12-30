# -*- coding: utf-8 -*-
"""把 B1 注册表诊断从"装机时"挪到"第一次难度筛选时"。

原因（实测）：装机发生在资产层初始化早期，那时 registry 还没被 songs/songlist 填好，
得到的是"559/559 全查不到"的**假结论**。难度筛选在"选曲界面建列表"时才跑，
那时曲库铁定已就绪。
"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\vendor\ArcHelperModule\src\features\AssetVirtualizer.cpp")

OLD1 = '''    installed_ = true;
    // B1 诊断：装机即报一次注册表覆盖情况。游戏启动时注册表刚由 songs/songlist 建好，
    // 这一份读数就是注册表里到底有哪些自制曲的基准，和生成后再报的那次对比即可定性。
    ReportRegistryCoverage();
    ARC_LOGI("Hook install OK");'''
NEW1 = '''    installed_ = true;
    // 注意：**不要**在这里问注册表 —— 装机发生在资产层初始化早期，那时 registry
    // (profile 的 song_registry_global) 还没被 songs/songlist 填好，实测会得到
    // "559/559 全查不到"的假结论。改在第一次难度筛选时问（那时曲库已就绪）。
    ARC_LOGI("Hook install OK");'''

OLD2 = '''    static std::atomic<uint64_t> g_filter_calls{0};
    const auto call_no = g_filter_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    const size_t incoming = IsValidRuntimeList(result)'''
NEW2 = '''    static std::atomic<uint64_t> g_filter_calls{0};
    const auto call_no = g_filter_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    // B1 诊断：难度筛选只在"选曲界面建列表"时跑，此时曲库/注册表铁定已就绪 ——
    // 在这里问一次"自制曲在不在引擎注册表里"，读数才可信。
    if (call_no == 1) ReportRegistryCoverage();
    const size_t incoming = IsValidRuntimeList(result)'''

OLD3 = '''    static std::atomic<bool> reported{false};
    if (reported.exchange(true)) return;      // 每次进程只报一次，避免刷日志
'''


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    for name, old, new in (("OLD1", OLD1, NEW1), ("OLD2", OLD2, NEW2), ("OLD3", OLD3, "")):
        count = text.count(old)
        if count != 1:
            print("%s 命中 %d 次（期望 1）—— 中止，不改文件" % (name, count))
            return 1
        text = text.replace(old, new, 1)
    PATH.write_text(text, encoding="utf-8", newline="\n")
    print("三处都改好了")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
