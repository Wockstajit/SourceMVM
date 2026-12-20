"""How large each map texture has to be for the take's camera.

A texture only needs as many texels as the camera ever spreads over the screen. For every map
triangle this measures how many texels per UV unit give `detail` texels per rendered pixel at
the closest the camera comes to it, and each image keeps the largest need of the triangles that
sample it. Occlusion is ignored, so a hidden surface near the camera still keeps its detail.
Geometry is never changed.
"""
import math

import numpy as np
from mathutils import kdtree

# The camera is never treated as closer to a surface than this, in metres.
NEAREST = 0.25
REFERENCE_WIDTH = 1920
WORLD = "world"


def camera_reach(frames, width):
    """Distinct camera positions and the pixels one metre spans at one metre, at the tightest zoom."""
    seen = {}
    for frame in frames:
        position = frame.position
        seen.setdefault((round(position.x * 4), round(position.y * 4), round(position.z * 4)), tuple(position))
    slope = min(frame.horizontal_slope for frame in frames)
    return list(seen.values()), max(width, REFERENCE_WIDTH) / (2 * slope)


def texture_sampling(node):
    """(UV map name or None for the default map, repeats) of an image node, (WORLD, repeats per
    metre) for a world projection, or None when its coordinates cannot be measured."""
    scale = 1.0
    socket = node.inputs.get('Vector')
    for _ in range(8):
        if socket is None or not socket.is_linked:
            return None, scale
        source = socket.links[0].from_node
        if "mvm_uv_map" in source:
            return source["mvm_uv_map"], scale * source["mvm_uv_repeat"]
        if "mvm_repeat_per_metre" in source:
            return WORLD, scale * source["mvm_repeat_per_metre"]
        if source.type == 'UVMAP':
            return source.uv_map or None, scale
        if source.type == 'TEX_COORD':
            return (None, scale) if socket.links[0].from_socket.name == 'UV' else None
        if source.type != 'MAPPING' or source.vector_type not in {'POINT', 'TEXTURE'}:
            return None
        factors = source.inputs['Scale']
        if factors.is_linked:
            return None
        largest = max(abs(value) for value in factors.default_value[:2])
        if source.vector_type == 'TEXTURE':
            smallest = min(abs(value) for value in factors.default_value[:2])
            if smallest < 1e-6:
                return None
            largest = 1.0 / smallest
        scale *= largest
        socket = source.inputs['Vector']
    return None


def material_samples(material):
    """{image: set of samplings, or None} for every image a material samples, node groups included."""
    found = {}
    trees, visited = [material.node_tree] if material.node_tree else [], set()
    while trees:
        tree = trees.pop()
        if tree in visited:
            continue
        visited.add(tree)
        for node in tree.nodes:
            if node.type == 'GROUP' and node.node_tree:
                trees.append(node.node_tree)
            elif node.type in {'TEX_IMAGE', 'TEX_ENVIRONMENT'} and node.image:
                sampling = texture_sampling(node) if node.type == 'TEX_IMAGE' else None
                if sampling is None or found.get(node.image, ()) is None:
                    found[node.image] = None
                else:
                    found.setdefault(node.image, set()).add(sampling)
    return found


def mesh_need(obj, cameras, pixels):
    """Per material slot: {UV map name: texels per UV unit needed, WORLD: texels per metre needed},
    each for coordinates that repeat once.

    The default UV map is also listed under None."""
    mesh = obj.data
    mesh.calc_loop_triangles()
    count = len(mesh.loop_triangles)
    if not count:
        return {}
    loops = np.empty(count * 3, np.int32)
    mesh.loop_triangles.foreach_get('loops', loops)
    corners = np.empty(count * 3, np.int32)
    mesh.loop_triangles.foreach_get('vertices', corners)
    slots = np.empty(count, np.int32)
    mesh.loop_triangles.foreach_get('material_index', slots)
    points = np.empty(len(mesh.vertices) * 3, np.float32)
    mesh.vertices.foreach_get('co', points)
    matrix = np.array(obj.matrix_world, np.float64)
    points = points.reshape(-1, 3).astype(np.float64) @ matrix[:3, :3].T + matrix[:3, 3]
    world = points[corners].reshape(-1, 3, 3)
    centers = world.mean(1)
    radius = np.linalg.norm(world - centers[:, None], axis=2).max(1)
    nearest = np.empty(count)
    for index, center in enumerate(centers):
        nearest[index] = cameras.find(center)[2]
    reach = pixels / np.maximum(nearest - radius, NEAREST)
    used = np.unique(slots)
    result = {int(slot): {WORLD: float(reach[slots == slot].max())} for slot in used}
    default = next((layer for layer in mesh.uv_layers if layer.active_render), None)
    for layer in mesh.uv_layers:
        uvs = np.empty(len(mesh.loops) * 2, np.float32)
        layer.uv.foreach_get('vector', uvs)
        flat = uvs.reshape(-1, 2).astype(np.float64)[loops].reshape(-1, 3, 2)
        density = np.zeros(count)
        for a, b in ((0, 1), (1, 2), (2, 0)):
            across = np.linalg.norm(flat[:, a] - flat[:, b], axis=1)
            along = np.linalg.norm(world[:, a] - world[:, b], axis=1)
            density = np.maximum(density, np.divide(along, across, out=np.zeros(count), where=across > 1e-9))
        need = reach * density
        for slot in used:
            value = float(need[slots == slot].max())
            result[int(slot)][layer.name] = value
            if layer == default:
                result[int(slot)][None] = value
    return result


def view_texture_needs(objects, frames, width, detail):
    """{image: side in pixels the take's camera needs}; None keeps the image as it is."""
    positions, pixels = camera_reach(frames, width)
    cameras = kdtree.KDTree(len(positions))
    for index, position in enumerate(positions):
        cameras.insert(position, index)
    cameras.balance()
    samples = {}
    needs = {}
    for obj in objects:
        if obj.type != 'MESH':
            continue
        slots = None
        for index, slot in enumerate(obj.material_slots):
            material = slot.material
            if material is None:
                continue
            if material not in samples:
                samples[material] = material_samples(material)
            if not samples[material]:
                continue
            if slots is None:
                slots = mesh_need(obj, cameras, pixels * detail)
            measured = slots.get(index)
            for image, samplings in samples[material].items():
                if needs.get(image, 0.0) is None:
                    continue
                if samplings is None:
                    needs[image] = None
                    continue
                need = needs.get(image, 0.0)
                if measured is not None:
                    for layer, repeat in samplings:
                        if repeat < 1e-6:
                            need = None
                            break
                        # One repeat of the texture covers 1/repeat of what the coordinates span, so it
                        # needs that much less. A UV map the mesh lacks reads one texel everywhere.
                        need = max(need, measured.get(layer, 0.0) / repeat)
                needs[image] = need
    return needs


def fitted_side(need, side, smallest=64):
    """The power-of-two side that holds `need` texels without exceeding the image's own side."""
    if need is None or need >= side:
        return side
    return min(side, max(smallest, 2 ** math.ceil(math.log2(max(need, 1.0)))))
