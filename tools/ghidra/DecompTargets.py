# -*- coding: utf-8 -*-
# Ghidra post-script (Jython 2.7): decompile specific addresses.
# ASCII-only output, binary file write.
#
# Targets the note-texture decision point found by FindNoteRender.py:
#   FUN_01aacbb4  -> references every particle/note_*.png variant
#   FUN_01191bc8  -> references img/note.png / note_dark.png / note_tomato.png
#   FUN_0131564c  -> references img/note_hold*.png
#
# Output: E:\arc-work\d3\ghidra_decomp.txt

import os

from ghidra.app.decompiler import DecompInterface
from ghidra.util.task import ConsoleTaskMonitor

OUT_DIR = r"E:\arc-work\d3"
OUT_FILE = os.path.join(OUT_DIR, "ghidra_decomp.txt")

TARGETS = [
    "01aacbb4",
    "01191bc8",
    "0131564c",
    "00c77f20",
]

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

    for hexaddr in TARGETS:
        addr = af.getAddress(hexaddr)
        emit("")
        emit("=" * 72)
        emit("ADDRESS %s" % hexaddr)
        emit("=" * 72)
        if addr is None:
            emit("  (bad address)")
            continue
        f = getFunctionContaining(addr)
        if f is None:
            emit("  (no function contains this address)")
            continue
        emit("function: %s  entry=%s  body=%s..%s" % (
            f.getName(), f.getEntryPoint(), f.getBody().getMinAddress(),
            f.getBody().getMaxAddress()))
        emit("")
        res = di.decompileFunction(f, 60, monitor)
        if res is None or not res.decompileCompleted():
            emit("  (decompile failed)")
            continue
        code = res.getDecompiledFunction().getC()
        emit(code)
        emit("")

    blob = ("\n".join(lines)).encode("utf-8", "replace")
    fh = open(OUT_FILE, "wb")
    try:
        fh.write(blob)
    finally:
        fh.close()
    print("written: %s (%d bytes)" % (OUT_FILE, len(blob)))


main()
