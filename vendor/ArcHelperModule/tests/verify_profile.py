from __future__ import annotations

import argparse
import hashlib
import pathlib
import struct
import zipfile


ROOT = pathlib.Path(__file__).resolve().parents[1]

# First 16 bytes at every hooked/patched profile target, plus the exact words
# at runtime patch sites. Addresses are per game build.
PROFILES = {
    "6.16.2c": {
        "so": ROOT.parent / "6.16.2c" / "libcocos2dcpp.so",
        "sha256": "ae723637c967e063a5fa0a906325acf2d030b42143613abefd26a11b9002bdcd",
        "expected": {
            0xBEE260: "e80f19fcfd7b01a9fc6f02a9fa6703a9",
            0x184FBD4: "ff4306d1ea8b00fde923126dfd7b13a9",
            0x745BC4: "ff8302d1fd7b04a9fb2b00f9fa6706a9",
            0x1361DE4: "ff0302d1fd7b04a9f85f05a9f65706a9",
            0x103A07C: "ff8302d1e81b00fdfd7b04a9fc6f05a9",
            0x14A948C: "ffc301d1e81b00fdfd7b04a9f65705a9",
            0xA193CC: "ff0302d1e81b00fdfd7b04a9f85f05a9",
            0xE59C90: "ffc300d1fd7b01a9f44f02a9fd430091",
            0x17E9698: "ff8301d1fd7b02a9f71b00f9f65704a9",
            0x778FD0: "ff0304d1fd7b0fa9fdc30391a20f39a9",
            # Songlist data loader: AAssetManager_open BL at 0x142CFAC,
            # whose return address is the exact caller 0x142CFB0.
            0x142CFAC: "79041494f40300aae00700b4e00314aa",
            # Song-list builder. It filters candidate songs by the exact current
            # difficulty and stores each result as a 16-byte (song, difficulty) pair.
            0x12638FC: "ff8303d1fd7b08a9fc6f09a9fa670aa9",
            # Final difficulty availability predicate used by song cells and selection.
            0xE162C8: "ff8301d1fd7b02a9f85f03a9f65704a9",
            # Song-level unlock mask predicate shared by song cells and play entry.
            0xD988F4: "ffc301d1fd7b04a9f65705a9f44f06a9",
            # Remote-pack predicate. 1 + Beyond (class 3) selects img/download.png.
            0x121E9FC: "fd7bbda9f65701a9f44f02a9fd030091",
            # Play launcher. Immediate Download-song dialog when avail==1 and
            # (Beyond or song+0x1C0). song+0x1C0 also switches preview to dl_*.
            0xC987A8: "fd7bbaa9fc6f01a9fa6702a9f85f03a9",
            # Chart path. Beyond/remote uses writable {id}_{n} pack, not songs/{id}/n.aff.
            0xA74680: "ff8303d1fd7b0ba9f6570ca9f44f0da9",
            # Runtime song registry lookup used to recover the parsed custom-song
            # object after the official unlock filter omits unknown server IDs.
            0xCADFA4: "fd7bbea9f30b00f9fd030091f30300aa",
            # Separate integrity/existence probe; it must not be accepted as loader.
            0xB5E240: "d43f3794600000b4d63f379420008052081740f9a9835ff81f0109eb41010054",
        },
        "patches": {
            0xBEE748: 0x11019148,
            0xBEE800: 0x11019148,
            0xBEE850: 0x11032148,
            # Songlist-only digest failure branches. Runtime patching replaces these
            # with NOP while leaving packlist and unlocks validation intact.
            0x100F814: 0x540013A1,
            0x100F830: 0x350012C0,
        },
    },
    "6.16.8c": {
        "so": ROOT.parent / "6.16.8c" / "libcocos2dcpp.so",
        "sha256": "088053152c407df7dfd9cba20bf30041470f940b317e0cf8b048ea2cddca47a3",
        "expected": {
            0xD7A8D4: "e80f19fcfd7b01a9fc6f02a9fa6703a9",
            0xD4F330: "ff4306d1ea8b00fde923126dfd7b13a9",
            0xDA6D04: "ff8302d1fd7b04a9fb2b00f9fa6706a9",
            0x979CD0: "ff0302d1fd7b04a9f85f05a9f65706a9",
            0x1401F98: "ff8302d1e81b00fdfd7b04a9fc6f05a9",
            0xB79F1C: "ffc301d1e81b00fdfd7b04a9f65705a9",
            0xB4D628: "ff0302d1e81b00fdfd7b04a9f85f05a9",
            0x11F1AC4: "ffc300d1fd7b01a9f44f02a9fd430091",
            0xFA5D40: "ff8301d1fd7b02a9f71b00f9f65704a9",
            0x750734: "ff0304d1fd7b0fa9fdc30391a20f39a9",
            # Songlist data loader: AAssetManager_open BL at 0x1709D94, whose
            # return address is the exact caller 0x1709D98.
            0x1709D94: "eb9d0894f40300aae00700b4e00314aa",
            0xD3AF00: "ff8303d1fd7b08a9fc6f09a9fa670aa9",
            0xE8792C: "ff8301d1fd7b02a9f85f03a9f65704a9",
            0x1068020: "ffc301d1fd7b04a9f65705a9f44f06a9",
            0xF64A90: "fd7bbda9f65701a9f44f02a9fd030091",
            0xA1F1A0: "fd7bbaa9fc6f01a9fa6702a9f85f03a9",
            0xDA71E8: "ff8303d1fd7b0ba9f6570ca9f44f0da9",
            0xC05E74: "fd7bbea9f30b00f9fd030091f30300aa",
        },
        "patches": {
            0xD7ADBC: 0x11019148,
            0xD7AE74: 0x11019148,
            0xD7AEC4: 0x11032148,
            0x77AE2C: 0x540013A1,
            0x77AE48: 0x350012C0,
        },
    },
    "7.0.0c": {
        "so": ROOT.parent / "7.0.0c" / "libcocos2dcpp.so",
        "sha256": "8526a8dad5110e5db3a103e3cc3a8acd33d8faa57d0a53ae6628ba4440948837",
        "expected": {
            0xF21224: "e80f19fcfd7b01a9fc6f02a9fa6703a9",
            0x109F144: "ff4306d1ea8b00fde923126dfd7b13a9",
            # 7.0 reuses the 6.16.2c-style ScoreState prologues.
            0x9D5500: "ff8302d1fd7b04a9fb2b00f9fa6706a9",
            0xE03F70: "ff0302d1fd7b04a9f85f05a9f65706a9",
            0xB804E4: "ff8302d1e81b00fdfd7b04a9fc6f05a9",
            0x7A5484: "ffc301d1e81b00fdfd7b04a9f65705a9",
            0xD0B0F4: "ff0302d1e81b00fdfd7b04a9f85f05a9",
            0x18DBD7C: "ffc300d1fd7b01a9f44f02a9fd430091",
            0x1459B6C: "ff8301d1fd7b02a9f71b00f9f65704a9",
            0xD8B4C4: "ff0304d1fd7b0fa9fdc30391a20f39a9",
            # Songlist data loader: AAssetManager_open BL at 0x105F0F4, whose
            # return address is the exact caller 0x105F0F8.
            0x105F0F4: "87522794f40300aae00700b4e00314aa",
            0xB6E964: "ff8303d1fd7b08a9fc6f09a9fa670aa9",
            0x195AE9C: "ff8301d1fd7b02a9f85f03a9f65704a9",
            0x1399B04: "ffc301d1fd7b04a9f65705a9f44f06a9",
            0x18D8DE0: "fd7bbda9f65701a9f44f02a9fd030091",
            0xA0C430: "fd7bbaa9fc6f01a9fa6702a9f85f03a9",
            0xF4D3C8: "ff8303d1fd7b0ba9f6570ca9f44f0da9",
            0x7AF94C: "fd7bbea9f30b00f9fd030091f30300aa",
            # April-Fools dynamix_conflict flag getter sub_E6F768. Only the
            # module swaps these 8 bytes for MOV W0,#1;RET while custom charts
            # are installed; consumers consult +0x110 through this one function.
            0xE6F768: "00404439c0035fd6",
        },
        "patches": {
            0xF2170C: 0x11019148,
            0xF217C4: 0x11019148,
            0xF21814: 0x11032148,
            0x9289BC: 0x540013A1,
            0x9289D8: 0x350012C0,
        },
    },
    # 真机与平板实际跑的那一份：底座 APK 里的原生二进制是 7.0.0c 的布局，
    # 但清单报 7.0.1f，所以 profile k7001f 的偏移必须由**这份文件**来核。
    # 取法（一次性）：从宿主 APK `unzip -p lib/arm64-v8a/libcocos2dcpp.so` 落到
    # vendor/7.0.1f/（.gitignore 已挡住，不入库）。
    "7.0.1f": {
        "so": ROOT.parent / "7.0.1f" / "libcocos2dcpp.so",
        "sha256": "143e1c8bd6683a93ac02f895f500b3ff2a1143a528f1dab56788fa655d3cbb23",
        "expected": {
            0xF21224: "e80f19fcfd7b01a9fc6f02a9fa6703a9",
            0x109F144: "ff4306d1ea8b00fde923126dfd7b13a9",
            0x9D5500: "ff8302d1fd7b04a9fb2b00f9fa6706a9",
            0xE03F70: "ff0302d1fd7b04a9f85f05a9f65706a9",
            0xB804E4: "ff8302d1e81b00fdfd7b04a9fc6f05a9",
            0x7A5484: "ffc301d1e81b00fdfd7b04a9f65705a9",
            0xD0B0F4: "ff0302d1e81b00fdfd7b04a9f85f05a9",
            0x18DBD7C: "ffc300d1fd7b01a9f44f02a9fd430091",
            0x1459B6C: "ff8301d1fd7b02a9f71b00f9f65704a9",
            0xD8B4C4: "ff0304d1fd7b0fa9fdc30391a20f39a9",
            0x105F0F4: "87522794f40300aae00700b4e00314aa",
            0xB6E964: "ff8303d1fd7b08a9fc6f09a9fa670aa9",
            0x195AE9C: "ff8301d1fd7b02a9f85f03a9f65704a9",
            0x1399B04: "ffc301d1fd7b04a9f65705a9f44f06a9",
            0x18D8DE0: "fd7bbda9f65701a9f44f02a9fd030091",
            0xA0C430: "fd7bbaa9fc6f01a9fa6702a9f85f03a9",
            0xF4D3C8: "ff8303d1fd7b0ba9f6570ca9f44f0da9",
            0x7AF94C: "fd7bbea9f30b00f9fd030091f30300aa",
            0xE6F768: "00404439c0035fd6",
            # 宿主把两条 songlist 摘要守卫**各自那条分支预先 NOP 掉**发货
            # （GameProfile.hpp 的 k7001f 注释里那条差异；紧随其后的字不是 NOP，
            # 所以每格只钉 4 字节的 NOP `d503201f`），这里按现状钉，不放 patches。
            0x9289BC: "1f2003d5",
            0x9289D8: "1f2003d5",
            # ── 新增角色那条链（取证见 evidence/round25/闸门补丁.md）──────────
            # Partner::Init @ 0xE1A0BC：表下标 = id+1、cmp #0x64 越界与 id 98 共用
            # "返回 false"那条臂（0xE1A140）；表基址由 adrp+add 直接算出 0x4E9741。
            0xE1A0BC: "ff4301d1fd7b02a9f51b00f9f44f04a9",
            0xE1A0EC: "89060011e0031f2a3f9101717f620439",
            0xE1A100: "6ab6fff04a051d91cb0000104c696938",
            # 选人页筛选器：0x14A0A80 读 Partner 的 id，0x14A0A8C 对名册查不到的
            # 那条记录**不做空判**直接 ldr ⇒ 故障地址 0x5c（tombstone_25 同一签名）。
            0x14A0A80: "a80e40b91f05007180000054c85e40b9",
            0x14A0A8C: "c85e40b91f050071e1000054480340f9",
            # 名册 getter 0x12AFA64：adrp x8,0x1bc2000 + ldr x8,[x8,#0x8f0]
            # ⇒ 单例槽 0x1BC28F0，再 +0x78 → +0x18（CustomPartners 只读诊断走这条）。
            0x12AFA64: "884800f0087944f9880000b4083d40f9",
            0x51EDCF: "636861722f636861726163746572732e6a736f6e",
            0x53C15B: "757365722f6d652f73657474696e672f",
            # 构造臂跳板表整表 101 格（下标 = id+1）逐字节钉住：id 98 那格
            # （0x4E97A4）官方是 0x08 = 全表唯一的"造不出来"，运行时被改成 0x00
            # （id 99 等 59 个在售角色共用的那条臂）。表若与这里任何一格不符，
            # 模块一个字节都不写。
            0x4E9741: "0613060202020200000400040000000000040400040400000000000000000000"
                      "0404040400040404000000000004000004000004040400040000000404040400"
                      "0000000000040000001100040400001100000000000000000000002c29000404"
                      "0400110800",
            # ── round25g 新钉的三样（GameProfile.hpp 的 partner_init_arms /
            #    partner_init_arms_size / partner_init_bl / partner_reset 就这四个数）──
            # `0xE1A0E8` 是跳表之前**唯一**那条 `bl`：这里钉的是它的编码，而目的地址
            # 由这条指令自己算出（imm26=0x2F53B8 符号扩展后 ×4 + PC = 0x19EEFC8）⇒
            # 与下面那个被调函数偏移必须同时成立，`w20=id` 才谈得上"跨过这条调用活下来"。
            0xE1A0E8: "b8532f94",
            0x19EEFC8: "ff4307d1fd7b17a9fc6f18a9fa6719a9",
            # `0xE1A11C` 起 **196 字节** = `br x11` + 全部跳板臂 + 函数尾 ⇒
            # 这一条同时钉住臂区起点（partner_init_arms）和长度（0xC4）。
            # 它是 arc_r25e 之后唯一没从内存抄回来比过的字节：表读到 0x00、同线程同
            # VA 问前问后都是 0x00，而 `Init(98)` 仍返回 false ⇒ 只能怀疑这 196 字节。
            0xE1A11C: "60011fd628008052280100394800805203000014280080522801003920008052"
                      "68aa00b9a81640f9a9835ff81f0109eba1040054f44f44a9f51b40f9fd7b42a9"
                      "ff430191c0035fd63f010039f0ffff17a1b9ffd021902991e0030091d3bd1994"
                      "e003009100e4002f22008052e1031f2ae3031f2ae4031f2ae5031f2ae6031f2a"
                      "934e2594e8034039606a00f988000036e00b40f9ec613094606a40f9cd9b0594"
                      "e8031f2adeffff17e8031f2a3f010039dbffff172a008052e8031f2a2a010039"
                      "d7ffff17",
            # ── round26 新钉：显示名那条链（GameProfile.hpp 的 partner_name_by_id）─────
            # 引擎"按 partner id 取角色显示名"= `0x17810A4`（x8=返回缓冲、w0=id）。
            # 入口头 16 字节 + 定义域 `cmp w0,#0x63` 那 16 字节 + `b.hi`/adrp 那 16 字节；
            # 半字跳表 `0x4ABB42` 的第 98 格 = `0x1DB` ⇒ 落点 `0x17810F0 + 4*0x1DB`
            # = `0x178185C`，与"越界"那条臂同一条：`assign("模块+0x57FCBB")`，而那一格
            # 就是一个 0x00 字节（空串）⇒ id 98 的显示名在**这张表里**是空的。
            # 钩子装之前核头四条指令，四条全对上才动（见 CustomPartners.cpp）。
            0x17810A4: "ff0301d1fd7b02a9f44f03a9fd830091",
            0x17810C0: "1f8c0171a8831ff8ff7f00a9ff0b00f9",
            0x17810D0: "683c00544969ffd0e803002a29092d91",
            0x178185C: "e16fffd021ec3291e0030091aec40a94",
            0x4ABC06: "db01",
            0x57FCBB: "00",
            # ── round26 新钉：解锁名单那条赋值入口（GameProfile.hpp 的 partner_unlock_list_setter）
            # `0xB08360(x0=dst 向量, x1=src 向量)` 是**全库唯一**给选人页那条 int32 名单
            # 赋值的函数（8 个调用点 `0x866894/0x869414/0x89cdd0/0xa2594c/0xc2a998/0xff6a04/
            # 0x149b0f8/0x16fd1ac`）。头 64 字节钉的是钩子赖以成立的那三条事实：
            #   `+0x20/+0x24` 先把 src/x20、dst/x19 存下来；`+0x28 cmp x0,x1` 是自赋值短路；
            #   `+0x34 ldp x1,x2,[x20]` ⇒ **只取 src 的 begin/end 两个指针**（这就是
            #     `std::vector<int32_t>` = 三个同序指针的现场依据）；
            #   `+0x3c bl #0x151E638` = `vector::assign`，目的地址由脚本按编码自己算，
            #     不靠注释里的等式 ⇒ "src 只被读、不被接管"这条可复算。
            # 钩子装之前核这 6 条指令（`kUnlockSetterSignature`），对不上就不装。
            0xB08360: "ff0302d1fd7b04a9f85f05a9f65706a9",
            0xB08370: "f44f07a9fd03019157d03bd5e81640f9",
            0xB08380: "f40301aaf30300aa1f0001eba8831ff8",
            0xB08390: "80000054810a40a9e00313aaa7582894",
            # ── round26 新钉：剪枝那一段（决定"注进去的 id 活不活得过同一次调用"）────
            # `0xB083EC`：`adrp x24,0x1b59000 / ldr x24,[x24,#0x5c0] / ldr x8,[x24] /
            #   cbz x8,…` ⇒ 剪枝闸的宿主 = `*(模块+0x1b595c0)`（与显示名钩子读语言同一个槽）。
            # `0xB084AC`：`ldr x8,[x24] / cbz / ldr x21,[x8,#0x8] …` ⇒ 尾部那个对象的来路。
            # `0xE3A39C`：`adrp/ldr x8,[x8,#0xaa8] / ldrb w9,[x0,#0x67] / ldrb w8,[x8] /
            #   orr / cmp #0 / cset` ⇒ 三个常量 `kPruneGlobalByteSlotOffset`/
            #   `kPruneGateByteOffset` 的现场依据。
            # `0x961D84`：谓词本体头 16 字节（`sub sp / stp x29,x30 / …`）；`0x961DD8` 那 12
            #   字节把"谓词读的是记录 +0x10"钉死 —— 两条 `ldr w8,[x19,#0x10]`（编码
            #   `681240b9`：Rt=w8、Rn=x19、imm12=4 ⇒ 缩放后正好 +0x10）中间夹一条 `b`。
            0xB083EC: "988200b018e342f9080340f9480000b4",
            0xB084AC: "080340f9680000b4150540f902000014",
            0xE3A39C: "e86800f0085545f9099c413908014039",
            0x961D84: "ff4301d1fd7b02a9f51b00f9f44f04a9",
            0x961DD8: "681240b903000014681240b9",
            # ── round25r 新钉：离线「选中了谁」那条通知（partner_select_notify /
            #    partner_select_record_lr）───────────────────────────────────────
            # `0x815D88(observers, partner_id)` 的头 24 字节 = 钩子赖以成立的两件事：
            #   前 16 字节是**普通整寄存器 stp 序言**（没有 SIMD 预索引写 ⇒ 蹦床能重定位，
            #     那种序言真机崩过，见 GameProfile.hpp 的 scene_frame 注释）；
            #   后 8 字节 `ldr x21,[x0,#0x8d8]` + `ldr x22,[x0,#0x8e0]` ⇒ "把 x0 的
            #     +0x8d8/+0x8e0 当 begin/end 遍历观察者向量"，这一层不匹配就换成别的函数。
            # 钩子装之前逐条核这 6 条（PartnerGate.cpp 的 kSelectNotifySignature）。
            0x815D88: "fd7bbda9f65701a9f44f02a9fd030091156c44f9167044f9",
            # 记录点 `0x77889C(manager, Character*)` 的头 24 字节：`str x1,[x8,#0x310]` 就是
            # 引擎自己那格"当前选中"（全库另一条读它的形状 `ldr x8,[x19,#0x310]` +
            # `ldr w1,[x8,#0xc]` 在 0xD112E0/0x124C07C/0x125337C，那三条是**重新通知旧值**）；
            # `ldr w1,[x1,#0xc]` ⇒ id 由调用方算好递进 w1（钩子因此不解任何指针）；
            # `b 0x815D88` 是**尾跳**，不改 x30 ⇒ 那一条 `bl` 的返回地址就是钩子的判别值。
            0x77889C: "e80300aa002442f9018901f9600000b4210c40b936750214",
            # 全库唯一那条 `bl 0x77889C`（指令在 0x1604644）；目的由脚本按 imm26 自己算，
            # 返回地址 = 0x1604648 = partner_select_record_lr。
            0x1604644: "96d0c597",
            # ── round33 新钉：选人页「格子被点下去」那条回调（partner_cell_tap）────────
            # 头 24 字节 = `sub sp,sp,#0x70` / `stp x29,x30,[sp,#0x40]` / `stp x22,x21,[sp,#0x50]`
            # / `stp x20,x19,[sp,#0x60]` / `add x29,sp,#0x40` / `mrs x21,TPIDR_EL0`：
            # 全是整寄存器、**没有 SIMD 预索引写**（真机崩过的那两种序言不是这一种）⇒ 蹦床
            # 能安全搬。这一处只挂**只读探针**（缺陷 a：claude 点了没反应，要分清"引擎没把
            # 这一格派发出来"和"派发了但没改成选中"）。
            0x81C0D8: "ffc301d1fd7b04a9f65705a9f44f06a9fd03019155d03bd5",
            # 探针解引用的那两格的**指令本身**：`ldr x19,[x0,#0x8]`（页面宿主）+
            # `ldr x20,[x1]`（这一格对应的 Character*）⇒ "x1 是指向格子的指针"不是猜的。
            0x81C108: "130440f9340040f9",
            # `ldr w8,[x20,#0xc]` + `cmp w8,#0x48` + `b.eq`：这一格的 id 就在 +0xc（探针按
            # 同一偏移读）。那一条比较拿的是 **72** 这一号（不是我们的 100..106），命中就走
            # 一条特殊调用（`0x9e8860` / `0x1248d98`）；探针只把 id 抄出来，不参与这条判定。
            0x81C124: "880e40b91f21017180000054",
            # `cmp w10,w11` + `b.ne`：w11 来自 `ldr x11,[x19,#0x310]` + `ldr w11,[x11,#0xc]`
            # ⇒ 引擎自己那格"当前选中"就是 `[x19+0x310]+0xc`（探针的第二行读它）；而这一条
            # `b.ne 0x81c1cc` 之后，不同 id 那条臂一直到 `bl 0x16045fc` 都不再看解锁向量
            # （那次查找的结论 `x8 ?= x9` 只在同 id 分支 `0x81c1a8` 被消费）。
            0x81C1A0: "5f010b6b41010054",
            # ── round35 新钉：详情面板「技能描述」只读探针（partner_detail_panel）──────
            # 入口 0x1171F04 的头 24 字节 = `sub sp,sp,#0xe0` / `stp x29,x30,[sp,#0x90]` /
            # `str x25,[sp,#0xa0]` / `stp x24,x23,[sp,#0xb0]` / `stp x22,x21,[sp,#0xc0]` /
            # `stp x20,x19,[sp,#0xd0]`：全是整寄存器、**没有 SIMD 预索引写** ⇒ 蹦床能安全搬。
            # 装钩子之前逐条核这 6 条（PartnerGate.cpp 的 kPanelSignature）。
            0x1171F04: "ff8303d1fd7b09a9f95300f9f85f0ba9f6570ca9f44f0da9",
            # 探针要复用的第一次取数：`ldr w9,[x0,#0x10]`（这一行缓存的那一号）+
            # `ldp x19,x8,[x0]`（x8 = `[row+8]` = 引擎给这一行挑到的**记录**）+ `cmp w9,w1`。
            0x1171F34: "091040b9132040a93f01016b",
            # `ldr w9,[x8,#0xc4]` + `cmp w9,w24` + `b.ne 0x11725c4`（那是函数自己的 epilogue，
            # 对不上就直接返回）⇒ 记录的号在 +0xc4，探针照同一偏移读。
            0x1171F44: "09c540b93f01186bc1330054",
            # `ldr x22,[x8,#0xd0]`：技能文本唯一的活输入 = 记录 +0xd0 那颗**能力对象**；
            # 紧跟 `ldr x8,[x9,#0x210]` 是面板那套 setString 的槽位（证明 x9 还是同一个对象）。
            0x1171F6C: "166940f9280941f9",
            # `cbz x22 → 0x1172210` + `ldr x8,[x22]`：**能力对象为空就整段跳过产文本**那一条。
            0x117212C: "360700b4c80240f9",
            # 0x1172210 = `sturh wzr,[x29,#-0x20]`（把 std::string 的头两字节写成 0 ⇒ **空串**）
            # + `b 0x1172264`（`sub x1,x29,#0x20` / `mov x0,x20` / `bl 0x16f6e90` = 把这串交给
            # 面板节点）⇒「+0xd0 空 ⇒ 技能描述那一格空白」是引擎自己的形状，不是我们的显示
            # 链没生效。探针的判据就建在这两条上：这一对字节变了，得重算机制。
            0x1172210: "bf031e7814000014",
            # ── round36 新钉：技能「文案分派器」只读探针（partner_skill_text）───────────
            # 入口 0x13E0C04 的头 16 字节 = `stp x29,x30,[sp,#-0x30]!` / `stp x22,x21,[sp,#0x10]`
            # / `stp x20,x19,[sp,#0x20]` / `mov x29,sp`。第 1 条确实是预索引，但它只动 sp 和
            # 自己存进去的那两个 x29/x30（真机崩过的是 **SIMD** 预索引那一种）⇒ 蹦床能安全搬。
            0x13E0C04: "fd7bbda9f65701a9f44f02a9fd030091",
            # `mov w21,w1` + `mov x20,x0`：入口第一件事就是把**标志**与**那串 skill_id** 各留一份
            # ⇒ 探针签名 `std::string f(const std::string&, int)` 里那两个参数就是它俩（x0、w1）。
            0x13E0C1C: "f503012af40300aa",
            # `mov x19,x8` + `cbnz x12,...`：x8 = 隐藏返回缓冲（下面 `0x13e0d6c` 直接往它写空串），
            # x12 = 刚算出的字符串长度 ⇒ 这一处是 sret-by-value，钩子必须按"返回 std::string"挂。
            0x13E0C30: "f30308aaac0100b5",
            # `cbz w0, 0x13e0d6c`：与空串字面量比中了就直接写空返回。
            0x13E0C54: "c0080034",
            # `cmp w21,#0` + `orr w8,w0,w21` + `cset w22,eq` ⇒ compare 命中**还不够**，
            # flag 必须为 0 才走产出文案那条臂（探针因此把 flag 一起记下来）。
            0x13E0C94: "bf0200710800152af6179f1a",
            # `strh wzr,[x19]` = 把返回缓冲的头两字节写成 0 ⇒ **空串**。
            0x13E0D6C: "7f020079",
            # `mov x0,x19`（`0x13e1e34`）= 交回空缓冲那一条尾路径。
            0x13E1E34: "e00313aa",
            # 空串臂比的那颗字面量 `0x57fcbb` = **空串**，那一格上面已经钉过（`0x57FCBB: "00"`，
            # 显示名那张分派表的"越界"臂也 assign 同一颗）⇒「名册 `skill.id` 留空 ⇒ 技能描述
            # 那一格空白」是引擎自己的形状，不是我们改坏的。
            # ── round37 新钉：技能描述那一格的**覆盖**（partner_desc_ui）────────────────
            # 入口 0xB67398 的头 24 字节 = `sub sp,sp,#0x1a0` / `str d10,[sp,#0x120]` /
            # `stp d9,d8,[sp,#0x130]` / `stp x29,x30,[sp,#0x140]` / `stp x28,x27,[sp,#0x150]` /
            # `stp x26,x25,[sp,#0x160]`：整寄存器 + SIMD **非预索引**保存 ⇒ 蹦床能安全重定位
            # （真机崩过的是 `stp q..,[sp,#..]!` 那一种）。装钩子前逐条核头 4 条
            # （PartnerGate.cpp 的 kSkillDescSignature）。
            0xB67398: "ff8306d1ea9300fde923136dfd7b14a9fc6f15a9fa6716a9",
            # `ldr x8,[x20,#0x28]` + `mov x19,x0`：入口把 **x0 存进 x19** ⇒ 覆盖里那三格
            # （+0x310 / +0xd0 / +0x508）走的都是取证时看到的同一个对象，钩子的 `void *ui` 就是 x0。
            0xB673C4: "881640f9f30300aa",
            # `ldr x8,[x19,#0x310]` + `ldr w8,[x8,#0xc]`：当前选中记录在 +0x310、它的 id 在 +0xc
            # ⇒ 覆盖的"这一号是谁"就取这两格（与格子探针 0x81c198 那两条同一个形状）。
            0xB673E0: "688a41f9080d40b9",
            # `cbz x24,#0xb6787c`：能力对象为空 ⇒ **直接走短横臂**（这就是"我们的号没有描述"
            # 在屏幕上的那一种形状）。
            0xB67730: "780a00b429f34139",
            # `ldr x8,[x19,#0x310]` + `ldr w9,[sp,#0x74]` + `ldr x24,[x8,#0xd0]`：能力对象 =
            # 记录 +0xd0（覆盖那一行顺手抄它，用来分清"短横"与"空白"两种成因）。
            0xB676D4: "688a41f9e97740b9186940f9",
            # `ldr x20,[x19,#0x508]` ⇒ 那一格是 +0x508（覆盖写的就是它）。
            0xB676E4: "748642f9",
            # 短横臂整条：`ldr x0,[x19,#0x508]` / `mov w8,#0x2d02` / `sturh w8,[x29,#-0x60]` /
            # `sturb wzr,[x29,#-0x5e]`（栈上当场造一个 SSO 串：tag=0x02 ⇒ 长度 1，数据 0x2d = `-`）/
            # `sub x1,x29,#0x60` / `bl 0x16f6e90` ⇒ **屏幕上那一横是引擎自己写的**，
            # 而它写的入口就是 `0x16F6E90`（`UiTextSetString` 包的那条非虚函数）——
            # 覆盖用同一个节点、同一个入口，所以不需要任何新偏移。
            0xB6787C: "608642f948a08552a8031a78bf231a38a18301d1803d2e94",
            # 问文案臂：`ldr x8,[x24]` / `ldr x26,[x19,#0x508]` / `mov x0,x24` /
            # `ldr x9,[x8,#0x50]` / `sub x8,x29,#0x60`（隐藏返回缓冲）/ `blr x9`
            # ⇒ 能力对象虚槽 `+0x50`（= `0x145ecd4` → 分派器 `0x13E0C04`），结果仍交给同一个节点。
            0xB678AC: "080340f97a8642f9e00318aa092940f9a88301d120013fd6",
            # 那条臂的收尾：`sub x1,x29,#0x60` / `mov x0,x26` / `bl 0x16f6e90` ⇒ 官方那批的句子
            # 也是从 `0x16F6E90` 进的这一格（我们只在这一号在自己表里有句子时才动它）。
            0xB678C4: "a18301d1e0031aaa713d2e94",
            # ── round26 新钉：自制技能（风暴流血 + 下限升高）────────────────────
            # 唯一那处 inline hook 的目标 `LifeBarState::init` 的头 16 字节。这四条就是
            # `cfg::ability::kLifeBarInitSignatureWords`：`sub sp,sp,#0xc0` / `str d8,[sp,#0x80]`
            # / `stp x29,x30,[sp,#0x88]` / `str x23,[sp,#0x98]` —— 序言里**没有 SIMD 预索引写**
            # （那种真机崩过两次，见 GameProfile.hpp 的 scene_frame 注释），所以蹦床能重定位。
            0x970574: "ff0303d1e84300fdfdfb08a9f74f00f9",
            # 同一函数里写字段的这 20 字节 = 我们整套偏移表的**依据本身**：
            #   `str x1,[x0,#0xa8]` ⇒ 血上的反向 host 指针在 +0xa8；
            #   `stp w4,w2,[x0,#0x9c]` ⇒ kind 落在 +0xa0（w2），所以钩子改 w2 就是改 kind；
            #   `str x3,[x0,#0xc8]` ⇒ 全库唯一写"能力指针"这一格的指令（钩子换 x3 就够）；
            #   `strb w10,[x0,#0x88]` / `str w9,[x0,#0xb0]` ⇒ +0xb0 那一格来自**栈参数**。
            0x9705B4: "015400f904881329036400f90a20023909b000b9",
            # 引擎 kind-6 那条臂的入口：`ldr w9,[x19,#0xa0]` + `cmp w9,#6` + `b.ne 0x196c990`
            # ⇒ 血条自己那一格 +0xa0 决定走不走流血；不改这格就什么都不会发生。
            0x196C884: "69a240b93f19007121080054685640f9",
            # `str s1,[x19,#0x10]`：kind 6 的**当前血每帧由池子重算**（s1 = 夹好的值）。
            # 这一条是"止血必须写 +0x30，写 +0x10 只活一帧"的全部理由 —— 它变了就得重算机制。
            0x196C978: "611200bd0020211e",
            # 同一臂里的 `str s0,[x19,#0x30]`：下限把 cur 顶上去时引擎自己回注值池，
            # 所以我们的封顶要跟着进度走，不能拿开局那一格 +0x30 当死上限。
            0x196C958: "603200bd",
            # 涓流那一臂的头 16 字节：`ldr s0,[x19,#0x44]` + `fcmp #0.0` + `b.le` ⇒ +0x44
            # 就是"这一帧允许回多少"的预算格；紧跟的 `mov x8,#0x404e000000000000` 是
            # **double 60.0**（`kStormTrickleRate`），乘的是 s8 = 这一帧新处理的音符数/1000
            # （`0x196c6f0 fdiv s8,s0,#1000.0`）⇒ 每 1000 音符才流满 60 点，再受 +0x44 封顶。
            0x196C990: "604640bd0820201e4d030054c809e8d2",
            # 死亡判定的**会话侧闸门**：`ldr w8,[x19,#0x144]` + `cmp w8,#0xb` + `b.hi`，之后
            # `mov w9,#1; lsl w9,w9,w8; mov w10,#0xbc4; tst` ⇒ 引擎跑不跑那条比较，只看会话
            # 那一格 kind（`kSession_kind_i32_off`）在不在掩码 `0xbc4` 里 —— 这就是我们必须
            # 把 host+0x144 也换成 6 的原因（`SessionKindRaisesFail`）。
            0x198C6F4: "684641b91f2d0071a813005429008052",
            # 比较本体：`ldr s0,[x10,#0x10]`（当前血）+ `ldr s1,[x10,#0x40]`（阈值）+
            # `fcmp` + `b.hi` 活着 ⇒ "下限逐渐变高"要生效就得写 +0x40，结束流程由引擎自己发起。
            0x198C728: "401140bd414140bd0020211e88f8ff54",
            # 官方 kind-9（宿命光）那条下限曲线写的就是 +0x40（`str s0,[x19,#0x40]`）
            # ⇒ 我们照它的形状（`70p²+70p`）算，写的是同一格。
            0x1453B74: "604200bd",
            # 每次写 HP 的开头取能力对象：`ldr x0,[x19,#0xc8]` + `cbz x0,…` ⇒ 空指针有短路，
            # 我们那颗静态 blob 挂在这一格是安全的（0x1453a90 = kind-9 那条路，下面那条是漏键路）。
            0x1453A90: "606640f9000500b4",
            # 漏键/掉血那条路同样从 +0xc8 取能力对象（`ldr x0,[x19,#0xc8]` + `fmov s8,s0`）。
            0x18320D4: "606640f90840201e",
            # 追加伤害的 vcall 现场：`mov w2,w20`（事件号）+ `blr x8` ⇒ 槽 +0x88 的
            # 第三个参数确实是事件类型（`kAmountEvent_trickle` 就是从这里读到的 3）。
            0xBA8450: "e203142a00013fd6",
            # 风暴播种那段的头 12 字节：`[x0,#0xa8]`（host）→ `[x8,#0x60]`（模型）→
            # `ldr w9,[x8,#0xb8]`（总音符数）⇒ `kModel_total_notes_i32_off` 的来源。
            0xBF69D4: "085440f9083140f909b940b9",
            # ── round27 新钉：自制血条的**第二种形状**（困难条，角色 101，#142）──────
            # 官方 `gauge_hard` 那条装配臂的头 16 字节。它后面紧跟的 `0x908570..0x90858c` 把
            # `w1=1、w2..w6=0` 递进 `bl 0x176dbe8`：那颗 helper 里 `0x176dc18 mov w0,#0xa0` +
            # `0x176dc3c bl _Znwm` = 造一颗**基类** 160 字节的 `CharacterAbility`，四个开关字节里
            # 只有一个是 1（落法见下面 `0x188d7cc`）⇒ 困难条 = 「基类对象 + 一颗开关字节」，
            # kind 由下面那条 getter 从那颗字节推出来。**我们只要塞 kind 2，不调这条臂。**
            0x908560: "e0033291e10313aa1aa94494e0033291",
            # 同一函数里的 `mov w0,#0xa0`：同一条路上 `0x176dc3c bl _Znwm`（operator new）拿的
            # 就是这颗 ⇒ 基类能力对象 160 字节 = 我们 blob 的形状依据。
            0x176dc18: "001480520840201ef403062af503052a",
            # `CharacterAbility` 构造函数的落字节段（`0x188d7a4` 起 `mov x21,x0`=this）：
            # `strb w22,[x21,#0xc]` / `#0xd` / `#0x3b` / `#0xe`，四个值都是 `and w?,w?,#1`
            # ⇒ kind 不是谁直接写的，是**四个开关字节**；下面那条 getter 把它们翻成 1/2/5。
            0x188d7cc: "b6320039b7360039b8ee0039b93a0039",
            # 基类 kind getter：`ldrb w8,[x0,#0xd]` + `cbz 0x19de9c8` + `mov w0,#1` + `ret`，
            # 为 0 才落到 `0x19de9c8 ldrb w8,[x0,#0xc]` + `mov w0,#2`
            # ⇒ `+0xd→1 / +0xc→2 / +0xe→5` 这一张表就是我们敢用 2 代表困难条的理由。
            0x19de9b8: "083440396800003420008052c0035fd6",
            # 每键结果处理 `0xba83b0` 的**总闸**：`ldrb w8,[x0,#0xc]` + `cbz 0xba83e8` ⇒ 血条
            # 那一格非零就**整个函数直接 ret**，按键根本不进 `+0x8c`/`+0x88` 那条链。困难条的
            # FAR 扣回血（#142）正挂在那条链上 ⇒ 真机若看不见 `+0x88` 被调的日志，第一解释是
            # 这一格非零（而不是"钩子没装"）；`LogObservedBar` 把这一格与 `+0x88` 一起抄回来。
            0xba83c8: "08304039e8000034",
            # 过了总闸之后的取数头：`ldr s8,[x0,#0x8c]`（每键量，x0 就是血条）+ 保存事件号 +
            # `movi d9,#0`（扣量先清零）⇒ 我们 `+0x88` 的返回值是**加在这一格上**的，不是替代它。
            0xba83e8: "088c40bdf403022af30300aa09e4002f",
            # 事件号分派链的尾巴：`cmp w20,#1` + `b.ne 0xba8528` + `ldr w8,[x19,#0xa0]` +
            # `cmp w8,#0xc` ⇒ 只有 FAR(1) 往下走，往下比的是**血条自己的 kind**（`+0xa0`，
            # 就是钩子改 `w2` 落进去的那格）。上游 `0xba83f8..0xba8400` 是 `cbz w2`/`cmp w20,#2`
            # ⇒ 0/1/2/3 各一条路（0=PURE 1=FAR 2=LOST 3=每 tick 涓流）。
            0xba8404: "9f0600710109005468a240b91f310071",
            # 引擎自己那条「FAR 不给血」：`ldr w8,[x19,#0xa0]` + `cmp w8,#0xc` + `b.ne` +
            # `movi d8,#0` ⇒ kind 12 把每键加量整颗归零。101 的 FAR 效果抄的是这个**语义**
            # （我们从 `+0x88` 返回 `-amount`，让 `0xba8460` 那次加回净 0 —— 不动引擎一条指令）。
            0xba840c: "68a240b91f310071e100005408e4002f",
            # `fadd s8,s8,s0`：把**返回值原样累加**进每键量；随后 `ldr x8,[x0]` +
            # `ldr x8,[x8,#0x98]` + `blr x8` = 槽 +0x98 的第二次调用（我们 blob 那一格也必须有）
            # 。这一条不成立，「返回 -amount」就没意义。
            0xba8460: "0829201e080040f9084d40f900013fd6",
            # LOST（掉键）臂的头 16 字节：`ldr x22,[x19,#0xc8]`（能力对象）+
            # `ldrb w23,[x19,#0x88]`（装配那段 `strb w10,[x0,#0x88]` 写的字节旗标）+
            # `fmov s0,#0.5` + `mov x21,x1` ⇒ LOST 的扣量由这一臂自己算（先 `s8*0.5`，再乘
            # 槽 `+0xa8` 的因子，基类恒 1.0）⇒ 困难变体为什么**不写**额外掉血：写就是重复扣。
            0xba84e0: "766640f97722423900102c1ef50301aa",
            # 回血/掉血分别落在哪一侧：`ldp s2,s3,[x19,#0x10]` + `mov w8,#0x42c80000`（=100.0f）
            # + `fmov s4,w8` + `fadd s2,s2,s0`（s0=加量）+ 紧跟 `fsub s2,s2,s1`（s1=扣量）
            # ⇒ 加量若是负的就在这一格往下掏血。这是 `far_heal_cut` 上限钉 1.0 的完整理由：
            # 1.0 ⇒ 净 0（不回血），>1.0 ⇒ 变成额外掉血（档案没要这一条）。
            0x1453a44: "620e422d0859a8520401271e4228201e",
            # 事件号的上游：`cmp w22,#2` + `b.eq 0x9d5590` + `cmp w22,#1` + `b.eq 0x9d5580`
            # ⇒ 同一个数分派三个计数器（`+0x20` 只 ==0 加、`+0x24` 在 0/1 加、`+0x28` 只 ==2 加）
            # = PURE / PURE+FAR 合计算命中 / LOST 单独计 ⇒ **0=PURE、1=FAR、2=LOST** 定死。
            0x9d5560: "df0a007160010054df060071a0000054",
            # ── round42 新钉：语言锁收尾要调的「换当前选中」记录点（partner_set_current）──
            # `mov x8,x0` / `ldr x0,[x0,#0x448]` / `str x1,[x8,#0x310]` / `cbz x0,0x7788b4` /
            # `ldr w1,[x1,#0xc]` / `b 0x815d88` ⇒ 这 6 条同时钉死「x1 会被写进 +0x310」与
            # 「w1 取的是 [x1+0xc]」，是 `MaybeKickLanguageLockedSelection` 敢调它的全部依据。
            # 它是**尾跳**进通知函数的，不建栈帧、不改 x30。
            0x77889C: "e80300aa002442f9018901f9600000b4210c40b936750214",
            # ── round42 新钉：彩蛋弹窗要调的「引擎自己的对话框」那一族 ──────────────
            # `0x11ED300`（285 个调用方）：头 8 条是 `sub sp,sp,#0x140` 之后连续 6 条 stp
            # + `add x29`；第 11/12 条 `mov x20,x5` / `mov x21,x4` 钉死实参顺序（cb1=x4、cb2=x5）。
            0x11ED300: "ff0305d1fd7b0ea9fc6f0fa9fa6710a9f85f11a9f65712a9f44f13a9fd830391",
            # `0xD2B370` = `Director::getInstance()`（77 个「造完就显示」的调用方都这么拿）。
            0xD2B370: "fd7bbea9f44f01a9fd030091d47400b0",
            # 回调虚表 `+0x18`（原地克隆）：`adrp x8,0x1a92000` / `add x8,x8,#0x2b0` /
            # `str x8,[x1]` / `ret` ⇒ 全身只写 out 的第一个字。
            0xCDE3A0: "a86d009008c10a91280000f9c0035fd6",
            # 回调虚表 `+0x30`（调用槽）：`ldr x0,[x1]` + `b 0xFCA890`（imm26=0x3dff1 ⇒
            # 0xed28cc + 0xf7fc4 = 0xfca890 = 关掉这个对话框）。这是「确定」按钮的全部行为。
            0xED28C8: "200040f9f1df0314",
            # 回调虚表 `+0x00`（析构）：一条 `ret`。
            0x1432B7C: "c0035fd6",
            # ── round42 新钉：给自定义角色挂引擎技能对象的那个入口 `0x1314030` ──────
            # 全库只有 2 个调用方（`0xFED908` / `0xFED98C`），都在解析函数 `0xFEC678` 里，
            # 两处的 x0 都是同一个 `x19 = [sp,#0x68]`（= 按 id 在 `holder+0x18` 记录数组里
            # 找到的那一条，找不到就是 `holder+0x68` 那颗哨兵）。
            0x1314030: "ff0301d1fd7b02a9f44f03a9fd83009154d03bd5881640f9f30300aae0030091",
            # `+0x24`：`bl 0x1A329D0` = `std::string` 拷贝构造 ⇒ x1 必须是 std::string 引用。
            0x1314054: "5f7a1c94",
            # `+0x2c`：`bl 0x908268` = 按字符串键取技能对象的工厂。
            0x131405C: "83d0d797",
            # `+0x34`：`str x0,[x19,#0xd0]` ⇒ 技能对象落在记录 +0xd0，**无条件写、不释放旧的**。
            0x1314064: "606a00f9",
        },
        # 自制技能那三个"运行时才有值"的偏移：文件里那 8 字节是 0，值来自 `.rela.dyn`，
        # 所以这里钉的是**重定位条目**（r_offset → addend），脚本自己走表去比：
        #   GOT 0x1B59B00 → 0x1AB2448 = `character_ability_typeinfo`（血条层那两次
        #     `__dynamic_cast` 取的就是 `[GOT 0x1b59b00]` 这颗）；
        #   `_ZTV16LifeBarState+0x10` → 0xAB0370（那一格是析构本体，从不碰 +0xc8）
        #     ⇒ `lifebar_state_vptr = 0x1B0B4E8`；
        #   `_ZTV16CharacterAbility+0x10` → 0xD0CE28（基类析构：会 free +0x88/+0x70/+0x58）
        #     ⇒ `ability_base_vptr = 0x1AFF508`，也是我们 D0/D1 槽必须置空的原因。
        "relative_relocations": {
            0x1B59B00: 0x1AB2448,
            0x1B0B4E8: 0xAB0370,
            0x1AFF508: 0xD0CE28,
            # ── round42：彩蛋弹窗复用的那张回调虚表 `0x1A922B0`（`.data.rel.ro`）──
            # 这三格是「确定」按钮那条路全部依赖的东西：
            #   +0x00 → 析构（一条 ret）      +0x18 → 原地克隆      +0x30 → 调用槽（关对话框）
            # 少一格对不上 ⇒ `InstallRegionDialogCheck` 不记地址 ⇒ 彩蛋不弹（选中照旧被切走）。
            0x1A922B0: 0x1432B7C,
            0x1A922C8: 0xCDE3A0,
            0x1A922E0: 0xED28C8,
        },
        # 那颗 typeinfo 自己的第一格是 `__si_class_type_info` 的 vtable（GLOB_DAT）
        # ⇒ 证明 0x1AB2448 确实是"带一个基类"的 type_info 对象，不是碰巧的数。
        "typeinfo_vtable_symbol": (0x1AB2448, "_ZTVN10__cxxabiv120__si_class_type_infoE"),
        # 那条 `bl` 的目的地址不靠注释里的等式：由脚本按 ARM64 编码自己算一遍再比。
        # `0x9D55C0 → 0xBA83B0` = 每键结果处理那条调用（困难条的 FAR 扣回血就挂在这条链的
        # 槽 `+0x88` 上，#142）；这条一旦改指向，`AdjustAmount` 就再也收不到事件号。
        "bl_targets": {0xE1A0E8: 0x19EEFC8, 0xB0839C: 0x151E638, 0x1604644: 0x77889C,
                       0x9D55C0: 0xBA83B0,
                       # 选人页点格子那条回调的落点 = `0x16045FC`（也正是上面那条
                       # `bl 0x77889C` 的宿主函数入口）⇒ "点一格"与"选中变了"是同一条链。
                       0x81C1F4: 0x16045FC},
        "patches": {
            0xF2170C: 0x11019148,
            0xF217C4: 0x11019148,
            0xF21814: 0x11032148,
        },
    },
    "7.0.1c": {
        "so": ROOT.parent / "7.0.1c" / "libcocos2dcpp.so",
        "sha256": "426ce11edb840514acf0056d9ba48b597cf30f796298461b16c4e4e113e8742d",
        "expected": {
            0xFFC84C: "e80f19fcfd7b01a9fc6f02a9fa6703a9",
            0x15D28B0: "ff4306d1ea8b00fde923126dfd7b13a9",
            0x140CFF4: "ff8302d1fd7b04a9fb2b00f9fa6706a9",
            0x11306E0: "ff0302d1fd7b04a9f85f05a9f65706a9",
            0xAC4794: "ff8302d1e81b00fdfd7b04a9fc6f05a9",
            0x8372E0: "ffc301d1e81b00fdfd7b04a9f65705a9",
            0x19AE168: "ff0302d1e81b00fdfd7b04a9f85f05a9",
            0x886444: "ffc300d1fd7b01a9f44f02a9fd430091",
            0x10FC860: "ff8301d1fd7b02a9f71b00f9f65704a9",
            0x1A09024: "ff0304d1fd7b0fa9fdc30391a20f39a9",
            # Songlist data loader: AAssetManager_open BL at 0xE22204, whose
            # return address is the exact caller 0xE22208.
            0xE22204: "5f483094f40300aae00700b4e00314aa",
            0x18AEFBC: "ff8303d1fd7b08a9fc6f09a9fa670aa9",
            0x1638058: "ff8301d1fd7b02a9f85f03a9f65704a9",
            0x11A0070: "ffc301d1fd7b04a9f65705a9f44f06a9",
            0x19A7194: "fd7bbda9f65701a9f44f02a9fd030091",
            0x18233EC: "fd7bbaa9fc6f01a9fa6702a9f85f03a9",
            0x1937B3C: "ff8303d1fd7b0ba9f6570ca9f44f0da9",
            0xE4B5F8: "fd7bbea9f30b00f9fd030091f30300aa",
            # Scenecontrol getter keeps the 7.0.0c layout at play context +0x110.
            0x11A57A8: "00404439c0035fd6",
        },
        "patches": {
            0xFFCD34: 0x11019148,
            0xFFCDEC: 0x11019148,
            0xFFCE3C: 0x11032148,
            0x17BC004: 0x540013A1,
            0x17BC020: 0x350012C0,
        },
    },
    "7.0.255c": {
        "so": ROOT.parent / "7.0.255c" / "libcocos2dcpp.so",
        "sha256": "72e42cb4925655ecfef98bf2dbf92a5ac05145eb005a531c96c11b927a46e6dc",
        "expected": {
            0x127D830: "e80f19fcfd7b01a9fc6f02a9fa6703a9",
            0x14B7010: "ff4306d1ea8b00fde923126dfd7b13a9",
            0xB4DB58: "ff8302d1fd7b04a9fb2b00f9fa6706a9",
            0xE19784: "ff0302d1fd7b04a9f85f05a9f65706a9",
            # 7.0.255c rewrote ShowJudgementEffectAtNote (0x598 -> 0xAC8 bytes,
            # new prologue); identity is confirmed via the hit_pure/hit_far/
            # hit_lost + EARLY/LATE strings and both NoteEffect callers.
            0xEED33C: "ff4306d1ef3b0f6ded33106deb2b116d",
            0x12E3B28: "ffc301d1e81b00fdfd7b04a9f65705a9",
            0x13511A0: "ff0302d1e81b00fdfd7b04a9f85f05a9",
            0x16DA304: "ffc300d1fd7b01a9f44f02a9fd430091",
            0x13D6630: "ff8301d1fd7b02a9f71b00f9f65704a9",
            0xD2F7D8: "ff0304d1fd7b0fa9fdc30391a20f39a9",
            # Songlist data loader: AAssetManager_open BL at 0xD2787C, whose
            # return address is the exact caller 0xD27880.
            0xD2787C: "31d33494f40300aae00700b4e00314aa",
            0x126F07C: "ff8303d1fd7b08a9fc6f09a9fa670aa9",
            0x150560C: "ff8301d1fd7b02a9f85f03a9f65704a9",
            0x115DE64: "ffc301d1fd7b04a9f65705a9f44f06a9",
            0x13360A4: "fd7bbda9f65701a9f44f02a9fd030091",
            0xD2A368: "fd7bbaa9fc6f01a9fa6702a9f85f03a9",
            0x903168: "ff8303d1fd7b0ba9f6570ca9f44f0da9",
            0x19E8F54: "fd7bbea9f30b00f9fd030091f30300aa",
            # Scenecontrol getter keeps the 7.0.0c layout at play context +0x110.
            0x17B0140: "00404439c0035fd6",
        },
        "patches": {
            0x127DD18: 0x11019148,
            0x127DDD0: 0x11019148,
            0x127DE20: 0x11032148,
            0x13DB3FC: 0x540013A1,
            0x13DB418: 0x350012C0,
        },
    },
    "7.0.260c": {
        "so": ROOT.parent / "7.0.260c" / "libcocos2dcpp.so",
        "sha256": "09fad9e3299acf9b68613b8418c6dcc1bd7f200e42945198f369bbf491e9ad34",
        "expected": {
            0x188BA60: "e80f19fcfd7b01a9fc6f02a9fa6703a9",
            0x10AC6C4: "ff4306d1ea8b00fde923126dfd7b13a9",
            0x156EBA8: "ff8302d1fd7b04a9fb2b00f9fa6706a9",
            0x1727198: "ff0302d1fd7b04a9f85f05a9f65706a9",
            0xF63130: "ff4306d1ef3b0f6ded33106deb2b116d",
            0x16F2CB4: "ffc301d1e81b00fdfd7b04a9f65705a9",
            0x9A1B4C: "ff0302d1e81b00fdfd7b04a9f85f05a9",
            0x1424BB0: "ffc300d1fd7b01a9f44f02a9fd430091",
            0xEA1BB4: "ff8301d1fd7b02a9f71b00f9f65704a9",
            0xE1D294: "ff0304d1fd7b0fa9fdc30391a20f39a9",
            # Songlist data loader: AAssetManager_open BL at 0x165A200, whose
            # return address is the exact caller 0x165A204.
            0x165A200: "b4201094f40300aae00700b4e00314aa",
            0xB233C4: "ff8303d1fd7b08a9fc6f09a9fa670aa9",
            0x1994504: "ff8301d1fd7b02a9f85f03a9f65704a9",
            0x8DB778: "ffc301d1fd7b04a9f65705a9f44f06a9",
            0x1A45494: "fd7bbda9f65701a9f44f02a9fd030091",
            0x19282C4: "fd7bbaa9fc6f01a9fa6702a9f85f03a9",
            0x1520354: "ff8303d1fd7b0ba9f6570ca9f44f0da9",
            0x8C606C: "fd7bbea9f30b00f9fd030091f30300aa",
            # Scenecontrol getter keeps the 7.0.0c layout at play context +0x110.
            0x83DDAC: "00404439c0035fd6",
        },
        "patches": {
            0x188BF48: 0x11019148,
            0x188C000: 0x11019148,
            0x188C050: 0x11032148,
            0x17BB2EC: 0x540013A1,
            0x17BB308: 0x350012C0,
        },
    },
}


