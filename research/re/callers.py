"""(nex5n-re:1 image.) Find Thumb/ARM call sites of an imported function (by mangled-name substring) in a shared library.

    python callers.py <elf> <name substring>
"""
import bisect
import struct
import subprocess
import sys

from capstone import CS_ARCH_ARM, CS_MODE_ARM, Cs
from elftools.elf.elffile import ELFFile
from elftools.elf.relocation import RelocationSection

path, want = sys.argv[1], sys.argv[2]
data = open(path, "rb").read()
elf = ELFFile(open(path, "rb"))
segs = [(s["p_offset"], s["p_vaddr"], s["p_filesz"], s["p_flags"]) for s in elf.iter_segments()
        if s["p_type"] == "PT_LOAD"]


def va2off(v):
    for po, va, sz, _ in segs:
        if va <= v < va + sz:
            return po + v - va


dynsym = elf.get_section_by_name(".dynsym")
slots = {}
for sec in elf.iter_sections():
    if isinstance(sec, RelocationSection) and sec.name == ".rel.plt":
        for r in sec.iter_relocations():
            n = dynsym.get_symbol(r["r_info_sym"]).name
            if want in n:
                slots[r["r_offset"]] = n
print("GOT slots:", {hex(k): v for k, v in slots.items()})

plt = elf.get_section_by_name(".plt")
pa, ps = plt["sh_addr"], plt["sh_size"]
cs = Cs(CS_ARCH_ARM, CS_MODE_ARM)
cs.detail = True
stubs = {}
for a in range(pa, pa + ps, 4):
    ins = list(cs.disasm(data[va2off(a):va2off(a) + 12], a))
    if len(ins) != 3:
        continue
    v = a + 8
    for i in ins:
        if i.operands and i.operands[-1].type == 2:     # immediate (add ip, ..., #imm)
            v += i.operands[-1].imm
        elif i.operands and i.operands[-1].type == 3:   # memory (ldr pc, [ip, #disp]!)
            v += i.operands[-1].mem.disp
    if v in slots:
        stubs[a] = slots[v]
print("PLT stubs:", {hex(k): v for k, v in stubs.items()})
# linker veneers: an ARM "b <stub>" (or Thumb prefix "bx pc; nop" at stub-4) that calls are routed through
for a, n in list(stubs.items()):
    stubs[a - 4] = n + " (thumb prefix)"
for po, va, sz, fl in segs:
    if not fl & 1:
        continue
    for o in range(0, sz - 4, 4):
        w = struct.unpack_from("<I", data, po + o)[0]
        if (w >> 24) == 0xEA:
            imm = w & 0xFFFFFF
            if imm & 0x800000:
                imm -= 1 << 24
            t = va + o + 8 + imm * 4
            if t in stubs and (va + o) not in stubs:
                stubs[va + o] = stubs[t] + " (veneer)"
                print(f"veneer at 0x{va + o:x} -> 0x{t:x}")

funcs = []
for s in dynsym.iter_symbols():
    if s["st_info"]["type"] == "STT_FUNC" and s["st_value"] and s["st_shndx"] != "SHN_UNDEF":
        funcs.append((s["st_value"] & ~1, s.name))
funcs.sort()
starts = [f[0] for f in funcs]

for po, va, sz, fl in segs:
    if not fl & 1:
        continue
    for o in range(0, sz - 4, 2):
        h1, h2 = struct.unpack_from("<HH", data, po + o)
        if (h1 & 0xF800) != 0xF000 or (h2 & 0xC000) != 0xC000:
            continue
        s = (h1 >> 10) & 1
        j1, j2 = (h2 >> 13) & 1, (h2 >> 11) & 1
        i1, i2 = 1 - (j1 ^ s), 1 - (j2 ^ s)
        imm = (s << 24) | (i1 << 23) | (i2 << 22) | ((h1 & 0x3FF) << 12) | ((h2 & 0x7FF) << 1)
        if s:
            imm -= 1 << 25
        pc = va + o + 4
        tgt = ((pc & ~3) + imm) if (h2 & 0x1000) == 0 else pc + imm      # BLX vs BL
        if tgt in stubs:
            i = bisect.bisect_right(starts, va + o) - 1
            fn = funcs[i][1] if i >= 0 else "?"
            fn = subprocess.run(["arm-linux-gnueabi-c++filt", fn], capture_output=True,
                                text=True).stdout.strip()
            print(f"call at 0x{va + o:x}  (after exported {fn} @0x{funcs[i][0]:x})")
