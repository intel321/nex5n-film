"""Turn the screen planes that `stage1_live.py --dd` printed back into bytes, and into PNGs.

The camera prints each plane with `busybox od -X`: an octal offset, then up to four 32-bit words in
hex (host order: little-endian ARM). A "*" line means the lines up to the next offset repeat the
previous one, and the last line is the length alone. Each plane is followed by the camera's md5 of
it, read a moment later: a live plane can change in between, so a mismatch isn't always an error.

A 614,400-byte plane is 640 x 480 RGBA4444 (2026-12-13): 16-bit little-endian words, red in the
top 4 bits, alpha in the bottom 4. The PNG composites it on magenta, so transparent areas show.
Only the standard library is used.

    python -I research\\od_to_bin.py research\\camera\\<date>\\live-N.txt <out dir>
"""
import hashlib
import os
import re
import struct
import sys
import zlib

W, H = 640, 480


def parse_od(od_text):
    data, prev, star = bytearray(), None, False
    for line in od_text.split("\n"):
        line = line.strip()
        if line == "*":
            star = True
            continue
        m = re.fullmatch(r"([0-7]{6,})((?:\s+[0-9a-f]{8})*)", line)
        if not m:
            continue
        off = int(m.group(1), 8)
        if star and prev is not None:
            while len(data) < off:
                data += prev
            del data[off:]
            star = False
        if len(data) != off:
            raise ValueError(f"offset {off:o} but {len(data)} bytes so far")
        words = m.group(2).split()
        if not words:
            break
        prev = b"".join(struct.pack("<I", int(w, 16)) for w in words)
        data += prev
    return bytes(data)


def rgba4444_png(plane, path):
    rows = []
    for y in range(H):
        row = bytearray(b"\0")                          # PNG filter: none
        for (v,) in struct.iter_unpack("<H", plane[y * W * 2:(y + 1) * W * 2]):
            a = (v & 15) * 17
            for c in ((v >> 12) & 15, (v >> 8) & 15, (v >> 4) & 15):
                bg = 255 if len(row) % 3 != 2 else 0    # magenta: R=255, G=0, B=255
                row.append((c * 17 * a + bg * (255 - a)) // 255)
        rows.append(bytes(row))

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(b"".join(rows), 9)) + chunk(b"IEND", b""))


def main(src, outdir):
    os.makedirs(outdir, exist_ok=True)
    text = open(src, "rb").read().decode("latin1").replace("\r", "")
    parts = re.split(r"^### PLANE ([0-9a-f]{8})$", text, flags=re.M)
    for i in range(1, len(parts), 2):
        base, body = parts[i], parts[i + 1]
        od_text, _, rest = body.partition("### MD5")
        plane = parse_od(od_text)
        md5 = re.search(r"\b([0-9a-f]{32})\b", rest)
        ours = hashlib.md5(plane).hexdigest()
        name = os.path.join(outdir, f"plane_{base}")
        open(name + ".bin", "wb").write(plane)
        note = "matches" if md5 and md5.group(1) == ours else "differs (the plane may have changed)"
        print(f"{base}: {len(plane):,} bytes, camera's md5 {note}")
        if len(plane) == W * H * 2:
            rgba4444_png(plane, name + ".png")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
