"""The map's distance fog, rebuilt on the exported materials.

CS2 mixes every lit surface toward env_gradient_fog's color and then toward env_cubemap_fog's
blurred sky, by amounts that grow with distance and fall with height. The formulas follow
ValveResourceFormat's fog shader for current CS2 lightmaps. Volumetric fog is not rebuilt.
"""
import math
from pathlib import Path

import bpy
import numpy as np

SOURCE_UNIT = 0.0254
FOG_GROUP = "Source map fog"
SKY_WIDTH = 64


def smallest(value):
    return min(max(value, 1e-4), 1.0)


def gradient_fog(entry, authored):
    """env_gradient_fog as the shader's scale, bias, exponents, linear color and opacity."""
    start, end = float(authored(entry, "fogstart", 0.0)), float(authored(entry, "fogend", 0.0))
    if start == end:
        return None
    height_start = float(authored(entry, "fogstartheight", 0.0))
    height_end = float(authored(entry, "fogendheight", 0.0))
    vertical = float(authored(entry, "fogverticalexponent", 0.0))
    if not authored(entry, "heightfog", True):
        height_start = height_end = vertical = 0.0
    height_scale, height_bias = 0.0, 1.0
    if height_start != height_end:
        height_scale = 1.0 / (height_start - height_end)
        height_bias = -height_end * height_scale
    strength = float(authored(entry, "fogstrength", 1.0))
    color = [value / 255.0 for value in authored(entry, "fogcolor", (255, 255, 255))[:3]]
    linear = [value / 12.92 if value <= 0.04045 else ((value + 0.055) / 1.055) ** 2.4 for value in color]
    scale = 1.0 / (end - start)
    return {"scale": scale, "bias": -start * scale, "exponent": float(authored(entry, "fogfalloffexponent", 1.0)),
            "height_scale": height_scale, "height_bias": height_bias, "height_exponent": vertical,
            "color": [value * strength for value in linear],
            "opacity": float(authored(entry, "fogmaxopacity", 1.0))}


def cubemap_fog(entry, authored):
    """env_cubemap_fog's distance and height terms."""
    start = float(authored(entry, "cubemapfogstartdistance", 0.0))
    end = float(authored(entry, "cubemapfogenddistance", 0.0))
    if start == end:
        return None
    height_scale, height_bias, height_exponent = 0.0, 1.0, 0.0
    if authored(entry, "cubemapheightfog", True):
        low = float(authored(entry, "cubemapfogheightstart", 0.0))
        high = float(authored(entry, "cubemapfogheightend",
                              low + float(authored(entry, "cubemapfogheightwidth", 0.0))))
        if low != high:
            height_scale = 1.0 / (low - high)
            height_bias = 1.0 - low * height_scale
            height_exponent = float(authored(entry, "cubemapfogheightexponent", 1.0))
    scale = 1.0 / (end - start)
    return {"scale": scale, "bias": -start * scale,
            "exponent": float(authored(entry, "cubemapfogfalloffexponent", 1.0)),
            "height_scale": height_scale, "height_bias": height_bias, "height_exponent": height_exponent,
            "opacity": float(authored(entry, "cubemapfogmaxopacity", 1.0))}


def gradient_amount(fog, distance, height):
    return (smallest(distance * fog["scale"] + fog["bias"]) ** fog["exponent"]
            * smallest(height * fog["height_scale"] + fog["height_bias"]) ** fog["height_exponent"]
            * fog["opacity"])


def cubemap_amount(fog, distance, height):
    across = max(distance * fog["scale"] + fog["bias"], 1e-4) ** fog["exponent"]
    up = max(height * fog["height_scale"] + fog["height_bias"], 1e-4) ** fog["height_exponent"]
    return min(across, 1.0) * min(up, 1.0) * fog["opacity"]


