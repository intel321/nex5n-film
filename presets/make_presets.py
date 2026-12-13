"""NEX-5N roll presets from M-Film's own film list.

When M-Film loads a roll on a Canon, it sets the camera for that stock (genfilms.py and
filmroll.c's apply_film): ISO at the box speed, white balance at the light the film is balanced
for, and a picture style that previews the look. This writes the same settings in the NEX-5N's
menus, for all of M-Film's films:

    PRESETS.md   the table, by shelf
    cards.html   one card per film to print: set the camera from it, and shoot it as a roll's
                 first frame so the roll says which film it is

    python make_presets.py [--mfilm DIR] [--out DIR]

--mfilm is the M-Film source folder (the one holding ml-dev/). Default: the copy in the darkroom's
Docker image, /opt/mfilm-sony/mfilm. The film files are plain data (films.py, filmluts.py,
catalog.py); nothing else of M-Film runs.
"""

import argparse
import html
import math
import re
import sys
from pathlib import Path

# The NEX-5N's ISO settings: full stops only (Instruction Manual p.87).
NEX_ISOS = [100, 200, 400, 800, 1600, 3200, 6400, 12800, 25600]

# Canon picture style -> NEX-5N Creative Style. M-Film uses these three.
CANON_STYLE = {"PS_STANDARD": "Standard", "PS_LANDSCAPE": "Landscape", "PS_MONO": "Black & White"}

# M-Film's picture style per kind of film (genfilms.py: style = {...}), for every film but the
# eight built into fos_film.c, which carry their own: (style, contrast, saturation, sharpness),
# all in Canon's units. Canon's colour tone has no NEX-5N setting.
KIND_STYLE = {
    "neg": ("PS_STANDARD", 0, 0, 2),
    "slide": ("PS_LANDSCAPE", 2, 2, 2),
    "xpro": ("PS_LANDSCAPE", 3, 3, 2),
    "bw": ("PS_MONO", 1, 0, 2),
    "cine": ("PS_STANDARD", 1, 1, 2),
}

# fos_film.c's built-in films: key, brand, name, process, desc, box ISO, ISO, picture style,
# contrast, saturation, colour tone, sharpness, kelvin, ...
BUILTIN = re.compile(r'\{\s*"(\w+)",\s*"([^"]*)",\s*"([^"]*)",\s*"([^"]*)",\s*"([^"]*)",\s*(\d+),\s*(\d+),'
                     r'\s*(PS_\w+),\s*(-?\d+),\s*(-?\d+),\s*(-?\d+),\s*(-?\d+),\s*(\d+),')


def clamp3(v):
    return max(-3, min(3, v))


def nex_style(picstyle, contrast, saturation, sharpness):
    """Canon picture-style settings as the NEX-5N's: contrast and saturation run -4..+4 on a Canon
    and -3..+3 on the NEX-5N; Canon sharpness runs 0..7 around 3, the NEX-5N's -3..+3 around 0.
    Black & White has no saturation on the NEX-5N."""
    name = CANON_STYLE.get(picstyle, "Standard")
    sat = None if name == "Black & White" else clamp3(saturation)
    return name, clamp3(contrast), sat, clamp3(sharpness - 3)

SHELVES = [("Color negative", ("neg",)), ("Slide", ("slide", "xpro")),
           ("Black & white", ("bw",)), ("Cine", ("cine",))]
SHELF_COLOUR = {"Color negative": "#eca834", "Slide": "#3d8fd1", "Black & white": "#555555", "Cine": "#c8463c"}


def nex_iso(box):
    """The nearest NEX-5N ISO to the box speed; never below 100, the camera's lowest."""
    if box <= 100:
        return 100
    i = int(math.floor(math.log2(box / 100) + 0.5))
    return NEX_ISOS[min(i, len(NEX_ISOS) - 1)]


def kelvin(f):
    """M-Film's camera_kelvin: the light the stock is balanced for, with no shift."""
    return 3200 if int(f.get("balance", 5500)) == 3200 else 5500


def signed(v):
    return "±0" if v == 0 else f"{v:+d}"


def style_text(r):
    name, con, sat, sharp = r["style"]
    parts = [f"contrast {signed(con)}"]
    if sat is not None:
        parts.append(f"saturation {signed(sat)}")
    parts.append(f"sharpness {signed(sharp)}")
    return name, ", ".join(parts)


