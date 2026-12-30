# -*- coding: utf-8 -*-
# NOTE: line 1 is the PEP 263 declaration and MUST stay first: Ghidra 10.4 runs
# Jython 2.7 (Python 2), which decodes scripts as ASCII by default.
# NOTE 2: every string this script PRINTS must stay ASCII-only. Jython 2's print
# encodes to ASCII, so printing CJK raises
#   UnicodeEncodeError: 'ascii' codec can't encode characters ...
# and kills the script mid-run (hit in practice). Comments may be Chinese;
# printed text may not.
#
# ExportXrefs.py -- point queries against an ALREADY ANALYZED Ghidra project:
#   given string-literal ADDRESSES (from symbols.csv, e.g. s_songs/songlist_00635615),
#   find every function that references them and decompile those functions
#   (plus `XREF_DEPTH` levels of their callers).
#
# Why this exists: ExportReBatch.py builds strings_xrefs.csv from
# `listing.getDefinedData()`, which returns NOTHING on this stripped .so
# (measured: that file has only its header row). The strings themselves are still
# in symbols.csv as Ghidra's auto labels `s_<text>_<hexaddr>`, so the
# string -> function mapping has to be done by looking addresses up directly.
# This is the shortest path to B1's entry point.
#
# Usage:
#   analyzeHeadless <proj> <name> -process libcocos2dcpp.so -postScript ExportXrefs.py <addr> [<addr> ...]
# Env:
#   XREF_OUT    output dir (default D:\vscode-Programs\ARC\evidence\ghidra-xrefs)
#   XREF_DEPTH  caller levels to include (default 1)
#
#@category arcaea
#@runtime Jython

import os
import re
import time

from ghidra.app.decompiler import DecompInterface
from ghidra.util.task import ConsoleTaskMonitor

OUT_DIR = os.environ.get("XREF_OUT", r"D:\vscode-Programs\ARC\evidence\ghidra-xrefs")
DEPTH = int(os.environ.get("XREF_DEPTH", "1"))

monitor = ConsoleTaskMonitor()
program = currentProgram
fm = program.getFunctionManager()
ref_mgr = program.getReferenceManager()

if not os.path.isdir(OUT_DIR):
    os.makedirs(OUT_DIR)

addrs = [a for a in getScriptArgs() if a.strip()]
log_lines = []


def log(msg):
    """ASCII-only logging: Jython 2 print cannot encode CJK."""
    try:
        text = str(msg)
    except Exception:
        text = "<unprintable>"
    text = text.encode("ascii", "replace").decode("ascii")
    print("[xrefs] %s" % text)
    log_lines.append(text)


def sanitize(name):
    return re.sub(r"[^A-Za-z0-9_.+-]", "_", name)[:80]


def read_cstring(addr, limit=200):
    """Read a NUL-terminated string straight out of Ghidra memory."""
    try:
        mem = program.getMemory()
        out = []
        for i in range(limit):
            b = mem.getByte(addr.add(i)) & 0xFF
            if b == 0:
                break
            out.append(chr(b) if 0x20 <= b <= 0x7E else "?")
        return "".join(out)
    except Exception as e:
        return "<read failed: %s>" % e


callers_of_string = {}
targets = set()

for raw in addrs:
    text = raw.strip()
    if text.lower().startswith("0x"):
        text = text[2:]
    try:
        addr = toAddr(int(text, 16))
    except Exception as e:
        log("skip bad address %s: %s" % (raw, e))
        continue
    s = read_cstring(addr)
    refs = list(ref_mgr.getReferencesTo(addr))
    log("string @%s = %r  refs=%d" % (addr, s, len(refs)))
    funcs = set()
    for ref in refs:
        frm = ref.getFromAddress()
        fn = fm.getFunctionContaining(frm)
        fname = fn.getName() if fn else "?"
        log("    <- %s  %s" % (frm, fname))
        if fn is not None:
            funcs.add(fn)
            targets.add(fn.getEntryPoint())
    callers_of_string[str(addr)] = (s, funcs)

frontier = list(targets)
for _ in range(max(0, DEPTH)):
    nxt = []
    for ea in frontier:
        fn = fm.getFunctionAt(ea) or fm.getFunctionContaining(ea)
        if fn is None:
            continue
        for caller in fn.getCallingFunctions(monitor):
            if caller.getEntryPoint() not in targets:
                targets.add(caller.getEntryPoint())
                nxt.append(caller.getEntryPoint())
    frontier = nxt

log("decompile targets = %d" % len(targets))

decompiler = DecompInterface()
decompiler.openProgram(program)
decomp_dir = os.path.join(OUT_DIR, "decomp")
if not os.path.isdir(decomp_dir):
    os.makedirs(decomp_dir)

t0 = time.time()
done = 0
failed = 0
index = []
for ea in sorted(targets):
    fn = fm.getFunctionAt(ea) or fm.getFunctionContaining(ea)
    if fn is None:
        continue
    path = os.path.join(decomp_dir, "%s_%s.c" % (fn.getEntryPoint(), sanitize(fn.getName())))
    try:
        res = decompiler.decompileFunction(fn, 60, monitor)
        if not res or not res.decompileCompleted():
            failed += 1
            continue
        with open(path, "w") as f:
            f.write("// %s  %s\n// signature: %s\n\n" % (fn.getEntryPoint(), fn.getName(),
                                                         fn.getSignature()))
            f.write(res.getDecompiledFunction().getC())
        done += 1
        index.append("%s\t%s" % (fn.getEntryPoint(), fn.getName()))
    except Exception as e:
        failed += 1
        log("decompile failed %s: %s" % (ea, e))

log("decompiled: %d (failed %d) in %.1f s" % (done, failed, time.time() - t0))

with open(os.path.join(OUT_DIR, "SUMMARY.txt"), "w") as f:
    f.write("\n".join(log_lines) + "\n")
with open(os.path.join(OUT_DIR, "index.tsv"), "w") as f:
    f.write("\n".join(index) + "\n")
print("[xrefs] DONE -> %s" % OUT_DIR)
