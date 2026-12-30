# -*- coding: utf-8 -*-
# NOTE: line 1 is the PEP 263 declaration and MUST stay first (Ghidra 10.4 = Jython 2.7,
# which decodes scripts as ASCII by default).
# NOTE 2: every PRINTED string must stay ASCII-only -- Jython 2's print encodes to ASCII
# and raises UnicodeEncodeError on CJK, killing the script mid-run (measured twice).
#
# DecompAddrs.py -- decompile function entry points listed on the command line,
# against an already-analyzed project (run with -noanalysis).
#
#   analyzeHeadless <proj> <name> -process libcocos2dcpp.so -noanalysis \
#       -scriptPath <dir> -postScript DecompAddrs.py <addr> [<addr> ...]
# Env:
#   XREF_OUT    output dir (default D:\vscode-Programs\ARC\evidence\ghidra-decomp)
#   XREF_DEPTH  also decompile N levels of callers (default 0)
#
#@category arcaea
#@runtime Jython

import os
import re
import time

from ghidra.app.decompiler import DecompInterface
from ghidra.util.task import ConsoleTaskMonitor

OUT_DIR = os.environ.get("XREF_OUT", r"D:\vscode-Programs\ARC\evidence\ghidra-decomp")
DEPTH = int(os.environ.get("XREF_DEPTH", "0"))

monitor = ConsoleTaskMonitor()
program = currentProgram
fm = program.getFunctionManager()

decomp_dir = os.path.join(OUT_DIR, "decomp")
if not os.path.isdir(decomp_dir):
    os.makedirs(decomp_dir)

logs = []


def log(msg):
    text = str(msg).encode("ascii", "replace").decode("ascii")
    print("[decomp] %s" % text)
    logs.append(text)


def sanitize(name):
    return re.sub(r"[^A-Za-z0-9_.+-]", "_", name)[:80]


targets = set()
for raw in getScriptArgs():
    text = raw.strip()
    if not text:
        continue
    if text.lower().startswith("0x"):
        text = text[2:]
    try:
        targets.add(toAddr(int(text, 16)))
    except Exception as e:
        log("skip bad addr %s: %s" % (raw, e))

if DEPTH > 0:
    frontier = list(targets)
    for _ in range(DEPTH):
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

log("targets = %d" % len(targets))

decompiler = DecompInterface()
decompiler.openProgram(program)

t0 = time.time()
done = 0
failed = 0
index = []
for ea in sorted(targets):
    fn = fm.getFunctionAt(ea) or fm.getFunctionContaining(ea)
    if fn is None:
        log("no function at %s" % ea)
        failed += 1
        continue
    path = os.path.join(decomp_dir, "%s_%s.c" % (fn.getEntryPoint(), sanitize(fn.getName())))
    try:
        res = decompiler.decompileFunction(fn, 90, monitor)
        if not res or not res.decompileCompleted():
            failed += 1
            log("decompile incomplete: %s" % fn.getEntryPoint())
            continue
        with open(path, "w") as f:
            f.write("// %s  %s\n// signature: %s\n\n" % (fn.getEntryPoint(), fn.getName(),
                                                         fn.getSignature()))
            f.write(res.getDecompiledFunction().getC())
        done += 1
        index.append("%s\t%s" % (fn.getEntryPoint(), fn.getName()))
    except Exception as e:
        failed += 1
        log("failed %s: %s" % (ea, e))

log("done=%d failed=%d in %.1f s" % (done, failed, time.time() - t0))
with open(os.path.join(OUT_DIR, "SUMMARY.txt"), "w") as f:
    f.write("\n".join(logs) + "\n")
with open(os.path.join(OUT_DIR, "index.tsv"), "w") as f:
    f.write("\n".join(index) + "\n")
print("[decomp] DONE -> %s" % OUT_DIR)
