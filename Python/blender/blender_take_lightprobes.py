"""Light props, trees and replayed models from the map's baked light probe volumes.

Surfaces without lightmap charts take their ambient light from these volumes in the game: a grid
of ambient cubes, six colors per probe, one for each world axis direction. The sampling follows
the light probe shading of ValveResourceFormat (MIT). The volumes' baked shadow masks are not
read; Blender's own shadows cover the direct light.
"""

from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory

import numpy as np

from blender_take_stationary import authored, basis, load_pixels, vector


PROBE_CLASSES = {"env_combined_light_probe_volume", "env_light_probe_volume"}
PROBE_TEXTURE = re.compile(r'(?:resource(?:_name)?:)?"?(maps/[a-zA-Z0-9_/-]+\.vtex)(?:_c)?"?')
PROBE_GROUP = "Source probe irradiance"
# Object properties holding the ambient cube, in the game's order: +X, +Y, +Z, -X, -Y, -Z.
PROBE_FACES = tuple(f"source_probe_{name}" for name in ("px", "py", "pz", "nx", "ny", "nz"))


class ProbeVolume:
    """One authored box of probes and where its grid sits in the probe texture."""

    def __init__(self, entity):
        self.texture = PROBE_TEXTURE.fullmatch(str(authored(entity, "lightprobetexture", "")).replace("\\", "/"))[1]
        self.origin = np.asarray(entity["origin"], dtype=np.float64)
        self.axes = np.stack(basis(entity["angles"]))  # Rows: the box's x, y and z in the world.
        self.low = vector(entity, "box_mins", (0, 0, 0))
        self.high = vector(entity, "box_maxs", (0, 0, 0))
        self.size = np.array([float(authored(entity, f"light_probe_size_{axis}", 0)) for axis in "xyz"])
        self.offset = np.array([float(authored(entity, f"light_probe_atlas_{axis}", 0)) for axis in "xyz"])
        self.level = int(float(authored(entity, "indoor_outdoor_level", 0)))

    def local(self, point):
        return self.axes @ (np.asarray(point, dtype=np.float64) - self.origin)

    def outside(self, local):
        """Squared distance from a point in the box's own axes to the box."""
        return float(np.sum(np.maximum(np.maximum(self.low - local, local - self.high), 0) ** 2))


def authored_volumes(metadata):
    volumes = []
    for entity in metadata.get("environment", ()):
        if entity.get("kind") not in PROBE_CLASSES:
            continue
        if str(authored(entity, "startdisabled", "0")).lower() in {"1", "true"}:
            continue
        try:
            volume = ProbeVolume(entity)
        except (TypeError, ValueError, KeyError):
            continue
        if np.all(volume.high > volume.low):
            volumes.append(volume)
    return volumes


def choose_volume(volumes, point):
    """The volume the game lights an object at `point` from.

    Among the boxes that contain the point the highest indoor level wins, then the box whose
    origin is closest. A point outside every box takes the nearest one.
    """
    best, best_inside, best_level, best_score = None, False, 0, float("inf")
    for volume in volumes:
        local = volume.local(point)
        distance = volume.outside(local)
        inside = distance == 0
        score = float(local @ local) if inside else distance
        if inside:
            if best_inside and (volume.level < best_level or (volume.level == best_level and score > best_score)):
                continue
        elif best_inside or score > best_score:
            continue
        best, best_inside, best_level, best_score = volume, inside, volume.level, score
    return best


def pack_slices(folder):
    """Stack a probe texture's exported depth slices into one (depth, height, width, 3) array."""
    files = {}
    for file in Path(folder).rglob("*.exr"):
        match = re.fullmatch(r".*_z(\d+)\.exr", file.name, re.IGNORECASE)
        if match and file.stat().st_size:
            files[int(match[1])] = file
    if not files or len(files) % 6 or set(files) != set(range(len(files))):
        raise ValueError("The light probe texture is not a stack of six ambient cube faces.")
    packed = None
    for index in range(len(files)):
        # Blender reads rows from the bottom; the texture counts them from the top.
        pixels = load_pixels(files[index])[::-1, :, :3]
        if packed is None:
            packed = np.empty((len(files), *pixels.shape), np.float16)
        packed[index] = np.clip(pixels, 0, 65000)
    return packed


