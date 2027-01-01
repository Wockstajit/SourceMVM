#!/usr/bin/env python3
"""Behavior checks for Python/verify/measure-temporal-noise.py: a still burst scores zero,
a flickering patch is found where it is, and region boxes score only their own pixels."""

from pathlib import Path
import contextlib
import importlib.util
import io
import json
import struct
import tempfile

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("temporal_noise", ROOT / "Python" / "verify" / "measure-temporal-noise.py")
tn = importlib.util.module_from_spec(spec)
assert spec.loader is not None
spec.loader.exec_module(tn)


def bmp(width, height, pixel):
    """A bottom-up 24 bit BMP; pixel(x, y) gives a grey level with y counted from the top."""
    stride = ((24 * width + 31) // 32) * 4
    rows = bytearray()
    for y in range(height - 1, -1, -1):
        row = bytearray()
        for x in range(width):
            row += bytes([pixel(x, y)]) * 3
        rows += row + b"\0" * (stride - len(row))
    header = b"BM" + struct.pack("<IHHI", 54 + len(rows), 0, 0, 54)
    info = struct.pack("<IiiHHIIiiII", 40, width, height, 1, 24, 0, len(rows), 2835, 2835, 0, 0)
    return header + info + bytes(rows)


def run(folder, *extra):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        code = tn.main([str(folder), "--frames", "0", *extra])
    return code, (json.loads(out.getvalue()) if code == 0 else None)


with tempfile.TemporaryDirectory() as tmp:
    still = Path(tmp) / "still"
    still.mkdir()
    for i in range(4):
        (still / f"{i:04d}.bmp").write_bytes(bmp(10, 6, lambda x, y: 10 * x + y))
    code, result = run(still)
    assert code == 0 and result["frames"] == 4 and result["recorded"] == 4, result
    assert result["full"]["mean_std"] == 0.0 and result["full"]["mean_frame_step"] == 0.0, result

    # A 2x2 patch in the top-left corner alternates between 100 and 120: std 10, step 20.
    flicker = Path(tmp) / "flicker"
    flicker.mkdir()
    for i in range(4):
        level = 100 if i % 2 == 0 else 120
        (flicker / f"{i:04d}.bmp").write_bytes(bmp(10, 6, lambda x, y: level if x < 2 and y < 2 else 50))
    heat = Path(tmp) / "heat.png"
    code, result = run(flicker, "--region", "patch=0,0,2,2", "--region", "rest=2,2,8,4", "--heatmap", str(heat))
    assert code == 0, code
    assert result["patch"]["mean_std"] == 10.0 and result["patch"]["mean_frame_step"] == 20.0, result
    assert result["patch"]["pct_std_over_6"] == 100.0, result
    assert result["rest"]["mean_std"] == 0.0 and result["rest"]["pct_std_over_2"] == 0.0, result
    assert heat.read_bytes()[:8] == b"\x89PNG\r\n\x1a\n"

    one = Path(tmp) / "one"
    one.mkdir()
    (one / "0000.bmp").write_bytes(bmp(4, 4, lambda x, y: 0))
    with contextlib.redirect_stderr(io.StringIO()):
        code, _ = run(one)
    assert code == 2, code

print("temporal-noise-tests: all passed")
