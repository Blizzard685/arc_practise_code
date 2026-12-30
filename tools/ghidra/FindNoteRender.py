# -*- coding: utf-8 -*-
# Ghidra post-script (Jython 2.7). ASCII-only output, binary file write.
#
# Purpose: locate where the engine picks a note texture, to judge whether
# per-note (per tap/hold) coloring is feasible.
#
# Strategy:
#   1. Find note-texture strings and the functions referencing them.
#   2. Find Logic*Note RTTI typeinfo objects, resolve their vtables,
#      and dump vtable slots (rendering is usually a virtual call).
#   Output: E:\arc-work\d3\ghidra_note_render.txt  (UTF-8, binary write)

import os

from ghidra.program.model.symbol import RefType

OUT_DIR = r"E:\arc-work\d3"
OUT_FILE = os.path.join(OUT_DIR, "ghidra_note_render.txt")

TEXTURE_NEEDLES = [
    "note_light", "note_conflict", "note_colorless",
    "note_mirai_light", "note_mirai_conflict", "note_sfx",
    "note.png", "note_dark.png", "note_hold", "note_hold_hi",
    "track_light", "track_black", "track_colorless",
    "tap_l", "tap_d", "sfx_l", "sfx_d",
    "particle/note", "img/note", "SpriteFrameCache",
]

RTTI_NEEDLES = [
    "LogicTapNote", "LogicHoldNote", "LogicArcNote",
    "LogicNote", "LogicFlickNote",
]

lines = []


def emit(s):
    text = str(s)
    lines.append(text)
    print(text)


def func_of(addr):
    f = getFunctionContaining(addr)
    if f is None:
        return "<no-func>"
    return "%s@%s" % (f.getName(), f.getEntryPoint())


def main():
    if not os.path.isdir(OUT_DIR):
        os.makedirs(OUT_DIR)

    ref_mgr = currentProgram.getReferenceManager()
    sym_table = currentProgram.getSymbolTable()
    listing = currentProgram.getListing()

    emit("program   = %s" % currentProgram.getName())
    emit("imagebase = %s" % currentProgram.getImageBase())
    emit("")

    # ---------- 1. texture strings -> referencing functions ----------
    emit("=" * 72)
    emit("SECTION 1: note texture strings -> referencing functions")
    emit("=" * 72)

    hits_by_needle = {}
    for d in listing.getDefinedData(True):
        if not d.hasStringValue():
            continue
        try:
            s = str(d.getValue())
        except Exception:
            continue
        for needle in TEXTURE_NEEDLES:
            if needle in s:
                hits_by_needle.setdefault(needle, []).append((d.getAddress(), s))

    if not hits_by_needle:
        emit("(!) no defined string data found")

    for needle in TEXTURE_NEEDLES:
        hits = hits_by_needle.get(needle)
        if not hits:
            continue
        emit("")
        emit("--- '%s' ---" % needle)
        for addr, s in hits:
            emit("  str @ %s  %s" % (addr, s))
            refs = list(ref_mgr.getReferencesTo(addr))
            if not refs:
                emit("      (no xref)")
            for ref in refs:
                emit("      xref from %s  [%s]  in %s" % (
                    ref.getFromAddress(), ref.getReferenceType(),
                    func_of(ref.getFromAddress())))

    # ---------- 2. RTTI typeinfo -> vtable ----------
    emit("")
    emit("=" * 72)
    emit("SECTION 2: Logic*Note RTTI typeinfo and vtables")
    emit("=" * 72)

    for needle in RTTI_NEEDLES:
        emit("")
        emit("--- '%s' ---" % needle)
        name_syms = []
        for sym in sym_table.getAllSymbols(True):
            if needle in sym.getName():
                name_syms.append(sym)
        if not name_syms:
            emit("  (no symbol match)")
        for sym in name_syms[:10]:
            emit("  sym %s @ %s (%s)" % (sym.getName(), sym.getAddress(), sym.getSymbolType()))

        # vtable symbols are _ZTV<len><Name>
        vtv = "_ZTV%d%s" % (len(needle), needle)
        vt_syms = [s for s in sym_table.getAllSymbols(True)
                   if vtv in s.getName() or ("_ZTV" in s.getName() and needle in s.getName())]
        if vt_syms:
            emit("  -> vtable symbol candidates:")
            for vs in vt_syms[:6]:
                emit("     %s @ %s" % (vs.getName(), vs.getAddress()))
                va = vs.getAddress()
                # dump first 12 vtable slots (pointer-sized)
                emit("       first slots:")
                for i in range(12):
                    try:
                        slot = va.add(i * 8)
                        pv = getLong(slot) & 0xFFFFFFFFFFFFFFFF
                        tgt = toAddr(pv)
                        emit("         [%2d] %s -> 0x%X  %s" % (
                            i, slot, pv, func_of(tgt)))
                    except Exception as e:
                        emit("         [%2d] <unreadable: %s>" % (i, e))
        else:
            emit("  -> no _ZTV symbol found for this class")

    # ---------- 3. stats ----------
    emit("")
    emit("=" * 72)
    emit("SECTION 3: stats")
    emit("=" * 72)
    n = 0
    for _ in currentProgram.getFunctionManager().getFunctions(True):
        n += 1
    emit("functions recognized = %d" % n)

    blob = ("\n".join(lines)).encode("utf-8", "replace")
    fh = open(OUT_FILE, "wb")
    try:
        fh.write(blob)
    finally:
        fh.close()
    print("written: %s (%d bytes)" % (OUT_FILE, len(blob)))


main()
