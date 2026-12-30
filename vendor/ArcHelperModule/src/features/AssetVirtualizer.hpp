#pragma once

#include <cstdint>
#include <string>

#include "game/GameProfile.hpp"

namespace arc_helper {

class AssetVirtualizer {
public:
    static AssetVirtualizer &Instance();
    bool Install(const cfg::GameProfile &profile);

    // 模块记下的"游戏当前选中的曲子"（选曲界面换歌或引擎来问谱面路径时更新）。
    // 练习面板的"加练习谱"与"删当前选中的谱"用的是**同一个信号**，
    // 这样两个功能的行为一致（需求方口径）。
    // 没选中过任何曲子时返回空串。
    std::string LastSelectedSongId() const;

    // ★ 「曲 + 难度」一起读 —— **与 Java 的 `nativeCurrentSelection` 共用同一份状态**。
    // 需求方 2026-10-06："光标能不能和悬浮窗一样判断" ⇒ 能，而且必须**只读这一份**，
    // 否则原生页签与悬浮窗可能显示不一致。
    // 返回 false = 引擎还没报过任何选中（调用方应提示"先把光标停到曲子上"）。
    // ⚠️ 调用方要「读一次就冻结」：选曲界面的预加载/试听会反复改写这个状态。
    bool LastSelection(std::string &song_id, uint32_t &difficulty) const;

private:
    AssetVirtualizer() = default;
    uintptr_t lib_base_ = 0;
    cfg::CustomChartsOffsets offsets_{};
    bool installed_ = false;
};

} // namespace arc_helper