class ProbeTexture:
    """One probe texture: six ambient cube faces stacked along its depth."""

    def __init__(self, pixels):
        self.pixels = pixels
        self.depth, self.height, self.width = pixels.shape[:3]
        if not self.depth or self.depth % 6:
            raise ValueError("The light probe texture is not a stack of six ambient cube faces.")
        self.face_depth = self.depth // 6

    def cube(self, volume, point):
        """The six face colors of the ambient cube at a world position, as (6, 3)."""
        size = np.where(volume.size > 0, volume.size, (self.width, self.height, self.face_depth))
        normalized = (volume.local(point) - volume.low) / (volume.high - volume.low)
        # Kept half a probe inside the grid, so filtering never reaches the next volume.
        normalized = np.clip(normalized, 0.5 / size, (size - 0.5) / size)
        texel = normalized * size + volume.offset - 0.5
        limit = np.array((self.width, self.height, self.face_depth)) - 1
        low = np.clip(np.floor(texel), 0, limit).astype(int)
        high = np.minimum(low + 1, limit)
        blend = np.clip(texel - low, 0, 1)
        faces = np.zeros((6, 3))
        for face in range(6):
            for z, depth_weight in ((low[2], 1 - blend[2]), (high[2], blend[2])):
                if depth_weight <= 0:
                    continue
                pixels = self.pixels[face * self.face_depth + int(z)]
                for y, row_weight in ((low[1], 1 - blend[1]), (high[1], blend[1])):
                    for x, column_weight in ((low[0], 1 - blend[0]), (high[0], blend[0])):
                        faces[face] += pixels[y, x].astype(np.float64) * (depth_weight * row_weight * column_weight)
        return faces


class ProbeSampler:
    def __init__(self, volumes, textures):
        self.volumes = [volume for volume in volumes if volume.texture in textures]
        self.textures = textures

    def cube(self, point):
        volume = choose_volume(self.volumes, point)
        return None if volume is None else self.textures[volume.texture].cube(volume, point)


def ambient(faces, normal):
    """Irradiance an ambient cube gives a surface facing `normal`."""
    normal = np.asarray(normal, dtype=np.float64)
    picked = np.where(normal[:, None] > 0, faces[:3], faces[3:])
    return (normal ** 2) @ picked


def extract_probe_textures(package, converter, cache, resources):
    """Convert each probe texture into one cached array file."""
    from blender_take import asset_input_stamp, stamp_key

    files = {}
    for resource in sorted(resources):
        key = stamp_key([resource, *asset_input_stamp((package, converter))])
        target = Path(cache) / f"{package.stem}-light-probes-{key}.npy"
        if not target.is_file():
            with TemporaryDirectory(dir=cache, prefix="light-probe-export-") as directory:
                command = [str(converter), "-i", str(package), "-f", resource + "_c", "-d", "-o", directory, "--quiet"]
                if subprocess.run(command, capture_output=True, check=False).returncode != 0:
                    continue
                try:
                    packed = pack_slices(directory)
                except ValueError:
                    continue
                staged = Path(directory) / "packed.npy"
                np.save(staged, packed)
                try:
                    staged.replace(target)
                except OSError:
                    if not target.is_file():
                        raise
        files[resource] = target
    return files


def load_probe_sampler(metadata, package, converter, cache):
    volumes = authored_volumes(metadata)
    if not volumes:
        return None
    textures = {}
    for resource, file in extract_probe_textures(package, converter, cache, {v.texture for v in volumes}).items():
        textures[resource] = ProbeTexture(np.load(file, mmap_mode='r'))
    sampler = ProbeSampler(volumes, textures)
    return sampler if sampler.volumes else None


