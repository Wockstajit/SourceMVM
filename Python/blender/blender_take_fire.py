"""Build animated, editable fire patches from CS2 replay cells."""
import json
import math
import random

import bpy


def fire_tracks(file, ticks):
    """A row replaces the full set. A missing cell extinguishes immediately."""
    doc = json.loads(file.read_text(encoding='utf-8-sig'))
    if doc.get('version') != 1:
        raise ValueError("Unknown effects journal version")
    frames = iter(doc['frames'])
    row = next(frames, None)
    cells = {}
    tracks = {}
    for frame, tick in enumerate(ticks, 1):
        while row is not None and row['tick'] <= tick:
            cells = {}
            for cell in row.get('fires', ()):
                point = cell['position']
                if len(point) != 3 or not all(math.isfinite(v) for v in point):
                    raise ValueError("Invalid fire cell location")
                cells[cell['id']] = tuple(point)
            row = next(frames, None)
        for name, point in cells.items():
            tracks.setdefault(name, {})[frame] = point
    return tracks


def fire_shader(scene, end, controls):
    from blender_take import set_key_interpolation
    from blender_take_layers import Graph
    mat = bpy.data.materials.new("Recorded fire")
    mat.use_nodes = True
    tree = mat.node_tree
    tree.nodes.clear()
    g = Graph(tree)
    clock = g.node("ShaderNodeValue", label="Fire time in seconds").outputs[0]
    for f in sorted({1, end}):
        clock.default_value = (f - 1) * scene.render.fps_base / scene.render.fps
        clock.keyframe_insert(data_path="default_value", frame=f)
    set_key_interpolation(tree)
    tex = g.node("ShaderNodeTexCoord")
    u, height, _ = g.separate(tex.outputs["UV"])
    world = g.node("ShaderNodeNewGeometry").outputs["Position"]
    # World-space noise rising through crossed, tapered ribbons. A common
    # field ties neighbouring cells together without aligning their UVs.
    scroll = g.vadd(world, g.vscale((0, 0, -1.55), clock))
    noise = g.node("ShaderNodeTexNoise", noise_dimensions="4D", label="Rising turbulence")
    g.set(noise.inputs["Vector"], g.vmul(scroll, (5, 5, 2.4)))
    g.set(noise.inputs["W"], g.mul(clock, 1.9))
    noise.inputs["Scale"].default_value = 1
    noise.inputs["Detail"].default_value = 3
    n = noise.outputs["Fac"]
    drift = g.mul(g.sub(n, .5), g.add(.2, height))
    radial = g.abs(g.add(g.sub(u, .5), drift))
    edge = g.smoothstep(.0, .4, g.sub(.5, radial))
    shape = g.sub(n, g.mul(height, .35))
    flame = g.mul(edge, g.smoothstep(.33, .62, shape))
    flame = g.mul(flame, g.sub(1, g.smoothstep(.48, .99, height)))
    flame = g.mul(flame, g.smoothstep(0, .08, height))
    if controls and "Captured effects" in controls:
        gate = g.node("ShaderNodeValue", label="Captured effects").outputs[0]
        driver = gate.driver_add("default_value").driver
        driver.type = "AVERAGE"
        var = driver.variables.new()
        var.type = "SINGLE_PROP"
        var.targets[0].id = controls
        var.targets[0].data_path = '["Captured effects"]'
        flame = g.mul(flame, g.sub(1, gate))
    ramp = g.node("ShaderNodeValToRGB", label="Base, flame and sparks")
    stops = ramp.color_ramp.elements
    stops[0].color = (.075, .022, .38, 1)
    stops[1].color = (1, .83, .26, 1)
    for at, color in ((.15, (.36, .07, .24, 1)), (.29, (1, .27, .052, 1)), (.60, (1, .62, .155, 1))):
        stops.new(at).color = color
    g.set(ramp.inputs[0], g.add(height, g.mul(g.sub(n, .5), .6)))
    emit = g.node("ShaderNodeEmission")
    gain = g.node("ShaderNodeValue", label="Fire brightness").outputs[0]
    gain.default_value = 2.9
    g.set(emit.inputs['Color'], ramp.outputs[0])
    # Suppress camera-near glare and leave a violet edge near the ground.
    distance = g.node("ShaderNodeCameraData").outputs["View Distance"]
    fade = g.mix(.08, 1, g.smoothstep(3.0, 14.0, distance))
    g.set(emit.inputs['Strength'], g.mul(g.mul(flame, gain), fade))
    # Add light to the background without accumulating dozens of alpha layers.
    transparent = g.node("ShaderNodeBsdfTransparent")
    # A soft layer of soot attenuates the bright floor behind the fire.
    soot = g.mul(g.mul(.28, flame), g.sub(1, g.smoothstep(.05, .45, height)))
    g.set(transparent.inputs['Color'], g.sub(1, soot))
    add = g.node('ShaderNodeAddShader')
    g.set(add.inputs[0], transparent.outputs[0])
    g.set(add.inputs[1], emit.outputs[0])
    output = g.node("ShaderNodeOutputMaterial")
    g.set(output.inputs['Surface'], add.outputs[0])
    from blender_take_smoke import layout_plume
    layout_plume(tree, output)
    return mat


