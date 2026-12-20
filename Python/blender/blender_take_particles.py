"""Supported Source 2 replay particles. Read installed VPCF children and sprite
sequences at export time. Geometry Nodes evaluate the particle ages on seek.
"""
import hashlib
import math
from pathlib import Path
import random
import re
import subprocess
from tempfile import TemporaryDirectory

import bpy
import numpy as np

from blender_take_layers import Graph
from blender_take_skins import parse_kv3, read_image_pixels, write_png
from blender_take_smoke import CELL_SIZE, SIDE, layout_plume, render_density, density_state

FX = "particles/inferno_fx/"
SMOKE = "particles/explosions_fx/"
FIRE_ROOT = FX + "molotov_groundfire.vpcf"
SMOKE_ROOT = SMOKE + "explosion_smokegrenade.vpcf"
FLAMES = (FX + "molotov_child_flame01a.vpcf", FX + "molotov_child_flame03a.vpcf")
SURFACE = FX + "molotov_groundfire_snapshot_child_base.vpcf"
CLOUD = SMOKE + "explosion_child_smoke_pointcloud.vpcf"


def extract(vrf, package, folder, names):
    paths = sorted({p for p in names if not (folder / p.replace(".vtex", ".mks")).is_file()})
    if not paths:
        return
    if any(not re.fullmatch(r"(particles|materials)/[a-zA-Z0-9_/.-]+\.(vpcf|vtex)", p)
           or ".." in p for p in paths):
        raise ValueError("Invalid particle resource path")
    with TemporaryDirectory(dir=folder) as tmp:
        result = subprocess.run([str(vrf), '-i', str(package), '-d', '-f', ','.join(p + '_c' for p in paths),
                                 '-o', tmp, '--quiet'], capture_output=True)
        if result.returncode:
            raise ValueError("Could not read the installed particle definitions")
        # Publish sequence manifests after their frames.
        for f in sorted(Path(tmp).rglob("*"), key=lambda f: f.suffix == ".mks"):
            if f.is_file() and f.suffix in {".vpcf", ".png", ".mks"}:
                dest = folder / f.relative_to(tmp)
                dest.parent.mkdir(parents=True, exist_ok=True)
                f.replace(dest)


def sheet_frames(file):
    """Read the ordered frame names from a Source 2 Viewer sprite manifest."""
    sequences = []
    for line in file.read_text(encoding="utf-8-sig").splitlines():
        tokens = line.split()
        if not tokens or tokens[0].startswith("//"):
            continue
        if tokens[0] == "sequence":
            sequences.append([])
        elif tokens[0] == "frame" and len(tokens) >= 3 and sequences:
            name = tokens[1].strip('"')
            if not re.fullmatch(r"[\w.-]+\.png", name):
                raise ValueError("Unsupported sprite frame path")
            sequences[-1].append(file.with_name(name))
    if not sequences or not all(sequences):
        raise ValueError(f"No sprite frames in {file.name}")
    return sequences


def atlas(file):
    """Retile nonuniform animation lengths into a single packable colour image."""
    sequences = sheet_frames(file)
    frames = [f for seq in sequences for f in seq]
    width = math.ceil(math.sqrt(len(frames)))
    sizes = [len(seq) for seq in sequences]
    target = file.with_suffix(".atlas.png")
    if not target.exists():
        for index, path in enumerate(frames):
            rgba = read_image_pixels(path)
            if not index:
                h, w = rgba.shape[:2]
                if width * max(w, h) > 8192:
                    raise ValueError("Particle atlas exceeds 8192 pixels")
                pixels = np.zeros((h * width, w * width, 4), dtype=np.uint8)
            if rgba.shape[:2] != (h, w):
                raise ValueError(f"Variable sprite dimensions in {file.name}")
            row, col = divmod(index, width)
            pixels[row*h:(row+1)*h, col*w:(col+1)*w] = np.rint(rgba.clip(0, 1) * 255).astype('u1')
        with TemporaryDirectory(dir=file.parent) as temp:
            stage = Path(temp) / "atlas.png"
            write_png(stage, pixels)
            stage.replace(target)
    image = bpy.data.images.load(str(target), check_existing=True)
    image.alpha_mode = 'CHANNEL_PACKED'
    image.colorspace_settings.name = 'sRGB'
    return image, width, sizes


