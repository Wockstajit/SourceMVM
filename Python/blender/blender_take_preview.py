"""Playback defaults and process-local limits for Blender comparison renders."""
from collections import deque
import csv
import os
import subprocess
import sys

import bpy


def check_blender_idle():
    """Stop our next preview if another Windows job started after the launcher check."""
    if sys.platform != 'win32':
        return
    rows = subprocess.check_output(
        ['tasklist.exe', '/FI', 'IMAGENAME eq blender.exe', '/FO', 'CSV', '/NH'],
        creationflags=subprocess.CREATE_NO_WINDOW, timeout=10,
    ).decode(errors='replace').splitlines()
    ids = {int(row[1]) for row in csv.reader(rows)
           if len(row) > 1 and row[0].lower() == 'blender.exe' and row[1].isdigit()}
    if ids != {os.getpid()}:
        raise RuntimeError("Cannot confirm exclusive Blender use. Stopping before the next preview.")


def activate_colors():
    """Workbench uses the active image, independent of the render shader."""
    count = 0
    for material in bpy.data.materials:
        tree = material.node_tree
        if not tree or material.library:
            continue
        pending = deque(node.inputs['Base Color'] for node in tree.nodes
                        if node.type == 'BSDF_PRINCIPLED')
        seen = set()
        while pending:
            socket = pending.popleft()
            if not socket.is_linked:
                continue
            node = socket.links[0].from_node
            if node in seen:
                continue
            seen.add(node)
            if node.type == 'TEX_IMAGE':
                if node.image and not node.image.colorspace_settings.is_data:
                    tree.nodes.active = node
                    count += 1
                    break
            else:
                pending.extend(item for item in node.inputs if item.is_linked)
    return count


def tune_viewport(scene):
    # Keep final samples, render texture sizes, geometry and visibility intact.
    scene.render.preview_pixel_size = '2'
    scene.render.use_simplify = True
    cycles = scene.cycles
    cycles.device = 'GPU'
    cycles.texture_limit = '1024'
    cycles.texture_limit_render = 'OFF'
    cycles.preview_samples = 8
    cycles.use_preview_adaptive_sampling = True
    cycles.preview_adaptive_threshold = 0.15
    cycles.use_preview_denoising = True
    cycles.preview_denoising_use_gpu = True
    cycles.preview_denoising_start_sample = 2
    cycles.volume_preview_step_rate = 2.5
    scene.eevee.taa_samples = 1
    scene.eevee.use_taa_reprojection = True
    scene.eevee.shadow_resolution_scale = min(scene.eevee.shadow_resolution_scale, 0.5)
    # Baked lightmaps, light probes and cubemap reflections already supply GI; disable
    # expensive screen-space raytracing in EEVEE for much faster Material Preview & viewport.
    if hasattr(scene.eevee, "use_raytracing"):
        scene.eevee.use_raytracing = False
    if hasattr(scene.eevee, "use_shadow_jitter_viewport"):
        scene.eevee.use_shadow_jitter_viewport = False
    if hasattr(scene.eevee, "volumetric_tile_size"):
        scene.eevee.volumetric_tile_size = '8'
    if hasattr(scene.eevee, "use_volumetric_shadows"):
        scene.eevee.use_volumetric_shadows = False


def prepare_eevee(scene):
    """Set up an EEVEE copy of the take, keeping the editable volume and sprite layers."""
    for item in bpy.data.scenes:
        if item.name == "CS2 replay reference":
            continue
        item.render.engine = 'BLENDER_EEVEE'
        # Preserve every shadow caster within the default shadow page budget.
        item.eevee.shadow_resolution_scale = min(item.eevee.shadow_resolution_scale, 0.6)
    if scene.get("mvm_vpcf_sprites"):
        # EEVEE ignores the Cycles per-ray flags on the duplicate control geometry.
        fire = bpy.data.collections.get("Recorded fire")
        if fire:
            fire.hide_render = True
        for material in bpy.data.materials:
            if material.get("mvm_vpcf"):
                material.surface_render_method = 'BLENDED'
                material.use_transparency_overlap = True
    volumes = [obj for obj in scene.objects if obj.get("mvm_smoke_geometry")]
    if not volumes:
        return
    for obj in volumes:
        # Mip filtering across packed slices can fill an entire volume with smoke.
        # Keep the shader's own interpolation between adjacent depth slices.
        for node in obj.data.materials[0].node_tree.nodes:
            if node.type == 'TEX_IMAGE' and node.image and node.image.name.startswith("Smoke density "):
                node.interpolation = 'Closest'
    scene.eevee.volumetric_samples = max(scene.eevee.volumetric_samples, 128)
    # These plumes already supply ambient scattering through their emission.
    for obj in scene.objects:
        if obj.type == 'LIGHT' and obj.data.type == 'SUN':
            obj.data.volume_factor = min(obj.data.volume_factor, 0.24)


def limit_render_size(scenes, percentage=75):
    if not 1 <= percentage <= 100:
        raise ValueError("Percentage must be in the range 1 to 100")
    for scene in scenes:
        render = scene.render
        scale = min(percentage, render.resolution_percentage,
                    96000 // render.resolution_x, 54000 // render.resolution_y)
        if scale < 1:
            raise ValueError("Even 1% would exceed the 960 x 540 preview limit")
        render.resolution_percentage = scale
        render.use_persistent_data = False


def enable_optix():
    """For isolated background jobs only. Never persist device preferences."""
    prefs = bpy.context.preferences.addons["cycles"].preferences
    prefs.compute_device_type = 'OPTIX'
    prefs.refresh_devices()
    for device in prefs.devices:
        device.use = device.type == 'OPTIX'
    names = [device.name for device in prefs.devices if device.use]
    if not names:
        raise RuntimeError("No OptiX render device. Skipping CPU rendering.")
    print("OptiX devices:", names, flush=True)
