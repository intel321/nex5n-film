"""Find code that loads given 32-bit constants from literal pools (ARMv6: no movw/movt), name the
function it sits in, and optionally disassemble it.

    python xref.py <elf> <hex const>... [--dis N]   (N = instructions around each hit)
"""
import bisect
import struct
import subprocess
import sys

from capstone import CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB, Cs
from elftools.elf.elffile import ELFFile

args = [a for a in sys.argv[1:] if not a.startswith("--")]
dis_n = int(sys.argv[sys.argv.index("--dis") + 1]) if "--dis" in sys.argv else 0
if dis_n:
    args = [a for a in args if a != str(dis_n)]
path, consts = args[0], [int(c, 16) for c in args[1:]]

f = open(path, "rb")
elf = ELFFile(f)
data = open(path, "rb").read()
segs = [(s["p_offset"], s["p_vaddr"], s["p_filesz"], s["p_flags"]) for s in elf.iter_segments()
        if s["p_type"] == "PT_LOAD"]


def off2va(o):
    for po, va, sz, _ in segs:
        if po <= o < po + sz:
            return va + o - po


def va2off(v):
    for po, va, sz, _ in segs:
        if va <= v < va + sz:
            return po + v - va


funcs = []
for sec in elf.iter_sections():
    if sec.header["sh_type"] in ("SHT_SYMTAB", "SHT_DYNSYM"):
        for s in sec.iter_symbols():
            if s["st_info"]["type"] == "STT_FUNC" and s["st_value"]:
                funcs.append((s["st_value"] & ~1, s["st_size"], s.name))
funcs = sorted(set(funcs))
starts = [x[0] for x in funcs]
names = {}


def demangle(n):
    if n not in names:
        names[n] = subprocess.run(["arm-linux-gnueabi-c++filt", n], capture_output=True,
                                  text=True).stdout.strip()
    return names[n]


def func_of(va):
    i = bisect.bisect_right(starts, va) - 1
    if i < 0:
        return None
    s, sz, n = funcs[i]
    return (s, sz, demangle(n)) if (sz == 0 or va < s + sz) else (s, sz, demangle(n) + " (past end)")


text = [(po, va, sz) for po, va, sz, fl in segs if fl & 1]
cs_arm, cs_thumb = Cs(CS_ARCH_ARM, CS_MODE_ARM), Cs(CS_ARCH_ARM, CS_MODE_THUMB)

for c in consts:
    pat = struct.pack("<I", c)
    lits, o = [], data.find(pat)
    while o >= 0:
        if o % 4 == 0 and off2va(o) is not None:
            lits.append(off2va(o))
        o = data.find(pat, o + 1)
    print(f"== 0x{c:08x}: literal at {', '.join(hex(v) for v in lits) or 'none'}")
    for lit in lits:
        for po, va, sz in text:
            # ARM: ldr rd, [pc, #+-imm12]; pc = insn + 8; pool within 4 KB before... after
            lo, hi = max(va, lit - 4096 - 8), min(va + sz, lit + 4096)
            for iva in range(lo & ~3, hi, 4):
                w = struct.unpack_from("<I", data, va2off(iva))[0]
                if (w & 0x0F7F0000) == 0x051F0000:          # LDR (literal), any cond, U either
                    imm = w & 0xFFF
                    tgt = iva + 8 + (imm if w & 0x00800000 else -imm)
                    if tgt == lit:
                        fn = func_of(iva)
                        print(f"  ARM  ldr r{(w >> 12) & 15} at 0x{iva:x} in "
                              f"{fn[2] if fn else '?'} @0x{fn[0]:x}" if fn else f"  ARM at 0x{iva:x}")
                        if dis_n:
                            s0 = max(va, iva - 4 * dis_n)
                            code = data[va2off(s0):va2off(s0) + 8 * dis_n]
                            for ins in cs_arm.disasm(code, s0):
                                mark = "  <==" if ins.address == iva else ""
                                print(f"      {ins.address:08x}  {ins.mnemonic:8s} {ins.op_str}{mark}")
            # Thumb-1: ldr rd, [pc, #imm8*4]; pc = (insn + 4) & ~3
            for iva in range(max(va, lit - 1024) & ~1, min(va + sz, lit), 2):
                h = struct.unpack_from("<H", data, va2off(iva))[0]
                if (h & 0xF800) == 0x4800 and ((iva + 4) & ~3) + (h & 0xFF) * 4 == lit:
                    fn = func_of(iva)
                    print(f"  THUMB ldr r{(h >> 8) & 7} at 0x{iva:x} in {fn[2] if fn else '?'}")