def load_systems(vrf, package, cache, fire, smoke):
    stamp = hashlib.sha256(str([(str(p), p.stat().st_mtime_ns, p.stat().st_size)
                                for p in (vrf, package)]).encode()).hexdigest()[:16]
    folder = cache / "particles" / stamp
    folder.mkdir(exist_ok=True, parents=True)
    paths = {}
    if fire:
        paths[SURFACE] = (FIRE_ROOT, FX + "molotov_groundfire_filltest.vpcf", SURFACE)
        for child in FLAMES:
            paths[child] = (FIRE_ROOT, FX + "molotov_fire01.vpcf", child)
    if smoke:
        paths[CLOUD] = (SMOKE_ROOT, CLOUD)
    names = {p for chain in paths.values() for p in chain}
    extract(vrf, package, folder, names)
    docs = {p: parse_kv3((folder/p).read_text(encoding='utf-8-sig')) for p in names}
    selected = {}
    for child, chain in paths.items():
        for root, ref in zip(chain, chain[1:]):
            if ref not in {c.get("m_ChildRef") for c in docs[root].get("m_Children", []) if not c.get("m_bDisabled")}:
                raise ValueError(f"The installed particle graph no longer links {root} to {ref}")
        doc = docs[child]
        renderer = next((r for r in doc.get("m_Renderers", []) if r.get("_class") == 'C_OP_RenderSprites'
                         and not r.get('m_bOnlyRenderInEffectsBloomPass') and not r.get("m_bDisableOperator")), None)
        if not renderer or not renderer.get("m_vecTexturesInput"):
            raise ValueError(f"No active sprite renderer in {child}")
        selected[child] = (doc, renderer, renderer["m_vecTexturesInput"][0]["m_hTexture"])
    extract(vrf, package, folder, [s[2] for s in selected.values()])
    return {key: (doc, renderer, *atlas((folder / tex).with_suffix(".mks")))
            for key, (doc, renderer, tex) in selected.items()}


def scalar(value, age=0, rng=None):
    if isinstance(value, (float, int)):
        return float(value)
    kind = value.get("m_nType")
    if kind == "PF_TYPE_RANDOM_UNIFORM" and rng:
        return rng.uniform(value.get('m_flRandomMin', 0), value.get('m_flRandomMax', 1))
    if kind == "PF_TYPE_COLLECTION_AGE":
        a, b = value.get('m_flInput0', 0), value.get('m_flInput1', 1)
        t = min(max((age - a) / (b - a), 0), 1) if a != b else 0
        return (1 - t) * value.get('m_flOutput0', 0) + t * value.get('m_flOutput1', 1)
    return value.get("m_flLiteralValue", 0)


def op(doc, section, name):
    return next((r for r in doc.get("m_" + section, ()) if r.get("_class") == name
                 and not r.get("m_bDisableOperator")), {})


def flame_samples(system, key, records, fps):
    doc, renderer, _, _, sizes = system
    rng = random.Random(key)
    emit = op(doc, "Emitters", "C_OP_ContinuousEmitter")
    sphere = op(doc, "Initializers", "C_INIT_CreateWithinSphereTransform")
    offset = scalar(op(doc, "Initializers", "C_INIT_PositionPlaceOnGround").get("m_flOffset", 0))
    first, last = min(records), max(records)
    age = rng.random() / max(1, scalar(emit["m_flEmitRate"]))
    while first + fps * age <= last + 1:
        params = {1: 1, 3: doc.get("m_flConstantRadius", 24), 4: 0, 7: 1}
        for init in doc.get('m_Initializers', []):
            if init['_class'] != 'C_INIT_InitFloat' or init.get('m_bDisableOperator'):
                continue
            val = init.get('m_InputValue', {})
            if val.get('m_nType') not in ('PF_TYPE_RANDOM_UNIFORM', 'PF_TYPE_COLLECTION_AGE', 'PF_TYPE_LITERAL'):
                continue
            field = init.get('m_nOutputField', 3)
            params[field] = scalar(val, age, rng)
        radius = params[3] * max(.35, 1 - .65 * age / max(1, (last-first+1)/fps))
        spread = max(22, scalar(sphere.get('m_fRadiusMax', 0), age)) * math.sqrt(rng.random())
        angle = rng.uniform(0, 2*math.pi)
        pos = (spread*math.cos(angle), spread*math.sin(angle), offset)
        seq = rng.randrange(len(sizes))
        yield (pos, first + age*fps, max(.01, params[1])*fps, radius, math.radians(params[4]),
               params[7], sum(sizes[:seq]), sizes[seq], rng.uniform(0, 15))
        age += 1 / min(120, max(.1, scalar(emit["m_flEmitRate"], age)))


