"""Exercise the staged pack verifier through its command-line entry point."""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


VERIFIER = Path(__file__).resolve().parents[2] / "Python/fx/verify-fx-pack.py"


class VerifyFxPackTests(unittest.TestCase):
    def test_reports_unstaged_pack_children_once(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            stage = root / "stage"
            content = root / "content"
            rules = root / "rules.cpp"
            rules.write_text('FXRULE("particles/stock.vpcf", "fixture", "parent"),\n')
            folder = "particles/filmmaker/insurgency/fixture"
            parent = f"{folder}/parent.vpcf"
            less = f"{folder}/parent_less.vpcf"
            compiled_child = f"{folder}/from_compiled.vpcf"
            nested_child = f"{folder}/nested.vpcf"
            authored_only = f"{folder}/uncompiled_edit.vpcf"
            stock = "particles/impact_fx/impact_grass.vpcf"
            (stage / folder).mkdir(parents=True)
            (content / folder).mkdir(parents=True)
            (stage / (parent + "_c")).write_bytes(
                "\0".join([less, compiled_child, stock, compiled_child]).encode())
            (stage / (less + "_c")).write_bytes("\0".join([parent, nested_child]).encode())
            (content / less).write_text(f'm_ChildRef = resource:"{authored_only}"\n')
            command = [sys.executable, str(VERIFIER), "--stage", str(stage),
                       "--rules", str(rules), "--content", str(content)]

            missing = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertEqual(missing.returncode, 1, missing.stdout + missing.stderr)
            self.assertIn("CHILD NOT STAGED: 2", missing.stdout)
            self.assertEqual(missing.stdout.count(compiled_child), 1)
            self.assertEqual(missing.stdout.count(nested_child), 1)
            self.assertNotIn(stock, missing.stdout)
            self.assertNotIn(authored_only, missing.stdout)

            for child in (compiled_child, nested_child):
                (stage / (child + "_c")).write_bytes(b"")
            complete = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertEqual(complete.returncode, 0, complete.stdout + complete.stderr)
            self.assertRegex(complete.stdout, r"systems reached\s+: 4\b")

    def test_legacy_stager_still_copies_authored_children(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            game, content, dest = root / "game", root / "content", root / "dest"
            pack = Path("particles/filmmaker/povarehok")
            regular = pack / "regular/explosions_fx/ac_grenade_explosion.vpcf"
            less = pack / "less/smoke/explosions_fx/ac_grenade_explosion.vpcf"
            child = pack / "regular/explosions_fx/child.vpcf"
            for particle in (regular, less, child):
                compiled = game / (particle.as_posix() + "_c")
                compiled.parent.mkdir(parents=True, exist_ok=True)
                compiled.write_bytes(b"fixture")
            (content / regular.parent).mkdir(parents=True)
            (content / regular).write_text(f'm_ChildRef = resource:"{child.as_posix()}"\n')
            result = subprocess.run(
                [sys.executable, str(VERIFIER.with_name("stage-legacy-he.py")), "--legacy-game-root",
                 str(game), "--legacy-content-root", str(content), "--game-root", str(dest)],
                capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual((dest / (child.as_posix() + "_c")).read_bytes(), b"fixture")


if __name__ == "__main__":
    unittest.main()
