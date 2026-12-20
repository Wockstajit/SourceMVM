"""Measure scene evaluation, Workbench renders or playback in Blender's UI."""

import argparse
import ctypes
import json
from pathlib import Path
import statistics
import struct
import sys
from tempfile import TemporaryDirectory
import time

import bpy

sys.path.insert(0, str(Path(__file__).resolve().parent))
from blender_take_preview import activate_colors, enable_optix, limit_render_size


def memory_bytes():
    if sys.platform != 'win32':
        return {}

    class MemoryCounters(ctypes.Structure):
        _fields_ = [("size", ctypes.c_ulong), ("faults", ctypes.c_ulong)] + [
            (name, ctypes.c_size_t) for name in ("peak", "current", "peak_paged", "paged",
                                                "peak_nonpaged", "nonpaged", "pagefile", "peak_pagefile")]

    process = ctypes.WinDLL('kernel32').GetCurrentProcess
    process.restype = ctypes.c_void_p
    query = ctypes.WinDLL('psapi').GetProcessMemoryInfo
    query.argtypes = (ctypes.c_void_p, ctypes.POINTER(MemoryCounters), ctypes.c_ulong)
    counters = MemoryCounters()
    counters.size = ctypes.sizeof(counters)
    if not query(process(), ctypes.byref(counters), counters.size):
        raise OSError("Could not measure Blender's process working set.")
    return {"workingSetBytes": counters.current, "peakWorkingSetBytes": counters.peak}


def evaluation_times(scene, frames):
    timings = []
    for frame in frames:
        start = time.perf_counter()
        scene.frame_set(frame)
        timings.append(time.perf_counter() - start)
    return timings


def estimated_texture_bytes(image):
    # The VRF cache uses PNG. Read its metadata without decoding every texture and changing
    # the working-set benchmark. Blender can supply dimensions for the other supported formats.
    if image.filepath.lower().endswith('.png') and image.source == 'FILE':
        if image.packed_file:
            header = image.packed_file.data[:26]
        else:
            with Path(bpy.path.abspath(image.filepath)).open('rb') as stream:
                header = stream.read(26)
        if len(header) == 26 and header[:8] == b'\x89PNG\r\n\x1a\n':
            width, height, bit_depth, _ = struct.unpack_from('>IIBB', header, 16)
            return width * height * 4 * (4 if bit_depth > 8 else 1)
    width, height = image.size
    return width * height * 4 * (4 if image.is_float else 1)


