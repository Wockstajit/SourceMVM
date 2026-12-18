"""Foliage that moves in the wind, as material displacement (`csgo_foliage`).

CS2 moves plants in the vertex shader. Three models exist, picked by the material:

* `F_VERTEX_ANIMATION 1`: sway of the whole plant plus flutter of its leaves, masked by the
  painted foliage parameters in the vertex color (red sway, green height, blue flutter);
* `F_VERTEX_ANIMATION 2`: two layers of scrolling noise, masked by the red and blue paint;
* `F_FOLIAGE_ANIMATION 1`: the tree bends about its base, and frond tips wave, masked by the red
  channel of the second foliage stream (`_TEXCOORD_3`).

The formulas follow the reference port of the foliage shaders in Source 2 Viewer
(ValveResourceFormat, MIT). Each becomes a node group that drives the material's displacement, so
the motion renders in EEVEE and Cycles without keys, modifiers or baking. All groups read one shared
`Source wind` group: its Time follows the scene frame, and Direction (Source axes) and Strength
are the game's fixed wind, editable there for the whole map.

Approximations: the game samples a tiling 3D noise texture; Blender's procedural noise stands in
for it, with the lattice density in `Source wind` (Noise Lattice). Branch deflection needs each
branch's pivot in the model's own Source space, which the conversion does not carry through, so
deflected trees bend at the trunk only. The trunk ignores the object's scale.
"""

import math

import bpy


WIND = "Source wind"
SWAY, NOISE, TRUNK = "Source foliage sway", "Source foliage noise", "Source foliage trunk"
WIND_DIRECTION = (0.0, -1.0, 0.0)
WIND_STRENGTH = 0.5
NOISE_LATTICE = 8.0

SWAY_PARAMS = (
    ("Sway Amount", "g_flSwayAmount", 0.25), ("Sway Speed", "g_flSwaySpeed", 1.0),
    ("Sway Scale", "g_flSwayNoiseScale", 1.0), ("Sway Falloff", "g_flSwayFalloff", 1.0),
    ("Flutter Amount", "g_flFlutterAmount", 0.25), ("Flutter Speed", "g_flFlutterSpeed", 1.0),
    ("Flutter Scale", "g_flFlutterNoiseScale", 1.0), ("Flutter Falloff", "g_flFlutterFalloff", 1.0),
)
TRUNK_PARAMS = (
    ("Deflection", "g_flTrunkDeflection", 0.0), ("Start", "g_flTrunkDeflectionStart", 0.0),
    ("End", "g_flTrunkDeflectionEnd", 300.0), ("Noise Level", "g_flTrunkNoiseLevel", 0.5),
    ("Speed", "g_flTrunkAnimSpeed", 1.0), ("Frond Strength", "g_flFrondTipStrength", 2.0),
    ("Frond Falloff", "g_flFrondTipMaskFalloff", 1.0), ("Frond Speed", "g_flFrondTipAnimSpeed", 1.0),
    ("Frond Incoherence", "g_flFrondTipSpatialIncoherence", 1.0),
)


