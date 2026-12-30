#pragma once

// B3 · 运行时练习模式（局内倍率）—— 时间轴侧。
//
// ## 依据（全部已确认，见 `计划B3-运行时练习模式.md` §7.1/§7.3）
//
// 游戏内时间 `t = Timer.msA(+0x20) − Timer.msB(+0x28)`（毫秒）；
// `Timer*` 由 `Gameplay+0x30` 指向，`Gameplay*` 由 `GameScene+0x3E0` 指向。
// **每帧唯一刷新点**是 `Timer::update`（本 profile `0xD6FA64`）：
//   · 正常一局走"活分支"：`msA = steady_clock_ms() − Timer+0x10`（**没有 delta 可乘**）；
//   · 暂停时 `Timer+0x2C != 0`，update 把 `msB` 重算为 `msA − Timer+0x24` ⇒ `t` 冻结。
// 所以**不能**改累加点（那是非活分支），也**不能**改读取点（全库有 ≥13 份内联副本）。
//
// ## 做法（方案 C）
//
// 在 `Timer::update` 的**后置**位置回写 `msB`：
//   维护我们自己的缩放时间 `S += k × Δ(msA)`，然后写 `Timer.msB = Timer.msA − S`。
// 全库所有读取点算的都是 `msA − msB` ⇒ **一处改动即可改变所有读取点看到的 t**。
//
// ## 已确认的副作用（这是"练习模式"要的，勿当 bug 修）
//
// 判定窗口跟着变慢：判定拿 `t` 与 `note->timeStart/timeEnd` 比，预窗口是 `t+100`
// （**谱面毫秒**）⇒ 0.5× 时等于现实 200 ms。玩家"相对节奏"不变，绝对反应时间放宽。
//
// ## ⚠️ 音频必须同时改
//
// 时间轴跑的是 `steady_clock`，**完全不看音频位置** ⇒ 只改时间轴会立刻与音乐脱节。
// 音频侧见 `AudioSpeed.hpp`（`SetPitch` + 反向 PitchShift DSP）。

#include <atomic>
#include <cstdint>

#include "features/Feature.hpp"
#include "game/GameProfile.hpp"

namespace arc_helper {

class RuntimeSpeed : public Feature {
public:
    static RuntimeSpeed &Instance();

    void Install(const cfg::GameProfile &profile);

    // 设置倍率（0.25~2.0，1.0 = 原速）。线程安全；下一帧生效。
    // 返回实际生效的值（被夹到合法区间）。
    double SetSpeed(double speed);
    double Speed() const { return speed_.load(std::memory_order_acquire); }

    // 是否已装上钩子（面板用来判断"这局能不能改倍率"）。
    bool Installed() const { return installed_; }

    // 暂停时引擎自己会冻结时间；倍率只影响"运行中"的时间推进。
    double AppliedSpeed() const { return applied_.load(std::memory_order_acquire); }

    // 由 hook 调用：记录"这一帧实际作用到时间轴上的倍率"（面板可用来显示状态）。
    void NoteApplied(double speed) { applied_.store(speed, std::memory_order_release); }

private:
    RuntimeSpeed();

    bool installed_ = false;
    std::atomic<double> speed_{1.0};
    // 上一次"实际作用到时间轴"的倍率（面板可用来显示"这一帧是不是已经在 0.5×"）。
    std::atomic<double> applied_{1.0};

    // 配置项：`RuntimeSpeed.initial_speed`（0.25~2.0）。
    // ⚠️ 名字不要叫 `speed`：那会与上面的 `Speed()` 撞名（宏会生成 `speed_` 成员）。
    AH_CFG(initial_speed, 1.0, 0.25, 2.0);

    // ⚠️ **总开关，默认关**（需求方 2026-10-05 定的优先级：练习**过程中**改倍率暂缓，
    // 练习面板里的倍率/切片（= 生成器）照旧保留）。
    //
    // 为什么连"倍率设 1.0"也不保留：这个钩子装在 `Timer::update` —— **时间轴最关键的位置**，
    // 玩家的每一帧都要经过我们的代码。真机实测出现过"进歌即闪退（pc=0）"，
    // 在没有需求的前提下，没有理由让所有帧都冒这个风险。
    // 要重启这条线（以后和 AI / 红蓝谱一起做）时：把 `enabled` 置 true 再排查。
    AH_CFG(enabled, false, [](bool) { return true; });
};

// 供 hook 使用的自由函数（签名要与引擎侧 `Timer::update(Timer*)` 一致）。
using TimerUpdateFn = void (*)(uintptr_t timer);
void TimerUpdateHook(uintptr_t timer);

} // namespace arc_helper
