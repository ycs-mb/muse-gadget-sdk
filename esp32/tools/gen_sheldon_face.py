#!/usr/bin/env python3
# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""Build the CGotchi face assets (avatar/sheldon_face_data.{c,h}).

One base head, plus two swappable rectangles over it: "upper" (brows and eyes)
and "mouth". Each variant is stored already blended into the base, so the
firmware only copies pixels.

    python3 tools/gen_sheldon_face.py --import POSE_DIR   # once: art -> avatar/sheldon_src
    python3 tools/gen_sheldon_face.py                     # avatar/sheldon_src -> C

--preview FILE also writes a contact sheet. Requires Pillow and numpy.
"""

import argparse
import pathlib

import numpy as np
from PIL import Image, ImageDraw

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC = ROOT / "avatar" / "sheldon_src"
OUT = ROOT / "avatar"

BG = (0x33, 0x36, 0x3D)          # the flat background, on the panel too

# All coordinates below are in the 1024 px pose art. Every upright pose draws
# the head in the same place, so features swap without registration.
HEAD = (276, 44, 676, 600)       # the box the head is cut from
FEATURES = (330, 260, 640, 590)  # what the other poses contribute
HEAD_W, HEAD_H = 154, 214        # HEAD on screen
MARGIN_X, MARGIN_Y = 4, 3        # room for the head to move in
SS = 2                           # work at twice the screen size, then downsample
SCALE = HEAD_H / (HEAD[3] - HEAD[1]) * SS

# Patch rectangles, in head screen pixels: x, y, w, h.
UPPER = (25, 92, 112, 55)
MOUTH = (47, 163, 74, 43)

# Head outline: everything inside stays, which drops neck, shirt and hands.
OUTLINE = [(268, 30), (684, 30), (684, 420), (666, 456), (636, 478), (618, 515), (592, 548),
           (556, 577), (518, 595), (478, 596), (446, 584), (410, 562), (378, 532), (354, 500),
           (334, 470), (300, 452), (270, 420)]

EYES = ((421, 384), (550, 373))  # iris centres

# Similarity transform that stands the tilted sleeping pose upright: its two
# eyes onto idle's.
SLEEP_EYES = ((425, 424), (547, 395))
IDLE_EYES = ((422, 384), (549, 374))

POSES = ("idle", "listening", "proud", "celebrating", "confused", "thinking",
         "reading", "writing", "sleeping")


def box_px(box):
    """An art-space box as a working-resolution (width, height)."""
    return round((box[2] - box[0]) * SCALE), round((box[3] - box[1]) * SCALE)


def import_art(pose_dir):
    SRC.mkdir(parents=True, exist_ok=True)
    for name in POSES:
        im = Image.open(pathlib.Path(pose_dir) / f"{name}.png").convert("RGBA")
        if name == "sleeping":
            a0, a1 = (complex(*p) for p in SLEEP_EYES)
            b0, b1 = (complex(*p) for p in IDLE_EYES)
            m = (a1 - a0) / (b1 - b0)          # output -> input
            o = a0 - m * b0
            im = im.transform(im.size, Image.AFFINE,
                              (m.real, -m.imag, o.real, m.imag, m.real, o.imag), Image.BICUBIC)
        box = HEAD if name == "idle" else FEATURES
        im.crop(box).resize(box_px(box), Image.LANCZOS).save(SRC / f"{name}.png", optimize=True)


# --- working canvas: the head box at SS x screen size, RGB float ------------

def wx(x):
    return (x - HEAD[0]) * SCALE


def wy(y):
    return (y - HEAD[1]) * SCALE


def grid():
    h, w = HEAD_H * SS, HEAD_W * SS
    return np.mgrid[0:h, 0:w].astype(float)


def smooth(t):
    t = np.clip(t, 0, 1)
    return t * t * (3 - 2 * t)


def over(dst, src, mask):
    return dst + (src - dst) * mask[..., None]


def load_base():
    im = Image.open(SRC / "idle.png").convert("RGBA")
    canvas = Image.new("RGBA", (HEAD_W * SS, HEAD_H * SS))
    canvas.paste(im, (0, 0))
    mask = Image.new("L", canvas.size, 0)
    ImageDraw.Draw(mask).polygon([(wx(x), wy(y)) for x, y in OUTLINE], fill=255)
    a = np.asarray(canvas, float)
    alpha = a[..., 3] / 255 * np.asarray(mask, float) / 255
    bg = np.zeros(a.shape[:2] + (3,)) + BG
    return over(bg, a[..., :3], alpha)


def load_pose(name, base):
    """A pose's face on the working canvas; outside its crop, the base."""
    if name == "idle":
        return base.copy()
    im = Image.open(SRC / f"{name}.png").convert("RGBA")
    canvas = Image.new("RGBA", (HEAD_W * SS, HEAD_H * SS))
    canvas.paste(im, (round(wx(FEATURES[0])), round(wy(FEATURES[1]))))
    a = np.asarray(canvas, float)
    return over(base, a[..., :3], a[..., 3] / 255)


