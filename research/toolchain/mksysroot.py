#!/usr/bin/env python3
"""Assemble a sysroot for the NEX-5N (firmware 1.00) from the NAND dump.

Runs inside nex5n-arm:1 (see mksysroot.sh). It re-reads the two file system
images with fwtool's readers instead of using the Windows-side *_unpacked
folders, because those lost every symlink (fwtool's writeFileTree only writes
directories and regular files):

  root fs  axfs  nflasha3_unpacked_unpacked/initrd.img  ->  <sysroot>/
  /usr     ext2  nflasha8_unpacked                      ->  <sysroot>/usr/

Symlinks are written as real symlinks (Docker Desktop emulates them on a
Windows bind mount; they also work in a Docker volume). Device nodes, fifos
and sockets are skipped. Afterwards every ELF's PT_INTERP and DT_NEEDED are
resolved against the loader's search path, and any name still missing gets a
fix-up symlink, listed in <sysroot>/SYSROOT-FIXES.txt.

usage: mksysroot.py <fwtool dir> <dump dir (nflasha_unpacked)> <sysroot>
"""
import os, stat, sys, shutil

fwtool_dir, dump, out = sys.argv[1:4]
sys.path.insert(0, fwtool_dir)
from fwtool.archive import axfs, ext2  # noqa: E402

from elftools.elf.elffile import ELFFile  # noqa: E402
from elftools.elf.dynamic import DynamicSection  # noqa: E402

IMAGES = [
    (axfs.readAxfs, 'nflasha3_unpacked_unpacked/initrd.img', ''),
    (ext2.readExt2, 'nflasha8_unpacked', 'usr'),
]
# Sony's sonyld.so (NetBSD ld.elf_so derived) tries /etc/ld.so.cache (absent
# on the camera), then /lib, then /usr/lib (seen with qemu -strace).
SEARCH = ['lib', 'usr/lib']


def extract(reader, image, prefix, counts):
    with open(os.path.join(dump, image), 'rb') as f:
        for uf in reader(f):
            rel = uf.path.lstrip('/')
            dst = os.path.join(out, prefix, rel) if rel else os.path.join(out, prefix)
            mode = uf.mode
            if stat.S_ISDIR(mode):
                os.makedirs(dst, exist_ok=True)
                counts['dir'] += 1
                continue
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            if os.path.lexists(dst):
                os.remove(dst)
            if stat.S_ISLNK(mode):
                target = uf.contents.read().decode('latin-1')
                os.symlink(target, dst)
                counts['link'] += 1
            elif stat.S_ISREG(mode):
                with open(dst, 'wb') as o:
                    shutil.copyfileobj(uf.contents, o)
                os.chmod(dst, stat.S_IMODE(mode) | 0o200)
                counts['file'] += 1
            else:
                counts['skipped (dev/fifo/sock)'] += 1


def elf_info(path):
    """(interp, [needed], soname) or None if not an ELF."""
    try:
        with open(path, 'rb') as f:
            if f.read(4) != b'\x7fELF':
                return None
            f.seek(0)
            e = ELFFile(f)
            interp = None
            for seg in e.iter_segments():
                if seg['p_type'] == 'PT_INTERP':
                    interp = seg.get_interp_name()
            needed, soname = [], None
            for sec in e.iter_sections():
                if isinstance(sec, DynamicSection):
                    for t in sec.iter_tags():
                        if t.entry.d_tag == 'DT_NEEDED':
                            needed.append(t.needed)
                        elif t.entry.d_tag == 'DT_SONAME':
                            soname = t.soname
            return interp, needed, soname
    except Exception:
        return None


def in_root(p):
    """Resolve an absolute camera path inside the sysroot (follows links)."""
    return os.path.join(out, os.path.normpath(p).lstrip('/'))


def main():
    os.makedirs(out, exist_ok=True)
    for reader, image, prefix in IMAGES:
        counts = {'dir': 0, 'file': 0, 'link': 0, 'skipped (dev/fifo/sock)': 0}
        extract(reader, image, prefix, counts)
        print(f'{image} -> /{prefix}: {counts}')

    # Scan every ELF; collect what it asks for and what each lib calls itself.
    elves, sonames = {}, {}
    for dirpath, _, files in os.walk(out):
        for fn in files:
            p = os.path.join(dirpath, fn)
            if os.path.islink(p):
                continue
            info = elf_info(p)
            if info:
                rel = os.path.relpath(p, out)
                elves[rel] = info
                if info[2]:
                    sonames.setdefault(info[2], []).append(rel)

    fixes = []

    def fix(link_rel, target_rel, why):
        link = os.path.join(out, link_rel)
        if os.path.lexists(link):
            return
        rel_target = os.path.relpath(os.path.join(out, target_rel), os.path.dirname(link))
        os.symlink(rel_target, link)
        fixes.append(f'/{link_rel} -> {rel_target}   ({why})')

    # 1. PT_INTERP, e.g. /lib/libsonyld.so (file is lib/sonyld.so, SONAME libsonyld.so)
    for rel, (interp, needed, _) in sorted(elves.items()):
        if interp and not os.path.exists(in_root(interp)):
            base = os.path.basename(interp)
            if base in sonames:
                fix(os.path.normpath(interp).lstrip('/'), sonames[base][0], f'PT_INTERP of {rel}')
    # 2. DT_NEEDED, by SONAME (e.g. libsonystdc++.so.6 -> .6.0.10)
    missing = set()
    for rel, (interp, needed, _) in sorted(elves.items()):
        for n in needed:
            if any(os.path.exists(os.path.join(out, d, n)) for d in SEARCH):
                continue
            if n in sonames:
                tgt = sonames[n][0]
                fix(os.path.join(os.path.dirname(tgt), n), tgt, f'DT_NEEDED of {rel}')
            else:
                missing.add((n, rel))

    with open(os.path.join(out, 'SYSROOT-FIXES.txt'), 'w') as f:
        f.write('Symlinks mksysroot.py added (not in the images):\n')
        f.write('\n'.join(fixes) + '\n')
        f.write('\nDT_NEEDED names not found anywhere in the dump:\n')
        f.write('\n'.join(f'{n}  (needed by {r})' for n, r in sorted(missing)) + '\n')
    print(f'{len(elves)} ELF files scanned')
    print('fix-ups:', *fixes, sep='\n  ')
    print('unresolved DT_NEEDED:', *sorted(f'{n} <- {r}' for n, r in missing), sep='\n  ')


main()
