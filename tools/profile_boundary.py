"""把 7.0.0c profile 的全部目标按引擎分界分类 + 与宿主逐项对照。

回答三个问题：
  1) 宿主偏离官方 7.0.0c 的地方，是否正好落在模块的挂载点/补丁点上？
  2) 每个挂载点属于引擎哪一层（资源层 / 难度解锁 / 开局 / UI）？
  3) 我们注入的东西会碰到 UI 吗？
"""
from __future__ import annotations

import pathlib
import struct
import sys

# ---- 7.0.0c profile 的目标（来自 ArcHelperModule src/game/GameProfile.hpp）----
# 分层是我按函数语义 + 模块源码注释归的，标注在每项后面
HOOKS = {
    0xB6E964: ("songlist_difficulty_filter", "曲目列表·难度过滤", "UI/选曲"),
    0x195AE9C: ("difficulty_availability", "难度可用性判定", "UI/选曲"),
    0x1399B04: ("song_unlock_mask_check", "曲目解锁掩码", "UI/选曲"),
    0x18D8DE0: ("content_availability", "内容可用性(远端包)", "UI/选曲"),
    0xA0C430: ("play_launcher", "开局入口", "开局"),
    0xF4D3C8: ("chart_path", "谱面路径构造", "资源层"),
    0x7AF94C: ("find_song_by_id", "曲目注册表查找", "资源层"),
}
HOOK_SYMBOL = 0x1663C24  # fmod loadBGM (symbol-resolved)
CALLER = 0x105F0F8         # songlist_asset_loader_caller（AAssetManager_open BL 的返回地址）

PATCHES = {
    0x9289BC: ("songlist_digest_size_guard", "谱面完整性·长度守卫", "校验"),
    0x9289D8: ("songlist_digest_compare_guard", "谱面完整性·比较守卫", "校验"),
    0xE6F768: ("scenecontrol_gate_getter", "scenecontrol 门控", "渲染/演出"),
}

# ---- 模块期望的字节 ----
EXPECTED_HOOK_PREFIX = {
    0xB6E964: "ff8303d1fd7b08a9fc6f09a9fa670aa9",
    0x195AE9C: "ff8301d1fd7b02a9f85f03a9f65704a9",
    0x1399B04: "ffc301d1fd7b04a9f65705a9f44f06a9",
    0x18D8DE0: "fd7bbda9f65701a9f44f02a9fd030091",
    0xA0C430: "fd7bbaa9fc6f01a9fa6702a9f85f03a9",
    0xF4D3C8: "ff8303d1fd7b0ba9f6570ca9f44f0da9",
    0x7AF94C: "fd7bbea9f30b00f9fd030091f30300aa",
    0x105F0F8: "7a051494f40300aae00700b4e00314aa",  # 实测应含 BL + 尾模式
}
EXPECTED_PATCH_ORIG = {
    0x9289BC: 0x540013A1,
    0x9289D8: 0x350012C0,
    0xE6F768: None,  # 8 字节序列
}
EXPECTED_GATE = "00404439c0035fd6"
EXPECTED_LOADER_CALL = 0x94275287

# 官方 7.0.0c 的目标（来自 tests/verify_profile.py 7.0.0c 条目）
OFFICIAL = {
    0xCCE050: "ff8303d1fd7b08a9fc6f09a9fa670aa9",   # songlist_parser
    0x105F0F8: None,
    0x928590: None,  # asset_bundle_loader
    0x9289BC: None,
    0x9289D8: None,
    0xB6E964: "ff8303d1fd7b08a9fc6f09a9fa670aa9",
    0x195AE9C: "ff8301d1fd7b02a9f85f03a9f65704a9",
    0x1399B04: "ffc301d1fd7b04a9f65705a9f44f06a9",
    0x18D8DE0: "fd7bbda9f65701a9f44f02a9fd030091",
    0xA0C430: "fd7bbaa9fc6f01a9fa6702a9f85f03a9",
    0xF4D3C8: "ff8303d1fd7b0ba9f6570ca9f44f0da9",
    0x7AF94C: "fd7bbea9f30b00f9fd030091f30300aa",
    0xE6F768: "00404439c0035fd6",
}


