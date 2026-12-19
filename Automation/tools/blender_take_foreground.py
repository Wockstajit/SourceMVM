"""Drive the editable first-person light from a recorded silhouette's brightness."""

import shutil
import subprocess

import bpy
import numpy as np


def light_curve(beauty, matte, start, count, fps):
    """Read small grayscale frames in lockstep. Only scalar values survive import."""
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        return None
    size = 192 * 108
    scale = f"trim=start_frame={start}:end_frame={start+count},setpts=PTS-STARTPTS,scale=192:108:flags=area,format=gray"
    command = [ffmpeg, "-nostdin", "-loglevel", "error", "-i", str(beauty), "-i", str(matte),
               "-filter_complex", f"[0:v]{scale}[a];[1:v]{scale}[b];[a][b]vstack=shortest=1",
               "-an", "-f", "rawvideo", "-pix_fmt", "gray", "-"]
    samples = []
    with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL) as proc:
        try:
            for _ in range(count):
                data = proc.stdout.read(2 * size)
                if len(data) != 2 * size:
                    return None
                gray, mask = np.frombuffer(data, dtype='u1').reshape(2, size)
                region = gray[mask > 192]
                samples.append(float(region.mean()) if len(region) >= 55 else np.nan)
            if proc.wait():
                return None
        finally:
            if proc.poll() is None:
                proc.kill()
    valid = np.flatnonzero(np.isfinite(samples))
    if not len(valid):
        return None
    values = np.interp(np.arange(count), valid, np.array(samples)[valid])
    # Suppress single-frame flashes and edge noise. Estimate the direct light
    # relative to the brighter part of this take, retaining some reflected light.
    half = max(1, round(fps * .035))
    median = np.median(np.lib.stride_tricks.sliding_window_view(
        np.pad(values, half, mode='edge'), 2 * half + 1), axis=-1)
    high = np.clip(np.percentile(median, 85), 88, 170)
    return np.clip((median / high - .46) / .54, 0, 1)


def light_first_person(scene, view, beauty, matte, start, count):
    from blender_take import set_key_interpolation
    lights = view.collection.children.get("Viewmodel lighting")
    tree = scene.compositing_node_group
    if not lights or not tree or view.get("mvm_light_curve"):
        return False
    layer = next((n for n in tree.nodes if n.type == 'R_LAYERS' and n.scene == view), None)
    sun = next((o for o in lights.objects if o.type == 'LIGHT' and o.data.type == 'SUN'), None)
    if not layer or not sun or not layer.outputs['Image'].is_linked:
        return False
    try:
        curve = light_curve(beauty, matte, start, count, scene.render.fps / scene.render.fps_base)
    except OSError:
        return False
    if curve is None:
        return False
    # The projection shares the world's sun but cannot see its shadow casters.
    # Animate a private copy so the correction cannot dim the map.
    lamp = sun.copy()
    lamp.name = "First-person sunlight"
    lamp.data = sun.data.copy()
    lamp.data.animation_data_clear()
    lamp.light_linking.receiver_collection = None
    lights.objects.link(lamp)
    lights.objects.unlink(sun)
    exposure = tree.nodes.new("CompositorNodeExposure")
    exposure.label = "First-person reflected light"
    exposure.location = (layer.location.x, layer.location.y - 440)
    consumers = [link.to_socket for link in layer.outputs["Image"].links]
    tree.links.new(layer.outputs['Image'], exposure.inputs['Image'])
    for socket in consumers:
        tree.links.new(exposure.outputs['Image'], socket)
    for frame, weight in enumerate(curve, 1):
        lamp.data.energy = sun.data.energy * (.065 + .935 * weight ** 1.35)
        lamp.data.keyframe_insert(data_path='energy', frame=frame)
        exposure.inputs['Exposure'].default_value = -.83 * (1 - weight)
        exposure.inputs['Exposure'].keyframe_insert(data_path='default_value', frame=frame)
    set_key_interpolation(lamp.data)
    view["mvm_light_curve"] = True
    return True

