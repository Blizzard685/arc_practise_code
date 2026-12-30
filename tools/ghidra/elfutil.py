#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""elfutil.py —— 只读 ELF 小工具（给 ARC 反汇编分析用）。

功能：
  python elfutil.py phdr                     # 打印 program headers / section headers
  python elfutil.py findptr 0x1234 [--limit N] [--align 8]   # 找所有等于该值的 8 字节小端
  python elfutil.py findptr32 0x1234
  python elfutil.py at <va> <n>              # dump n 字节
  python elfutil.py cstr <va>                # 读 C 字符串
  python elfutil.py findstr <text>           # 找字符串出现位置(报告 VA)
"""
import struct
import sys

SO = r"D:\arc-work\re\libcocos2dcpp.so"


class Elf:
    def __init__(self, path=SO):
        self.data = open(path, "rb").read()
        d = self.data
        assert d[:4] == b"\x7fELF"
        self.is64 = d[4] == 2
        self.le = d[5] == 1
        e_phoff = struct.unpack_from("<Q", d, 0x20)[0]
        e_shoff = struct.unpack_from("<Q", d, 0x28)[0]
        e_phentsize = struct.unpack_from("<H", d, 0x36)[0]
        e_phnum = struct.unpack_from("<H", d, 0x38)[0]
        e_shentsize = struct.unpack_from("<H", d, 0x3A)[0]
        e_shnum = struct.unpack_from("<H", d, 0x3C)[0]
        e_shstrndx = struct.unpack_from("<H", d, 0x3E)[0]
        self.phdrs = []
        for i in range(e_phnum):
            o = e_phoff + i * e_phentsize
            p_type, p_flags = struct.unpack_from("<II", d, o)
            p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = \
                struct.unpack_from("<QQQQQQ", d, o + 8)
            self.phdrs.append(dict(type=p_type, flags=p_flags, off=p_offset,
                                   va=p_vaddr, filesz=p_filesz, memsz=p_memsz, align=p_align))
        self.shdrs = []
        self.shnames = b""
        if e_shoff:
            strs = struct.unpack_from("<IIQQQQIIQQ", d, e_shoff + e_shstrndx * e_shentsize)
            shstr_off = strs[4]
            for i in range(e_shnum):
                o = e_shoff + i * e_shentsize
                name, typ, flags, addr, off, size, link, info, align, entsize = \
                    struct.unpack_from("<IIQQQQIIQQ", d, o)
                nm = self._cstr_at_off(shstr_off + name)
                self.shdrs.append(dict(name=nm, type=typ, flags=flags, addr=addr,
                                       off=off, size=size))

    def _cstr_at_off(self, off):
        e = self.data.find(b"\x00", off)
        return self.data[off:e].decode("ascii", "replace")

    def va2off(self, va):
        for p in self.phdrs:
            if p["type"] == 1 and p["va"] <= va < p["va"] + p["filesz"]:
                return p["off"] + (va - p["va"])
        return None

    def off2va(self, off):
        for p in self.phdrs:
            if p["type"] == 1 and p["off"] <= off < p["off"] + p["filesz"]:
                return p["va"] + (off - p["off"])
        return None

    def sec_of(self, va):
        for s in self.shdrs:
            if s["addr"] and s["addr"] <= va < s["addr"] + s["size"]:
                return s
        return None

    def read(self, va, n):
        o = self.va2off(va)
        return self.data[o:o + n] if o is not None else None

    def cstr(self, va):
        b = self.read(va, 256)
        if not b:
            return None
        e = b.find(b"\x00")
        return b[:e].decode("utf-8", "replace")

    def findptr(self, val, limit=64, width=8):
        pat = struct.pack("<Q" if width == 8 else "<I", val)
        out = []
        start = 0
        while len(out) < limit:
            i = self.data.find(pat, start)
            if i < 0:
                break
            out.append(i)
            start = i + 1
        return [(self.off2va(i), i) for i in out]

    # ---------- 重定位（本库 .data.rel.ro 里的指针全是 R_AARCH64_RELATIVE，
    #            文件内容为 0，必须从 .rela.dyn 的 addend 取真实值） ----------
    def load_relocs(self):
        if getattr(self, "_relocs", None) is not None:
            return self._relocs
        d = self.data
        out = {}          # target_va -> value(addend)
        rel_plt = {}      # target_va -> symbol name (R_AARCH64_JUMP_SLOT)
        dynsym_off = dynstr_off = None
        for s in self.shdrs:
            if s["name"] == ".dynsym":
                dynsym_off = s["off"]
            if s["name"] == ".dynstr":
                dynstr_off = s["off"]
        for s in self.shdrs:
            if not s["name"].startswith(".rela"):
                continue
            n = s["size"] // 24
            for i in range(n):
                o = s["off"] + i * 24
                r_off, r_info, r_add = struct.unpack_from("<QQq", d, o)
                rtype = r_info & 0xFFFFFFFF
                rsym = r_info >> 32
                if rtype == 1027:          # R_AARCH64_RELATIVE
                    out[r_off] = r_add
                elif rtype == 1026:        # R_AARCH64_JUMP_SLOT
                    if dynsym_off is not None:
                        st_name = struct.unpack_from("<I", d, dynsym_off + rsym * 24)[0]
                        nm = self._cstr_at_off(dynstr_off + st_name)
                        rel_plt[r_off] = nm
                elif rtype == 1025:        # R_AARCH64_GLOB_DAT
                    if dynsym_off is not None:
                        st_name = struct.unpack_from("<I", d, dynsym_off + rsym * 24)[0]
                        nm = self._cstr_at_off(dynstr_off + st_name)
                        out[r_off] = nm    # 值 = 符号名（导入）
        self._relocs = out
        self._jmpslots = rel_plt
        return out

    def ptr_at(self, va):
        """读某个 VA 处的 8 字节指针：优先重定位表，其次文件内容。"""
        r = self.load_relocs()
        if va in r:
            return r[va]
        b = self.read(va, 8)
        if b is None or len(b) < 8:
            return None
        return struct.unpack("<Q", b)[0]

    def findptr(self, val, limit=64, width=8):
        """返回 [(loc_va, source)]，source 为 'rela' 或 'file'。"""
        out = []
        r = self.load_relocs()
        for loc, v in r.items():
            if v == val:
                out.append((loc, "rela"))
        if width == 8:
            pat = struct.pack("<Q", val)
        else:
            pat = struct.pack("<I", val)
        start = 0
        seen = set(loc for loc, _ in out)
        while len(out) < limit * 4:
            i = self.data.find(pat, start)
            if i < 0:
                break
            start = i + 1
            va = self.off2va(i)
            if va is None or va in seen:
                continue
            out.append((va, "file"))
        out.sort()
        return out[:limit]

    def findstr(self, s, limit=64):
        if isinstance(s, str):
            s = s.encode()
        out = []
        start = 0
        while len(out) < limit:
            i = self.data.find(s, start)
            if i < 0:
                break
            out.append((self.off2va(i), i))
            start = i + 1
        return out


def main(argv):
    e = Elf()
    if not argv:
        print(__doc__)
        return 0
    cmd = argv[0]
    if cmd == "phdr":
        for p in e.phdrs:
            print("PH type=%d flags=%d off=0x%x va=0x%x filesz=0x%x memsz=0x%x" %
                  (p["type"], p["flags"], p["off"], p["va"], p["filesz"], p["memsz"]))
        print("--- sections ---")
        for s in e.shdrs:
            print("%-20s addr=0x%08x off=0x%08x size=0x%x" % (s["name"], s["addr"], s["off"], s["size"]))
        return 0
    if cmd == "findptr":
        val = int(argv[1], 16)
        lim = 64
        if "--limit" in argv:
            lim = int(argv[argv.index("--limit") + 1])
        for va, src in e.findptr(val, lim):
            sec = e.sec_of(va)
            print("loc VA 0x%08x [%s] sec=%s  -> 0x%x" % (va, src, sec["name"] if sec else "?", val))
        return 0
    if cmd == "vtable":
        # 给定 RTTI 名字串地址，找 _ZTI（它的 name 字段指向该串），再找 vtable
        nameva = int(argv[1], 16)
        for loc, src in e.findptr(nameva, 16):
            sec = e.sec_of(loc)
            if sec and sec["name"] not in (".data.rel.ro", ".data"):
                continue
            ti = loc - 8      # _ZTI 结构: [0]=vtable of __class_type_info, [8]=name
            print("== typeinfo @ 0x%08x (name field @0x%08x, %s)" % (ti, loc, src))
            print("   ti->vptr = 0x%x (%s)" % (e.ptr_at(ti),
                  e.cstr(0x4a8e8 + 0) if False else ""))
            for vl, vs in e.findptr(ti, 16):
                print("   vtable typeinfo slot @ 0x%08x [%s]; offset-to-top=0x%x" %
                      (vl, vs, e.ptr_at(vl - 8) or 0))
                for k in range(1, 12):
                    f = e.ptr_at(vl + 8 * k)
                    print("      vfn[%d] @0x%08x = 0x%x" % (k - 1, vl + 8 * k, f if f else 0))
        return 0
    if cmd == "findptr32":
        val = int(argv[1], 16)
        for va, off in e.findptr(val, 64, width=4):
            sec = e.sec_of(va)
            print("VA 0x%08x (off 0x%x) sec=%s" % (va, off, sec["name"] if sec else "?"))
        return 0
    if cmd == "at":
        va = int(argv[1], 16)
        n = int(argv[2]) if len(argv) > 2 else 64
        b = e.read(va, n)
        print("VA 0x%08x:" % va, b.hex())
        for i in range(0, len(b), 8):
            w = struct.unpack_from("<Q", b + b"\x00" * 8, i)[0]
            print("  +0x%02x: 0x%016x" % (i, w))
        return 0
    if cmd == "cstr":
        print(e.cstr(int(argv[1], 16)))
        return 0
    if cmd == "findstr":
        for va, off in e.findstr(argv[1]):
            sec = e.sec_of(va)
            print("VA 0x%08x (off 0x%x) sec=%s" % (va, off, sec["name"] if sec else "?"))
        return 0
    print("unknown cmd", cmd)
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
