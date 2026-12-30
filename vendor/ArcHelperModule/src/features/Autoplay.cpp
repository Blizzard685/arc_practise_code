#include "features/Autoplay.hpp"

#include "features/B3Dialog.hpp"

#include <algorithm>

#include "config/ModuleConfig.h"
#include "utils/Log.h"

namespace arc_helper {

Autoplay &Autoplay::Instance() {
    static Autoplay instance;
    return instance;
}

Autoplay::Autoplay() : Feature("Autoplay") {}

void Autoplay::Install(const cfg::GameProfile &profile) {
    if (hook_setup_done_) return;
    // 这里**不是**"钩子一律装上"：下面 `TryInstallHooks` 里那四条"放宽触摸判定"的补丁按设计
    // 只在 `enabled_` 为真时打，而补丁打不成 ⇒ 那六个钩子也不 commit（函数直接 return）。
    // 所以启动时 config 关着 ⇒ 这一趟只做到"解析地址"，`runtime_enabled_` 没人读。
    // 运行期要真开，走 `BringUp`（角色门/面板那条路）；要真关，走 `TearDown`。
    runtime_enabled_.store(enabled_, std::memory_order_relaxed);
    if (!profile.capabilities.autoplay) {
        ARC_LOGE("Capability unavailable for %s", profile.version_name);
        return;
    }
    cfg::SetRuntimeLayoutVersion(profile.id);
    auto &hook_manager = HookManager::Instance();
    if (!hook_manager.EnsureReady()) return;
    hook_manager_ = &hook_manager;
    lib_base_ = hook_manager.GetLibBase();
    if (!lib_base_) return;
    profile_ = &profile;
    TryInstallHooks(profile);
}

bool Autoplay::BringUp(const char *reason) {
    if (profile_ == nullptr || hook_manager_ == nullptr || lib_base_ == 0) {
        ARC_LOGW("自动播放：运行期开不动（Install 还没把 profile/钩子管理器准备好，%s）"
                 "⇒ 这一趟不会自动打",
                 reason);
        return false;
    }
    if (!hook_setup_done_) {
        // 选人页这一刻不在歌里 ⇒ 在这里打补丁不会改到正在执行的指令。
        // `enabled_` 置真是"让 TryInstallHooks 走打补丁那一支"，不是伪装配置：
        // 真正的开关仍是 `runtime_enabled_`（下面那一步）。
        enabled_ = true;
        TryInstallHooks(*profile_);
    }
    runtime_enabled_.store(true, std::memory_order_relaxed);
    ARC_LOGI("自动播放：运行期开启（%s）｜ 钩子与判定补丁：%s",
             reason,
             hook_setup_done_ ? "已就位 ⇒ 进歌会自己消音符"
                              : "★没装上 ⇒ 开关翻了但不会有人打，去看上面那行 ERROR");
    return hook_setup_done_;
}

bool Autoplay::TearDown(const char *reason) {
    runtime_enabled_.store(false, std::memory_order_relaxed);
    if (hook_manager_ == nullptr) {
        // Install 没跑起来过 ⇒ 引擎里从来没有我们的东西，撤无可撤，本来就是干净状态。
        hook_setup_done_ = false;
        ARC_LOGI("自动播放：运行期关闭（%s）｜ 引擎里本来就没装过东西", reason);
        return true;
    }

    // 顺序不能反：**先还原判定补丁，再摘钩子**。反过来的话中途失败会留下
    // "补丁还在改真人判定窗口"这一半，而那正是需求方 25s 撞上的症状（打到的键判 LOST）。
    bool patches_gone = true;
    if (patch_transaction_.IsApplied()) {
        if (patch_transaction_.Rollback()) {
            patched_logicnote_miss_offsets_ = false;
            patched_logiccolor_accepts_touch_ = false;
            ARC_LOGI("自动播放：判定补丁已还原（4 处，真人输入回到原版窗口）");
        } else {
            patches_gone = false;
            ARC_LOGE("自动播放：★判定补丁还原失败 ⇒ 真人的判定窗口还是被压扁的");
        }
    }

    // 六个都要撤，一条都不能漏：漏一条就是"换角色之后帧率依旧低"的来源
    // （每次调用都要过一次 shared_lock + 遍历，还有每 tick 那次取时间）。
    const std::array<std::pair<void *, const char *>, 6> hooks = {{
        {reinterpret_cast<void *>(GameplayProcessLogicNotesHook), "Gameplay_processLogicNotes"},
        {reinterpret_cast<void *>(ScoreStateApplyJudgementHook), "ScoreState_applyJudgement"},
        {reinterpret_cast<void *>(ScoreStateApplyMissHook), "ScoreState_applyMiss"},
        {reinterpret_cast<void *>(ShowJudgementEffectAtNoteHook), "ShowJudgementEffectAtNote"},
        {reinterpret_cast<void *>(GameplayTryTapJudgementForTouchHook),
         "Gameplay_tryTapJudgementForTouch"},
        {reinterpret_cast<void *>(NoteEffectOnMissHook), "NoteEffect_onMiss"},
    }};
    bool hooks_gone = true;
    for (const auto &[handler, name] : hooks) {
        if (!hook_manager_->UninstallInlineHook(handler, name)) hooks_gone = false;
    }

    if (hooks_gone && patches_gone) {
        // 标记清掉 ⇒ 下一次选中会走 `BringUp` 重新装一遍（钩子已摘净，不会重复挂）。
        hook_setup_done_ = false;
        ARC_LOGI("自动播放：运行期关闭（%s）｜ 补丁与钩子：已全部撤下 ⇒ 引擎回到原版行为",
                 reason);
        return true;
    }
    // 没撤干净就**保持**"已就位"这个标记：宁可状态偏保守，也不能让下一次
    // `BringUp` 对着还挂着的钩子再挂一遍（shadowhook 唯一模式下会撞）。
    ARC_LOGE("自动播放：运行期关闭（%s）｜ ★没撤干净（补丁 %s ｜ 钩子 %s）"
             "⇒ 保持已就位标记，这一趟之后不会重复装",
             reason,
             patches_gone ? "已还原" : "没还原",
             hooks_gone ? "已摘净" : "有残留");
    return false;
}

void Autoplay::InitTouchesIfNeeded() {
    if (touches_inited_) return;

    // Touch stubs are just raw memory blobs written using fixed offsets.
    // We clear them once and then overwrite the fields that change per tick.

    for (auto &stub : touch_stubs_) stub.Clear();
    hold_touch_stub_.Clear();

    for (int i = 0; i < cfg::autoplay::kMaxSynthTouches; ++i) {
        touches_[i].sys_id = cfg::autoplay::kSynthTouchBaseId + i;
        touches_[i].role = TouchRole::None;
        touches_[i].note = {};
        touches_[i].x = 0.0f;
        touches_[i].y = 0.0f;
    }

    touches_inited_ = true;
}

float Autoplay::WorldXToNdc(float x_world) const {
    // Convert "track-space" x to normalized device coords.
    return x_world / cfg::autoplay::kTrackHalfWidth;
}

float Autoplay::WorldYToNdc(float y_world) const {
    // Convert "track-space" y to normalized device coords.
    // The track origin is centered; NDC expects [-1, 1] with -1 at bottom.
    return (y_world / cfg::autoplay::kTrackHeightHalf) - 1.0f;
}

// Both lookups answer "which slot", so they still return an index; the slot
// number is derived from the iterator instead of a loop counter that has to be
// kept in step with the array.
//
// No runtime test coverage: driving these needs a live game (LogicArcNote reads
// process memory) and stubbing that costs far more than these lines are worth.
// Verified by hand when converted to ranges::find_if. Invariants to preserve:
//   * -1 means "not found"; callers branch on < 0, so index 0 must stay valid.
//   * FindTouchByNote matches only occupied slots (role != None). ReleaseTouch
//     clears role and note together so they agree today, but role is the
//     authoritative occupancy flag -- do not drop the check as redundant.
//   * The result indexes touch_stubs_[idx] as well as touches_[idx], so
//     returning an iterator instead of an index silently breaks that pairing.
int Autoplay::FindTouchByNote(game::LogicArcNote note) const {
    const uintptr_t want = note.Addr();
    if (!want) return -1;
    const auto it = std::ranges::find_if(touches_, [want](const SynthTouch &touch) {
        return touch.role != TouchRole::None && touch.note.Addr() == want;
    });
    return it == touches_.end() ? -1 : static_cast<int>(it - touches_.begin());
}

int Autoplay::FindFreeTouchIndex() const {
    const auto it = std::ranges::find_if(touches_, [](const SynthTouch &touch) {
        return touch.role == TouchRole::None;
    });
    return it == touches_.end() ? -1 : static_cast<int>(it - touches_.begin());
}

void Autoplay::ReleaseTouch(SynthTouch &touch) {
    touch.role = TouchRole::None;
    touch.note = {};
}

void Autoplay::WriteTouchStub(int idx, int now_ms) {
    if (idx < 0 || idx >= cfg::autoplay::kMaxSynthTouches) return;

    const auto &touch = touches_[idx];
    auto &stub = touch_stubs_[idx];

    stub.SetSysId(touch.sys_id);
    stub.SetNdcXY(touch.x, touch.y);
    stub.SetTouchUid(touch.sys_id);
    stub.SetTimestamp(now_ms);
}

void Autoplay::CallNoteSetBeingTouched(game::LogicNote note, uintptr_t touch_like, int now_ms) {
    if (!note || !touch_like) return;

    // Call a virtual method from an object potentially managed by the game.
    // This guard is critical for stability when switching charts/replays.
    const uintptr_t fn = note.Vcall(cfg::autoplay::kLogicNote_vcall_setBeingTouched_off);
    if (!fn || !mem::IsAddrInLibraryExec(fn, cfg::module::kLibName)) return;

    using Fn = void (*)(uintptr_t, uintptr_t, int);
    reinterpret_cast<Fn>(fn)(note.Addr(), touch_like, now_ms);
}

bool Autoplay::ArcHasValidPlaySceneVcall(game::LogicArcNote arc_note) const {
    if (!arc_note) return false;

    const uintptr_t ctx = arc_note.PlaySceneOrCtx();
    if (!ctx || (ctx & 7) != 0 || !mem::ProcMaps::IsReadable(ctx, sizeof(uintptr_t))) return false;

    const uintptr_t vtbl = mem::Read<uintptr_t>(ctx);
    if (!vtbl || (vtbl & 7) != 0) return false;

    const uintptr_t fn_addr = vtbl + cfg::autoplay::kArc_playScene_vcall_off;
    if (!mem::ProcMaps::IsReadable(fn_addr, sizeof(uintptr_t))) return false;

    const uintptr_t fn = mem::Read<uintptr_t>(fn_addr);
    return mem::IsAddrInLibraryExec(fn, cfg::module::kLibName);
}

void Autoplay::AutoplayLongNotesTick(game::Gameplay gameplay, int now_ms) {
    if (!lib_base_ || !gameplay) return;

    const auto *profile = profile_;
    if (!profile) return;

    InitTouchesIfNeeded();

    // This build only keeps arc assignments in the touch pool.
    // Holds use a dedicated stub (`hold_touch_stub_`) and are not tracked.
    for (auto &touch : touches_) {
        if (touch.role != TouchRole::Arc) {
            ReleaseTouch(touch);
        }
    }

    auto *note_begin = gameplay.PendingNoteBegin();
    auto *note_end = gameplay.PendingNoteEnd();
    const uintptr_t note_begin_addr = reinterpret_cast<uintptr_t>(note_begin);
    const uintptr_t note_end_addr = reinterpret_cast<uintptr_t>(note_end);
    if (!note_begin || !note_end || note_end_addr < note_begin_addr ||
        (note_end_addr - note_begin_addr) % sizeof(uintptr_t) != 0 ||
        (note_end_addr - note_begin_addr) / sizeof(uintptr_t) > 65536 ||
        !mem::ProcMaps::IsReadable(note_begin_addr, note_end_addr - note_begin_addr)) {
        for (auto &touch : touches_) {
            if (touch.role != TouchRole::None) {
                ReleaseTouch(touch);
            }
        }
        return;
    }

    const uintptr_t ti_arc = lib_base_ + profile->autoplay.typeinfo_logic_arc_note;
    const uintptr_t ti_hold = lib_base_ + profile->autoplay.typeinfo_logic_hold_note;

    hold_touch_stub_.SetSysId(cfg::autoplay::kSynthTouchHoldId);
    hold_touch_stub_.SetNdcXY(0.0f, 0.0f);
    hold_touch_stub_.SetTouchUid(cfg::autoplay::kSynthTouchHoldId);
    hold_touch_stub_.SetTimestamp(now_ms);

    std::array<uint8_t, cfg::autoplay::kMaxSynthTouches> arc_seen{};

    for (auto p = note_begin; p != note_end; ++p) {
        game::LogicNote note(*p);
        if (!note.Active()) continue;

        const uintptr_t typeinfo = note.Typeinfo();

        // Per-frame long-note touch flag reset.
        // The game uses this state to decide whether a long note is currently held.
        if (typeinfo == ti_arc || typeinfo == ti_hold) {
            note.clearLongTouchState();
        }

        if (typeinfo == ti_hold) {
            // Holds: mark head activated while within (t0, t1) and keep it touched.
            game::LogicHoldNote hold(note.Addr());
            const int t0 = hold.TimeStart();
            const int t1 = hold.TimeEnd();
            if (now_ms > t0 && now_ms < t1) {
                hold.SetHeadActivated(1);
                CallNoteSetBeingTouched(hold, hold_touch_stub_.Addr(), now_ms);
            }
            continue;
        }

        if (typeinfo != ti_arc) continue;

        game::LogicArcNote arc(note.Addr());
        const int t0 = arc.TimeStart();
        const int t1 = arc.TimeEnd();

        // Arcs: ignore void arcs and arcs that are inactive.
        if (arc.IsVoid()) continue;
        if (!arc.ActiveNow()) continue;
        const int64_t now = now_ms;
        if (now < static_cast<int64_t>(t0) - long_start_lead_ms_) continue;
        if (now > static_cast<int64_t>(t1) + long_end_lag_ms_) continue;

        int idx = FindTouchByNote(arc);
        if (idx < 0) {
            // Allocate a synthetic finger for this arc.
            idx = FindFreeTouchIndex();
            if (idx < 0) continue;
            touches_[idx].note = arc;
            touches_[idx].role = TouchRole::Arc;
        }

        const auto pos = arc.Pos();
        if (!pos) continue;
        const float x_norm = pos.XNorm();

        // Arcaea stores x as a normalized [0..1] value over the track width.
        // Convert that to world-space, then to NDC.
        const float x_base_world = x_norm * (2.0f * cfg::autoplay::kTrackHalfWidth) - cfg::autoplay::kTrackHalfWidth;
        const float x_world = x_base_world + arc.RuntimeX();
        const float y_world = arc.RuntimeY();

        touches_[idx].x = WorldXToNdc(x_world);
        touches_[idx].y = WorldYToNdc(y_world);
        arc_seen[idx] = 1;
    }

    // Guard against stale arc pointers when switching charts/replays.
    for (int i = 0; i < cfg::autoplay::kMaxSynthTouches; ++i) {
        if (touches_[i].role == TouchRole::Arc && !arc_seen[i]) {
            ReleaseTouch(touches_[i]);
        }
    }

    for (int i = 0; i < cfg::autoplay::kMaxSynthTouches; ++i) {
        auto &touch = touches_[i];
        if (touch.role != TouchRole::Arc) continue;
        if (!arc_seen[i]) continue;
        if (!touch.note) continue;

        if (touch.note.IsVoid() || !touch.note.ActiveNow()) {
            ReleaseTouch(touch);
            continue;
        }

        if (!ArcHasValidPlaySceneVcall(touch.note)) {
            ReleaseTouch(touch);
            continue;
        }

        WriteTouchStub(i, now_ms);
        CallNoteSetBeingTouched(touch.note, touch_stubs_[i].Addr(), now_ms);
    }
}

bool Autoplay::NoteCanApplyJudgement(game::LogicNote note, int judge_time, int input_time) const {
    if (!note) return false;

    const uintptr_t gate_fn = note.Vcall(cfg::autoplay::kLogicNote_vcall_canApplyJudgement_off);
    if (!gate_fn || !mem::IsAddrInLibraryExec(gate_fn, cfg::module::kLibName)) return false;

    using GateFn = bool (*)(uintptr_t, int, int);
    return reinterpret_cast<GateFn>(gate_fn)(note.Addr(), judge_time, input_time);
}

void Autoplay::OnGameplayProcessLogicNotes(game::Gameplay gameplay, uintptr_t play_scene_or_ctx) {
    // This hook runs every logic tick and is our main timebase.
    if (!gameplay) return;

    // 注：B3-UI 的插入触发点**不在这里**。需求方明确"练习按钮是主菜单的东西，
    // 与打歌无关"，所以触发点放在 `songlist_difficulty_filter`
    // （选曲/主菜单建曲目列表时就跑，且同在 GL 线程）。

    // 取时间这件事只在开着的时候做：`last_now_ms_` 唯一的读者是下面
    // `OnScoreStateApplyMiss` 的开启分支，关着还每 tick 读一次计时器是白给的成本。
    if (Enabled()) {
        const int now_ms = gameplay.GetTimer().NowMs();
        last_now_ms_ = now_ms;
        AutoplayLongNotesTick(gameplay, now_ms);
    }

    CALL_ORIG(GameplayProcessLogicNotesHook, gameplay.Addr(), play_scene_or_ctx);
}

void Autoplay::OnGameplayTryTapJudgementForTouch(game::Gameplay gameplay, game::TouchLike touch, int lane_hint) const {
    if (!touch) return;
    // Synthetic touches use the same game path as real touches. Forwarding
    // real input is essential when Autoplay is enabled alongside manual play.
    CALL_ORIG(GameplayTryTapJudgementForTouchHook, gameplay.Addr(), touch.Addr(), lane_hint);
}

void Autoplay::OnScoreStateApplyJudgement(uintptr_t score,
                                          uintptr_t note,
                                          int grade,
                                          int timing,
                                          int judge_time,
                                          int input_time) {
    // Force score grade/timing to Perfect Pure.（关掉 autoplay 时原样透传）
    if (!Enabled()) {
        CALL_ORIG(ScoreStateApplyJudgementHook, score, note, grade, timing, judge_time, input_time);
        return;
    }
    (void)grade;
    (void)timing;
    constexpr int kJG_PERFECT_PURE = 0;
    constexpr int kJT_NONE = 0;
    CALL_ORIG(ScoreStateApplyJudgementHook, score, note, kJG_PERFECT_PURE, kJT_NONE, judge_time, input_time);
}

void Autoplay::OnScoreStateApplyMiss(uintptr_t score, uintptr_t note) {
    if (!Enabled()) {
        CALL_ORIG(ScoreStateApplyMissHook, score, note);
        return;
    }
    if (!addr_score_state_apply_judgement_) {
        CALL_ORIG(ScoreStateApplyMissHook, score, note);
        return;
    }

    const game::LogicNote logic_note(note);

    constexpr int kJG_PERFECT_PURE = 0;
    constexpr int kJT_NONE = 0;
    constexpr int kInputTimeSynth = -1;

    int judge_time = last_now_ms_;
    if (judge_time == 0 && logic_note) {
        judge_time = logic_note.TimeStart();
    }

    // Convert a miss into a Perfect Pure judgement when the game says
    // it's valid to apply judgement at this time.
    if (!NoteCanApplyJudgement(logic_note, judge_time, kInputTimeSynth)) {
        CALL_ORIG(ScoreStateApplyMissHook, score, note);
        return;
    }

    CALL_ORIG(ScoreStateApplyJudgementHook,
              score,
              note,
              kJG_PERFECT_PURE,
              kJT_NONE,
              judge_time,
              kInputTimeSynth);
}

void Autoplay::OnShowJudgementEffectAtNote(uintptr_t ctx,
                                           uintptr_t note,
                                           uintptr_t pos_ptr,
                                           unsigned int kind,
                                           int early_late) {
    (void)note;
    (void)pos_ptr;

    if (!Enabled()) {
        CALL_ORIG(ShowJudgementEffectAtNoteHook, ctx, note, pos_ptr, kind, early_late);
        return;
    }
    // Collapse all judgement effects into a single consistent effect.
    kind = 0;
    early_late = 0;
    CALL_ORIG(ShowJudgementEffectAtNoteHook, ctx, note, pos_ptr, kind, early_late);
}

int64_t Autoplay::OnNoteEffectOnMiss(uintptr_t self, uintptr_t note) {
    if (Enabled() && note_effect_on_judgement_) {
        return note_effect_on_judgement_(self, note, 0, 0);
    }
    return CALL_ORIG(NoteEffectOnMissHook, self, note);
}

void Autoplay::GameplayProcessLogicNotesHook(uintptr_t gameplay, uintptr_t play_scene_or_ctx) {
    Instance().OnGameplayProcessLogicNotes(game::Gameplay(gameplay), play_scene_or_ctx);
}

void Autoplay::GameplayTryTapJudgementForTouchHook(uintptr_t gameplay, uintptr_t touch, int lane_hint) {
    Instance().OnGameplayTryTapJudgementForTouch(game::Gameplay(gameplay), game::TouchLike(touch), lane_hint);
}

void Autoplay::ScoreStateApplyJudgementHook(uintptr_t score,
                                            uintptr_t note,
                                            int grade,
                                            int timing,
                                            int judge_time,
                                            int input_time) {
    Instance().OnScoreStateApplyJudgement(score, note, grade, timing, judge_time, input_time);
}

void Autoplay::ScoreStateApplyMissHook(uintptr_t score, uintptr_t note) {
    Instance().OnScoreStateApplyMiss(score, note);
}

void Autoplay::ShowJudgementEffectAtNoteHook(uintptr_t ctx,
                                             uintptr_t note,
                                             uintptr_t pos_ptr,
                                             unsigned int kind,
                                             int early_late) {
    Instance().OnShowJudgementEffectAtNote(ctx, note, pos_ptr, kind, early_late);
}

int64_t Autoplay::NoteEffectOnMissHook(uintptr_t self, uintptr_t note) {
    return Instance().OnNoteEffectOnMiss(self, note);
}

void Autoplay::TryInstallHooks(const cfg::GameProfile &profile) {
    if (!lib_base_) return;

    const auto &offsets = profile.autoplay;

    std::array<HookManager::InlineHookRegistration, 6> registrations = {
        hook_manager_->RegisterInlineHook(addr_gameplay_process_logic_notes_,
                                         offsets.gameplay_process_logic_notes,
                                         cfg::autoplay::kSig_Gameplay_processLogicNotes,
                                         GameplayProcessLogicNotesHook,
                                         "Gameplay_processLogicNotes"),
        hook_manager_->RegisterInlineHook(addr_score_state_apply_judgement_,
                                         offsets.score_state_apply_judgement,
                                         cfg::autoplay::ScoreStateApplyJudgementSignature(profile.id),
                                         ScoreStateApplyJudgementHook,
                                         "ScoreState_applyJudgement"),
        hook_manager_->RegisterInlineHook(addr_score_state_apply_miss_,
                                         offsets.score_state_apply_miss,
                                         cfg::autoplay::ScoreStateApplyMissSignature(profile.id),
                                         ScoreStateApplyMissHook,
                                         "ScoreState_applyMiss"),
        hook_manager_->RegisterInlineHook(addr_show_judgement_effect_at_note_,
                                         offsets.show_judgement_effect_at_note,
                                         cfg::autoplay::kSig_ShowJudgementEffectAtNote,
                                         ShowJudgementEffectAtNoteHook,
                                         "ShowJudgementEffectAtNote"),
        hook_manager_->RegisterInlineHook(addr_gameplay_try_tap_judgement_for_touch_,
                                         offsets.gameplay_try_tap_judgement_for_touch,
                                         cfg::autoplay::kSig_Gameplay_tryTapJudgementForTouch,
                                         GameplayTryTapJudgementForTouchHook,
                                         "Gameplay_tryTapJudgementForTouch"),
        hook_manager_->RegisterInlineHook(addr_note_effect_on_miss_,
                                         offsets.note_effect_on_miss,
                                         cfg::autoplay::kSig_NoteEffect_onMiss,
                                         NoteEffectOnMissHook,
                                         "NoteEffect_onMiss"),
    };
    if (std::ranges::any_of(registrations, [](const auto &registration) {
            return !registration;
        })) {
        ARC_LOGE("Inline hook registration failed");
        return;
    }

    if (!hook_manager_->ResolveAddress(addr_logic_color_accepts_touch_,
                                       offsets.logic_color_accepts_touch,
                                       cfg::autoplay::kSig_LogicColor_acceptsTouch,
                                       "LogicColor_acceptsTouch")) {
        ARC_LOGE("Failed to resolve LogicColor_acceptsTouch");
        return;
    }

    hook_manager_->ResolveFunctionPtr(addr_note_effect_on_judgement_,
                                     offsets.note_effect_on_judgement,
                                     cfg::autoplay::kSig_NoteEffect_onJudgement,
                                     note_effect_on_judgement_,
                                     "NoteEffect_onJudgement");

    // 判定补丁只服务 autoplay：**关闭时一定不要打上**。
    // 需求方实测：关掉自动播放后 "t家/天键/hold 必须提前很久才能接到"（蛇正常），
    // 就是这几条"放宽触摸判定"的补丁在改真人输入的判定窗口。
    // 所以补丁必须和开关**成对**存在：`BringUp` 打、`TearDown` 还原（25s 真机就是
    // 只翻了原子量、没还原 ⇒ 换了角色之后打到的键仍判 LOST，见 `报告.md` §16.23）。
    // 只在"不在歌里"的时刻装/撤（选人页、主菜单的面板）——这两处是唯一的调用点。
    if (enabled_ && !patch_transaction_.IsApplied()) {
        const uintptr_t p64a = lib_base_ + offsets.patch_process_logic_notes_add64_a;
        const uintptr_t p64b = lib_base_ + offsets.patch_process_logic_notes_add64_b;
        const uintptr_t pc8 = lib_base_ + offsets.patch_process_logic_notes_addc8;
        const auto current_a = mem::RuntimeMemory::Process().Read<uint32_t>(p64a);
        const auto current_b = mem::RuntimeMemory::Process().Read<uint32_t>(p64b);
        const auto current_c = mem::RuntimeMemory::Process().Read<uint32_t>(pc8);
        if (!current_a || !current_b || !current_c ||
            *current_a != cfg::autoplay::kPatchExpectedAdd64A ||
            *current_b != cfg::autoplay::kPatchExpectedAdd64B ||
            *current_c != cfg::autoplay::kPatchExpectedAddC8) {
            ARC_LOGE("Logic-note patch signature mismatch");
            return;
        }

        std::array<std::byte, sizeof(uint32_t)> expected_a{};
        std::array<std::byte, sizeof(uint32_t)> expected_b{};
        std::array<std::byte, sizeof(uint32_t)> expected_c{};
        std::array<std::byte, sizeof(uint32_t)> replacement_a{};
        std::array<std::byte, sizeof(uint32_t)> replacement_b{};
        std::array<std::byte, sizeof(uint32_t)> replacement_c{};
        std::memcpy(expected_a.data(), &*current_a, expected_a.size());
        std::memcpy(expected_b.data(), &*current_b, expected_b.size());
        std::memcpy(expected_c.data(), &*current_c, expected_c.size());
        const uint32_t patched_a = *current_a & ~cfg::autoplay::kPatchImmediateMask;
        const uint32_t patched_b = *current_b & ~cfg::autoplay::kPatchImmediateMask;
        const uint32_t patched_c = *current_c & ~cfg::autoplay::kPatchImmediateMask;
        std::memcpy(replacement_a.data(), &patched_a, replacement_a.size());
        std::memcpy(replacement_b.data(), &patched_b, replacement_b.size());
        std::memcpy(replacement_c.data(), &patched_c, replacement_c.size());

        std::array<std::byte, 8> expected_color{};
        if (auto read = mem::RuntimeMemory::Process().ReadBytes(
                addr_logic_color_accepts_touch_, std::span<std::byte>(expected_color));
            !read) {
            ARC_LOGE("Failed to read LogicColor_acceptsTouch");
            return;
        }
        constexpr std::array<uint32_t, 2> color_replacement =
            cfg::autoplay::kPatchColorGateReplacement;
        std::array<std::byte, 8> replacement_color{};
        std::memcpy(replacement_color.data(), color_replacement.data(), replacement_color.size());

        const std::array<mem::PatchDescriptor, 4> patches = {{
            {p64a, std::span<const std::byte>(expected_a), std::span<const std::byte>(replacement_a)},
            {p64b, std::span<const std::byte>(expected_b), std::span<const std::byte>(replacement_b)},
            {pc8, std::span<const std::byte>(expected_c), std::span<const std::byte>(replacement_c)},
            {addr_logic_color_accepts_touch_,
             std::span<const std::byte>(expected_color),
             std::span<const std::byte>(replacement_color)},
        }};
        if (!patch_transaction_.Apply(patches)) {
            if (patch_transaction_.IsDegraded() && !patch_transaction_.Rollback()) {
                ARC_LOGE("Degraded patch rollback failed");
            }
            ARC_LOGE("Patch transaction failed");
            return;
        }
        patched_logicnote_miss_offsets_ = true;
        patched_logiccolor_accepts_touch_ = true;
        ARC_LOGI("Logic-note and touch patches committed");
    }

    if (!patched_logicnote_miss_offsets_ || !patched_logiccolor_accepts_touch_ ||
        !note_effect_on_judgement_ ||
        !hook_manager_->CommitInlineHook(std::span<HookManager::InlineHookRegistration>(registrations))) {
        // 关闭状态下这里必然"失败"（补丁按设计不打、钩子也不装）——那不是错误，
        // 而是我们要的状态：真人输入走原版逻辑。只有开着却装不上才算错误。
        if (enabled_) {
            ARC_LOGE("Setup transaction failed");
        } else {
            ARC_LOGI("Autoplay 关闭：跳过判定补丁与钩子（真人输入保持原版）");
        }
        if (patch_transaction_.IsApplied()) {
            (void)patch_transaction_.Rollback();
            patched_logicnote_miss_offsets_ = false;
            patched_logiccolor_accepts_touch_ = false;
        }
        return;
    }

    const bool hooks_ready =
        hook_manager_->HasOriginalForHook(reinterpret_cast<void *>(ScoreStateApplyJudgementHook)) &&
        hook_manager_->HasOriginalForHook(reinterpret_cast<void *>(ScoreStateApplyMissHook)) &&
        hook_manager_->HasOriginalForHook(reinterpret_cast<void *>(GameplayProcessLogicNotesHook)) &&
        hook_manager_->HasOriginalForHook(reinterpret_cast<void *>(ShowJudgementEffectAtNoteHook)) &&
        hook_manager_->HasOriginalForHook(reinterpret_cast<void *>(GameplayTryTapJudgementForTouchHook)) &&
        hook_manager_->HasOriginalForHook(reinterpret_cast<void *>(NoteEffectOnMissHook));

    hook_setup_done_ = hooks_ready &&
                       patched_logicnote_miss_offsets_ &&
                       patched_logiccolor_accepts_touch_ &&
                       note_effect_on_judgement_ != nullptr;
}

} // namespace arc_helper
