"""Import a compiled CS2 map's clutter (grass, leaves and debris) into Blender.

CS2 compiles clutter into the world nodes as lists of model instances (`m_clutterSceneObjects`):
the grass, leaves and debris that the map's painted surfaces scatter. The glTF map conversion
leaves it out. This module reads the instance lists from the installed map and places each model
with a Geometry Nodes instancer: one point per instance, carrying its rotation and scale.

The game only draws an instance while it is large enough on screen, and thins instances out as
they shrink. `drawn_instances` applies the same rule (as ported in Source 2 Viewer's clutter
culler) to every recorded camera, so the shot keeps what the game would have drawn in it.
"""

import json
import re
import subprocess
from pathlib import Path
from tempfile import NamedTemporaryFile

import bpy
import numpy as np
from mathutils import Vector


CLUTTER = re.compile(r"\bm_clutterSceneObjects\s*=")
TOKEN = re.compile(r'\s*(?:([\[\]{}=,])|resource(?:_name)?:"([^"]*)"|"((?:[^"\\]|\\.)*)"'
                   r'|([-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?)\b|([A-Za-z_][\w.]*))')
INDEX_VERSION = 2
NODE_GROUP = "SourceMVM clutter instances"


class _Reader:
    """Reads one KeyValues3 value from the text Source 2 Viewer prints for a resource block."""

    def __init__(self, text, position):
        self.text = text
        self.position = position

    def token(self):
        match = TOKEN.match(self.text, self.position)
        if not match or match.end() == self.position:
            raise ValueError(f"Unreadable clutter data near offset {self.position}.")
        self.position = match.end()
        symbol, resource, string, number, word = match.groups()
        if symbol:
            return 'symbol', symbol
        if resource is not None:
            return 'value', resource
        if string is not None:
            return 'value', string
        if number is not None:
            return 'value', float(number) if any(c in number for c in '.eE') else int(number)
        return 'value', {'true': True, 'false': False, 'null': None}.get(word, word)

    def value(self, token=None):
        kind, item = token or self.token()
        if kind == 'value':
            return item
        if item == '[':
            values = []
            while True:
                token = self.token()
                if token == ('symbol', ']'):
                    return values
                if token == ('symbol', ','):
                    continue
                values.append(self.value(token))
        if item == '{':
            values = {}
            while True:
                kind, key = self.token()
                if (kind, key) == ('symbol', '}'):
                    return values
                if kind != 'value' or self.token() != ('symbol', '='):
                    raise ValueError("Unreadable clutter object.")
                values[key] = self.value()
        raise ValueError(f"Unexpected {item!r} in clutter data.")


def parse_clutter(text):
    """The clutter objects of every world node in a DATA block dump."""
    objects = []
    for match in CLUTTER.finditer(text):
        for entry in _Reader(text, match.end()).value():
            positions = entry.get("m_instancePositions", [])
            count = len(positions)
            scales = entry.get("m_instanceScales", [])
            orientations = entry.get("m_InstanceOrientations32", [])
            tints = entry.get("m_instanceTintSrgb", [])
            model = entry.get("m_renderableModel")
            if not isinstance(model, str) or not count or len(scales) != count or len(orientations) != count:
                continue
            tiles = [[int(tile["m_nFirstInstance"]), int(tile["m_nLastInstance"])]
                     for tile in entry.get("m_tiles", [])]
            objects.append({
                "endCullSize": float(entry.get("m_flEndCullSize", 0.0)),
                "tiles": tiles or [[0, count]],
                "model": model,
                "materialGroup": entry.get("m_materialGroup", ""),
                "positions": [[float(c) for c in position[:3]] for position in positions],
                "scales": [float(scale) for scale in scales],
                "orientations": [int(value) & 0xFFFFFFFF for value in orientations],
                "tints": [[int(c) for c in tint[:3]] for tint in tints] if len(tints) == count else [],
            })
    return objects


def read_clutter(package, converter, index):
    """The clutter of an installed map, cached as JSON at index."""
    try:
        cached = json.loads(index.read_text(encoding="utf-8"))
        if cached.get("version") == INDEX_VERSION:
            return cached["objects"]
    except (FileNotFoundError, json.JSONDecodeError, AttributeError, KeyError):
        pass
    command = [str(converter), "-i", str(package), "-e", "vwnod_c", "-b", "DATA"]
    result = subprocess.run(command, capture_output=True, encoding="utf-8", errors="replace", check=False)
    if result.returncode:
        raise ValueError(f"Source 2 Viewer could not read the world nodes of {package.name}.")
    objects = parse_clutter(result.stdout)
    index.parent.mkdir(parents=True, exist_ok=True)
    with NamedTemporaryFile(mode="w", dir=index.parent, suffix=".tmp", encoding="utf-8", delete=False) as stream:
        staged = Path(stream.name)
        json.dump({"version": INDEX_VERSION, "objects": objects}, stream)
    try:
        staged.replace(index)
    finally:
        staged.unlink(missing_ok=True)
    return objects