def elf_section_table(elf: bytes):
    """Return (section_headers, section_name) for ELF64 LE files.

    Header tuple is the raw Elf64_Shdr order: name, type, flags, addr, offset, size,
    link, info, addralign, entsize -- so ``header[4]`` is sh_offset and ``header[5]``
    is sh_size, which is what every caller below indexes with.
    """
    assert elf[:4] == b"\x7fELF" and elf[4] == 2 and elf[5] == 1, "expected ELF64 little-endian"
    section_header_offset = struct.unpack_from("<Q", elf, 0x28)[0]
    section_header_size = struct.unpack_from("<H", elf, 0x3A)[0]
    section_count = struct.unpack_from("<H", elf, 0x3C)[0]
    section_name_index = struct.unpack_from("<H", elf, 0x3E)[0]
    section_headers = [
        struct.unpack_from("<IIQQQQIIQQ", elf, section_header_offset + index * section_header_size)
        for index in range(section_count)
    ]
    name_header = section_headers[section_name_index]
    section_names = elf[name_header[4] : name_header[4] + name_header[5]]

    def section_name(header: tuple[int, ...]) -> bytes:
        start = header[0]
        return section_names[start : section_names.find(b"\0", start)]

    return section_headers, section_name


def elf_dynamic_symbols(elf: bytes) -> dict[str, tuple[int, int, int]]:
    """Return dynsym name -> (value, size, binding/type) for ELF64 LE files."""
    section_headers, section_name = elf_section_table(elf)
    dynsym = next(header for header in section_headers if section_name(header) == b".dynsym")
    dynstr = next(header for header in section_headers if section_name(header) == b".dynstr")
    strings = elf[dynstr[4] : dynstr[4] + dynstr[5]]
    entry_size = dynsym[9] or 24
    symbols = {}
    for offset in range(dynsym[4], dynsym[4] + dynsym[5], entry_size):
        st_name, st_info, _st_other, st_shndx, st_value, st_size = struct.unpack_from(
            "<IBBHQQ", elf, offset
        )
        end = strings.find(b"\0", st_name)
        if st_name and end >= 0:
            symbols[strings[st_name:end].decode("utf-8")] = (st_value, st_size, st_info)
    return symbols