def surface_samples(system, key, records):
    """Keep one looping, ground-aligned sprite at each live journal cell."""
    _, renderer, _, _, sizes = system
    rng = random.Random(key)
    seq = rng.randrange(len(sizes))
    first = min(records)
    radius = rng.uniform(56, 72) * scalar(renderer.get('m_flRadiusScale', 1))
    yield ((0, 0, 2), first, max(records) + 1 - first, radius, rng.uniform(0, math.tau),
           scalar(renderer.get('m_flAlphaScale', 1)), sum(sizes[:seq]), sizes[seq], 0)


def shell_samples(system, key, records, floor):
    """Sample the exterior of each recorded grid state. Keep the same angular
    samples as the shell changes, so the surface stays coherent on seeks."""
    doc, _, _, _, sizes = system
    rng = random.Random(key)
    count = min(154, doc.get("m_nMaxParticles", 800))
    points = np.arange(count) + .5
    z = 1. - 2 * points / count
    xy = np.sqrt(1 - z*z)
    dirs = np.stack((xy*np.cos(2.39996*points), xy*np.sin(2.39996*points), z), axis=1)
    ray = np.arange(1, 16, .5)
    x, y, zz = ((dirs[:, None, :] * ray[None, :, None]) + SIDE/2).astype(int).transpose(2, 0, 1)
    states = []
    for frame, record in records.items():
        state = density_state(record)
        if not states or states[-1][1] != state:
            states.append((frame, state))
    radius = doc.get("m_flConstantRadius", 35)
    for index, (first, state) in enumerate(states):
        end = states[index+1][0] if index + 1 < len(states) else max(records) + 1
        density = render_density(*state)
        extent = ((density[zz, y, x] > .28) * ray).max(axis=1)
        rng.seed(key)
        for i, direction in enumerate(dirs):
            size = rng.uniform(1, 1.25)*radius
            rot = rng.uniform(-2.5, -1.5)
            phase = rng.randrange(sizes[0])
            if extent[i] < 2:
                continue
            pos = direction * (extent[i] - 1.15)*CELL_SIZE
            if floor is not None and pos[2] < size*.48:
                continue
            yield (pos, first, end - first, size, rot, 1, phase, sizes[0], 0)


def particle_mesh(name, samples, material):
    from blender_take import source_position, SOURCE_UNIT
    verts, faces, corners = [], [], []
    data = []
    for pos, birth, life, radius, angle, alpha, offset, count, speed in samples:
        start = len(verts)
        faces.append((start, start+1, start+2, start+3))
        verts.extend([source_position(pos)]*4)
        data.append((birth, life, alpha, offset, count, speed * SOURCE_UNIT))
        c, s = math.cos(angle)*radius*SOURCE_UNIT, math.sin(angle)*radius*SOURCE_UNIT
        for x, y in ((-1,-1), (1,-1), (1,1), (-1,1)):
            corners.append((x*c-y*s, y*c+x*s, 0))
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata(verts, [], faces)
    mesh.materials.append(material)
    if data:
        uv = mesh.uv_layers.new()
        uv.uv.foreach_set('vector', np.tile(np.array([0,0,1,0,1,1,0,1], 'f'), len(data)))
        for i, key in enumerate(('Spawn', 'Lifetime', 'Opacity', 'Start tile', 'Frames', 'Rise')):
            attr = mesh.attributes.new(key, 'FLOAT', 'POINT')
            attr.data.foreach_set('value', np.repeat(np.asarray(data, 'f')[:, i], 4))
        attr = mesh.attributes.new('Sprite corner', 'FLOAT_VECTOR', 'POINT')
        attr.data.foreach_set('vector', np.asarray(corners, 'f').ravel())
    return mesh


