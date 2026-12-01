#!/usr/bin/env python3
"""contact_sheet.py <name> [n]  (fix 5) | contact_sheet.py --pases <frame> [n]  (fix 10)

Mode 1 (screenshots): gathers up to 12 spread screenshots from build/frames/<name>/
into ONE image build/sheet_<name>.png: a 4x3 grid of 480x270 thumbnails with
the frame number written on top. If <name> has no folder, it uses
build/frames/ directly (the old screenshots). n = maximum number of thumbnails.

Mode 2 (--pases <frame>): gathers the passes of the run dump of ONE
frame (build/pass_<frame>_*.png, taken with EOWRECOMP_DEBUG_FRAME=<frame>
EOWRECOMP_DEBUG_FRAMES=1) into ONE image build/sheet_pases_<frame>.png:
384x216 thumbnails (up to 24, 4 columns), only the passes that have draws,
with pass number, size and format of the RT and number of draws; the depth
(pass_<frame>_*_depth.png) as a grey inset in the bottom right corner.
It also prints per pass: % of non-black pixels and mean RGB (numerical
comparison, no vision). The RT format comes from the .txt the game writes.

Usage with the repo's venv:
  tools/venv/Scripts/python.exe tools/contact_sheet.py prueba070
  tools/venv/Scripts/python.exe tools/contact_sheet.py --pases 3300
"""
import os
import re
import sys

from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TW, TH = 480, 270  # miniatura 16:9 (capturas)
PW, PH = 384, 216  # miniatura 16:9 (pases)


def fuente(t):
    try:
        return ImageFont.load_default(size=t)
    except TypeError:  # Pillow < 10
        return ImageFont.load_default()


