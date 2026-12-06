"""Use the authored Source HDR probe volumes that overlap the replay camera."""

from collections import defaultdict
from dataclasses import dataclass
import math
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory

import bpy
from mathutils import Matrix, Vector


PROBE_CLASSES = {'env_combined_light_probe_volume', 'env_light_probe_volume', 'env_cubemap_box'}
PROBE_RESOURCE = re.compile(r'(?:resource(?:_name)?:)?"(maps/[a-zA-Z0-9_/-]+\.vtex(?:_c)?)"')
PROBE_LIMIT = 4


@dataclass
class Probe:
    asset: tuple
    origin: Vector
    rotation: Matrix
    low: Vector
    high: Vector
    fade: Vector
    priority: tuple

    def influence(self, source_eye):
        point = self.rotation.transposed() @ (source_eye - self.origin)
        fraction = min(min(point[i] - self.low[i], self.high[i] - point[i]) / self.fade[i] for i in range(3))
        fraction = min(1, max(0, fraction))
        return fraction * fraction * (3 - 2 * fraction)


def authored_probes(metadata):
    from blender_take import authored_property

    def vector(value):
        components = value.split() if isinstance(value, str) else value
        values = tuple(float(component) for component in components)
        if len(values) != 3 or not all(math.isfinite(component) for component in values):
            raise ValueError("Invalid authored probe vector.")
        return Vector(values)

    probes = []
    for entity in metadata.get('environment', ()):
        if entity.get('kind') not in PROBE_CLASSES:
            continue
        raw_asset = entity.get('properties', {}).get('cubemaptexture', {}).get('value', '')
        if not isinstance(raw_asset, str):
            continue
        resource = PROBE_RESOURCE.fullmatch(raw_asset.replace('\\\\', '/').replace('\\', '/'))
        if resource is None:
            continue
        try:
            if authored_property(entity, 'startdisabled', False) in (True, "1"):
                continue
            index = int(authored_property(entity, 'array_index', -1))
            origin = vector(entity['origin'])
            pitch, yaw, roll = [math.radians(value) for value in vector(entity['angles'])]
            rotation = (Matrix.Rotation(yaw, 3, 'Z') @ Matrix.Rotation(pitch, 3, 'Y')
                        @ Matrix.Rotation(roll, 3, 'X'))
            low = vector(authored_property(entity, 'box_mins', (0, 0, 0)))
            high = vector(authored_property(entity, 'box_maxs', (0, 0, 0)))
            fade = vector(authored_property(entity, 'edge_fade_dists', (0, 0, 0)))
            level = int(authored_property(entity, 'indoor_outdoor_level', 0))
        except (ValueError, TypeError, KeyError, OverflowError):
            continue
        if index < 0 or any(high[axis] <= low[axis] for axis in range(3)):
            continue
        asset = (resource[1].removesuffix('_c') + '_c', index)
        # Authored zero fade would jump at a camera crossing. Smooth it across
        # eight Source units for the shot-wide Blender environment.
        fade = Vector(max(value, 8) for value in fade)
        probes.append(Probe(asset, origin, rotation, low, high, fade, (-level, math.prod(high - low), asset)))
    return sorted(probes, key=lambda probe: probe.priority)


def take_probe_weights(metadata, frames):
    from blender_take import SOURCE_TO_BLENDER, SOURCE_UNIT

    probes = authored_probes(metadata)
    transform = SOURCE_TO_BLENDER.transposed() * (1 / SOURCE_UNIT)
    coverage = defaultdict(float)
    weights = []
    for sample in frames:
        eye = transform @ sample.position
        mixed = defaultdict(float)
        available = 1.0
        for probe in probes:
            weight = available * probe.influence(eye)
            if weight > 0:
                mixed[probe.asset] += weight
                coverage[probe.asset] += weight
                available -= weight
                if available < 1e-5:
                    break
        weights.append(mixed)
    selected = sorted(coverage, key=lambda asset: (-coverage[asset], asset))[:PROBE_LIMIT]
    return {asset: [weights_at_frame.get(asset, 0) for weights_at_frame in weights] for asset in selected}


def extract_probe_images(package, converter, cache, selected):
    from blender_take import asset_input_stamp, stamp_key

    resources = defaultdict(set)
    for resource, index in selected:
        resources[resource].add(index)
    images = {}
    for resource, indices in resources.items():
        key = stamp_key([resource, *asset_input_stamp((package, converter))])
        target = cache / f"{package.stem}-probes-{key}"
        paths = {i: target / f"probe-{i:03}.exr" for i in indices}
        needed = {i for i, path in paths.items() if not path.is_file() or path.stat().st_size == 0}
        if needed:
            with TemporaryDirectory(dir=cache, prefix="probe-export-") as directory:
                command = [str(converter), "-i", str(package), "-f", resource, "-d", "-o", directory, "--quiet"]
                result = subprocess.run(command, capture_output=True, check=False)
                if result.returncode == 0:
                    stamp = re.escape(Path(resource).stem)
                    name = re.compile(stamp + r'_[fz](\d+)\.exr', re.IGNORECASE)
                    for file in Path(directory).rglob('*.exr'):
                        match = name.fullmatch(file.name)
                        if match and int(match[1]) in needed and file.stat().st_size:
                            index = int(match[1])
                            target.mkdir(parents=True, exist_ok=True)
                            file.replace(paths[index])
        images.update({(resource, i): path for i, path in paths.items() if path.is_file() and path.stat().st_size})
    return images