def geometry(scene, source, doc, controls):
    from blender_take import SOURCE_UNIT
    tree = bpy.data.node_groups.new("Source 2 · " + Path(source).stem, "GeometryNodeTree")
    tree.interface.new_socket(name='Geometry', in_out='INPUT', socket_type='NodeSocketGeometry')
    tree.interface.new_socket(name='Geometry', in_out='OUTPUT', socket_type='NodeSocketGeometry')
    for name, val in (("Size", 1.), ("Movement", 1.)):
        dial = tree.interface.new_socket(name=name, in_out='INPUT', socket_type='NodeSocketFloat')
        dial.default_value = val
        dial.min_value = 0
    g = Graph(tree)
    entry = g.node("NodeGroupInput")
    dest = g.node("NodeGroupOutput")

    def attr(name, kind='FLOAT'):
        node = g.node("GeometryNodeInputNamedAttribute", data_type=kind)
        node.inputs["Name"].default_value = name
        return node.outputs["Attribute"]

    frame = g.node("GeometryNodeInputSceneTime").outputs["Frame"]
    age = g.sub(frame, attr("Spawn"))
    fraction = g.div(age, attr("Lifetime"))
    dead = g.max(g.greater(0, age), g.greater(fraction, .999999))
    if controls and "Captured effects" in controls:
        gate = g.node("ShaderNodeValue", label="Captured effects").outputs[0]
        d = gate.driver_add("default_value").driver
        d.type = "AVERAGE"
        var = d.variables.new()
        var.type = "SINGLE_PROP"
        var.targets[0].id = controls
        var.targets[0].data_path = '["Captured effects"]'
        dead = g.max(dead, gate)
    delete = g.node("GeometryNodeDeleteGeometry", domain='POINT', label="Particle lifetime")
    g.set(delete.inputs["Geometry"], entry.outputs["Geometry"])
    g.set(delete.inputs["Selection"], dead)
    geo = delete.outputs["Geometry"]
    smoke = source == CLOUD
    fps = scene.render.fps / scene.render.fps_base
    seconds = g.div(age, fps)
    if source == SURFACE:
        fraction = g.math("FRACT", g.mul(seconds, entry.outputs["Movement"]))
        size = entry.outputs["Size"]
        delta = (0, 0, 0)
    elif smoke:
        # The journal frame is a shape change, not a particle restart.
        fraction = g.math("FRACT", g.div(frame, fps*5))
        size = entry.outputs["Size"]
        delta = (0, 0, 0)
    else:
        ramp = op(doc, "Operators", "C_OP_InterpolateRadius")
        size = g.mul(entry.outputs["Size"], g.mix(ramp.get('m_flStartScale', 1),
                                                  ramp.get('m_flEndScale', 1), fraction))
        motion = op(doc, "Operators", "C_OP_BasicMovement")
        gravity = motion.get("m_Gravity", {}).get("m_FloatComponentZ", {})
        accel = scalar(gravity) * SOURCE_UNIT
        drag = scalar(motion.get("m_fDrag", 0))
        travel = g.mul(seconds, g.add(attr("Rise"), g.mul(.5 * accel, seconds)))
        travel = g.div(travel, g.add(1, g.mul(drag, seconds)))
        delta = g.vscale((0, 0, 1), g.mul(travel, entry.outputs["Movement"]))
    store = g.node("GeometryNodeStoreNamedAttribute", data_type='FLOAT', domain='POINT')
    g.set(store.inputs["Name"], "Particle age")
    g.set(store.inputs["Value"], fraction)
    g.set(store.inputs["Geometry"], geo)
    corner = g.vscale(attr("Sprite corner", "FLOAT_VECTOR"), size)
    if source != SURFACE:
        camera = g.node("GeometryNodeObjectInfo", transform_space='RELATIVE')
        g.set(camera.inputs["Object"], scene.camera)
        rotate = g.node("FunctionNodeRotateVector", label="Face camera")
        g.set(rotate.inputs["Vector"], corner)
        g.set(rotate.inputs["Rotation"], camera.outputs["Rotation"])
        corner = rotate.outputs[0]
    move = g.node("GeometryNodeSetPosition")
    g.set(move.inputs['Geometry'], store.outputs['Geometry'])
    g.set(move.inputs['Offset'], g.vadd(corner, delta))
    g.set(dest.inputs["Geometry"], move.outputs['Geometry'])
    layout_plume(tree, dest)
    return tree