def flame_mesh(key, mat):
    # Each cell has a cluster with different lengths and directions, seen
    # from every angle. Bend the upper edge and keep each root on the floor.
    rng = random.Random(key)
    verts, faces, uvs = [], [], []
    for i in range(8):
        a = rng.uniform(0, math.tau)
        radius = rng.uniform(.05, .69)
        x, y = radius * math.cos(a), radius * math.sin(a)
        angle = i * 2.40
        width = rng.uniform(.22, .50)
        dx, dy = width * math.cos(angle), width * math.sin(angle)
        h = rng.uniform(.56, 1.47) * (1 - .5 * radius)
        idx = len(verts)
        for level in range(4):
            z = level / 3
            for side in (-1, 1):
                w = side * (1 - .48 * z)
                verts.append((x + dx*w + .16*z*z, y + dy*w - .08*z, h*z - .032))
            if level:
                j = idx + 2 * level
                faces.append((j-2, j-1, j+1, j))
                uvs.extend(((0, z-1/3), (1, z-1/3), (1, z), (0, z)))
    mesh = bpy.data.meshes.new("Fire ribbons " + key)
    mesh.from_pydata(verts, [], faces)
    uv = mesh.uv_layers.new()
    for item, coord in zip(uv.uv, uvs):
        item.vector = coord
    mesh.materials.append(mat)
    return mesh


def import_fire(scene, tracks, end):
    from blender_take import take_collection, source_position, set_key_interpolation, visibility_transitions
    if not tracks:
        return 0
    effects = take_collection(scene.collection, "Effects")
    group = take_collection(effects, "Recorded fire")
    mat = fire_shader(scene, end, scene.objects.get('Native capture controls'))
    for key, records in sorted(tracks.items()):
        parent = take_collection(group, "Fire patch " + key.rsplit('-', 1)[0])
        obj = bpy.data.objects.new("Fire " + key, flame_mesh(key, mat))
        parent.objects.link(obj)
        obj["mvm_fire_cell"] = key
        obj.visible_shadow = False
        obj.display_type = 'WIRE'
        last = None
        for frame, point in records.items():
            if last != point:
                if last is not None:
                    obj.keyframe_insert(data_path="location", frame=frame - 1)
                obj.location = source_position(point)
                obj.keyframe_insert(data_path="location", frame=frame)
                last = point
        for frame, visible in visibility_transitions(sorted(records), end):
            obj.hide_viewport = obj.hide_render = not visible
            obj.keyframe_insert(data_path='hide_viewport', frame=frame)
            obj.keyframe_insert(data_path='hide_render', frame=frame)
        set_key_interpolation(obj)
    if scene.render.engine == 'CYCLES':
        scene.cycles.transparent_max_bounces = max(64, scene.cycles.transparent_max_bounces)
    return len(tracks)

