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


def journal_density(raw, with_seeds=False):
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
        empty = np.zeros((SIDE, SIDE, SIDE), dtype=np.float32)
        return (empty, ()) if with_seeds else empty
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
            result = (~expanded).astype(np.float32)
            return (result, tuple(seeds)) if with_seeds else result
        outside = expanded


def write_grayscale_png(file, pixels):
    def chunk(name, data):
        return struct.pack('>I', len(data)) + name + data + struct.pack('>I', zlib.crc32(name + data))

    height, width = pixels.shape
    samples = np.rint(np.clip(pixels, 0, 1).astype(np.float32) * 65535).astype('>u2')
    rows = b''.join(b'\0' + row.tobytes() for row in samples)
    file.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 16, 0, 0, 0, 0))
                     + chunk(b'IDAT', zlib.compress(rows, level=3)) + chunk(b'IEND', b''))


def render_density(bits, seeds=()):
    """Keep the recorded core and taper the density into adjacent empty cells."""
    core = np.unpackbits(np.frombuffer(bits, dtype='u1')).reshape((SIDE,) * 3).astype(bool)
    result = core.astype(np.float32)
    for strength in (0.62, 0.32, 0.14, 0.045):
        expanded = core.copy()
        for axis in range(3):
            lo = [slice(None)] * 3
            hi = lo.copy()
            lo[axis], hi[axis] = slice(None, -1), slice(1, None)
            expanded[tuple(lo)] |= core[tuple(hi)]
            expanded[tuple(hi)] |= core[tuple(lo)]
        result[expanded & ~core] = strength
        core = expanded
    # The journal is sparse. Constrain the feathered shell to the source
    # region so an isolated floor cell cannot fill a nearby camera.
    if seeds and len(seeds) >= 2:
        z, y, x = np.ogrid[:SIDE, :SIDE, :SIDE]
        distance = np.full(result.shape, SIDE**2 * 3, dtype=np.float32)
        for sx, sy, sz in seeds:
            np.minimum(distance, (x - sx)**2 + (y - sy)**2 + (z - sz)**2, out=distance)
        envelope = np.clip((10.0 - np.sqrt(distance)) / 2.0, 0.0, 1.0)
        result = envelope * (0.38 + 0.62 * result)
    return result


def density_state(cloud):
    return cloud["density"], cloud.get("seeds", ())


def density_tile(density):
    slices = np.pad(density, ((0, 0), (1, 1), (1, 1)), 'edge')
    atlas = slices.reshape((ATLAS_ROWS, ATLAS_COLUMNS, STRIDE, STRIDE)).transpose((0, 2, 1, 3))
    width, height = ATLAS_COLUMNS * STRIDE, ATLAS_ROWS * STRIDE
    return atlas.reshape((height, width))


