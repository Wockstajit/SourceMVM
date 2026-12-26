"""Behavior checks for the sticker, charm and StatTrak rules of a Blender take.

py -3 Python/tests/blender-take-item-math-tests.py
"""
import sys
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "blender"))

import blender_take_item_math as items  # noqa: E402


class SeedTests(unittest.TestCase):
    def test_seed_is_a_share_of_one_hundred_thousand(self):
        self.assertAlmostEqual(items.keychain_seed(69043), 0.69043)
        self.assertEqual(items.keychain_seed(0), 0.0)
        self.assertEqual(items.keychain_seed(250000), 1.0)


class ExpressionTests(unittest.TestCase):
    SEED = {"$KeychainSeed": 0.25}

    def evaluate(self, source):
        return items.evaluate_expression(source, self.SEED)

    def test_forms_charm_materials_use(self):
        self.assertAlmostEqual(self.evaluate("return lerp(-10,14,$KeychainSeed);"), -4.0)
        self.assertAlmostEqual(self.evaluate("return lerp(0,300,pow($KeychainSeed,2));"), 18.75)
        self.assertAlmostEqual(self.evaluate("return frac($KeychainSeed*7)*4;"), 3.0)
        self.assertEqual(self.evaluate("return float2(frac($KeychainSeed*2),$KeychainSeed);"), (0.5, 0.25))

    def test_assignments_and_comparisons(self):
        source = "v0 = $KeychainSeed*4;\nv1 = v0*($KeychainSeed<=.5)+9*($KeychainSeed>.5);\nreturn v1;"
        self.assertAlmostEqual(self.evaluate(source), 1.0)

    def test_expressions_are_read_from_a_material(self):
        text = ('Layer0\r\n{\r\n\t"g_fHueShift"\t"-7.5"\r\n\t"DynamicParams"\r\n\t{\r\n'
                '\t\t"g_fHueShift"\t"return lerp(-10,14,$KeychainSeed);"\r\n\t}\r\n}\r\n')
        self.assertEqual(items.dynamic_expressions(text), {"g_fHueShift": "return lerp(-10,14,$KeychainSeed);"})
        self.assertEqual(items.dynamic_expressions('Layer0\n{\n}\n'), {})

    def test_values_the_recording_lacks_are_not_invented(self):
        self.assertIsNone(self.evaluate("return clamp(1+$ent_weapon_shake.x*2,0,1);"))
        self.assertIsNone(self.evaluate("return unknown($KeychainSeed);"))
        self.assertIsNone(self.evaluate("return __import__('os');"))


class ModuleTests(unittest.TestCase):
    ASSETS = {0: {"model": "weapons/models/usp_silencer/weapon_pist_usp_silencer.vmdl"},
              1: {"model": "weapons/models/shared/stattrak/stattrak_module.vmdl"},
              2: {"model": "weapons/keychains/drboom/vmdl/kc_db_dimsum.vmdl"},
              3: {"model": "weapons/models/shared/nametag/nametag_module.vmdl"}}

    def test_each_module_shows_its_own_weapon_value(self):
        entities = [{"handle": 1, "asset": 0, "role": "weapon", "statTrak": 132, "charm": {"kit": 71, "seed": 88420}},
                    {"handle": 2, "asset": 0, "role": "viewWeapon", "statTrak": 7, "nameTag": "SHERIFF"},
                    {"handle": 3, "asset": 1, "role": "weaponModule", "wearer": 1},
                    {"handle": 4, "asset": 2, "role": "weaponModule", "wearer": 1},
                    {"handle": 5, "asset": 1, "role": "viewAttachment"},
                    {"handle": 6, "asset": 3, "role": "viewAttachment"},
                    {"handle": 7, "asset": 3, "role": "weaponModule", "wearer": 1}]
        self.assertEqual(items.module_values(entities, self.ASSETS), {
            (3, 1): ("statTrak", 132), (4, 2): ("charm", 88420),
            (5, 1): ("statTrak", 7), (6, 3): ("nameTag", "SHERIFF")})


class SettleTests(unittest.TestCase):
    ASSETS = ModuleTests.ASSETS
    HALF = 0.5 ** 0.5
    # Position, (x, y, z, w) and scale: at x=100, turned a quarter about the vertical axis.
    GUN = [100.0, 0.0, 0.0, 0.0, 0.0, HALF, HALF, 1.0]
    STILL = [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0]

    def gun(self, role, handle=1, world=None):
        return {"handle": handle, "asset": 0, "role": role, "world": world or self.GUN, "bones": [world or self.GUN]}

    def module(self, position, bones, handle=2, role="weaponModule"):
        entity = {"handle": handle, "asset": 3, "role": role, "world": [*position, 0.0, 0.0, 0.0, 1.0, 1.0],
                  "bones": bones}
        if role == "weaponModule":
            entity["wearer"] = 1
        return entity

    def assert_at(self, transform, position):
        for value, expected in zip(transform[:3], position):
            self.assertAlmostEqual(value, expected, places=4)

    def test_a_skeleton_the_game_never_set_up_is_dropped(self):
        world = self.module((103.0, 0.0, 0.0), [[0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0]])
        settled = items.settle_modules([self.gun("weapon"), world], self.ASSETS)[1]
        self.assertEqual(settled["bones"], [])
        self.assertEqual(settled["world"], world["world"])

    def test_a_drawn_skeleton_is_kept(self):
        bone = [103.5, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0]
        world = self.module((103.0, 0.0, 0.0), [bone])
        self.assertEqual(items.settle_modules([self.gun("droppedWeapon"), world], self.ASSETS)[1]["bones"], [bone])

    def test_a_module_left_behind_is_skipped(self):
        settled = items.settle_modules([self.gun("weapon"), self.module((100.0, 55.0, 0.0), [])], self.ASSETS)
        self.assertEqual([entity["role"] for entity in settled], ["weapon"])

    def test_the_hidden_guns_module_takes_the_first_person_pose(self):
        held = self.gun("viewWeapon", 3, self.STILL)
        drawn = self.module((2.0, 1.0, 0.0), [[2.0, 1.0, -1.0, 0.0, 0.0, 0.0, 1.0, 1.0]], 4, "viewAttachment")
        stale = self.module((10.0, 90.0, 0.0), [self.STILL])
        settled = items.settle_modules([self.gun("povWeapon"), held, drawn, stale], self.ASSETS)
        module = next(entity for entity in settled if entity["role"] == "povModule")
        self.assertEqual((module["handle"], module["wearer"]), (2, 1))
        # Two forward and one left of a gun that faces +Y and stands at x=100.
        self.assert_at(module["world"], (99.0, 2.0, 0.0))
        self.assert_at(module["bones"][0], (99.0, 2.0, -1.0))
        for value, expected in zip(module["world"][3:7], (0.0, 0.0, self.HALF, self.HALF)):
            self.assertAlmostEqual(value, expected, places=5)

    def test_without_a_first_person_copy_it_is_left_out(self):
        stale = self.module((10.0, 90.0, 0.0), [])
        settled = items.settle_modules([self.gun("povWeapon"), self.gun("viewWeapon", 3), stale], self.ASSETS)
        self.assertNotIn("povModule", [entity["role"] for entity in settled])


