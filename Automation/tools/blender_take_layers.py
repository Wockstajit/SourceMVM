"""Rebuild Source 2 layer-blend materials (csgo_environment_blend.vfx) in Blender.

The glTF conversion keeps only the first layer of a blend material and samples it with the
mesh's first UV set. The game paints up to three layers over each other with per-vertex blend
values, which the conversion stores in the `_TEXCOORD_4` attribute. This module rebuilds the
layers from the installed game textures, following the reference port of the shader in Source 2
Viewer (ValveResourceFormat): each layer's UV set and transform, color correction and tint mask,
height-band blending, how each layer combines with the layers below, seam borders, detail normals,
the facing-direction mask, the shared color overlay, layers projected along the world axes
(biplanar UV set), model tint and vertex color, and the painted wetness and puddles
(`blender_take_wetness`). `restore_environment_tint` applies the same tint rules to single-layer
environment materials.

Not rebuilt: the animated part of wetness (ripples and rain impacts); the seam bevel, which needs
screen-space derivatives; the widening of blend softness with distance, which needs the texture
mip level; layer ambient occlusion; and the normal and detail maps of projected layers, which stay
flat.
"""

from collections import namedtuple
import math
from pathlib import Path

import bpy
from mathutils import Matrix, Vector

from blender_take_wetness import (apply_water_normal, blend_darkening, wants_wetness, wetness_height, wetness_new,
                                  wetness_old)


SHADER = "csgo_environment_blend.vfx"
BLEND_VALUES = "_TEXCOORD_4"
# glTF texture coordinate sets as Blender names them on import
UV_MAPS = {1: "UVMap", 2: "UVMap.001"}
LUMA = Vector((0.2125, 0.7154, 0.0721))
UP = (0.0, 0.0, 1.0)

Carry = namedtuple("Carry", "weight difference signed_raw signed_carry under_height")
OldBlend = namedtuple("OldBlend", "weight below below_scale below_offset below_zero below_height "
                                  "above_delta above_scale above_offset above_zero softness mask_height")
Seam = namedtuple("Seam", "difference paint_mask height_scale softness weight mask_height tint_mask")