# AArch64 relocation types this checker cares about.
R_AARCH64_RELATIVE = 1027  # value = load_base + r_addend, no symbol involved
R_AARCH64_NAMED = (257, 1025)  # ABS64 / GLOB_DAT: value = symbol + r_addend


def elf_relocations(elf: bytes):
    """Return (relative, named) from ``.rela.dyn``.

    ``relative``: r_offset -> r_addend for R_AARCH64_RELATIVE entries.
    ``named``: r_offset -> (symbol name, r_addend) for ABS64/GLOB_DAT entries.

    Why the checker needs this at all: a handful of the offsets the custom ability
    feature uses are *runtime* values that only exist after the loader applies
    relocations (``.data.rel.ro`` is zero-filled in the file). Their static pin is
    therefore the relocation entry, not the bytes -- see "relative_relocations".
    """
    section_headers, section_name = elf_section_table(elf)
    rela = next(header for header in section_headers if section_name(header) == b".rela.dyn")
    dynsym = next(header for header in section_headers if section_name(header) == b".dynsym")
    dynstr = next(header for header in section_headers if section_name(header) == b".dynstr")
    strings = elf[dynstr[4] : dynstr[4] + dynstr[5]]
    symbol_at = {}
    entry_size = dynsym[9] or 24
    for index, offset in enumerate(
        range(dynsym[4], dynsym[4] + dynsym[5], entry_size)
    ):
        st_name = struct.unpack_from("<I", elf, offset)[0]
        end = strings.find(b"\0", st_name)
        symbol_at[index] = strings[st_name:end].decode("utf-8") if st_name and end >= 0 else ""
    relative = {}
    named = {}
    for offset in range(rela[4], rela[4] + rela[5], rela[9] or 24):
        r_offset, r_info, r_addend = struct.unpack_from("<QQq", elf, offset)
        kind = r_info & 0xFFFFFFFF
        if kind == R_AARCH64_RELATIVE:
            relative[r_offset] = r_addend
        elif kind in R_AARCH64_NAMED:
            named[r_offset] = (symbol_at.get(r_info >> 32, ""), r_addend)
    return relative, named


