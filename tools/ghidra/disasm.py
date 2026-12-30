#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""disasm.py —— 访问 text.disasm.txt 的公共库。

**重要**：`tools/re-notes/text.disasm.txt` 是 **UTF-16LE 带 BOM**（40 万 MB 的
一半都是 0 字节），直接按 UTF-8/文本读会得到空结果。这里统一按二进制 + utf-16-le
解码，用字节偏移随机访问，不把整个文件读进内存。
"""
import bisect
import re
import struct
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DISASM = ROOT / "tools" / "re-notes" / "text.disasm.txt"
FDE_FILE = ROOT / "tools" / "re-notes" / "ehframe.txt"

FDE_RE = re.compile(r"pc=([0-9a-f]{8,16})\.\.\.([0-9a-f]{8,16})")
LINE_RE = re.compile(r"^\s*([0-9a-f]{4,9}):\s*(.*)$")

_fdes = None
_data = None
_starts = None


def fdes():
    global _fdes
    if _fdes is None:
        out = []
        for line in FDE_FILE.read_text(errors="replace").splitlines():
            m = FDE_RE.search(line)
            if m:
                out.append((int(m.group(1), 16), int(m.group(2), 16)))
        out.sort()
        _fdes = out
    return _fdes


def func_of(addr):
    """返回 (入口, 结束) —— 用 FDE 表；同一函数可能有多条 FDE，这里返回覆盖 addr 的那条。"""
    fs = fdes()
    lo, hi = 0, len(fs) - 1
    while lo <= hi:
        mid = (lo + hi) // 2
        s, e = fs[mid]
        if addr < s:
            hi = mid - 1
        elif addr >= e:
            lo = mid + 1
        else:
            return s, e
    return None, None


def data():
    global _data
    if _data is None:
        b = DISASM.read_bytes()
        if b[:2] == b"\xff\xfe":
            b = b[2:]
        _data = b
    return _data


def line_starts():
    """所有行首的字节偏移（缓存到 pickle，避免每次重扫 400MB）。"""
    global _starts
    if _starts is not None:
        return _starts
    cache = DISASM.with_suffix(".linestarts.pkl")
    if cache.exists() and cache.stat().st_mtime > DISASM.stat().st_mtime:
        import pickle
        _starts = pickle.loads(cache.read_bytes())
        return _starts
    d = data()
    nl = "\n".join([]) or "\n"
    pat = nl.encode("utf-16-le")
    starts = [0]
    i = 0
    while True:
        i = d.find(pat, i)
        if i < 0:
            break
        i += 2
        starts.append(i)
    _starts = starts
    try:
        import pickle
        cache.write_bytes(pickle.dumps(starts))
    except Exception:
        pass
    return starts


def _decode_line_at(off):
    d = data()
    end = d.find("\n".encode("utf-16-le"), off)
    if end < 0:
        end = len(d)
    return d[off:end].decode("utf-16-le", "replace").rstrip("\r")


def addr_index(addr):
    """返回 '形如 <addr>:' 的行号（在 line_starts 里的下标），找不到返回 None。"""
    d = data()
    needle = ("%x:" % addr).encode("utf-16-le")
    pos = 0
    while True:
        i = d.find(needle, pos)
        if i < 0:
            return None
        pos = i + 2
        line = _decode_line_at(_line_start_of(i))
        m = LINE_RE.match(line)
        if m and int(m.group(1), 16) == addr:
            return bisect.bisect_left(line_starts(), _line_start_of(i))


def _line_start_of(byteoff):
    starts = line_starts()
    i = bisect.bisect_right(starts, byteoff) - 1
    return starts[i]


def iter_func(addr, max_lines=100000):
    """产出该地址所在 FDE 的所有反汇编行 (addr, text)。"""
    lo, hi = func_of(addr)
    if lo is None:
        return
    starts = line_starts()
    i = addr_index(lo)
    if i is None:
        return
    n = 0
    while i < len(starts) and n < max_lines:
        line = _decode_line_at(starts[i])
        m = LINE_RE.match(line)
        i += 1
        if not m:
            continue
        a = int(m.group(1), 16)
        if a >= hi:
            break
        yield a, m.group(2).rstrip()
        n += 1


def find_lines(substr, limit=200):
    """在整个反汇编里找包含 substr 的行（慢，优先用 rg）。返回 [(addr, text)]。"""
    d = data()
    pat = substr.encode("utf-16-le")
    out = []
    pos = 0
    while len(out) < limit:
        i = d.find(pat, pos)
        if i < 0:
            break
        pos = i + 2
        line = _decode_line_at(_line_start_of(i))
        m = LINE_RE.match(line)
        if m:
            out.append((int(m.group(1), 16), m.group(2).rstrip()))
    return out
