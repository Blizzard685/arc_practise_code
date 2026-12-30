# -*- coding: utf-8 -*-
"""核对"装到平板上的 .so 就是这次构建出来的 .so"。

链路：build\libs\arm64-v8a\libarc_helper.so  →  d6_signed.apk 里的
lib/arm64-v8a/libarc_helper.so（d6_deploy.ps1 换进去的）→ adb install（lastUpdateTime）。

用法：python tools/d9_check_deployed_so.py [apk路径]
"""
from __future__ import annotations

import hashlib
import pathlib
import sys
import zipfile

SO = pathlib.Path(r"D:\vscode-Programs\ARC\vendor\ArcHelperModule\build\libs\arm64-v8a\libarc_helper.so")
APK = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else r"E:\arc-work\d1\d6_signed.apk")
ENTRY = "lib/arm64-v8a/libarc_helper.so"


def sha_of(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def main() -> int:
    built = SO.read_bytes()
    print(f"built  {SO.name}: {len(built):,} B  sha256={sha_of(built)}")
    with zipfile.ZipFile(APK) as z:
        packed = z.read(ENTRY)
    print(f"in apk {ENTRY}: {len(packed):,} B  sha256={sha_of(packed)}")
    ok = packed == built
    print("MATCH" if ok else "MISMATCH —— 装上去的不是这次构建的版本")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