def rect_mask(rect, feather):
    """1 inside a patch rectangle, falling to 0 at its edges."""
    yy, xx = grid()
    x, y, w, h = (v * SS for v in rect)
    d = np.minimum(np.minimum(xx - x, x + w - 1 - xx), np.minimum(yy - y, y + h - 1 - yy))
    return smooth(d / (feather * SS))


def match_tone(patch, base, rect):
    """Shifts a patch so its border matches the base: no visible seam."""
    ring = (rect_mask(rect, 1) > 0) & (rect_mask(rect, 6) < 0.6)
    return patch + np.median(base[ring] - patch[ring], axis=0)


def blend_patch(base, src, rect):
    return over(base, np.clip(match_tone(src, base, rect), 0, 255), rect_mask(rect, 5))


def ellipse_mask(cx, cy, rx, ry, soft=0.35):
    yy, xx = grid()
    d = np.hypot((xx - wx(cx)) / (rx * SCALE), (yy - wy(cy)) / (ry * SCALE))
    return smooth((1 + soft - d) / (2 * soft))


def eye_masks():
    return [ellipse_mask(x, y + 1, 46, 23, 0.2) for x, y in EYES]


def remap(img, dx, dy):
    """Samples img at (x + dx, y + dy), bilinear."""
    yy, xx = grid()
    x = np.clip(xx + dx, 0, img.shape[1] - 1.001)
    y = np.clip(yy + dy, 0, img.shape[0] - 1.001)
    x0, y0 = x.astype(int), y.astype(int)
    fx, fy = (x - x0)[..., None], (y - y0)[..., None]
    top = img[y0, x0] * (1 - fx) + img[y0, x0 + 1] * fx
    bot = img[y0 + 1, x0] * (1 - fx) + img[y0 + 1, x0 + 1] * fx
    return top * (1 - fy) + bot * fy


def blob(cx, cy, rx, ry):
    """Gaussian weight around an art-space point."""
    yy, xx = grid()
    return np.exp(-(((xx - wx(cx)) / (rx * SCALE)) ** 2 + ((yy - wy(cy)) / (ry * SCALE)) ** 2))


def look(img, shift):
    """Slides the irises sideways by `shift` art pixels."""
    dx = sum(ellipse_mask(x, y, 18, 16, 0.6) for x, y in EYES)
    return remap(img, -shift * SCALE * dx, 0)


def happy_lids(closed):
    """Closed lids bent from a sag into an arch: ^ ^."""
    yy, xx = grid()
    dy = np.zeros(yy.shape)
    for x, y in EYES:
        u = np.clip((xx - wx(x)) / (34 * SCALE), -1.3, 1.3)
        dy += (u * u - 0.4) * 17 * SCALE * blob(x, y + 8, 46, 22)
    return remap(closed, 0, -dy)


def sad_brows(img):
    """Inner brow ends up, outer ends down."""
    lift = blob(462, 336, 30, 26) + blob(510, 330, 30, 26)
    drop = blob(372, 346, 30, 26) + blob(602, 332, 30, 26)
    return remap(img, 0, (lift * 13 - drop * 7) * SCALE)


def frown(img):
    corners = blob(436, 512, 24, 22) + blob(546, 505, 24, 22)
    middle = blob(491, 505, 30, 20)
    return remap(img, 0, (middle * 5 - corners * 13) * SCALE)


def round_o(img):
    """A wide open mouth squeezed into an O."""
    yy, xx = grid()
    w = blob(497, 520, 50, 34)
    return remap(img, (xx - wx(497)) * 0.6 * w, 0)


def drawn(img, draw_fn):
    """Runs draw_fn(ImageDraw, scale) over img at 3x for smooth edges."""
    k = 3
    layer = Image.new("RGBA", (HEAD_W * SS * k, HEAD_H * SS * k))
    d = ImageDraw.Draw(layer)
    for x, y in EYES:
        draw_fn(d, wx(x) * k, wy(y) * k, SCALE * k)
    a = np.asarray(layer.resize((HEAD_W * SS, HEAD_H * SS), Image.LANCZOS), float)
    return over(img, a[..., :3], a[..., 3] / 255)


