"""反汇编前侦察：在宿主 libcocos2dcpp.so 里定位"音符贴图/手型"相关字符串与 RTTI 符号。

目的：缩小 Ghidra 分析范围 —— 先确认要追的目标存在，再决定追哪条线。
输出：so 里出现的候选字符串 + 其文件偏移。
"""
import pathlib
import re
import struct
import sys

# 宿主 so 副本在临时目录（E: 掉过线）
CANDIDATES = [
    pathlib.Path(r"C:\Users\31053\AppData\Local\Temp\host_cocos.so"),
]

so_path = None
for c in CANDIDATES:
    if c.exists():
        so_path = c
        break
if so_path is None:
    raise SystemExit("找不到宿主 so")

data = so_path.read_bytes()
print("so =", so_path)
print("size =", len(data))
print("ELF magic =", data[:4].hex(), "machine = 0x%04x" % struct.unpack_from("<H", data, 18)[0])
print()

# 直接按字节找 ASCII 字符串（rodata 里就是明文）
NEEDLES = [
    # 贴图 / 模型资源名（APK 里见过的）
    b"note_light", b"note_conflict", b"note_colorless",
    b"note_mirai_light", b"note_mirai_conflict", b"note_sfx",
    b"note.png", b"note_dark.png", b"note_hold", b"note_hold_hi",
    b"track_light", b"track_black", b"track_colorless",
    b"tap_l", b"tap_d", b"sfx_l", b"sfx_d",
    b"particle/note", b"img/note",
    # RTTI 类型名（引擎里的物件类）
    b"LogicTapNote", b"LogicHoldNote", b"LogicArcNote", b"LogicNote",
    b"LogicFlickNote", b"LogicArctapNote",
    # 可能的渲染/染色相关
    b"setColor", b"setTexture", b"SpriteFrameCache", b"spriteFrameByName",
    b"light", b"conflict", b"colorless",
    # 手型/左右手（若有原生概念）
    b"hand", b"Hand", b"left", b"right",
]

print("=== 字符串命中 ===")
for n in NEEDLES:
    idxs = [m.start() for m in re.finditer(re.escape(n), data)]
    print("%-26s %d 处  %s" % (
        n.decode("ascii", "replace"), len(idxs),
        " ".join("0x%X" % i for i in idxs[:6])))

print()
print("=== RTTI 完整符号名（_ZTI / _ZTS）===")
for m in re.finditer(rb"_ZT[ISVE][0-9]+[A-Za-z0-9_]+", data):
    s = m.group().decode("ascii", "replace")
    if any(k in s for k in ("Note", "Arc", "Hold", "Tap", "Flick", "Scene", "Camera")):
        print("   0x%08X  %s" % (m.start(), s))