class ColorTests(unittest.TestCase):
    PIXELS = [[0.8, 0.1, 0.1], [0.4, 0.4, 0.4]]

    def test_default_values_stay_close_to_the_texture(self):
        # The shader's hue step blends a little towards gray by colorfulness, even with nothing set.
        kept = items.adjust_color(self.PIXELS, [1.0, 1.0])
        for row, original in zip(kept, self.PIXELS):
            for value, expected in zip(row, original):
                self.assertAlmostEqual(float(value), expected, delta=0.015)

    def test_hue_turns_colors_but_not_grays_and_only_inside_the_mask(self):
        turned = items.adjust_color(self.PIXELS, [1.0, 1.0], hue=120)
        self.assertGreater(turned[0][1], turned[0][0])  # red turned towards green
        for value in turned[1]:
            self.assertAlmostEqual(float(value), 0.4, places=5)
        outside = items.adjust_color(self.PIXELS, [0.0, 0.0], hue=120, brightness=2.0)
        self.assertAlmostEqual(float(outside[0][0]), 0.8, places=5)


class StickerTests(unittest.TestCase):
    SLOT = {"Offset": [0.1, -0.4], "Scale": 10.0, "Rotation": 0.0}

    def test_slot_position_moved_by_the_item(self):
        offset, scale, turns = items.sticker_transform(self.SLOT, {"offsetX": 0.02, "offsetY": -0.01, "rotation": 90})
        self.assertAlmostEqual(offset[0], 0.12)
        self.assertAlmostEqual(offset[1], -0.41)
        self.assertEqual(scale, 10.0)
        self.assertAlmostEqual(turns, 0.25)

    def test_slot_centre_maps_to_the_sticker_centre(self):
        offset, scale, turns = items.sticker_transform(self.SLOT, {})
        u, v = items.sticker_uv((0.5 + offset[0], 0.5 + offset[1]), offset, scale, turns)
        self.assertAlmostEqual(u, 0.5)
        self.assertAlmostEqual(v, 0.5)
        # One sticker width is 1 / scale of the second UV set.
        u, v = items.sticker_uv((0.5 + offset[0] + 0.05, 0.5 + offset[1]), offset, scale, turns)
        self.assertAlmostEqual(u, 1.0)
        self.assertAlmostEqual(v, 0.5)

    def test_positions_come_from_the_mesh_in_use(self):
        markup = [{"Index": 0, "Mesh": "body_legacy", "Scale": 22.0}, {"Index": 4, "Mesh": "body_legacy"},
                  {"Index": 0, "Mesh": "body_hd", "Scale": 19.0}]
        legacy = items.sticker_slots(markup, "weapon_snip_awp.body_legacy.001")
        self.assertEqual(sorted(legacy), [0, 4])
        self.assertEqual(legacy[0]["Scale"], 22.0)
        self.assertEqual(items.sticker_slots(markup, "weapon_snip_awp.body_hd")[0]["Scale"], 19.0)
        self.assertEqual(items.sticker_slots(markup, "weapon_snip_awp.scope"), {})

    def test_quarter_turn(self):
        u, v = items.sticker_uv((0.55, 0.5), (0.0, 0.0), 10.0, 0.25)
        self.assertAlmostEqual(u, 0.5)
        self.assertAlmostEqual(v, 1.0)


class StatTrakTests(unittest.TestCase):
    def test_leading_zeros_are_blank_and_the_last_digit_shows(self):
        self.assertEqual([items.stattrak_cell(132, i) for i in range(6)], [0, 0, 0, 2, 4, 3])
        self.assertEqual([items.stattrak_cell(0, i) for i in range(6)], [0, 0, 0, 0, 0, 1])
        self.assertEqual([items.stattrak_cell(6000, i) for i in range(6)], [0, 0, 7, 1, 1, 1])

    def test_digit_quads_move_to_their_cell(self):
        # The quad of digit i is authored at i + 1 + i cells.
        for position in range(6):
            authored = position + 1 + position * items.DIGIT_CELL + 0.01
            moved = items.stattrak_u(authored, 123456)
            cell = int((moved % 1.0) / items.DIGIT_CELL)
            self.assertEqual(cell, position + 2)


if __name__ == "__main__":
    unittest.main()