def benchmark(path):
    start = time.perf_counter()
    bpy.ops.wm.open_mainfile(filepath=str(path), load_ui=False, use_scripts=False)
    load_time = time.perf_counter() - start
    limit_render_size(bpy.data.scenes)
    scene = bpy.context.scene
    objects = {obj for item in bpy.data.scenes for obj in item.objects}
    meshes = [obj.data for obj in objects if obj.type == 'MESH']
    mesh_data = set(meshes)
    count = min(scene.frame_end - scene.frame_start + 1, 120)
    first, last = scene.frame_start, scene.frame_end
    seek_frames = [first + (last - first) * index // max(1, count - 1)
                   for index in sorted(range(count), key=lambda i: (i % 2, -i))]
    # One sequential run and one deterministic distant seek pattern. Background mode measures
    # dependency-graph evaluation and excludes drawing, vsync and UI playback scheduling.
    scene.frame_set(first)
    forward = evaluation_times(scene, range(first, first + count))
    scrub = evaluation_times(scene, seek_frames)
    memory = memory_bytes()
    images = [image for image in bpy.data.images if image.users and image.source in {'FILE', 'TILED'}]
    texture_bytes = sum(estimated_texture_bytes(image) for image in images)
    return {
        "backgroundMode": bpy.app.background,
        "blendBytes": path.stat().st_size,
        "loadSeconds": load_time,
        "objects": len(objects),
        "combinedStaticObjects": scene.get("mvm_map_objects_combined", 0),
        "meshObjects": len(meshes),
        "uniqueMeshes": len(mesh_data),
        "polygons": sum(len(mesh.polygons) for mesh in meshes),
        "triangles": sum(len(mesh.loops) - 2 * len(mesh.polygons) for mesh in meshes),
        "uniquePolygons": sum(len(mesh.polygons) for mesh in mesh_data),
        "textures": len(images),
        "estimatedDecodedTextureBytes": texture_bytes,
        "evaluationFramesPerSecond": count / sum(forward),
        "scrubMedianMilliseconds": statistics.median(scrub) * 1000,
        "scrubP95Milliseconds": sorted(scrub)[max(0, (95 * count + 99) // 100 - 1)] * 1000,
        "sampledFrames": count,
        **memory,
    }


def benchmark_solid(scene, frames=30, textured=False):
    """Time Solid Mode's own renderer on consecutive frames, with no window.

    Workbench is the engine that draws Solid Mode. Each timing covers scene evaluation, one
    drawn frame at preview resolution without anti-aliasing samples or post-processing, and
    saving that frame as a JPEG, which a viewport does not do.
    """
    first = scene.frame_start
    count = min(scene.frame_end - first + 1, frames + 1)
    scene.render.engine = 'BLENDER_WORKBENCH'
    scene.display.render_aa = 'OFF'
    scene.display.shading.light = 'STUDIO'
    if textured:
        activate_colors()
    scene.display.shading.color_type = 'TEXTURE' if textured else 'MATERIAL'
    scene.render.use_compositing = False
    scene.render.use_sequencer = False
    # One animation render keeps the scene and its meshes loaded between frames, as a viewport
    # does. Rendering frame by frame would load the whole scene again for each one.
    scene.frame_end = first + count - 1
    scene.render.image_settings.file_format = 'JPEG'
    stamps = []

    def drawn(*_):
        stamps.append(time.perf_counter())

    bpy.app.handlers.render_post.append(drawn)
    try:
        with TemporaryDirectory(prefix="mvm-solid-") as directory:
            scene.render.filepath = str(Path(directory) / "frame")
            start = time.perf_counter()
            bpy.ops.render.render(animation=True)
    finally:
        bpy.app.handlers.render_post.remove(drawn)
    timings = [after - before for before, after in zip([start, *stamps], stamps)]
    # The first frame uploads every mesh to the graphics card, which a viewport does once.
    steady = timings[1:] or timings
    return {
        "solidFirstFrameSeconds": timings[0],
        "solidFramesPerSecond": len(steady) / sum(steady),
        "solidMedianMilliseconds": statistics.median(steady) * 1000,
        "solidSlowestMilliseconds": max(steady) * 1000,
        "solidFrames": len(steady),
        "solidColorType": scene.display.shading.color_type,
        "solidWidth": scene.render.resolution_x * scene.render.resolution_percentage // 100,
        "solidHeight": scene.render.resolution_y * scene.render.resolution_percentage // 100,
        "sceneTargetFps": scene.render.fps / scene.render.fps_base,
        **{f"solid{key[0].upper()}{key[1:]}": value for key, value in memory_bytes().items()},
    }


def benchmark_viewport(path, output, shading="solid"):
    bpy.ops.wm.open_mainfile(filepath=str(path), load_ui=False, use_scripts=False)
    measure_viewport(output, shading)


def measure_viewport(output, shading, on_finish=None):
    """Count newly drawn animation frames in the largest 3D viewport over five seconds."""
    limit_render_size(bpy.data.scenes)
    window = bpy.context.window_manager.windows[0]
    scene = window.scene
    area = max((area for area in window.screen.areas if area.type == 'VIEW_3D'),
               key=lambda item: item.width * item.height)
    region = next(region for region in area.regions if region.type == 'WINDOW')
    viewport = area.spaces.active
    if shading == "rendered" and scene.render.engine == 'CYCLES':
        enable_optix()
        scene.cycles.device = 'GPU'
    if shading == "texture":
        activate_colors()
    viewport.shading.color_type = 'TEXTURE' if shading == "texture" else 'MATERIAL'
    viewport.shading.type = 'SOLID' if shading in {"solid", "texture"} else shading.upper()
    viewport.overlay.show_overlays = False
    viewport.region_3d.view_perspective = 'CAMERA'
    scene.sync_mode = 'NONE'
    scene.frame_set(scene.frame_start)
    area.tag_redraw()

    changed = []
    drawn = []
    started = None
    last_drawn = None

    def frame_changed(updated_scene):
        if started is not None and scene == updated_scene:
            changed.append(time.perf_counter())

    def draw():
        nonlocal last_drawn
        if started is not None and bpy.context.area == area and scene.frame_current != last_drawn:
            drawn.append(time.perf_counter())
            last_drawn = scene.frame_current

    draw_handler = bpy.types.SpaceView3D.draw_handler_add(draw, (), 'WINDOW', 'POST_PIXEL')
    bpy.app.handlers.frame_change_post.append(frame_changed)

    def finish():
        elapsed = time.perf_counter() - started
        with bpy.context.temp_override(window=window, area=area, region=region):
            bpy.ops.screen.animation_cancel(restore_frame=False)
        bpy.types.SpaceView3D.draw_handler_remove(draw_handler, 'WINDOW')
        bpy.app.handlers.frame_change_post.remove(frame_changed)
        report = {
            "viewportShading": shading,
            "renderEngine": scene.render.engine,
            "viewportFramesPerSecond": len(drawn) / elapsed,
            "timelinePlaybackFramesPerSecond": len(changed) / elapsed,
            "drawnFrames": len(drawn),
            "evaluatedFrames": len(changed),
            "playbackSeconds": elapsed,
            "sceneTargetFps": scene.render.fps / scene.render.fps_base,
            "viewportLighting": viewport.shading.light,
            "viewportWidth": region.width,
            "viewportHeight": region.height,
            **memory_bytes(),
        }
        intervals = [(b - a) * 1000 for a, b in zip(drawn, drawn[1:])]
        if intervals:
            report["viewportMedianMilliseconds"] = statistics.median(intervals)
            report["viewportP95Milliseconds"] = sorted(intervals)[(95 * len(intervals) - 1) // 100]
        if shading == "rendered" and scene.render.engine == 'CYCLES':
            report.update(previewPixelSize=scene.render.preview_pixel_size,
                          samples=scene.cycles.preview_samples,
                          volumeStepRate=scene.cycles.volume_preview_step_rate,
                          textureLimit=scene.cycles.texture_limit if scene.render.use_simplify else 'OFF')
        if shading == "solid":
            report["solidViewportFramesPerSecond"] = report["viewportFramesPerSecond"]
        if not drawn or not changed:
            report["error"] = "The 3D viewport did not draw advancing timeline frames."
        output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
        if on_finish is None:
            bpy.ops.wm.quit_blender()
        else:
            bpy.app.timers.register(on_finish, first_interval=0.5)
        return None

    def start_playback():
        nonlocal started
        if scene.frame_start == scene.frame_end:
            output.write_text(json.dumps({"error": "Playback needs at least two frames."}) + '\n',
                              encoding='utf-8')
            bpy.ops.wm.quit_blender()
            return None
        started = time.perf_counter()
        with bpy.context.temp_override(window=window, area=area, region=region):
            bpy.ops.screen.animation_play()
        bpy.app.timers.register(finish, first_interval=5.0)
        return None

    # Give the shaded views time to compile shaders and upload images before sampling.
    bpy.app.timers.register(start_playback, first_interval=4.0 if shading in {"material", "rendered"} else 1.0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--blend", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--viewport", action="store_true")
    parser.add_argument("--shading", choices=("solid", "texture", "material", "rendered"), default="solid")
    parser.add_argument("--solid", action="store_true",
                        help="also time Solid Mode's renderer on consecutive frames, with no window")
    args = parser.parse_args(sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else [])
    if args.viewport:
        if bpy.app.background:
            parser.error("--viewport requires a Blender window")
        benchmark_viewport(args.blend.resolve(), args.output.resolve(), args.shading)
        return
    if not bpy.app.background:
        parser.error("the export benchmark requires Blender's --background mode")
    if args.shading in {"material", "rendered"}:
        parser.error("material and rendered shading require --viewport")
    result = benchmark(args.blend.resolve())
    if args.solid:
        result.update(benchmark_solid(bpy.context.scene, textured=args.shading == "texture"))
    args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print(f"SourceMVM benchmark: {args.output}", flush=True)


if __name__ == '__main__':
    main()
