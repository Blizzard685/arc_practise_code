#pragma once

// W4 原生路线 · 生成期间的"加载中"遮罩（2026-10-20）。
//
// 需求方口径：白色登录徽记在压暗的画面**上面**转，**没有文字、没有白框**，
// "就好像在加载一样" ⇒ 明确不许再用 Java 的 `AlertDialog` 模拟。
//
// 三块能力全部是引擎自己的，没有一处自造外观：
//   · 压暗 + 吞触摸 = `TouchDisableLayer::create()`（游戏所有弹窗框外那层暗的，218 个调用点）；
//   · 图形 = 引擎贴图 `startup/start_icon.png`（登录界面那张白色徽记，542×541）；
//   · "立体感地转" = 把 `StartScene` 建场时那段动作链原样再跑一遍：
//     `Repeat(Sequence(EaseIn(ScaleTo(.5,.01,.5)), EaseOut(ScaleTo(.5,.5,.5))), ∞)`
//     —— X 方向缩放 0.5→0.01→0.5 的指数缓动循环，不是平面旋转。
// 出处：`evidence/round16/glyph/白色登录图形-调研.md` §2/§3、`原生遮罩-离线缺口.md` D2/D4/D5。
//
// ⚠️ **线程纪律**：`RequestShow`/`RequestHide` 只写一个原子量，任何线程都能调；
//    所有碰 cocos 节点的建/拆**只在每帧回调里做**（回调由 `Scheduler::schedule` 驱动 ⇒ 天生
//    GL 线程）。worker 线程直接建节点就是 2026-10-07 那次偶发崩溃的形状。
// ⚠️ **本版未经真机验证**（设备离线，2026-10-20）。DoD 的"每实现一个功能必须真机实测一次"
//    这一条如实标**未达成**；装机后先看这两条自检日志（都是离线钉不死的那两项）：
//    `VEIL：scene=(…) visible=(…) glyph_size=(…) scene_vptr=+0x…`
//      —— scene 与 visible 两对数字相等 ⇒ 居中用的矩形是对的；`glyph_size` 非 0 ⇒ 白色贴图
//         解析成功（为 0 说明 `Sprite::create` 失败，同一时刻必有"只剩压暗"那条日志）。
//    `VEIL：徽记 act_mgr=… running=…`
//      —— act_mgr 为空 / running=0 ⇒ 动作不会跑，徽记会静止（不是崩，是没转）。

namespace arc_helper::loading_veil {

// 注册每帧回调。**从任何线程调都安全**：内部先自证线程名（"GLThread"），
// 不是 GL 线程就静默返回，等下一个触发点 —— 与 `B3Dialog::OnUiTick` 同一个口径。
// 装成功之前每次调用都会重试（进程刚起来时 Director 可能还没建 Scheduler）。
// 调用点：`SettingsPage::BuildNativePage()` 尾部 + 三处资产读取钩子（覆盖"只用悬浮面板
// 生成、从不打开原生页"这条路）。
void Install();

// 请求显示 / 收掉。下一帧（≤ 8.3 ms）生效，从任意线程调都安全。
// 这两个是**设定期望状态**，不是排一次性事件：多次 show 不会叠第二层，
// show 之后立刻 hide 也不会留下没人消费的脉冲。
void RequestShow();
void RequestHide();

} // namespace arc_helper::loading_veil
