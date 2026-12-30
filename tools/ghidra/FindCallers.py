# -*- coding: utf-8 -*-
# Ghidra post-script (Jython 2.7): find callers of a function + decompile them.
# ASCII-only output, binary file write.
#
# Target: FUN_01aacbb4 -- the note texture selector (per-object field +0x2a4 -> +0x2c8).
# Question: is it called once per note (per-object), or once globally?
#
# Output: E:\arc-work\d3\ghidra_callers.txt

import os

from ghidra.app.decompiler import DecompInterface
from ghidra.util.task import ConsoleTaskMonitor

OUT_DIR = r"E:\arc-work\d3"
OUT_FILE = os.path.join(OUT_DIR, "ghidra_callers.txt")

TARGETS = ["01aacbb4", "01191bc8", "0131564c"]
MAX_CALLERS = 12

lines = []


def emit(s):
    lines.append(str(s))
    print(str(s))


def main():
    if not os.path.isdir(OUT_DIR):
        os.makedirs(OUT_DIR)

    di = DecompInterface()
    di.openProgram(currentProgram)
    monitor = ConsoleTaskMonitor()
    ref_mgr = currentProgram.getReferenceManager()
    af = currentProgram.getAddressFactory()

    for hexaddr in TARGETS:
        start = af.getAddress(hexaddr)
        f = getFunctionContaining(start)
        emit("")
        emit("=" * 72)
        emit("TARGET %s  (%s)" % (hexaddr, f.getName() if f else "?"))
        emit("=" * 72)
        if f is None:
            emit("  (no function)")
            continue

        callers = []
        seen = set()
        for ref in ref_mgr.getReferencesTo(f.getEntryPoint()):
            frm = ref.getFromAddress()
            cf = getFunctionContaining(frm)
            if cf is None:
                continue
            key = (cf.getEntryPoint().toString(), ref.getReferenceType().toString())
            if key in seen:
                continue
            seen.add(key)
            callers.append((frm, ref.getReferenceType(), cf))

        emit("caller count (unique func+reftype) = %d" % len(callers))
        for frm, rt, cf in callers[:MAX_CALLERS]:
            emit("  from %s [%s] in %s @ %s  body=%s..%s" % (
                frm, rt, cf.getName(), cf.getEntryPoint(),
                cf.getBody().getMinAddress(), cf.getBody().getMaxAddress()))

        # decompile the first few callers to see the calling context
        for frm, rt, cf in callers[:3]:
            emit("")
            emit("  ---- caller %s @ %s ----" % (cf.getName(), cf.getEntryPoint()))
            res = di.decompileFunction(cf, 60, monitor)
            if res is None or not res.decompileCompleted():
                emit("  (decompile failed)")
                continue
            code = res.getDecompiledFunction().getC()
            # keep it bounded: first 120 lines
            for i, ln in enumerate(code.split("\n")[:120]):
                emit("    " + ln)

    blob = ("\n".join(lines)).encode("utf-8", "replace")
    fh = open(OUT_FILE, "wb")
    try:
        fh.write(blob)
    finally:
        fh.close()
    print("written: %s (%d bytes)" % (OUT_FILE, len(blob)))


main()