def unpack_orientation(packed):
    """A clutter orientation: x in bits 0-10, y in 11-20 and z in 21-30, w rebuilt and signed by bit 31."""
    x = (packed & 0x7FF) * (2 / 2047) - 1
    y = ((packed >> 11) & 0x3FF) * (2 / 1023) - 1
    z = ((packed >> 21) & 0x3FF) * (2 / 1023) - 1
    w = max(0.0, 1 - min(0.999999, x * x + y * y + z * z)) ** 0.5
    return x, y, z, -w if packed & 0x80000000 else w


def thinning_hash(index):
    """The game's per-instance hash of an index within its tile, as a fraction below one."""
    value = (np.asarray(index, dtype=np.uint64) + 374761393) & 0xFFFFFFFF
    value = (668265263 * (((value << 17) | (value >> 15)) & 0xFFFFFFFF)) & 0xFFFFFFFF
    value = (2246822519 * (value ^ (value >> 15))) & 0xFFFFFFFF
    value = (3266489917 * (value ^ (value >> 13))) & 0xFFFFFFFF
    return (value ^ (value >> 16)) * 2.3283064e-10


def thinning(tiles, count):
    """How far each instance's screen size is lowered before the cull test, per unit of end cull size."""
    amount = np.zeros(count)
    for first, end in tiles:
        end = min(end, count)
        if end > first:
            index = np.arange(end - first)
            amount[first:end] = thinning_hash(index) * (index / (end - first)) * 0.5
    return amount


def drawn_instances(centers, radii, tiles, end_cull_size, cameras, padding, route_regions=()):
    """Which instances the game draws in at least one recorded camera, with the crop padding.

    cameras holds (position, rotation, horizontal_slope, vertical_slope) in Blender metres.
    Instances inside a route region (objects with low and high corners) are kept as well."""
    centers = np.asarray(centers, dtype=float).reshape(-1, 3)
    radii = np.asarray(radii, dtype=float)
    end_size = min(max(end_cull_size, 0.0), 1.0)
    threshold = end_size * (1 + thinning(tiles, len(centers)))
    keep = np.zeros(len(centers), dtype=bool)
    for position, rotation, horizontal, vertical in cameras:
        right, up, back = (np.array(rotation.col[axis]) for axis in range(3))
        offset = centers - np.array(position)
        depth = -(offset @ back)
        margin = padding + radii
        inside = -depth <= margin
        for axis, slope in ((right, horizontal), (up, vertical)):
            lateral = np.abs(offset @ axis)
            inside &= (lateral - depth * slope) / np.sqrt(1 + slope * slope) <= margin
        # The padding also lets the view move that much closer before an instance counts as too small.
        distance = np.maximum(np.linalg.norm(offset, axis=1) - padding, 0.0)
        size = np.ones(len(centers))
        far = distance > radii
        size[far] = np.minimum(radii[far] / (horizontal * distance[far]), 1.0)
        keep |= inside & (size >= threshold)
    for region in route_regions:
        low, high = np.array(region.low), np.array(region.high)
        keep |= np.all((centers + radii[:, None] >= low) & (centers - radii[:, None] <= high), axis=1)
    return keep


def model_sphere(objects):
    """Center and radius of a model template's mesh bounds, in its own space."""
    points = [obj.matrix_world @ Vector(corner) for obj in objects if obj.type == 'MESH' for corner in obj.bound_box]
    if not points:
        return Vector(), 0.0
    low = Vector(min(p[i] for p in points) for i in range(3))
    high = Vector(max(p[i] for p in points) for i in range(3))
    return (low + high) / 2, (high - low).length / 2


def share_materials(obj, shared):
    """Every clutter model imports its own copy of the same few materials; keep one of each."""
    for slot in obj.material_slots:
        material = slot.material
        vmat = material.get("vmat") if material is not None else None
        if vmat is None or "Name" not in vmat:
            continue
        first = shared.setdefault(vmat["Name"], material)
        if first != material:
            slot.material = first
            if not material.users:
                bpy.data.materials.remove(material)