def verify_profile(version: str, spec: dict) -> None:
    so: pathlib.Path = spec["so"]
    data = so.read_bytes()
    actual_sha256 = hashlib.sha256(data).hexdigest()
    assert actual_sha256 == spec["sha256"], (version, actual_sha256, spec["sha256"])
    symbols = elf_dynamic_symbols(data)
    setter_symbol = symbols.get("Java_low_moe_AppActivity_setAppVersion")
    assert setter_symbol is not None, f"{version}: setAppVersion ELF dynamic symbol missing"
    assert setter_symbol[2] & 0x0F == 2 and setter_symbol[2] >> 4 == 1, setter_symbol
    assert setter_symbol[1] > 0, setter_symbol
    cxa_throw_symbol = symbols.get("__cxa_throw")
    assert cxa_throw_symbol is not None, f"{version}: __cxa_throw ELF dynamic symbol missing"
    assert cxa_throw_symbol[2] & 0x0F == 2 and cxa_throw_symbol[2] >> 4 == 1, cxa_throw_symbol
    assert cxa_throw_symbol[1] > 0, cxa_throw_symbol
    cxa_throw_signature = bytes.fromhex("3f2303d5fd7bbca9f70b00f9f65702a9")
    assert data[
        cxa_throw_symbol[0] : cxa_throw_symbol[0] + len(cxa_throw_signature)
    ] == cxa_throw_signature
    for offset, hex_bytes in spec["expected"].items():
        value = bytes.fromhex(hex_bytes)
        assert data[offset : offset + len(value)] == value, (version, hex(offset))
    for pc, want in spec.get("bl_targets", {}).items():
        word = int.from_bytes(data[pc : pc + 4], "little")
        assert word & 0xFC000000 == 0x94000000, (version, hex(pc), hex(word))
        imm = word & 0x03FFFFFF
        if imm & 0x02000000:
            imm -= 0x04000000
        assert pc + imm * 4 == want, (version, hex(pc), hex(want))
    for offset, instruction in spec["patches"].items():
        assert int.from_bytes(data[offset : offset + 4], "little") == instruction, (
            version,
            hex(offset),
        )

    relative, named = (None, None)
    for reloc_offset, want_addend in spec.get("relative_relocations", {}).items():
        if relative is None:
            relative, named = elf_relocations(data)
        got = relative.get(reloc_offset)
        assert got == want_addend, (version, hex(reloc_offset), got, want_addend)
    typeinfo_at, typeinfo_symbol = spec.get("typeinfo_vtable_symbol", (None, None))
    if typeinfo_at is not None:
        if named is None:
            relative, named = elf_relocations(data)
        got = named.get(typeinfo_at)
        assert got is not None and got[0] == typeinfo_symbol, (version, hex(typeinfo_at), got)

    print(f"[{version}] verified profile against {so.name} sha256={actual_sha256}")
    print(
        f"[{version}] verified setAppVersion dynsym "
        f"value=0x{setter_symbol[0]:x} size={setter_symbol[1]}"
    )
    print(
        f"[{version}] verified __cxa_throw dynsym "
        f"value=0x{cxa_throw_symbol[0]:x} size={cxa_throw_symbol[1]}"
    )
    for pc, want in spec.get("bl_targets", {}).items():
        print(f"[{version}] verified bl 0x{pc:x} 自己算出的目的=0x{want:x}")
    for reloc_offset, want_addend in spec.get("relative_relocations", {}).items():
        print(
            f"[{version}] verified .rela.dyn 0x{reloc_offset:x} -> "
            f"运行时值=base+0x{want_addend:x}（文件里那 8 字节是 0 ⇒ 钉的是重定位条目）"
        )
    if typeinfo_at is not None:
        print(
            f"[{version}] verified typeinfo 0x{typeinfo_at:x} 的第一格 = "
            f"{typeinfo_symbol}+{named[typeinfo_at][1]:#x}"
            "（⇒ 那颗确实是带一个基类的 type_info）"
        )


