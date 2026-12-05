"""Build editable Blender volumes from recorded Source smoke geometry."""

import base64
import collections
import json
import math
import struct
import zlib

import bpy
import numpy as np
from mathutils import Vector


SIDE = 32
STRIDE = SIDE + 2
ATLAS_COLUMNS = 8
ATLAS_ROWS = SIDE // ATLAS_COLUMNS
CELL_SIZE = 12
SMOKE_EXTINCTION = 2.5

def morton_cells(width):
    positions = []
    for index in range(width ** 3):
        point = tuple(sum(((index >> (3 * bit + axis)) & 1) << bit for bit in range(width.bit_length() - 1))
                      for axis in range(3))
        positions.append(point)
    return positions


BRICK_POSITIONS = morton_cells(8)
CELL_POSITIONS = morton_cells(4)


def journal_density(raw):
    """Rebuild the occupied volume from a recorded smoke journal's shell masks.

    The record layout is documented by the offline smoke geometry experiments at
    https://github.com/DrEAmSs59/CS2-insight-agent/blob/main/docs/replay-effects-validation/probe-output/smoke-geometry-r1r2-conclusion.md
    and was checked against live SourceMVM demo exports. Density inside the
    reconstructed boundary represents occupancy, without the engine's render noise.
    """
    cursor = 0
    masks = {}
    seeds = []
    previous_sequence = -1
    while cursor < len(raw):
        if cursor + 4 > len(raw):
            raise ValueError("Truncated smoke journal record.")
        sequence, size = struct.unpack_from('<HH', raw, cursor)
        cursor += 4
        payload = raw[cursor:cursor + size]
        cursor += size
        if size < 3 or len(payload) != size or sequence <= previous_sequence:
            raise ValueError("Invalid smoke journal record.")
        previous_sequence = sequence
        kind = payload[1]
        if kind == 0:
            continue
        start = 2
        if kind == 3:
            start = 3 + 8 * payload[2]
            if start > size - 3:
                raise ValueError("Truncated smoke journal keyframe.")
            seeds = [tuple(payload[i:i + 3]) for i in range(3, start, 8)]
            if any(max(point) >= SIDE for point in seeds):
                raise ValueError("A smoke journal seed is outside its volume.")
            masks.clear()
        elif kind != 2:
            raise ValueError("Unknown smoke journal record type.")
        if size < start + 3:
            raise ValueError("Truncated smoke journal masks.")
        count, = struct.unpack_from('<H', payload, start)
        if start + 3 + count * 10 != size:
            raise ValueError("Invalid smoke journal mask count.")
        for brick, cells in struct.iter_unpack('<HQ', payload[start + 2:-1]):
            if brick >= len(BRICK_POSITIONS):
                raise ValueError("A smoke journal brick is outside its volume.")
            if cells:
                masks[brick] = cells
            else:
                masks.pop(brick, None)
    if not seeds and not masks:
        return np.zeros((SIDE, SIDE, SIDE), dtype=np.float32)
    shell = np.zeros((SIDE, SIDE, SIDE), dtype=bool)
    for brick, cells in masks.items():
        bx, by, bz = (coordinate * 4 for coordinate in BRICK_POSITIONS[brick])
        while cells:
            bit = cells & -cells
            x, y, z = CELL_POSITIONS[bit.bit_length() - 1]
            shell[bz + z, by + y, bx + x] = True
            cells ^= bit
    for x, y, z in seeds:
        shell[z, y, x] = True
    exterior = ~shell
    edge = np.zeros_like(shell)
    edge[[0, -1], :, :] = edge[:, [0, -1], :] = edge[:, :, [0, -1]] = True
    outside = edge & exterior
    while True:
        expanded = outside.copy()
        for axis in range(3):
            lower = [slice(None)] * 3
            upper = lower.copy()
            lower[axis] = slice(None, -1)
            upper[axis] = slice(1, None)
            expanded[tuple(lower)] |= outside[tuple(upper)]
            expanded[tuple(upper)] |= outside[tuple(lower)]
        expanded &= exterior
        if np.array_equal(outside, expanded):
            return (~expanded).astype(np.float32)
        outside = expanded


def write_grayscale_png(file, pixels):
    def chunk(name, data):
        return struct.pack('>I', len(data)) + name + data + struct.pack('>I', zlib.crc32(name + data))

    height, width = pixels.shape
    samples = np.rint(np.clip(pixels, 0, 1) * 65535).astype('>u2')
    rows = b''.join(b'\0' + row.tobytes() for row in samples)
    file.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 16, 0, 0, 0, 0))
                     + chunk(b'IDAT', zlib.compress(rows, level=3)) + chunk(b'IEND', b''))


