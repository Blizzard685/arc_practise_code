"""打包后闸门：验**签好名的 APK 里面**那颗模块 .so 就是刚刚编出来的那颗。

round27 的教训：`arc_r27_a2f0ee78.apk` 里嵌的 `libarc_helper.so` 只有 4,189,752 字节
（只带 98 的 3 张立绘），而当时 `build/libs` 里那颗是 19 MB、带 24 张 ⇒ 七只新角色整个没进包，
而所有静态闸门（verify_profile / check_roster_merge / selftest）量的都是**磁盘上的 .so**，
一句话都证不了"包里有"。这一颗闸门就是补这一格。

用法：
    python tools/check_apk_payload.py <apk 路径>
退出码 0 = 全部对上；非 0 = 有不一致（逐条打印）。
"""
import hashlib
import re
import sys
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
MODULE_SO = REPO / "vendor/ArcHelperModule/build/libs/arm64-v8a/libarc_helper.so"
ENGINE_SO = REPO / "vendor/7.0.1f/libcocos2dcpp.so"
MANIFEST = REPO / "configs/custom_partners.json"
ENTRY_SO = "lib/arm64-v8a/libarc_helper.so"
ENTRY_ENGINE = "lib/arm64-v8a/libcocos2dcpp.so"


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def sha256_entry(zap, name):
    h = hashlib.sha256()
    size = 0
    with zap.open(name) as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
            size += len(chunk)
    return h.hexdigest(), size


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    apk = Path(sys.argv[1])
    import json

    text = json.loads(MANIFEST.read_text(encoding="utf-8-sig"))
    art_ids = sorted(int(c["id"]) for c in text["characters"] if c.get("art"))

    fails = []
    with zipfile.ZipFile(apk) as zap:
        names = [i.filename for i in zap.infolist()]
        dup = [n for n in set(names) if names.count(n) > 1]
        if dup:
            fails.append(f"包里有重名条目（Android 会挑到旧的那颗）：{dup[:5]}")
        if not any(n.startswith("META-INF/") and n.endswith(".RSA") for n in names):
            fails.append("包里没有签名条目（.RSA）⇒ 这包没签")

        got, size = sha256_entry(zap, ENTRY_SO)
        want, want_size = sha256_file(MODULE_SO), MODULE_SO.stat().st_size
        print(f"[模块 .so] 包内 {size:,} 字节 sha={got[:16]}")
        print(f"[模块 .so] 磁盘 {want_size:,} 字节 sha={want[:16]}")
        if got != want or size != want_size:
            fails.append("包内模块 .so != 刚编出来的那颗 ⇒ 发的是旧产物")

        with zap.open(ENTRY_SO) as f:
            blob = f.read()
        pngs = len(re.findall(b"\x89PNG\r\n\x1a\n", blob))
        ihdr = len(re.findall(b"IHDR", blob))
        expect = 3 * len(art_ids)
        print(f"[立绘] 包内嵌 PNG 头 {pngs} / IHDR {ihdr}；名册 {len(art_ids)} 只 × 3 = {expect}")
        if ihdr != expect:
            fails.append(f"包内立绘张数 {ihdr} != 名册应有 {expect}（缺的角色装机就是没图）")

        got_e, size_e = sha256_entry(zap, ENTRY_ENGINE)
        want_e = sha256_file(ENGINE_SO)
        print(f"[官方 .so] 包内 {size_e:,} 字节 sha={got_e[:16]}（基准 {want_e[:16]}）")
        if got_e != want_e:
            fails.append("官方引擎 .so 被改过 ⇒ 违反『文件字节不变』这条硬约束")

    print("名册带立绘的 id：", art_ids)
    if fails:
        for line in fails:
            print("FAIL:", line)
        return 1
    print("PASS：包内模块 .so == 磁盘产物、立绘张数对、官方 .so 字节不变、已签名。")
    return 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main())