def probe_irradiance_group():
    """Diffuse colour times the ambient cube towards the surface normal, with metallic/AO/contact shadows."""
    import bpy

    group = bpy.data.node_groups.get(PROBE_GROUP)
    if group is not None:
        return group
    group = bpy.data.node_groups.new(PROBE_GROUP, 'ShaderNodeTree')
    group.interface.new_socket(name="Diffuse colour", in_out='INPUT', socket_type='NodeSocketColor')
    metallic = group.interface.new_socket(name="Metallic", in_out='INPUT', socket_type='NodeSocketFloat')
    metallic.default_value = 0.0
    metallic.min_value = 0.0
    metallic.max_value = 1.0
    occlusion = group.interface.new_socket(name="Occlusion", in_out='INPUT', socket_type='NodeSocketFloat')
    occlusion.default_value = 1.0
    occlusion.min_value = 0.0
    occlusion.max_value = 1.0
    group.interface.new_socket(name="Surface normal", in_out='INPUT', socket_type='NodeSocketVector')
    group.interface.new_socket(name="Irradiance", in_out='OUTPUT', socket_type='NodeSocketColor')
    group.interface.new_socket(name="Back irradiance", in_out='OUTPUT', socket_type='NodeSocketColor')
    nodes, links = group.nodes, group.links
    source = nodes.new('NodeGroupInput')
    source.location = (-1320, -240)
    geometry = nodes.new('ShaderNodeNewGeometry')
    geometry.location = (-1320, 80)
    # Fall back to geometric normal when a caller does not link Surface normal.
    norm_len = nodes.new('ShaderNodeVectorMath')
    norm_len.operation = 'LENGTH'
    norm_len.location = (-1160, -140)
    links.new(source.outputs['Surface normal'], norm_len.inputs[0])
    has_normal = nodes.new('ShaderNodeMath')
    has_normal.operation = 'GREATER_THAN'
    has_normal.inputs[1].default_value = 0.001
    has_normal.location = (-1160, -280)
    links.new(norm_len.outputs['Value'], has_normal.inputs[0])
    pick_normal = nodes.new('ShaderNodeMix')
    pick_normal.data_type = 'VECTOR'
    pick_normal.location = (-1000, 0)
    links.new(has_normal.outputs[0], pick_normal.inputs['Factor'])
    links.new(geometry.outputs['Normal'], pick_normal.inputs['A'])
    links.new(source.outputs['Surface normal'], pick_normal.inputs['B'])
    split = nodes.new('ShaderNodeSeparateXYZ')
    split.location = (-840, 0)
    links.new(pick_normal.outputs['Result'], split.inputs[0])

    def math(operation, first, second, position):
        node = nodes.new('ShaderNodeMath')
        node.operation = operation
        node.location = position
        for socket, value in zip(node.inputs, (first, second)):
            if isinstance(value, (int, float)):
                socket.default_value = value
            else:
                links.new(value, socket)
        return node.outputs[0]

    def squared(component, sign, row):
        facing = math('MAXIMUM', math('MULTIPLY', component, sign, (-660, row)), 0.0, (-480, row))
        return math('MULTIPLY', facing, facing, (-300, row))

    # Source x is Blender -y and Source y is Blender x. Weights in the game's face order.
    weights = [squared(split.outputs[axis], sign, -170 * index) for index, (axis, sign) in
               enumerate((('Y', -1.0), ('X', 1.0), ('Z', 1.0), ('Y', 1.0), ('X', -1.0), ('Z', -1.0)))]
    front = back = None
    for index, name in enumerate(PROBE_FACES):
        face = nodes.new('ShaderNodeAttribute')
        face.attribute_type = 'OBJECT'
        face.attribute_name = name
        face.location = (-340, -1100 - 190 * index)
        for side, weight in (("front", weights[index]), ("back", weights[(index + 3) % 6])):
            scaled = nodes.new('ShaderNodeVectorMath')
            scaled.operation = 'SCALE'
            scaled.location = (-100 if side == "front" else 80, -170 * index - (0 if side == "front" else 1100))
            links.new(face.outputs['Vector'], scaled.inputs[0])
            links.new(weight, scaled.inputs['Scale'])
            total = front if side == "front" else back
            if total is not None:
                add = nodes.new('ShaderNodeVectorMath')
                add.operation = 'ADD'
                add.location = (scaled.location.x + 180, scaled.location.y)
                links.new(total, add.inputs[0])
                links.new(scaled.outputs['Vector'], add.inputs[1])
                total = add.outputs['Vector']
            else:
                total = scaled.outputs['Vector']
            if side == "front":
                front = total
            else:
                back = total
    # Apply material occlusion and local contact AO to probe ambient light.
    occ_scale = nodes.new('ShaderNodeVectorMath')
    occ_scale.operation = 'SCALE'
    occ_scale.label = "Material occlusion"
    occ_scale.location = (280, -120)
    links.new(front, occ_scale.inputs[0])
    links.new(source.outputs['Occlusion'], occ_scale.inputs['Scale'])
    ao = nodes.new('ShaderNodeAmbientOcclusion')
    ao.label = "Probe contact shadows"
    ao.samples = 4
    ao.inputs['Distance'].default_value = 0.45
    ao.location = (280, 120)
    links.new(occ_scale.outputs['Vector'], ao.inputs['Color'])
    links.new(pick_normal.outputs['Result'], ao.inputs['Normal'])
    ao_mix = nodes.new('ShaderNodeMixRGB')
    ao_mix.label = "Probe contact strength"
    ao_mix.inputs[0].default_value = 0.50
    ao_mix.location = (470, 0)
    links.new(occ_scale.outputs['Vector'], ao_mix.inputs[1])
    links.new(ao.outputs['Color'], ao_mix.inputs[2])
    nonmetal = nodes.new('ShaderNodeMath')
    nonmetal.operation = 'SUBTRACT'
    nonmetal.use_clamp = True
    nonmetal.label = "Dielectric diffuse share"
    nonmetal.inputs[0].default_value = 1.0
    nonmetal.location = (280, -480)
    links.new(source.outputs['Metallic'], nonmetal.inputs[1])
    diffuse_albedo = nodes.new('ShaderNodeVectorMath')
    diffuse_albedo.operation = 'SCALE'
    diffuse_albedo.location = (470, -420)
    links.new(source.outputs['Diffuse colour'], diffuse_albedo.inputs[0])
    links.new(nonmetal.outputs[0], diffuse_albedo.inputs['Scale'])
    tint = nodes.new('ShaderNodeVectorMath')
    tint.operation = 'MULTIPLY'
    tint.location = (680, -240)
    links.new(ao_mix.outputs[0], tint.inputs[0])
    links.new(diffuse_albedo.outputs['Vector'], tint.inputs[1])
    output = nodes.new('NodeGroupOutput')
    output.location = (900, -240)
    links.new(tint.outputs['Vector'], output.inputs['Irradiance'])
    links.new(back, output.inputs['Back irradiance'])
    return group