def blurred_sky(sky_file, destination=None):
    """The sky panorama averaged down to the blur CS2 reads for fog color."""
    from blender_take_stationary import load_pixels, save_irradiance

    destination = destination or Path(sky_file).with_name(Path(sky_file).stem + f"-fog{SKY_WIDTH}.exr")
    if not destination.is_file():
        pixels = np.asarray(load_pixels(sky_file), np.float32)
        height, width = pixels.shape[:2]
        columns, rows = min(SKY_WIDTH, width), min(SKY_WIDTH // 2, height)
        step_x, step_y = width // columns, height // rows
        blocks = pixels[:rows * step_y, :columns * step_x].reshape(rows, step_y, columns, step_x, -1)
        save_irradiance(blocks.mean((1, 3), dtype=np.float32), destination)
    return destination


class Graph:
    def __init__(self, tree):
        self.tree = tree

    def math(self, operation, first, second=None, clamp=False):
        node = self.tree.nodes.new('ShaderNodeMath')
        node.operation = operation
        node.use_clamp = clamp
        for socket, value in zip(node.inputs, (first, second)):
            if value is None:
                continue
            if isinstance(value, (int, float)):
                socket.default_value = value
            else:
                self.tree.links.new(value, socket)
        return node.outputs[0]

    def term(self, value, scale, bias, exponent, saturate_input):
        linear = self.math('ADD', self.math('MULTIPLY', value, scale), bias)
        floor = self.math('MAXIMUM', linear, 1e-4)
        if saturate_input:
            floor = self.math('MINIMUM', floor, 1.0)
        return self.math('MINIMUM', self.math('POWER', floor, exponent), 1.0)


def fog_group(gradient, cubemap, sky=None, sky_strength=1.0, sky_rotation=0.0, horizontal=False):
    """A shader group that fogs its Surface input as seen from the active camera."""
    tree = bpy.data.node_groups.new(FOG_GROUP, 'ShaderNodeTree')
    tree.interface.new_socket(name="Surface", in_out='INPUT', socket_type='NodeSocketShader')
    tree.interface.new_socket(name="Fogged", in_out='OUTPUT', socket_type='NodeSocketShader')
    graph = Graph(tree)
    source = tree.nodes.new('NodeGroupInput')
    result = tree.nodes.new('NodeGroupOutput')
    view = tree.nodes.new('ShaderNodeCameraData')
    geometry = tree.nodes.new('ShaderNodeNewGeometry')
    ray = tree.nodes.new('ShaderNodeLightPath')
    position = tree.nodes.new('ShaderNodeSeparateXYZ')
    incoming = tree.nodes.new('ShaderNodeSeparateXYZ')
    tree.links.new(geometry.outputs['Position'], position.inputs[0])
    tree.links.new(geometry.outputs['Incoming'], incoming.inputs[0])
    distance = graph.math('DIVIDE', view.outputs['View Distance'], SOURCE_UNIT)
    height = graph.math('DIVIDE', position.outputs['Z'], SOURCE_UNIT)
    across = distance
    if horizontal:
        slope = graph.math('MULTIPLY', incoming.outputs['Z'], incoming.outputs['Z'])
        across = graph.math('MULTIPLY', distance,
                            graph.math('SQRT', graph.math('SUBTRACT', 1.0, slope, clamp=True)))

    surface = source.outputs['Surface']

    def layer(surface, amount, color, strength, label):
        glow = tree.nodes.new('ShaderNodeEmission')
        glow.label = label
        if isinstance(color, (list, tuple)):
            glow.inputs['Color'].default_value = (*color, 1.0)
        else:
            tree.links.new(color, glow.inputs['Color'])
        glow.inputs['Strength'].default_value = strength
        mix = tree.nodes.new('ShaderNodeMixShader')
        mix.label = label
        tree.links.new(graph.math('MULTIPLY', amount, ray.outputs['Is Camera Ray']), mix.inputs[0])
        tree.links.new(surface, mix.inputs[1])
        tree.links.new(glow.outputs[0], mix.inputs[2])
        return mix.outputs[0]

    if gradient:
        near = graph.term(across, gradient["scale"], gradient["bias"], gradient["exponent"], True)
        up = graph.term(height, gradient["height_scale"], gradient["height_bias"],
                        gradient["height_exponent"], True)
        amount = graph.math('MULTIPLY', graph.math('MULTIPLY', near, up), gradient["opacity"])
        surface = layer(surface, amount, gradient["color"], 1.0, "Gradient fog")
    if cubemap and sky is not None:
        near = graph.term(distance, cubemap["scale"], cubemap["bias"], cubemap["exponent"], False)
        up = graph.term(height, cubemap["height_scale"], cubemap["height_bias"],
                        cubemap["height_exponent"], False)
        amount = graph.math('MULTIPLY', graph.math('MULTIPLY', near, up), cubemap["opacity"])
        toward = tree.nodes.new('ShaderNodeVectorMath')
        toward.operation = 'SCALE'
        toward.inputs['Scale'].default_value = -1.0
        tree.links.new(geometry.outputs['Incoming'], toward.inputs[0])
        rotation = tree.nodes.new('ShaderNodeVectorRotate')
        rotation.rotation_type = 'AXIS_ANGLE'
        rotation.inputs['Axis'].default_value = (0, 0, 1)
        rotation.inputs['Angle'].default_value = sky_rotation
        tree.links.new(toward.outputs[0], rotation.inputs['Vector'])
        panorama = tree.nodes.new('ShaderNodeTexEnvironment')
        panorama.label = "Blurred sky"
        panorama.image = sky
        tree.links.new(rotation.outputs[0], panorama.inputs['Vector'])
        surface = layer(surface, amount, panorama.outputs['Color'], sky_strength, "Sky cubemap fog")
    tree.links.new(surface, result.inputs['Fogged'])
    return tree


def fog_material(material, group):
    """Fog one material's visible surface, leaving its transparency as it was."""
    if not material.node_tree or "mvm_fog" in material or "mvm_overlay_blend" in material:
        # Overlays that only multiply the surface below take that surface's fog with it.
        return False
    tree = material.node_tree
    output = next((node for node in tree.nodes if node.type == 'OUTPUT_MATERIAL' and node.is_active_output), None)
    if output is None or not output.inputs['Surface'].is_linked:
        return False
    link = output.inputs['Surface'].links[0]
    node, surface = link.from_node, link.from_socket
    target = output.inputs['Surface']
    if node.type == 'MIX_SHADER' and node.label == "Source back faces" and node.inputs[2].is_linked:
        # Fog the front surface inside the switch that hides back faces from Cycles cameras.
        target = node.inputs[2]
        link = target.links[0]
        node, surface = link.from_node, link.from_socket
    if node.type == 'ADD_SHADER' and any(
            socket.is_linked and socket.links[0].from_node.type == 'BSDF_TRANSPARENT' for socket in node.inputs):
        # Additive effects only dim with fog in the game; tinting them would add light.
        return False
    if (node.type == 'MIX_SHADER' and node.inputs[1].is_linked
            and node.inputs[1].links[0].from_node.type == 'BSDF_TRANSPARENT' and node.inputs[2].is_linked):
        target = node.inputs[2]
        surface = target.links[0].from_socket
    elif node.type == 'BSDF_PRINCIPLED':
        alpha = node.inputs['Alpha']
        if alpha.is_linked or alpha.default_value < 1:
            clear = tree.nodes.new('ShaderNodeBsdfTransparent')
            clear.location = (node.location.x + 320, node.location.y - 420)
            mix = tree.nodes.new('ShaderNodeMixShader')
            mix.location = (node.location.x + 560, node.location.y - 200)
            if alpha.is_linked:
                tree.links.new(alpha.links[0].from_socket, mix.inputs['Fac'])
                tree.links.remove(alpha.links[0])
            else:
                mix.inputs['Fac'].default_value = alpha.default_value
            alpha.default_value = 1.0
            tree.links.new(clear.outputs[0], mix.inputs[1])
            tree.links.new(mix.outputs[0], target)
            target = mix.inputs[2]
    fog = tree.nodes.new('ShaderNodeGroup')
    fog.node_tree = group
    fog.location = (output.location.x - 200, output.location.y + 160)
    tree.links.new(surface, fog.inputs['Surface'])
    tree.links.new(fog.outputs['Fogged'], target)
    material["mvm_fog"] = "Source map fog"
    return True


def add_map_fog(scene, metadata, sky_file, sky_strength, authored, horizontal=False):
    """Fog every mesh material in the scene from the map's enabled fog entities."""
    def first(kind):
        return next((entry for entry in metadata.get("environment", ())
                     if entry["kind"] == kind and not authored(entry, "startdisabled", False)), None)

    entry = first("env_gradient_fog")
    gradient = gradient_fog(entry, authored) if entry else None
    entry = first("env_cubemap_fog")
    cubemap = cubemap_fog(entry, authored) if entry else None
    sky, rotation = None, 0.0
    if cubemap and sky_file:
        sky = bpy.data.images.load(str(blurred_sky(sky_file)), check_existing=True)
        environment = first("env_sky")
        rotation = math.radians(-90.0 - environment["angles"][1]) if environment else 0.0
    if not gradient and not sky:
        return 0
    group = fog_group(gradient, cubemap, sky, sky_strength, rotation, horizontal)
    materials = {slot.material for obj in scene.objects if obj.type == 'MESH'
                 for slot in obj.material_slots if slot.material}
    count = sum(fog_material(material, group) for material in sorted(materials, key=lambda item: item.name))
    scene["mvm_fogged_materials"] = count
    return count
