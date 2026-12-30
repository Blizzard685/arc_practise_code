"""独立校验器：把 ArcHelperModule 的 7.0.0c / 7.0.1c profile 逐字节验到宿主 .so 上。

不改 vendor/ 下模块的任何文件。只读取它的 verify_profile.py 里的 PROFILES 表。
用法: python verify_host_profile.py <host_libcocos2dcpp.so>
"""
from __future__ import annotations

import hashlib
import pathlib
import re
import sys

MODULE = pathlib.Path(r"D:\vscode-Programs\ARC\vendor\ArcHelperModule")
VERIFY = MODULE / "tests" / "verify_profile.py"


def load_profiles() -> dict:
    """从模块 verify_profile.py 里抠出 PROFILES 字典（不 import，避免副作用）。"""
    src = VERIFY.read_text(encoding="utf-8")
    ns: dict = {}
    start = src.index("PROFILES = {")
    # 找到与之匹配的收尾大括号
    depth = 0
    for i in range(start, len(src)):
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                end = i + 1
                break
    block = src[start:end]
    block = block.replace("ROOT.parent", "pathlib.Path('.')")
    exec(compile(block, "<profiles>", "exec"), {"pathlib": pathlib}, ns)
    return ns["PROFILES"]


def elf_dynamic_symbols(elf: bytes) -> set[str]:
    """极简 ELF 动态符号名扫描（只取 .dynstr 里的可打印串）。"""
    names = set()
    for m in re.finditer(rb"[A-Za-z_][A-Za-z0-9_]{6,120}", elf):
        s = m.group().decode("ascii", "ignore")
        if s.startswith("Java_low_moe_") or s in ("__cxa_throw",):
            names.add(s)
    return names


def main() -> int:
    so_path = pathlib.Path(sys.argv[1])
    elf = so_path.read_bytes()
    sha = hashlib.sha256(elf).hexdigest()

    print(f"host .so   : {so_path}")
    print(f"size       : {len(elf):,} bytes")
    print(f"sha256     : {sha}")
    print()

    profiles = load_profiles()

    # 1) SHA-256 身份比对
    print("=" * 78)
    print("1) SHA-256 身份比对（宿主 vs 模块已知的官方构建）")
    print("=" * 78)
    exact = None
    for ver, spec in profiles.items():
        want = spec["sha256"].lower()
        hit = "  <== 完全一致" if want == sha else ""
        print(f"   {ver:<10} {want}{hit}")
        if want == sha:
            exact = ver
    print()
    if exact:
        print(f"   >>> 宿主与官方 {exact} 字节级一致，profile 可直接用。")
    else:
        print("   >>> 宿主与任何已知官方构建都不一致（被重打包/改动过）。")
        print("       下面按字节逐项验证偏移量是否仍然对得上。")
    print()

    # 2) 逐 profile 逐偏移验证期望字节
    print("=" * 78)
    print("2) 逐偏移期望字节验证（expected + patches）")
    print("=" * 78)

    for ver in ("7.0.0c", "7.0.1c"):
        if ver not in profiles:
            print(f"   [{ver}] 模块里没有这个 profile")
            continue
        spec = profiles[ver]
        exp = spec.get("expected", {})
        pat = spec.get("patches", {})

        ok_e = bad_e = oob_e = 0
        bad_list = []
        for addr, hexs in exp.items():
            want = bytes.fromhex(hexs)
            got = elf[addr:addr + len(want)]
            if len(got) < len(want):
                oob_e += 1
                bad_list.append((addr, "越界", hexs, ""))
            elif got == want:
                ok_e += 1
            else:
                bad_e += 1
                bad_list.append((addr, "不符", hexs, got.hex()))

        ok_p = bad_p = oob_p = 0
        badp_list = []
        for addr, word in pat.items():
            got = elf[addr:addr + 4]
            if len(got) < 4:
                oob_p += 1
                badp_list.append((addr, "越界", word, ""))
            else:
                # 小端
                got_word = int.from_bytes(got, "little")
                if got_word == word:
                    ok_p += 1
                else:
                    bad_p += 1
                    badp_list.append((addr, "不符", word, got_word))

        total_e = len(exp)
        total_p = len(pat)
        print(f"\n--- profile {ver} ---")
        print(f"  expected : {ok_e}/{total_e} 命中   不符={bad_e}  越界={oob_e}")
        print(f"  patches  : {ok_p}/{total_p} 命中   不符={bad_p}  越界={oob_p}")

        if bad_list:
            print("  expected 不符明细（前 12 条）:")
            for addr, why, want, got in bad_list[:12]:
                print(f"    0x{addr:X}  {why}  want={want}  got={got or '(越界)'}")
        if badp_list:
            print("  patches 不符明细（前 12 条）:")
            for addr, why, want, got in badp_list[:12]:
                g = f"0x{got:08X}" if isinstance(got, int) else "(越界)"
                print(f"    0x{addr:X}  {why}  want=0x{want:08X}  got={g}")
        print()

    # 3) 版本探针：appVersion 字符串地址处的指针/串
    print("=" * 78)
    print("3) 版本探针字符串")
    print("=" * 78)
    for ver in ("7.0.0c", "7.0.1c"):
        if ver not in profiles:
            continue
        off = profiles[ver].get("version_probe", {}).get("app_version_string")
        print(f"   {ver}: app_version_string = {off}")
    print()

    # 4) 动态符号
    print("=" * 78)
    print("4) 关键动态符号")
    print("=" * 78)
    syms = elf_dynamic_symbols(elf)
    for s in ("Java_low_moe_AppActivity_setAppVersion", "__cxa_throw"):
        print(f"   {s:<48} {'FOUND' if s in syms else 'MISSING'}")
    n_java = sum(1 for s in syms if s.startswith("Java_low_moe_"))
    print(f"   Java_low_moe_* 符号总数 = {n_java}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
