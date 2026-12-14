"""Generate films.h: the film shelf's table, from M-Film's own film list.

For each of M-Film's films: the name the camera shows (upper case, the brand dropped unless the
rest is only a speed, as in CINESTILL 800T), the box ISO and the kind (colour negative, slide,
cross-processed slide, black and white, cine). A second table, nex5n_film_set[], holds what
loading the film sets on the camera: ISO, white balance and Creative Style, as presets/PRESETS.md
gives them (presets/make_presets.py works them out; this imports it). Sorted as the shelves in presets/PRESETS.md:
colour, slide (cross-processed with it), black and white, cine; by name within a shelf, numbers
by value.

Every name is checked against the overlay's fonts: only glyphs both fonts have, at most 23
characters (the roll file and the hook's film buffer), no wider than the strip's name (260 px in
font.h) and the shelf's name column (200 px in font_s.h). The data is M-Film's (GPL-2.0, as this repo).

    python3 -I research/hook/gen_films.py [--mfilm /opt/mfilm-sony/mfilm] [--out research/hook/films.h]

Runs in the darkroom image, which holds M-Film at /opt/mfilm-sony/mfilm:

    docker run --rm -v "$(pwd -W):/repo" -w /repo --entrypoint python3 nex5n-darkroom:1 -I research/hook/gen_films.py

The camera's codes (research/hook/setprobe/README.md, from im.elf's menus): ISO 100 is 0x0b and
each stop adds 3; colour temperature in 100 K; Creative Style Standard 1, Vivid 2, Portrait 4,
Landscape 5, B/W 6.
"""
import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "presets"))
import make_presets  # noqa: E402  (the presets' rules: ISO, kelvin, Creative Style)

ISO_CODE = {100: 0x0b, 200: 0x0e, 400: 0x11, 800: 0x14, 1600: 0x17, 3200: 0x1a, 6400: 0x1d,
            12800: 0x20, 25600: 0x23}
STYLE_CODE = {"Standard": 1, "Vivid": 2, "Portrait": 4, "Landscape": 5, "Black & White": 6}
KINDS = {"neg": "NEX5N_COLOUR", "slide": "NEX5N_SLIDE", "xpro": "NEX5N_XPRO", "bw": "NEX5N_BW",
         "cine": "NEX5N_CINE"}
SHELF = {"neg": 0, "slide": 1, "xpro": 1, "bw": 2, "cine": 3}
NAME_MAX = 23           # characters: film_buf in nex5n_hook.c holds 23 plus the terminator
STRIP_NAME_W = 260      # overlay.c NAME_MAX_W: the strip cuts a name at this many pixels
SHELF_NAME_W = 200      # overlay.c SH_NAME_W: the shelf's name column


def font_widths(path, prefix):
    """{char: width} from a font header written by font/gen_font.py."""
    text = open(path, encoding="utf-8").read()
    first = int(re.search(rf"#define {prefix.upper()}_FIRST (\d+)", text)[1])
    body = re.search(rf"{prefix}_w\[[^]]*\] = \{{(.*?)\}};", text, re.S)[1]
    widths = [int(v) for v in re.findall(r"\d+", body)]
    return {chr(first + i): w for i, w in enumerate(widths) if w}


def natural(s):
    """Sort key with numbers by value: KODACHROME 25, 64, 200."""
    return [int(t) if t.isdigit() else t for t in re.split(r"(\d+)", s)]


