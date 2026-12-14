"""Turn the preview's raw frames (640 x 480 RGBA4444, little-endian) into PNGs.

For each <name>.raw it writes (with --prefix in front):
  <name>_magenta.png   the frame over magenta, so transparent pixels show (as od_to_bin.py does)
  <name>_photo.png     the frame over a photo, letterboxed 3:2 as live view would be
  <name>_zoom.png      the panel's corner at 2x, over magenta, mid-grey, white and the photo
                       (440 x 60, or 440 x 200 for the shelf's frames: names with "shelf" or
                       "clear")

The photo is --photo (any image Pillow reads, or a RAW that rawpy reads), else a synthetic sky
gradient. Needs numpy and Pillow (the nex5n-darkroom:1 image has both, and rawpy).

    python3 to_png.py <raw dir> <png dir> [--photo FILE] [--prefix P]
"""
import argparse
import glob
import os

import numpy as np
from PIL import Image

W, H = 640, 480


def load_rgba4444(path):
    v = np.fromfile(path, dtype="<u2").reshape(H, W).astype(np.uint32)
    rgb = np.stack([(v >> 12) & 15, (v >> 8) & 15, (v >> 4) & 15], axis=-1) * 17
    return rgb.astype(np.float32), ((v & 15) / 15.0).astype(np.float32)[..., None]


def over(rgb, a, bg):
    return (rgb * a + bg * (1 - a) + 0.5).astype(np.uint8)


def photo_bg(path):
    if path is None:                    # sky: deep blue at the top to near white at the horizon
        t = np.linspace(0, 1, H, dtype=np.float32)[:, None, None]
        top, low = np.array([40, 90, 170], np.float32), np.array([235, 240, 245], np.float32)
        img = np.broadcast_to(top * (1 - t) + low * t, (H, W, 3)).copy()
        img[300:, :] = [70, 95, 60]     # dark ground
        return img
    if os.path.splitext(path)[1].lower() in (".arw", ".dng", ".cr2", ".nef"):
        import rawpy
        with rawpy.imread(path) as raw:
            im = Image.fromarray(raw.postprocess(use_camera_wb=True, half_size=True))
    else:
        im = Image.open(path).convert("RGB")
    h = W * im.height // im.width       # letterbox to the screen's width
    canvas = Image.new("RGB", (W, H), (0, 0, 0))
    canvas.paste(im.resize((W, h), Image.LANCZOS), (0, (H - h) // 2))
    return np.asarray(canvas, dtype=np.float32)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("raw_dir")
    ap.add_argument("png_dir")
    ap.add_argument("--photo")
    ap.add_argument("--prefix", default="")
    a = ap.parse_args()
    os.makedirs(a.png_dir, exist_ok=True)
    bgs = {"magenta": np.array([255, 0, 255], np.float32),
           "grey": np.array([128, 128, 128], np.float32),
           "white": np.array([255, 255, 255], np.float32),
           "photo": photo_bg(a.photo)}
    zx = 440                            # the corner the panels live in
    for path in sorted(glob.glob(os.path.join(a.raw_dir, "*.raw"))):
        name = os.path.splitext(os.path.basename(path))[0]
        rgb, al = load_rgba4444(path)
        zy = 200 if "shelf" in name or "clear" in name else 60
        out = os.path.join(a.png_dir, a.prefix + name)
        Image.fromarray(over(rgb, al, bgs["magenta"])).save(out + "_magenta.png")
        Image.fromarray(over(rgb, al, bgs["photo"])).save(out + "_photo.png")
        strips = []
        for key in ("magenta", "grey", "white", "photo"):
            bg = bgs[key] if bgs[key].ndim == 3 else np.broadcast_to(bgs[key], (H, W, 3))
            strips.append(over(rgb[:zy, :zx], al[:zy, :zx], bg[:zy, :zx]))
            strips.append(np.full((2, zx, 3), 60, np.uint8))
        Image.fromarray(np.concatenate(strips[:-1])).resize((zx * 2, (zy * 4 + 6) * 2),
                                                            Image.NEAREST).save(out + "_zoom.png")
        print(out + "_{magenta,photo,zoom}.png")


if __name__ == "__main__":
    main()
