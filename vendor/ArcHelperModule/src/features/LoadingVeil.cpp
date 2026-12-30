#include "features/LoadingVeil.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <sys/prctl.h>
#include <utility>

#include "config/CustomChartConfig.h"
#include "manager/GameManager.hpp"
#include "utils/Log.h"
#include "utils/UiNodeApi.hpp"
#include "utils/memory/MemoryPrimitives.hpp"
#include "utils/memory/ProcMaps.hpp"

namespace arc_helper::loading_veil {
namespace {

namespace cfg = ::arc_helper::cfg::custom_charts;

// 遮罩与徽记都挂在**当前场景**下、取正 z：真机教训是 z=0 会被盖住（"日志全对、屏幕上没有"）。
// 徽记比暗层高一级 ⇒ 两者是**兄弟**而不是父子，避免暗层的 opacity 级联把白色徽记也压成 31%。
inline constexpr int kVeilZ = 0x7FFFFFFE;
inline constexpr int kGlyphZ = 0x7FFFFFFF;

// 每帧回调的 key（`Scheduler` 按 key+target 去重；target 用 Director ⇒ 进程内永生，不会野）。
const std::string kTickKey = "arcpractice_loading_veil";

// 期望状态（true = 屏上应该有遮罩）。**电平**而不是边沿脉冲：
// 每帧回调拿它和"当前实际在不在屏上"比，不一致才动手。
// 用边沿（旧写法：一个 0/1/2 的一次性请求码）会留一个真实的坏窗口 ——
// 生成请求赶在"每帧回调还没装上"之前到时，脉冲会一直躺在那里，等回调终于装上
// 的**下一帧**才被消费 ⇒ 生成早就结束了，遮罩却在屏幕上冒出来。
std::atomic<bool> g_want{false};
std::atomic<bool> g_installed{false};

// ⚠️ 下面三个只在 GL 线程（每帧回调）里读写，所以不用原子量。
//    也别改成 `thread_local`：本模块不导入 `__tls_get_addr`，TLS 访问会跳空 GOT 直接崩
//    （`SettingsPage.cpp` 文件头记着这条真机教训）。
uintptr_t g_veil = 0;
uintptr_t g_glyph = 0;
// 建的时候记一下"原本挂在哪个场景上"，只用于收场那行日志的定位。
// **存活判据不是它**（"当前 RunningScene 的指针 == 建时记的指针"不能证明节点还活着：
// 旧场景析构后，分配器把同一地址原样回给同类新场景很常见，那时 `g_veil`/`g_glyph` 已跟着
// 旧场景析构，而内存往往仍然可读、vptr 仍然像样 ⇒ `LooksLikeObject` 挡不住。
// 改成查"这个指针现在还挂在当前场景的子节点容器里吗"，见 `Detach`）。
uintptr_t g_attached_scene = 0;

// 建遮罩失败后的退避帧数。每帧时钟实测 80–120 Hz ⇒ 90 帧 ≈ 0.8–1.1 s。
// 不退避的话 `want` 与"实际在不在屏上"会**永远**不一致 ⇒ 每帧重试 + 每帧一条 `ARC_LOGW`
// （拿 Logger 的锁，`ProcMaps::IsReadable` 缓存过期时还要整份重解析 /proc/self/maps）
// —— 直接违反"每帧路径不许日志"，表现是生成期间掉帧。
inline constexpr int kBuildRetryBackoffFrames = 90;
int g_backoff = 0;

// ── 引擎函数的寄存器形状 ────────────────────────────────────────────────────
// 顺序照 `StartScene` 建场处的实际赋值写死（`evidence/round16/glyph/disasm-StartScene-init.txt`
// 的 `0x8fcb00..0x8fcb64`）：整型参数走 x0..x5、浮点参数**独立**走 s0..s2，
// 所以这个 C 原型的形参顺序必须是 self, callback, target, interval, repeat, delay, paused, key。
// 这套原型在宿主机上用同一套 NDK clang 编成 arm64 后，与引擎自己的调用点
// 逐条对得上（含 `mov w3,#-0x2` 这条最能定位 `repeat` 的）—— 见
// `evidence/round16/glyph/原生遮罩-离线ABI核对.md` §1/§2。
using ScheduleFn = void (*)(uintptr_t self, std::function<void(float)> *callback, uintptr_t target,
                            float interval, unsigned int repeat, float delay, bool paused,
                            const std::string *key);
using PlainCreateFn = uintptr_t (*)();
using SpriteCreateFn = uintptr_t (*)(const std::string &);
using FadeInCreateFn = uintptr_t (*)(float);
using ScaleToCreateFn = uintptr_t (*)(float, float, float);
using EaseCreateFn = uintptr_t (*)(uintptr_t);
using PairActionCreateFn = uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t);
using RepeatCreateFn = uintptr_t (*)(uintptr_t, int);
using SetScaleFn = void (*)(uintptr_t self, float);
using RunActionFn = void (*)(uintptr_t self, uintptr_t action);
// ⚠️ `+0x250` 的实现 `0xD5F154` 全文只有四条：`ldr x8,[x0] / mov w1,#1 / ldr x2,[x8,#0x258] / br x2`
//    ⇒ **无参 thunk**，cleanup 由它自己写死成 1（带 bool 的那个重载是 `+0x258`）。
//    之前这里按"默认参数由调用方补"写了个 bool 形参、调用点显式传 true —— 结果一样（那个 true
//    落在 w1 上、立刻被 `mov w1,#1` 覆盖），但理由是错的，2026-10-20 对抗复核后改回无参原型。
using RemoveFn = void (*)(uintptr_t self);

uintptr_t GameBase() { return GameManager::Instance().GetOrFindGameLibBase(); }

// 入口地址只做**可读**校验（与 `SettingsPage` 取 `Sprite::create` 时同一口径）：
// 这些地址在 `.text` 里，段范围判定要依赖别的 TU 先发布代码段，可读校验没有顺序依赖。
template <typename Fn>
Fn EngineEntry(const char *what, uintptr_t offset) {
    const uintptr_t base = GameBase();
    const uintptr_t entry = base + offset;
    if (!base || !mem::ProcMaps::IsReadable(entry, 16)) {
        ARC_LOGW("VEIL：%s 入口不可读（%p）⇒ 放弃", what, reinterpret_cast<void *>(entry));
        return nullptr;
    }
    return reinterpret_cast<Fn>(entry);
}

uintptr_t DirectorOf() {
    const uintptr_t base = GameBase();
    if (!base || !mem::ProcMaps::IsReadable(base + cfg::kSharedDirectorGlobal, 8)) return 0;
    return mem::Read<uintptr_t>(base + cfg::kSharedDirectorGlobal);
}

uintptr_t RunningScene() {
    const uintptr_t dir = DirectorOf();
    if (!dir || !mem::ProcMaps::IsReadable(dir + cfg::kDirectorRunningScene, 8)) return 0;
    return mem::Read<uintptr_t>(dir + cfg::kDirectorRunningScene);
}

// ── 建 ──────────────────────────────────────────────────────────────────────

// 动作链的构造在下面定义，`BuildVeil` 要调它 ⇒ 先声明。
uintptr_t BuildFlipAction();

// 引擎给自己那颗图标定位用的是 GLView 的 visible size（`0xD2DEB4` 实际返回它，
// 不是 win size）；`Scene::init` 存进 `_contentSize` 的却是 `Director+0x180` 那个 Size。
// 两者只在无黑边/无刘海裁剪时相等 ⇒ 离线钉不死，装机时把两对数字打在同一行里一比即知
// （`原生遮罩-离线缺口.md` A6）。+0xB0 那个虚函数**返回指针**，普通 C 原型就能表达。
uiapi::Vec2 ReadVisibleSize() {
    uiapi::Vec2 out{0.0F, 0.0F};
    const uintptr_t dir = DirectorOf();
    if (!dir || !mem::ProcMaps::IsReadable(dir + cfg::kDirectorOpenGLView, 8)) return out;
    const uintptr_t view = mem::Read<uintptr_t>(dir + cfg::kDirectorOpenGLView);
    const uintptr_t slot = uiapi::VirtualSlot(view, cfg::kGlViewSizeSlot);
    if (!slot) return out;
    const auto fn = reinterpret_cast<const float *(*)(uintptr_t)>(slot);
    const float *size = fn(view);
    const uintptr_t got = reinterpret_cast<uintptr_t>(size);
    if (!got || !mem::ProcMaps::IsReadable(got, 8)) return out;
    out.x = size[0];
    out.y = size[1];
    return out;
}

// 返回"这次到底有没有把东西挂上屏"。假 ⇒ `OnFrame` 要退避，不能下一帧再试一次、再打一条日志。
bool BuildVeil() {
    if (g_veil || g_glyph) return true;   // 已经在屏上，别叠第二层
    const uintptr_t scene = RunningScene();
    if (!uiapi::LooksLikeObject(scene)) {
        ARC_LOGW("VEIL：拿不到当前场景（%p）⇒ 这次生成没有遮罩", reinterpret_cast<void *>(scene));
        return false;
    }

    const auto create_layer =
        EngineEntry<PlainCreateFn>("TouchDisableLayer::create", cfg::kTouchDisableLayerCreate);
    if (create_layer) g_veil = create_layer();   // 引擎自己 autorelease，不要再 release
    if (!uiapi::LooksLikeObject(g_veil)) {
        ARC_LOGW("VEIL：暗层没建起来（%p）⇒ 放弃", reinterpret_cast<void *>(g_veil));
        g_veil = 0;
        return false;
    }
    if (!uiapi::AddChild(scene, g_veil, kVeilZ)) {
        ARC_LOGW("VEIL：暗层挂不上场景");
        g_veil = 0;
        return false;
    }
    g_attached_scene = scene;

    const auto create_sprite = EngineEntry<SpriteCreateFn>("Sprite::create", cfg::kSpriteCreateEntry);
    if (create_sprite) {
        const std::string path = cfg::kLoadingGlyphTexture;
        g_glyph = create_sprite(path);
    }
    if (!uiapi::LooksLikeObject(g_glyph)) {
        // 暗层已经挂上了 ⇒ 至少"压暗 + 点不动"是成立的，只是没有会转的图形。
        ARC_LOGW("VEIL：白色徽记没建起来（贴图 %s）⇒ 只剩压暗", cfg::kLoadingGlyphTexture);
        g_glyph = 0;
        return true;
    }
    if (auto set_scale = uiapi::NodeVirtual<SetScaleFn>(g_glyph, uiapi::kSlotSetScale)) {
        set_scale(g_glyph, cfg::kGlyphScaleBase);   // 引擎给这张 542px 图用的就是 0.5
    }
    // 摆到屏幕正中：场景铺满视口，所以取场景的内容尺寸当视口尺寸（省掉 `getWinSize` 那条
    // 走 x8 间接返回的调用，形状不好在 C 原型里表达）。
    const uiapi::Vec2 stage = uiapi::ReadContentSize(scene);
    const uiapi::Vec2 vis = ReadVisibleSize();
    if (stage.x > 0.0F && stage.y > 0.0F) {
        uiapi::SetPosition(g_glyph, stage.x * 0.5F, stage.y * 0.5F);
    } else {
        ARC_LOGW("VEIL：场景尺寸读出来是 (%.1f, %.1f) ⇒ 徽记留在原位", stage.x, stage.y);
    }
    // 装机日志①：两对数字相等 ⇒ 现有写法（拿场景 `_contentSize` 当视口）无需改动；
    // 不等 ⇒ 改用 visible size。徽记自己的 size 同时证明贴图解析成功（缺口文档 A5/A6 的存疑项）。
    const uiapi::Vec2 glyph_size = uiapi::ReadContentSize(g_glyph);
    ARC_LOGW("VEIL：scene=(%.1f,%.1f) visible=(%.1f,%.1f) glyph_size=(%.1f,%.1f) scene_vptr=+0x%zx",
             stage.x, stage.y, vis.x, vis.y, glyph_size.x, glyph_size.y,
             uiapi::VptrOffset(scene));
    if (!uiapi::AddChild(scene, g_glyph, kGlyphZ)) {
        ARC_LOGW("VEIL：徽记挂不上场景");
        g_glyph = 0;
        return true;
    }
    if (auto run = uiapi::NodeVirtual<RunActionFn>(g_glyph, uiapi::kSlotRunAction)) {
        const uintptr_t action = BuildFlipAction();
        if (action) {
            run(g_glyph, action);
            ARC_LOGI("VEIL：已挂白色登录徽记（layer=%p glyph=%p action=%p）",
                     reinterpret_cast<void *>(g_veil), reinterpret_cast<void *>(g_glyph),
                     reinterpret_cast<void *>(action));
        } else {
            ARC_LOGW("VEIL：动作链没搭起来 ⇒ 徽记是静止的（虚槽 +0x388 本身可用）");
        }
        // 装机日志②：`+0x1B0`/`+0x1C0` 就是 `runAction`（`0x17AAC28`）自己读的那两个字段 ——
        // act 为空说明 `addAction` 会拿 0 当 manager；running=0 说明动作是以 paused 注册的
        // ⇒ 徽记会静止（这两种情况都只能在真机的一行里看出来，离线推不出）。
        ARC_LOGW("VEIL：徽记 act_mgr=%p running=%d",
                 reinterpret_cast<void *>(
                     mem::Read<uintptr_t>(g_glyph + uiapi::kNodeActionManager)),
                 mem::Read<uint8_t>(g_glyph + uiapi::kNodeIsRunning) ? 1 : 0);
    } else {
        ARC_LOGW("VEIL：徽记没有 runAction 虚槽（+0x388）⇒ 徽记是静止的");
    }
    return true;
}

// 把 `StartScene` 那段动作链原样搭一遍（`0x8FCB00..0x8FCB64`）。任何一环取不到就返回 0
// （徽记照样显示，只是不转）。
// ⚠️ 七个工厂的返回值**逐个判空**再用：它们全走 `new(std::nothrow)`，内存吃紧时返回 0，
//    而 `Ease*::create` 起手就要 `ldr s0,[x0,#0x30]` 读内层动作的 duration ⇒ 传 0 进去是
//    fault addr 0x30。判空是这条路上唯一便宜的关闭方式。
uintptr_t BuildFlipAction() {
    const auto scale_to = EngineEntry<ScaleToCreateFn>("ScaleTo::create", cfg::kActionScaleToCreate);
    const auto ease_in =
        EngineEntry<EaseCreateFn>("EaseExponentialIn::create", cfg::kActionEaseExpInCreate);
    const auto ease_out =
        EngineEntry<EaseCreateFn>("EaseExponentialOut::create", cfg::kActionEaseExpOutCreate);
    const auto sequence = EngineEntry<PairActionCreateFn>("Sequence::create", cfg::kActionSequenceCreate);
    const auto repeat = EngineEntry<RepeatCreateFn>("Repeat::create", cfg::kActionRepeatCreate);
    const auto fade_in = EngineEntry<FadeInCreateFn>("FadeIn::create", cfg::kActionFadeInCreate);
    const auto spawn = EngineEntry<PairActionCreateFn>("Spawn::create", cfg::kActionSpawnCreate);
    if (!scale_to || !ease_in || !ease_out || !sequence || !repeat || !fade_in || !spawn) return 0;

    const float hold = cfg::kGlyphScaleBase;
    const float half = cfg::kGlyphHalfCycleSec;
    const uintptr_t to_squash = scale_to(half, cfg::kGlyphScaleSquash, hold);   // X→0.01，Y 不动
    const uintptr_t to_restore = scale_to(half, hold, hold);                     // X→0.5
    if (!to_squash || !to_restore) return 0;
    const uintptr_t squash = ease_in(to_squash);
    const uintptr_t restore = ease_out(to_restore);
    if (!squash || !restore) return 0;
    const uintptr_t seq = sequence(squash, restore, 0);   // 变参工厂以 0 结尾（x3..x7 不会被读）
    if (!seq) return 0;
    const uintptr_t loop = repeat(seq, 0x7FFFFFFF);       // 引擎自己也是 0x7fffffff（`0x8FCB50`）
    if (!loop) return 0;
    const uintptr_t fade = fade_in(half);
    if (!fade) return 0;
    return spawn(fade, loop, 0);
}

// ── 拆 ──────────────────────────────────────────────────────────────────────

// 只摘"**当前场景的子节点容器里真的有它、且它的 _parent 也指回该场景**"的节点。
// 为什么不能只看"场景指针还是建时记的那个"（这是 2026-10-20 对抗复核改掉的原判据）：
// 生成要 22–35 s，期间换过一次场景的话，旧场景连同这两个节点一起析构，而分配器把**同一个地址**
// 回给同类新场景很常见 —— 那时 `RunningScene() == g_attached_scene` 照样成立，内存仍然可读、
// vptr 仍然像合法表（正在析构的对象也一样），`LooksLikeObject` 挡不住 ⇒ 虚调用 = 跳到任意地址。
// `IsChildOf` 要两个独立字段同时对上（容器 + `_parent`），判不出来时（场景已换）只忘掉指针，
// **一个字节都不碰** —— 宁可屏幕上多留一层，也不拿野对象发虚调用。
void Detach(uintptr_t &node, uintptr_t scene) {
    if (!node) return;
    if (uiapi::IsChildOf(scene, node)) {
        if (auto remove = uiapi::NodeVirtual<RemoveFn>(node, uiapi::kSlotRemoveFromParent)) {
            remove(node);   // 该槽自己 `mov w1,#1` ⇒ cleanup 恒 true，挂在上面的动作一起停
        } else {
            ARC_LOGW("VEIL：没有 removeFromParent 虚槽（+0x250）⇒ 只能等它跟着场景一起没了");
        }
    } else {
        ARC_LOGW("VEIL：%p（vptr=+0x%zx）不在当前场景 %p 的子节点里 ⇒ 当作已随旧场景析构，"
                 "只忘掉指针、不对它发虚调用",
                 reinterpret_cast<void *>(node), uiapi::VptrOffset(node),
                 reinterpret_cast<void *>(scene));
    }
    node = 0;
}

void TearDownVeil() {
    if (!g_veil && !g_glyph) return;
    const uintptr_t scene = RunningScene();
    Detach(g_glyph, scene);
    Detach(g_veil, scene);
    if (g_attached_scene && g_attached_scene != scene) {
        ARC_LOGW("VEIL：遮罩原本建在 %p 上，现在跑的是 %p ⇒ 场景换过了",
                 reinterpret_cast<void *>(g_attached_scene), reinterpret_cast<void *>(scene));
    }
    g_attached_scene = 0;
    g_backoff = 0;   // 收干净了 ⇒ 下次要建立刻就能试，不用等退避走完
    ARC_LOGI("VEIL：遮罩已收");
}

// ── 每帧回调（GL 线程）──────────────────────────────────────────────────────
// 一致的时候只有一次原子读 + 两个比较 ⇒ 不进日志、不拿 Logger 的锁
// （那把锁在每帧路径上是禁止碰的，见 `SettingsPage.cpp` 里 `ScopeTimer` 的教训）。
void OnFrame(float) {
    const bool want = g_want.load(std::memory_order_acquire);
    if (want == static_cast<bool>(g_veil || g_glyph)) {
        g_backoff = 0;
        return;
    }
    // 建失败 ⇒ 状态仍然不一致 ⇒ 不退避就会**每帧**重试、每帧打一条日志（见 `g_backoff` 的注释）。
    if (g_backoff > 0) {
        --g_backoff;
        return;
    }
    if (want) {
        if (!BuildVeil()) g_backoff = kBuildRetryBackoffFrames;
    } else {
        TearDownVeil();   // 收这条路一定会把指针清零 ⇒ 不会连续触发
    }
}

} // namespace

