"""Score temporal noise in a burst of frames taken from a still camera.

Record a few seconds with the camera still and game time frozen, for example:

    sv_cheats 1; host_timescale 0.0001
    mirv_streams record format bmp; mirv_streams record screen enabled 1
    mirv_streams record start ... mirv_streams record end

then point this at the folder of BMP frames. With the scene frozen, any pixel that
changes between frames is renderer noise (sampling, denoiser or history instability).

    py -3 Python/verify/measure-temporal-noise.py <frames_dir> [--frames 9]
        [--region glass=640,300,200,180] [--heatmap noise.png] [--json noise.json]

Needs numpy. Levels are 8-bit display values of luma.
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
import zlib
from pathlib import Path

import numpy as np


def read_bmp(path: Path) -> np.ndarray:
    """Return an (h, w, 3) uint8 RGB array from an uncompressed 24 or 32 bit BMP."""
    data = path.read_bytes()
    if len(data) < 54 or data[:2] != b"BM":
        raise ValueError(f"{path}: not a BMP")
    offset = struct.unpack_from("<I", data, 10)[0]
    width, height = struct.unpack_from("<ii", data, 18)
    bpp = struct.unpack_from("<H", data, 28)[0]
    if bpp not in (24, 32) or width <= 0 or height == 0:
        raise ValueError(f"{path}: unsupported BMP ({width}x{height}, {bpp} bpp)")
    rows = abs(height)
    stride = ((bpp * width + 31) // 32) * 4
    if len(data) < offset + stride * rows:
        raise ValueError(f"{path}: truncated")
    raw = np.frombuffer(data, dtype=np.uint8, count=stride * rows, offset=offset).reshape(rows, stride)
    pixels = raw[:, : width * (bpp // 8)].reshape(rows, width, bpp // 8)[:, :, 2::-1]
    return pixels[::-1] if height > 0 else pixels


def write_png(path: Path, rgb: np.ndarray) -> None:
    height, width, _ = rgb.shape
    rows = np.concatenate([np.zeros((height, 1), dtype=np.uint8), rgb.reshape(height, width * 3)], axis=1)

    def chunk(tag: bytes, payload: bytes) -> bytes:
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload))

    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", header)
        + chunk(b"IDAT", zlib.compress(rows.tobytes(), 6))
        + chunk(b"IEND", b"")
    )


def luma(rgb: np.ndarray) -> np.ndarray:
    return rgb[..., 0] * 0.2126 + rgb[..., 1] * 0.7152 + rgb[..., 2] * 0.0722


def pick_frames(paths: list[Path], count: int) -> list[Path]:
    if count <= 0 or count >= len(paths):
        return paths
    indices = np.linspace(0, len(paths) - 1, count).round().astype(int)
    return [paths[i] for i in indices]


def score(std: np.ndarray, step: np.ndarray) -> dict:
    return {
        "mean_std": round(float(std.mean()), 3),
        "p95_std": round(float(np.percentile(std, 95)), 3),
        "p99_std": round(float(np.percentile(std, 99)), 3),
        "pct_std_over_2": round(float((std > 2.0).mean() * 100.0), 3),
        "pct_std_over_6": round(float((std > 6.0).mean() * 100.0), 3),
        "mean_frame_step": round(float(step.mean()), 3),
    }


def measure(frames: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """frames is (n, h, w) luma. Returns per-pixel std and mean consecutive-frame difference."""
    std = frames.std(axis=0)
    step = np.abs(np.diff(frames, axis=0)).mean(axis=0)
    return std, step


def heatmap(base: np.ndarray, std: np.ndarray) -> np.ndarray:
    """Black -> red -> yellow -> white over a dimmed copy of the first frame."""
    heat = np.clip(std / 12.0, 0.0, 1.0)
    colour = np.stack(
        [np.clip(heat * 3.0, 0, 1), np.clip(heat * 3.0 - 1.0, 0, 1), np.clip(heat * 3.0 - 2.0, 0, 1)], axis=-1
    )
    dim = luma(base.astype(np.float32))[..., None] / 255.0 * 0.35
    weight = np.clip(heat * 4.0, 0.0, 1.0)[..., None]
    return (np.clip(dim * (1.0 - weight) + colour * weight, 0, 1) * 255.0).astype(np.uint8)


def parse_region(text: str) -> tuple[str, tuple[int, int, int, int]]:
    name, _, box = text.partition("=")
    values = tuple(int(v) for v in box.split(","))
    if not name or len(values) != 4 or values[2] <= 0 or values[3] <= 0:
        raise argparse.ArgumentTypeError("region must be name=x,y,w,h")
    return name, values


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("frames_dir", type=Path)
    parser.add_argument("--frames", type=int, default=9, help="evenly spaced frames to compare (0 = all)")
    parser.add_argument("--region", type=parse_region, action="append", default=[])
    parser.add_argument("--heatmap", type=Path)
    parser.add_argument("--json", type=Path)
    args = parser.parse_args(argv)

    paths = sorted(args.frames_dir.rglob("*.bmp"))
    if len(paths) < 2:
        print(f"need at least 2 BMP frames under {args.frames_dir}", file=sys.stderr)
        return 2
    chosen = pick_frames(paths, args.frames)

    first = read_bmp(chosen[0])
    stack = np.empty((len(chosen), first.shape[0], first.shape[1]), dtype=np.float32)
    for i, path in enumerate(chosen):
        stack[i] = luma((first if i == 0 else read_bmp(path)).astype(np.float32))
    std, step = measure(stack)

    result = {"frames": len(chosen), "recorded": len(paths), "full": score(std, step)}
    for name, (x, y, w, h) in args.region:
        result[name] = score(std[y : y + h, x : x + w], step[y : y + h, x : x + w])

    text = json.dumps(result, indent=2)
    print(text)
    if args.json:
        args.json.write_text(text + "\n", encoding="utf-8")
    if args.heatmap:
        write_png(args.heatmap, heatmap(first, std))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
