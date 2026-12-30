#!/usr/bin/env python3
"""Print a function window out of an objdump -d listing of the engine binary.

Addresses in the listing are in the same coordinate system as the offsets pinned in
`vendor/ArcHelperModule/src/game/GameProfile.hpp` and `docs/offsets/`.

objdump splits `adrp xN, 0xPAGE` and `add xN, xN, #IMM` onto separate lines, so an
absolute address like 0x1b0b4e8 will NOT be found by grepping for it -- compose the
page and the immediate yourself.

Usage:
    python RE/disasm_window.py <listing.txt> <hex-address> [max-instructions]
"""
import re
import sys

LINE = re.compile(r"^\s*([0-9a-f]+):\s+([0-9a-f ]+?)\s*\t(.*)$")


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    path, start = sys.argv[1], int(sys.argv[2], 16)
    limit = int(sys.argv[3]) if len(sys.argv) > 3 else 400
    out, last = [], None
    with open(path, "r", encoding="utf-8", errors="replace") as handle:
        for row in handle:
            m = LINE.match(row)
            if not m:
                continue
            addr = int(m.group(1), 16)
            if addr < start:
                continue
            # A gap larger than one instruction means the function ended.
            if last is not None and addr - last > 0x80:
                break
            out.append("%08x: %s" % (addr, m.group(3).strip()))
            last = addr
            if len(out) >= limit:
                break
    print("\n".join(out))


if __name__ == "__main__":
    main()