def use_probe_group(material, group):
    """Swap a material's ground light for the probe light. Returns the probe node, if it has one."""
    from blender_take_lightmaps import GROUND_GROUP, apply_irradiance, replace_irradiance_group

    tree = material.node_tree if material else None
    if tree is None:
        return None
    for node in tree.nodes:
        if node.type == 'GROUP' and node.node_tree == group:
            return node
    for node in tree.nodes:
        if node.type != 'GROUP' or not node.node_tree or not node.node_tree.name.startswith(GROUND_GROUP):
            continue
        if not any(inner.type == 'ATTRIBUTE' and inner.attribute_type == 'OBJECT' for inner in node.node_tree.nodes):
            continue  # Instanced clutter keeps the ground under each instance.
        replace_irradiance_group(node, group)
        return node
    apply_irradiance(material, group)
    return next((node for node in tree.nodes if node.type == 'GROUP' and node.node_tree == group), None)


def add_back_light(material, node):
    """Pass the probe light behind a leaf through it, tinted by its transmissive color."""
    tree = material.node_tree
    translucent = next((n for n in tree.nodes if n.type == 'BSDF_TRANSLUCENT'
                        and n.label == "Source back-face transmission"), None)
    if translucent is None or not translucent.outputs[0].links or material.get("mvm_probe_back_light"):
        return False
    tinted = tree.nodes.new('ShaderNodeVectorMath')
    tinted.operation = 'MULTIPLY'
    tinted.location = (translucent.location.x - 200, translucent.location.y - 220)
    colour = translucent.inputs['Color']
    if colour.is_linked:
        tree.links.new(colour.links[0].from_socket, tinted.inputs[0])
    else:
        tinted.inputs[0].default_value = tuple(colour.default_value)[:3]
    tree.links.new(node.outputs['Back irradiance'], tinted.inputs[1])
    glow = tree.nodes.new('ShaderNodeEmission')
    glow.label = "Source probe light through the back"
    glow.location = (translucent.location.x, translucent.location.y - 220)
    tree.links.new(tinted.outputs['Vector'], glow.inputs['Color'])
    both = tree.nodes.new('ShaderNodeAddShader')
    both.location = (translucent.location.x + 180, translucent.location.y - 120)
    targets = [link.to_socket for link in translucent.outputs[0].links]
    tree.links.new(translucent.outputs[0], both.inputs[0])
    tree.links.new(glow.outputs[0], both.inputs[1])
    for target in targets:
        tree.links.new(both.outputs[0], target)
    material["mvm_probe_back_light"] = True
    return True