def heart(d, cx, cy, s):
    pts = []
    for t in np.linspace(0, 2 * np.pi, 60):
        x = 16 * np.sin(t) ** 3
        y = 13 * np.cos(t) - 5 * np.cos(2 * t) - 2 * np.cos(3 * t) - np.cos(4 * t)
        pts.append((cx + x * 1.55 * s, cy - (y + 2) * 1.45 * s))
    d.polygon(pts, fill=(232, 36, 78, 255), outline=(120, 8, 40, 255), width=round(3 * s))
    d.ellipse((cx - 16 * s, cy - 15 * s, cx - 6 * s, cy - 6 * s), fill=(255, 200, 215, 255))


def spiral(d, cx, cy, s):
    d.ellipse((cx - 30 * s, cy - 18 * s, cx + 30 * s, cy + 18 * s), fill=(246, 238, 232, 255),
              outline=(96, 52, 44, 255), width=round(3 * s))
    pts = []
    for t in np.linspace(0, 6 * np.pi, 200):
        r = t / (6 * np.pi) * 16 * s
        pts.append((cx + r * np.cos(t), cy + r * np.sin(t)))
    d.line(pts, fill=(40, 30, 60, 255), width=round(3.5 * s), joint="curve")


def build():
    base = load_base()
    pose = {n: load_pose(n, base) for n in POSES}
    # Reading's and sleeping's lids come from different lighting: match them.
    pose = {n: (p if n == "idle" else blend_patch(base, p, UPPER)
                if n == "sleeping" else p) for n, p in pose.items()}
    masks = eye_masks()

    def upper(brows, eyes, right_eye=None):
        img = brows
        for i, m in enumerate(masks):
            img = over(img, right_eye if i == 1 and right_eye is not None else eyes, m)
        return blend_patch(base, img, UPPER)

    neutral = pose["idle"]
    raised = pose["listening"]
    furrow = pose["confused"]
    skeptic = pose["thinking"]
    open_eyes, half, closed = pose["idle"], pose["reading"], pose["sleeping"]
    happy = happy_lids(upper(neutral, closed))

    # Order matters only in that the enum below is generated from it.
    uppers = {
        "OPEN": upper(neutral, open_eyes),
        "HALF": upper(neutral, half),
        "CLOSED": upper(neutral, closed),
        "RAISED": upper(raised, raised),
        "RAISED_HALF": upper(raised, half),
        "RAISED_CLOSED": upper(raised, closed),
        "FURROW": upper(furrow, furrow),
        "FURROW_HALF": upper(furrow, half),
        "FURROW_CLOSED": upper(furrow, closed),
        "SIDE": upper(skeptic, skeptic),
        "SKEPTIC": upper(skeptic, open_eyes),
        "LEFT": upper(neutral, look(neutral, -9)),
        "RIGHT": upper(neutral, look(neutral, 9)),
        "HAPPY": upper(neutral, happy),
        "RAISED_HAPPY": upper(raised, happy),
        "WINK": upper(neutral, closed, right_eye=raised),
        "HEART": blend_patch(base, drawn(upper(raised, raised), heart), UPPER),
        "DIZZY": blend_patch(base, drawn(upper(neutral, open_eyes), spiral), UPPER),
        "SAD": upper(sad_brows(neutral), half),
    }

    def mouth(src):
        return blend_patch(base, src, MOUTH)

    # The thinking pose rests its chin on a hand: take its lips only.
    lips = over(base, match_tone(pose["thinking"], base, MOUTH), ellipse_mask(491, 508, 72, 32, 0.25))

    mouths = {
        "SMILE": mouth(pose["idle"]),
        "SMIRK": mouth(pose["proud"]),
        "OPEN_S": mouth(pose["reading"]),
        "OPEN_M": mouth(pose["listening"]),
        "OPEN_L": mouth(pose["writing"]),
        "OPEN_XL": mouth(pose["celebrating"]),
        "O": mouth(round_o(pose["celebrating"])),
        "PURSED": mouth(lips),
        "WRY": mouth(pose["confused"]),
        "FROWN": mouth(frown(lips)),
    }
    return base, uppers, mouths


def to_screen(img):
    im = Image.fromarray(np.clip(img + 0.5, 0, 255).astype(np.uint8), "RGB")
    return np.asarray(im.resize((HEAD_W, HEAD_H), Image.LANCZOS))


def crop(img, rect):
    x, y, w, h = rect
    return img[y:y + h, x:x + w]