def sprite_material(source, system, warm=False):
    doc, renderer, image, width, _ = system
    smoke = source == CLOUD
    mat = bpy.data.materials.new("Source 2 · " + Path(source).stem + (" warm" if warm else ""))
    mat.use_nodes = True
    mat.surface_render_method = 'BLENDED'
    mat.use_transparency_overlap = True
    mat["mvm_vpcf"] = source
    tree = mat.node_tree
    tree.nodes.clear()
    g = Graph(tree)
    def attr(key):
        return g.node("ShaderNodeAttribute", attribute_name=key).outputs["Fac"]
    def control(label, value):
        out = g.node("ShaderNodeValue", label=label).outputs[0]
        out.default_value = value
        return out
    age, count, start = attr("Particle age"), attr("Frames"), attr("Start tile")
    step = g.math('FLOOR', g.mul(g.sat(age), count))
    tile = g.add(start, g.min(step, g.sub(count, 1)))
    if smoke:
        tile = g.math("FLOORED_MODULO", tile, count)
    col = g.math('FLOORED_MODULO', tile, width)
    row = g.math('FLOOR', g.div(tile, width))
    u, v, _ = g.separate(g.node('ShaderNodeTexCoord').outputs['UV'])
    uv = g.combine(g.div(g.add(col, g.mix(.005, .995, u)), width),
                   g.sub(1, g.div(g.add(row, g.mix(.995, .005, v)), width)), 0.)
    rgb, alpha = g.texture(image, uv, "Source 2 sprite sequence")
    distance = g.node("ShaderNodeCameraData").outputs['View Distance']
    emit = g.node('ShaderNodeEmission')
    glass = g.node("ShaderNodeBsdfTransparent")
    if smoke:
        fade = g.smoothstep(.6, 2.5, distance)
        opacity = g.mul(g.mul(alpha, fade), control("Smoke detail", .46))
        opacity = g.sat(g.mul(opacity, scalar(renderer.get('m_flAlphaScale', 1))))
        tint = (.52, .34, .18) if warm else (.75, .70, .53)
        g.set(emit.inputs["Color"], g.vmul(rgb, tint))
        g.set(emit.inputs["Strength"], g.mul(opacity, control("Smoke lighting", 1.35)))
        g.set(glass.inputs['Color'], g.sub(1, opacity))
    else:
        power = scalar(renderer.get('m_flOverbrightFactor', 1))
        fade = 1 if source == SURFACE else g.mul(g.smoothstep(0, .14, age), g.sub(1, g.smoothstep(.45, 1, age)))
        fade = g.mul(fade, g.mix(.28, .82, g.smoothstep(2, 10, distance)))
        gain = g.mul(g.mul(attr("Opacity"), alpha), g.mul(fade, control("Flame brightness", power)))
        # Warm golden-orange flames above a subtle violet-amber incendiary/molotov gas base.
        base = (.58, .28, 1.35) if source == FLAMES[1] else (1.05, .65, .28)
        if source == SURFACE:
            base = (.65, .34, 1.25)
            g.set(glass.inputs['Color'], g.sub(1, g.mul(.44, alpha)))
        colour = g.vmul(rgb, base)
        g.set(emit.inputs["Color"], colour)
        # Keep near-camera flames visible without over-saturating dense clusters.
        visibility = g.mix(.46 if source == FLAMES[1] else .34, .88, g.smoothstep(5.0, 14, distance))
        g.set(emit.inputs["Strength"], g.mul(gain, visibility))
    add = g.node('ShaderNodeAddShader')
    g.set(add.inputs[0], glass.outputs[0])
    g.set(add.inputs[1], emit.outputs[0])
    out = g.node("ShaderNodeOutputMaterial")
    g.set(out.inputs["Surface"], add.outputs[0])
    layout_plume(tree, out)
    return mat


