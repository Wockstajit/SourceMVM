"""Engine-free rules for the stickers, charms and StatTrak counters of a take.

Each rule mirrors what the installed game does with the recorded numbers: the sticker and digit
mapping of its csgo_weapon.vfx shader, the pattern value its client hands a charm's material, and the
expressions those materials evaluate with it. Nothing here needs Blender.
"""

import ast
import math
import re

import numpy as np

_LUMINANCE = np.array([0.2125, 0.7154, 0.0721], dtype=np.float32)

# In Source units: a module farther than this from every bone of its gun was left behind (a charm
# hangs up to about 30 from the root), and a skeleton this far from its own model was never set up.
MODULE_REACH = 40.0
BONE_REACH = 64.0

# The digit atlas is sixteen cells wide. Cell 0 is blank and cells 1 to 10 are the digits 0 to 9.
DIGIT_CELL = 0.0625
STATTRAK_DIGITS = 6


def keychain_seed(seed):
    """The client's $KeychainSeed: the recorded pattern number over 100000."""
    return min(max(seed / 100000.0, 0.0), 1.0)


def module_kind(model):
    """Which recorded value a model the game hangs on a weapon shows, or None for other models."""
    path = model.lower()
    if "weapons/models/shared/stattrak/" in path:
        return "statTrak"
    if "weapons/models/shared/nametag/" in path:
        return "nameTag"
    return "charm" if "weapons/keychains/" in path else None


def _multiply(a, b):
    """The product of two (x, y, z, w) quaternions."""
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (aw * bx + ax * bw + ay * bz - az * by, aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw, aw * bw - ax * bx - ay * by - az * bz)


def _turn(rotation, vector):
    x, y, z, w = rotation
    return _multiply(_multiply(rotation, (*vector, 0.0)), (-x, -y, -z, w))[:3]


def relative_to(base, transform):
    """A recorded transform (position, quaternion, scale) as seen from another."""
    x, y, z, w = base[3:7]
    inverse = (-x, -y, -z, w)
    offset = _turn(inverse, [transform[axis] - base[axis] for axis in range(3)])
    return [*(value / base[7] for value in offset), *_multiply(inverse, transform[3:7]), transform[7] / base[7]]


def carried_by(base, local):
    """The world transform of one given relative to `base`."""
    offset = _turn(base[3:7], [local[axis] * base[7] for axis in range(3)])
    return [*(base[axis] + offset[axis] for axis in range(3)), *_multiply(base[3:7], local[3:7]), base[7] * local[7]]


def settle_modules(entities, assets):
    """One frame's entities with each weapon module where the game would draw it.

    The game only sets up what it draws. A world module can record a skeleton left at the map origin,
    the modules of the spectated player's own world gun, which is never drawn in first person, stay
    wherever they were last placed, and a module left behind can linger away from every gun. The
    spectated player's modules become "povModule", to be hidden along with that gun.
    """
    guns = {entity["handle"]: entity for entity in entities
            if entity["role"] in {"weapon", "droppedWeapon", "povWeapon"}}
    held = next((entity for entity in entities if entity["role"] == "viewWeapon"), None)
    first_person = {module_kind(assets[entity["asset"]]["model"]): entity for entity in entities
                    if entity["role"] == "viewAttachment"}
    settled = []
    for entity in entities:
        if entity["role"] != "weaponModule":
            settled.append(entity)
            continue
        gun = guns.get(entity.get("wearer"))
        own = gun is not None and gun["role"] == "povWeapon"
        module = dict(entity, role="povModule") if own else dict(entity)
        drawn = first_person.get(module_kind(assets[entity["asset"]]["model"]))
        if own and held is not None:
            if not (drawn and held["bones"] and gun["bones"]):
                continue
            moved = lambda transform: carried_by(gun["bones"][0], relative_to(held["bones"][0], transform))
            module.update(asset=drawn["asset"], world=moved(drawn["world"]),
                          bones=[moved(bone) for bone in drawn["bones"]])
        else:
            if gun is not None and gun["bones"] and min(
                    math.dist(bone[:3], entity["world"][:3]) for bone in gun["bones"]) > MODULE_REACH:
                continue
            if entity["bones"] and math.dist(entity["bones"][0][:3], entity["world"][:3]) > BONE_REACH:
                module["bones"] = []
        settled.append(module)
    return settled


