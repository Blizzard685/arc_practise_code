# -*- coding: utf-8 -*-
r"""算 APK 里每只 ogg 的真实时长（毫秒），写 TSV。

口径（查于 2026-12-09）：Ogg 页头里 granule 位置是「已解码样本数」，所以
时长 = 最后一个 granule > 0 的页的 granule / 采样率。采样率取第一页的 Vorbis
识别头（`\x01vorbis` 之后第 12 字节起的小端 uint32）。
与生产代码 `AudioTools.durationMs` 同口径；`testify/base.ogg` 本脚本得 176629 ms，
与 `PracticeGenerator` 注释里记的 176629 ms 一致。

用法：
    python tools\r47\ogg_durations.py <apk> <out.tsv>
"""
import struct
import sys
import zipfile


def duration_ms(stream):
    """流式扫 Ogg 页，返回 (时长毫秒, 采样率, 最后 granule)；认不出就 (-1, -1, -1)。"""
    rate = -1
    last = -1
    head = b""

    def read(n):
        return stream.read(n)

    # 先攒够一页头
    buf = read(27)
    while len(buf) >= 27:
        if buf[:4] != b"OggS":
            # 失步：往后找下一个页
            nxt = read(4096)
            if not nxt:
                break
            buf = buf[1:] + nxt
            continue
        granule = struct.unpack_from("<q", buf, 6)[0]
        nseg = buf[26]
        seg = read(nseg)
        if len(seg) < nseg:
            break
        payload = sum(seg)
        body = read(payload) if payload else b""
        if rate < 0 and len(body) >= 16 and body[:7] == b"\x01vorbis":
            rate = struct.unpack_from("<I", body, 12)[0]
        if granule > 0:
            last = granule
        buf = read(27)
    if rate <= 0 or last <= 0:
        return -1, rate, last
    return int(round(last * 1000.0 / rate)), rate, last


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    apk, out = sys.argv[1], sys.argv[2]
    z = zipfile.ZipFile(apk)
    names = [n for n in z.namelist()
             if n.startswith("assets/songs/") and n.endswith(".ogg")]
    names.sort()
    rows = []
    bad = 0
    for i, n in enumerate(names):
        parts = n.split("/")
        song, fname = parts[2], parts[3]
        with z.open(n) as s:
            ms, rate, last = duration_ms(s)
        if ms < 0:
            bad += 1
        rows.append((song, fname, ms, rate, last))
        if (i + 1) % 100 == 0:
            print("  %d/%d" % (i + 1, len(names)), file=sys.stderr)
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write("song\tfile\tduration_ms\tsample_rate\tlast_granule\n")
        for r in rows:
            f.write("%s\t%s\t%d\t%d\t%d\n" % r)
    print("ogg %d 只，认不出的 %d 只 → %s" % (len(rows), bad, out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
