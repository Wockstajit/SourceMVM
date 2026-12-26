"""The stickers, charm, name tag and StatTrak counter a recorded weapon carries.

The recording gives the ids and numbers; every model, texture, material value and placement comes
from the user's own installed game, read through Source 2 Viewer. A value the recording lacks is not
made up: the part is left as the game's default for it, or left out with a note.

Stickers are node layers over the weapon's painted material, following the sticker block of the
game's csgo_weapon.vfx. Not rebuilt: a sticker's normal map and glitter. Holographic color is an
approximation.
"""

import json
import math
import re
from pathlib import Path

import bpy
import numpy as np

import blender_take_item_math as rules
from blender_take_layers import Graph
from blender_take_skins import Unsupported, _upstream_image, linear_to_srgb, srgb_to_linear, why

STICKER_SCRATCHES_DEFAULT = "materials/default/stickers/sticker_default_scratches_psd_a9ad199b.vtex"

# The name tag's composite recipe (nametag_default.vcompmat): a 512 px texture, the text's top left
# corner at these fractions of it, in this color and Arial Narrow. The recipe stores no weight or
# size. The game draws the name bold, and that font size (in Blender's units, as a share of the
# texture) was measured from its own view of a named AK-47.
NAMETAG_POSITION = (0.04, 0.038)
NAMETAG_COLOR = 241 / 255
NAMETAG_FONTS = ("ARIALNB.TTF", "arialbd.ttf")
NAMETAG_SIZE = 0.135


def item_definitions(items_game, section):
    """The entries of one items_game.txt section, by id. The file repeats its sections."""
    text = items_game.replace('\r\n', '\n')
    found = {}
    for block in re.finditer(r'^\t"%s"\n\t\{\n(.*?)^\t\}' % section, text, re.M | re.S):
        for entry in re.finditer(r'^\t\t"(\d+)"\n\t\t\{\n(.*?)^\t\t\}', block.group(1), re.M | re.S):
            found[int(entry.group(1))] = dict(re.findall(r'^\t\t\t"([^"]+)"\t+"([^"]*)"', entry.group(2), re.M))
    return found


def _image(game, resource, data=False, raw=False):
    image = bpy.data.images.load(str(game.image_file(resource, raw=raw)), check_existing=True)
    if data:
        image.colorspace_settings.name = 'Non-Color'
    # Every channel is read on its own, so none may be multiplied by alpha.
    image.alpha_mode = 'CHANNEL_PACKED'
    return image


def _texture(graph, image, coordinates, extension='CLIP'):
    node = graph.node('ShaderNodeTexImage', extension=extension, image=image)
    graph.set(node.inputs['Vector'], coordinates)
    return node.outputs['Color'], node.outputs['Alpha']


def _channels(graph, color):
    node = graph.node('ShaderNodeSeparateColor')
    graph.set(node.inputs['Color'], color)
    return node.outputs['Red'], node.outputs['Green'], node.outputs['Blue']


def _uv(graph, name):
    return graph.node('ShaderNodeUVMap', uv_map=name).outputs['UV']


def _current(socket):
    """What already drives a shader input: the linked output, or the value set on it."""
    if socket.is_linked:
        return socket.links[0].from_socket
    value = socket.default_value
    return tuple(value)[:3] if hasattr(value, '__len__') else float(value)


