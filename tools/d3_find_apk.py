"""侦察宿主 APK 里的渲染资源（自诊断版：先列出 E: 顶层目录）。"""
import pathlib
import re
import zipfile


def safe_iter(path: pathlib.Path):
    try:
        return list(path.iterdir())
    except (PermissionError, OSError):
        return []


def main() -> int:
    e = pathlib.Path("E:/")
    print("E:/ exists =", e.exists())
    tops = safe_iter(e)
    print("E:/ 顶层条目数 =", len(tops))
    for t in tops[:20]:
        print("   ", "DIR " if t.is_dir() else "FILE", t.name)

    # 直接在顶层目录里找 apk（含子目录一层）
    found = []
    for t in tops:
        if t.is_file() and t.suffix.lower() == ".apk":
            found.append(t)
        if t.is_dir():
            for u in safe_iter(t):
                if u.is_file() and u.suffix.lower() == ".apk":
                    found.append(u)
                elif u.is_dir():
                    for v in safe_iter(u):
                        if v.is_file() and v.suffix.lower() == ".apk":
                            found.append(v)
    print()
    print("找到的 APK（%d 个）:" % len(found))
    for f in found:
        print("   %-60s %d MB" % (f.name, f.stat().st_size // 1024 // 1024))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
