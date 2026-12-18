"""Behavior checks for the Blender take's water depth fill and time-of-day sun (engine-free parts).

Blender's modules are replaced by empty stand-ins, so this runs with plain Python:
py -3 Automation/tests/blender-take-water-daytime-tests.py
"""
import math
import sys
import types
from pathlib import Path
import unittest

import numpy as np


def stand_in_blender():
    """Empty bpy, bmesh and mathutils modules: these tests never reach Blender calls."""
    for name in ("bpy", "bmesh", "mathutils", "mathutils.geometry"):
        sys.modules.setdefault(name, types.ModuleType(name))
    mathutils = sys.modules["mathutils"]
    mathutils.Vector = getattr(mathutils, "Vector", lambda values: np.asarray(values, float))
    mathutils.Matrix = getattr(mathutils, "Matrix", lambda rows: np.asarray(rows, float))
    mathutils.geometry = sys.modules["mathutils.geometry"]
    mathutils.geometry.barycentric_transform = getattr(mathutils.geometry, "barycentric_transform", None)


stand_in_blender()
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

import blender_take_daytime as daytime  # noqa: E402
import blender_take_water as water  # noqa: E402


def evaluate(expression, hour, on):
    """Evaluate a driver expression the way Blender's simple expressions do."""
    names = {"sin": math.sin, "cos": math.cos, "asin": math.asin, "sqrt": math.sqrt, "pow": math.pow,
             "min": min, "max": max, "h": hour, "on": on}
    return eval(expression, {"__builtins__": {}}, names)


def lamp_toward(rotation_x, rotation_z):
    """Where a lamp with XYZ Euler (x, 0, z) points its +Z, the direction toward the light."""
    cx, sx, cz, sz = math.cos(rotation_x), math.sin(rotation_x), math.cos(rotation_z), math.sin(rotation_z)
    rx = np.array(((1, 0, 0), (0, cx, -sx), (0, sx, cx)))
    rz = np.array(((cz, -sz, 0), (sz, cz, 0), (0, 0, 1)))
    return rz @ rx @ np.array((0.0, 0.0, 1.0))


class SunTests(unittest.TestCase):
    height, compass = math.radians(40.0), math.radians(-120.0)

    def toward(self, hour, on):
        elevation, azimuth = daytime.aim_expressions(self.height, self.compass)
        x = evaluate(f"1.57079633 - {elevation}", hour, on)
        z = evaluate(f"{azimuth} + 1.57079633", hour, on)
        return lamp_toward(x, z)

    def test_off_and_noon_keep_the_maps_sun(self):
        expected = np.array((math.cos(self.height) * math.cos(self.compass),
                             math.cos(self.height) * math.sin(self.compass), math.sin(self.height)))
        for hour, on in ((3.0, 0), (12.0, 1), (12.0, 0)):
            np.testing.assert_allclose(self.toward(hour, on), expected, atol=1e-6)

    def test_sun_turns_and_sets(self):
        afternoon = self.toward(15.0, 1)
        self.assertLess(afternoon[2], math.sin(self.height))
        turned = math.degrees(math.atan2(afternoon[1], afternoon[0]) - self.compass) % 360
        self.assertAlmostEqual(turned, 45.0, places=4)
        self.assertAlmostEqual(self.toward(18.0, 1)[2], 0.0, places=6)
        self.assertLess(self.toward(23.0, 1)[2], 0.0)

    def test_strength_fades_after_sunset_and_warms_at_dusk(self):
        self.assertAlmostEqual(evaluate(daytime.SUN_UP, 12.0, 1), 1.0)
        self.assertAlmostEqual(evaluate(daytime.SUN_UP, 21.0, 1), 0.0)
        self.assertAlmostEqual(evaluate(daytime.SUN_UP, 2.0, 0), 1.0)
        self.assertAlmostEqual(evaluate(daytime.WARM, 12.0, 1), 0.0)
        self.assertGreater(evaluate(daytime.WARM, 17.5, 1), 0.5)


class WaterFillTests(unittest.TestCase):
    def test_loose_triangles_share_positions(self):
        positions = np.array(((0, 0, 0), (1, 0, 0), (0, 1, 0), (1, 0, 0.00001), (1, 1, 0), (0, 1, 0)))
        index, edges = water.welded(positions, [(0, 1), (3, 4)], 0.01)
        self.assertEqual(index[1], index[3])
        self.assertEqual(index[2], index[5])
        self.assertEqual(len(set(index.tolist())), 4)
        self.assertEqual(edges.tolist(), [[index[0], index[1]], [index[1], index[4]]])

    def test_missing_depth_borrows_from_measured_neighbours(self):
        # A row of eight positions: measured at the start, nothing below the rest.
        values = np.array((10.0, 20.0, 0, 0, 0, 0, 0, 0))
        known = np.array((True, True, False, False, False, False, False, False))
        edges = [(i, i + 1) for i in range(7)]
        filled, now = water.spread(values, known, edges, rings=2)
        self.assertEqual(now.tolist(), [True] * 4 + [False] * 4)
        self.assertEqual(filled[2], 20.0)
        self.assertEqual(filled[3], 20.0)

    def test_buried_edge_fills_however_far(self):
        values = np.array((12.0, 0, 0, 0, 0))
        known = np.array((True, False, False, False, False))
        buried = np.array((False, True, True, True, False))
        filled, now = water.spread(values, known, [(i, i + 1) for i in range(4)], rings=1, unlimited=buried)
        self.assertEqual(now.tolist(), [True, True, True, True, False])
        self.assertTrue(np.all(filled[:4] == 12.0))


if __name__ == "__main__":
    unittest.main()