def _worn(graph, values, sticker, scratches, mask_green, color, alpha, coverage, roughness):
    """The shader's sticker wear: scratches eat the sticker from its thin parts inwards."""
    wear = sticker["wear"]
    bias_x, bias_y = values.get("g_vWearBiasSticker0", (1.0, 1.0))[:2]
    paper = bool(values.get("g_bPaperBackingSticker0"))
    scratch = _channels(graph, scratches)[0]
    kept = graph.sub(1, graph.min(values.get("g_fWearScratchesSticker0", 1.0), scratch))
    height = graph.mix(kept, graph.mul(kept, .5), wear)
    edge = min(max((wear - 1.0) / (0.85 - 1.0), 0.0), 1.0)
    edge = edge * edge * (3.0 - 2.0 * edge)
    amount = graph.sat(graph.mix(wear, graph.add(wear, graph.mul(graph.sub(mask_green, .5), 2.0 * edge)), wear))
    bias = 0.5 if paper else (bias_y * (0.5 if bias_y > 0 else 0.25) + 0.5) * 0.5
    thickness = graph.sat(graph.mul(graph.sub(alpha, 0.078431), 1.085106))
    torn = graph.sat(graph.sub(amount, graph.math('POWER', thickness, bias_x * bias_x)))
    if paper:
        line = graph.add(graph.sat(graph.mul(torn, 2.0)), graph.mul(bias_y, amount))
        shade = graph.mix(.7, graph.add(.2, graph.mul(.4, height)), amount)
        printed = graph.smoothstep(line, graph.add(line, .1), height)
        color = graph.vmix(graph.combine(shade, shade, shade), color, printed)
    gone = graph.sat(graph.sub(graph.mul(torn, 1.0 + bias), bias))
    if not values.get("g_bMetallicSticker0") and not values.get("g_bPreserveRoughnessSticker0"):
        rubbed = graph.sub(1, graph.greater(height, graph.smoothstep(0.0, .35, amount)))
        roughness = graph.mix(roughness, 0.8, rubbed)
    color = graph.vmix(color, graph.vscale(color, height), graph.mul(amount, .3))
    coverage = graph.mul(coverage, graph.smoothstep(gone, graph.add(gone, .1), height))
    return color, coverage, roughness


def _sticker_layer(graph, game, decal, sticker, placement, second_uv, mask, under):
    """Blend one sticker over `under` = (color, roughness, metalness) and return the new three."""
    offset, scale, turns = placement
    values = decal.values
    point = graph.vsub(second_uv, (0.5 + offset[0], 0.5 + offset[1], 0.0))
    point = graph.vscale(point, scale)
    if turns:
        turned = graph.node('ShaderNodeVectorRotate', rotation_type='Z_AXIS')
        graph.set(turned.inputs['Vector'], point)
        graph.set(turned.inputs['Angle'], turns * math.tau)
        point = turned.outputs['Vector']
    point = graph.vadd(point, (0.5, 0.5, 0.0))
    # Back from the game's top-left coordinates to Blender's bottom-left ones.
    sample = graph.vadd(graph.vmul(point, (1.0, -1.0, 0.0)), (0.0, 1.0, 0.0))

    color, alpha = _texture(graph, _image(game, values["g_tSticker0"]), sample)
    mask_red, mask_green = mask
    coverage = graph.mul(graph.sat(graph.mul(alpha, 12.75)), mask_red)
    color = graph.vmul(color, tuple(values.get("g_vColorTintSticker0", (1.0, 1.0, 1.0)))[:3])
    metallic = 1.0 if values.get("g_bMetallicSticker0") else 0.0
    roughness = 0.5
    if values.get("g_tNormalRoughnessSticker0"):
        surface, _ = _texture(graph, _image(game, values["g_tNormalRoughnessSticker0"], data=True, raw=True), sample,
                              'EXTEND')
        roughness = _channels(graph, surface)[2]

    if values.get("g_bHolographicSticker0") and values.get("g_tHoloSpectrumSticker0"):
        effect, _ = _texture(graph, _image(game, values["g_tSfxMaskSticker0"], data=True), sample)
        strength, shift, row = _channels(graph, effect)
        facing = graph.node('ShaderNodeLayerWeight').outputs['Facing']
        band = graph.combine(graph.add(shift, facing), graph.sub(1, row), 0.0)
        spectrum, _ = _texture(graph, _image(game, values["g_tHoloSpectrumSticker0"]), band, 'REPEAT')
        color = graph.vmix(color, spectrum, graph.mul(strength, 0.7))
        metallic = graph.max(metallic, strength)

    if sticker.get("wear", 0.0) > 0.0:
        scratches, _ = _texture(graph, _image(game, values.get("g_tStickerScratches", STICKER_SCRATCHES_DEFAULT),
                                              data=True), sample, 'REPEAT')
        color, coverage, roughness = _worn(graph, values, sticker, scratches, mask_green, color, alpha, coverage,
                                           roughness)

    base, under_roughness, under_metallic = under
    return (graph.vmix(base, color, coverage), graph.mix(under_roughness, roughness, coverage),
            graph.mix(under_metallic, metallic, coverage))


