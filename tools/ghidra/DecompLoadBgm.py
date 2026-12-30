# -*- coding: utf-8 -*-
"""Ghidra 无头脚本：反编译 AudioProviderFMODAndroid::loadBGM，看它为什么拒绝 .wav。

用法（见 tools/ghidra/README 或 D3 报告）:
  analyzeHeadPassword 略 —— 直接:
  D:\\ghidra_10.4_PUBLIC\\support\\analyzeHeadless.bat <proj> ArcHost -process host_cocos.so \
      -noanalysis -scriptPath tools\\ghidra -postScript DecompLoadBgm.py
"""
# -*- coding: utf-8 -*-
# Ghidra 的 Jython 需要 ASCII 输出
import re

from ghidra.app.decompiler import DecompInterface
from ghidra.util.task import ConsoleTaskMonitor

TARGETS = [
    "_ZN24AudioProviderFMODAndroid7loadBGMEPKci",
]


def decompile(func, iface, monitor, limit=400):
    res = iface.decompileFunction(func, 60, monitor)
    if not res or not res.decompileCompleted():
        return "// decompile failed"
    text = res.getDecompiledFunction().getC()
    lines = text.split("\n")
    return "\n".join(lines[:limit])


def main():
    program = currentProgram
    symbol_table = program.getSymbolTable()
    listing = program.getListing()
    iface = DecompInterface()
    iface.openProgram(program)
    monitor = ConsoleTaskMonitor()

    for name in TARGETS:
        syms = symbol_table.getSymbols(name)
        found = False
        for sym in syms:
            addr = sym.getAddress()
            func = listing.getFunctionAt(addr)
            if func is None:
                func = listing.getFunctionContaining(addr)
            print("=== %s @ %s" % (name, addr))
            if func is None:
                print("   (no function)")
                continue
            found = True
            print(decompile(func, iface, monitor))
        if not found:
            print("=== %s: symbol not found; trying contains search" % name)

    # 顺带把 .ogg / .wav 字符串的引用打出来
    for needle in (".ogg", ".wav", "ogg", "wav"):
        print("=== strings containing %r ===" % needle)
        di = program.getListing().getDefinedData(True)
        count = 0
        for d in di:
            v = d.getValue()
            if v is None:
                continue
            s = str(v)
            if needle in s and len(s) < 64:
                print("   %s  %r" % (d.getAddress(), s))
                count += 1
                if count > 20:
                    break


main()