def display_name(full):
    _, _, rest = full.partition(" ")
    name = full if not rest or rest[0].isdigit() else rest
    return name.upper()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--mfilm", default="/opt/mfilm-sony/mfilm", help="M-Film's source (holds ml-dev/)")
    ap.add_argument("--out", default=os.path.join(HERE, "films.h"))
    a = ap.parse_args()

    films_dir = os.path.join(a.mfilm, "ml-dev", "films")
    if not os.path.isfile(os.path.join(films_dir, "films.py")):
        sys.exit(f"no films.py under {films_dir}")
    presets = {r["key"]: r for r in make_presets.load(__import__("pathlib").Path(a.mfilm))}
    from films import FILMS  # noqa: E402  (plain data: dicts of numbers and strings)

    big = font_widths(os.path.join(HERE, "font", "font.h"), "font")
    small = font_widths(os.path.join(HERE, "font", "font_s.h"), "font_s")
    rows, bad = [], []
    for key, f in FILMS.items():
        name = display_name(f["name"])
        kind = f["kind"]
        if kind not in KINDS:
            bad.append(f"{key}: kind {kind!r} has no shelf")
            continue
        missing = sorted({c for c in name if c not in big or c not in small})
        wb = sum(big.get(c, 0) for c in name)
        ws = sum(small.get(c, 0) for c in name)
        if missing or len(name) > NAME_MAX or wb > STRIP_NAME_W or ws > SHELF_NAME_W:
            bad.append(f"{key}: {name!r} ({len(name)} chars, {wb} px strip, {ws} px shelf, "
                       f"missing glyphs {missing})")
        pr = presets[key]
        sname, con, sat, sharp = pr["style"]
        rows.append({"key": key, "full": f["name"], "name": name, "iso": int(f["iso"]), "kind": kind,
                     "wb": wb, "ws": ws, "set": (ISO_CODE[pr["iso"]], pr["kelvin"] // 100,
                                                 STYLE_CODE[sname], con, sat or 0, sharp),
                     "set_txt": f"ISO {pr['iso']}, {pr['kelvin']} K, {sname} {con:+d} {sat or 0:+d} {sharp:+d}"})
    names = [r["name"] for r in rows]
    dups = sorted({n for n in names if names.count(n) > 1})
    if dups:
        bad.append(f"names not unique: {dups}")
    if bad:
        sys.exit("gen_films.py: " + "\n  ".join(["names that don't fit:"] + bad))
    rows.sort(key=lambda r: (SHELF[r["kind"]], natural(r["name"])))

    blob, offs = "", []
    for r in rows:
        offs.append(len(blob))
        blob += r["name"] + "\0"
    assert len(blob) < 65536 and all(r["iso"] < 65536 for r in rows)

    out = ["/* Generated by research/hook/gen_films.py: do not edit. The film shelf's table. */",
           "/*",
           f" * {len(rows)} films from M-Film 0.2.4's films.py (HNGSeries, via Perry76/mfilm-sony; GPL-2.0).",
           " * Each: the name the camera shows (offset into nex5n_film_names), the box ISO and the kind",
           " * (overlay.h). Sorted by shelf (colour, slide, black and white, cine), then by name.",
           " * Only nex5n_hook.c includes this (and the host preview): the data lives in one place.",
           " */",
           "#ifndef NEX5N_FILMS_H",
           "#define NEX5N_FILMS_H",
           "",
           '#include "overlay.h"',
           "",
           f"#define NEX5N_FILMS {len(rows)}",
           "",
           "static const char nex5n_film_names[] ="]
    line = ""
    for r in rows:
        piece = '"' + r["name"] + '\\0"'
        if len(line) + len(piece) + 1 > 96:
            out.append("   " + line)
            line = ""
        line += " " + piece
    out.append("   " + line + ";")
    out += ["", "static const struct nex5n_film nex5n_films[NEX5N_FILMS] = {"]
    width = max(len(r["full"]) for r in rows)
    for r, o in zip(rows, offs):
        out.append(f"    {{ {o:4d}, {r['iso']:4d}, {KINDS[r['kind']]:<12} }},  /* {r['full']:<{width}} {r['key']} */")
    out += ["};", "",
            "#ifdef NEX5N_FILM_SET",
            "/* What loading each film sets (same order): ISO code (100 = 0x0b, +3 a stop), colour",
            " * temperature in 100 K, Creative Style (1 Standard, 2 Vivid, 4 Portrait, 5 Landscape, 6 B/W),",
            " * then contrast, saturation, sharpness (-3..+3). From presets/make_presets.py. */",
            "static const struct nex5n_film_set {",
            "    uint8_t iso, kelvin, style;",
            "    int8_t contrast, saturation, sharpness;",
            "} nex5n_film_set[NEX5N_FILMS] = {"]
    for r in rows:
        v = r["set"]
        out.append(f"    {{ 0x{v[0]:02x}, {v[1]:2d}, {v[2]}, {v[3]:2d}, {v[4]:2d}, {v[5]:2d} }},  /* {r['name']:<20} {r['set_txt']} */")
    out += ["};", "#endif", "", "#endif", ""]
    with open(a.out, "w", newline="\n") as fh:
        fh.write("\n".join(out))
    kinds = {}
    for r in rows:
        kinds[r["kind"]] = kinds.get(r["kind"], 0) + 1
    widest = max(rows, key=lambda r: r["ws"])
    print(f"{a.out}: {len(rows)} films {kinds}, names {len(blob)} bytes; widest on the shelf "
          f"{widest['name']} ({widest['ws']} px), in the strip {max(r['wb'] for r in rows)} px")


if __name__ == "__main__":
    main()
