"""抓剩余偏差的具体物件：找出"目标 != 实际"的那些，打印细节。"""
from __future__ import annotations

import zipfile

import d5_speed as D


def main() -> int:
    apk = D.find_apk()
    z = zipfile.ZipFile(apk)
    for name in ("assets/songs/alephzero/1.aff", "assets/songs/avril/1.aff",
                 "assets/songs/arghena/1.aff"):
        text = z.read(name).decode("utf-8", "replace")
        s = 0.75
        new, st = D.transform_aff(text, s)
        t0 = D.bpm_timeline(D.build_bpm_timeline(text))
        t1 = D.bpm_timeline(D.build_bpm_timeline(new))

        def collect(txt):
            items = []
            in_header = True
            depth = 0
            for raw in txt.splitlines():
                line = raw.strip()
                if in_header:
                    if line == "-":
                        in_header = False
                    continue
                if not line or line.startswith("//"):
                    continue
                if line.startswith("timinggroup"):
                    depth += 1
                    continue
                if line in ("};", "}"):
                    depth = max(0, depth - 1)
                    continue
                m = D.STMT_RE.match(line)
                if not m:
                    continue
                nm = m.group(2)
                if nm not in ("hold", "arc"):
                    continue
                close = line.rfind(")")
                if close <= m.end() - 1:
                    continue
                args = D.split_args(line[m.end():close])
                try:
                    items.append((nm, depth, int(args[0]), int(args[1])))
                except (ValueError, IndexError):
                    continue
            return items

        i0 = collect(text)
        i1 = collect(new)
        print("=" * 72)
        print(name, " 物件 %d -> %d  校正命中 %d 失败 %d"
              % (len(i0), len(i1), st.fixed_ok, st.fixed_fail))
        print("  物量 %d -> %d" % (D.chart_density(text), D.chart_density(new)))
        shown = 0
        in_group_bad = 0
        for (nm, dep0, a0, b0), (_n2, dep1, a1, b1) in zip(i0, i1):
            # 组内物件用全局时间线算不准，这里只统计组外
            if dep0 != 0:
                in_group_bad += 1
                continue
            bpm0 = D.bpm_at(t0, a0)
            bpm1 = D.bpm_at(t1, a1)
            c0 = D.hold_density(a0, b0 if False else b0, bpm0, 1.0)  # noqa
            c0 = D._blocks(b0 - a0, 60000.0 / abs(bpm0) if bpm0 else 0, 1.0, bpm0)
            c1 = D._blocks(b1 - a1, 60000.0 / abs(bpm1) if bpm1 else 0, 1.0, bpm1)
            if c0 != c1 and shown < 6:
                I0 = (30000.0 if abs(bpm0) < 255 else 60000.0) / abs(bpm0) if bpm0 else 0
                I1 = (30000.0 if abs(bpm1) < 255 else 60000.0) / abs(bpm1) if bpm1 else 0
                print("    %-5s 原 t=%d..%d L=%d bpm=%.4f I=%.4f L/I=%.9f -> %d"
                      % (nm, a0, b0, b0 - a0, bpm0, I0, (b0 - a0) / I0 if I0 else 0, c0))
                print("          新 t=%d..%d L=%d bpm=%.4f I=%.4f L/I=%.9f -> %d"
                      % (a1, b1, b1 - a1, bpm1, I1, (b1 - a1) / I1 if I1 else 0, c1))
                shown += 1
        if in_group_bad:
            print("  （组内物件 %d 个未逐项核对）" % in_group_bad)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