def module_values(entities, assets):
    """What each weapon module in one scene frame shows: (handle, asset) -> (kind, value).

    A third-person module names its weapon; a first-person one belongs to the held view model. A module
    whose weapon records no value is left out, so it keeps the game's default look.
    """
    weapons = {entity["handle"]: entity for entity in entities
               if entity["role"] in {"weapon", "droppedWeapon", "povWeapon"}}
    held = next((entity for entity in entities if entity["role"] == "viewWeapon"), None)
    shown = {}
    for entity in entities:
        kind = module_kind(assets[entity["asset"]]["model"])
        if not kind:
            continue
        owner = held if entity["role"] == "viewAttachment" else weapons.get(entity.get("wearer"))
        value = owner.get(kind) if owner else None
        if kind == "charm" and value is not None:
            value = value.get("seed")
        if value is not None:
            shown[entity["handle"], entity["asset"]] = (kind, value)
    return shown


def sticker_slots(markup, mesh_name):
    """The sticker positions a model's StickerMarkup gives one of its meshes, by position index.

    A weapon can carry a second body mesh with positions of its own, so `mesh_name` (the model name
    and the mesh name joined by dots) picks which set applies.
    """
    parts = mesh_name.split('.')
    return {entry.get("Index"): entry for entry in markup if entry.get("Mesh") in parts}


def sticker_transform(slot, sticker):
    """The offset, scale and rotation (in turns) one sticker is drawn with.

    `slot` is the weapon's StickerMarkup entry the sticker sits in; the item's own offset and rotation
    move it from there.
    """
    offset = slot["Offset"]
    return ((offset[0] + sticker.get("offsetX", 0.0), offset[1] + sticker.get("offsetY", 0.0)),
            abs(slot["Scale"]),
            (slot.get("Rotation", 0.0) + sticker.get("rotation", 0.0)) / 360.0)


def sticker_uv(uv, offset, scale, turns):
    """Where a weapon's second UV set samples a sticker, both in the game's top-left coordinates."""
    x = (uv[0] - 0.5 - offset[0]) * scale
    y = (uv[1] - 0.5 - offset[1]) * scale
    angle = turns * math.tau
    cos, sin = math.cos(angle), math.sin(angle)
    return x * cos - y * sin + 0.5, x * sin + y * cos + 0.5


def stattrak_cell(value, position):
    """The atlas cell shown by one of the six digits, the leftmost being position 0."""
    above = value // 10 ** (STATTRAK_DIGITS - 1 - position)
    # A leading zero stays blank; the last digit always shows.
    return int(above != 0 or position == STATTRAK_DIGITS - 1) + above % 10


def stattrak_u(u, value):
    """The U a digit vertex samples. Its whole part says which digit the vertex belongs to."""
    whole = math.floor(u) - 1.0
    position = min(max(int(whole), 0), STATTRAK_DIGITS - 1)
    return u - whole * DIGIT_CELL + stattrak_cell(value, position) * DIGIT_CELL


def dynamic_expressions(vmat_text):
    """The expressions of a material Source 2 Viewer wrote as text, by parameter name."""
    block = re.search(r'"DynamicParams"\s*\{(.*?)\n\t?\}', vmat_text.replace('\r\n', '\n'), re.S)
    if not block:
        return {}
    return dict(re.findall(r'^\s*"([^"]+)"\s+"(.*?)"\s*$', block.group(1), re.M | re.S))


