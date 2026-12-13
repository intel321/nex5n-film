"""Checks the darkroom's RAW path on a NEX-5N ARW: rawfiles.py (upstream, unmodified) reads it with
LibRaw and writes the MFRAW file the engine develops.

    python -I check_arw.py <darkroom/app dir> <file.ARW> <out dir>
"""
import os
import struct
import sys

app, arw, out = sys.argv[1:4]
sys.path.insert(0, app)
import rawfiles  # noqa: E402

os.makedirs(out, exist_ok=True)
print("exif (when, f-number, orientation, model):", rawfiles.exif(arw))
mfr = os.path.join(out, "frame.MFR")
w, h = rawfiles.to_mfr(arw, mfr)
with open(mfr, "rb") as f:
    magic = f.read(8)
    vals = struct.unpack("<9i", f.read(36))
    xyz = struct.unpack("<9f", f.read(36))
    data_bytes = os.path.getsize(mfr) - 80
names = ["w", "h", "orient", "black", "white", "wb_r", "wb_g", "wb_b", "phase"]
print("magic:", magic)
print("header:", dict(zip(names, vals)))
print("rgb_xyz rows:", [round(v, 4) for v in xyz])
print("mosaic bytes:", data_bytes, "expected:", w * h * 2, "ok" if data_bytes == w * h * 2 else "MISMATCH")
prev = rawfiles.preview_jpeg(arw)
print("embedded preview JPEG:", len(prev) if prev else None, "bytes")
rolls = rawfiles.scan(os.path.dirname(os.path.dirname(os.path.dirname(arw))))
for r in rolls:
    print("roll:", r["id"], "model:", r["model"], "frames:", len(r["frames"]))
