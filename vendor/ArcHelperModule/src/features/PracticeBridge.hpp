#pragma once

// 原生 UI → Java 业务逻辑的桥（对应 Java 侧 `com.arcpractice.PracticeBridge`）。
//
// ## 为什么单独一个类
// 模块此前只有 Java→native；"原生练习页要调 Java 生成器"是全新的方向。
// 桥的形态按 `utils/JniBridge.hpp` 的三条硬规则设计：
//   · 类引用只在 `JNI_OnLoad` 里取（那条线程的 class loader 才能看到 APK dex）并做全局引用；
//   · `jmethodID` 可以缓存、跨线程可用（它是稳定的 ArtMethod*）；
//   · 每个方法内部自己 `GetEnv`/`AttachCurrentThread`，绝不在 GL 线程跑重活。
//
// ## 线程约定（**调用方必须遵守**）
//   · `QuerySelection()` / `ChartMetrics()`：轻量（读资产、解析 songlist），
//     可从 GL 线程调，但仍建议只在"建页面"这种一次性时机调。
//   · `Generate()`：**重活（数秒）**，调用方必须自己在 worker 线程里调。
//     GL 线程调它会卡住渲染（本仓库有过"非 GL 线程碰 UI 崩"的反证，反向同理）。

#include <jni.h>

#include <string>

#include "utils/JniBridge.hpp"

namespace arc_helper {

// "当前光标"的一次性快照（**一次问完**，避免"拿 A 的 id 用 B 的判定"）。
struct PracticeSelection {
    bool ok = false;
    std::string error;      // ok=false 时的原因（可直接显示给用户）
    std::string song_id;
    int slot = 2;           // 0..4 = PST/PRS/FTR/BYD/ETR
    std::string diff_letter;
    int rating = 0;
    int note_count = 0;
    int chart_max_ms = 60000;
    bool custom = false;    // 自制谱（练习功能要拒绝）
    std::string title;
};

// 难度相关指标（换难度后必须重算，否则区间上限还是旧难度的）。
struct PracticeMetrics {
    bool ok = false;
    std::string error;
    int rating = 0;
    int note_count = 0;
    int chart_max_ms = 60000;
};

// 生成结果。
struct PracticeGenerateResult {
    bool ok = false;
    std::string error;
    std::string title;
    std::string span_text;
    std::string speed_text;
    std::string stretch_text;
    int declared_density = 0;
    int actual_density = 0;
    bool density_exact = false;
    long long zip_bytes = 0;
    std::string zip_name;
};

class PracticeBridge {
public:
    static PracticeBridge &Instance();

    // 只在 `JNI_OnLoad` 里调一次；失败不致命（`Ready()` 会一直 false，原生页自己降级）。
    void CaptureJni(JNIEnv *env);
    bool Ready() const { return class_ != nullptr && m_query_ != nullptr; }

    // 轻量：可 GL 线程。
    bool QuerySelection(PracticeSelection &out);
    bool ChartMetrics(const std::string &song_id, int slot, PracticeMetrics &out);

    // 重活：**必须**在 worker 线程调。
    bool Generate(const std::string &song_id, int slot, const char *mode, int start_value,
                  int end_value, double speed, int stretch_mode, PracticeGenerateResult &out);

    // ★ 生成成功之后**必须**调它，否则曲库里看不到新谱。
    //   对应 Java 的 `PracticeUi.nativeReloadCharts()`（`AssetVirtualizer.cpp:2394-2420`，
    //   2026-10-19 校准：原写 1913-1939 已漂移）：
    //   重扫练习谱目录 + 丢掉合并 songlist 缓存 + **请引擎重新解析曲库**。
    //   悬浮面板在生成成功后就是调它（`PracticeUi.java:1195`，2026-10-19 校准行号）—— 原生页必须照做，
    //   否则就是"生成成功但曲库找不到"（需求方 2026-10-06 实测反馈）。
    //   ⚠️ 也必须在 worker 线程调：它内部会**重放引擎的曲库解析器**（较重），
    //      而引擎自己也是在后台线程调那个解析器的（`AssetVirtualizer.cpp:249-255`）。
    bool ReloadCharts(std::string &reply);

    // ★ 登记删除"当前选中"的练习谱面。
    //   语义与悬浮面板完全一致（`PracticeUi.java:348-385` `deleteCurrentSelection`，
    //   2026-10-19 校准行号）：**登记，不立刻删** ——
    //   真正删除发生在**下次启动、曲库建立之前**，因为游戏正用着它已加载的资源，
    //   当场删会把游戏弄崩（面板注释记载这是**实测**结论）。
    //   官谱一律拒绝（本项目硬约束）。官方曲目与资产不动。
    bool DeleteSelected(std::string &reply);

    // ★ 弹"确认删除"并走完整个 Deleting 流程 —— **完全复用悬浮面板那一套 Java UI**。
    //   需求方 2026-10-06："删除功能应该和生成功能完全一样啊，逻辑直接照抄悬浮窗的"。
    //   Java 侧就是面板的 `deleteCurrentSelection`（`PracticeUi.java:348-385`，2026-10-19 校准）：
    //   确认框（「登记删除」/「不删」）→ 后台线程调 native 登记 → `showDeleteReply`
    //   显示结果（含「现在重启」）⇒ **我方一行 UI 都不用造**。
    bool ShowDeleteDialog(std::string &reply);

    // ★ 用**面板同款 AlertDialog** 显示一条信息（生成结果等）。
    //   需求方 2026-10-06："为什么不直接用原来 java 悬浮窗的反馈呢"。
    bool ShowInfo(const std::string &title, const std::string &message, std::string &reply);

    // ★ A1「一键删除全部练习谱」：弹**面板同款确认框**（预览 → 确认 → 登记 → 结果）。
    //   与 `ShowDeleteDialog` 完全同形：Java 侧一行 UI 都不用新造，
    //   批量判据仍在 native（`CustomCharts::DeleteAllPractice`），Java 只展示数字。
    bool ShowDeleteAllDialog(std::string &reply);

    // 日志用：一条 "OK\t..." / "FAILED\t..." 回复里的失败原因。
    static std::string AfterFailed(const std::string &reply);

private:
    PracticeBridge() = default;

    jclass class_ = nullptr;
    jmethodID m_query_ = nullptr;
    jmethodID m_metrics_ = nullptr;
    jmethodID m_generate_ = nullptr;
    jmethodID m_config_bool_ = nullptr;
    jmethodID m_reload_ = nullptr;
    jmethodID m_delete_ = nullptr;
    jmethodID m_show_delete_ = nullptr;
    jmethodID m_show_delete_all_ = nullptr;
    jmethodID m_show_info_ = nullptr;
};

} // namespace arc_helper