def packed_density(folder, records, frame_count):
    """Pack distinct volume states once. Index the sheet in the shader at each change."""
    states = {}
    changes = []
    for frame in range(1, frame_count + 1):
        record = records.get(frame)
        if record is None:
            continue  # The object visibility keys cover missing frames.
        bits = density_state(record)
        index = states.setdefault(bits, len(states))
        if not changes or index != changes[-1][1]:
            changes.append((frame, index))
    width, height = STRIDE * ATLAS_COLUMNS, STRIDE * ATLAS_ROWS
    columns = min(8192 // width, math.ceil(math.sqrt(len(states) * height / width)))
    rows = math.ceil(len(states) / columns)
    if rows * height > 8192:
        return None
    sheet = np.zeros((rows * height, columns * width), dtype=np.float32)
    for bits, index in states.items():
        row, column = divmod(index, columns)
        density = render_density(*bits)
        y, x = row * height, column * width
        sheet[y:y + height, x:x + width] = density_tile(density)
    path = folder / 'density.png'
    write_grayscale_png(path, sheet[::-1])
    image = bpy.data.images.load(str(path))
    image.colorspace_settings.name = 'Non-Color'
    image.pack()
    if not image.packed_file:
        raise ValueError("Failed to pack the recorded smoke density.")
    return image, (columns, rows, changes)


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
    from blender_take import export_progress
    latest = {}
    for index, camera in enumerate(frames, 1):
        if (index - 1) % 32 == 0:
            export_progress(f"Projecting smoke frame {index} of {len(frames)}")
        depth = np.zeros((height, width), dtype=np.float32)
        margin = 0
        for records in slots.values():
            cloud = records.get(index)
            if cloud is not None:
                key = cloud["id"]
                state = density_state(cloud)
                if key not in latest or latest[key][0] != state:
                    latest[key] = (state, render_density(*state))
                grid = latest[key][1]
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


def smoke_floor(scene, records):
    """Find the supporting surface for a plume confined above its origin."""
    from blender_take import SOURCE_UNIT, source_position
    distinct = {r.get("seeds", ()) for r in records.values()}
    if not distinct or not all(distinct) or min(p[2] for seeds in distinct for p in seeds) < SIDE // 2:
        return None  # Seed positions below the origin indicate a drop or stairs.
    center = source_position(next(iter(records.values()))["center"])
    cell = CELL_SIZE * SOURCE_UNIT
    dg = bpy.context.evaluated_depsgraph_get()
    floors = []
    for x, y in ((0, 0), (-2, 0), (2, 0), (0, -2), (0, 2)):
        source = center + Vector((x * cell, y * cell, cell))
        hit, point, normal, _, obj, _ = scene.ray_cast(dg, source, Vector((0, 0, -1)), distance=2 * cell)
        if hit and obj and not obj.get("mvm_smoke_geometry") and not obj.get("mvm_fire_cell") and abs(normal.z) > .85:
            floors.append(point.z)
    if len(floors) < 3 or max(floors) - min(floors) > .4 * cell:
        return None
    return .5 + (float(np.median(floors)) - center.z) / (SIDE * cell)


def smoke_material(image, end, controls=None, sheet=None, color=None, fps=64, floor=None):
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

    if sheet:
        columns, rows, changes = sheet
        tile = tree.nodes.new('ShaderNodeValue')
        tile.label = "Recorded smoke state"
        for frame, index in changes:
            tile.outputs[0].default_value = index
            tile.outputs[0].keyframe_insert(data_path='default_value', frame=frame)
        action = tree.animation_data
        for layer in action.action.layers:
            for strip in layer.strips:
                for curve in strip.channelbag(action.action_slot).fcurves:
                    for key in curve.keyframe_points:
                        key.interpolation = 'CONSTANT'
        offset_x = math_node('FLOORED_MODULO', tile.outputs[0], columns)
        offset_y = math_node('FLOOR', math_node('DIVIDE', tile.outputs[0], columns))

    def slice_sample(index):
        column = math_node('FLOORED_MODULO', index, ATLAS_COLUMNS)
        row = math_node('FLOOR', math_node('DIVIDE', index, ATLAS_COLUMNS))
        if sheet:
            column = math_node('MULTIPLY_ADD', offset_x, ATLAS_COLUMNS, column)
            row = math_node('MULTIPLY_ADD', offset_y, ATLAS_ROWS, row)
        uv = tree.nodes.new('ShaderNodeCombineXYZ')
        for axis, cell, cells, index in ((x, column, ATLAS_COLUMNS, 0), (y, row, ATLAS_ROWS, 1)):
            if sheet:
                cells *= columns if index == 0 else rows
            offset = math_node('MULTIPLY_ADD', cell, STRIDE, 1)
            pixels = math_node('MULTIPLY_ADD', axis, SIDE, offset)
            link(math_node('DIVIDE', pixels, cells * STRIDE), uv.inputs[index])
        sample = tree.nodes.new('ShaderNodeTexImage')
        sample.image = image
        sample.interpolation = 'Closest'
        sample.extension = 'EXTEND'
        if not sheet:
            sample.image_user.frame_duration = end
            sample.image_user.use_auto_refresh = True
        link(uv.outputs[0], sample.inputs['Vector'])
        return sample.outputs['Color']

    lower = slice_sample(base)
    upper = slice_sample(math_node('MINIMUM', math_node('ADD', base, 1), SIDE - 1))
    delta = math_node('SUBTRACT', upper, lower)
    density = math_node('MULTIPLY_ADD', delta, fraction, lower)
    volume = tree.nodes.new('ShaderNodeVolumePrincipled')
    # The demo records an RGB tint. Its final appearance depends on illumination.
    tint = (0.57, 0.56, 0.51)
    if color and len(color) == 3 and all(0 <= value <= 255 for value in color) and max(color):
        tint = tuple(0.20 + 0.50 * (value / max(color)) ** 0.95 for value in color)
    volume.inputs['Color'].default_value = (*tint, 1.0)
    # Advection between the sparse journal updates is procedural. Keep the
    # atlas index stepped and the 4D noise clock continuous in real seconds.
    from blender_take_layers import Graph
    graph = Graph(tree)
    noise = graph.node('ShaderNodeTexNoise', noise_dimensions='4D', label="Smoke plume detail")
    noise.inputs['Scale'].default_value = 10
    noise.inputs['Detail'].default_value = 4
    link(coordinates.outputs['Generated'], noise.inputs['Vector'])
    w = noise.inputs['W']
    if end > 1:
        for frame in (1, end):
            w.default_value = (frame - 1) * 0.35 / fps
            w.keyframe_insert(data_path='default_value', frame=frame)
        action = tree.animation_data
        for layer in action.action.layers:
            for strip in layer.strips:
                for curve in strip.channelbag(action.action_slot).fcurves:
                    if curve.data_path == w.path_from_id("default_value"):
                        for key in curve.keyframe_points:
                            key.interpolation = 'LINEAR'

    def dial(label, default):
        control = graph.node('ShaderNodeValue', label=label)
        control.outputs[0].default_value = default
        return control.outputs[0]

    offset = graph.vsub(noise.outputs['Color'], (.5, .5, .5))
    warp = graph.vscale(offset, dial("Edge movement", .205))
    # Clamp before atlas lookup so a warped sample cannot leak into the
    # neighbouring Z slice or a different recorded state.
    position = graph.vadd(coordinates.outputs['Generated'], warp)
    # Expand the low skirt by about one cell while leaving the top intact.
    low = graph.sub(1, graph.smoothstep(.10, .38, graph.separate(position)[2]))
    skirt = graph.vscale((0, 0, 1 / SIDE), low)
    link(graph.vsat(graph.vadd(position, skirt)), xyz.inputs[0])
    grain = math_node('MULTIPLY_ADD', noise.outputs['Fac'], 1.6, 0.2)
    density = math_node('POWER', graph.max(graph.mul(density, grain), 0), 1.85)
    if floor is not None:
        surface = graph.separate(coordinates.outputs['Generated'])[2]
        gate = graph.smoothstep(floor - .015, floor + .012, surface)
        gate.node.label = "Recorded floor"
        density = graph.mul(density, gate)
    strength = dial("Smoke density", 12.0)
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
    # Approximate ambient scattering through the recorded volume. The upper
    # surface sees more sky. Tint comes from the recorded RGB where available.
    warm = bool(color) and tint[0] > tint[2]
    light = tuple(.188 + .72 * c for c in tint) if warm else (.76, .74, .69)
    volume.inputs['Emission Color'].default_value = (*light, 1.0)
    height = graph.add(z, math_node('MULTIPLY_ADD', noise.outputs['Fac'], .58, -.29))
    exposure = math_node('POWER', graph.max(height, 0), 2.0)
    scatter = math_node('MULTIPLY_ADD', exposure, dial("Skylight", 1.32 if warm else 1.00),
                        dial("Ambient fill", .046 if warm else .12))
    emission = graph.mul(opacity, scatter)
    if warm:
        # The exposed shell gets more light than the dense interior around the lens.
        distance = graph.node("ShaderNodeCameraData").outputs["View Distance"]
        interior = graph.mix(.71, 1., graph.smoothstep(.15, 1.2, distance))
        emission = graph.mul(emission, interior)
    link(emission, volume.inputs['Emission Strength'])
    output = tree.nodes.new('ShaderNodeOutputMaterial')
    link(volume.outputs['Volume'], output.inputs['Volume'])
    layout_plume(tree, output)
    return material


def layout_plume(tree, output):
    """Arrange the sampling network and collect the artist controls above it."""
    depth = {output: 0}
    queue = [output]
    while queue:
        node = queue.pop()
        for socket in node.inputs:
            for link in socket.links:
                if depth.get(link.from_node, 0) <= depth[node]:
                    depth[link.from_node] = depth[node] + 1
                    queue.append(link.from_node)
    offsets = collections.defaultdict(int)
    controls = 0
    for node, column in depth.items():
        if node.type == 'VALUE' and node.label in {"Edge movement", "Smoke density", "Skylight", "Ambient fill"}:
            node.location = (-1100 + 230 * controls, 410)
            node.use_custom_color = True
            node.color = (0.14, 0.36, 0.38)
            node.width = 190
            controls += 1
        else:
            node.location = (-340 * column, -offsets[column])
            offsets[column] += 630 if node.type in {'TEX_NOISE', 'TEX_IMAGE', 'PRINCIPLED_VOLUME'} else 260
        node.select = False


def light_smoke(scene, viewmodel=None):
    """Use the baked atlas once and approximate plume shadows along the map sun."""
    from blender_take_lightmaps import IRRADIANCE_GROUP
    from blender_take_layers import Graph
    tree = bpy.data.node_groups.get(IRRADIANCE_GROUP)
    if tree is None or scene.get("mvm_smoke_shadows"):
        return False
    direct = next((n for n in tree.nodes if n.label == "Baked direct sunlight"), None)
    angle = next((n for n in tree.nodes if n.label == "Angle to authored sunlight"), None)
    if not direct or not angle or not direct.inputs['Scale'].is_linked:
        return False
    for item in (scene, viewmodel):
        if item:
            item.render.engine = 'CYCLES'
            item.cycles.diffuse_bounces = 0
            item.cycles.samples = 32
            item.cycles.use_denoising = True
    # A replay probe uses Shader to RGB, which cannot run in Cycles and slows EEVEE
    # shader compilation. Remove those unused nodes while preserving baked visibility.
    for link in list(tree.links):
        if link.from_node.label == "Replay model shadow":
            link.to_socket.default_value = 1
            tree.links.remove(link)
    for node in list(tree.nodes):
        if node.type in {'BSDF_DIFFUSE', 'SHADERTORGB'} and not any(o.is_linked for o in node.outputs):
            tree.nodes.remove(node)
    direct.inputs[0].default_value = tuple(v * .86 for v in direct.inputs[0].default_value)

    smokes = [obj for obj in scene.objects if obj.get("mvm_smoke_geometry")]
    if not smokes:
        scene["mvm_smoke_shadows"] = True
        return True

    # Collect world positions of all smoke plumes across their active animation so only
    # nearby materials receive the animated Smoke sun visibility node group. Keeping the
    # remaining ~300 distant map materials on the static Source baked irradiance group
    # prevents Blender/EEVEE from re-syncing hundreds of materials on every frame scrub.
    smoke_centers = []
    for obj in smokes:
        pts = [obj.matrix_world.translation.copy()]
        if obj.animation_data and obj.animation_data.action:
            act = obj.animation_data.action
            xs, ys, zs = [], [], []
            for layer in getattr(act, "layers", ()):
                for strip in getattr(layer, "strips", ()):
                    for bag in getattr(strip, "channelbags", ()):
                        for fc in bag.fcurves:
                            if fc.data_path == "location":
                                vals = [kp.co[1] for kp in fc.keyframe_points]
                                if fc.array_index == 0:
                                    xs.extend(vals)
                                elif fc.array_index == 1:
                                    ys.extend(vals)
                                elif fc.array_index == 2:
                                    zs.extend(vals)
            if xs and ys and zs:
                pts.append(Vector((min(xs), min(ys), min(zs))))
                pts.append(Vector((max(xs), max(ys), max(zs))))
        smoke_centers.extend(pts)

    # Identify materials used on meshes whose world bounds come within 24m of any smoke cloud.
    near_mats = set()
    shadow_reach = 24.0
    for obj in scene.objects:
        if obj.type != 'MESH' or obj.get("mvm_smoke_geometry") or not obj.data.materials:
            continue
        corners = [obj.matrix_world @ Vector(c) for c in obj.bound_box]
        lo = Vector((min(p.x for p in corners), min(p.y for p in corners), min(p.z for p in corners)))
        hi = Vector((max(p.x for p in corners), max(p.y for p in corners), max(p.z for p in corners)))
        for sc in smoke_centers:
            dx = max(lo.x - sc.x, 0.0, sc.x - hi.x)
            dy = max(lo.y - sc.y, 0.0, sc.y - hi.y)
            dz = max(lo.z - sc.z, 0.0, sc.z - hi.z)
            if dx * dx + dy * dy + dz * dz <= shadow_reach * shadow_reach:
                for slot in obj.material_slots:
                    if slot.material and slot.material.node_tree:
                        near_mats.add(slot.material)
                break

    # Build Smoke sun visibility group.
    mask = bpy.data.node_groups.new("Smoke sun visibility", "ShaderNodeTree")
    mask.interface.new_socket(name="Visibility", in_out='OUTPUT', socket_type='NodeSocketFloat')
    g = Graph(mask)

    def state(obj, path):
        node = g.node("ShaderNodeValue", label=obj.name + " " + path)
        driver = node.outputs[0].driver_add("default_value").driver
        driver.type = 'AVERAGE'
        var = driver.variables.new()
        var.type = 'SINGLE_PROP'
        var.targets[0].id = obj
        var.targets[0].data_path = path
        return node.outputs[0]
    controls = scene.objects.get("Native capture controls")
    overlay = state(controls, '["Captured effects"]') if controls and "Captured effects" in controls else 0
    toward = Vector(angle.inputs[1].default_value)
    visibility = 1.0
    for obj in smokes:
        direction = obj.rotation_euler.to_matrix().transposed() @ toward
        # Closest point on the ray from the surface toward the sun in plume space.
        pos = g.node('ShaderNodeTexCoord', object=obj).outputs['Object']
        travel = g.max(g.dot(pos, tuple(-direction)), 0)
        point = g.vadd(pos, g.vscale(tuple(direction), travel))
        distance = g.vector('LENGTH', point)
        falloff = g.smoothstep(.34, .44, distance)
        visibility = g.mul(visibility, g.max(falloff, state(obj, 'hide_render')))
    result = g.node("NodeGroupOutput")
    g.set(result.inputs[0], g.max(overlay, visibility))
    layout_plume(mask, result)

    # Count how many total materials use IRRADIANCE_GROUP; split only when localization saves work.
    all_irr_mats = [m for m in bpy.data.materials if m.use_nodes and m.node_tree
                    and any(n.type == 'GROUP' and n.node_tree == tree for n in m.node_tree.nodes)]
    target_tree = tree
    if near_mats and len(near_mats) < len(all_irr_mats):
        smoke_tree = tree.copy()
        smoke_tree.name = f"{IRRADIANCE_GROUP} (smoke)"
        target_tree = smoke_tree
        swapped = 0
        for mat in near_mats:
            for n in mat.node_tree.nodes:
                if n.type == 'GROUP' and n.node_tree == tree:
                    n.node_tree = smoke_tree
                    swapped += 1
        if not swapped:
            bpy.data.node_groups.remove(smoke_tree)
            target_tree = tree

    target_direct = next(n for n in target_tree.nodes if n.label == "Baked direct sunlight")
    strength = target_direct.inputs['Scale'].links[0].from_socket
    shade = target_tree.nodes.new('ShaderNodeGroup')
    shade.node_tree = mask
    shade.location = (target_direct.location.x - 500, target_direct.location.y - 470)
    gain = target_tree.nodes.new('ShaderNodeMath')
    gain.operation = 'MULTIPLY'
    gain.label = "Sun through smoke"
    gain.location = (target_direct.location.x - 230, target_direct.location.y - 380)
    target_tree.links.new(strength, gain.inputs[0])
    target_tree.links.new(shade.outputs[0], gain.inputs[1])
    target_tree.links.new(gain.outputs[0], target_direct.inputs['Scale'])
    scene["mvm_smoke_shadows"] = True
    return True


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
                    grid, seeds = journal_density(base64.b64decode(data, validate=True), with_seeds=True)
                    grids[data] = np.packbits(grid.astype(bool)).tobytes(), seeds
                center = cloud["center"]
                if len(center) != 3 or not all(np.isfinite(center)):
                    raise ValueError("The recorded smoke journal contains an invalid world position.")
                current.append({**cloud, "density": grids[data][0], "seeds": grids[data][1]})
            changed = next(changes, None)
        for cloud in current:
            slots[cloud["id"]][frame] = cloud
    return slots


def import_smoke(scene, output, native_overlay, frame_count, slots, pack=False):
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
        packed = packed_density(folder, records, frame_count) if pack else None
        if pack and not packed:
            print(f"SourceMVM: smoke volume {volume_index} exceeds the packed sheet limit. Keep its sequence.", flush=True)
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
            if not packed and record is None:
                density = empty
                previous_data = None
            elif not packed and density_state(record) != previous_data:
                previous_data = density_state(record)
                density = render_density(*previous_data)
            if not packed:
                write_grayscale_png(folder / f"density-{frame:06}.png", density_tile(density)[::-1])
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
        if packed:
            image, sheet = packed
            obj["mvm_smoke_states"] = len(sheet[2])
        else:
            sheet = None
            image = bpy.data.images.load(str(first))
            image.source = 'SEQUENCE'
            image.colorspace_settings.name = 'Non-Color'
        image.name = f"Smoke density {volume_index}"
        color = next(iter(records.values())).get("color")
        if color:
            obj["mvm_smoke_color"] = color
        obj.data.materials.append(smoke_material(
            image, frame_count, controls, sheet, color, scene.render.fps / scene.render.fps_base,
            smoke_floor(scene, records)))
    return len(slots)