def adjust_color(color, mask, brightness=1.0, contrast=1.0, saturation=1.0, hue=0.0):
    """The shader's color adjustments on linear RGB: contrast and brightness, a hue turn (degrees) about
    the gray axis that leaves grays alone, then saturation, all where the tint mask asks for them."""
    color = np.asarray(color, dtype=np.float32)
    adjusted = np.clip((0.5 + (color - 0.5) * contrast) * brightness, 0.0, 1.0)
    angle = math.radians(hue)
    axis = np.full(3, 1.0 / math.sqrt(3.0), dtype=np.float32)
    turned = (adjusted * math.cos(angle) + np.cross(np.broadcast_to(axis, adjusted.shape), adjusted) * math.sin(angle)
              + axis * (adjusted @ axis)[..., None] * (1.0 - math.cos(angle)))
    high, low = adjusted.max(axis=-1), adjusted.min(axis=-1)
    colorfulness = np.divide(high - low, high, out=np.zeros_like(high), where=high > 0.0)
    gray = (adjusted @ _LUMINANCE)[..., None]
    turned = gray + (turned - gray) * (colorfulness ** 0.125)[..., None]
    gray = (turned @ _LUMINANCE)[..., None]
    result = np.clip(gray + (turned - gray) * saturation, 0.0, 1.0)
    weight = np.asarray(mask, dtype=np.float32)[..., None]
    return color + (result - color) * weight


_FUNCTIONS = {
    "lerp": lambda a, b, t: a + (b - a) * t,
    "clamp": lambda x, low, high: min(max(x, low), high),
    "frac": lambda x: x - math.floor(x),
    "pow": math.pow, "sin": math.sin, "cos": math.cos, "abs": abs,
}
_VECTORS = {"float2", "float3", "float4"}
_OPERATORS = {ast.Add: lambda a, b: a + b, ast.Sub: lambda a, b: a - b, ast.Mult: lambda a, b: a * b,
              ast.Div: lambda a, b: a / b if b else 0.0}
_COMPARISONS = {ast.Lt: lambda a, b: a < b, ast.LtE: lambda a, b: a <= b, ast.Gt: lambda a, b: a > b,
                ast.GtE: lambda a, b: a >= b}


def evaluate_expression(source, variables):
    """Evaluate a material's dynamic expression, or return None when it needs a value we do not have.

    The text is what Source 2 Viewer writes for a material: optional `name = value;` lines and one
    `return value;`, over numbers, a few functions and `$` attributes. A vector comes back as a tuple.
    """
    values = {name.lstrip('$'): float(value) for name, value in variables.items()}

    def walk(node):
        if isinstance(node, ast.Constant) and isinstance(node.value, (int, float)):
            return float(node.value)
        if isinstance(node, ast.Name):
            return values[node.id]
        if isinstance(node, ast.UnaryOp) and isinstance(node.op, ast.USub):
            return -walk(node.operand)
        if isinstance(node, ast.BinOp) and type(node.op) in _OPERATORS:
            return _OPERATORS[type(node.op)](walk(node.left), walk(node.right))
        if isinstance(node, ast.Compare) and len(node.ops) == 1 and type(node.ops[0]) in _COMPARISONS:
            return float(_COMPARISONS[type(node.ops[0])](walk(node.left), walk(node.comparators[0])))
        if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and not node.keywords:
            arguments = [walk(argument) for argument in node.args]
            if node.func.id in _VECTORS:
                return tuple(arguments)
            return _FUNCTIONS[node.func.id](*arguments)
        raise KeyError(ast.dump(node))

    try:
        for statement in source.replace('\\n', '\n').replace('$', '').split(';'):
            statement = statement.strip()
            if not statement:
                continue
            returns = statement.startswith("return ")
            name, separator, body = (None, True, statement[7:]) if returns else statement.partition('=')
            if not separator:
                return None
            result = walk(ast.parse(body.strip(), mode='eval').body)
            if returns:
                return result
            values[name.strip()] = result
    except (KeyError, SyntaxError, ValueError, TypeError, OverflowError):
        return None
    return None
