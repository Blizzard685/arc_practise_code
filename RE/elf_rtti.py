#!/usr/bin/env python3
"""Reconstruct a class's vtable from an ARM64 ELF's relocations.

Why this is not "just read the pointers": in libcocos2dcpp.so the vtable slots are
ZERO in the file. They are filled at load time by R_AARCH64_RELATIVE entries in
.rela.dyn, so reading the bytes at a vtable address gives you 0 and a search for
"some function address as a byte pattern" hits an unrelated relocation record.
Everything here goes through the relocation table instead.

Usage:
    python RE/elf_rtti.py <engine.so> [ClassName ...]
"""
import struct
import sys


def sections(data):
    e_shoff = struct.unpack_from("<Q", data, 0x28)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 0x3A)
    secs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        name, typ, flags, addr, offset, size, link, info, align, entsize = \
            struct.unpack_from("<IIQQQQIIQQ", data, off)
        secs.append(dict(name=name, addr=addr, offset=offset, size=size))
    shstr = secs[e_shstrndx]
    table = data[shstr["offset"]:shstr["offset"] + shstr["size"]]

    def label(i):
        end = table.find(b"\0", i)
        return table[i:end].decode("latin1")

    by = {}
    for s in secs:
        by.setdefault(label(s["name"]), s)
    return by


def relative_relocs(data, sec):
    """offset -> addend for every R_AARCH64_RELATIVE (type 1027) entry."""
    out = {}
    for i in range(sec["size"] // 24):
        r_off, r_info, r_add = struct.unpack_from("<QQq", data, sec["offset"] + i * 24)
        if (r_info & 0xFFFFFFFF) == 1027:
            out[r_off] = r_add
    return out


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    with open(sys.argv[1], "rb") as handle:
        data = handle.read()
    secs = sections(data)
    rodata, rela = secs[".rodata"], secs[".rela.dyn"]
    blob = data[rodata["offset"]:rodata["offset"] + rodata["size"]]
    relocs = relative_relocs(data, rela)
    by_addend = {}
    for off, add in relocs.items():
        by_addend.setdefault(add, []).append(off)
    print("R_AARCH64_RELATIVE entries: %d" % len(relocs), file=sys.stderr)

    def string_va(s):
        i = blob.find(s.encode() + b"\0")
        return None if i < 0 else rodata["addr"] + i

    for cls in sys.argv[2:]:
        # Itanium ABI mangles a name as <len><name>; the typeinfo's +0x08 holds that.
        name_va = string_va("%d%s" % (len(cls), cls))
        print("== %s" % cls)
        if name_va is None:
            print("   typeinfo name not found in .rodata")
            continue
        for name_slot in by_addend.get(name_va, []):
            ti = name_slot - 8
            for vtable in by_addend.get(ti, []):
                vptr = vtable + 8
                slots, a = [], vptr
                while a in relocs and len(slots) < 64:
                    slots.append(relocs[a])
                    a += 8
                print("   vptr %#x  slots=%d" % (vptr, len(slots)))
                for k, fn in enumerate(slots):
                    print("     [%2d] %#x" % (k, fn))


if __name__ == "__main__":
    main()
