"""Verify the Blender effects compositor with generated, frame-identified video plates."""

import argparse
from pathlib import Path
import subprocess
import sys
import wave
from tempfile import TemporaryDirectory

try:
    import bpy
except ImportError:
    # Runs inside Blender (Docs/features/blender-take.md); plain Python, as in CI, skips it.
    print("skipped: blender-effects-plate-tests.py needs Blender's Python")
    sys.exit(0)
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "blender"))
from blender_take import add_native_viewmodel_overlay, composite_viewmodel, pack_scene_assets
from blender_take_smoke import write_grayscale_png


def write_movie(ffmpeg, file, rgb):
    subprocess.run([str(ffmpeg), "-v", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", "32x32",
                    "-framerate", "64", "-i", "-", "-c:v", "ffv1", str(file)], input=rgb.tobytes(), check=True)


def run(ffmpeg, folder):
    clean = np.full((4, 32, 32, 3), 100, dtype=np.uint8)
    clean[:, 16:24, 20:29] = 220
    beauty = clean.copy()
    matte = np.zeros_like(beauty)
    # The first retained sample is source frame 1. Each test region has a unique effect.
    beauty[1, 8:16, 4:12] = (240, 230, 220)
    beauty[1, 16:24, 12:20] = (5, 5, 5)
    beauty[2, 8:16, 20:28] = (240, 230, 220)
    beauty[1, 16:24, 20:25] = 150
    # An isolated pixel happens to match the original scene under an opaque cloud.
    beauty[1, 18, 22] = clean[1, 18, 22]
    beauty[2, 16:24, 20:25] = 150
    beauty[:, 24:30, 24:30] = (20, 210, 50)
    matte[:, 24:30, 24:30] = 255
    paths = [folder / f"{name}.mkv" for name in ("beauty", "matte", "clean")]
    for file, video in zip(paths, (beauty, matte, clean)):
        write_movie(ffmpeg, file, video)
    from blender_take_foreground import light_curve
    # Two brightness levels inside an identical mask, with pre-roll excluded.
    lit = beauty.copy()
    lit[1, 24:30, 24:30] = 50
    lit[2, 24:30, 24:30] = 160
    write_movie(ffmpeg, folder / "lit.mkv", lit)
    values = light_curve(folder / "lit.mkv", paths[1], 1, 2, 64)
    assert values is not None and values[0] < .1 and values[1] > .9
    smoke = np.zeros((32, 32), dtype=np.float32)
    smoke[16:24, 20:29] = 1
    for frame, opacity in enumerate((smoke, np.zeros_like(smoke)), 1):
        write_grayscale_png(folder / f"smoke-{frame:06}.png", opacity)

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    foreground = bpy.data.scenes.new("Editable first-person test")
    for target in (scene, foreground):
        camera = bpy.data.objects.new("Camera", bpy.data.cameras.new("Camera"))
        target.collection.objects.link(camera)
        target.camera = camera
        target.render.resolution_x = target.render.resolution_y = 64
        target.render.resolution_percentage = 50
        target.render.fps = 64
        target.frame_end = 2
    composite_viewmodel(scene, foreground)
    add_native_viewmodel_overlay(scene, *paths, first_frame=1, smoke_opacity=folder / "smoke-000001.png")
    tree = scene.compositing_node_group
    base = tree.nodes.new('CompositorNodeRGB')
    base.outputs[0].default_value = (0.15, 0.15, 0.15, 1)
    world = next(node for node in tree.nodes if node.label == "Replay world")
    for link in list(world.outputs['Image'].links):
        tree.links.new(base.outputs[0], link.to_socket)

    def render(frame, name):
        scene.frame_set(frame)
        output = folder / f"{name}.png"
        scene.render.image_settings.file_format = 'PNG'
        scene.render.filepath = str(output)
        bpy.ops.render.render(write_still=True)
        image = bpy.data.images.load(str(output))
        pixels = np.asarray(image.pixels[:]).reshape((32, 32, 4))[::-1]
        bpy.data.images.remove(image)
        return pixels

    first, second = render(1, "render-1"), render(2, "render-2")
    assert first[12, 8, :3].mean() > second[12, 8, :3].mean() + 0.20
    assert second[12, 24, :3].mean() > first[12, 24, :3].mean() + 0.20
    assert first[20, 16, :3].mean() < second[20, 16, :3].mean() - 0.15
    assert abs(first[18, 22, :3].mean() - 220 / 255) < 0.025
    assert abs(first[20, 22, :3].mean() - 150 / 255) < 0.025
    assert first[20, 22, :3].mean() > second[20, 22, :3].mean() + 0.3
    assert np.allclose(first[20, 27, :3], second[20, 27, :3], atol=0.005)
    assert first[26, 26, 1] > first[26, 26, 0] + 0.20
    controls = scene.collection.children["Effects"].objects["Native capture controls"]
    controls["Captured effects"] = False
    controls.update_tag()
    effects_off = render(1, "world-effects-off")
    assert first[12, 8, :3].mean() > effects_off[12, 8, :3].mean() + 0.20
    assert effects_off[26, 26, 1] > effects_off[26, 26, 0] + 0.20
    controls["Captured viewmodel"] = False
    controls.update_tag()
    both_off = render(1, "both-off")
    assert both_off[26, 26, 1] - both_off[26, 26, 0] < 0.05

    # Saved projects should follow their adjacent plates and keep audio inside the file.
    audio = folder / "audio.wav"
    with wave.open(str(audio), "wb") as wav:
        wav.setparams((1, 2, 8000, 0, "NONE", ""))
        wav.writeframes(bytes(16000))
    strips = foreground.sequence_editor_create().strips
    strips.new_movie("Reference", str(paths[0]), channel=1, frame_start=1)
    strips.new_sound("Audio", str(audio), channel=2, frame_start=1)
    output = folder / "packed.blend"
    pack_scene_assets(output)
    bpy.ops.wm.save_as_mainfile(filepath=str(output), relative_remap=False)
    bpy.ops.wm.open_mainfile(filepath=str(output), use_scripts=False)
    assert bpy.data.sounds[0].packed_file
    movies = [strip for scene in bpy.data.scenes if scene.sequence_editor
              for strip in scene.sequence_editor.strips if strip.type == 'MOVIE']
    sequences = [image for image in bpy.data.images if image.source == 'SEQUENCE']
    assert movies and sequences and len(bpy.data.movieclips) == 3
    for media in [*movies, *sequences, *bpy.data.movieclips]:
        assert media.filepath.startswith("//") and Path(bpy.path.abspath(media.filepath)).is_file(), media.filepath


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ffmpeg', type=Path, required=True)
    args = parser.parse_args(sys.argv[sys.argv.index('--') + 1:])
    # Blender renders treat braces in a file path as template variables.
    with TemporaryDirectory(prefix='mvm-compositor-', dir=Path.cwd()) as directory:
        try:
            run(args.ffmpeg.resolve(), Path(directory))
        finally:
            bpy.ops.wm.read_factory_settings(use_empty=True)
    print('Blender effects plate tests passed.')