def build_particles(scene, systems, fires, volumes, end):
    from blender_take import take_collection, visibility_transitions, set_key_interpolation
    from blender_take_smoke import smoke_floor
    fps = scene.render.fps / scene.render.fps_base
    controls = scene.objects.get('Native capture controls')
    effects = take_collection(scene.collection, "Effects")
    group = take_collection(effects, "Source 2 particles")
    nodes = {src: geometry(scene, src, sys[0], controls) for src, sys in systems.items()}
    materials = {}
    def make_sprite_object(source, name, samples, records, warm=False, anchor=None):
        key = source, warm
        if key not in materials:
            materials[key] = sprite_material(source, systems[source], warm)
        mesh = particle_mesh(name, samples, materials[key])
        obj = bpy.data.objects.new(name, mesh)
        collection = take_collection(group, Path(source).stem)
        collection.objects.link(obj)
        obj["mvm_vpcf"] = source
        obj.display_type = "WIRE"
        obj.visible_shadow = False
        obj.visible_diffuse = False
        obj.visible_glossy = False
        if anchor is not None:
            follow = obj.constraints.new('COPY_LOCATION')
            follow.target = anchor
        mod = obj.modifiers.new("Source 2 playback", "NODES")
        mod.node_group = nodes[source]
        for frame, shown in visibility_transitions(sorted(records), end):
            obj.hide_render = obj.hide_viewport = not shown
            obj.keyframe_insert(data_path='hide_viewport', frame=frame)
            obj.keyframe_insert(data_path='hide_render', frame=frame)
        set_key_interpolation(obj)
        return len(mesh.polygons)

    def attach(source, anchor, records, samples, warm=False):
        return make_sprite_object(source, Path(source).stem + " · " + anchor.name, samples, records, warm, anchor)

    count = 0
    if fires:
        anchors = {o.get("mvm_fire_cell"): o for o in scene.objects if o.get('mvm_fire_cell')}
        # Batch stationary fire cells into one mesh per VPCF so dozens of cells evaluate as 3
        # Geometry Nodes modifiers with zero Copy Location constraints instead of 140+.
        batched_samples = {src: [] for src in (SURFACE, *FLAMES)}
        batched_frames = {src: set() for src in (SURFACE, *FLAMES)}
        for key, records in fires.items():
            distinct_positions = {tuple(pos) for pos in records.values()}
            if len(distinct_positions) == 1:
                origin = next(iter(distinct_positions))
                for src, gen in ((SURFACE, surface_samples(systems[SURFACE], key, records)),
                                 *((child, flame_samples(systems[child], key + child, records, fps)) for child in FLAMES)):
                    for sample in gen:
                        pos = sample[0]
                        batched_samples[src].append(((pos[0] + origin[0], pos[1] + origin[1], pos[2] + origin[2]), *sample[1:]))
                    batched_frames[src].update(records.keys())
            else:
                count += attach(SURFACE, anchors[key], records, surface_samples(systems[SURFACE], key, records))
                for child in FLAMES:
                    samples = flame_samples(systems[child], key + child, records, fps)
                    count += attach(child, anchors[key], records, samples)
        for src in (SURFACE, *FLAMES):
            if batched_samples[src]:
                count += make_sprite_object(src, Path(src).stem + " · batched fire",
                                            batched_samples[src], batched_frames[src])
        # Leave the fallback meshes and their animation editable as control points.
        if scene.render.engine != 'CYCLES':
            # EEVEE does not honour per-ray visibility. Keep the animated
            # control points available to the Copy Location constraints.
            effects.children["Recorded fire"].hide_render = True
        for anchor in anchors.values():
            anchor.visible_camera = False
            anchor.visible_diffuse = False
            anchor.visible_glossy = False
            anchor.visible_transmission = False
            if anchor.data.materials:
                anchor.data.materials[0].cycles.emission_sampling = 'NONE'
    for index, (key, records) in enumerate(sorted(volumes.items()), 1):
        cloud = scene.objects[f"Smoke volume {index}"]
        floor = smoke_floor(scene, records)
        tint = cloud.get("mvm_smoke_color", (0, 0, 0))
        warm = tint[0] > tint[2]
        samples = shell_samples(systems[CLOUD], key, records, floor)
        count += attach(CLOUD, cloud, records, samples, warm)
    scene.cycles.transparent_max_bounces = max(128, scene.cycles.transparent_max_bounces)
    scene['mvm_vpcf_sprites'] = count
    return count