void Install() {
    if (g_installed.load(std::memory_order_acquire)) return;
    // ★★ **只能在 GL 线程注册每帧回调**。`Scheduler::schedule` 会改 handler 容器，
    //    而 `Scheduler::update` 遍历同一个容器时不持锁 ⇒ 后台线程调它 = 竞争。
    //    本函数的调用点里有一类是"曲库资产读取"钩子，它们**可能**跑在后台线程
    //    （`B3Dialog::OnUiTick` 就是被这条真机教训逼出来的：挂在 songlist 解析上
    //    直接 SIGSEGV，fault addr 是一串 ASCII 垃圾指针）。
    //    所以这里用同一个口径自证线程名，不是 GL 线程就**静默返回**，
    //    等下一个真的是 GL 线程的触发点 —— 不打日志，这些点位很密。
    //    ⚠️ `prctl` **失败也算"不是 GL 线程"**（2026-10-20 对抗复核指出原来写成 `==0 && !GL`
    //    是 fail-open：取不到线程名就照样往下注册，等于这条护栏在最需要它的时候消失）。
    char thread_name[32] = {0};
    if (prctl(PR_GET_NAME, thread_name) != 0 || std::strstr(thread_name, "GLThread") == nullptr) {
        return;
    }
    const uintptr_t base = GameBase();
    const uintptr_t dir = DirectorOf();
    if (!base || !dir) {
        ARC_LOGW("VEIL：Director 没拿到 ⇒ 遮罩这条路整条不接");
        return;
    }
    if (!mem::ProcMaps::IsReadable(dir + cfg::kDirectorScheduler, 8)) {
        ARC_LOGW("VEIL：Director+0xA0 不可读 ⇒ 遮罩这条路整条不接");
        return;
    }
    const uintptr_t sched = mem::Read<uintptr_t>(dir + cfg::kDirectorScheduler);
    // 运行时指纹：对不上就**不调**引擎函数（探针当年就是靠这条避免拿野指针当 Scheduler 用）。
    if (!uiapi::LooksLikeObject(sched) ||
        mem::Read<uintptr_t>(sched) != base + cfg::kSchedulerVtable) {
        ARC_LOGW("VEIL：%p 的 vptr 不是 Scheduler（期望 %p）⇒ 不注册每帧回调",
                 reinterpret_cast<void *>(sched),
                 reinterpret_cast<void *>(base + cfg::kSchedulerVtable));
        return;
    }
    const auto schedule = EngineEntry<ScheduleFn>("Scheduler::schedule", cfg::kSchedulerScheduleEntry);
    if (!schedule) return;
    std::function<void(float)> callback = &OnFrame;   // 无捕获 ⇒ schedule 内部自己拷一份
    schedule(sched, &callback, dir, 0.0F, cfg::kSchedulerRepeatForever, 0.0F, false, &kTickKey);
    // 装上了才算数：没装上的话**下一个 GL 线程触发点还会再试一次**
    // （进程刚起来那几帧 Director 可能还没建 Scheduler）。
    g_installed.store(true, std::memory_order_release);
    ARC_LOGI("VEIL：每帧回调已注册（scheduler=%p target=Director=%p）",
             reinterpret_cast<void *>(sched), reinterpret_cast<void *>(dir));
}

void RequestShow() {
    g_want.store(true, std::memory_order_release);
    if (!g_installed.load(std::memory_order_acquire)) {
        ARC_LOGW("VEIL：每帧回调还没装上 ⇒ 这次生成可能没有遮罩（Install 会自己重试，"
                 "所以下一次生成大概率就有）");
    }
}

void RequestHide() { g_want.store(false, std::memory_order_release); }

} // namespace arc_helper::loading_veil