def load(mfilm):
    films_dir = mfilm / "ml-dev" / "films"
    tools_dir = mfilm / "ml-dev" / "filmos" / "tools"
    if not (films_dir / "films.py").is_file():
        sys.exit(f"no films.py under {films_dir}: give --mfilm the M-Film folder that holds ml-dev/")
    sys.path[:0] = [str(films_dir), str(tools_dir)]
    from films import FILMS  # noqa: E402
    try:
        from catalog import DESC  # noqa: E402
    except ImportError:
        DESC = {}
    builtin = {}
    src = mfilm / "ml-dev" / "filmos" / "fos_film.c"
    if src.is_file():
        text = src.read_text(encoding="utf-8", errors="replace")
        table = text[text.index("static const struct fos_film builtin[]"):]
        for m in BUILTIN.finditer(table[:table.index("};")]):
            builtin[m[1]] = {"desc": m[5], "style": (m[8], int(m[9]), int(m[10]), int(m[12])), "kelvin": int(m[13])}
    rows = []
    for key, f in FILMS.items():
        brand, _, name = f["name"].partition(" ")
        b = builtin.get(key)
        style = b["style"] if b else KIND_STYLE[f["kind"]]
        rows.append({"key": key, "brand": brand, "name": f["name"], "kind": f["kind"],
                     "box": int(f["iso"]), "iso": nex_iso(int(f["iso"])),
                     "kelvin": b["kelvin"] if b else kelvin(f),
                     "style": nex_style(*style), "desc": DESC.get(key) or (b["desc"] if b else ""),
                     "tuned": bool(b)})
    return rows


def note(r):
    if r["box"] < 100:
        return f"box speed {r['box']}; the 5N's lowest is ISO 100, an ND filter gives the slow film's shutter speeds"
    if r["box"] != r["iso"]:
        return f"box speed {r['box']}, nearest full stop"
    return ""


def write_markdown(rows, path):
    out = ["# NEX-5N film presets", "",
           f"What M-Film sets on a Canon when it loads each of its {len(rows)} films, in the NEX-5N's menus.",
           "Generated by `presets/make_presets.py` from M-Film 0.2.4's film list; don't edit by hand.", "",
           "## Loading a roll", "",
           "1. **MENU → Setup → New Folder** (in the list's Memory Card Tool part). Each folder is one roll to the darkroom.",
           "2. **MENU → Brightness/Color → ISO →** the *ISO* column.",
           "3. **MENU → Brightness/Color → White Balance → C.Temp./Filter →** the *WB* column, with no filter shift.",
           "4. **MENU → Brightness/Color → Creative Style →** the style, then (**Option**) contrast, saturation and sharpness.",
           "5. Optional: shoot the film's card from `cards.html` as the roll's first frame, so the roll says which film it is.", "",
           "**What reaches the print:** the white balance (the darkroom develops each RAW with the camera's white balance, "
           "so daylight film goes warm under lamps and tungsten film goes blue outdoors, as real film does) and your exposure "
           "at the film's speed. **Creative Style only changes the camera's JPEG and the screen**: a black-and-white film "
           "shows you the scene in black and white, but the darkroom ignores it and develops the RAW.", ""]
    for shelf, kinds in SHELVES:
        group = sorted((r for r in rows if r["kind"] in kinds), key=lambda r: r["name"].lower())
        if not group:
            continue
        out += [f"## {shelf} ({len(group)})", "",
                "| Film | ISO | WB | Creative Style | Look |",
                "|---|---|---|---|---|"]
        for r in group:
            name, adj = style_text(r)
            look = r["desc"]
            n = note(r)
            if n:
                look = f"{look} *({n})*" if look else f"*({n})*"
            xpro = " (cross-processed)" if r["kind"] == "xpro" else ""
            tuned = " ✱" if r["tuned"] else ""
            out.append(f"| **{r['name']}**{tuned}{xpro} | {r['iso']} | {r['kelvin']} K | {name}: {adj} | {look} |")
        out.append("")
    tuned = [r["name"] for r in rows if r["tuned"]]
    out += ["## The rules behind the table", "",
            "- **ISO:** M-Film sets the film's box speed, never below 100. The NEX-5N has full stops only "
            "(100, 200, 400 … 25600), so the nearest one; films slower than ISO 100 use 100.",
            "- **White balance:** 5500 K for daylight films and 3200 K for tungsten films, with no shift "
            "(M-Film's `camera_kelvin`).",
            "- **Creative Style:** the Canon picture style M-Film sets, in the NEX-5N's terms. The "
            f"{len(tuned)} films built into M-Film ({', '.join(tuned)}) carry "
            "their own hand-tuned settings, marked ✱. The rest follow their kind: negative → Standard; "
            "slide → Landscape +2/+2; cross-processed → Landscape +3/+3; black and white → Black & White, contrast +1; "
            "cine → Standard +1/+1; sharpness one step down. A Canon's ±4 becomes the NEX-5N's ±3.", ""]
    path.write_text("\n".join(out), encoding="utf-8")


