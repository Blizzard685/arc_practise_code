"""找 _blocks 与 chart_density 口径不一致的最小复现。"""
from __future__ import annotations

import zipfile

import d5_speed as D


def show(name: str, s: float = 0.75) -> None:
    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    text = z.read(name).decode("utf-8", "replace")
    new, st = D.transform_aff(text, s)

    print("=" * 70)
    print(name)
    print("  校正命中 %d  失败 %d" % (st.fixed_ok, st.fixed_fail))
    print("  物量 %d -> %d" % (D.chart_density(text), D.chart_density(new)))

    # 收集 timing 与物件（原 / 新）
    def collect(txt):
        timings, items = [], []
        in_header = True
        for raw in txt.splitlines():
            line = raw.strip()
            if in_header:
                if line == "-":
                    in_header = False
                continue
            if not line or line.startswith("//") or line.startswith("timinggroup"):
                continue
            m = D.STMT_RE.match(line)
            if not m:
                continue
            nm = m.group(2)
            close = line.rfind(")")
            if close <= m.end() - 1:
                continue
            args = D.split_args(line[m.end():close])
            try:
                if nm == "timing" and len(args) >= 2:
                    timings.append((int(args[0]), float(args[1])))
                elif nm in ("hold", "arc") and len(args) >= 2:
                    items.append((nm, int(args[0]), int(args[1])))
            except (ValueError, IndexError):
                continue
        return timings, items

    t0, i0 = collect(text)
    t1, i1 = collect(new)
    tl0 = D.bpm_timeline(t0)
    tl1 = D.bpm_timeline(t1)

    print("  timing %d -> %d 条" % (len(t0), len(t1)))
    # 打印前 8 条 timing 的 BPM，看是否有异常（0 / 负数 / 极大）
    for k in range(min(8, len(t0))):
        print("    t[%d] 原 (%d, %.6f) -> 新 (%d, %.6f)"
              % (k, t0[k][0], t0[k][1], t1[k][0], t1[k][1]))

    # 找前几个"原物量 != 新物量"的物件
    print("  --- 逐物件差异（前 10 个）---")
    n = 0
    tot0 = tot1 = 0
    for (nm, a0, b0), (_n2, a1, b1) in zip(i0, i1):
        bpm0 = D.bpm_at(tl0, a0)
        bpm1 = D.bpm_at(tl1, a1)
        f = 1.0
        if st.density_factor:
            try:
                f = float(st.density_factor)
            except ValueError:
                f = 1.0
        c0 = D._blocks(b0 - a0, 60000.0 / abs(bpm0) if bpm0 else 0, f, bpm0)
        c1 = D._blocks(b1 - a1, 60000.0 / abs(bpm1) if bpm1 else 0, f, bpm1)
        tot0 += c0
        tot1 += c1
        if c0 != c1 and n < 10:
            print("    %-5s 原 t=%d..%d L=%d bpm=%.6f -> %d | 新 t=%d..%d L=%d bpm=%.6f -> %d"
                  % (nm, a0, b0, b0 - a0, bpm0, c0, a1, b1, b1 - a1, bpm1, c1))
            n += 1
    print("  物件物量合计 %d -> %d" % (tot0, tot1))


if __name__ == "__main__":
    for nm in ("assets/songs/arcahv/0.aff", "assets/songs/andrevivemelody/2.aff"):
        show(nm)
