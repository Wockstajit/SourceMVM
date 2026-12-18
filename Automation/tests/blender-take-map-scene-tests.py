"""Behavior checks for the Blender take's map cables and map sounds (engine-free parts).

Run with plain Python: py -3 Automation/tests/blender-take-map-scene-tests.py
"""
import sys
from pathlib import Path
import unittest

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

import blender_take_cables as cables  # noqa: E402
import blender_take_sounds as sounds  # noqa: E402
from blender_take_stationary import basis  # noqa: E402


CABLE_EFFECT = {
    "m_nMaxParticles": 1000,
    "m_Operators": [{"_class": "C_OP_BasicMovement", "m_Gravity": [0.0, 0.0, -255.0], "m_fDrag": 0.0}],
    "m_Constraints": [{"_class": "C_OP_RopeSpringConstraint",
                       "m_flRestLength": {"m_nType": "PF_TYPE_CONTROL_POINT_COMPONENT", "m_nControlPoint": 1,
                                          "m_nVectorComponent": 1, "m_flInputMin": 0.0, "m_flInputMax": 1.0,
                                          "m_flOutputMin": 1.0, "m_flOutputMax": 1.5}}],
    "m_Renderers": [{"_class": "C_OP_RenderCables", "m_hMaterial": "materials/cables/cable_black.vmat",
                     "m_nRoundness": 1}],
}


def straight_rope(length=512.0, slack=0.5):
    return {"classname": "path_particle_rope", "origin": [100.0, 200.0, 300.0], "angles": [0.0, 0.0, 0.0],
            "properties": {"pathnodes": [[0, 0, 0, 0, 0, 0, 0, 0, 0], [length, 0, 0, 0, 0, 0, 0, 0, 0]],
                           "radius": 2.0, "slack": slack, "particle_spacing": 32.0}}