def u32(elf: bytes, off: int) -> int:
    return struct.unpack_from("<I", elf, off)[0]


def main() -> int:
    so = pathlib.Path(sys.argv[1]).read_bytes()
    print(f"host .so size = {len(so):,}\n")

    print("=" * 92)
    print("A) 模块的 7 个 inline hook 挂载点 —— 宿主是否与官方 7.0.0c 一致")
    print("=" * 92)
    print(f"{'偏移':<12}{'名称':<30}{'层':<12}{'宿主 vs 模块期望':<14}")
    all_hook_ok = True
    for off, (name, desc, layer) in HOOKS.items():
        want = EXPECTED_HOOK_PREFIX.get(off)
        got = so[off:off + 16].hex()
        if want is None:
            verdict = "n/a"
        elif got == want:
            verdict = "一致"
        else:
            verdict = "不符"
            all_hook_ok = False
        print(f"0x{off:<10X}{name:<30}{layer:<12}{verdict}")
    print(f"\n  >>> 7 个 inline hook 挂载点全部一致 = {all_hook_ok}")

    print()
    print("=" * 92)
    print("B) 资源加载调用点（AAssetManager_open 的返回地址）")
    print("=" * 92)
    call_insn = u32(so, CALLER - 4)
    print(f"  caller 偏移         : 0x{CALLER:X}")
    print(f"  BL 指令字            : 0x{call_insn:08X}")
    print(f"  模块期望             : 0x{EXPECTED_LOADER_CALL:08X}")
    print(f"  >>> 一致 = {call_insn == EXPECTED_LOADER_CALL}")
    print(f"  16 字节上下文        : {so[CALLER:CALLER+16].hex()}")

    print()
    print("=" * 92)
    print("C) 模块要对『官方代码』做的补丁 —— 宿主当前状态")
    print("=" * 92)
    print(f"{'偏移':<12}{'名称':<30}{'模块期望':<12}{'宿主实际':<12}{'判定'}")
    for off, (name, desc, layer) in PATCHES.items():
        got = u32(so, off)
        if off == 0xE6F768:
            exp_txt = EXPECTED_GATE
            got_txt = so[off:off + 8].hex()
            verdict = "一致" if got_txt == exp_txt else "不符"
        else:
            exp = EXPECTED_PATCH_ORIG[off]
            exp_txt = f"0x{exp:08X}"
            got_txt = f"0x{got:08X}"
            if got == exp:
                verdict = "一致"
            elif got == 0xD503201F:
                verdict = "已是 NOP(宿主改过)"
            else:
                verdict = "不符(其他)"
        print(f"0x{off:<10X}{name:<30}{exp_txt:<12}{got_txt:<12}{verdict}")

    print()
    print("=" * 92)
    print("D) 偏离点清单（宿主 != 官方 7.0.0c 的所有已知目标）")
    print("=" * 92)
    devs = []
    for off, hexs in OFFICIAL.items():
        if hexs is None:
            continue
        got = so[off:off + len(hexs) // 2].hex()
        if got != hexs:
            devs.append((off, got, hexs))
    if not devs:
        print("  无偏离：宿主与官方 7.0.0c 在所有已知目标上一致")
    for off, got, want in devs:
        kind = "补丁点" if off in PATCHES else ("挂载点" if off in HOOKS else "其他")
        print(f"  0x{off:<10X} [{kind}]  want={want[:32]}  got={got[:32]}")

    print()
    print("  挂载点偏离数 :", sum(1 for off, _, _ in devs if off in HOOKS))
    print("  补丁点偏离数 :", sum(1 for off, _, _ in devs if off in PATCHES))
    print("  其他偏离数   :", sum(1 for off, _, _ in devs if off not in HOOKS and off not in PATCHES))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
