"""Render a selection of matching ticks from a SourceMVM project in background Blender."""
import argparse
import json
import struct
import sys
import time
from pathlib import Path

import bpy

sys.path.insert(0, str(Path(__file__).resolve().parent))
from blender_take import read_take
from blender_take_preview import check_blender_idle, enable_optix, limit_render_size, prepare_eevee


def preview_textures(limit):
    """Scale ordinary packed material images in memory for a disposable render."""
    if not bpy.app.background:
        raise RuntimeError("Texture previews require a background process")
    count = 0
    for image in bpy.data.images:
        if (image.source != 'FILE' or image.library or not image.packed_file or image.is_dirty
                or "mvm_atlas" in image or image.name.startswith("Smoke density ")
                or not image.filepath.lower().endswith(".png")
                or image.filepath.lower().endswith((".atlas.png", "sun-shadows.png"))):
            continue
        header = image.packed_file.data[:25]
        if len(header) < 25 or header[1:4] != b"PNG" or header[24] != 8:
            continue
        w, h = struct.unpack_from(">II", header, 16)
        if max(w, h) > limit:
            scale = limit / max(w, h)
            image.scale(max(1, round(w * scale)), max(1, round(h * scale)))
            count += 1
    print(f"Using {count} temporary material previews, up to {limit}px", flush=True)


def run(args):
    exclusive = getattr(args, "exclusive", False)
    if exclusive:
        check_blender_idle()
    scene = next(item for item in bpy.data.scenes if "mvm_demo_in_tick" in item)
    bpy.context.window.scene = scene
    start, end = scene["mvm_demo_in_tick"], scene["mvm_demo_out_tick_exclusive"]
    manifest, frames, _, _ = read_take(args.take, start, end)
    if scene.frame_end != len(frames) or scene.render.fps != manifest["outputFps"]:
        raise ValueError("Blender and the recorded frame range disagree")
    if (scene.render.resolution_x, scene.render.resolution_y) != (manifest["width"], manifest["height"]):
        raise ValueError("Comparison requires the native resolution")
    controls = scene.objects.get("Native capture controls")
    volumes = [obj for obj in scene.objects if obj.get("mvm_smoke_geometry")]
    print(f"Comparison: {len(frames)} frames, {len(volumes)} editable volumes", flush=True)
    for obj in volumes:
        material = obj.data.materials[0]
        images = [node.image for node in material.node_tree.nodes if node.type == 'TEX_IMAGE']
        print(obj.name, obj.get("mvm_smoke_states"), "packed", all(im.packed_file for im in images), flush=True)
    limit_render_size(bpy.data.scenes, getattr(args, "percentage", 75))
    if args.samples <= 0:
        raise ValueError("Samples must be positive")
    engine = getattr(args, "engine", None) or ("CYCLES" if getattr(args, "optix", False) else scene.render.engine)
    if engine == 'CYCLES':
        enable_optix()
    elif engine == 'BLENDER_EEVEE':
        prepare_eevee(scene)
    else:
        raise ValueError(f"Unsupported engine {engine}")
    for item in bpy.data.scenes:
        if item.name == "CS2 replay reference":
            continue
        item.render.image_settings.file_format = 'PNG'
        item.render.image_settings.color_mode = 'RGB'
        item.render.compositor_device = 'GPU'
        item.render.engine = engine
        if engine == 'CYCLES':
            item.cycles.device = 'GPU'
            item.cycles.samples = args.samples
            item.cycles.use_denoising = True
            item.cycles.denoiser = 'OPTIX'
            item.cycles.denoising_use_gpu = True
        else:
            item.eevee.taa_render_samples = args.samples
    print(f"{engine} at {scene.render.resolution_percentage}% with {args.samples} samples", flush=True)
    args.output.mkdir(exist_ok=True, parents=True)
    limit = getattr(args, "texture_limit", 0)
    settings = {"engine": engine, "percentage": scene.render.resolution_percentage,
                "samples": args.samples, "textureLimit": limit}
    info = args.output / 'render-settings.json'
    if info.exists():
        if json.loads(info.read_text(encoding='utf-8')) != settings:
            raise ValueError("Use a new comparison folder when changing engine, scale or samples")
    elif any(args.output.glob("*.png")):
        raise ValueError("Choose a new comparison folder for this preview")
    else:
        info.write_text(json.dumps(settings, indent=2), encoding='utf-8')
    if limit:
        preview_textures(limit)
    for tick in args.ticks:
        matches = [i for i, frame in enumerate(frames, 1) if frame.tick == tick]
        if len(matches) != 1:
            raise ValueError(f"Expected a unique recorded frame for tick {tick}")
        for mode in args.modes:
            dest = args.output / f"{mode}-{tick}.png"
            if dest.is_file():
                continue
            if exclusive:
                check_blender_idle()
            if controls:
                controls["Captured effects"] = mode == "capture"
                controls["Captured viewmodel"] = mode != "editable"
                controls.update_tag()
            scene.frame_set(matches[0])
            scene.render.filepath = str(dest)
            print(f"Rendering {tick}, Blender frame {matches[0]}, {mode}", flush=True)
            started = time.perf_counter()
            result = bpy.ops.render.render(write_still=True, scene=scene.name)
            seconds = time.perf_counter() - started
            if 'FINISHED' not in result or not dest.is_file():
                raise RuntimeError(f"Render failed for tick {tick}, mode {mode}")
            print(f"Rendered {dest.name} in {seconds:.2f}s", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--take", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--ticks", type=int, nargs="+", required=True)
    parser.add_argument("--modes", choices=("capture", "volume", "editable"), nargs="+", default=["capture"])
    parser.add_argument("--exclusive", action="store_true", help="Check for competing Windows Blender jobs between frames")
    parser.add_argument("--samples", type=int, default=8)
    parser.add_argument("--percentage", type=int, default=75, help="Maximum render scale, capped at 960 x 540")
    parser.add_argument("--texture-limit", type=int, choices=(512, 1024, 2048), default=0,
                        help="Temporary limit for packed material PNGs in background previews")
    engines = parser.add_mutually_exclusive_group()
    engines.add_argument("--optix", dest="engine", action="store_const", const="CYCLES")
    engines.add_argument("--eevee", dest="engine", action="store_const", const="BLENDER_EEVEE")
    run(parser.parse_args(sys.argv[sys.argv.index("--") + 1:]))
