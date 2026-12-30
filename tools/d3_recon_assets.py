"""快速侦察：宿主 APK 里有没有可用于染色的音符贴图 / 渲染资源。

不硬编码任何中文路径 —— 按文件名模式遍历 E:\\ 前两层去找 APK。
输出：E:\\arc-work\\d3\\apk_render_assets.txt
"""
import pathlib
import re
import zipfile


def safe_iter(path: pathlib.Path):
    """列出目录，跳过无权限的位置（如 Windows 的 System Volume Information）。"""
    try:
        return list(path.iterdir())
    except (PermissionError, OSError):
        return []


def find_apk() -> pathlib.Path:
    roots = [pathlib.Path("E:/"), pathlib.Path("D:/")]
    for root in roots:
        if not root.exists():
            continue
        # 只下钻两层，够用且快
        for depth1 in safe_iter(root):
            if not depth1.is_dir():
                continue
            for depth2 in safe_iter(depth1):
                if depth2.is_file() and "Arcaea-Infinity" in depth2.name and depth2.suffix.lower() == ".apk":
                    return depth2
                if depth2.is_dir():
                    for depth3 in safe_iter(depth2):
                        if depth3.is_file() and "Arcaea-Infinity" in depth3.name and depth3.suffix.lower() == ".apk":
                            return depth3
    raise SystemExit("FAIL: 找不到宿主 APK")


apk = find_apk()
print("APK =", apk, "(%d bytes)" % apk.stat().st_size)

z = zipfile.ZipFile(apk)
names = z.namelist()
out = []

imgpat = re.compile(r"\.(png|jpg|jpeg)$", re.I)
img = [n for n in names if imgpat.search(n)]
out.append("APK 图片资源总数 = %d" % len(img))
out.append("")
out.append("--- 按关键词找音符相关贴图 ---")
for kw in ["note", "tap", "arc", "hold", "sky", "judge", "hit", "glow",
           "track", "sprite", "line", "flick", "pure", "far"]:
    hit = [n for n in img if kw in n.lower()]
    if hit:
        out.append("含 '%s': %d 个" % (kw, len(hit)))
        for h in hit[:6]:
            out.append("    " + h)
out.append("")
out.append("--- 渲染相关目录 ---")
for d in ["assets/models", "assets/particle", "assets/Default",
          "assets/startup", "assets/img", "assets/layouts"]:
    sub = [n for n in names if n.startswith(d + "/")]
    out.append("%s/ 条目 %d" % (d, len(sub)))
    for s in sub[:8]:
        out.append("    " + s)
out.append("")
out.append("--- 非图片、含 note/arc/hold/tap 的资源 ---")
for kw in ["note", "arc", "hold", "tap"]:
    hit = [n for n in names
           if kw in n.lower() and not imgpat.search(n) and n.startswith("assets/")]
    if hit:
        out.append("含 '%s': %d 个" % (kw, len(hit)))
        for h in hit[:8]:
            out.append("    " + h)

target = pathlib.Path("E:/arc-work/d3")
target.mkdir(parents=True, exist_ok=True)
(target / "apk_render_assets.txt").write_text("\n".join(out), encoding="utf-8")
print("written:", target / "apk_render_assets.txt")
print()
print("\n".join(out[:70]))
