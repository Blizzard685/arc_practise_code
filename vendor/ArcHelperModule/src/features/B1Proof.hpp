#pragma once

// B1 自证账本：回答"生成新谱之后，引擎到底有没有重建曲目列表？"
//
// 为什么需要它（C4）：B1 的 DoD 是"生成 → 不重启 → 新谱立刻出现"。
// 模块侧能观测到的**客观信号**只有两个：
//   ① 面板点了「生成」并完成热重载（`面板登记`）；
//   ② 引擎**再次**按难度建列表、我们的钩子被调用（`引擎重建`）。
// 把这两个按时间顺序记在一行文件里，就能回答"到底有没有重建"，
// 而不是靠"我看着好像出现了"（那既不可复核，也没法在没人盯着时取证）。
//
// 账本落在 `<root>/b1-proof.log`，一行一次，追加写，形如：
//   [2026-10-04 15:02:11] 面板登记：生成+热重载 第 3 次（charts=572）
//   [2026-10-04 15:02:19] 引擎重建：难度筛选第 41 次 difficulty=0 传入 16 首 → 追加 2 首自制曲
//
// ⚠️ 只在**需要时**写（面板登记之后到下一次采样之间），避免长期刷盘。

#include <cstdint>
#include <string>

namespace arc_helper {

class B1Proof {
public:
    static B1Proof &Instance();

    // 面板侧：生成 + 热重载成功时调用。
    void NotePanelGenerated(size_t song_count);

    // 钩子侧：引擎每次按难度建列表时调用。
    // `incoming` = 引擎自己给出的条目数；`added` = 我们追加的自制曲数。
    void NoteEngineRebuild(unsigned int difficulty, size_t incoming, size_t added);

    // 钩子侧：引擎调用**曲库装载器**时调用（B1 的真解走这条路）。
    // `flag_cleared` = 模块是否成功把"已加载"守卫字节清零（清零才可能真正重装载）；
    // `result` = 装载器返回值（0 = 真的又装载了一遍；非 0 = 提前返回）。
    // 只在最近一次"面板登记"之后记第一条，避免每次启动装载都刷盘。
    void NoteEngineReload(bool flag_cleared, uintptr_t result);

    // 钩子侧：模块用引擎自己的参数**重放了一次曲库解析器**（B1 当前在用的一条路）。
    // `args` = 引擎启动时传的那组参数（x0..x3），`result` = 解析器返回值。
    // 记进账本，便于"生成 → 重解析 → 新谱可见"整条链有客观时间锚点。
    void NoteEngineReparse(const uintptr_t args[4], uintptr_t result);

    // 当前"面板登记"的代数（用于判断本次重建是否发生在最近一次生成之后）。
    unsigned long long Generation() const;

private:
    B1Proof() = default;

    void Append(const std::string &line);

    unsigned long long generation_ = 0;
    unsigned long long last_logged_generation_ = 0;
    unsigned long long reload_logged_generation_ = 0;
    unsigned long long reparse_logged_generation_ = 0;
};

} // namespace arc_helper