class Nodes:
    """One node per operation inside a group, written like the shader."""

    def __init__(self, group):
        self.group = group
        self.tree = group
        self.count = 0
        self.inputs = self.new('NodeGroupInput').outputs

    def new(self, kind, **settings):
        node = self.tree.nodes.new(kind)
        for key, value in settings.items():
            setattr(node, key, value)
        node.location = (200 * (self.count // 30), -140 * (self.count % 30))
        self.count += 1
        return node

    def set(self, socket, value):
        if isinstance(value, bpy.types.NodeSocket):
            self.tree.links.new(value, socket)
        else:
            socket.default_value = value

    def math(self, operation, *values, clamp=False):
        node = self.new('ShaderNodeMath', operation=operation, use_clamp=clamp)
        for socket, value in zip(node.inputs, values):
            self.set(socket, value)
        return node.outputs[0]

    def vec(self, operation, *values):
        node = self.new('ShaderNodeVectorMath', operation=operation)
        if operation == 'SCALE':
            self.set(node.inputs[0], values[0])
            self.set(node.inputs['Scale'], values[1])
        else:
            for socket, value in zip(node.inputs, values):
                self.set(socket, value)
        return node.outputs['Value' if operation in {'LENGTH', 'DOT_PRODUCT', 'DISTANCE'} else 'Vector']

    def xyz(self, x=0.0, y=0.0, z=0.0):
        node = self.new('ShaderNodeCombineXYZ')
        for socket, value in zip(node.inputs, (x, y, z)):
            self.set(socket, value)
        return node.outputs[0]

    def split(self, vector):
        node = self.new('ShaderNodeSeparateXYZ')
        self.set(node.inputs[0], vector)
        return tuple(node.outputs)

    def wind(self):
        return self.new('ShaderNodeGroup', node_tree=wind_group()).outputs

    def noise(self, at, lattice, signed=True):
        """The game's noise volume at `at` (texture space): xyz in [0, 1], or [-1, 1] when signed."""
        node = self.new('ShaderNodeTexNoise', noise_dimensions='3D')
        node.inputs['Detail'].default_value = 0.0
        self.set(node.inputs['Scale'], lattice)
        self.set(node.inputs['Vector'], at)
        color = node.outputs['Color']
        return self.vec('MULTIPLY_ADD', color, (2.0,) * 3, (-1.0,) * 3) if signed else color

    def source_position(self, unit):
        """World position in Source units and axes (Blender x, y, z = Source y, -x, z)."""
        world = self.new('ShaderNodeNewGeometry').outputs['Position']
        x, y, z = self.split(self.vec('SCALE', world, self.math('DIVIDE', 1.0, unit)))
        return self.xyz(self.math('MULTIPLY', y, -1.0), x, z)

    def finish(self, offset, unit):
        """`offset` in Source units and axes becomes the group's world-space Displacement."""
        self.group.interface.new_socket("Displacement", in_out='OUTPUT', socket_type='NodeSocketVector')
        x, y, z = self.split(self.vec('SCALE', offset, unit))
        output = self.new('NodeGroupOutput')
        self.set(output.inputs[0], self.xyz(y, self.math('MULTIPLY', x, -1.0), z))
        return self.group


def new_group(name, floats):
    group = bpy.data.node_groups.new(name, 'ShaderNodeTree')
    for socket in ("Unit", *floats):
        group.interface.new_socket(socket, in_out='INPUT', socket_type='NodeSocketFloat')
    return group


def wind_group(fps=None):
    """Time in seconds (driven by the frame), the wind's Source direction and strength, and the
    noise lattice density: one place to change the wind of the whole scene."""
    group = bpy.data.node_groups.get(WIND)
    if group is not None:
        return group
    group = bpy.data.node_groups.new(WIND, 'ShaderNodeTree')
    for name, kind in (("Time", "Float"), ("Direction", "Vector"), ("Strength", "Float"),
                       ("Noise Lattice", "Float")):
        group.interface.new_socket(name, in_out='OUTPUT', socket_type=f"NodeSocket{kind}")
    output = group.nodes.new('NodeGroupOutput')
    output.location = (400, 0)
    time = group.nodes.new('ShaderNodeValue')
    time.name = time.label = "Time"
    rate = fps or 64.0
    driver = time.outputs[0].driver_add('default_value').driver
    driver.type = 'SCRIPTED'
    driver.expression = f"frame / {rate:.6g}"
    direction = group.nodes.new('ShaderNodeCombineXYZ')
    direction.label = "Direction (Source axes)"
    for socket, value in zip(direction.inputs, WIND_DIRECTION):
        socket.default_value = value
    values = []
    for name, value in (("Strength", WIND_STRENGTH), ("Noise Lattice", NOISE_LATTICE)):
        node = group.nodes.new('ShaderNodeValue')
        node.name = node.label = name
        node.outputs[0].default_value = value
        values.append(node)
    for index, (node, name) in enumerate(((time, "Time"), (direction, "Direction"),
                                          (values[0], "Strength"), (values[1], "Noise Lattice"))):
        node.location = (0, -150 * index)
        group.links.new(node.outputs[0], output.inputs[name])
    return group


def foliage_params(n, name, low=0.001):
    """ClampFoliageParams on a painted stream: the vertex color, or a named attribute."""
    if name is None:
        source = n.new('ShaderNodeVertexColor').outputs['Color']
    else:
        source = n.new('ShaderNodeAttribute', attribute_type='GEOMETRY', attribute_name=name).outputs['Vector']
    return n.split(n.vec('MINIMUM', n.vec('MAXIMUM', source, (low,) * 3), (1.0,) * 3))


def droop(n, offset):
    """What bends sideways drops by its horizontal length times 0.314."""
    x, y, _ = n.split(offset)
    return n.vec('ADD', offset, n.xyz(z=n.math('MULTIPLY', n.vec('LENGTH', n.xyz(x, y)), -0.314)))


def sway_group():
    """VertexAnimation of foliage_sway_vs."""
    group = bpy.data.node_groups.get(SWAY)
    if group is not None:
        return group
    n = Nodes(new_group(SWAY, [name for name, _, _ in SWAY_PARAMS]))
    i, wind = n.inputs, n.wind()
    position = n.source_position(i["Unit"])
    px, py, pz = foliage_params(n, None)
    t = wind["Time"]
    height = n.math('MULTIPLY_ADD', py, 2.0, -1.0)
    sway_falloff = n.math('POWER', px, i["Sway Falloff"])
    flutter_falloff = n.math('POWER', pz, i["Flutter Falloff"])

    def coordinates(shift, scale, drift, kind):
        at = n.vec('ADD', position, n.vec('SCALE', shift, height))
        at = n.vec('SCALE', n.vec('MULTIPLY', at, scale), i[f"{kind} Scale"])
        return n.vec('ADD', at, n.vec('SCALE', drift, n.math('MULTIPLY', i[f"{kind} Speed"], t)))

    sway_at = coordinates((100.0, 0.0, 50.0), (0.00075, 0.00075, 0.00005), (-0.3, 0.0, -0.03), "Sway")
    _, _, mask = n.split(n.noise(n.vec('MULTIPLY', sway_at, (0.4, 0.4, 0.125)), wind["Noise Lattice"], signed=False))
    mask = n.math('MULTIPLY', n.math('MULTIPLY', mask, mask), 1.5, clamp=True)
    sx, sy, _ = n.split(n.noise(sway_at, wind["Noise Lattice"]))
    direction = n.xyz(n.math('MULTIPLY', sx, 0.5), n.math('MULTIPLY', sy, 0.5), n.math('MULTIPLY', sy, 0.25))
    sway_strength = n.math('MULTIPLY', i["Sway Amount"], 150.0)
    sway = n.vec('ADD', n.vec('SCALE', direction, mask), wind["Direction"])
    sway = n.vec('SCALE', sway, n.math('MULTIPLY', n.math('MULTIPLY', sway_falloff, wind["Strength"]),
                                       n.math('MULTIPLY', sway_strength, mask)))

    flutter_at = coordinates((10.0, 5.0, 5.0), (0.0025, 0.0025, 0.0005), (-0.35, 0.0, 0.1), "Flutter")
    flutter_noise = n.noise(flutter_at, wind["Noise Lattice"])
    flutter = n.vec('ADD', n.vec('MULTIPLY', flutter_noise, wind["Direction"]), n.vec('MULTIPLY', flutter_noise, direction))
    flutter_strength = n.math('MULTIPLY', i["Flutter Amount"], 25.0)
    flutter = n.vec('SCALE', flutter, n.math('MULTIPLY', n.math('MULTIPLY', wind["Strength"], flutter_strength),
                                             flutter_falloff))
    return n.finish(n.vec('ADD', droop(n, sway), droop(n, flutter)), i["Unit"])


def noise_group():
    """AnimateFoliageNoise of foliage_noise_vs."""
    group = bpy.data.node_groups.get(NOISE)
    if group is not None:
        return group
    floats = [f"{kind} {layer}" for layer in (1, 2) for kind in ("Strength", "Falloff")] + ["Use Wind"]
    group = new_group(NOISE, floats)
    for layer in (1, 2):
        for kind in ("Scale", "Speed"):
            group.interface.new_socket(f"Noise {kind} {layer}", in_out='INPUT', socket_type='NodeSocketVector')
    n = Nodes(group)
    i, wind = n.inputs, n.wind()
    position = n.source_position(i["Unit"])
    px, _, pz = foliage_params(n, None)
    total = None
    for layer, mask in ((1, px), (2, pz)):
        at = n.vec('ADD', n.vec('MULTIPLY', position, n.vec('SCALE', i[f"Noise Scale {layer}"], 0.001)),
                   n.vec('SCALE', i[f"Noise Speed {layer}"], wind["Time"]))
        noise = n.noise(at, wind["Noise Lattice"])
        # WindAlignment(noise) * strength when the material follows the scene's wind, else 1.
        aligned = n.math('MULTIPLY', n.math('MULTIPLY_ADD', n.vec('DOT_PRODUCT', noise, wind["Direction"]), 0.67, 0.33),
                         wind["Strength"])
        follow = n.math('ADD', n.math('MULTIPLY', n.math('SUBTRACT', aligned, 1.0), i["Use Wind"]), 1.0)
        power = n.math('MULTIPLY', n.math('POWER', mask, i[f"Falloff {layer}"]), i[f"Strength {layer}"])
        offset = n.vec('SCALE', noise, n.math('MULTIPLY', power, follow))
        total = offset if total is None else n.vec('ADD', total, offset)
    return n.finish(total, i["Unit"])


def deflection_wave(n, t, noise, level):
    """GetDeflectionWave with the smoother noise weighting (the material default)."""
    nx, ny, nz = n.split(noise)
    slow = n.math('SINE', n.math('MULTIPLY', t, 0.71))
    fast = n.math('SINE', n.math('MULTIPLY', t, 1.6))

    def weight(component, start):
        return n.math('ADD', start, n.math('MULTIPLY', n.math('SUBTRACT', n.math('MULTIPLY_ADD', component, 0.95, 0.05),
                                                              start), level))

    slow_weight, fast_weight, base_weight = weight(nx, 0.5), weight(ny, 0.5), weight(nz, 0.0)
    total = n.math('MAXIMUM', n.math('ADD', n.math('ADD', slow_weight, fast_weight), base_weight), 0.01)
    wave = n.math('ADD', n.math('DIVIDE', n.math('ADD', n.math('MULTIPLY', slow, slow_weight),
                                                 n.math('MULTIPLY', fast, fast_weight)), total),
                  n.math('MULTIPLY', n.math('SINE', t), base_weight))
    return n.math('MULTIPLY', wave, n.math('MULTIPLY_ADD', level, 0.5, 1.0))


def trunk_group():
    """AnimateFoliageDeflection of foliage_deflection_vs: the trunk and the frond tips."""
    group = bpy.data.node_groups.get(TRUNK)
    if group is not None:
        return group
    group = new_group(TRUNK, [name for name, _, _ in TRUNK_PARAMS] + ["Frond Use Wind"])
    for kind in ("Noise UV Scale", "Noise UV Speed"):
        group.interface.new_socket(kind, in_out='INPUT', socket_type='NodeSocketVector')
    n = Nodes(group)
    i, wind = n.inputs, n.wind()
    t, raw = wind["Time"], wind["Strength"]
    position = n.source_position(i["Unit"])
    info = n.new('ShaderNodeObjectInfo').outputs['Location']
    ox, oy, oz = n.split(n.vec('SCALE', info, n.math('DIVIDE', 1.0, i["Unit"])))
    origin = n.xyz(n.math('MULTIPLY', oy, -1.0), ox, oz)
    phase = n.math('FRACT', n.math('MULTIPLY', n.math('ADD', n.math('ADD', ox, oy), oz), 0.1))
    direction = n.vec('NORMALIZE', n.vec('ADD', wind["Direction"], (0.0, 0.0001, 0.0)))
    strength = n.math('MULTIPLY', n.vec('LENGTH', wind["Direction"]), raw)
    side = n.vec('CROSS_PRODUCT', direction, (0.0, 0.0, 1.0))
    base = n.vec('ADD', origin, n.vec('SCALE', n.vec('CROSS_PRODUCT', side, direction), i["Start"]))
    speed = i["Speed"]
    bend_strength = n.math('MULTIPLY', i["Deflection"], strength)
    along = n.math('DIVIDE', n.math('SUBTRACT', n.vec('DISTANCE', position, base), i["Start"]),
                   n.math('MAXIMUM', i["End"], 1e-3), clamp=True)
    bend = n.math('MULTIPLY', along, bend_strength)
    noise_at = n.vec('ADD', n.vec('MULTIPLY', base, n.vec('SCALE', i["Noise UV Scale"], 0.001)),
                     n.vec('SCALE', i["Noise UV Speed"], n.math('MULTIPLY', n.math('MULTIPLY', t, 0.1), speed)))
    noise = n.noise(noise_at, wind["Noise Lattice"], signed=False)
    level = n.math('ADD', i["Noise Level"], 0.0, clamp=True)
    wave = deflection_wave(n, n.math('MULTIPLY', n.math('ADD', t, bend), speed), noise, level)
    # Strong wind holds the tree bent instead of letting it swing freely.
    wave = n.math('ADD', wave, n.math('MULTIPLY', n.math('SUBTRACT', n.math('MULTIPLY_ADD', wave, 0.25, -0.5), wave), raw))
    axis_time = n.math('MULTIPLY', n.math('ADD', t, phase), n.math('MULTIPLY', speed, 0.25))
    blend = n.math('MULTIPLY_ADD', n.math('ADD', n.math('SINE', n.math('MULTIPLY', axis_time, 0.71)),
                                          n.math('SINE', n.math('MULTIPLY', axis_time, 1.6))), 0.25, 0.5)
    axis = n.vec('NORMALIZE', n.vec('ADD', direction, n.vec('SCALE', n.vec('SUBTRACT', side, direction), blend)))
    # The game's quaternion rotates by twice the angle whose sine scales its axis.
    rotate = n.new('ShaderNodeVectorRotate', rotation_type='AXIS_ANGLE')
    n.set(rotate.inputs['Vector'], position)
    n.set(rotate.inputs['Center'], base)
    n.set(rotate.inputs['Axis'], axis)
    n.set(rotate.inputs['Angle'], n.math('MULTIPLY', n.math('MULTIPLY', bend, wave), 2.0))
    trunk = n.vec('SUBTRACT', rotate.outputs['Vector'], position)

    tip, _, _ = foliage_params(n, "_TEXCOORD_3", low=0.0)
    mask = n.math('POWER', tip, i["Frond Falloff"])
    frond_time = n.math('MULTIPLY', n.math('MULTIPLY', t, n.math('MULTIPLY_ADD', phase, 0.25, 4.0)),
                        n.math('MULTIPLY', i["Frond Speed"], 0.05))
    frond_at = n.vec('ADD', n.vec('SCALE', n.vec('MULTIPLY', position, n.vec('SCALE', i["Noise UV Scale"], 0.001)),
                                  i["Frond Incoherence"]),
                     n.vec('SCALE', i["Noise UV Speed"], frond_time))
    frond_noise = n.noise(frond_at, wind["Noise Lattice"])
    aligned = n.math('MULTIPLY', n.math('MULTIPLY_ADD', n.vec('DOT_PRODUCT', frond_noise, wind["Direction"]), 0.67, 0.33),
                     raw)
    follow = n.math('ADD', n.math('MULTIPLY', n.math('SUBTRACT', aligned, 1.0), i["Frond Use Wind"]), 1.0)
    frond = n.vec('SCALE', frond_noise, n.math('MULTIPLY', n.math('MULTIPLY', i["Frond Strength"], mask), follow))
    return n.finish(n.vec('ADD', trunk, frond), i["Unit"])


def wind_setup(params):
    """(group, {input: value}, farthest reach in Source units) for a foliage material, or None."""
    p = params
    if p.i("F_FOLIAGE_ANIMATION") == 1:
        values = {name: p.f(key, default) for name, key, default in TRUNK_PARAMS}
        values["End"] = max(values["End"], 1.0)
        values["Frond Use Wind"] = float(p.i("g_bFrondTipUseEnvWind") == 1)
        values["Noise UV Scale"] = p.v("g_vNoiseUvScale", (1.0, 1.0, 1.0))
        values["Noise UV Speed"] = p.v("g_vNoiseUvSpeed", (0.25, 0.25, 0.25))
        trunk = values["Deflection"] * WIND_STRENGTH * 2.0 * 1.5 * (values["Start"] + values["End"])
        reach = trunk + abs(values["Frond Strength"])
        return (trunk_group(), values, reach) if reach > 0 else None
    mode = p.i("F_VERTEX_ANIMATION")
    if mode == 1:
        values = {name: p.f(key, default) for name, key, default in SWAY_PARAMS}
        reach = (150.0 * abs(values["Sway Amount"]) * 2.5 + 25.0 * abs(values["Flutter Amount"]) * 2.0) * WIND_STRENGTH * 1.35
        return (sway_group(), values, reach) if reach > 0 else None
    if mode == 2:
        values = {"Use Wind": float(p.i("g_bUseEnvWind") == 1)}
        for layer in (1, 2):
            values[f"Strength {layer}"] = p.f(f"g_flNoise{layer}Strength", 0.0)
            values[f"Falloff {layer}"] = p.f(f"g_flNoise{layer}MaskFalloff", 1.0)
            values[f"Noise Scale {layer}"] = p.v(f"g_vNoise{layer}Scale", (0.0, 0.0, 0.0))
            values[f"Noise Speed {layer}"] = p.v(f"g_vNoise{layer}Speed", (0.0, 0.0, 0.0))
        reach = (abs(values["Strength 1"]) + abs(values["Strength 2"])) * math.sqrt(3.0)
        return (noise_group(), values, reach) if reach > 0 else None
    return None


def restore_foliage_wind(materials, params_type, unit, fps):
    """Displace every moving `csgo_foliage` material the way the game moves it."""
    adjusted = 0
    for material in materials:
        vmat = material.get("vmat")
        if (not vmat or vmat.get("ShaderName") != "csgo_foliage.vfx" or not material.node_tree
                or "mvm_wind" in material):
            continue
        tree = material.node_tree
        output = next((node for node in tree.nodes if node.type == 'OUTPUT_MATERIAL' and node.is_active_output), None)
        if output is None or output.inputs['Displacement'].is_linked:
            continue
        wind_group(fps)
        setup = wind_setup(params_type(vmat))
        if setup is None:
            continue
        group, values, reach = setup
        node = tree.nodes.new('ShaderNodeGroup')
        node.node_tree = group
        node.label = "Source foliage wind"
        node.location = (output.location.x - 450, output.location.y - 300)
        node.inputs["Unit"].default_value = unit
        for name, value in values.items():
            node.inputs[name].default_value = value
        displace = tree.nodes.new('ShaderNodeVectorDisplacement')
        displace.space = 'WORLD'
        displace.location = (output.location.x - 200, output.location.y - 300)
        displace.inputs['Midlevel'].default_value = 0.0
        displace.inputs['Scale'].default_value = 1.0
        tree.links.new(node.outputs['Displacement'], displace.inputs['Vector'])
        tree.links.new(displace.outputs['Displacement'], output.inputs['Displacement'])
        material.displacement_method = 'DISPLACEMENT'
        if hasattr(material, "max_vertex_displacement"):
            material.max_vertex_displacement = reach * unit
        material["mvm_wind"] = group.name
        adjusted += 1
    return adjusted
