"""Wet surfaces and puddles of Source 2 environment materials (`F_WETNESS`).

CS2 paints wetness per vertex: the blue channel of the blend-paint stream (`_TEXCOORD_4` after
conversion) is the wetness paint and its alpha softens the puddle edges. Where the paint is high
enough, water pools in the low parts of the layer height map on nearly level ground, a damp rim
forms around it, and the rest of the painted area darkens and turns glossy. The game has two
versions of the rule: maps using the new layer blending go through `ApplyWetness`, all others
through `ApplyWetnessOld`. Both follow the reference port of the shaders in Source 2 Viewer
(ValveResourceFormat, MIT).

Static only. Ripples and rain impacts need the animated weather state the game feeds in while it
rains, and the wave texture's alpha is taken as its neutral 0.5. The weather coverage is the
game's default, fully wet where painted. The **Drying** value in the shared `Source wetness
weather` node group (0 as shipped, 1 dry) dries every wet material in the file, as the game's
drying amount does.
"""

import bpy


BLEND_VALUES = "_TEXCOORD_4"
WEATHER = "Source wetness weather"
WATER_UP = (0.0, 0.0, 1.0)


def wants_wetness(params):
    return (params.i("F_WETNESS") == 1
            and params.f("g_fPuddleStrength", 1.0) + params.f("g_fWetnessStrength", 1.0) > 0)


def srgb_to_linear(channel):
    channel = min(1.0, max(0.0, channel))
    return channel / 12.92 if channel <= 0.04045 else ((channel + 0.055) / 1.055) ** 2.4


class Wet:
    """What the wetness rule returns: the new color and roughness, and how far the surface normal
    turns toward the water's (`water`, a factor), whose direction is `vertical` (follows the
    surface) or straight up."""

    def __init__(self, color, roughness, water, vertical):
        self.color, self.roughness, self.water, self.vertical = color, roughness, water, vertical


def paint_inputs(graph):
    """(wet paint, paint softness) from the converted blend-paint stream."""
    values = graph.node('ShaderNodeAttribute', attribute_type='GEOMETRY', attribute_name=BLEND_VALUES)
    _, _, paint = graph.separate(values.outputs['Vector'])
    return paint, values.outputs['Alpha']


def weather_group():
    """One shared group holds the drying amount, so a single value dries the whole map. A plain
    value node, not a scene attribute, keeps wet world fragments eligible for batching."""
    group = bpy.data.node_groups.get(WEATHER)
    if group is not None:
        return group
    group = bpy.data.node_groups.new(WEATHER, 'ShaderNodeTree')
    group.interface.new_socket("Drying", in_out='OUTPUT', socket_type='NodeSocketFloat')
    value = group.nodes.new('ShaderNodeValue')
    value.name = value.label = "Drying"
    value.outputs[0].default_value = 0.0
    output = group.nodes.new('NodeGroupOutput')
    output.location = (250, 0)
    group.links.new(value.outputs[0], output.inputs['Drying'])
    return group


def scene_drying(graph):
    node = graph.node('ShaderNodeGroup', node_tree=weather_group(), label="Source wetness weather")
    return graph.sat(node.outputs['Drying'])


def up_facing(graph, tolerance):
    normal = graph.node('ShaderNodeNewGeometry').outputs['True Normal']
    _, _, z = graph.separate(normal)
    return graph.math('POWER', graph.max(z, 0.0), tolerance)


def coverage_terms(graph, paint, drying):
    """GetWetnessCoverage, GetWaterLevel and the fade-in, with the weather coverage at 1."""
    g = graph
    coverage = g.min(g.sat(paint), g.sub(1.0, g.mul(g.sat(g.sub(drying, 0.5)), 2.0)))
    overflow = g.sat(g.sub(coverage, 0.75))
    level = g.add(coverage, g.mul(4.0, g.mul(overflow, overflow)))
    return coverage, level, g.sat(g.mul(level, 20.0))


def sheen_base(graph, level, height):
    # The wave alpha term is mix(0.5, alpha, ...) * 0.5; with the neutral alpha it is 0.25.
    g = graph
    return g.sat(g.add(g.sub(g.sub(g.mul(level, 2.0), 0.25), g.mul(height, 0.5)), 0.25))


def darken(graph, color, wet_amount, roughness, strength):
    """DarkenWetAlbedo: wet things darken and saturate, rough ones most."""
    g = graph
    dark = g.vscale(g.vector('POWER', color, (1.3, 1.3, 1.3)), 0.8)
    amount = g.vscale(g.vector('POWER', g.vector('MAXIMUM', color, (0.0, 0.0, 0.0)), (0.25, 0.25, 0.25)),
                      g.mul(g.mul(wet_amount, roughness), 8.0))
    amount = g.vscale(g.vsat(amount), strength)
    return g.vadd(color, g.vmul(g.vsub(dark, color), amount))


def sediment_color(params):
    return tuple(srgb_to_linear(c) for c in params.v("g_vPuddleSedimentColor", (0.62, 0.56, 0.5)))