def write_atlas(file, density):
    slices = np.pad(density, ((0, 0), (1, 1), (1, 1)), 'edge')
    atlas = slices.reshape((ATLAS_ROWS, ATLAS_COLUMNS, STRIDE, STRIDE)).transpose((0, 2, 1, 3))
    width, height = ATLAS_COLUMNS * STRIDE, ATLAS_ROWS * STRIDE
    write_grayscale_png(file, atlas.reshape((height, width))[::-1])


def trace_cloud(camera, center, grid, depth):
    """Accumulate optical depth along the recorded camera rays through the smoke cells."""
    from blender_take import SOURCE_TO_BLENDER, SOURCE_UNIT

    occupied = np.argwhere(grid)
    if not len(occupied):
        return
    low = np.asarray(center, dtype=np.float32) - SIDE * CELL_SIZE / 2
    lower = low + occupied.min(axis=0)[::-1] * CELL_SIZE
    upper = low + (occupied.max(axis=0)[::-1] + 1) * CELL_SIZE
    axes = np.asarray(SOURCE_TO_BLENDER.transposed(), dtype=np.float32)
    origin = (axes @ np.asarray(camera.position, dtype=np.float32)) / SOURCE_UNIT
    camera_to_source = axes @ np.asarray(camera.rotation, dtype=np.float32)
    corners = np.array([(x, y, z) for x in (lower[0], upper[0])
                        for y in (lower[1], upper[1]) for z in (lower[2], upper[2])], dtype=np.float32)
    view = (corners - origin) @ camera_to_source
    distance = -view[:, 2]
    if np.max(distance) <= 0:
        return
    height, width = depth.shape
    left, right, top, bottom = 0, width, 0, height
    h, v = camera.horizontal_slope, camera.vertical_slope
    shift_y = camera.shift_y * h / v
    if np.min(distance) > 1e-4:
        pixels_x = (0.5 - camera.shift_x + 0.5 * view[:, 0] / (h * distance)) * width
        pixels_y = (0.5 + shift_y - 0.5 * view[:, 1] / (v * distance)) * height
        left, top = (max(0, int(np.floor(points.min()))) for points in (pixels_x, pixels_y))
        right, bottom = (min(size, int(np.ceil(points.max()))) for size, points in
                         ((width, pixels_x), (height, pixels_y)))
    if left >= right or top >= bottom:
        return

    x = (2 * ((np.arange(left, right) + 0.5) / width + camera.shift_x) - 1) * h
    y = (1 - 2 * ((np.arange(top, bottom) + 0.5) / height - shift_y)) * v
    xx, yy = np.meshgrid(x, y)
    rays = np.column_stack((xx.ravel(), yy.ravel(), -np.ones(xx.size))).astype(np.float32) @ camera_to_source.T
    rays /= np.linalg.norm(rays, axis=1)[:, None]
    parallel = np.abs(rays) < 1e-7
    misses = np.any(parallel & ((origin < lower) | (origin > upper)), axis=1)
    inverse = np.zeros_like(rays)
    np.divide(1.0, rays, out=inverse, where=~parallel)
    near, far = (lower - origin) * inverse, (upper - origin) * inverse
    enter = np.maximum(0, np.max(np.where(parallel, -np.inf, np.minimum(near, far)), axis=1))
    leave = np.min(np.where(parallel, np.inf, np.maximum(near, far)), axis=1)
    hits = np.flatnonzero((leave > enter) & ~misses)
    if not len(hits):
        return
    rays, enter, leave = rays[hits], enter[hits], leave[hits]
    path = np.zeros(len(hits), dtype=np.float32)
    step = CELL_SIZE / 2
    opaque_length = -math.log(0.005) / (SOURCE_UNIT * SMOKE_EXTINCTION)
    for offset in np.arange(0, np.max(leave - enter), step):
        active = np.flatnonzero((enter + offset < leave) & (path < opaque_length))
        if not len(active):
            break
        segment = np.minimum(step, leave[active] - enter[active] - offset)
        points = origin + rays[active] * (enter[active] + offset + segment / 2)[:, None]
        cells = np.clip(((points - low) / CELL_SIZE).astype(np.int32), 0, SIDE - 1)
        path[active] += grid[cells[:, 2], cells[:, 1], cells[:, 0]] * segment
    depth[top + hits // xx.shape[1], left + hits % xx.shape[1]] += path * (SOURCE_UNIT * SMOKE_EXTINCTION)
    center_distance = max(CELL_SIZE, float((origin - center) @ camera_to_source[:, 2]))
    return min(18, max(1, int(np.ceil(4 * CELL_SIZE * width / (2 * h * center_distance)))))


def write_smoke_opacity(folder, frames, slots, width, height):
    """Project a small, data-space alpha sequence for the captured-effects compositor."""
    scale = min(1.0, 512 / max(width, height))
    width, height = max(1, round(width * scale)), max(1, round(height * scale))
    folder.mkdir(parents=True, exist_ok=True)
    for index, camera in enumerate(frames, 1):
        depth = np.zeros((height, width), dtype=np.float32)
        margin = 0
        for records in slots.values():
            cloud = records.get(index)
            if cloud is not None:
                grid = np.unpackbits(np.frombuffer(cloud["density"], dtype='u1')).reshape((SIDE, SIDE, SIDE))
                margin = max(margin, trace_cloud(camera, cloud["center"], grid, depth) or 0)
        opacity = -np.expm1(-depth)
        if margin:
            # The recorded shell is coarser than the rendered plume. Give the native
            # plate a small search area around the shell for visible feathered edges.
            for axis in range(2):
                padding = [(0, 0), (0, 0)]
                padding[axis] = (margin, margin)
                padded = np.pad(opacity, padding)
                opacity = np.lib.stride_tricks.sliding_window_view(padded, 2 * margin + 1, axis=axis).max(axis=-1)
        write_grayscale_png(folder / f"opacity-{index:06}.png", opacity)
    return folder / "opacity-000001.png"


def smoke_material(image, end, controls=None):
    material = bpy.data.materials.new(image.name)
    material.use_nodes = True
    tree = material.node_tree
    tree.nodes.clear()

    def link(output, target):
        if isinstance(output, (int, float)):
            target.default_value = output
        else:
            tree.links.new(output, target)

    def math_node(operation, *inputs):
        node = tree.nodes.new('ShaderNodeMath')
        node.operation = operation
        for index, value in enumerate(inputs):
            link(value, node.inputs[index])
        return node.outputs[0]

    coordinates = tree.nodes.new('ShaderNodeTexCoord')
    xyz = tree.nodes.new('ShaderNodeSeparateXYZ')
    link(coordinates.outputs['Generated'], xyz.inputs[0])
    x, y, z = xyz.outputs
    z_index = math_node('MINIMUM', math_node('MAXIMUM', math_node('MULTIPLY_ADD', z, SIDE, -0.5), 0), SIDE - 1)
    base, fraction = (math_node(operation, z_index) for operation in ('FLOOR', 'FRACT'))

    def slice_sample(index):
        column = math_node('FLOORED_MODULO', index, ATLAS_COLUMNS)
        row = math_node('FLOOR', math_node('DIVIDE', index, ATLAS_COLUMNS))
        uv = tree.nodes.new('ShaderNodeCombineXYZ')
        for axis, cell, cells, index in ((x, column, ATLAS_COLUMNS, 0), (y, row, ATLAS_ROWS, 1)):
            offset = math_node('MULTIPLY_ADD', cell, STRIDE, 1)
            pixels = math_node('MULTIPLY_ADD', axis, SIDE, offset)
            link(math_node('DIVIDE', pixels, cells * STRIDE), uv.inputs[index])
        sample = tree.nodes.new('ShaderNodeTexImage')
        sample.image = image
        sample.extension = 'EXTEND'
        sample.image_user.frame_duration = end
        sample.image_user.use_auto_refresh = True
        link(uv.outputs[0], sample.inputs['Vector'])
        return sample.outputs['Color']

    lower = slice_sample(base)
    upper = slice_sample(math_node('MINIMUM', math_node('ADD', base, 1), SIDE - 1))
    delta = math_node('SUBTRACT', upper, lower)
    density = math_node('MULTIPLY_ADD', delta, fraction, lower)
    volume = tree.nodes.new('ShaderNodeVolumePrincipled')
    volume.inputs['Color'].default_value = (0.57, 0.56, 0.51, 1.0)
    strength = SMOKE_EXTINCTION
    if controls is not None and "Captured effects" in controls:
        visibility = tree.nodes.new('ShaderNodeValue')
        visibility.label = "Captured effects"
        state = visibility.outputs[0]
        state.default_value = 1
        driver = state.driver_add('default_value').driver
        driver.type = 'AVERAGE'
        variable = driver.variables.new()
        variable.type = 'SINGLE_PROP'
        variable.targets[0].id = controls
        variable.targets[0].data_path = '["Captured effects"]'
        strength = math_node('MULTIPLY', math_node('SUBTRACT', 1, state), strength)
    opacity = math_node('MULTIPLY', density, strength)
    link(opacity, volume.inputs['Density'])
    # The journal does not carry the engine's volumetric light field. A small
    # density-weighted glow represents ambient scattering in baked interiors.
    volume.inputs['Emission Color'].default_value = (0.39, 0.36, 0.30, 1.0)
    link(math_node('MULTIPLY', opacity, 0.10), volume.inputs['Emission Strength'])
    output = tree.nodes.new('ShaderNodeOutputMaterial')
    link(volume.outputs['Volume'], output.inputs['Volume'])
    return material


def journal_tracks(file, ticks):
    document = json.loads(file.read_text(encoding='utf-8-sig'))
    if document.get("version") != 1:
        raise ValueError("Unknown recorded smoke journal version.")
    changes = iter(document["frames"])
    changed = next(changes, None)
    current = ()
    slots = collections.defaultdict(dict)
    grids = {}
    for frame, tick in enumerate(ticks, 1):
        while changed is not None and changed["tick"] <= tick:
            current = []
            for cloud in changed["clouds"]:
                data = cloud["raw"]
                if data not in grids:
                    grid = journal_density(base64.b64decode(data, validate=True))
                    grids[data] = np.packbits(grid.astype(bool)).tobytes()
                center = cloud["center"]
                if len(center) != 3 or not all(np.isfinite(center)):
                    raise ValueError("The recorded smoke journal contains an invalid world position.")
                current.append({**cloud, "density": grids[data]})
            changed = next(changes, None)
        for cloud in current:
            slots[cloud["id"]][frame] = cloud
    return slots


def import_smoke(scene, output, native_overlay, frame_count, slots):
    from blender_take import SOURCE_TO_BLENDER, SOURCE_UNIT, set_key_interpolation, source_position, take_collection

    if not slots:
        return 0
    effects = take_collection(scene.collection, "Effects")
    volume_collection = take_collection(effects, "Recorded smoke volumes")
    controls = scene.objects.get("Native capture controls") if native_overlay else None
    volume_collection.hide_render = native_overlay and controls is None
    empty = np.zeros((SIDE, SIDE, SIDE), dtype=np.float32)
    for volume_index, (_, records) in enumerate(sorted(slots.items()), 1):
        folder = output / f"volume-{volume_index:02}"
        folder.mkdir(parents=True, exist_ok=True)
        first = folder / "density-000001.png"
        bpy.ops.mesh.primitive_cube_add(size=1)
        obj = bpy.context.object
        obj.name = f"Smoke volume {volume_index}"
        obj.display_type = 'WIRE'
        for collection in list(obj.users_collection):
            collection.objects.unlink(obj)
        volume_collection.objects.link(obj)
        obj.rotation_euler = SOURCE_TO_BLENDER.to_euler()
        obj.scale = Vector((SIDE * CELL_SIZE * SOURCE_UNIT,) * 3)
        obj["mvm_smoke_geometry"] = "Recorded smoke shell"
        previous = None
        previous_data = None
        density = empty
        for frame in range(1, frame_count + 1):
            record = records.get(frame)
            if record is None:
                density = empty
                previous_data = None
            elif record["density"] != previous_data:
                previous_data = record["density"]
                density = np.unpackbits(np.frombuffer(previous_data, dtype='u1')).reshape(empty.shape).astype(np.float32)
            write_atlas(folder / f"density-{frame:06}.png", density)
            shown = record is not None
            if shown:
                obj.location = source_position(record["center"])
                obj.keyframe_insert(data_path='location', frame=frame)
            if previous is None or previous != shown:
                obj.hide_render = obj.hide_viewport = not shown
                obj.keyframe_insert(data_path='hide_render', frame=frame)
                obj.keyframe_insert(data_path='hide_viewport', frame=frame)
            previous = shown
        set_key_interpolation(obj)
        image = bpy.data.images.load(str(first))
        image.name = f"Smoke density {volume_index}"
        image.source = 'SEQUENCE'
        image.colorspace_settings.name = 'Non-Color'
        obj.data.materials.append(smoke_material(image, frame_count, controls))
    return len(slots)