def rgb565(img):
    r, g, b = (img[..., i].astype(np.uint16) for i in range(3))
    return ((r >> 3) << 11 | (g >> 2) << 5 | b >> 3).ravel()


def rows(values):
    return ["    " + "".join(f"0x{v:04x}," for v in values[i:i + 16]) for i in range(0, len(values), 16)]


LICENSE = ["// Copyright (c) Meta Platforms, Inc. and affiliates.", "",
           "// Generated by tools/gen_sheldon_face.py. Do not edit."]


def write_c(base, uppers, mouths, out):
    bg565 = int(rgb565(np.array([[BG]], np.uint8))[0])
    screen_base = to_screen(base)
    h = LICENSE + ["#pragma once", "", "#include <stdint.h>", "",
                   f"#define SHELDON_BG_RGB     0x{BG[0]:02x}{BG[1]:02x}{BG[2]:02x}",
                   f"#define SHELDON_BG565      0x{bg565:04x}",
                   f"#define SHELDON_HEAD_W     {HEAD_W}",
                   f"#define SHELDON_HEAD_H     {HEAD_H}",
                   f"#define SHELDON_MARGIN_X   {MARGIN_X}",
                   f"#define SHELDON_MARGIN_Y   {MARGIN_Y}"]
    for name, rect in (("UPPER", UPPER), ("MOUTH", MOUTH)):
        h += [f"#define SHELDON_{name}_{k:<8} {v}" for k, v in zip("XYWH", rect)]
    h.append("")
    c = LICENSE + ['#include "sheldon_face_data.h"', "",
                   "const uint16_t sheldon_base[SHELDON_HEAD_W * SHELDON_HEAD_H] = {"]
    c += rows(rgb565(screen_base)) + ["};"]
    h.append("extern const uint16_t sheldon_base[SHELDON_HEAD_W * SHELDON_HEAD_H];")

    for kind, variants, rect in (("upper", uppers, UPPER), ("mouth", mouths, MOUTH)):
        K = kind.upper()
        h += ["", "enum {"] + [f"    SHELDON_{K}_{n}," for n in variants] + [f"    SHELDON_{K}_COUNT,", "};"]
        dim = f"[SHELDON_{K}_COUNT][SHELDON_{K}_W * SHELDON_{K}_H]"
        h.append(f"extern const uint16_t sheldon_{kind}{dim};")
        c += ["", f"const uint16_t sheldon_{kind}{dim} = {{"]
        for name, img in variants.items():
            patch = rgb565(crop(to_screen(img), rect))
            c += [f"    {{   /* {name} */"] + rows(patch) + ["    },"]
        c.append("};")

    (out / "sheldon_face_data.h").write_text("\n".join(h) + "\n")
    (out / "sheldon_face_data.c").write_text("\n".join(c) + "\n")

    px = lambda r: r[2] * r[3]
    sizes = {"base": HEAD_W * HEAD_H * 2, "upper": len(uppers) * px(UPPER) * 2,
             "mouth": len(mouths) * px(MOUTH) * 2}
    print("RGB565 bytes:", sizes, "total", sum(sizes.values()))


def preview(base, uppers, mouths, path):
    def cell(u, m):
        img = to_screen(base).copy()
        for src, (x, y, w, h) in ((u, UPPER), (m, MOUTH)):
            img[y:y + h, x:x + w] = crop(to_screen(src), (x, y, w, h))
        return img

    cells = [(n, cell(u, mouths["SMILE"])) for n, u in uppers.items()]
    cells += [(n, cell(uppers["OPEN"], m)) for n, m in mouths.items()]
    cols = 6
    sheet = Image.new("RGB", (cols * (HEAD_W + 6), (len(cells) + cols - 1) // cols * (HEAD_H + 16)), BG)
    d = ImageDraw.Draw(sheet)
    for i, (name, img) in enumerate(cells):
        x, y = i % cols * (HEAD_W + 6), i // cols * (HEAD_H + 16)
        sheet.paste(Image.fromarray(img), (x, y + 12))
        d.text((x + 4, y + 2), name, fill=(255, 255, 255))
    sheet.save(path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--import", dest="pose_dir", help="crop the pose art into avatar/sheldon_src first")
    ap.add_argument("--out", type=pathlib.Path, default=OUT, help="where the C files go")
    ap.add_argument("--preview", help="also write a contact sheet here")
    args = ap.parse_args()
    if args.pose_dir:
        import_art(args.pose_dir)
    assets = build()
    write_c(*assets, args.out)
    if args.preview:
        preview(*assets, args.preview)


if __name__ == "__main__":
    main()
