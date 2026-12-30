"""检查本机可用的音频处理能力（决定变速音频怎么做）。"""
import importlib.util
import pathlib
import shutil

print("=== Python 模块 ===")
for m in ["numpy", "scipy", "soundfile", "pydub", "av", "wave", "audioop"]:
    print("  %-12s %s" % (m, "OK" if importlib.util.find_spec(m) else "MISSING"))

print()
print("=== 外部程序 ===")
for t in ["ffmpeg", "ffprobe", "sox", "soundstretch"]:
    p = shutil.which(t)
    print("  %-14s %s" % (t, p if p else "未安装"))

print()
print("=== 上一代 SoundTouch 源码 ===")
base = pathlib.Path(r"D:\vscode-Programs\ARC_former_failure\ARC-工作产物\.vendor-cache\soundtouch")
if base.exists():
    for sub in ["include", "source"]:
        d = base / sub
        if d.exists():
            files = [f for f in d.rglob("*") if f.is_file()]
            print("  %s/  %d 个文件" % (sub, len(files)))
            for f in files[:8]:
                print("      ", f.relative_to(base))
else:
    print("  不在")

print()
print("=== 上一代 engine 目录（可能已有变速实现可参考）===")
eng = pathlib.Path(r"D:\vscode-Programs\ARC_former_failure\ARC-工作产物\engine")
if eng.exists():
    for d in sorted(eng.iterdir()):
        print("   ", "DIR " if d.is_dir() else "FILE", d.name)
    src = eng / "src"
    if src.exists():
        print("  --- engine/src 结构 ---")
        for d in sorted(src.rglob("*")):
            if d.is_dir():
                print("      DIR", d.relative_to(src))
