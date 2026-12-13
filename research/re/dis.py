"""Disassemble Thumb (or ARM) code (run in the nex5n-re:1 image) in an ELF between two addresses, labelling literal loads with
their values and the strings or symbols they point to, and calls with their targets' names.

    python dis.py <elf> <start hex> <end hex> [--arm]
"""
import bisect
import re
import struct
import subprocess
import sys

from capstone import CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB, Cs
from elftools.elf.elffile import ELFFile
from elftools.elf.relocation import RelocationSection

path, start, end = sys.argv[1], int(sys.argv[2], 16), int(sys.argv[3], 16)
data = open(path, "rb").read()
elf = ELFFile(open(path, "rb"))
segs = [(s["p_offset"], s["p_vaddr"], s["p_filesz"]) for s in elf.iter_segments()
        if s["p_type"] == "PT_LOAD"]


def va2off(v):
    for po, va, sz in segs:
        if va <= v < va + sz:
            return po + v - va


syms = {}
for sec in elf.iter_sections():
    if sec.header["sh_type"] in ("SHT_SYMTAB", "SHT_DYNSYM"):
        for s in sec.iter_symbols():
            if s["st_value"] and s.name:
                syms[s["st_value"] & ~1] = s.name
# PLT: map each PLT stub to the imported name via .rel.plt (R_ARM_JUMP_SLOT) and the GOT slot
got2name = {}
dynsym = elf.get_section_by_name(".dynsym")
for sec in elf.iter_sections():
    if isinstance(sec, RelocationSection):
        for r in sec.iter_relocations():
            if r["r_info_sym"]:
                got2name[r["r_offset"]] = dynsym.get_symbol(r["r_info_sym"]).name
plt = elf.get_section_by_name(".plt")
if plt:
    # PLT entries: Thumb "bx pc; nop", then ARM add ip,pc,#X; add ip,ip,#Y; ldr pc,[ip,#Z]!
    # (16 bytes). The GOT slot is the stub + 8 + X + Y + Z.
    pa, ps = plt["sh_addr"], plt["sh_size"]
    cs = Cs(CS_ARCH_ARM, CS_MODE_ARM)
    cs.detail = True
    for a in range(pa, pa + ps, 4):
        ins = list(cs.disasm(data[va2off(a):va2off(a) + 12], a))
        if len(ins) != 3 or ins[2].mnemonic != "ldr":
            continue
        v = a + 8
        for i in ins:
            op = i.operands[-1] if i.operands else None
            v += op.imm if op is not None and op.type == 2 else (op.mem.disp if op is not None and op.type == 3 else 0)
        if v in got2name:
            syms[a] = got2name[v] + "@plt"
names = {}


def name(v):
    n = syms.get(v & ~1)
    if not n:
        return None
    if n not in names:
        names[n] = subprocess.run(["arm-linux-gnueabi-c++filt", n.replace("@plt", "")],
                                  capture_output=True, text=True).stdout.strip() + ("@plt" if n.endswith("@plt") else "")
    return names[n]


def string_at(v):
    o = va2off(v)
    if o is None:
        return None
    s = data[o:o + 80].split(b"\0")[0]
    if len(s) >= 4 and all(32 <= c < 127 or c in (9, 10) for c in s):
        return s.decode().replace("\n", "\\n")


md = Cs(CS_ARCH_ARM, CS_MODE_ARM if "--arm" in sys.argv else CS_MODE_THUMB)
md.skipdata = True
code = data[va2off(start):va2off(end)]
for ins in md.disasm(code, start):
    note = ""
    if name(ins.address):
        print(f"\n{name(ins.address)}:")
    m = re.search(r"\[pc, #(0x[0-9a-f]+|\d+)\]", ins.op_str)
    if ins.mnemonic.startswith("ldr") and m:
        lit = ((ins.address + (8 if "--arm" in sys.argv else 4)) & ~3) + int(m.group(1), 0)
        o = va2off(lit)
        if o is not None:
            v = struct.unpack_from("<I", data, o)[0]
            note = f"  ; =0x{v:x}"
            s = string_at(v) or (name(v) and "&" + name(v))
            if s:
                note += f' "{s}"' if not s.startswith("&") else " " + s
    m = re.match(r"#(0x[0-9a-f]+)", ins.op_str)
    if ins.mnemonic in ("bl", "blx", "b.w", "b") and m:
        n = name(int(m.group(1), 16))
        if n:
            note = f"  ; {n}"
    print(f"  {ins.address:08x}  {ins.mnemonic:8s} {ins.op_str}{note}")