class CableTests(unittest.TestCase):
    def test_numbers_from_text_and_arrays(self):
        self.assertEqual(cables.flat_numbers("[1 2.5, -3e1]"), [1.0, 2.5, -30.0])
        self.assertEqual(cables.flat_numbers([[1, 2], [3]]), [1.0, 2.0, 3.0])
        self.assertEqual(cables.path_nodes({"pathnodes": "0 0 0 0 0 0 0 0 0 64 0 0 0 0 0 0 0 0"}).shape, (2, 9))

    def test_pins_default_to_every_node(self):
        self.assertTrue(cables.node_pins({}, 3).all())
        self.assertEqual(cables.node_pins({"pathnodepinsenabled": "[true, false, true]"}, 3).tolist(),
                         [True, False, True])
        self.assertEqual(cables.node_pins({"pathnodepinsenabled": [True, False]}, 3).tolist(), [True, False, True])

    def test_segment_sample_count_follows_spacing(self):
        nodes = np.array([[0, 0, 0, 0, 0, 0, 0, 0, 0], [320, 0, 0, 0, 0, 0, 0, 0, 0]], dtype=float)
        positions, radii, pinned = cables.sample_rope(nodes, np.array([2.0, 2.0]), np.array([True, True]), 32.0)
        # max(4, ceil(320 / 32)) particles per segment, the end node shared, plus the last node.
        self.assertEqual(len(positions), 10)
        self.assertTrue(pinned[0] and pinned[-1] and not pinned[1:-1].any())
        short, _, _ = cables.sample_rope(nodes / 100, np.array([2.0, 2.0]), np.array([True, True]), 32.0)
        self.assertEqual(len(short), 4)

    def test_particle_budget_pins_the_cut_end(self):
        nodes = np.array([[0, 0, 0, 0, 0, 0, 0, 0, 0], [10000, 0, 0, 0, 0, 0, 0, 0, 0]], dtype=float)
        positions, _, pinned = cables.sample_rope(nodes, np.array([1.0, 1.0]), np.array([True, True]), 1.0, cap=50)
        self.assertEqual(len(positions), 50)
        self.assertTrue(pinned[-1])

    def test_control_point_number_provider(self):
        provider = CABLE_EFFECT["m_Constraints"][0]["m_flRestLength"]
        self.assertAlmostEqual(cables.number(provider, {1: (2.0, 0.5, 0.0)}, 1.0), 1.25)
        self.assertEqual(cables.number({"m_nType": "PF_TYPE_LITERAL", "m_flLiteralValue": 3.0}, {}, 1.0), 3.0)
        self.assertEqual(cables.number(None, {}, 0.9), 0.9)

    def test_cable_hangs_between_fixed_ends(self):
        built = cables.build_cable(straight_rope(), {cables.DEFAULT_EFFECT: CABLE_EFFECT}, basis)
        self.assertIsNotNone(built)
        (vertices, normals, uvs, quads, caps), effect = built
        self.assertEqual(effect.sides, 8)
        rings = len(vertices) // (effect.sides + 1)
        centers = vertices.reshape(rings, effect.sides + 1, 3).mean(axis=1)
        # The ends stay at the pinned nodes, moved to the entity's origin.
        self.assertTrue(np.allclose(centers[0], (100.0, 200.0, 300.0), atol=0.5))
        self.assertTrue(np.allclose(centers[-1], (612.0, 200.0, 300.0), atol=0.5))
        # The middle sags below the straight line under the downward gravity.
        self.assertLess(centers[rings // 2][2], 300.0 - 1.0)
        self.assertEqual(len(quads), (rings - 1) * effect.sides)
        self.assertTrue(np.allclose(np.linalg.norm(normals, axis=1), 1.0, atol=1e-6))

    def test_more_slack_hangs_lower(self):
        effects = {cables.DEFAULT_EFFECT: CABLE_EFFECT}

        def lowest(slack):
            (vertices, *_), effect = cables.build_cable(straight_rope(slack=slack), effects, basis)
            return vertices[:, 2].min()

        self.assertLess(lowest(1.0), lowest(0.0))

    def test_effect_without_cable_renderer_draws_nothing(self):
        self.assertIsNone(cables.build_cable(straight_rope(), {cables.DEFAULT_EFFECT: {"m_Renderers": []}}, basis))
        self.assertIsNone(cables.build_cable(straight_rope(), {}, basis))

    def test_entity_angles_rotate_the_path(self):
        rope = straight_rope()
        rope["angles"] = [0.0, 90.0, 0.0]
        (vertices, *_), effect = cables.build_cable(rope, {cables.DEFAULT_EFFECT: CABLE_EFFECT}, basis)
        rings = len(vertices) // (effect.sides + 1)
        end = vertices.reshape(rings, effect.sides + 1, 3).mean(axis=1)[-1]
        self.assertTrue(np.allclose(end, (100.0, 712.0, 300.0), atol=0.5))


EVENTS = {
    "Ambient.Wind": {"type": "csgo_mega", "volume": 0.5, "soundevent_01": "Ambient.Wind.Layer",
                     "distance_volume_mapping_curve": [[0, 1, 0, 0, 2, 2], [1200, 0.5, 0, 0, 2, 2], [3000, 0, 0, 0, 2, 2]]},
    "Ambient.Wind.Layer": {"vsnd_files_track_01": ["sounds/ambient/wind_01.vsnd"], "volume": 0.8,
                           "enable_retrigger": True, "retrigger_interval_min": 2.0, "retrigger_interval_max": 4.0},
    "Ambient.Hum": {"vsnd_files_track_01": "sounds/ambient/hum.vsnd", "distance_max": 800},
}


class SoundTests(unittest.TestCase):
    def test_start_silent_and_spawn_flags(self):
        generic = {"classname": "ambient_generic", "properties": {"message": "Ambient.Hum", "health": 5}}
        self.assertEqual(sounds.entity_events(generic), (["Ambient.Hum"], 0.5, None))
        generic["properties"]["spawnflags"] = 16
        self.assertIsNone(sounds.entity_events(generic))
        point = {"classname": "snd_event_point", "properties": {"soundname": "Ambient.Hum"}}
        self.assertIsNone(sounds.entity_events(point))
        point["properties"]["startonspawn"] = True
        self.assertEqual(sounds.entity_events(point)[0], ["Ambient.Hum"])
        scape = {"classname": "env_soundscape", "properties": {"soundscape": "Ambient.Wind", "radius": 512}}
        self.assertEqual(sounds.entity_events(scape), (["Ambient.Wind"], 1.0, 512.0))

    def test_layers_follow_child_events_and_multiply_volume(self):
        layers = sounds.event_layers("Ambient.Wind", EVENTS)
        self.assertEqual(len(layers), 1)
        event, files, volume = layers[0]
        self.assertEqual(files, ["sounds/ambient/wind_01.vsnd"])
        self.assertAlmostEqual(volume, 0.4)
        self.assertEqual(sounds.event_layers("Missing", EVENTS), [])

    def test_reach_from_curve_or_distance(self):
        self.assertEqual(sounds.reach(EVENTS["Ambient.Wind"], 0.0), 1200.0)
        self.assertEqual(sounds.reach(EVENTS["Ambient.Hum"], 0.0), 800.0)

    def test_schedule(self):
        looped = sounds.schedule({}, {"loopStart": 0}, 30.0, "a")
        self.assertEqual(looped, [(0.0, True)])
        self.assertEqual(sounds.schedule({}, {"loopStart": -1}, 30.0, "a"), [(0.0, False)])
        layer = EVENTS["Ambient.Wind.Layer"]
        first = sounds.schedule(layer, {"loopStart": -1}, 30.0, "seed")
        self.assertEqual(first, sounds.schedule(layer, {"loopStart": -1}, 30.0, "seed"))
        gaps = np.diff([start for start, _ in first])
        self.assertTrue(len(first) >= 7 and (gaps >= 2.0).all() and (gaps <= 4.0).all())
        self.assertTrue(all(start < 30.0 for start, _ in first))


if __name__ == "__main__":
    unittest.main()