def main() -> None:
    parser = argparse.ArgumentParser(description="Verify pinned ArcHelper game profiles")
    parser.add_argument(
        "versions",
        nargs="*",
        choices=tuple(PROFILES),
        help="optional profile versions; omit to verify every available binary",
    )
    args = parser.parse_args()
    selected = args.versions or list(PROFILES)

    for version in selected:
        spec = PROFILES[version]
        if spec["so"].is_file():
            verify_profile(version, spec)
        else:
            print(f"[{version}] skipped, {spec['so'].name} not present")

    if args.versions and "6.16.2c" not in selected:
        return

    apk = ROOT / ".tmp" / "arcaea_6.16.2c_arc_helper_diag.apk"
    if apk.is_file():
        with zipfile.ZipFile(apk) as archive:
            provider = archive.read("lib/arm64-v8a/libfmodProvider.so")
        provider_sha256 = hashlib.sha256(provider).hexdigest()
        assert provider_sha256 == "1f3907b13d3ce3ef6b3d25a92edc971d5763d0b3220a9a99597424481d06a291"
        provider_symbols = elf_dynamic_symbols(provider)
        fmod_symbol = provider_symbols.get("_ZN24AudioProviderFMODAndroid7loadBGMEPKci")
        assert fmod_symbol is not None, "FMOD loadBGM ELF dynamic symbol missing"
        assert fmod_symbol[2] & 0x0F == 2 and fmod_symbol[2] >> 4 == 1, fmod_symbol
        assert fmod_symbol[1] > 0, fmod_symbol
        print(f"verified FMOD provider from {apk.name} sha256={provider_sha256}")
        print(f"verified FMOD loadBGM dynsym value=0x{fmod_symbol[0]:x} size={fmod_symbol[1]}")


if __name__ == "__main__":
    main()
