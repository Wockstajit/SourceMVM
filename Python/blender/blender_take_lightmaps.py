"""Transfer the installed map's baked irradiance using its authored triangle UVs."""

from pathlib import Path
import struct

import bpy
import numpy as np
from mathutils import Vector
from mathutils.geometry import barycentric_transform


UV_LAYER = "Source lightmap"
FACE_MASK = "source_lightmapped_face"
IRRADIANCE_GROUP = "Source baked irradiance"
GROUND_GROUP = "Source ground irradiance"
GROUND_LIGHT = "source_ground_light"


def triangle_keys(corners):
    # Match triangles independently of their winding or vertex order. Verify positions
    # again after lookup so a quantization or hash collision can't choose another face.
    grid = np.rint(corners / 0.01).astype(np.int64)
    order = np.lexsort((grid[:, :, 2], grid[:, :, 1], grid[:, :, 0]), axis=1)
    ordered = np.take_along_axis(grid, order[:, :, None], axis=1).reshape((-1, 9))
    hashes = np.full(len(corners), 14695981039346656037, dtype=np.uint64)
    for coordinate in ordered.T:
        hashes ^= coordinate.astype(np.uint64)
        hashes *= np.uint64(1099511628211)
    return hashes, order


def read_layout(file):
    """A lightmap layout file's atlas size, Source-space (N, 3, 3) triangle corners and their
    (N, 3, 2) atlas coordinates with a bottom-left origin."""
    with Path(file).open('rb') as stream:
        header = stream.read(28)
    if len(header) != 28:
        raise ValueError("The baked lightmap layout header is incomplete.")
    magic, width, height, pages, vertices, indices = struct.unpack('<8s5I', header)
    if (magic != b'MVMUV001' or not width or not height or pages != 1 or not vertices or not indices
            or indices % 3 or Path(file).stat().st_size != 28 + 24 * vertices + 4 * indices):
        raise ValueError("The map has an unsupported or incomplete baked lightmap layout.")
    source = np.memmap(file, mode='r', dtype='<f4', offset=28, shape=(2, vertices, 3))
    indices = np.memmap(file, mode='r', dtype='<u4', offset=28 + 24 * vertices, shape=(indices // 3, 3))
    if np.max(indices) >= vertices or not np.isfinite(source).all():
        raise ValueError("The baked lightmap layout contains an invalid triangle.")
    uvs = source[1][indices]
    if np.any(uvs[:, :, 2] != 0):
        raise ValueError("The map uses more than one baked lightmap page.")
    uvs = np.array(uvs[:, :, :2])
    uvs[:, :, 1] = 1 - uvs[:, :, 1]
    return (width, height), np.array(source[0][indices]), uvs


class LightmapLayout:
    def __init__(self, file):
        self.size, positions, uvs = read_layout(file)
        corners = positions[:, :, (1, 0, 2)] * (0.0254, -0.0254, 0.0254)
        hashes, order = triangle_keys(corners)
        by_key = np.argsort(hashes, kind='stable')
        self.keys = hashes[by_key]
        self.corners = np.take_along_axis(corners, order[:, :, None], axis=1)[by_key].astype(np.float32)
        self.uvs = np.take_along_axis(uvs, order[:, :, None], axis=1)[by_key]

    def match(self, corners, imported_uvs=None):
        keys, order = triangle_keys(corners)
        first = np.searchsorted(self.keys, keys, side='left')
        end = np.searchsorted(self.keys, keys, side='right')
        candidates = np.flatnonzero(end - first == 1)
        rows = first[candidates]
        sorted_corners = np.take_along_axis(corners[candidates], order[candidates, :, None], axis=1)
        same = np.max(np.abs(sorted_corners - self.corners[rows]), axis=(1, 2)) < 0.0005
        matches = candidates[same]
        matched_rows = rows[same]
        ambiguous_faces = []
        ambiguous_rows = []
        for face in np.flatnonzero(end - first > 1):
            # Adjacent surfaces can fall in the same position bucket. Some also
            # share the exact geometry but use different atlas charts.
            possible = np.arange(first[face], end[face])
            sorted_face = corners[face, order[face]]
            positions_match = np.max(np.abs(self.corners[possible] - sorted_face), axis=(1, 2)) < 0.0005
            possible = possible[positions_match]
            if len(possible) > 1 and imported_uvs is not None:
                hint = imported_uvs[face, order[face]]
                uv_match = np.max(np.abs(self.uvs[possible] - hint), axis=(1, 2)) < 0.00001
                if uv_match.any():
                    possible = possible[uv_match]
            if len(possible) and np.all(self.uvs[possible] == self.uvs[possible[0]]):
                ambiguous_faces.append(face)
                ambiguous_rows.append(possible[0])
        matches = np.concatenate((matches, np.asarray(ambiguous_faces, dtype=np.intp)))
        matched_rows = np.concatenate((matched_rows, np.asarray(ambiguous_rows, dtype=np.intp)))
        values = np.take_along_axis(self.uvs[matched_rows], np.argsort(order[matches], axis=1)[:, :, None], axis=1)
        return matches, values


def lightmap_material_group(image):
    group = bpy.data.node_groups.new(IRRADIANCE_GROUP, 'ShaderNodeTree')
    group.interface.new_socket(name="Diffuse colour", in_out='INPUT', socket_type='NodeSocketColor')
    metallic = group.interface.new_socket(name="Metallic", in_out='INPUT', socket_type='NodeSocketFloat')
    metallic.default_value = 0.0
    metallic.min_value = 0.0
    metallic.max_value = 1.0
    occlusion = group.interface.new_socket(name="Occlusion", in_out='INPUT', socket_type='NodeSocketFloat')
    occlusion.default_value = 1.0
    occlusion.min_value = 0.0
    occlusion.max_value = 1.0
    group.interface.new_socket(name="Irradiance", in_out='OUTPUT', socket_type='NodeSocketColor')
    source = group.nodes.new('NodeGroupInput')
    uv = group.nodes.new('ShaderNodeUVMap')
    uv.uv_map = UV_LAYER
    texture = group.nodes.new('ShaderNodeTexImage')
    texture.image = image
    texture.extension = 'CLIP'
    group.links.new(uv.outputs['UV'], texture.inputs['Vector'])
    occluded = group.nodes.new('ShaderNodeVectorMath')
    occluded.operation = 'SCALE'
    occluded.label = "Material occlusion"
    group.links.new(texture.outputs['Color'], occluded.inputs[0])
    group.links.new(source.outputs['Occlusion'], occluded.inputs['Scale'])
    nonmetal = group.nodes.new('ShaderNodeMath')
    nonmetal.operation = 'SUBTRACT'
    nonmetal.use_clamp = True
    nonmetal.label = "Dielectric diffuse share"
    nonmetal.inputs[0].default_value = 1.0
    group.links.new(source.outputs['Metallic'], nonmetal.inputs[1])
    diffuse_albedo = group.nodes.new('ShaderNodeVectorMath')
    diffuse_albedo.operation = 'SCALE'
    group.links.new(source.outputs['Diffuse colour'], diffuse_albedo.inputs[0])
    group.links.new(nonmetal.outputs[0], diffuse_albedo.inputs['Scale'])
    tint = group.nodes.new('ShaderNodeVectorMath')
    tint.operation = 'MULTIPLY'
    group.links.new(occluded.outputs['Vector'], tint.inputs[0])
    group.links.new(diffuse_albedo.outputs['Vector'], tint.inputs[1])
    mask = group.nodes.new('ShaderNodeAttribute')
    mask.attribute_name = FACE_MASK
    strength = group.nodes.new('ShaderNodeVectorMath')
    strength.operation = 'SCALE'
    group.links.new(tint.outputs['Vector'], strength.inputs[0])
    group.links.new(mask.outputs['Fac'], strength.inputs['Scale'])
    output = group.nodes.new('NodeGroupOutput')
    group.links.new(strength.outputs['Vector'], output.inputs['Irradiance'])
    for node, position in ((source, (-520, -30)), (uv, (-740, 230)), (texture, (-500, 230)),
                           (occluded, (-240, 230)), (nonmetal, (-340, -140)), (diffuse_albedo, (-160, -20)),
                           (tint, (40, 170)), (mask, (-160, -220)), (strength, (240, 170)), (output, (450, 170))):
        node.location = position
    return group


def add_sun_shadow_map(scene, sun, shadow_file, channel):
    group = bpy.data.node_groups.get(IRRADIANCE_GROUP)
    if group is None or sun.light_linking.receiver_collection is not None:
        return False
    nodes = group.nodes
    links = group.links
    atlas = next(n for n in nodes if n.type == 'TEX_IMAGE')
    image = bpy.data.images.load(str(shadow_file), check_existing=True)
    if tuple(image.size) != tuple(atlas.image.size):
        if image.users == 0:
            bpy.data.images.remove(image)
        print("SourceMVM: the baked sun shadow atlas does not match the lightmap size.", flush=True)
        return False
    image.colorspace_settings.name = 'Non-Color'
    image.alpha_mode = 'CHANNEL_PACKED'
    image["mvm_atlas"] = True  # Indexed by lightmap UVs, so it keeps its size.

    shadow = nodes.new('ShaderNodeTexImage')
    shadow.image = image
    shadow.label = "Source direct-light shadows"
    shadow.extension = 'EXTEND'
    shadow.location = (-540, -370)
    links.new(atlas.inputs['Vector'].links[0].from_socket, shadow.inputs['Vector'])
    mask = shadow.outputs['Alpha']
    if channel < 3:
        component = nodes.new('ShaderNodeSeparateColor')
        component.location = (-290, -410)
        links.new(shadow.outputs['Color'], component.inputs['Color'])
        mask = component.outputs[channel]

    visible = nodes.new('ShaderNodeMath')
    visible.operation = 'SUBTRACT'
    visible.label = "Baked sunlight visibility"
    visible.inputs[0].default_value = 1
    visible.use_clamp = True
    visible.location = (-90, -410)
    links.new(mask, visible.inputs[1])
    geometry = nodes.new('ShaderNodeNewGeometry')
    geometry.location = (-540, -680)
    incidence = nodes.new('ShaderNodeVectorMath')
    incidence.operation = 'DOT_PRODUCT'
    incidence.label = "Angle to authored sunlight"
    incidence.location = (-290, -650)
    incidence.inputs[1].default_value = (sun.matrix_world.to_3x3() @ Vector((0, 0, 1))).normalized()
    links.new(geometry.outputs['Normal'], incidence.inputs[0])
    facing = nodes.new('ShaderNodeMath')
    facing.operation = 'MAXIMUM'
    facing.inputs[1].default_value = 0
    facing.location = (-90, -650)
    links.new(incidence.outputs['Value'], facing.inputs[0])
    strength = nodes.new('ShaderNodeMath')
    strength.operation = 'MULTIPLY'
    strength.location = (120, -480)
    links.new(visible.outputs[0], strength.inputs[0])
    links.new(facing.outputs[0], strength.inputs[1])
    direct = nodes.new('ShaderNodeVectorMath')
    direct.operation = 'SCALE'
    direct.label = "Baked direct sunlight"
    direct.location = (340, -420)
    direct.inputs[0].default_value = tuple(component * sun.data.energy for component in sun.data.color)
    links.new(strength.outputs[0], direct.inputs['Scale'])
    combined = nodes.new('ShaderNodeVectorMath')
    combined.operation = 'ADD'
    combined.location = (520, 230)
    indirect_source = next((n.outputs['Vector'] for n in nodes if n.label == "Material occlusion"),
                           atlas.outputs['Color'])
    links.new(indirect_source, combined.inputs[0])
    links.new(direct.outputs['Vector'], combined.inputs[1])
    tint = next(n for n in nodes if n.type == 'VECT_MATH' and n.operation == 'MULTIPLY')
    links.new(combined.outputs['Vector'], tint.inputs[0])
    tint.location = (730, 230)
    next(n for n in nodes if n.type == 'VECT_MATH' and n.operation == 'SCALE'
         and n.inputs['Scale'].is_linked and n.inputs['Scale'].links[0].from_node.type == 'ATTRIBUTE').location = (940, 140)
    next(n for n in nodes if n.type == 'GROUP_OUTPUT').location = (1150, 140)

    # Suppress EEVEE's live Sun on lightmapped meshes. Newly added meshes and the
    # animated replay objects can still receive and cast Blender's live shadows.
    # The game lights a facing white surface to the Sun's brightness; Blender divides a Sun's
    # strength by pi first. The baked term above uses the game's value directly, so the live Sun
    # is raised to give models, trees and other unbaked surfaces the same sunlight.
    sun.data["mvm_source_brightness"] = sun.data.energy
    sun.data.energy *= float(np.pi)
    baked_receivers = bpy.data.collections.new("Static meshes using baked sunlight")
    for obj in scene.objects:
        if obj.type == 'MESH' and FACE_MASK in obj.data.attributes:
            baked_receivers.objects.link(obj)
    for member in baked_receivers.collection_objects:
        member.light_linking.link_state = 'EXCLUDE'
    sun.light_linking.receiver_collection = baked_receivers
    scene["mvm_sun_shadow_channel"] = channel
    return True


REPLAY_SUN = "Replay shadows on baked surfaces"
# Faint enough to leave the surfaces' own shading unchanged, and read back through Shader to RGB.
REPLAY_SUN_ENERGY = 0.002


def add_surface_detail(scene):
    """Restore local contrast on lightmapped meshes without baking a second sun."""
    group = bpy.data.node_groups.get(IRRADIANCE_GROUP)
    if not group or group.get("mvm_surface_detail"):
        return 0
    nodes, links = group.nodes, group.links
    incidence = next((n for n in nodes if n.label == "Angle to authored sunlight"), None)
    direct = next((n for n in nodes if n.label == "Baked direct sunlight"), None)
    if not incidence or not direct:
        return 0
    combined = next((link.to_node for link in direct.outputs["Vector"].links
                     if link.to_node.type == 'VECT_MATH' and link.to_node.operation == 'ADD'), None)
    if not combined or not combined.inputs[0].is_linked:
        return 0

    # The replay-shadow probe divides by the geometric cosine. Leave its denominator
    # alone and replace just the cosine used for the direct light on the surface.
    facing = next((link.to_node for link in incidence.outputs['Value'].links
                   if link.to_node.type == 'MATH' and link.to_node.operation == 'MAXIMUM'), None)
    if not facing:
        return 0
    target = next((link.to_socket for link in facing.outputs[0].links
                   if link.to_node.type == 'MATH' and link.to_node.operation == 'MULTIPLY'), None)
    if not target:
        return 0
    group.interface.new_socket(name="Surface normal", in_out='INPUT', socket_type='NodeSocketVector')
    source = nodes.new('NodeGroupInput')
    source.location = (-800, -1040)
    mapped = nodes.new('ShaderNodeVectorMath')
    mapped.operation = 'DOT_PRODUCT'
    mapped.label = "Surface relief in sunlight"
    mapped.location = (-565, -1040)
    mapped.inputs[1].default_value = incidence.inputs[1].default_value
    links.new(source.outputs["Surface normal"], mapped.inputs[0])
    gate = nodes.new('ShaderNodeMath')
    gate.operation = 'GREATER_THAN'
    gate.location = (-325, -860)
    links.new(facing.outputs[0], gate.inputs[0])
    gate.inputs[1].default_value = 0
    sunlight = nodes.new('ShaderNodeMath')
    sunlight.operation = 'MULTIPLY'
    sunlight.use_clamp = True
    sunlight.location = (-95, -895)
    links.new(gate.outputs[0], sunlight.inputs[0])
    links.new(mapped.outputs['Value'], sunlight.inputs[1])
    links.new(sunlight.outputs[0], target)

    # AO belongs on the indirect light. Leave direct visibility, plume shadows,
    # live specular, the sky and self-lit materials alone.
    indirect = combined.inputs[0].links[0].from_socket
    ao = nodes.new('ShaderNodeAmbientOcclusion')
    ao.label = "Local contact shadows"
    ao.location = (-180, 570)
    ao.samples = 4
    ao.inputs['Distance'].default_value = 0.80
    links.new(indirect, ao.inputs['Color'])
    links.new(source.outputs["Surface normal"], ao.inputs['Normal'])
    mix = nodes.new('ShaderNodeMixRGB')
    mix.label = "Contact strength"
    mix.location = (125, 500)
    mix.inputs[0].default_value = 0.72
    links.new(indirect, mix.inputs[1])
    links.new(ao.outputs['Color'], mix.inputs[2])
    links.new(mix.outputs[0], combined.inputs[0])

    count = 0
    for material in bpy.data.materials:
        tree = material.node_tree
        if not tree or material.library:
            continue
        for instance in [n for n in tree.nodes if n.type == 'GROUP' and n.node_tree == group]:
            shader = next((link.to_node for link in instance.outputs['Irradiance'].links
                           if link.to_node.type == 'BSDF_PRINCIPLED'), None)
            if not shader:
                shader = next((n for n in tree.nodes if n.type == 'BSDF_PRINCIPLED'), None)
            if shader and shader.inputs['Normal'].is_linked:
                normal = shader.inputs['Normal'].links[0].from_socket
                count += 1
            else:
                geometry = tree.nodes.new('ShaderNodeNewGeometry')
                geometry.location = (instance.location.x - 215, instance.location.y - 200)
                normal = geometry.outputs['Normal']
            tree.links.new(normal, instance.inputs['Surface normal'])
    group["mvm_surface_detail"] = True
    scene["mvm_sun_normal_materials"] = count
    return count


def add_replay_shadows(scene, sun, casters):
    """Let replayed models shadow the baked sunlight of the map surfaces.

    A faint copy of the Sun lights only those surfaces and is blocked only by `casters`. What a
    white diffuse surface receives from it, divided by what it would receive unblocked, is the
    shadow of the players and weapons, which multiplies the baked sunlight. Static shadows stay
    the lightmap's. Returns the number of casting objects."""
    group = bpy.data.node_groups.get(IRRADIANCE_GROUP)
    direct = None if group is None else next(
        (node for node in group.nodes if node.label == "Baked direct sunlight"), None)
    casters = [obj for obj in casters if obj.type == 'MESH']
    receivers = [obj for obj in scene.objects if obj.type == 'MESH' and FACE_MASK in obj.data.attributes]
    if direct is None or not casters or not receivers or bpy.data.lights.get(REPLAY_SUN):
        return 0
    nodes, links = group.nodes, group.links
    strength = direct.inputs['Scale'].links[0].from_socket
    facing = next(link.from_socket for link in strength.node.inputs[1].links)

    probe = bpy.data.lights.new(REPLAY_SUN, 'SUN')
    probe.energy = REPLAY_SUN_ENERGY
    probe.color = (1, 1, 1)
    probe.angle = sun.data.angle
    lamp = bpy.data.objects.new(REPLAY_SUN, probe)
    lamp.matrix_world = sun.matrix_world.copy()
    for collection in sun.users_collection:
        collection.objects.link(lamp)
    for name, members, attribute in (("Replayed shadow casters", casters, "blocker_collection"),
                                     ("Surfaces taking replay shadows", receivers, "receiver_collection")):
        collection = bpy.data.collections.new(name)
        for obj in members:
            collection.objects.link(obj)
        setattr(lamp.light_linking, attribute, collection)

    diffuse = nodes.new('ShaderNodeBsdfDiffuse')
    diffuse.inputs['Color'].default_value = (1, 1, 1, 1)
    received = nodes.new('ShaderNodeShaderToRGB')
    links.new(diffuse.outputs['BSDF'], received.inputs['Shader'])
    split = nodes.new('ShaderNodeSeparateColor')
    links.new(received.outputs['Color'], split.inputs['Color'])
    expected = nodes.new('ShaderNodeMath')
    expected.operation = 'MAXIMUM'
    expected.inputs[1].default_value = 0.001
    links.new(facing, expected.inputs[0])
    scaled = nodes.new('ShaderNodeMath')
    scaled.operation = 'MULTIPLY'
    scaled.inputs[1].default_value = REPLAY_SUN_ENERGY / np.pi
    links.new(expected.outputs[0], scaled.inputs[0])
    shadow = nodes.new('ShaderNodeMath')
    shadow.operation = 'DIVIDE'
    shadow.use_clamp = True
    shadow.label = "Replay model shadow"
    links.new(split.outputs[0], shadow.inputs[0])
    links.new(scaled.outputs[0], shadow.inputs[1])
    combined = nodes.new('ShaderNodeMath')
    combined.operation = 'MULTIPLY'
    links.new(strength, combined.inputs[0])
    links.new(shadow.outputs[0], combined.inputs[1])
    links.new(combined.outputs[0], direct.inputs['Scale'])
    base = strength.node.location
    for node, offset in ((diffuse, (-600, -650)), (received, (-420, -650)), (split, (-240, -650)),
                         (expected, (-420, -820)), (scaled, (-240, -820)), (shadow, (-60, -700)),
                         (combined, (120, -520))):
        node.location = (base.x + offset[0], base.y + offset[1])
    scene["mvm_replay_shadow_casters"] = len(casters)
    return len(casters)


def gltf_occlusion_socket(tree):
    """Return the source socket feeding glTF Material Output -> Occlusion, if linked."""
    for node in tree.nodes:
        if node.type == 'GROUP' and node.node_tree and 'glTF' in node.node_tree.name:
            occ = node.inputs.get('Occlusion')
            if occ and occ.is_linked:
                return occ.links[0].from_socket
    return None


def sync_irradiance_inputs(tree, shader, node):
    """Keep Diffuse colour, Metallic, Occlusion, and Surface normal matched to the Principled BSDF."""
    changed = False
    base = shader.inputs['Base Color']
    albedo = node.inputs.get('Diffuse colour')
    if albedo is not None:
        if base.is_linked:
            source = base.links[0].from_socket
            if not albedo.is_linked or albedo.links[0].from_socket != source:
                tree.links.new(source, albedo)
                changed = True
        elif albedo.is_linked or tuple(albedo.default_value) != tuple(base.default_value):
            for link in list(albedo.links):
                tree.links.remove(link)
            albedo.default_value = base.default_value
            changed = True
    metal_in = node.inputs.get('Metallic')
    if metal_in is not None:
        metal = shader.inputs['Metallic']
        if metal.is_linked:
            source = metal.links[0].from_socket
            if not metal_in.is_linked or metal_in.links[0].from_socket != source:
                tree.links.new(source, metal_in)
                changed = True
        elif metal_in.is_linked or abs(metal_in.default_value - metal.default_value) > 1e-6:
            for link in list(metal_in.links):
                tree.links.remove(link)
            metal_in.default_value = metal.default_value
            changed = True
    occ_in = node.inputs.get('Occlusion')
    if occ_in is not None:
        occ_source = gltf_occlusion_socket(tree)
        if occ_source is not None:
            if not occ_in.is_linked or occ_in.links[0].from_socket != occ_source:
                tree.links.new(occ_source, occ_in)
                changed = True
        elif occ_in.is_linked:
            for link in list(occ_in.links):
                tree.links.remove(link)
            occ_in.default_value = 1.0
            changed = True
    normal_in = node.inputs.get('Surface normal')
    if normal_in is not None:
        if shader.inputs['Normal'].is_linked:
            source = shader.inputs['Normal'].links[0].from_socket
            if not normal_in.is_linked or normal_in.links[0].from_socket != source:
                tree.links.new(source, normal_in)
                changed = True
        elif not normal_in.is_linked:
            geometry = tree.nodes.new('ShaderNodeNewGeometry')
            geometry.location = (node.location.x - 215, node.location.y - 200)
            tree.links.new(geometry.outputs['Normal'], normal_in)
            changed = True
    return changed


def apply_irradiance(material, group):
    if not material or not material.node_tree:
        return
    tree = material.node_tree
    shader = next((node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED'), None)
    if shader is None:
        return
    emission = shader.inputs['Emission Color']
    factor = shader.inputs['Emission Strength']
    if emission.links or factor.links or (factor.default_value > 0 and max(emission.default_value[:3]) > 0):
        return
    node = tree.nodes.new('ShaderNodeGroup')
    node.node_tree = group
    node.location = (shader.location.x - 195, shader.location.y - 430)
    sync_irradiance_inputs(tree, shader, node)
    tree.links.new(node.outputs['Irradiance'], emission)
    factor.default_value = 1


def sync_irradiance_albedo(materials):
    """Point baked light at each surface's final base color, metallic, occlusion and normal.

    Irradiance is applied early, before glass, paint layers and tints are rebuilt; a base color
    that changes afterwards would otherwise leave the emission using the old one, which turns
    rebuilt glass pale. Returns the number of corrected materials."""
    corrected = 0
    for material in materials:
        if not material or not material.node_tree:
            continue
        tree = material.node_tree
        shader = next((node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED'), None)
        if shader is None:
            continue
        changed = False
        for node in tree.nodes:
            if (node.type != 'GROUP' or not node.node_tree
                    or not node.node_tree.name.startswith((IRRADIANCE_GROUP, GROUND_GROUP, "Source probe irradiance"))):
                continue
            changed |= sync_irradiance_inputs(tree, shader, node)
        corrected += changed
    return corrected


def nearest_lightmap_uv(scene, depsgraph, center, normal, max_distance):
    # Overlay meshes sit just in front of the corresponding opaque surface, and
    # do not receive a separate lightmap chart. Sample that surface in world space.
    for direction in (-normal, normal):
        start = center - direction * 0.002
        for _ in range(6):
            reach = max_distance - (start - center).length
            if reach <= 0:
                break
            found, hit, surface_normal, index, obj, matrix = scene.ray_cast(depsgraph, start, direction,
                                                                            distance=reach)
            if not found:
                break
            mesh = obj.evaluated_get(depsgraph).data
            mask = mesh.attributes.get(FACE_MASK) if obj.type == 'MESH' else None
            uv = mesh.uv_layers.get(UV_LAYER) if mask else None
            if (uv and index >= 0 and abs(normal.dot(surface_normal)) > 0.8
                    and "_s_mesh_overlay" not in obj.name and mask.data[index].value > 0.5):
                polygon = mesh.polygons[index]
                points = [matrix @ mesh.vertices[vertex].co for vertex in polygon.vertices]
                coords = [Vector((*uv.uv[loop].vector, 0.0)) for loop in polygon.loop_indices]
                return barycentric_transform(hit, *points, *coords)[:2]
            start = hit + direction * 0.00002
    return None


def decal_surface_uv(scene, depsgraph, center, normal):
    direct = nearest_lightmap_uv(scene, depsgraph, center, normal, 0.06)
    if direct is not None:
        return direct
    # Trim and small props may use probes instead of lightmap charts. Keep the
    # decal local by sampling the nearby parallel wall or floor in this case.
    tangent = normal.orthogonal().normalized()
    bitangent = normal.cross(tangent)
    for distance in (0.15, 0.40):
        for direction in (tangent, -tangent, bitangent, -bitangent):
            coords = nearest_lightmap_uv(scene, depsgraph, center + distance * direction, normal, 0.09)
            if coords is not None:
                return coords
    return None


def transfer_decal_irradiance(scene, decals, materials):
    if not decals:
        return 0
    bpy.context.view_layer.update()
    depsgraph = bpy.context.evaluated_depsgraph_get()
    projected = 0
    for obj in decals:
        mesh = obj.data
        matrix = obj.matrix_world
        normals = matrix.to_3x3().inverted_safe().transposed()
        mask = mesh.attributes.get(FACE_MASK)
        samples = {}
        for polygon in mesh.polygons:
            if mask and mask.data[polygon.index].value > 0.5:
                continue
            normal = (normals @ polygon.normal).normalized()
            if not normal.length_squared:
                continue
            coords = decal_surface_uv(scene, depsgraph, matrix @ polygon.center, normal)
            if coords is not None:
                samples[polygon.index] = coords
        if not samples:
            continue
        if mesh.users > 1:
            mesh = obj.data = mesh.copy()
        uv = mesh.uv_layers.get(UV_LAYER) or mesh.uv_layers.new(name=UV_LAYER, do_init=False)
        mask = mesh.attributes.get(FACE_MASK) or mesh.attributes.new(FACE_MASK, 'FLOAT', 'FACE')
        for index, coords in samples.items():
            for loop in mesh.polygons[index].loop_indices:
                uv.uv[loop].vector = coords
            mask.data[index].value = 1.0
        materials.update(mesh.materials)
        projected += len(samples)
    return projected


def ground_irradiance_group(image, attribute_type='INSTANCER'):
    group = bpy.data.node_groups.new(GROUND_GROUP, 'ShaderNodeTree')
    group.interface.new_socket(name="Diffuse colour", in_out='INPUT', socket_type='NodeSocketColor')
    metallic = group.interface.new_socket(name="Metallic", in_out='INPUT', socket_type='NodeSocketFloat')
    metallic.default_value = 0.0
    metallic.min_value = 0.0
    metallic.max_value = 1.0
    occlusion = group.interface.new_socket(name="Occlusion", in_out='INPUT', socket_type='NodeSocketFloat')
    occlusion.default_value = 1.0
    occlusion.min_value = 0.0
    occlusion.max_value = 1.0
    group.interface.new_socket(name="Irradiance", in_out='OUTPUT', socket_type='NodeSocketColor')
    source = group.nodes.new('NodeGroupInput')
    sample = group.nodes.new('ShaderNodeAttribute')
    sample.attribute_type = attribute_type
    sample.attribute_name = GROUND_LIGHT
    texture = group.nodes.new('ShaderNodeTexImage')
    texture.image = image
    texture.extension = 'CLIP'
    group.links.new(sample.outputs['Vector'], texture.inputs['Vector'])
    occluded = group.nodes.new('ShaderNodeVectorMath')
    occluded.operation = 'SCALE'
    group.links.new(texture.outputs['Color'], occluded.inputs[0])
    group.links.new(source.outputs['Occlusion'], occluded.inputs['Scale'])
    nonmetal = group.nodes.new('ShaderNodeMath')
    nonmetal.operation = 'SUBTRACT'
    nonmetal.use_clamp = True
    nonmetal.inputs[0].default_value = 1.0
    group.links.new(source.outputs['Metallic'], nonmetal.inputs[1])
    diffuse_albedo = group.nodes.new('ShaderNodeVectorMath')
    diffuse_albedo.operation = 'SCALE'
    group.links.new(source.outputs['Diffuse colour'], diffuse_albedo.inputs[0])
    group.links.new(nonmetal.outputs[0], diffuse_albedo.inputs['Scale'])
    tint = group.nodes.new('ShaderNodeVectorMath')
    tint.operation = 'MULTIPLY'
    group.links.new(occluded.outputs['Vector'], tint.inputs[0])
    group.links.new(diffuse_albedo.outputs['Vector'], tint.inputs[1])
    # The third component says whether lightmapped ground was found under the instance.
    split = group.nodes.new('ShaderNodeSeparateXYZ')
    group.links.new(sample.outputs['Vector'], split.inputs[0])
    strength = group.nodes.new('ShaderNodeVectorMath')
    strength.operation = 'SCALE'
    group.links.new(tint.outputs['Vector'], strength.inputs[0])
    group.links.new(split.outputs['Z'], strength.inputs['Scale'])
    output = group.nodes.new('NodeGroupOutput')
    group.links.new(strength.outputs['Vector'], output.inputs['Irradiance'])
    for node, position in ((source, (-520, -30)), (sample, (-740, 230)), (texture, (-500, 230)),
                           (occluded, (-240, 230)), (nonmetal, (-340, -140)), (diffuse_albedo, (-160, -20)),
                           (tint, (40, 170)), (split, (-500, -260)), (strength, (240, 170)), (output, (450, 170))):
        node.location = position
    return group


def light_instances_from_ground(scene, instancers, materials):
    """Give point instancers the baked irradiance of the lightmapped surface under each point.

    Clutter has no lightmap charts of its own; the game lights it from the probes around it, and
    the ground it grows from is the closest baked value the map's lightmaps hold. The live Sun
    adds direct light, so only the irradiance atlas is sampled. Returns the number of lit points."""
    surface = bpy.data.node_groups.get(IRRADIANCE_GROUP)
    if surface is None or not instancers:
        return 0
    atlas = next(node for node in surface.nodes if node.type == 'TEX_IMAGE' and not node.label).image
    hidden = [(obj, obj.hide_viewport) for obj in instancers]
    for obj, _ in hidden:
        obj.hide_viewport = True
    lit = 0
    try:
        bpy.context.view_layer.update()
        depsgraph = bpy.context.evaluated_depsgraph_get()
        samples = []
        for obj in instancers:
            values = np.zeros((len(obj.data.vertices), 3), dtype=np.float32)
            for index, vertex in enumerate(obj.data.vertices):
                coords = nearest_lightmap_uv(scene, depsgraph, obj.matrix_world @ vertex.co + Vector((0, 0, 0.1)),
                                             Vector((0, 0, 1)), 0.6)
                if coords is not None:
                    values[index] = (coords[0], coords[1], 1.0)
                    lit += 1
            samples.append((obj, values))
    finally:
        for obj, state in hidden:
            obj.hide_viewport = state
    for obj, values in samples:
        attribute = obj.data.attributes.new(GROUND_LIGHT, 'FLOAT_VECTOR', 'POINT')
        attribute.data.foreach_set("vector", values.ravel())
    group = ground_irradiance_group(atlas)
    for material in materials:
        apply_irradiance(material, group)
    return lit


def replace_irradiance_group(node, group):
    """Preserve colour and PBR inputs plus all consumers across groups with different socket identifiers."""
    tree = node.id_data
    saved = {}
    for name in ("Diffuse colour", "Metallic", "Occlusion", "Surface normal"):
        sock = node.inputs.get(name)
        if sock is None:
            continue
        if sock.is_linked:
            saved[name] = sock.links[0].from_socket
        elif hasattr(sock, "default_value"):
            val = sock.default_value
            saved[name] = tuple(val) if hasattr(val, "__len__") else float(val)
    targets = [link.to_socket for link in node.outputs["Irradiance"].links]
    node.node_tree = group
    for name, value in saved.items():
        sock = node.inputs.get(name)
        if sock is None:
            continue
        if isinstance(value, bpy.types.NodeSocket):
            tree.links.new(value, sock)
        else:
            sock.default_value = value
    shader = next((n for n in tree.nodes if n.type == 'BSDF_PRINCIPLED'), None)
    if shader is not None:
        sync_irradiance_inputs(tree, shader, node)
    for target in targets:
        tree.links.new(node.outputs["Irradiance"], target)


def separate_prop_lighting(objects, group):
    """A prop can share a finish with a lightmapped wall but has no face mask or atlas UV.
    Keep the wall material intact and give the prop its own irradiance source."""
    variants = {}
    for obj in objects:
        if obj.type != 'MESH' or FACE_MASK in obj.data.attributes or GROUND_LIGHT not in obj:
            continue
        for slot in obj.material_slots:
            material = slot.material
            if not material or not material.node_tree:
                continue
            if material not in variants:
                variants[material] = None
                baked = next((node for node in material.node_tree.nodes if node.type == 'GROUP' and
                              node.node_tree and node.node_tree.name.startswith(IRRADIANCE_GROUP)), None)
                if baked:
                    variant = material.copy()
                    variant.name = material.name + " (prop)"
                    replace_irradiance_group(variant.node_tree.nodes[baked.name], group)
                    variants[material] = variant
            if variants[material]:
                slot.link = 'OBJECT'
                slot.material = variants[material]
    return sum(mat is not None for mat in variants.values())


def light_props_from_ground(scene, objects, image):
    """Give map props without lightmap charts the baked irradiance of the ground below them.

    The game lights them from light probes; without any ambient value they render nearly black.
    Materials shared with lightmapped surfaces keep their lightmaps. Returns the lit objects."""
    unlit = [obj for obj in objects
             if obj.type == 'MESH' and obj.data.polygons and "_s_mesh_overlay" not in obj.name
             and obj.data.attributes.get(FACE_MASK) is None]
    if not unlit:
        return 0
    bpy.context.view_layer.update()
    depsgraph = bpy.context.evaluated_depsgraph_get()
    samples = []
    for obj in unlit:
        corners = [obj.matrix_world @ Vector(corner) for corner in obj.bound_box]
        base = sum(corners, Vector()) / len(corners)
        base.z = min(corner.z for corner in corners) + 0.1
        coords = nearest_lightmap_uv(scene, depsgraph, base, Vector((0, 0, 1)), 4.0)
        if coords is not None:
            samples.append((obj, coords))
    if not samples:
        return 0
    group = ground_irradiance_group(image, 'OBJECT')
    materials = set()
    for obj, coords in samples:
        obj[GROUND_LIGHT] = (coords[0], coords[1], 1.0)
        materials.update(slot.material for slot in obj.material_slots if slot.material)
    for material in materials:
        apply_irradiance(material, group)
    separate_prop_lighting((obj for obj, _ in samples), group)
    return len(samples)


def light_models_from_ground(scene, objects, image, frames, held=()):
    """Give players, weapons and other replayed models the baked irradiance of the ground below
    them, following them over `frames`.

    The game lights them from light probes; with only the Sun their shaded sides turn black.
    Parts that share a root are lit together. `held` models, the first-person arms and weapon,
    take the ground below the scene camera. Returns the number of lit models."""
    models = {}
    for obj in objects:
        if obj.type != 'MESH' or not obj.data.polygons:
            continue
        root = obj
        while root.parent is not None:
            root = root.parent
        models.setdefault(root, []).append(obj)
    carried = [obj for obj in held if obj.type == 'MESH' and obj.data.polygons]
    if carried:
        models[None] = carried
    if not models:
        return 0
    current = scene.frame_current
    previous = {}
    last_base = {}
    recorded = {}
    for frame in frames:
        scene.frame_set(frame)
        depsgraph = bpy.context.evaluated_depsgraph_get()
        for root, parts in models.items():
            if root is None:
                if scene.camera is None:
                    continue
                # The camera is at eye height, about 1.6 m above the ground.
                base = scene.camera.matrix_world.translation - Vector((0, 0, 1.4))
            else:
                shown = [obj.evaluated_get(depsgraph) for obj in parts if not obj.hide_render]
                if not shown:
                    continue
                corners = [obj.matrix_world @ Vector(corner) for obj in shown for corner in obj.bound_box]
                low, high = (Vector(pick(corner[axis] for corner in corners) for axis in range(3))
                             for pick in (min, max))
                base = (low + high) / 2
                base.z = low.z + 0.15
            prev_pos = last_base.get(root)
            if prev_pos is not None and (base - prev_pos).length_squared < 0.0225:
                continue
            last_base[root] = base.copy()
            coords = nearest_lightmap_uv(scene, depsgraph, base, Vector((0, 0, 1)), 4.0)
            # Over a gap or an unlit surface the model keeps the light it last had.
            if coords is None:
                continue
            value = (coords[0], coords[1], 1.0)
            if previous.get(root) == value:
                continue
            previous[root] = value
            recorded.setdefault(root, []).append((frame, value))
    scene.frame_set(current)
    if not recorded:
        return 0
    materials = set()
    for root, entries in recorded.items():
        for obj in models[root]:
            for frame, value in entries:
                obj[GROUND_LIGHT] = value
                obj.keyframe_insert(data_path=f'["{GROUND_LIGHT}"]', frame=frame)
            animation = obj.animation_data
            for layer in animation.action.layers:
                for strip in layer.strips:
                    for curve in strip.channelbag(animation.action_slot).fcurves:
                        if GROUND_LIGHT in curve.data_path:
                            # Lightmap coordinates jump between charts, so never blend between samples.
                            for key in curve.keyframe_points:
                                key.interpolation = 'CONSTANT'
            materials.update(slot.material for slot in obj.material_slots if slot.material)
    group = ground_irradiance_group(image, 'OBJECT')
    for material in materials:
        apply_irradiance(material, group)
    return len(recorded)


def add_baked_irradiance(scene, layout_file, image_file, objects=None, frame=None):
    """Light the scene's map meshes from a baked atlas. For a separately placed world such as the
    3D skybox, pass its objects and the transform from the scene back into its own coordinates."""
    layout = LightmapLayout(layout_file)
    image = bpy.data.images.load(str(image_file), check_existing=True)
    if str(image_file).lower().endswith(".exr"):
        image.use_half_precision = True
    if tuple(image.size) != layout.size:
        raise ValueError("The baked irradiance atlas does not match the map's UV layout.")
    materials = set()
    decals = []
    total = 0
    for obj in scene.objects if objects is None else objects:
        if obj.type != 'MESH' or not obj.data.polygons:
            continue
        if "_s_mesh_overlay" in obj.name:
            decals.append(obj)
        mesh = obj.data
        sizes = np.empty(len(mesh.polygons), dtype=np.int32)
        mesh.polygons.foreach_get('loop_total', sizes)
        if len(mesh.loops) != 3 * len(sizes) or np.any(sizes != 3):
            continue
        points = np.empty(3 * len(mesh.vertices), dtype=np.float32)
        mesh.vertices.foreach_get('co', points)
        matrix = np.asarray(obj.matrix_world if frame is None else frame @ obj.matrix_world, dtype=np.float32)
        world = points.reshape((-1, 3)) @ matrix[:3, :3].T + matrix[:3, 3]
        indices = np.empty(len(mesh.loops), dtype=np.int32)
        mesh.loops.foreach_get('vertex_index', indices)
        imported_layer = mesh.uv_layers.get("UVMap.001")
        imported_uvs = None
        if imported_layer:
            imported_uvs = np.empty((len(sizes), 3, 2), dtype=np.float32)
            imported_layer.uv.foreach_get("vector", imported_uvs.ravel())
        match, coords = layout.match(world[indices.reshape((-1, 3))], imported_uvs)
        if not len(match):
            continue
        if mesh.users > 1:
            mesh = obj.data = mesh.copy()
        uv = mesh.uv_layers.new(name=UV_LAYER, do_init=False)
        coords_by_face = np.zeros((len(sizes), 3, 2), dtype=np.float32)
        coords_by_face[match] = coords
        uv.uv.foreach_set("vector", coords_by_face.ravel())
        mask = mesh.attributes.new(FACE_MASK, 'FLOAT', 'FACE')
        mask_by_face = np.zeros(len(sizes), dtype=np.float32)
        mask_by_face[match] = 1
        mask.data.foreach_set("value", mask_by_face)
        materials.update(mesh.materials)
        total += len(match)
    if not total:
        raise ValueError("The source lightmap UVs matched no triangles in the Blender map.")
    projected = transfer_decal_irradiance(scene, decals, materials)
    group = lightmap_material_group(image)
    for material in materials:
        apply_irradiance(material, group)
    props = light_props_from_ground(scene, list(scene.objects if objects is None else objects), image)
    if objects is None:
        scene["mvm_baked_lightmap_triangles"] = total
        scene["mvm_lit_decal_triangles"] = projected
        scene["mvm_ground_lit_props"] = props
    return total
