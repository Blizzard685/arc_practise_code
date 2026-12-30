#pragma once

#include <array>
#include <atomic>
#include <cstring>
#include <cstdint>

#include "game/GameProfile.hpp"
#include "features/Feature.hpp"
#include "manager/HookManager.hpp"
#include "game/GameTypes.hpp"
#include "utils/memory/PatchTransaction.hpp"

namespace arc_helper {

// Autoplay feature.
//
// Implementation strategy:
// - Gameplay loop hook (`Gameplay_processLogicNotes`): drive long-note touch state
//   each tick (holds + arcs) by calling the note virtual `setBeingTouched`.
// - Score hooks (`ScoreState_applyJudgement` / `ScoreState_applyMiss`): coerce
//   grades to Perfect Pure and (when allowed) convert misses into judgements.
// - Effect hooks: simplify judgement/miss effects to reduce visual noise.
// - Small binary patches: relax some in-game touch acceptance logic.
//
// NOTE: This code is designed to be independent from network/offline logic.
class Autoplay : public Feature {
public:
    static Autoplay &Instance();
    void Install(const cfg::GameProfile &profile);

    // 全局 autoplay 开关（练习面板用）：运行期可切，切了立刻对所有曲子生效。
    // 用原子量：钩子在游戏线程上读，开关从 UI 线程写。
    void SetEnabled(bool value) { runtime_enabled_.store(value, std::memory_order_relaxed); }
    bool Enabled() const { return runtime_enabled_.load(std::memory_order_relaxed); }

    // 角色门（选中我们的角色）/ 练习面板的开关要在**运行期**把自动播放真的打开。
    // 为什么光 SetEnabled(true) 不够：启动时 config 的 `enabled` 是关的 ⇒
    // `TryInstallHooks` 走到"判定补丁只服务 autoplay，关闭时一定不打"那一步就 return 了，
    // 六个钩子也就没 commit（25r 真机日志 `Autoplay 关闭：跳过判定补丁与钩子`，
    // `报告.md` §16.22）⇒ 翻开关翻的是没人读的原子量。
    // 这个方法把"补装钩子 + 打补丁"和"翻开关"合成一次动作，返回钩子到底就位没有。
    // 调用时机必须在选人页（不在歌里）——角色门和主菜单上的面板正是那种时机。
    bool BringUp(const char *reason);

    // `BringUp` 的**反面**：翻原子量之外，还要把补丁从引擎里还原、把六个钩子摘掉。
    // 为什么必须成对（25s 真机的教训，`报告.md` §16.23）：只翻原子量的话，那四条
    // "放宽触摸判定"的补丁和六个钩子就永远留在引擎里 ⇒ 换了角色之后真人打到的键
    // 仍被判 LOST、帧率也不回升。返回"引擎是否已经回到原版状态"。
    // 同样只在不在歌里的时候调用（撤钩子改的是正在跑的代码，时刻和打补丁一样要挑）。
    bool TearDown(const char *reason);

private:
    enum class TouchRole : uint8_t {
        None = 0,
        Arc,
    };

    // Minimal in-memory stand-in for the game's touch-like object.
    //
    // We do not attempt to mirror the full C++ type; we only write the fields
    // that the hooked functions actually read (sys_id/uid/timestamp/ndc coords).
    // Offsets are defined in `cfg::autoplay::*` and must match the game build.
    struct TouchLikeStub {
        alignas(8) uint8_t bytes[0x40];

        uintptr_t Addr() const { return reinterpret_cast<uintptr_t>(bytes); }

        void Clear() { std::memset(bytes, 0, sizeof(bytes)); }

        void SetSysId(int32_t v) {
            std::memcpy(bytes + cfg::autoplay::kTouch_sys_id_i32_off, &v, sizeof(v));
        }

        void SetNdcXY(float x, float y) {
            std::memcpy(bytes + cfg::autoplay::kTouch_ndc_x_f32_off, &x, sizeof(x));
            std::memcpy(bytes + cfg::autoplay::kTouch_ndc_y_f32_off, &y, sizeof(y));
        }

        void SetTouchUid(int32_t v) {
            std::memcpy(bytes + cfg::autoplay::kTouch_uid_i32_off, &v, sizeof(v));
        }

        void SetTimestamp(int32_t v) {
            std::memcpy(bytes + cfg::autoplay::kTouch_timestamp_i32_off, &v, sizeof(v));
        }
    };

    struct SynthTouch {
        // Stable synthetic ID range: [kSynthTouchBaseId, kSynthTouchHoldId].
        int sys_id = -1;
        TouchRole role = TouchRole::None;

        // For arc touches we keep a raw note handle and update its world->NDC
        // coords each tick.
        game::LogicArcNote note{};
        float x = 0.0f;
        float y = 0.0f;
    };

    using GameplayProcessLogicNotesFn = void (*)(uintptr_t gameplay, uintptr_t play_scene_or_ctx);
    using GameplayTryTapJudgementForTouchFn = void (*)(uintptr_t gameplay, uintptr_t touch, int lane_hint);
    using ScoreStateApplyJudgementFn = void (*)(uintptr_t score,
                                                uintptr_t note,
                                                int grade,
                                                int timing,
                                                int judge_time,
                                                int input_time);
    using ScoreStateApplyMissFn = void (*)(uintptr_t score, uintptr_t note);
    using ShowJudgementEffectAtNoteFn = void (*)(uintptr_t ctx,
                                                uintptr_t note,
                                                uintptr_t pos_ptr,
                                                unsigned int kind,
                                                int early_late);
    using NoteEffectOnJudgementFn = int64_t (*)(uintptr_t self, uintptr_t note, unsigned int kind, int early_late);
    using NoteEffectOnMissFn = int64_t (*)(uintptr_t self, uintptr_t note);