def instancer_group():
    group = bpy.data.node_groups.get(NODE_GROUP)
    if group is not None:
        return group
    group = bpy.data.node_groups.new(NODE_GROUP, 'GeometryNodeTree')
    group.interface.new_socket("Geometry", in_out='INPUT', socket_type='NodeSocketGeometry')
    group.interface.new_socket("Model", in_out='INPUT', socket_type='NodeSocketCollection')
    group.interface.new_socket("Geometry", in_out='OUTPUT', socket_type='NodeSocketGeometry')
    nodes, links = group.nodes, group.links
    inputs = nodes.new('NodeGroupInput')
    inputs.location = (-600, 0)
    model = nodes.new('GeometryNodeCollectionInfo')
    model.transform_space = 'ORIGINAL'
    model.location = (-350, -150)
    rotation = nodes.new('GeometryNodeInputNamedAttribute')
    rotation.data_type = 'QUATERNION'
    rotation.inputs['Name'].default_value = "rotation"
    rotation.location = (-350, -350)
    scale = nodes.new('GeometryNodeInputNamedAttribute')
    scale.data_type = 'FLOAT'
    scale.inputs['Name'].default_value = "scale"
    scale.location = (-350, -500)
    instance = nodes.new('GeometryNodeInstanceOnPoints')
    instance.location = (-50, 0)
    outputs = nodes.new('NodeGroupOutput')
    outputs.location = (200, 0)
    links.new(inputs.outputs[0], instance.inputs['Points'])
    links.new(inputs.outputs[1], model.inputs['Collection'])
    links.new(model.outputs[0], instance.inputs['Instance'])
    links.new(rotation.outputs['Attribute'], instance.inputs['Rotation'])
    links.new(scale.outputs['Attribute'], instance.inputs['Scale'])
    links.new(instance.outputs[0], outputs.inputs[0])
    return group


def import_clutter(collection, objects, load_model, transform, select=None):
    """Place the clutter instances. load_model(resource) returns template objects, transform(values)
    turns (x, y, z, qx, qy, qz, qw, scale) in Source space into a Blender world matrix, and
    select(centers, radii, tiles, end_cull_size) returns which instances the shot needs.
    Returns the placed and total instance counts."""
    templates = bpy.data.collections.new("Clutter models")
    collection.children.link(templates)
    by_model = {}
    for entry in objects:
        by_model.setdefault((entry["model"], entry["materialGroup"]), []).append(entry)
    placed = total = 0
    materials = {}
    group = instancer_group()
    for (model, _), entries in sorted(by_model.items()):
        total += sum(len(entry["positions"]) for entry in entries)
        try:
            template_objects = load_model(model)
        except ValueError as error:
            print(f"SourceMVM: clutter model {model} unavailable: {error}", flush=True)
            continue
        if not template_objects:
            continue
        name = Path(model).stem
        name = re.sub(r"^n\d+_lr\d+_clutter\d+_", "", name)
        center, radius = model_sphere(template_objects)

        points, rotations, scales = [], [], []
        for entry in entries:
            matrices = []
            for position, scale, packed in zip(entry["positions"], entry["scales"], entry["orientations"]):
                x, y, z, w = unpack_orientation(packed)
                matrices.append(transform((*position, x, y, z, w, scale)))
            keep = [True] * len(matrices)
            if select is not None:
                keep = select([matrix @ center for matrix in matrices],
                              [radius * scale for scale in entry["scales"]], entry["tiles"], entry["endCullSize"])
            for matrix, wanted in zip(matrices, keep):
                if wanted:
                    location, rotation, size = matrix.decompose()
                    points.append(location)
                    rotations.append(rotation)
                    scales.append(size.x)
        if not points:
            for obj in template_objects:
                bpy.data.objects.remove(obj, do_unlink=True)
            continue
        template = bpy.data.collections.new(f"{name} model")
        templates.children.link(template)
        for obj in template_objects:
            for owner in list(obj.users_collection):
                owner.objects.unlink(obj)
            template.objects.link(obj)
            share_materials(obj, materials)
        mesh = bpy.data.meshes.new(f"{name} instances")
        mesh.vertices.add(len(points))
        mesh.vertices.foreach_set("co", [component for point in points for component in point])
        rotation_attribute = mesh.attributes.new("rotation", 'QUATERNION', 'POINT')
        rotation_attribute.data.foreach_set("value", [c for quaternion in rotations for c in quaternion])
        scale_attribute = mesh.attributes.new("scale", 'FLOAT', 'POINT')
        scale_attribute.data.foreach_set("value", scales)
        mesh.update()
        instancer = bpy.data.objects.new(name, mesh)
        instancer["source_model"] = model
        instancer["source_instances"] = len(points)
        collection.objects.link(instancer)
        modifier = instancer.modifiers.new("Clutter instances", 'NODES')
        modifier.node_group = group
        getattr(modifier.properties.inputs, group.interface.items_tree["Model"].identifier).value = template
        placed += len(points)
    # Keep the templates editable but out of the render; the instancers draw them.
    for layer in bpy.context.scene.view_layers:
        child = _layer_collection(layer.layer_collection, templates)
        if child is not None:
            child.exclude = True
    return placed, total


def _layer_collection(layer, collection):
    if layer.collection == collection:
        return layer
    for child in layer.children:
        found = _layer_collection(child, collection)
        if found is not None:
            return found
    return None