def write_cards(rows, path):
    cards = []
    for shelf, kinds in SHELVES:
        for r in sorted((r for r in rows if r["kind"] in kinds), key=lambda r: r["name"].lower()):
            name, adj = style_text(r)
            e = html.escape
            cards.append(
                f'<div class="card" style="--band:{SHELF_COLOUR[shelf]}">'
                f'<div class="band">{e(shelf)}{" · cross-processed" if r["kind"] == "xpro" else ""}</div>'
                f'<div class="brand">{e(r["brand"])}</div>'
                f'<div class="name">{e(r["name"][len(r["brand"]):].strip())}</div>'
                f'<div class="set"><b>ISO {r["iso"]}</b> · <b>{r["kelvin"]} K</b></div>'
                f'<div class="style">{e(name)}<br><small>{e(adj)}</small></div>'
                f'<div class="desc">{e(r["desc"])}</div>'
                f'<div class="key">{e(r["key"])}</div></div>')
    page = f"""<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><title>NEX-5N roll cards</title>
<style>
  @page {{ size: letter; margin: 10mm; }}
  body {{ font: 13px/1.35 system-ui, sans-serif; margin: 0; color: #181614; }}
  header {{ padding: 8px 4px 12px; }} header h1 {{ font-size: 18px; margin: 0 0 4px; }}
  .grid {{ display: grid; grid-template-columns: repeat(3, 1fr); gap: 6mm; }}
  .card {{ border: 1px solid #bbb; border-radius: 6px; padding: 0 10px 10px; break-inside: avoid;
           position: relative; min-height: 50mm; }}
  .band {{ background: var(--band); color: #fff; font-weight: 600; font-size: 11px; letter-spacing: .04em;
           text-transform: uppercase; margin: 0 -10px 8px; padding: 4px 10px; border-radius: 5px 5px 0 0; }}
  .brand {{ font-size: 12px; color: #555; }} .name {{ font-size: 22px; font-weight: 700; line-height: 1.1; }}
  .set {{ font-size: 16px; margin: 6px 0 2px; }} .style {{ font-size: 13px; }}
  .desc {{ font-size: 11px; color: #444; margin-top: 4px; }}
  .key {{ position: absolute; right: 8px; bottom: 6px; font: 10px monospace; color: #888; }}
  @media print {{ header p {{ display: none; }} }}
</style></head><body>
<header><h1>NEX-5N roll cards</h1>
<p>One card per M-Film film. Set the camera from the card (New Folder, ISO, C.Temp./Filter, Creative Style), then
shoot the card as the roll's first frame. Print on letter paper; {len(rows)} films.</p></header>
<div class="grid">
{chr(10).join(cards)}
</div></body></html>
"""
    path.write_text(page, encoding="utf-8")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--mfilm", default="/opt/mfilm-sony/mfilm", help="the M-Film source folder (holds ml-dev/)")
    ap.add_argument("--out", default=str(Path(__file__).resolve().parent), help="where to write the two files")
    a = ap.parse_args()
    rows = load(Path(a.mfilm))
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    write_markdown(rows, out / "PRESETS.md")
    write_cards(rows, out / "cards.html")
    kinds = {}
    for r in rows:
        kinds[r["kind"]] = kinds.get(r["kind"], 0) + 1
    print(f"{len(rows)} films {kinds} -> {out / 'PRESETS.md'}, {out / 'cards.html'}")


if __name__ == "__main__":
    main()
