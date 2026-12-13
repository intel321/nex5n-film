"""Thumb BL/BLX call sites of given addresses.   python bl_to.py <elf> <hex addr>..."""
import struct, sys
from elftools.elf.elffile import ELFFile
path = sys.argv[1]; want = {int(a, 16) for a in sys.argv[2:]}
data = open(path, "rb").read(); elf = ELFFile(open(path, "rb"))
for s in elf.iter_segments():
    if s["p_type"] != "PT_LOAD" or not s["p_flags"] & 1:
        continue
    po, va, sz = s["p_offset"], s["p_vaddr"], s["p_filesz"]
    for o in range(0, sz - 4, 2):
        h1, h2 = struct.unpack_from("<HH", data, po + o)
        if (h1 & 0xF800) != 0xF000 or (h2 & 0xC000) != 0xC000:
            continue
        S = (h1 >> 10) & 1; j1, j2 = (h2 >> 13) & 1, (h2 >> 11) & 1
        imm = (S << 24) | ((1 - (j1 ^ S)) << 23) | ((1 - (j2 ^ S)) << 22) | ((h1 & 0x3FF) << 12) | ((h2 & 0x7FF) << 1)
        if S: imm -= 1 << 25
        pc = va + o + 4
        t = ((pc & ~3) + imm) if not h2 & 0x1000 else pc + imm
        if t in want:
            print(f"call to 0x{t:x} at 0x{va + o:x}")