    Autoplay();
    void TryInstallHooks(const cfg::GameProfile &profile);

    // Hook callbacks.
    void OnGameplayProcessLogicNotes(game::Gameplay gameplay, uintptr_t play_scene_or_ctx);
    void OnGameplayTryTapJudgementForTouch(game::Gameplay gameplay, game::TouchLike touch, int lane_hint) const;
    void OnScoreStateApplyJudgement(uintptr_t score,
                                    uintptr_t note,
                                    int grade,
                                    int timing,
                                    int judge_time,
                                    int input_time);
    void OnScoreStateApplyMiss(uintptr_t score, uintptr_t note);
    void OnShowJudgementEffectAtNote(uintptr_t ctx,
                                     uintptr_t note,
                                     uintptr_t pos_ptr,
                                     unsigned int kind,
                                     int early_late);
    int64_t OnNoteEffectOnMiss(uintptr_t self, uintptr_t note);

    static void GameplayProcessLogicNotesHook(uintptr_t gameplay, uintptr_t play_scene_or_ctx);
    static void GameplayTryTapJudgementForTouchHook(uintptr_t gameplay, uintptr_t touch, int lane_hint);
    static void ScoreStateApplyJudgementHook(uintptr_t score,
                                             uintptr_t note,
                                             int grade,
                                             int timing,
                                             int judge_time,
                                             int input_time);
    static void ScoreStateApplyMissHook(uintptr_t score, uintptr_t note);
    static void ShowJudgementEffectAtNoteHook(uintptr_t ctx,
                                              uintptr_t note,
                                              uintptr_t pos_ptr,
                                              unsigned int kind,
                                              int early_late);
    static int64_t NoteEffectOnMissHook(uintptr_t self, uintptr_t note);

    // Long-note automation.
    //
    // This runs from the `Gameplay_processLogicNotes` hook.
    // It maintains the long-note "being touched" state so holds/arcs don't drop.
    void AutoplayLongNotesTick(game::Gameplay gameplay, int now_ms);
    void InitTouchesIfNeeded();
    int FindTouchByNote(game::LogicArcNote note) const;
    int FindFreeTouchIndex() const;
    void ReleaseTouch(SynthTouch &touch);
    void WriteTouchStub(int idx, int now_ms);

    // Call note virtual `setBeingTouched(touch_like, now_ms)`.
    // We guard the target vcall to avoid crashing on stale pointers.
    void CallNoteSetBeingTouched(game::LogicNote note, uintptr_t touch_like, int now_ms);

    // Calls LogicNote::canApplyJudgement(judge_time, input_time) via vcall.
    // This is used as a safety gate before converting a miss into a judgement.
    bool NoteCanApplyJudgement(game::LogicNote note, int judge_time, int input_time) const;

    // A few internal vcall chains go through a play-scene/context pointer.
    // This helper verifies that the pointer looks sane and that the vcall target
    // address resolves into `libcocos2dcpp.so` executable ranges.
    bool ArcHasValidPlaySceneVcall(game::LogicArcNote arc_note) const;

    float WorldXToNdc(float x_world) const;
    float WorldYToNdc(float y_world) const;

    uintptr_t addr_gameplay_process_logic_notes_ = 0;
    uintptr_t addr_gameplay_try_tap_judgement_for_touch_ = 0;
    uintptr_t addr_score_state_apply_judgement_ = 0;
    uintptr_t addr_score_state_apply_miss_ = 0;
    uintptr_t addr_show_judgement_effect_at_note_ = 0;
    uintptr_t addr_note_effect_on_miss_ = 0;
    uintptr_t addr_note_effect_on_judgement_ = 0;
    uintptr_t addr_logic_color_accepts_touch_ = 0;

    bool patched_logicnote_miss_offsets_ = false;
    bool patched_logiccolor_accepts_touch_ = false;
    mem::PatchTransaction patch_transaction_;
    int last_now_ms_ = 0;

    NoteEffectOnJudgementFn note_effect_on_judgement_ = nullptr;

    std::array<TouchLikeStub, cfg::autoplay::kMaxSynthTouches> touch_stubs_{};
    TouchLikeStub hold_touch_stub_{};
    std::array<SynthTouch, cfg::autoplay::kMaxSynthTouches> touches_{};
    bool touches_inited_ = false;
    bool hook_setup_done_ = false;
    // 运行期开关（初值取自 config 的 enabled）。钩子照装，行为全部由它把关，
    // 否则"启动时关着"就永远打不开、"启动时开着"也关不掉。
    std::atomic<bool> runtime_enabled_{false};
    HookManager *hook_manager_ = nullptr;
    uintptr_t lib_base_ = 0;
    const cfg::GameProfile *profile_ = nullptr;

    // ★ release 默认值（需求方 2026-10-20 拍板）：**关**。
    //   钩子照装（见上面 Install 的注释），所以这里只决定"没带 config.json 的新装机
    //   第一次打开游戏时是不是已经在自动打"。以前默认开 ⇒ 新玩家装完包会觉得
    //   "游戏自己在打"，而想要自动打的人随时能在面板上打开。
    AH_CFG(enabled, false);
    AH_CFG(long_start_lead_ms, 0, 0, 60000);
    AH_CFG(long_end_lag_ms, 0, 0, 60000);
};

} // namespace arc_helper
