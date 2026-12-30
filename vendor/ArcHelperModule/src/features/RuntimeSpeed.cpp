#include "features/RuntimeSpeed.hpp"

#include <algorithm>
#include <cmath>

#include "config/CustomChartConfig.h"
#include "manager/GameManager.hpp"
#include "manager/HookManager.hpp"
#include "utils/Log.h"
#include "utils/MemoryUtils.hpp"

namespace arc_helper {
namespace {

// `Timer` 字段偏移：**与 `game/GameStructs.hpp` 里已有的 `Timer<V>` 完全一致**
// （那边有 static_assert；本文件不重复声明结构体，避免两处定义漂移）。
//   +0x20 msA（当前时间）、+0x24 暂停冻结目标（我们不用它，冻结交给引擎）、
//   +0x28 msB、+0x2C 暂停标志、+0x2D is-audio-timer、+0x34 msC
constexpr size_t kMsAOffset = 0x20;
constexpr size_t kMsBOffset = 0x28;
constexpr size_t kPausedOffset = 0x2C;
constexpr size_t kAudioTimerOffset = 0x2D;
constexpr size_t kMsCOffset = 0x34;
// 需要可读/可写校验的范围（覆盖到 +0x38）。
constexpr size_t kTimerReadableBytes = 0x3C;

// 帧间隔保护：只在 [0, 1000] ms 内累积（掉帧/后台切回不算进缩放时间，避免时间跳变）。
constexpr int64_t kMaxFrameDeltaMs = 1000;

// 模块侧的缩放时间轴（每局一份；换局靠"时间倒流"检测重置）。
struct ScaledClock {
    bool valid = false;
    uintptr_t timer = 0;
    int64_t last_raw_ms = 0;    // 上一帧引擎给的 t（msA−msB）
    int64_t scaled_ms = 0;      // 我们自己累积的缩放时间
    uint64_t frames = 0;
    uint64_t writebacks = 0;
};

ScaledClock g_clock;
std::atomic<bool> g_layout_logged{false};
std::atomic<bool> g_pause_logged{false};

// 首次运行时把 Timer 的真实读数打出来（子 agent A 标的"待复核"项：
// `+0x2D` 正常一局到底是 0 还是 1；顺带核对五个字段的取值是否合理）。
void LogLayoutOnce(uintptr_t timer, int32_t ms_a, int32_t ms_b, uint8_t paused,
                   uint8_t audio_timer, int32_t ms_c) {
    bool expected = false;
    if (!g_layout_logged.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    ARC_LOGI("运行时倍率：Timer 读数定案 timer=%p msA=%d msB=%d t=%d paused=%u "
             "is_audio_timer=%u msC=%d",
             reinterpret_cast<void *>(timer), ms_a, ms_b, ms_a - ms_b,
             static_cast<unsigned>(paused), static_cast<unsigned>(audio_timer), ms_c);
}

} // namespace

RuntimeSpeed &RuntimeSpeed::Instance() {
    static RuntimeSpeed feature;
    return feature;
}

RuntimeSpeed::RuntimeSpeed() : Feature("RuntimeSpeed") {
    // 配置里的启动倍率（`RuntimeSpeed.initial_speed`）。1.0 表示"不干预时间轴"。
    speed_.store(initial_speed_, std::memory_order_release);
    if (initial_speed_ != 1.0) {
        ARC_LOGI("运行时倍率：配置里是 %.3f×（将从开局起生效）", initial_speed_);
    }
}

double RuntimeSpeed::SetSpeed(double speed) {
    if (!std::isfinite(speed)) return Speed();
    const double clamped = std::clamp(speed, 0.25, 2.0);
    speed_.store(clamped, std::memory_order_release);
    ARC_LOGI("运行时倍率：请求 %.3f×（夹取后 %.3f×）", speed, clamped);
    return clamped;
}

void RuntimeSpeed::Install(const cfg::GameProfile &profile) {
    if (installed_) return;
    if (!enabled_) {
        ARC_LOGI("运行时倍率：默认关闭（需求方 2026-10-05：练习过程中改倍率暂缓）"
                 "—— 不挂钩、不碰时间轴；配置 RuntimeSpeed.enabled=true 可启用");
        return;
    }
    if (!profile.custom_charts.timer_update_signature_at) {
        ARC_LOGI("运行时倍率：本版本 profile 没有 timer_update 偏移，跳过（不装钩子）");
        return;
    }
    auto &hook_manager = HookManager::Instance();
    // ⚠️ 这里**只解析目标地址**（用签名定位），**不要**把解析出来的地址当成"原函数"来调 ——
    // 那正是目标函数本身。第一次实现踩过：hook 里调它 ⇒ **无限递归 ⇒ 爆栈闪退**
    // （tombstone 里 #00 后面同一地址重复十几次就是这个）。
    // 原函数一律用 `CALL_ORIG(Hook, ...)` 从 HookManager 的蹦床取（Autoplay 一直是这么做的）。
    uintptr_t addr = 0;
    void *unused_original = nullptr;
    hook_manager.ResolveFunctionPtr(addr, profile.custom_charts.timer_update_signature_at,
                                   cfg::custom_charts::kSigTimerUpdate, unused_original,
                                   "Timer::update");
    if (!addr) {
        ARC_LOGE("运行时倍率：Timer::update 定位失败，功能不可用");
        return;
    }
    auto registration = hook_manager.RegisterInlineHook(
        addr, profile.custom_charts.timer_update_signature_at,
        cfg::custom_charts::kSigTimerUpdate, TimerUpdateHook, "Timer::update");
    if (!registration || !hook_manager.CommitInlineHook(registration)) {
        ARC_LOGE("运行时倍率：钩子安装失败");
        return;
    }
    installed_ = true;
    ARC_LOGI("运行时倍率：已挂钩 Timer::update（签名 @0x%zx，入口 @%p）；当前 %.2f×",
             static_cast<size_t>(profile.custom_charts.timer_update_signature_at),
             reinterpret_cast<void *>(addr), Speed());
}

// ---------------------------------------------------------------- hook 本体
//
// 位置关系（务必记住，否则会写出"改了没用"的代码）：
//   引擎每帧调 `Timer::update(timer)`，它在体内把 msA 刷新成"单调钟 − 纪元"，
//   并在暂停时把 msB 重算成 `msA − 冻结目标`。
//   我们**在它返回之后**跑（后置），所以此时读到的 msA/msB 都是本帧的最终值；
//   我们再把 msB 改成 `msA − S`（S = 我们自己累积的缩放时间）⇒ 所有读取点看到的
//   `t = msA − msB = S` 就是我们想要的缩放时间。
void TimerUpdateHook(uintptr_t timer) {
    // ⚠️ 必须用 CALL_ORIG（取 HookManager 的蹦床）。自己存一份"原函数指针"会拿到
    // 目标函数本身 ⇒ 无限递归爆栈（已踩过，见 Install 里的注释）。
    CALL_ORIG(TimerUpdateHook, timer);   // 先让引擎自己刷新
    if (!timer) return;

    auto &self = RuntimeSpeed::Instance();
    // 只有在"倍率 == 1.0 且从未启用过"时才完全不碰游戏内存。
    // （注意：这里**不能**写成 `speed != 1.0 && !valid` 就 return —— 那会把
    //  "配置里已经是 0.5×、但还没建立缩放时间"的第一帧直接跳掉，永远起不来。）
    if (self.Speed() == 1.0 && !g_clock.valid) return;

    if (!mem::ProcMaps::IsReadable(timer, kTimerReadableBytes)) return;

    const int32_t ms_a = mem::Read<int32_t>(timer + kMsAOffset);
    const int32_t ms_b = mem::Read<int32_t>(timer + kMsBOffset);
    const uint8_t paused = mem::Read<uint8_t>(timer + kPausedOffset);
    const uint8_t audio_timer = mem::Read<uint8_t>(timer + kAudioTimerOffset);
    const int32_t ms_c = mem::Read<int32_t>(timer + kMsCOffset);
    const int32_t raw = ms_a - ms_b;

    LogLayoutOnce(timer, ms_a, ms_b, paused, audio_timer, ms_c);

    // 暂停：让引擎自己的冻结逻辑生效（此时它每帧把 msB 重算成 msA−冻结目标）。
    // 我们不回写，也不推进缩放时间 —— 这与"暂停时不走时间"一致。
    if (paused != 0) {
        bool expected = false;
        if (g_pause_logged.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            ARC_LOGI("运行时倍率：检测到暂停（paused=1），时间轴交回引擎冻结");
        }
        g_clock.valid = false;   // 恢复那一帧重新对齐
        return;
    }

    // 换局/seek 检测：时间倒流或换了 Timer 对象 ⇒ 重新对齐，不产生跳变。
    if (!g_clock.valid || g_clock.timer != timer || raw < g_clock.last_raw_ms - 2000) {
        g_clock.valid = true;
        g_clock.timer = timer;
        g_clock.last_raw_ms = raw;
        g_clock.scaled_ms = raw;      // 从引擎当前时间继续，不跳
        g_clock.frames = 0;
        g_clock.writebacks = 0;
        return;
    }

    int64_t delta = raw - g_clock.last_raw_ms;
    g_clock.last_raw_ms = raw;
    if (delta < 0) delta = 0;
    if (delta > kMaxFrameDeltaMs) delta = 0;   // 长时间卡顿/后台切回：不计入

    const double speed = self.Speed();
    g_clock.scaled_ms += static_cast<int64_t>(std::llround(static_cast<double>(delta) * speed));
    ++g_clock.frames;

    const int32_t target_ms_b = ms_a - static_cast<int32_t>(g_clock.scaled_ms);
    if (target_ms_b == ms_b) return;   // 已经一致，省一次写

    if (!mem::ProcMaps::IsWritable(timer + kMsBOffset, sizeof(int32_t))) {
        ARC_LOGW("运行时倍率：msB 不可写，跳过（timer=%p）", reinterpret_cast<void *>(timer));
        return;
    }
    mem::Write<int32_t>(timer + kMsBOffset, target_ms_b);
    ++g_clock.writebacks;
    self.NoteApplied(speed);

    // 每 600 帧（约 10 秒）打一条：证明确实在按倍率推进，且给出引擎原始时间作对照。
    if (g_clock.frames % 600 == 0) {
        ARC_LOGI("运行时倍率：%.3f× 生效中（引擎原始 t=%d ms，缩放后 S=%lld ms，"
                 "回写 %llu 次）",
                 speed, raw, static_cast<long long>(g_clock.scaled_ms),
                 static_cast<unsigned long long>(g_clock.writebacks));
    }
}

} // namespace arc_helper