class Graph:
    """Shader math written like the original formulas: one node per operation, constants folded."""

    def __init__(self, tree):
        self.tree = tree
        self.count = 0
        self.uv_nodes = {}

    def node(self, kind, **settings):
        node = self.tree.nodes.new(kind)
        for key, value in settings.items():
            setattr(node, key, value)
        node.location = (220 * (self.count // 40), -150 * (self.count % 40))
        self.count += 1
        return node

    def set(self, socket, value):
        if isinstance(value, bpy.types.NodeSocket):
            self.tree.links.new(value, socket)
        else:
            socket.default_value = value

    # Scalars
    def math(self, operation, *values, clamp=False):
        node = self.node('ShaderNodeMath', operation=operation, use_clamp=clamp)
        for socket, value in zip(node.inputs, values):
            self.set(socket, value)
        return node.outputs[0]

    @staticmethod
    def constant(*values):
        return not any(isinstance(value, bpy.types.NodeSocket) for value in values)

    def add(self, a, b):
        if self.constant(a, b):
            return a + b
        if not isinstance(b, bpy.types.NodeSocket) and b == 0:
            return a
        if not isinstance(a, bpy.types.NodeSocket) and a == 0:
            return b
        return self.math('ADD', a, b)

    def sub(self, a, b):
        if self.constant(a, b):
            return a - b
        if not isinstance(b, bpy.types.NodeSocket) and b == 0:
            return a
        return self.math('SUBTRACT', a, b)

    def mul(self, a, b):
        if self.constant(a, b):
            return a * b
        for value, other in ((a, b), (b, a)):
            if not isinstance(value, bpy.types.NodeSocket):
                if value == 1:
                    return other
                if value == 0:
                    return 0.0
        return self.math('MULTIPLY', a, b)

    def div(self, a, b):
        if self.constant(a, b):
            return a / b if b else 0.0
        return self.math('DIVIDE', a, b)

    def max(self, a, b):
        return max(a, b) if self.constant(a, b) else self.math('MAXIMUM', a, b)

    def min(self, a, b):
        return min(a, b) if self.constant(a, b) else self.math('MINIMUM', a, b)

    def abs(self, a):
        return abs(a) if self.constant(a) else self.math('ABSOLUTE', a)

    def greater(self, a, b):
        return float(a > b) if self.constant(a, b) else self.math('GREATER_THAN', a, b)

    def sat(self, a):
        return min(1.0, max(0.0, a)) if self.constant(a) else self.math('ADD', a, 0.0, clamp=True)

    def mix(self, a, b, t):
        if self.constant(t) and t == 0:
            return a
        if self.constant(a, b, t):
            return a + (b - a) * t
        if self.constant(a, b):
            return self.add(a, self.mul(t, b - a))
        return self.add(a, self.mul(self.sub(b, a), t))

    def smoothstep(self, low, high, value):
        node = self.node('ShaderNodeMapRange', interpolation_type='SMOOTHSTEP')
        for index, item in enumerate((value, low, high, 0.0, 1.0)):
            self.set(node.inputs[index], item)
        return node.outputs[0]

    # Vectors
    def vector(self, operation, *values):
        node = self.node('ShaderNodeVectorMath', operation=operation)
        if operation == 'SCALE':
            self.set(node.inputs[0], values[0])
            self.set(node.inputs['Scale'], values[1])
        else:
            for socket, value in zip(node.inputs, values):
                self.set(socket, value)
        if operation in {'DOT_PRODUCT', 'LENGTH', 'DISTANCE'}:
            return node.outputs['Value']
        return node.outputs['Vector']

    def vscale(self, v, s):
        if self.constant(s) and s == 1:
            return v
        if self.constant(v, s):
            return tuple(component * s for component in v)
        return self.vector('SCALE', v, s)

    def vadd(self, a, b):
        return tuple(x + y for x, y in zip(a, b)) if self.constant(a, b) else self.vector('ADD', a, b)

    def vsub(self, a, b):
        return tuple(x - y for x, y in zip(a, b)) if self.constant(a, b) else self.vector('SUBTRACT', a, b)

    def vmul(self, a, b):
        return tuple(x * y for x, y in zip(a, b)) if self.constant(a, b) else self.vector('MULTIPLY', a, b)

    def vmix(self, a, b, t):
        if self.constant(t) and t == 0:
            return a
        return self.vadd(a, self.vscale(self.vsub(b, a), t))

    def normalize(self, v):
        return self.vector('NORMALIZE', v)

    def dot(self, a, b):
        return self.vector('DOT_PRODUCT', a, b)

    def vsat(self, v):
        return self.vector('MINIMUM', self.vector('MAXIMUM', v, (0.0, 0.0, 0.0)), (1.0, 1.0, 1.0))

    def separate(self, v):
        node = self.node('ShaderNodeSeparateXYZ')
        self.set(node.inputs[0], v)
        return tuple(node.outputs)

    def combine(self, x, y, z):
        node = self.node('ShaderNodeCombineXYZ')
        for socket, value in zip(node.inputs, (x, y, z)):
            self.set(socket, value)
        return node.outputs[0]

    # Inputs
    def uv(self, uv_set):
        if uv_set not in self.uv_nodes:
            self.uv_nodes[uv_set] = self.node('ShaderNodeUVMap', uv_map=UV_MAPS[uv_set]).outputs['UV']
        return self.uv_nodes[uv_set]

    def texture(self, image, coordinates, label):
        node = self.node('ShaderNodeTexImage', image=image, label=label)
        self.set(node.inputs['Vector'], coordinates)
        return node.outputs['Color'], node.outputs['Alpha']


def srgb_to_linear(channel):
    return channel / 12.92 if channel <= 0.04045 else ((channel + 0.055) / 1.055) ** 2.4


def luminance_rotation():
    """The rotation that takes the luminance axis onto Z, as the game's color matrices use it."""
    axis = LUMA.normalized()
    cross = axis.cross(Vector(UP))
    return Matrix.Rotation(math.atan2(cross.length, axis.dot(Vector(UP))), 3, cross.normalized())


def color_correct(contrast, saturation, brightness, average):
    """The game's contrast, brightness and saturation matrix as a linear part and an offset."""
    offset = Vector(average)
    linear = Matrix.Diagonal(Vector((brightness,) * 3)) * contrast
    shift = (offset - offset * contrast) * brightness
    weights = LUMA.normalized()
    rotation = luminance_rotation()
    saturate = (Matrix.Diagonal(Vector([1 / w for w in weights])) @ rotation.transposed()
                @ Matrix.Diagonal(Vector((saturation, saturation, 1.0))) @ rotation
                @ Matrix.Diagonal(weights))
    return saturate @ linear, saturate @ shift


def color_tint(tint):
    """The game's luminance-preserving tint (MatrixColorTint2 at full strength)."""
    rgb = Vector(tint)
    high = max(rgb)
    saturation = 0.0 if high == 0 else (high - min(rgb)) / high
    weights = LUMA.normalized()
    rotation = luminance_rotation()
    gray = rotation @ (Matrix.Diagonal(weights) @ rgb)
    desaturate = 1.0 - saturation
    keep = 1.0 - saturation * saturation
    middle = Matrix.Diagonal(Vector((desaturate, desaturate, keep)))
    middle_shift = Vector((gray.x - gray.x * desaturate, gray.y - gray.y * desaturate, (1.0 - keep) * gray.z))
    back = Matrix.Diagonal(Vector([1 / w for w in weights])) @ rotation.transposed()
    return back @ middle @ rotation @ Matrix.Diagonal(weights), back @ middle_shift


def is_identity(linear, shift):
    return (all(abs(linear[r][c] - (r == c)) < 1e-6 for r in range(3) for c in range(3))
            and all(abs(value) < 1e-6 for value in shift))


def apply_affine(graph, color, linear, shift):
    if is_identity(linear, shift):
        return color
    rows = [graph.dot(color, tuple(linear[r])) for r in range(3)]
    return graph.vadd(graph.combine(*rows), tuple(shift))


class Params:
    def __init__(self, vmat):
        self.ints = vmat.get("IntParams", {})
        self.floats = vmat.get("FloatParams", {})
        self.vectors = vmat.get("VectorParams", {})
        self.textures = vmat.get("TextureParams", {})

    def i(self, name, default=0):
        return int(self.ints.get(name, default))

    def f(self, name, default):
        return float(self.floats.get(name, default))

    def v(self, name, default):
        value = self.vectors.get(name)
        return tuple(float(x) for x in value[:len(default)]) if value is not None else default

    def t(self, name):
        value = self.textures.get(name)
        return value if isinstance(value, str) else None


def layer_coordinates(graph, uv_set, scale, rotation, center, offset, multiply=(1.0, 1.0)):
    """GetLayerTexCoord in the game's UV space, converted to and from Blender's flipped V."""
    uv = graph.uv(uv_set)
    (sx, sy), (cx, cy), (ox, oy), (kx, ky) = scale, center, offset, multiply

    def measured(socket):
        # Texture sizing reads how often these coordinates repeat the mesh UVs.
        socket.node["mvm_uv_map"] = UV_MAPS[uv_set]
        socket.node["mvm_uv_repeat"] = max(abs(kx * sx), abs(ky * sy))
        return socket

    if rotation % 360 == 0:
        return measured(graph.vector('MULTIPLY_ADD', uv, (kx * sx, ky * sy, 0.0),
                                     (kx * ox, 1.0 - ky * sy - ky * oy, 0.0)))
    u, v, _ = graph.separate(uv)
    x = graph.sub(graph.mul(u, sx), cx)
    y = graph.sub(graph.mul(graph.sub(1.0, v), sy), cy)
    angle = math.radians(rotation)
    c, s = math.cos(angle), math.sin(angle)
    tx = graph.add(graph.sub(graph.mul(x, c), graph.mul(y, s)), cx + ox)
    ty = graph.add(graph.add(graph.mul(x, s), graph.mul(y, c)), cy + oy)
    return measured(graph.combine(graph.mul(tx, kx), graph.sub(1.0, graph.mul(ty, ky)), 0.0))


Tint = namedtuple("Tint", "color amount vertex attribute")


def tint_chain(socket):
    """The constant and vertex color multiplications the glTF import places after a color texture.

    Returns the multiply nodes, the socket at their end, the constant factor and the vertex color
    attribute name (or None)."""
    nodes, factor, attribute = [], (1.0, 1.0, 1.0), None
    while len(socket.links) == 1:
        node, target = socket.links[0].to_node, socket.links[0].to_socket
        if not (node.type == 'MIX' and node.data_type == 'RGBA' and node.blend_type == 'MULTIPLY'
                and target.identifier == 'A_Color' and not node.inputs['Factor'].is_linked
                and node.inputs['Factor'].default_value == 1):
            break
        other = next(item for item in node.inputs if item.identifier == 'B_Color')
        if not other.is_linked:
            factor = tuple(a * b for a, b in zip(factor, other.default_value[:3]))
        else:
            source = other.links[0].from_node
            if source.type == 'ATTRIBUTE':
                name = source.attribute_name
            elif source.type == 'VERTEX_COLOR':
                name = source.layer_name
            else:
                break
            if attribute is not None:
                break
            attribute = name
        nodes.append(node)
        socket = next(item for item in node.outputs if item.identifier == 'Result_Color')
    return nodes, socket, factor, attribute


def model_tint(vmat, factor, attribute):
    """Separate the converted color factor into the game's model tint and material tint.

    The conversion bakes lerp(1, model tint, g_flModelTintAmount) times g_vColorTint into one
    multiplier. The game instead recolors toward the model tint's hue, less for pale tints."""
    p = Params(vmat)
    material = tuple(srgb_to_linear(c) for c in p.v("g_vColorTint", (1.0, 1.0, 1.0)))
    share = p.f("g_flModelTintAmount", 1.0)
    if share <= 0:
        return Tint((1.0, 1.0, 1.0), 0.0, material, attribute)
    color = tuple(min(1.0, max(0.0, (f / max(m, 1e-5) - (1 - share)) / share)) for f, m in zip(factor, material))
    amount = share * (1 - min(color))
    return Tint(color, amount if amount > 1e-3 else 0.0, material, attribute)


def vertex_color(graph, tint):
    """The painted vertex color (mixed in by its alpha) times the material tint."""
    if tint.attribute is None:
        return tint.vertex
    node = graph.node('ShaderNodeAttribute', attribute_type='GEOMETRY', attribute_name=tint.attribute)
    paint = graph.vmix((1.0, 1.0, 1.0), node.outputs['Color'], node.outputs['Alpha'])
    return graph.vmul(tint.vertex, paint)


def projected_coordinates(graph, scale, source_to_blender):
    """Coordinates projected along the world axis the surface faces most (the biplanar UV set).

    The game also crossfades into the second axis on slopes. Sampling each plane separately
    makes these shaders large enough to crash the GPU driver, so only the main axis is used."""
    geometry = graph.node('ShaderNodeNewGeometry')
    rows = source_to_blender.transposed()
    position = graph.vscale(graph.combine(*(graph.dot(geometry.outputs['Position'], tuple(rows[i]))
                                           for i in range(3))), 1 / 0.0254)
    x, y, z = graph.separate(graph.vmul(position, (-1 / 64, 1 / 64, -1 / 64)))
    nx, ny, nz = (graph.math('ABSOLUTE', graph.vector('DOT_PRODUCT', geometry.outputs['Normal'],
                                                     tuple(source_to_blender.col[axis]))) for axis in range(3))
    along_x = graph.greater(nx, graph.max(ny, nz))
    along_z = graph.greater(nz, graph.max(nx, ny))
    u = graph.mix(x, y, along_x)
    v = graph.mix(z, y, along_z)
    coordinates = graph.combine(graph.mul(u, scale[0]), graph.sub(1.0, graph.mul(v, scale[1])), 0.0)
    # Texture sizing reads how many times the texture repeats per metre.
    coordinates.node["mvm_repeat_per_metre"] = max(abs(scale[0]), abs(scale[1])) / (64 * 0.0254)
    return coordinates


def contrast_brightness(graph, value, contrast, brightness):
    if contrast == 1 and brightness == 1:
        return value
    return graph.sat(graph.mul(graph.add(graph.mul(graph.sub(value, 0.5), contrast), 0.5), brightness))


def layer_normal(graph, encoded, rotation, contrast):
    """A decoded layer normal in Blender's tangent frame, turned with its coordinates."""
    normal = graph.normalize(graph.vsub(graph.vscale(encoded, 2.0), (1.0, 1.0, 1.0)))
    if rotation % 360:
        # The game turns the normal by -rotation in its own UV frame; V is mirrored here.
        angle = math.radians(rotation)
        c, s = math.cos(angle), math.sin(angle)
        x, y, z = graph.separate(normal)
        normal = graph.combine(graph.sub(graph.mul(x, c), graph.mul(y, s)),
                               graph.add(graph.mul(x, s), graph.mul(y, c)), z)
    if contrast != 1:
        normal = graph.normalize(graph.vmix(UP, normal, contrast))
    return normal


Layer = namedtuple("Layer", "albedo tint_mask roughness normal height")


def sample_layer(graph, params, index, images, reflectivity, tint, source_to_blender):
    p, n = params, index
    uv_set = p.i(f"g_nUVSet{n}", 1)
    scale = p.v(f"g_vTexCoordScale{n}", (1.0, 1.0))
    rotation = p.f(f"g_flTexCoordRotation{n}", 0.0)
    if uv_set == 0:
        coordinates = projected_coordinates(graph, scale, source_to_blender)
    else:
        coordinates = layer_coordinates(graph, uv_set, scale, rotation, p.v(f"g_vTexCoordCenter{n}", (0.5, 0.5)),
                                        p.v(f"g_vTexCoordOffset{n}", (0.0, 0.0)))
    color, _ = graph.texture(images["color"], coordinates, f"Layer {n} color")
    height, _ = graph.texture(images["height"], coordinates, f"Layer {n} height and tint mask")
    encoded, rough = graph.texture(images["normal"], coordinates, f"Layer {n} normal and roughness")
    raw_height, tint_raw, _ = graph.separate(height)
    tint_mask = contrast_brightness(graph, tint_raw, p.f(f"g_fTintMaskContrast{n}", 1.0),
                                    p.f(f"g_fTintMaskBrightness{n}", 1.0))
    roughness = contrast_brightness(graph, rough, p.f(f"g_fTextureRoughnessContrast{n}", 1.0),
                                    p.f(f"g_fTextureRoughnessBrightness{n}", 1.0))

    contrast = p.f(f"g_fTextureColorContrast{n}", 1.0)
    saturation = p.f(f"g_fTextureColorSaturation{n}", 1.0)
    brightness = p.f(f"g_fTextureColorBrightness{n}", 1.0)
    average = (1.0, 1.0, 1.0)
    if contrast != 1:
        average = reflectivity(p.t(f"g_tColor{n}")) or average
    correct = color_correct(contrast, saturation, brightness, average)
    tint_linear, tint_shift = color_tint(p.v(f"g_vTextureColorTint{n}", (1.0, 1.0, 1.0)))
    # Tint first, then the correction, as the game multiplies the two matrices.
    tinted = (correct[0] @ tint_linear, correct[0] @ tint_shift + correct[1])
    corrected = apply_affine(graph, color, *correct) if p.i(f"g_nColorCorrectionMode{n}") == 1 else color
    adjusted = apply_affine(graph, color, *tinted)
    albedo = corrected if adjusted is corrected else graph.vmix(corrected, adjusted, tint_mask)
    if tint.amount and p.i(f"g_bModelTint{n}", 1):
        albedo = colorize(graph, albedo, tint.color, graph.mul(tint_mask, tint.amount))

    # A projected layer's normal needs the game's world-axis frame; it stays flat here.
    normal = UP if uv_set == 0 else layer_normal(graph, encoded, rotation, p.f(f"g_fTextureNormalContrast{n}", 1.0))
    detail = images.get("detail") if uv_set else None
    if detail is not None:
        detail_set = p.i(f"g_nDetailUVSet{n}", -1)
        inherited = scale if detail_set == -1 else (1.0, 1.0)
        detail_rotation = p.f(f"g_flDetailTexCoordRotation{n}", 0.0)
        detail_coordinates = layer_coordinates(
            graph, uv_set if detail_set == -1 else detail_set, p.v(f"g_vDetailTexCoordScale{n}", (1.0, 1.0)),
            detail_rotation, p.v(f"g_vDetailTexCoordCenter{n}", (0.5, 0.5)),
            p.v(f"g_vDetailTexCoordOffset{n}", (0.0, 0.0)), inherited)
        detail_color, _ = graph.texture(detail, detail_coordinates, f"Layer {n} detail normal")
        detail_normal = layer_normal(graph, detail_color, detail_rotation,
                                     p.f(f"g_fDetailTextureNormalContrast{n}", 1.0))
        normal = graph.normalize(graph.vsub(graph.vadd(normal, detail_normal), UP))
    return Layer(albedo, tint_mask, roughness, normal, raw_height)


def blend_band_weight(graph, difference, factor, raw_height, softness, mask_with_height):
    g = graph
    softness = g.max(softness, 1e-4)
    quarter = g.mul(softness, 0.25)
    edge = g.add(0.02, quarter)
    crossfade = g.sat(g.add(0.5, g.div(difference, g.mul(softness, 2.0))))
    high = g.sat(g.div(g.sub(g.sat(g.add(g.add(factor, g.mul(difference, 0.1)), 0.2)), g.sub(0.98, quarter)), edge))
    crossfade = g.mix(crossfade, 1.0, high)
    low = g.sat(g.div(g.sub(edge, g.sat(g.sub(g.add(factor, g.mul(difference, 0.05)), 0.05))), edge))
    crossfade = g.mix(crossfade, 0.0, low)
    return g.sat(g.mul(g.mul(crossfade, g.mix(0.5, raw_height, mask_with_height)), 2.0))


def blend_layer(graph, below, factor, raw_height, zero, scale, softness, influence, mask_with_height):
    """BlendLayer: weighs one layer against the height of everything below it."""
    g = graph
    painted = g.greater(factor, 0.0)
    signed = g.sub(g.mul(factor, 2.0), 1.0)
    height = g.add(g.add(g.mul(g.sub(raw_height, zero), scale), signed), g.max(below.signed_raw, 0.0))
    difference = g.sub(height, g.mix(below.signed_carry, below.under_height, influence))
    weight = g.mul(blend_band_weight(g, difference, factor, raw_height, softness, mask_with_height), painted)
    shown = g.mul(weight, g.greater(weight, 0.05))
    return Carry(weight, g.mul(difference, painted), g.mul(signed, painted), g.mul(signed, shown),
                 g.mix(below.under_height, g.max(below.under_height, height), shown))


def scale_difference(graph, scale, softness):
    difference = graph.sub(scale, softness)
    return graph.add(difference, graph.mul(graph.math('COMPARE', difference, 0.0, 0.0), 1e-4))


def painted_above_offset(graph, below_zero, below_scale, above_zero, above_scale, softness, factor):
    g = graph
    low = g.sub(g.sub(g.mul(-1.0, g.mul(below_zero, below_scale)), g.mul(g.sub(1.0, above_zero), above_scale)),
                softness)
    high = g.add(g.mul(g.sub(1.0, below_zero), below_scale), g.mul(above_zero, above_scale))
    return g.mix(low, high, factor)


def old_blend(graph, heights, scales, zeros, factor, softness_below, softness, mask_with_height):
    """GetOldBlend: the band-overlap blend of layer 2 over layer 1."""
    g = graph
    scale_below = g.add(scales[0], softness_below)
    scale_above = g.add(scales[1], softness)
    difference = scale_difference(g, scales[1], softness)
    below = g.mul(g.sub(heights[0], zeros[0]), scale_below)
    offset = painted_above_offset(g, zeros[0], scale_below, zeros[1], scale_above, softness, factor)
    above = g.add(g.mul(g.sub(heights[1], zeros[1]), difference), offset)
    top = g.max(below, above)
    weight_below = g.max(g.add(g.sub(below, top), softness), 0.0)
    weight_above = g.max(g.add(g.sub(above, top), softness), 0.0)
    mask_height = g.mix(0.5, heights[1], mask_with_height)
    weight = g.sat(g.mul(g.mul(g.div(weight_above, g.add(g.add(weight_below, 1e-4), weight_above)), mask_height), 2.0))
    return OldBlend(weight, g.sub(heights[0], zeros[0]), scale_below, 0.0, zeros[0], below,
                    g.sub(heights[1], zeros[1]), difference, offset, zeros[1], softness, mask_height)


def old_blend3(graph, lower, raw_height, scale, zero, factor, softness, mask_with_height):
    """GetOldBlend3: layer 3 measured against layers 1 and 2 together."""
    g = graph
    scale_above = g.add(scale, softness)
    difference = scale_difference(g, scale, softness)
    offset = painted_above_offset(g, lower.below_zero, lower.below_scale, zero, scale_above, softness, factor)
    above = g.add(g.mul(g.sub(raw_height, zero), difference), offset)
    height1 = lower.below_height
    height2 = g.mul(lower.above_delta, lower.above_scale)
    present = g.greater(lower.weight, 0.05)
    height_lower = g.mix(height1, g.mix(height1, height2, lower.weight), present)
    top = g.max(height_lower, above)
    w1 = g.max(g.add(g.sub(height1, top), softness), 0.0)
    w2 = g.max(g.add(g.sub(g.add(height2, lower.above_offset), top), softness), 0.0)
    w3 = g.max(g.add(g.sub(above, top), softness), 0.0)
    mask_height = g.mix(0.5, raw_height, mask_with_height)
    weight = g.sat(g.mul(g.mul(g.div(w3, g.add(g.add(g.add(w1, 1e-4), w2), w3)), mask_height), 2.0))
    return OldBlend(weight, g.mix(lower.below, lower.above_delta, lower.weight),
                    g.mix(lower.below_scale, lower.above_scale, lower.weight),
                    g.mul(g.mul(lower.above_offset, lower.weight), present), lower.below_zero, height_lower,
                    g.sub(raw_height, zero), difference, offset, zero, softness, mask_height)


def old_normal_gate(graph, blend):
    g = graph
    return g.sat(g.sub(g.add(g.add(g.mul(blend.above_delta, blend.above_scale), blend.above_offset), blend.above_zero),
                       blend.below_height))


def paint_transition(graph, factor, k):
    return graph.mul(graph.sat(graph.mul(factor, k)), graph.sat(graph.mul(graph.sub(1.0, factor), k)))


def colorize(graph, albedo, tint, amount):
    g = graph
    tint_norm = Vector([max(channel, 0.001) for channel in tint]).normalized()
    luma = g.dot(albedo, tuple(LUMA))
    tinted = g.min(g.div(luma, LUMA.dot(tint_norm)), g.mul(luma, 3.0 * max(tint)))
    return g.vsat(g.vmix(albedo, g.vscale(tuple(tint_norm), tinted), amount))


def border_params(params, n):
    p = params
    tint = tuple(srgb_to_linear(channel) for channel in p.v(f"g_vBorderTint{n}", (1.0, 1.0, 1.0)))
    return dict(spread=p.f(f"g_flBorderSpread{n}", 0.1), softness=p.f(f"g_flBorderSoftness{n}", 0.1),
                offset=p.f(f"g_flBorderOffset{n}", 0.0), tint=tint,
                amount=p.v(f"g_vBorderLayerAmount{n}", (1.0, 0.0)), tint_mask=p.i(f"g_bBorderTintMask{n}") == 1,
                mode=p.i(f"F_BORDER_BLEND_MODE_{n}"), roughness=p.i(f"F_BORDER_ROUGHNESS_{n}") == 1,
                roughness_value=p.f(f"g_fBorderRoughness{n}", 0.5))


def border_sides(graph, lower, upper, lower_rough, upper_rough, amounts, mask, border):
    g = graph
    weights = [g.mul(amount, mask) for amount in amounts]
    tint = border["tint"]
    if border["mode"] == 3:
        lower = g.vmix(lower, colorize(g, lower, tint, mask), amounts[0])
        upper = g.vmix(upper, colorize(g, upper, tint, mask), amounts[1])
    elif border["mode"] == 1:
        lower = g.vmix(lower, tint, weights[0])
        upper = g.vmix(upper, tint, weights[1])
    else:
        factor = tuple(channel * 2.0 for channel in tint) if border["mode"] == 2 else tint
        lower = g.vmul(lower, g.vmix((1.0, 1.0, 1.0), factor, weights[0]))
        upper = g.vmul(upper, g.vmix((1.0, 1.0, 1.0), factor, weights[1]))
    if border["roughness"]:
        lower_rough = g.mix(lower_rough, border["roughness_value"], weights[0])
        upper_rough = g.mix(upper_rough, border["roughness_value"], weights[1])
    return lower, upper, lower_rough, upper_rough


def seam_band(graph, difference, spread, softness, spread_param):
    g = graph
    band = g.sub(1.0, g.smoothstep(g.sub(spread, softness), g.add(spread, softness), g.abs(difference)))
    return g.mul(band, g.sub(1.0, g.sat(g.mul(g.div(softness, spread_param), 0.01))))


def blend_border(graph, lower, upper, lower_rough, upper_rough, seam, border):
    """ApplyBlendBorder of the new blending: both sides take the same amount."""
    g = graph
    if border["spread"] <= 0:
        return lower, upper, lower_rough, upper_rough
    spread = g.mul(g.mul(border["spread"], seam.height_scale), seam.paint_mask)
    softness = g.add(seam.softness, border["softness"])
    amount = g.mul(g.mul(seam_band(g, g.add(seam.difference, border["offset"]), spread, softness, border["spread"]),
                         g.sat(g.mul(seam.paint_mask, g.mix(4.0, 1.0, g.sat(g.mul(softness, 0.5)))))),
                   g.mix(g.sat(g.mul(g.mul(border["amount"][0], seam.mask_height), 2.0)),
                         g.sat(g.mul(g.mul(border["amount"][1], seam.mask_height), 2.0)), seam.weight))
    mask = seam.tint_mask if border["tint_mask"] else 1.0
    return border_sides(g, lower, upper, lower_rough, upper_rough, (amount, amount), mask, border)


def old_blend_border(graph, lower, upper, lower_rough, upper_rough, blend, factor, tint_mask, border):
    """ApplyOldBlendBorder: each side takes its own share of the overlap."""
    g = graph
    paint = paint_transition(g, factor, 10.0)
    below = g.add(g.mul(blend.below, g.add(blend.below_scale, border["softness"])), blend.below_offset)
    above = g.sub(g.add(g.mul(blend.above_delta, g.sub(blend.above_scale, border["softness"])), blend.above_offset),
                  border["softness"])
    above_grown = g.add(above, g.mul(border["spread"] + border["offset"], paint))
    below_grown = g.add(below, g.mul(border["spread"] - border["offset"], paint))
    shift = g.add(blend.softness, border["softness"])

    def overlap(a, b):
        limit = g.sub(g.max(a, b), shift)
        return g.max(0.0, g.sub(a, limit)), g.max(0.0, g.sub(b, limit))

    above_x, above_y = overlap(below, above_grown)
    below_x, below_y = overlap(below_grown, above)
    above_share = g.div(above_y, g.add(g.add(above_x, 0.001), above_y))
    biased = g.add(below_x, 0.001)
    amount = g.mul(above_share, g.div(biased, g.add(biased, below_y)))
    amounts = [g.mul(amount, g.sat(g.mul(g.mul(side, blend.mask_height), 2.0))) for side in border["amount"]]
    mask = tint_mask if border["tint_mask"] else 1.0
    return border_sides(g, lower, upper, lower_rough, upper_rough, amounts, mask, border)


def combine_normal(graph, lower, upper, weight, combine, replace):
    g = graph
    if combine:
        folded = g.normalize(g.vsub(g.vadd(lower, upper), UP))
        lower = g.vmix(lower, folded, g.mul(weight, combine))
    return g.vmix(lower, upper, g.mul(weight, replace))


def combine_color(graph, lower, upper, weight, overlay, replace):
    g = graph
    if overlay > 0:
        encoded = g.vector('MAXIMUM', g.vsub(g.vscale(g.vector('POWER', g.vsat(upper), (1 / 2.4,) * 3), 1.055),
                                             (0.055,) * 3), (0.0, 0.0, 0.0))
        lower = g.vmul(lower, g.vmix((1.0, 1.0, 1.0), g.vscale(encoded, 2.0), g.mul(weight, overlay)))
    return g.vmix(lower, upper, g.mul(weight, replace))


def combine_roughness(graph, lower, upper, weight, combine, replace):
    g = graph
    if combine:
        lower = g.mul(lower, g.add(1.0, g.mul(g.mul(g.sub(upper, lower), 2.0), g.mul(weight, combine))))
    return g.mix(lower, upper, g.mul(weight, replace))


def world_normal(graph, tangent_normal):
    node = graph.node('ShaderNodeNormalMap', uv_map=UV_MAPS[1])
    graph.set(node.inputs['Color'], graph.vadd(graph.vscale(tangent_normal, 0.5), (0.5, 0.5, 0.5)))
    return node.outputs['Normal']


def facing_mask(graph, params, n, tangent_normal, source_to_blender):
    """GetFacingDirectionMask: fades a layer's paint by how far the surface turns from a direction."""
    g, p = graph, params
    direction = Vector(p.v(f"g_vFacingDirection{n}", UP))
    if direction.z == 0:
        direction.z = 0.0001
    direction = (source_to_blender @ direction.normalized()).normalized()
    geometric = g.node('ShaderNodeNewGeometry').outputs['Normal']
    surface = g.vmix(geometric, world_normal(g, tangent_normal),
                     p.f(f"g_vFacingDirectionMaskNormalMapStrength{n}", 1.0))
    facing = g.dot(tuple(direction), surface)
    spread = p.f(f"g_flFacingDirectionMaskSpread{n}", 0.5)
    softness = p.f(f"g_vFacingDirectionMaskSoftness{n}", 0.1)
    return g.sat(g.add(g.div(g.add(g.sub(facing, 1.0), spread * 2.0), softness * 2.0), 0.5))


def overlay_amount(graph, params, new_blending, tint_masks, shares):
    g, p = graph, params
    total = 0.0
    tint_strengths = p.v("g_vColorOverlayTintMaskStrengths", (0.0, 0.0, 0.0))
    layer_strengths = p.v("g_vColorOverlayLayerStrengths", (1.0, 1.0, 1.0))
    mode = p.i("g_nColorOverlayMode")
    masked = p.i("g_nColorOverlayTintMask")
    for index, (tint_mask, share) in enumerate(zip(tint_masks, shares)):
        if new_blending:
            strength = tint_strengths[index]
            mask = tint_mask if strength > 0 else g.sub(1.0, tint_mask)
            amount = g.mul(g.mul(g.mix(1.0, mask, abs(strength)), layer_strengths[index]), share)
        else:
            enabled = float(mode in (0, index + 1))
            mask = tint_mask if masked in (0, index + 1) else 1.0
            amount = g.mul(g.mul(mask, enabled), share)
        total = g.add(total, amount)
    return total


def shared_overlay(graph, params, color, image, amount):
    g, p = graph, params
    coordinates = layer_coordinates(g, p.i("g_nColorOverlayUVSet", 2), p.v("g_vOverlayTexCoordScale", (1.0, 1.0)),
                                    p.f("g_flOverlayTexCoordRotation", 0.0),
                                    p.v("g_vOverlayTexCoordCenter", (0.5, 0.5)),
                                    p.v("g_vOverlayTexCoordOffset", (0.0, 0.0)))
    texel, _ = g.texture(image, coordinates, "Shared color overlay")
    overlay = g.vsub(g.vscale(texel, 2.0), (1.0, 1.0, 1.0))
    bright = p.f("g_flOverlayBrightnessContrast", 1.0)
    dark = p.f("g_flOverlayDarknessContrast", 1.0)
    one = (1.0, 1.0, 1.0)
    lift = g.vscale(g.vsub(one, g.vector('POWER', g.vsub(one, g.vector('MAXIMUM', overlay, (0.0, 0.0, 0.0))),
                                         (bright,) * 3)), bright)
    drop = g.vscale(g.vsub(g.vector('POWER', g.vadd(one, g.vector('MINIMUM', overlay, (0.0, 0.0, 0.0))),
                                    (dark,) * 3), one), dark)
    factor = g.vector('MAXIMUM', g.vadd(g.vadd(one, lift), drop), (0.0, 0.0, 0.0))
    return g.vmul(color, g.vmix(one, factor, amount))


def apply_vertex_color(graph, params, color, layers, shares, vertex):
    """Vertex color reaches each layer through its tint mask, everywhere or not at all, by its mode."""
    if vertex == (1.0, 1.0, 1.0):
        return color
    g = graph
    modes = [params.i(f"g_nVertexColorMode{n}") for n in range(1, len(layers) + 1)]
    mask = enabled = 0.0
    for index, (layer, share, mode) in enumerate(zip(layers, shares, modes)):
        mask = g.add(mask, g.mul(layer.tint_mask, share))
        mask = g.add(mask, g.mul(float(mode != 0), share))
        if index < 2:
            enabled = g.add(enabled, g.mul(float(mode != 2), share))
    mask = g.mul(g.sat(mask), enabled)
    if len(layers) == 3:
        mask = g.add(mask, g.mul(float(modes[2] != 2), shares[2]))
    return g.vmul(color, g.vmix((1.0, 1.0, 1.0), vertex, g.sat(mask)))


def layer_images(params, count, load_texture):
    """The textures of every layer, or None when a layer cannot be rebuilt here."""
    p = params
    layers = []
    for n in range(1, count + 1):
        if p.i(f"g_nUVSet{n}", 1) not in (0, *UV_MAPS):
            return None
        images = {}
        for kind in ("color", "height", "normal"):
            image = load_texture(p.t(f"g_t{kind.capitalize()}{n}"))
            if image is None:
                return None
            image.colorspace_settings.name = 'sRGB' if kind == "color" else 'Non-Color'
            image.alpha_mode = 'CHANNEL_PACKED'
            images[kind] = image
        detail = p.t(f"g_tNormalDetail{n}")
        detail_set = p.i(f"g_nDetailUVSet{n}", -1)
        if (p.i("F_DETAIL_NORMAL") == 1 and detail and "materials/default/" not in detail
                and (detail_set == -1 or detail_set in UV_MAPS)):
            image = load_texture(detail)
            if image is not None:
                image.colorspace_settings.name = 'Non-Color'
                image.alpha_mode = 'CHANNEL_PACKED'
                images["detail"] = image
        layers.append(images)
    return layers


def build_blend_group(vmat, load_texture, reflectivity, source_to_blender, tint):
    """A node group with the composited, tinted Color, Roughness and tangent Normal of a blend material."""
    p = Params(vmat)
    if p.i("F_ALPHA_TEST") == 1:
        return None
    count = 3 if p.i("F_ENABLE_LAYER_3") == 1 else 2
    images = layer_images(p, count, load_texture)
    if images is None:
        return None
    overlay_image = None
    if p.i("F_SHARED_COLOR_OVERLAY") == 1 and p.i("g_nColorOverlayUVSet", 2) in UV_MAPS:
        overlay_image = load_texture(p.t("g_tSharedColorOverlay"))
        if overlay_image is not None:
            overlay_image.colorspace_settings.name = 'sRGB'

    group = bpy.data.node_groups.new(f"Source layer blend - {Path(vmat['Name']).stem}", 'ShaderNodeTree')
    group.interface.new_socket("Color", in_out='OUTPUT', socket_type='NodeSocketColor')
    group.interface.new_socket("Roughness", in_out='OUTPUT', socket_type='NodeSocketFloat')
    group.interface.new_socket("Normal", in_out='OUTPUT', socket_type='NodeSocketColor')
    g = Graph(group)
    layers = [sample_layer(g, p, n, images[n - 1], reflectivity, tint, source_to_blender)
              for n in range(1, count + 1)]

    values = g.node('ShaderNodeAttribute', attribute_type='GEOMETRY', attribute_name=BLEND_VALUES)
    blend_x, paint_y, wet_paint = g.separate(values.outputs['Vector'])
    softness_paint = values.outputs['Alpha']
    factor2 = g.sat(g.sub(g.mul(blend_x, 1.1), 0.05))
    paint3 = g.sat(g.sub(g.mul(paint_y, 1.1), 0.05))
    if p.i("F_BLEND_BY_FACING_DIRECTION_2"):
        factor2 = g.mul(factor2, facing_mask(g, p, 2, layers[0].normal, source_to_blender))
    new_blending = p.i("F_USE_NEW_BLENDING") == 1
    scales = [p.f(f"g_flHeightMapScale{n}", 1.0) for n in range(1, count + 1)]
    zeros = [p.f(f"g_flHeightMapZeroPoint{n}", 0.5) for n in range(1, count + 1)]

    color, roughness, normal = layers[0].albedo, layers[0].roughness, layers[0].normal
    wet = wants_wetness(p)
    wet_height = wetness_height(g, p, 1, layers[0].height, new_blending) if wet else None
    weights = [1.0]
    carry = old = None
    tint_below = layers[0].tint_mask
    for n in range(2, count + 1):
        layer = layers[n - 1]
        factor = factor2 if n == 2 else paint3
        if n == 3 and p.i("F_BLEND_BY_FACING_DIRECTION_3"):
            factor = g.mul(factor, facing_mask(g, p, 3, normal, source_to_blender))
        softness = g.max(g.min(g.add(softness_paint, p.f(f"g_flBlendSoftness{n}", 0.01)), 1.0), 1e-4)
        gate = 1.0
        if new_blending:
            if carry is None:
                carry = Carry(0.0, 0.0, 0.0, 0.0, g.mul(g.sub(layers[0].height, zeros[0]), scales[0]))
            carry = blend_layer(g, carry, factor, layer.height, zeros[n - 1], scales[n - 1], softness,
                                p.f(f"g_flUnderlyingHeightMapInfluence{n}", 1.0), p.f(f"g_flMaskWithHeight{n}", 0.0))
            weight = carry.weight
        else:
            if old is None:
                old = old_blend(g, (layers[0].height, layer.height), scales[:2], zeros[:2], factor, softness, softness,
                                p.f("g_flMaskWithHeight2", 0.0))
            else:
                old = old_blend3(g, old, layer.height, scales[2], zeros[2], factor, softness,
                                 p.f("g_flMaskWithHeight3", 0.0))
            weight = old.weight
            gate = old_normal_gate(g, old)
        shown = g.mul(weight, g.greater(weight, 0.05))
        if wet:
            wet_height = g.mix(wet_height, wetness_height(g, p, n, layer.height, new_blending), shown)
        upper, upper_rough = layer.albedo, layer.roughness
        tint_mask = g.mix(tint_below, layer.tint_mask, weight)
        if p.i(f"F_BLEND_EFFECTS_{n}") == 1:
            border = border_params(p, n)
            if new_blending:
                height_scale = (max(abs(scales[0]), abs(scales[1])) if n == 2
                                else g.max(g.abs(g.mix(scales[0], scales[1], weights[1])), abs(scales[2])))
                seam = Seam(carry.difference, paint_transition(g, factor, 5.0), g.add(0.5, g.mul(0.5, height_scale)),
                            softness, weight, g.mix(0.5, layer.height, p.f(f"g_flMaskWithHeight{n}", 0.0)), tint_mask)
                color, upper, roughness, upper_rough = blend_border(g, color, upper, roughness, upper_rough, seam,
                                                                    border)
            else:
                color, upper, roughness, upper_rough = old_blend_border(g, color, upper, roughness, upper_rough, old,
                                                                        factor, tint_mask, border)
        normal = combine_normal(g, normal, layer.normal, shown, p.f(f"g_flNormalCombine{n}", 0.0),
                                g.mul(p.f(f"g_flNormalReplace{n}", 1.0), gate))
        color = combine_color(g, color, upper, shown, p.f(f"g_flColorOverlay{n}", 0.0),
                              p.f(f"g_flColorReplace{n}", 1.0))
        roughness = combine_roughness(g, roughness, upper_rough, shown, p.f(f"g_flRoughnessCombine{n}", 0.0),
                                      p.f(f"g_flRoughnessReplace{n}", 1.0))
        weights.append(weight)
        tint_below = tint_mask

    weight3 = weights[2] if count == 3 else 0.0
    share2 = g.mul(weights[1], g.sub(1.0, weight3))
    share1 = g.sat(g.sub(g.sub(1.0, share2), weight3))
    if overlay_image is not None:
        shares = [share1, share2, weight3][:count]
        amount = overlay_amount(g, p, new_blending, [layer.tint_mask for layer in layers], shares)
        color = shared_overlay(g, p, color, overlay_image, amount)
    shares = [share1, share2, weight3][:count]
    color = apply_vertex_color(g, p, color, layers, shares, vertex_color(g, tint))

    water = None
    if wet:
        darkening = blend_darkening(g, p, share2, weight3, count)
        if new_blending:
            result = wetness_new(g, p, color, roughness, wet_height, wet_paint, darkening)
        else:
            result = wetness_old(g, p, color, roughness, wet_height, wet_paint, softness_paint, darkening)
        color, roughness, water = result.color, result.roughness, result.water
        group.interface.new_socket("Water", in_out='OUTPUT', socket_type='NodeSocketFloat')
        group["mvm_source_wet"] = "vertical" if result.vertical else "up"

    output = g.node('NodeGroupOutput')
    g.set(output.inputs['Color'], color)
    g.set(output.inputs['Roughness'], roughness)
    g.set(output.inputs['Normal'], g.vadd(g.vscale(g.normalize(normal), 0.5), (0.5, 0.5, 0.5)))
    if water is not None:
        g.set(output.inputs['Water'], water)
    group["mvm_source_layers"] = count
    return group


def restore_environment_tint(materials, load_texture):
    """Tint single-layer environment materials the way the game does: toward the model tint's hue,
    through the authored tint mask, where the conversion multiplied the whole texture."""
    adjusted = 0
    for material in materials:
        vmat = material.get("vmat")
        if (not vmat or vmat.get("ShaderName") != "csgo_environment.vfx" or not material.node_tree
                or "mvm_model_tint" in material):
            continue
        textures = vmat.get("TextureParams", {})
        color, height = textures.get("g_tColor1"), textures.get("g_tHeight1")
        if not isinstance(color, str) or not isinstance(height, str):
            continue
        tree = material.node_tree
        stem = Path(color).stem
        base = next((node for node in tree.nodes if node.type == 'TEX_IMAGE' and node.image
                     and Path(node.image.name.partition('.vtex')[0]).stem == stem
                     and node.outputs['Color'].is_linked), None)
        if base is None:
            continue
        multiplies, end, factor, attribute = tint_chain(base.outputs['Color'])
        tint = model_tint(vmat, factor, attribute)
        if not multiplies or (not tint.amount and attribute is None):
            continue
        image = load_texture(height)
        if image is None:
            continue
        image.colorspace_settings.name = 'Non-Color'
        image.alpha_mode = 'CHANNEL_PACKED'
        destinations = [link.to_socket for link in end.links]
        graph = Graph(tree)
        mask_color, _ = graph.texture(image, base.inputs['Vector'].links[0].from_socket
                                      if base.inputs['Vector'].is_linked else graph.uv(1), "Source tint mask")
        _, raw_mask, _ = graph.separate(mask_color)
        p = Params(vmat)
        albedo = base.outputs['Color']
        if tint.amount and p.i("g_bModelTint1", 1):
            mask = contrast_brightness(graph, raw_mask, p.f("g_fTintMaskContrast1", 1.0),
                                       p.f("g_fTintMaskBrightness1", 1.0))
            albedo = colorize(graph, albedo, tint.color, graph.mul(mask, tint.amount))
        vertex = vertex_color(graph, tint)
        if vertex != (1.0, 1.0, 1.0):
            albedo = graph.vmul(albedo, graph.vmix((1.0, 1.0, 1.0), vertex, raw_mask))
        if isinstance(albedo, bpy.types.NodeSocket) and albedo != base.outputs['Color']:
            for socket in destinations:
                tree.links.new(albedo, socket)
        else:
            for socket in destinations:
                tree.links.new(base.outputs['Color'], socket)
        for multiply in multiplies:
            sources = [link.from_node for item in multiply.inputs for link in item.links
                       if link.from_node.type in {'ATTRIBUTE', 'VERTEX_COLOR'}]
            tree.nodes.remove(multiply)
            for source in sources:
                if not any(output.is_linked for output in source.outputs):
                    tree.nodes.remove(source)
        material["mvm_model_tint"] = "Source model tint"
        adjusted += 1
    return adjusted


def restore_lightmapped_layers(materials, load_texture):
    """Rebuild the older two-layer paint on lightmapped walls and paving."""
    count = 0
    for mat in materials:
        vmat = mat.get("vmat")
        if (not mat.node_tree or not vmat or vmat.get("ShaderName") != "csgo_lightmappedgeneric.vfx"
                or "mvm_layer_blend" in mat):
            continue
        p = Params(vmat)
        if not p.i("F_LAYERS") or not p.t("g_tLayer2Color"):
            continue
        tree = mat.node_tree
        shader = next((n for n in tree.nodes if n.type == 'BSDF_PRINCIPLED'), None)
        if shader is None or not shader.inputs['Base Color'].is_linked:
            continue
        mode = p.i("F_FANCY_BLENDING")
        color = load_texture(p.t("g_tLayer2Color"))
        modulation = load_texture(p.t("g_tBlendModulation")) if mode and p.t("g_tBlendModulation") else None
        if not color or (mode and not modulation):
            continue
        graph = Graph(tree)

        def coordinates(prefix):
            if not p.i("F_TEXTURETRANSFORMS"):
                return graph.uv(1)
            return layer_coordinates(graph, 1, p.v(prefix + "Scale", (1, 1)), p.f(prefix.replace("g_v", "g_fl") + "Rotation", 0),
                                     p.v(prefix + "Center", (0.5, 0.5)), p.v(prefix + "Offset", (0, 0)))

        weight = graph.node('ShaderNodeAttribute', attribute_name=BLEND_VALUES)
        weight.label = "Painted layer weight"
        amount = graph.separate(weight.outputs["Color"])[0]
        if modulation:
            modulation.colorspace_settings.name = 'Non-Color'
            modulation.alpha_mode = 'CHANNEL_PACKED'
            rgb, alpha = graph.texture(modulation, coordinates("g_vBlendModulateTexCoord"), "Blend modulation")
            red, green, _ = graph.separate(rgb)
            edge = alpha if mode == 3 else green
            width = red if mode == 1 else p.f("g_flBlendSoftness", 0.5)
            low = graph.max(0, graph.sub(edge, width))
            high = graph.min(1, graph.add(edge, width))
            amount = graph.smoothstep(low, graph.max(high, graph.add(low, 0.00001)), amount)
        color.colorspace_settings.name = 'sRGB'
        color.alpha_mode = 'CHANNEL_PACKED'
        paint, _ = graph.texture(color, coordinates("g_vLayer2TexCoord"), "Second coat")
        upper = graph.vmul(paint, p.v("g_vLayer2Tint", (1, 1, 1)))
        base = shader.inputs['Base Color']
        result = graph.vmix(base.links[0].from_socket, upper, amount)
        result.node.label = "Lightmapped surface layers"
        tree.links.new(result, base)
        mat["mvm_layer_blend"] = "Two lightmapped layers"
        count += 1
    return count


def restore_blend_materials(materials, load_texture, reflectivity, source_to_blender):
    """Replace the converted first layer of Source blend materials with all of their layers."""
    materials = list(materials)
    groups = {}
    adjusted = restore_lightmapped_layers(materials, load_texture)
    for material in materials:
        vmat = material.get("vmat")
        if (not vmat or vmat.get("ShaderName") != SHADER or not material.node_tree or not material.users
                or "mvm_layer_blend" in material):
            continue
        tree = material.node_tree
        shader = next((node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED'), None)
        color = vmat.get("TextureParams", {}).get("g_tColor1")
        if shader is None or not isinstance(color, str):
            continue
        stem = Path(color).stem
        base = next((node for node in tree.nodes if node.type == 'TEX_IMAGE' and node.image
                     and Path(node.image.name.partition('.vtex')[0]).stem == stem
                     and node.outputs['Color'].is_linked), None)
        if base is None:
            continue
        # The converted tint and vertex color multiplications belong inside the layers.
        multiplies, end, factor, attribute = tint_chain(base.outputs['Color'])
        tint = model_tint(vmat, factor, attribute)
        key = (vmat.get("Name"), tuple(round(c, 4) for c in factor), attribute)
        if key not in groups:
            groups[key] = build_blend_group(vmat, load_texture, reflectivity, source_to_blender, tint)
        group = groups[key]
        if group is None:
            continue
        node = tree.nodes.new('ShaderNodeGroup')
        node.node_tree = group
        node.label = "Source layer blend"
        node.location = (base.location.x, base.location.y + 300)
        # Replace the converted color upstream of the baked irradiance that uses it.
        for link in list(end.links):
            tree.links.new(node.outputs['Color'], link.to_socket)
        for multiply in multiplies:
            sources = [link.from_node for item in multiply.inputs for link in item.links
                       if link.from_node.type in {'ATTRIBUTE', 'VERTEX_COLOR'}]
            tree.nodes.remove(multiply)
            for source in sources:
                if not any(output.is_linked for output in source.outputs):
                    tree.nodes.remove(source)
        tree.links.new(node.outputs['Roughness'], shader.inputs['Roughness'])
        normal_input = shader.inputs['Normal']
        normal_map = normal_input.links[0].from_node if normal_input.is_linked else None
        if normal_map is None or normal_map.type != 'NORMAL_MAP':
            normal_map = tree.nodes.new('ShaderNodeNormalMap')
            normal_map.location = (shader.location.x - 220, shader.location.y - 500)
            tree.links.new(normal_map.outputs['Normal'], normal_input)
        normal_map.uv_map = UV_MAPS[1]
        tree.links.new(node.outputs['Normal'], normal_map.inputs['Color'])
        if "mvm_source_wet" in group:
            apply_water_normal(tree, shader, node.outputs['Water'], group["mvm_source_wet"] == "vertical",
                               shader.location)
            material["mvm_wetness"] = "Source wet surfaces and puddles"
        material["mvm_layer_blend"] = f"{group['mvm_source_layers']} Source layers"
        adjusted += 1
    return adjusted
