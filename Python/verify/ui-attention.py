"""Estimate where the eye lands first on a UI capture.

    python Python/verify/ui-attention.py build/ui-mockup-native/captures/*.png --out <dir>
    python Python/verify/ui-attention.py shot.png --box "Start render=1808,62,98,28" --ignore 336,84,1187,668

For each capture it writes a heat map with the first predicted fixations numbered, and prints how
strongly each named --box pulls the eye: its rank among the fixations and its mean attention as a
percentile of the interface.

This is a bottom-up saliency model (Itti, Koch and Niebur 1998): contrast in brightness, colour and
edge direction at several scales, then repeated "look at the strongest spot, then suppress it". It has
no trained weights and knows nothing about meaning or habit, so treat it as a way to compare two
layouts of the same screen, not as a measurement of real users.
"""
import argparse
import glob
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw
from scipy import ndimage

WORK_WIDTH = 960      # captures are scaled to this width before analysis
FOVEA = 0.035         # suppressed radius after a fixation, as a share of the width


def parse_box(text):
    x, y, w, h = (float(v) for v in text.split(","))
    return x, y, w, h


def normalize(m):
    """Itti's N(): favour maps with a few strong peaks over maps that are busy everywhere."""
    m = m - m.min()
    peak = m.max()
    if peak <= 1e-9:
        return np.zeros_like(m)
    m = m / peak
    local = ndimage.maximum_filter(m, size=31)
    peaks = m[(m == local) & (m > 0.05)]
    mean_peak = float(peaks.mean()) if peaks.size else 0.0
    return m * (1.0 - mean_peak) ** 2


def center_surround(channel):
    out = np.zeros_like(channel)
    for center in (1.0, 2.0, 4.0):
        fine = ndimage.gaussian_filter(channel, center)
        for ratio in (4.0, 8.0):
            out += normalize(np.abs(fine - ndimage.gaussian_filter(channel, center * ratio)))
    return out


def saliency(rgb, ignore=None):
    r, g, b = (rgb[..., i] for i in range(3))
    intensity = (r + g + b) / 3.0
    red_green = r - g
    blue_yellow = b - (r + g) / 2.0
    if ignore is not None:
        # The game picture is not interface: flatten it so its edges do not count.
        for channel in (intensity, red_green, blue_yellow):
            channel[ignore] = np.median(channel[~ignore])
    color = center_surround(red_green) + center_surround(blue_yellow)
    gx = ndimage.gaussian_filter(intensity, 1.5, order=(0, 1))
    gy = ndimage.gaussian_filter(intensity, 1.5, order=(1, 0))
    orientation = np.zeros_like(intensity)
    for angle in (0, 45, 90, 135):
        t = np.deg2rad(angle)
        orientation += center_surround(np.abs(gx * np.cos(t) + gy * np.sin(t)))
    s = normalize(center_surround(intensity)) + normalize(color) + normalize(orientation)
    s = ndimage.gaussian_filter(s, 6.0)
    if ignore is not None:
        s[ignore] = 0.0
    return s / max(float(s.max()), 1e-9)


def fixations(s, count):
    s = s.copy()
    radius = FOVEA * s.shape[1]
    yy, xx = np.mgrid[0:s.shape[0], 0:s.shape[1]]
    found = []
    for _ in range(count):
        y, x = np.unravel_index(int(np.argmax(s)), s.shape)
        found.append((float(x), float(y), float(s[y, x])))
        s *= 1.0 - np.exp(-((xx - x) ** 2 + (yy - y) ** 2) / (2.0 * radius ** 2))
    return found


def analyze(path, boxes, ignores, out_dir, count):
    image = Image.open(path).convert("RGB")
    scale = WORK_WIDTH / image.width
    small = image.resize((WORK_WIDTH, round(image.height * scale)), Image.LANCZOS)
    rgb = np.asarray(small, dtype=np.float64) / 255.0
    ignore = None
    if ignores:
        ignore = np.zeros(rgb.shape[:2], dtype=bool)
        for x, y, w, h in ignores:
            ignore[int(y * scale):int((y + h) * scale), int(x * scale):int((x + w) * scale)] = True
    s = saliency(rgb, ignore)
    order = fixations(s, count)

    heat = np.stack([s, np.clip(s * 1.6 - 0.6, 0, 1), np.zeros_like(s)], axis=-1)
    alpha = np.clip(s * 1.4, 0, 0.75)[..., None]
    shown = Image.fromarray(((rgb * 0.55 * (1 - alpha) + heat * alpha) * 255).clip(0, 255).astype(np.uint8))
    draw = ImageDraw.Draw(shown)
    for i, (x, y, _) in enumerate(order, 1):
        draw.ellipse((x - 9, y - 9, x + 9, y + 9), fill=(255, 255, 255), outline=(0, 0, 0))
        draw.text((x, y), str(i), fill=(0, 0, 0), anchor="mm")
    print(Path(path).name)
    print("  looks at: " + "  ".join(f"{i}:({x / scale:.0f},{y / scale:.0f})" for i, (x, y, _) in enumerate(order, 1)))
    interface = s[~ignore] if ignore is not None else s.ravel()
    for name, (x, y, w, h) in boxes:
        x0, y0, x1, y1 = (v * scale for v in (x, y, x + w, y + h))
        draw.rectangle((x0, y0, x1, y1), outline=(0, 255, 255))
        region = s[int(y0):max(int(y0) + 1, int(np.ceil(y1))), int(x0):max(int(x0) + 1, int(np.ceil(x1)))]
        rank = next((i for i, (fx, fy, _) in enumerate(order, 1) if x0 - 6 <= fx <= x1 + 6 and y0 - 6 <= fy <= y1 + 6), None)
        percentile = float((interface < region.mean()).mean() * 100.0) if region.size else 0.0
        print(f"  {name}: look #{rank if rank else f'>{count}'}, stronger than {percentile:.0f}% of the interface")
    if out_dir:
        out_dir.mkdir(parents=True, exist_ok=True)
        shown.save(out_dir / f"{Path(path).stem}-attention.png")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("captures", nargs="+", help="PNG captures (globs allowed)")
    ap.add_argument("--box", action="append", default=[], metavar="NAME=X,Y,W,H", help="a control to score, in capture pixels")
    ap.add_argument("--ignore", action="append", default=[], metavar="X,Y,W,H", help="an area that is not interface, such as the game picture")
    ap.add_argument("--out", type=Path, help="folder for the heat maps")
    ap.add_argument("--fixations", type=int, default=12)
    args = ap.parse_args()
    files = [f for pattern in args.captures for f in (sorted(glob.glob(pattern)) or [pattern])]
    boxes = [(name, parse_box(rect)) for name, _, rect in (b.partition("=") for b in args.box)]
    ignores = [parse_box(i) for i in args.ignore]
    missing = [f for f in files if not Path(f).is_file()]
    if missing:
        sys.exit(f"Not found: {', '.join(missing)}")
    for f in files:
        analyze(f, boxes, ignores, args.out, args.fixations)


if __name__ == "__main__":
    main()