def animate_weights(output, weights):
    output.default_value = weights[0]
    if all(weight == weights[0] for weight in weights):
        return
    # Keep both edges of each hold so interpolation matches every exported tick.
    for index, value in enumerate(weights):
        if index in (0, len(weights) - 1) or value != weights[index - 1] or value != weights[index + 1]:
            output.default_value = value
            output.keyframe_insert(data_path='default_value', frame=index + 1)
    output.default_value = weights[0]


def add_probe_world(scene, images, weights):
    from blender_take import set_key_interpolation

    if scene.world is None:
        scene.world = bpy.data.worlds.new("Baked map environment")
        scene.world.use_nodes = True
        background = next(node for node in scene.world.node_tree.nodes if node.type == 'BACKGROUND')
        background.inputs['Strength'].default_value = 0
    elif scene.world.node_tree is None:
        scene.world.use_nodes = True
    tree = scene.world.node_tree
    output = next(node for node in tree.nodes if node.type == 'OUTPUT_WORLD' and node.is_active_output)
    surface = output.inputs['Surface']
    previous = surface.links[0].from_socket if surface.is_linked else None
    group = bpy.data.node_groups.new("Source baked reflection probes", 'ShaderNodeTree')
    group.interface.new_socket(name="Radiance", in_out='OUTPUT', socket_type='NodeSocketColor')
    combined = group.nodes.new('NodeGroupOutput')
    coords = group.nodes.new('ShaderNodeTexCoord')
    rotate = group.nodes.new('ShaderNodeVectorRotate')
    rotate.rotation_type = 'AXIS_ANGLE'
    rotate.inputs['Axis'].default_value = (0, 0, 1)
    # The probe array stores world-facing cubemaps, with the same exported
    # longitude convention as the Source2Viewer sky panoramas.
    rotate.inputs['Angle'].default_value = -math.pi / 2
    group.links.new(coords.outputs['Generated'], rotate.inputs['Vector'])
    color = None
    for number, (asset, image) in enumerate(images.items()):
        texture = group.nodes.new('ShaderNodeTexEnvironment')
        texture.label = f"Source cubemap {asset[1]}"
        texture.image = image
        weight = group.nodes.new('ShaderNodeValue')
        weight.label = f"Cubemap {asset[1]} influence"
        animate_weights(weight.outputs[0], weights[asset])
        multiply = group.nodes.new('ShaderNodeVectorMath')
        multiply.operation = 'SCALE'
        group.links.new(rotate.outputs['Vector'], texture.inputs['Vector'])
        group.links.new(texture.outputs['Color'], multiply.inputs[0])
        group.links.new(weight.outputs[0], multiply.inputs['Scale'])
        texture.location = (-340, -300 * number)
        weight.location = (-340, -300 * number - 235)
        multiply.location = (-50, -300 * number)
        if color is None:
            color = multiply.outputs['Vector']
        else:
            add = group.nodes.new('ShaderNodeVectorMath')
            add.operation = 'ADD'
            add.location = (170 + number * 160, -300 * number)
            group.links.new(color, add.inputs[0])
            group.links.new(multiply.outputs['Vector'], add.inputs[1])
            color = add.outputs['Vector']
    group.links.new(color, combined.inputs['Radiance'])
    for node, x in ((coords, -770), (rotate, -550), (combined, 230 + len(images) * 160)):
        node.location = (x, 0)
    set_key_interpolation(group)

    sample = tree.nodes.new('ShaderNodeGroup')
    sample.node_tree = group
    background = tree.nodes.new('ShaderNodeBackground')
    ray = tree.nodes.new('ShaderNodeLightPath')
    glossy = tree.nodes.new('ShaderNodeMixShader')
    add = tree.nodes.new('ShaderNodeAddShader')
    tree.links.new(sample.outputs['Radiance'], background.inputs['Color'])
    tree.links.new(ray.outputs['Is Glossy Ray'], glossy.inputs[0])
    tree.links.new(background.outputs['Background'], glossy.inputs[2])
    if previous is not None:
        tree.links.new(previous, add.inputs[0])
    tree.links.new(glossy.outputs[0], add.inputs[1])
    tree.links.new(add.outputs[0], surface)
    for node, position in ((sample, (-100, -420)), (ray, (110, -120)), (background, (110, -475)),
                           (glossy, (350, -150)), (add, (570, 100)), (output, (770, 100))):
        node.location = position
    scene.world.sun_threshold = 0
    scene['mvm_reflection_probe_count'] = len(images)


def add_map_reflections(scene, metadata, frames, package, converter, cache):
    weights = take_probe_weights(metadata, frames)
    if not weights:
        return 0
    exported = extract_probe_images(package, converter, cache, weights)
    images = {}
    for asset, path in exported.items():
        image = bpy.data.images.load(str(path), check_existing=True)
        if image.size[1] and image.size[0] == image.size[1] * 2:
            images[asset] = image
    if not images:
        raise ValueError("No equirectangular reflection probe image could be read for the selected range.")
    add_probe_world(scene, images, weights)
    return len(images)