def wetness_old(graph, params, color, roughness, height, paint, paint_softness, darkening):
    """ApplyWetnessOld: puddles where the raw height lies under the water line."""
    g, p = graph, params
    if p.i("g_bWetnessUseHeightmapAdjustments") == 1:
        height = g.max(height, 0.0)
    up = up_facing(g, 32.0)
    drying = scene_drying(g)
    coverage, level, fade = coverage_terms(g, paint, drying)
    spread = p.f("g_fWetEdgeSpread", 0.2)
    edge_level = g.sub(level, spread)
    vertical = p.i("g_bPuddlesOnVerticalSurfaces") == 1
    puddle_level = g.max(edge_level if vertical else g.sub(g.mul(level, up), spread), 0.0)
    softness = max(0.001, p.f("g_fPuddleBlendSoftness", 0.08))
    puddle = g.mul(g.smoothstep(g.add(puddle_level, softness),
                                g.sub(puddle_level, g.add(paint_softness, softness * 2.0)), height), fade)
    edge = g.mul(g.mul(g.smoothstep(coverage, g.sub(edge_level, g.mul(level, 0.2)), height),
                       p.f("g_fWetEdgeStrength", 0.5)), fade)
    puddle_strength = p.f("g_fPuddleStrength", 1.0)
    wet_edge = g.mul(g.max(edge, puddle), puddle_strength)
    depth = g.sub(g.sub(coverage, 1.0), height)
    sediment = g.mul(g.mul(g.sat(g.add(depth, p.f("g_fPuddleSedimentHeight", 0.9) * 2.0 - 1.0)),
                           p.f("g_fPuddleSedimentOpacity", 0.25)), puddle)
    wetness = g.sat(g.add(g.mul(g.mul(sheen_base(g, level, height), p.f("g_fWetnessStrength", 1.0)), fade), puddle))
    sheen_fade = g.sub(1.0, g.sat(g.mul(drying, 2.0)))
    wet_amount = g.max(g.mul(wetness, sheen_fade), wet_edge)

    darkened = darken(g, color, wet_amount, roughness, darkening)
    pooled = g.vmix(darkened, g.vscale(darkened, 0.5), g.sat(g.mul(puddle, 1.5)))
    pooled = g.vscale(pooled, g.mix(1.0, g.sub(1.0, depth), sediment))
    color = g.vmix(pooled, sediment_color(p), g.mul(wet_edge, sediment))
    roughness = g.sat(g.mix(roughness, p.f("g_fPuddleRoughness", 0.02), wet_amount))
    water = g.sat(g.mul(g.mul(puddle, puddle_strength), 4.0))
    return Wet(color, roughness, water, vertical)


def wetness_new(graph, params, color, roughness, height, paint, darkening):
    """ApplyWetness: puddles where the blended wetness height lies under the water line."""
    g, p = graph, params
    up = up_facing(g, p.f("g_flHorizontalSurfaceTolerance", 32.0))
    drying = scene_drying(g)
    coverage, level, fade = coverage_terms(g, paint, drying)
    # The game skips a fragment with no paint at all; everything below derives from these three.
    painted = g.greater(paint, 0.0)
    depth = g.add(g.sub(g.sub(coverage, height), 0.65), p.f("g_fPuddleHeight", 0.5))
    puddle = g.mul(g.mul(g.mul(g.sat(g.add(g.div(depth, max(p.f("g_fPuddleBlendSoftness", 0.08), 1e-4)), 0.5)),
                                 up), fade), painted)
    sheen = g.mul(g.mul(g.mul(sheen_base(g, level, height), p.f("g_fWetnessStrength", 1.0)), fade),
                  g.sub(1.0, g.sat(g.mul(drying, 2.0))))
    edge = g.mul(g.sat(g.add(g.div(g.add(depth, p.f("g_fWetEdgeSpread", 0.2)),
                                   max(p.f("g_fWetEdgeSoftness", 0.2), 1e-4)), 0.5)),
                 p.f("g_fWetEdgeStrength", 0.5))
    wet_amount = g.mul(g.max(g.max(sheen, puddle), edge), painted)
    sediment = g.mul(puddle, g.sat(g.mul(g.mul(depth, puddle), p.f("g_fPuddleSedimentOpacity", 0.25) * 12.0)))

    darkened = darken(g, color, wet_amount, roughness, darkening)
    color = g.vmix(darkened, sediment_color(p), sediment)
    glossy = g.max(puddle, g.mul(g.sub(1.0, g.mul(roughness, roughness)), wet_amount))
    roughness = g.sat(g.mix(roughness, p.f("g_fPuddleRoughness", 0.02), glossy))
    return Wet(color, roughness, puddle, False)