def sticker_material(game, material, weapon, stickers, slots, kits, uv_names, notes):
    """A copy of a weapon material with the stickers drawn over it, or None when nothing could be drawn.

    `weapon` is the material's compiled values, which hold the weapon's sticker mask; `slots` are the
    model's sticker positions for this mesh; `uv_names` are the mesh's first and second UV layers.
    """
    mask_resource = weapon.values.get("g_tStickerWepInputs")
    if not weapon.values.get("F_STICKERS") or not mask_resource:
        return None
    painted = material.copy()
    painted.name = f"{material.name} (stickers)"
    tree = painted.node_tree
    shader = next((node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED'), None) if tree else None
    if shader is None:
        bpy.data.materials.remove(painted)
        notes.append(f"{material.name}: no surface shader to draw stickers on")
        return None
    start = set(tree.nodes)
    graph = Graph(tree)
    inputs = [shader.inputs['Base Color'], shader.inputs['Roughness'], shader.inputs['Metallic']]
    surface = tuple(_current(socket) for socket in inputs)
    first = _uv(graph, uv_names[0])
    second = _uv(graph, uv_names[1])
    second = graph.vadd(graph.vmul(second, (1.0, -1.0, 0.0)), (0.0, 1.0, 0.0))
    mask_color, _ = _texture(graph, _image(game, mask_resource, data=True), first, 'REPEAT')
    mask_red, mask_green, _ = _channels(graph, mask_color)

    drawn = 0
    for sticker in sorted(stickers, key=lambda entry: entry["slot"]):
        fields = kits.get(sticker["kit"])
        path = fields and fields.get("sticker_material")
        if not path:
            notes.append(f"sticker {sticker['kit']} is not in the installed game")
            continue
        # The recorded position index wins over the slot the sticker was applied in.
        position = sticker.get("schema", sticker["slot"])
        slot = slots.get(position)
        if not slot:
            notes.append(f"{material.name} has no sticker position {position}")
            continue
        placement = rules.sticker_transform(slot, sticker)
        try:
            decal = game.material(f"stickers/{path}.vmat")
            surface = _sticker_layer(graph, game, decal, sticker, placement, second, (mask_red, mask_green), surface)
        except (Unsupported, KeyError) as reason:
            notes.append(f"sticker {fields.get('name', sticker['kit'])} was not rebuilt ({reason})")
            continue
        drawn += 1
    if not drawn:
        bpy.data.materials.remove(painted)
        return None
    for socket, value in zip(inputs, surface):
        if socket.links:
            tree.links.remove(socket.links[0])
        if isinstance(value, tuple) and len(socket.default_value if hasattr(socket.default_value, '__len__') else ()) == 4:
            value = (*value, 1.0)
        graph.set(socket, value)
    # Keep the sticker math clear of the material's own nodes.
    for index, node in enumerate(n for n in tree.nodes if n not in start):
        node.location = (shader.location.x - 4200 + 220 * (index // 12), shader.location.y - 1400 - 260 * (index % 12))
    painted["mvm_stickers"] = drawn
    return painted


def _slots(root):
    """Each (object, material slot, compiled material name) under an instance."""
    for obj in root.children_recursive:
        if obj.type != 'MESH':
            continue
        for slot in obj.material_slots:
            source = slot.material.get("vmat") if slot.material else None
            name = source.get("Name") if source else None
            if name:
                yield obj, slot, name


def _own_slot(slot, material):
    slot.link = 'OBJECT'
    slot.material = material


def _color_input(material):
    shader = next((node for node in material.node_tree.nodes if node.type == 'BSDF_PRINCIPLED'), None)
    return shader, _upstream_image(shader.inputs['Base Color']) if shader else None


def _pixels(image):
    """An image's stored values, top row first."""
    width, height = image.size
    if not width or not height:
        raise Unsupported(f"{image.name} could not be read")
    values = np.empty(width * height * 4, dtype=np.float32)
    image.pixels.foreach_get(values)
    return values.reshape(height, width, 4)[::-1].copy()


def _packed_image(name, pixels):
    height, width = pixels.shape[:2]
    image = bpy.data.images.new(name, width, height, alpha=True)
    image.pixels.foreach_set(np.ascontiguousarray(pixels[::-1], dtype=np.float32).ravel())
    image.pack()
    return image


def _resized(pixels, shape):
    rows = np.arange(shape[0]) * pixels.shape[0] // shape[0]
    columns = np.arange(shape[1]) * pixels.shape[1] // shape[1]
    return pixels[rows][:, columns]


def _recolored(material, pixels, label):
    painted = material.copy()
    painted.name = f"{material.name} ({label})"
    node = _color_input(painted)[1]
    node.image = _packed_image(painted.name, pixels)
    return painted


def show_stattrak(game, root, value, notes):
    """Point the counter's six digit quads at their atlas cells and let the display glow."""
    for obj, slot, name in list(_slots(root)):
        material = slot.material
        values = game.material(name).values
        if not values.get("F_STATTRAK"):
            continue
        index = list(obj.material_slots).index(slot)
        # The other instances of this counter share the mesh until now.
        obj.data = obj.data.copy()
        obj.material_slots[index].link = 'OBJECT'
        layer = obj.data.uv_layers[0]
        for polygon in obj.data.polygons:
            if polygon.material_index != index:
                continue
            for loop in polygon.loop_indices:
                u, v = layer.data[loop].uv
                # Digit vertices are stored with a negative V in the game's top-left coordinates.
                if 1.0 - v < 0.0:
                    layer.data[loop].uv = (rules.stattrak_u(u, value), v)
        glowing = material.copy()
        glowing.name = f"{material.name} ({value})"
        shader, color = _color_input(glowing)
        if color is not None:
            glowing.node_tree.links.new(color.outputs['Color'], shader.inputs['Emission Color'])
            shader.inputs['Emission Strength'].default_value = values.get("g_flSelfIllumBrightness", 1.0)
        _own_slot(obj.material_slots[index], glowing)


def _outline(text, size):
    """The filled outline of a line of the name tag font: its points and triangles, y up from the baseline."""
    fonts = Path("C:/Windows/Fonts")
    curve = bpy.data.curves.new("Name tag text", 'FONT')
    curve.body = text
    curve.size = size
    curve.align_x, curve.align_y = 'LEFT', 'TOP_BASELINE'
    for name in NAMETAG_FONTS:
        if (fonts / name).is_file():
            curve.font = bpy.data.fonts.load(str(fonts / name), check_existing=True)
            break
    carrier = bpy.data.objects.new("Name tag text", curve)
    bpy.context.scene.collection.objects.link(carrier)
    try:
        mesh = carrier.to_mesh()
        mesh.calc_loop_triangles()
        points = np.array([vertex.co[:2] for vertex in mesh.vertices], dtype=np.float32).reshape(-1, 2)
        triangles = [list(triangle.vertices) for triangle in mesh.loop_triangles]
    finally:
        carrier.to_mesh_clear()
        bpy.data.objects.remove(carrier)
        bpy.data.curves.remove(curve)
    return points, triangles


def _text_coverage(text, size, position, height_px, width_px):
    """How much of each pixel the engraved text covers, top row first."""
    points, triangles = _outline(text, size * height_px)
    # The recipe's corner is where the tops of the capitals sit, as the game draws it.
    capital_height = _outline("H", size * height_px)[0][:, 1].max()
    samples = 4
    covered = np.zeros((height_px * samples, width_px * samples), dtype=bool)
    if len(points):
        # Text grows right and down from that corner; the pixel rows run downwards.
        placed = np.stack([position[0] * width_px + points[:, 0],
                           position[1] * height_px + capital_height - points[:, 1]], axis=1)
        placed *= samples
        for triangle in triangles:
            a, b, c = placed[triangle]
            low = np.maximum(np.floor(np.minimum(np.minimum(a, b), c)).astype(int), 0)
            high = np.minimum(np.ceil(np.maximum(np.maximum(a, b), c)).astype(int),
                              [covered.shape[1], covered.shape[0]])
            if low[0] >= high[0] or low[1] >= high[1]:
                continue
            x, y = np.meshgrid(np.arange(low[0], high[0]) + 0.5, np.arange(low[1], high[1]) + 0.5)

            def side(start, end):
                return (end[0] - start[0]) * (y - start[1]) - (end[1] - start[1]) * (x - start[0])

            first, second, third = side(a, b), side(b, c), side(c, a)
            inside = ((first >= 0) & (second >= 0) & (third >= 0)) | ((first <= 0) & (second <= 0) & (third <= 0))
            covered[low[1]:high[1], low[0]:high[0]] |= inside
    return covered.reshape(height_px, samples, width_px, samples).mean(axis=(1, 3)).astype(np.float32)


def engrave_name(game, root, text, notes):
    """Draw the recorded name onto the name plate's color texture."""
    for obj, slot, name in list(_slots(root)):
        if not Path(name).stem.startswith("nametag"):
            continue
        node = _color_input(slot.material)[1]
        if node is None:
            notes.append(f"{root.name}: the name plate has no color texture to engrave")
            continue
        pixels = _pixels(node.image)
        coverage = _text_coverage(text, NAMETAG_SIZE, NAMETAG_POSITION, pixels.shape[0], pixels.shape[1])[..., None]
        pixels[..., :3] += (NAMETAG_COLOR - pixels[..., :3]) * coverage
        _own_slot(slot, _recolored(slot.material, pixels, text))


def pattern_charm(game, root, seed, notes):
    """Give a charm the color its material computes from the recorded pattern number."""
    variables = {"$KeychainSeed": rules.keychain_seed(seed)}
    for obj, slot, name in list(_slots(root)):
        try:
            values = dict(game.material(name).values)
            if not values.get("F_ENABLE_ADJUSTMENTS"):
                continue
            for parameter, source in rules.dynamic_expressions(game.material_text(name)).items():
                result = rules.evaluate_expression(source, variables)
                if result is not None:
                    values[parameter] = result
            node = _color_input(slot.material)[1]
            if node is None:
                raise Unsupported("it has no color texture")
            pixels = _pixels(node.image)
            mask = 1.0
            if values.get("F_TINT_MASK") and values.get("g_tTintMask"):
                mask = _resized(game.pixels(values["g_tTintMask"]), pixels.shape)[..., 0]
            linear = rules.adjust_color(srgb_to_linear(pixels[..., :3]), np.broadcast_to(mask, pixels.shape[:2]),
                                        values.get("g_fBrightness", 1.0), values.get("g_fContrast", 1.0),
                                        values.get("g_fSaturation", 1.0), values.get("g_fHueShift", 0.0))
            pixels[..., :3] = linear_to_srgb(linear)
            _own_slot(slot, _recolored(slot.material, pixels, f"pattern {seed}"))
        except Exception as reason:
            notes.append(f"{root.name}: pattern {seed} was not applied to {Path(name).stem} ({why(reason)})")


def draw_stickers(game, root, stickers, kits, made, notes):
    """Layer a weapon instance's stickers over every material of it that takes them."""
    drawn = False
    model = root["source_model"]
    markup = game.sticker_markup(model)
    for obj, slot, name in list(_slots(root)):
        layers = obj.data.uv_layers
        if len(layers) < 2:
            continue
        uv_names = (layers[0].name, layers[1].name)
        slots = rules.sticker_slots(markup, obj.data.name)
        key = (slot.material, json.dumps(stickers, sort_keys=True), uv_names, model,
               json.dumps(slots, sort_keys=True))
        if key not in made:
            try:
                made[key] = sticker_material(game, slot.material, game.material(name), stickers, slots, kits, uv_names,
                                             notes)
            except Exception as reason:
                made[key] = None
                notes.append(f"{root.name}: stickers were not drawn on {Path(name).stem} ({why(reason)})")
        if made[key] is not None:
            _own_slot(slot, made[key])
            drawn = True
    return drawn


def apply_items(roots, game, progress=None):
    """Draw the recorded stickers and show each module's counter, name or pattern.

    Returns (changed instances, notes about what could not be rebuilt).
    """
    changed, notes, made, kits = 0, [], {}, None
    modules = {"statTrak": show_stattrak, "nameTag": engrave_name, "charm": pattern_charm}
    for index, root in enumerate(roots, 1):
        if progress:
            progress(f"Preparing stickers and modules {index} of {len(roots)}")
        # Each item fails alone: the instance keeps that item's default look.
        try:
            stickers = json.loads(root.get("source_stickers") or "null")
            if stickers:
                if kits is None:
                    kits = item_definitions(game.items_game(), "sticker_kits")
                changed += draw_stickers(game, root, stickers, kits, made, notes)
        except Exception as reason:
            notes.append(f"{root.name}: stickers were not drawn ({why(reason)})")
        try:
            part = json.loads(root.get("source_item_part") or "null")
            if part:
                modules[part[0]](game, root, part[1], notes)
                changed += 1
        except Exception as reason:
            notes.append(f"{root.name}: the recorded counter, name or charm pattern was not shown ({why(reason)})")
    return changed, list(dict.fromkeys(notes))
