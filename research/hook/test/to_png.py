"""to_png.py IN.raw OUT.png: a 640 x 480 RGBA4444 little-endian frame (t_grm's dump) to a PNG,
composited on magenta so transparent pixels show (same as research/od_to_bin.py)."""
import struct
import sys
import zlib

W, H = 640, 480


def main(src, dst):
    plane = open(src, "rb").read()
    rows = []
    for y in range(H):
        row = bytearray(b"\0")
        for (v,) in struct.iter_unpack("<H", plane[y * W * 2:(y + 1) * W * 2]):
            a = (v & 15) * 17
            for i, c in enumerate(((v >> 12) & 15, (v >> 8) & 15, (v >> 4) & 15)):
                bg = 0 if i == 1 else 255
                row.append((c * 17 * a + bg * (255 - a)) // 255)
        rows.append(bytes(row))

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

    with open(dst, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(b"".join(rows), 9)) + chunk(b"IEND", b""))


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
