"""Overlays that change the color below them, and back faces the game never draws.

Graffiti, grime and dirt overlays (`csgo_static_overlay`, `csgo_unlitgeneric`) mostly use a
blend mode that multiplies what lies below instead of covering it. The glTF conversion turns
them into ordinary see-through cards, so a dark stain becomes a grey film. Following the blend
output of the shaders in Source 2 Viewer, each such surface becomes a Transparent BSDF whose
color is the factor the game multiplies the background by:

- 3, mod2x: below x 2 x mix(0.5, color, alpha), the overlay's color in gamma space; mid grey
  keeps the background.
- 4, additive: below + color x alpha.
- 5, multiply: below x mix(1, color, alpha).
- 6, mod-then-add: below x (1 + color x alpha). `csgo_static_overlay` graffiti stores colors
  far above 1 in this mode (Train's has brightness 8) and reads right only as a multiply,
  so there it multiplies like mode 5.

Shadow rays pass through these surfaces unchanged.

The game also never draws back faces unless a material sets F_RENDER_BACKFACES. The conversion
marks those materials single-sided, which EEVEE and the viewport follow; Cycles does not, so a
camera ray that hits a back face passes through it here. Shadows still fall from both sides.
"""

from blender_take_layers import Graph, Params

MODES = {"csgo_static_overlay.vfx": {3, 4, 5, 6}, "csgo_unlitgeneric.vfx": {3, 4, 5, 6}}
MODULATED = "mvm_overlay_blend"
CULLED = "mvm_back_faces_hidden"
BACK_FACES = "Source back faces"
WATER = "csgo_water_fancy.vfx"


def active_output(tree):
    return next((node for node in tree.nodes if node.type == 'OUTPUT_MATERIAL' and node.is_active_output), None)


def input_value(graph, socket, channels):
    """What feeds `socket`: its link, else its value."""
    if socket.is_linked:
        return socket.links[0].from_socket
    value = socket.default_value
    return tuple(value[:channels]) if channels > 1 else float(value)


def to_gamma(graph, color):
    """Linear to sRGB-encoded color, per channel."""
    if graph.constant(color):
        return tuple(12.92 * c if c <= 0.0031308 else 1.055 * c ** (1 / 2.4) - 0.055 for c in color)
    channels = []
    for c in graph.separate(color):
        low = graph.mul(c, 12.92)
        high = graph.sub(graph.mul(graph.math('POWER', graph.max(c, 0.0), 1 / 2.4), 1.055), 0.055)
        channels.append(graph.mix(low, high, graph.greater(c, 0.0031308)))
    return graph.combine(*channels)


def blend_factor(graph, mode, shader, color, alpha):
    """(multiplier of the background, light added on top) of a blend mode."""
    if mode == 3:
        if shader == "csgo_static_overlay.vfx":
            color = to_gamma(graph, color)
        return graph.vscale(graph.vmix((0.5, 0.5, 0.5), color, alpha), 2.0), None
    if mode == 4:
        return (1.0, 1.0, 1.0), graph.vscale(color, alpha)
    if mode == 5 or shader == "csgo_static_overlay.vfx":
        return graph.vmix((1.0, 1.0, 1.0), color, alpha), None
    return graph.vadd((1.0, 1.0, 1.0), graph.vscale(color, alpha)), None


def restore_overlay_blending(materials):
    """Turn see-through overlay cards back into the color change the game applies below them."""
    adjusted = 0
    for material in materials:
        vmat = material.get("vmat")
        if not vmat or not material.node_tree or MODULATED in material:
            continue
        shader = vmat.get("ShaderName")
        mode = Params(vmat).i("F_BLEND_MODE")
        if mode not in MODES.get(shader, ()):
            continue
        tree = material.node_tree
        output = active_output(tree)
        surface = next((node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED'), None)
        if output is None or surface is None:
            continue
        graph = Graph(tree)
        color = input_value(graph, surface.inputs['Base Color'], 3)
        alpha = input_value(graph, surface.inputs['Alpha'], 1)
        multiply, added = blend_factor(graph, mode, shader, color, alpha)
        clear = graph.node('ShaderNodeBsdfTransparent')
        graph.set(clear.inputs['Color'], multiply)
        result = clear.outputs[0]
        if added is not None:
            glow = graph.node('ShaderNodeEmission')
            graph.set(glow.inputs['Color'], added)
            total = graph.node('ShaderNodeAddShader')
            tree.links.new(result, total.inputs[0])
            tree.links.new(glow.outputs[0], total.inputs[1])
            result = total.outputs[0]
        # Shadows pass as if the overlay were not there.
        path = graph.node('ShaderNodeLightPath')
        passing = graph.node('ShaderNodeBsdfTransparent')
        pick = graph.node('ShaderNodeMixShader')
        tree.links.new(path.outputs['Is Shadow Ray'], pick.inputs['Fac'])
        tree.links.new(result, pick.inputs[1])
        tree.links.new(passing.outputs[0], pick.inputs[2])
        tree.links.new(pick.outputs[0], output.inputs['Surface'])
        if hasattr(material, "surface_render_method"):
            material.surface_render_method = 'BLENDED'
        material[MODULATED] = mode
        adjusted += 1
    return adjusted


def hide_back_faces(materials):
    """Let Cycles camera rays pass through the back faces of single-sided Source materials."""
    adjusted = 0
    for material in materials:
        vmat = material.get("vmat")
        if (not vmat or not material.node_tree or CULLED in material or MODULATED in material
                or vmat.get("ShaderName") == WATER or not material.use_backface_culling
                or Params(vmat).i("F_RENDER_BACKFACES")):
            continue
        tree = material.node_tree
        output = active_output(tree)
        if output is None or not output.inputs['Surface'].is_linked:
            continue
        surface = output.inputs['Surface'].links[0].from_socket
        graph = Graph(tree)
        facing = graph.node('ShaderNodeNewGeometry')
        path = graph.node('ShaderNodeLightPath')
        front = graph.sub(1.0, graph.mul(facing.outputs['Backfacing'], path.outputs['Is Camera Ray']))
        clear = graph.node('ShaderNodeBsdfTransparent')
        # The surface stays in the second input, where the map fog looks for it.
        pick = graph.node('ShaderNodeMixShader', label=BACK_FACES)
        graph.set(pick.inputs['Fac'], front)
        tree.links.new(clear.outputs[0], pick.inputs[1])
        tree.links.new(surface, pick.inputs[2])
        tree.links.new(pick.outputs[0], output.inputs['Surface'])
        if hasattr(material, "use_backface_culling_shadow"):
            material.use_backface_culling_shadow = False
        material[CULLED] = True
        adjusted += 1
    return adjusted