def sheet_shots(nombre, n):
    frames_dir = os.path.join(ROOT, "build", "frames", nombre)
    if not os.path.isdir(frames_dir):
        frames_dir = os.path.join(ROOT, "build", "frames")
    shots = [f for f in sorted(os.listdir(frames_dir))
             if re.fullmatch(r"frame_\d+\.png", f)]
    if not shots:
        print(f"no frame_*.png in {frames_dir}")
        return 1

    # spread: pick n indices as far apart as possible (first and last included)
    if len(shots) <= n:
        elegidas = shots
    else:
        step = (len(shots) - 1) / (n - 1)
        elegidas = [shots[round(i * step)] for i in range(n)]

    font = fuente(22)
    cols, rows = 4, 3
    sheet = Image.new("RGB", (cols * TW, rows * TH), (16, 16, 16))
    d = ImageDraw.Draw(sheet)
    for i, f in enumerate(elegidas):
        im = Image.open(os.path.join(frames_dir, f)).convert("RGB")
        im.thumbnail((TW, TH))
        cx, cy = (i % cols) * TW, (i // cols) * TH
        sheet.paste(im, (cx + (TW - im.width) // 2, cy + (TH - im.height) // 2))
        num = re.search(r"frame_(\d+)\.png", f).group(1).lstrip("0") or "0"
        d.text((cx + 8, cy + 6), f"#{num}", font=font, fill=(255, 255, 0),
               stroke_width=3, stroke_fill=(0, 0, 0))

    out = os.path.join(ROOT, "build", f"sheet_{name}.png")
    sheet.save(out)
    print(f"sheet with {len(elegidas)} screenshots ({', '.join(elegidas)}) -> {out}")
    return 0


def stats_de(im):
    """% of non-black pixels and mean RGB of an image (quantised)."""
    im2 = im.copy()
    im2.thumbnail((320, 180))
    px = list(im2.getdata())
    nz = sum(1 for r, g, b in px if r > 8 or g > 8 or b > 8)
    m = len(px)
    mr = sum(p[0] for p in px) / m
    mg = sum(p[1] for p in px) / m
    mb = sum(p[2] for p in px) / m
    return 100.0 * nz / m, mr, mg, mb


def sheet_passes(frame, n=24):
    build = os.path.join(ROOT, "build")
    pases = []
    for f in sorted(os.listdir(build)):
        m = re.fullmatch(rf"pass_{frame}_(\d+)\.png", f)
        if m:
            pases.append((int(m.group(1)), f))
    if not pases:
        print(f"no pass_{frame}_*.png in {build}")
        return 1

    font = fuente(15)
    # fix 11: filter BEFORE spreading over the grid (the continue left gaps) and with NO cap of 24;
    # afterwards, images 0 and 1 of the compute (pass_<frame>_img*.png) dumped after the dispatch.
    ent = []
    for k, f in pases:
        tx = os.path.join(build, f + ".txt")
        meta = open(tx).read().strip() if os.path.exists(tx) else ""
        mm = re.search(r"draws (\d+)", meta)
        if mm and int(mm.group(1)) > 0:
            ent.append((k, f, meta))
    for f in sorted(os.listdir(build)):  # storage images of EACH dispatch (with seq and addr)
        mm2 = re.fullmatch(rf"pass_{frame}_img(\d+)_(\d+)_([0-9a-f]+)\.png", f)
        if mm2:
            ent.append((int(mm2.group(2)), f, f"img compute {mm2.group(1)} seq {mm2.group(2)} shader {mm2.group(3)} (post-dispatch)"))
    cols, rows = 4, (len(ent) + 3) // 4
    sheet = Image.new("RGB", (cols * PW, rows * PH), (16, 16, 16))
    d = ImageDraw.Draw(sheet)
    print(f"passes of frame {frame} ({len(ent)} with draws + compute images; colour + % non-black + mean RGB):")
    for i, (k, f, meta) in enumerate(ent):
        im = Image.open(os.path.join(build, f)).convert("RGB")
        pn, mr, mg, mb = stats_de(im)
        print(f"  p{k:3d} {f}: {meta} | non-black {pn:.1f}% "
              f"| media RGB ({mr:.0f},{mg:.0f},{mb:.0f})")
        im.thumbnail((PW, PH))
        cx, cy = (i % cols) * PW, (i // cols) * PH
        sheet.paste(im, (cx + (PW - im.width) // 2, cy + (PH - im.height) // 2))
        etiqueta = meta.replace("pase ", "p").replace(" | ", ", ")
        d.rectangle((cx + 2, cy + 2, cx + PW - 2, cy + 42), fill=(0, 0, 0))
        d.text((cx + 6, cy + 4), f"{'img' if 'compute' in meta else 'pase'} {k}", font=font, fill=(255, 255, 0),
               stroke_width=2, stroke_fill=(0, 0, 0))
        d.text((cx + 6, cy + 23), etiqueta, font=fuente(12), fill=(240, 240, 240),
               stroke_width=1, stroke_fill=(0, 0, 0))
        dep = os.path.join(build, f + "_depth.png")
        if os.path.exists(dep):
            dim = Image.open(dep).convert("RGB")
            dim.thumbnail((128, 72))
            dx, dy = cx + PW - dim.width - 2, cy + PH - dim.height - 2
            sheet.paste(dim, (dx, dy))
            d.rectangle((dx - 1, dy - 1, dx + dim.width, dy + dim.height),
                        outline=(255, 255, 255))

    out = os.path.join(ROOT, "build", f"sheet_passes_{frame}.png")
    sheet.save(out)
    print(f"pass sheet with {len(ent)} thumbnails -> {out}")
    return 0


def main():
    a = sys.argv[1:]
    if a and a[0] == "--pases":
        frame = a[1] if len(a) > 1 else ""
        n = int(a[2]) if len(a) > 2 else 24
        return sheet_passes(frame, n)
    if len(a) < 1:
        print(__doc__)
        return 1
    n = int(a[1]) if len(a) > 1 else 12
    n = max(1, min(n, 12))
    return sheet_shots(a[0], n)


if __name__ == "__main__":
    sys.exit(main())
