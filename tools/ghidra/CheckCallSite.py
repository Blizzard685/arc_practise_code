# -*- coding: utf-8 -*-
# Ghidra post-script (Jython 2.7).
# Confirm whether the note-texture selector is invoked per-note (inside a render
# loop over note objects) rather than once globally.
#
# Evidence sought:
#   - the call site of FUN_01aacbb4 inside FUN_013c861c
#   - which argument is passed as param_1 (the object whose +0x2a4 is written)
#   - whether the surrounding code iterates a collection of notes
#
# Output: E:\arc-work\d3\ghidra_callsite.txt

import os

from ghidra.app.decompiler import DecompInterface
from ghidra.util.task import ConsoleTaskMonitor

OUT_DIR = r"E:\arc-work\d3"
OUT_FILE = os.path.join(OUT_DIR, "ghidra_callsite.txt")

CALLER = "013c861c"
SELECTOR = "01aacbb4"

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
    af = currentProgram.getAddressFactory()
    listing = currentProgram.getListing()

    f = getFunctionContaining(af.getAddress(CALLER))
    emit("caller function: %s @ %s" % (f.getName(), f.getEntryPoint()))
    emit("")

    # 1) raw disassembly around the call site
    emit("=" * 72)
    emit("1) disassembly around the selector call site")
    emit("=" * 72)
    sel_addr = af.getAddress(SELECTOR)
    for ref in currentProgram.getReferenceManager().getReferencesTo(sel_addr):
        frm = ref.getFromAddress()
        emit("call at %s (%s)" % (frm, ref.getReferenceType()))
        start = frm.subtract(0x40)
        ins = listing.getInstructionAt(start)
        n = 0
        while ins is not None and n < 26:
            emit("   %s : %s" % (ins.getAddress(), ins.toString()))
            ins = ins.getNext()
            n += 1

    # 2) decompile the caller, full body
    emit("")
    emit("=" * 72)
    emit("2) caller decompiled")
    emit("=" * 72)
    res = di.decompileFunction(f, 90, monitor)
    if res is not None and res.decompileCompleted():
        code = res.getDecompiledFunction().getC()
        for ln in code.split("\n"):
            emit(ln)
    else:
        emit("(decompile failed)")

    blob = ("\n".join(lines)).encode("utf-8", "replace")
    fh = open(OUT_FILE, "wb")
    try:
        fh.write(blob)
    finally:
        fh.close()
    print("written: %s (%d bytes)" % (OUT_FILE, len(blob)))


main()