def wetness_height(graph, params, n, raw_height, new_blending):
    """The height of layer `n` that the wetness rule judges: WetnessHeight or WetnessHeightOld."""
    g, p = graph, params
    zero = p.f(f"g_flHeightMapZeroPoint{n}", 0.5)
    scale = p.f(f"g_flHeightMapScale{n}", 1.0)
    if new_blending:
        influence = p.f("g_flWetnessUnderlyingHeightMapInfluence", 1.0)
        return g.add(g.mul(g.sub(raw_height, zero), scale * influence), 0.5)
    if p.i("g_bWetnessUseHeightmapAdjustments") == 1:
        return g.max(g.mul(g.sub(g.add(raw_height, 0.5), zero), scale), 0.0)
    return raw_height


def blend_darkening(graph, params, share2, weight3, count):
    """GetWetDarkening: the darkening strength of the layers in view."""
    g, p = graph, params
    value = g.mix(p.f("g_flWetnessDarkeningStrength1", 1.0), p.f("g_flWetnessDarkeningStrength2", 1.0),
                  g.mul(share2, p.f("g_flColorReplace2", 1.0)))
    if count == 3:
        value = g.mix(value, p.f("g_flWetnessDarkeningStrength3", 1.0), g.mul(weight3, p.f("g_flColorReplace3", 1.0)))
    return value


def apply_water_normal(tree, shader, water, vertical, location):
    """Turn the shader's normal toward the water surface by `water` (a socket of the material)."""
    normal_input = shader.inputs['Normal']
    if normal_input.is_linked:
        surface = normal_input.links[0].from_socket
    else:
        surface = tree.nodes.new('ShaderNodeNewGeometry').outputs['Normal']
    if vertical:
        target = tree.nodes.new('ShaderNodeNewGeometry').outputs['True Normal']
    else:
        constant = tree.nodes.new('ShaderNodeCombineXYZ')
        for socket, value in zip(constant.inputs, WATER_UP):
            socket.default_value = value
        target = constant.outputs[0]
    mix = tree.nodes.new('ShaderNodeMix')
    mix.data_type = 'VECTOR'
    mix.label = "Source puddle normal"
    mix.location = (location[0], location[1] - 650)
    tree.links.new(water, mix.inputs['Factor'])
    tree.links.new(surface, mix.inputs[4])
    tree.links.new(target, mix.inputs[5])
    normalize = tree.nodes.new('ShaderNodeVectorMath')
    normalize.operation = 'NORMALIZE'
    normalize.location = (location[0] + 180, location[1] - 650)
    tree.links.new(mix.outputs[1], normalize.inputs[0])
    tree.links.new(normalize.outputs['Vector'], normal_input)


def restore_environment_wetness(materials, load_texture, graph_type, params_type):
    """Wet single-layer `csgo_environment` materials (the layered ones are wetted inside their
    rebuilt layer group). `graph_type` and `params_type` are the layer module's helpers."""
    adjusted = 0
    for material in materials:
        vmat = material.get("vmat")
        if (not vmat or vmat.get("ShaderName") != "csgo_environment.vfx" or not material.node_tree
                or "mvm_wetness" in material):
            continue
        p = params_type(vmat)
        if not wants_wetness(p) or p.i("F_ALPHA_TEST") == 1:
            continue
        tree = material.node_tree
        shader = next((node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED'), None)
        color_name, height_name = p.t("g_tColor1"), p.t("g_tHeight1")
        if shader is None or color_name is None or height_name is None or not shader.inputs['Base Color'].is_linked:
            continue
        stem = color_name.rsplit('/', 1)[-1].rsplit('.', 1)[0]
        base = next((node for node in tree.nodes if node.type == 'TEX_IMAGE' and node.image
                     and node.image.name.partition('.vtex')[0].rsplit('/', 1)[-1].rsplit('.', 1)[0] == stem), None)
        if base is None:
            continue
        image = load_texture(height_name)
        if image is None:
            continue
        image.colorspace_settings.name = 'Non-Color'
        image.alpha_mode = 'CHANNEL_PACKED'

        albedo = shader.inputs['Base Color'].links[0].from_socket
        destinations = [link.to_socket for link in albedo.links]
        rough_input = shader.inputs['Roughness']
        roughness = rough_input.links[0].from_socket if rough_input.is_linked else rough_input.default_value

        g = graph_type(tree)
        coordinates = base.inputs['Vector'].links[0].from_socket if base.inputs['Vector'].is_linked else g.uv(1)
        height_color, _ = g.texture(image, coordinates, "Source wetness height")
        raw_height, _, _ = g.separate(height_color)
        paint, paint_softness = paint_inputs(g)
        wet = wetness_old(g, p, albedo, roughness, raw_height, paint, paint_softness,
                          p.f("g_flWetnessDarkeningStrength1", 1.0))
        for socket in destinations:
            tree.links.new(wet.color, socket)
        g.set(rough_input, wet.roughness)
        apply_water_normal(tree, shader, wet.water, wet.vertical, shader.location)
        material["mvm_wetness"] = "Source wet surfaces and puddles"
        adjusted += 1
    return adjusted
