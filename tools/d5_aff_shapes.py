"""统计 .aff 里出现的所有语句类型与参数形状 —— 为变速/切片确定"改哪些字段"。

数据来源：宿主 APK 里 552 首的谱面（只读）。
目的：不靠记忆猜 AFF 语法，用真实谱面把所有语句形状枚举出来。
输出：D:\\arc-work\\d5\\aff_shapes.txt
"""
import collections
import pathlib
import re
import zipfile


def find_apk() -> pathlib.Path:
    for root in (pathlib.Path("E:/"), pathlib.Path("D:/")):
        if not root.exists():
            continue
        try:
            lvl1 = list(root.iterdir())
        except (PermissionError, OSError):
            continue
        for a in lvl1:
            if not a.is_dir():
                continue
            try:
                lvl2 = list(a.iterdir())
            except (PermissionError, OSError):
                continue
            for b in lvl2:
                if b.is_file() and "Arcaea-Infinity" in b.name and b.suffix.lower() == ".apk":
                    return b
                if b.is_dir():
                    try:
                        for c in b.iterdir():
                            if c.is_file() and "Arcaea-Infinity" in c.name and c.suffix.lower() == ".apk":
                                return c
                    except (PermissionError, OSError):
                        continue
    raise SystemExit("找不到 APK")


apk = find_apk()
print("APK =", apk)
z = zipfile.ZipFile(apk)

affs = sorted(n for n in z.namelist()
              if re.match(r"^assets/songs/[^/]+/[0-4]\.aff$", n))
print("谱面数 =", len(affs))

# 语句形状统计：类型 -> 参数个数 -> 例子
shapes = collections.defaultdict(collections.Counter)
examples = {}
header_keys = collections.Counter()
total_lines = 0

# 全量扫描，确保不漏任何语句类型
for name in affs:
    try:
        raw = z.read(name)
        txt = raw.decode("utf-8", "replace")
    except Exception as e:
        print("读取失败", name, e)
        continue
    for line in txt.splitlines():
        total_lines += 1
        s = line.strip()
        if not s or s == "-":
            continue
        if s.startswith("//"):
            continue
        m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*\(", s)
        if not m:
            # 可能是头部 key:value
            if ":" in s and not s.endswith(";"):
                header_keys[s.split(":")[0].strip()] += 1
            continue
        kind = m.group(1)
        # 取顶层参数个数（逗号分隔，忽略括号内部）
        depth = 0
        parts = 1
        for ch in s[m.end():]:
            if ch in "([{":
                depth += 1
            elif ch in ")]}":
                depth -= 1
            elif ch == "," and depth == 0:
                parts += 1
        shapes[kind][parts] += 1
        key = (kind, parts)
        if key not in examples:
            examples[key] = s[:150]

print("扫描行数 =", total_lines)
print()

lines = []
lines.append("扫描谱面数 = %d（前 120 个 .aff）" % min(120, len(affs)))
lines.append("扫描行数 = %d" % total_lines)
lines.append("")
lines.append("=== 头部 key（第一个 '-' 之前）===")
for k, v in header_keys.most_common(30):
    lines.append("   %-28s x%d" % (k, v))
lines.append("")
lines.append("=== 语句类型 / 参数个数 / 出现次数 / 例子 ===")
for kind in sorted(shapes):
    for parts, cnt in sorted(shapes[kind].items()):
        lines.append("%-16s args=%-3d x%-6d  %s" % (
            kind, parts, cnt, examples.get((kind, parts), "")[:130]))

out = pathlib.Path(r"D:\arc-work\d5")
out.mkdir(parents=True, exist_ok=True)
(out / "aff_shapes.txt").write_text("\n".join(lines), encoding="utf-8")
print("\n".join(lines))