def light_from_probes(scene, sampler, props, models, frames, held=(), to_source=None):
    """Give `props` one ambient cube each and `models` one that follows them over `frames`.

    `held` models, the first-person arms and weapon, take the cube at the scene camera.
    `to_source` turns a Blender world position into the map's own coordinates.
    Returns the number of lit objects.
    """
    import bpy
    from mathutils import Vector

    def centre(obj):
        corners = [obj.matrix_world @ Vector(corner) for corner in obj.bound_box]
        return sum(corners, Vector()) / len(corners)

    def store(obj, faces, frame=None):
        for name, face in zip(PROBE_FACES, faces):
            obj[name] = tuple(float(value) for value in face)
            if frame is not None:
                obj.keyframe_insert(data_path=f'["{name}"]', frame=frame)

    lit = []
    bpy.context.view_layer.update()
    for obj in props:
        if obj.type != 'MESH' or not obj.data.polygons:
            continue
        faces = sampler.cube(to_source(centre(obj)))
        if faces is not None:
            store(obj, faces)
            lit.append(obj)
    moving = [obj for obj in models if obj.type == 'MESH' and obj.data.polygons]
    carried = {obj for obj in held if obj.type == 'MESH' and obj.data.polygons}
    if moving or carried:
        current = scene.frame_current
        previous = {}
        cube_cache = {}
        recorded = {}
        for frame in frames:
            scene.frame_set(frame)
            depsgraph = bpy.context.evaluated_depsgraph_get()
            eye = scene.camera.matrix_world.translation.copy() if scene.camera else None
            for obj in [*moving, *carried]:
                if obj in carried:
                    if eye is None:
                        continue
                    place = eye
                elif obj.hide_render:
                    continue
                else:
                    place = centre(obj.evaluated_get(depsgraph))
                # Parts of one model sit a few centimetres apart; a rounded place lets them share a cube.
                spot = tuple(round(value, 1) for value in place)
                if previous.get(obj) == spot:
                    continue
                if spot not in cube_cache:
                    cube_cache[spot] = sampler.cube(to_source(place))
                faces = cube_cache[spot]
                if faces is None:
                    continue
                previous[obj] = spot
                recorded.setdefault(obj, []).append((frame, faces))
        scene.frame_set(current)
        for obj, entries in recorded.items():
            for frame, faces in entries:
                store(obj, faces, frame)
            lit.append(obj)
    if not lit:
        return 0
    group = probe_irradiance_group()
    swapped = set()
    for material in {slot.material for obj in lit for slot in obj.material_slots if slot.material}:
        node = use_probe_group(material, group)
        if node is not None:
            add_back_light(material, node)
            swapped.add(material)
    # Anything else that shares one of these materials would otherwise read an empty cube.
    known = set(lit)
    for obj in bpy.data.objects:
        if obj in known or obj.type != 'MESH' or not obj.data.polygons:
            continue
        if any(slot.material in swapped for slot in obj.material_slots):
            faces = sampler.cube(to_source(centre(obj)))
            if faces is not None:
                store(obj, faces)
                lit.append(obj)
    return len(lit)
