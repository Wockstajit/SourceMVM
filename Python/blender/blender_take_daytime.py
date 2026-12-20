"""Time of day: one keyable hour that turns the sun, warms it toward dusk and dims the sky and
the baked light toward night.

CS2 maps have one fixed sun, so this is not game data. The scene gets two custom properties:
"Time of day" (0 keeps the map exactly as imported, 1 follows the hour) and "Hour" (0 to 24,
noon is the map as built). Both can be keyed, so the light can change during a shot.

At noon the sun stands where the map put it. Every hour turns it 15 degrees around the vertical,
and its height follows a sine that sets it at 6 and 18. Its strength fades out after sunset, and
its color warms near the horizon. The sky and every baked light (lightmaps, ground and probe
light, reflection cubemaps) dim and tint toward dusk, then night.

The baked sunlight keeps the shadows of the map's own sun, which would point the wrong way at any
other hour. So while "Time of day" is on, the baked sunlight switches off and a live sun lamp,
"Time of day sun", lights and shadows everything from the new angle. The lamps the import made
fade out at the same time. Live shadows render slower than the baked ones.

Everything runs on drivers with plain math, so the hour works in a file opened without
running its scripts, in the viewport and in renders.
"""

import math

import bpy
from mathutils import Vector

from blender_take_layers import Graph
from blender_take_lightmaps import GROUND_GROUP, IRRADIANCE_GROUP

ENABLED = "Time of day"
HOUR = "Hour"
GROUP = "Source time of day"
LAMP = "Time of day sun"
DONE = "mvm_time_of_day"
BAKED_GROUPS = (IRRADIANCE_GROUP, GROUND_GROUP, "Source probe irradiance", "Source baked reflection probes",
                "Source metal bounce")
LIGHT_OUTPUTS = {"Irradiance", "Back irradiance", "Radiance"}

NIGHT_SKY = (0.015, 0.022, 0.05)
DUSK_SKY = (0.85, 0.5, 0.35)
NIGHT_LIGHTMAP = (0.06, 0.07, 0.1)
DUSK_LIGHTMAP = (0.85, 0.65, 0.5)
WARM_SUN = (1.0, 0.42, 0.16)

# Driver expressions (Blender's simple expressions: no Python needed to evaluate them).
H = "(12 + (h - 12) * on)"
RISE = f"sin(3.14159265 * ({H} - 6) / 12)"


def smooth(low, high, value):
    t = f"min(max(({value} - ({low})) / {high - low}, 0), 1)"
    return f"({t} * {t} * (3 - 2 * {t}))"


SUN_UP = smooth(0.0, 0.2, RISE)
WARM = f"(1 - {smooth(0.05, 0.6, RISE)})"


def add_controls(scene):
    if ENABLED not in scene:
        scene[ENABLED] = 0
        scene.id_properties_ui(ENABLED).update(min=0, max=1, description=(
            "1 lights the map for the Hour below with live sun shadows; 0 keeps it as imported"))
    if HOUR not in scene:
        scene[HOUR] = 12.0
        scene.id_properties_ui(HOUR).update(min=0.0, max=24.0, description="Hour of the day; 12 is the map as built")


def drive(owner, path, index, expression, scene):
    curve = owner.driver_add(path, index) if index is not None else owner.driver_add(path)
    driver = curve.driver
    driver.type = 'SCRIPTED'
    for name, prop in (("h", HOUR), ("on", ENABLED)):
        variable = driver.variables.new()
        variable.name = name
        variable.type = 'SINGLE_PROP'
        variable.targets[0].id_type = 'SCENE'
        variable.targets[0].id = scene
        variable.targets[0].data_path = f'["{prop}"]'
    driver.expression = expression
    return curve


def daytime_group(scene):
    """Sky and lightmap color factors, and the share of baked sunlight left, for the hour."""
    group = bpy.data.node_groups.get(GROUP)
    if group is not None:
        return group
    group = bpy.data.node_groups.new(GROUP, 'ShaderNodeTree')
    for name, kind in (("Sky", "Color"), ("Lightmap", "Color"), ("Baked sun", "Float")):
        group.interface.new_socket(name=name, in_out='OUTPUT', socket_type=f"NodeSocket{kind}")
    g = Graph(group)
    rise = g.node('ShaderNodeValue', label="Sun height")
    drive(rise.outputs[0], 'default_value', None, RISE, scene)
    baked = g.node('ShaderNodeValue', label="Baked sunlight share")
    drive(baked.outputs[0], 'default_value', None, "1 - on", scene)
    height = rise.outputs[0]
    day = g.smoothstep(-0.3, 0.25, height)
    clear = g.smoothstep(0.05, 0.6, height)          # 1 - warm

    def look(night, dusk):
        return g.vmix(night, g.vmix(dusk, (1.0, 1.0, 1.0), clear), day)

    output = g.node('NodeGroupOutput')
    g.set(output.inputs['Sky'], look(NIGHT_SKY, DUSK_SKY))
    g.set(output.inputs['Lightmap'], look(NIGHT_LIGHTMAP, DUSK_LIGHTMAP))
    g.set(output.inputs['Baked sun'], baked.outputs[0])
    return group


def scale_outputs(tree, daytime, factor):
    """Multiply the light a baked-light group returns by the hour's `factor` output."""
    output = next((node for node in tree.nodes if node.type == 'GROUP_OUTPUT'), None)
    if output is None or tree.get(DONE):
        return False
    changed = False
    for socket in output.inputs:
        if socket.name not in LIGHT_OUTPUTS or not socket.is_linked:
            continue
        source = socket.links[0].from_socket
        hour = tree.nodes.new('ShaderNodeGroup')
        hour.node_tree = daytime
        hour.location = (output.location.x - 400, output.location.y - 250)
        dim = tree.nodes.new('ShaderNodeVectorMath')
        dim.operation = 'MULTIPLY'
        dim.location = (output.location.x - 200, output.location.y - 100)
        tree.links.new(source, dim.inputs[0])
        tree.links.new(hour.outputs[factor], dim.inputs[1])
        tree.links.new(dim.outputs['Vector'], socket)
        changed = True
    tree[DONE] = True
    return changed


def fade_baked_sun(daytime):
    """Switch the baked sunlight off while the hour drives a live sun."""
    group = bpy.data.node_groups.get(IRRADIANCE_GROUP)
    direct = None if group is None else next((node for node in group.nodes
                                              if node.label == "Baked direct sunlight"), None)
    if direct is None or not direct.inputs['Scale'].is_linked:
        return False
    strength = direct.inputs['Scale'].links[0].from_socket
    hour = group.nodes.new('ShaderNodeGroup')
    hour.node_tree = daytime
    hour.location = (direct.location.x - 400, direct.location.y - 250)
    share = group.nodes.new('ShaderNodeMath')
    share.operation = 'MULTIPLY'
    share.location = (direct.location.x - 200, direct.location.y - 200)
    group.links.new(strength, share.inputs[0])
    group.links.new(hour.outputs['Baked sun'], share.inputs[1])
    group.links.new(share.outputs[0], direct.inputs['Scale'])
    return True


def dim_world(world, daytime):
    """The visible sky follows the hour."""
    if world is None or not world.node_tree or world.get(DONE):
        return False
    tree = world.node_tree
    for background in [node for node in tree.nodes if node.type == 'BACKGROUND']:
        color = background.inputs['Color']
        if color.is_linked and color.links[0].from_node.type == 'GROUP':
            continue    # reflection probes: dimmed inside their group
        hour = tree.nodes.new('ShaderNodeGroup')
        hour.node_tree = daytime
        hour.location = (background.location.x - 400, background.location.y - 250)
        dim = tree.nodes.new('ShaderNodeVectorMath')
        dim.operation = 'MULTIPLY'
        dim.location = (background.location.x - 200, background.location.y - 150)
        if color.is_linked:
            tree.links.new(color.links[0].from_socket, dim.inputs[0])
        else:
            dim.inputs[0].default_value = tuple(color.default_value)[:3]
        tree.links.new(hour.outputs['Sky'], dim.inputs[1])
        tree.links.new(dim.outputs['Vector'], color)
    world[DONE] = True
    return True


def sun_angles(sun):
    """Height and compass angle of the direction toward the sun, radians, Blender axes."""
    toward = (sun.matrix_world.to_3x3() @ Vector((0.0, 0.0, 1.0))).normalized()
    return math.asin(max(-1.0, min(1.0, toward.z))), math.atan2(toward.y, toward.x)


def aim_expressions(height, compass):
    """Drivers for the hour's sun: its height and compass angle."""
    elevation = f"asin(min(max({math.sin(height):.8g} * {RISE}, -1), 1))"
    azimuth = f"({compass:.8g} + 0.26179939 * ({H} - 12))"
    return elevation, azimuth


def add_live_sun(scene, sun, daytime_collection):
    """A sun lamp that lights and shadows everything from the hour's angle while the hour is on."""
    height, compass = sun_angles(sun)
    data = sun.data.copy()
    data.name = LAMP
    lamp = bpy.data.objects.new(LAMP, data)
    daytime_collection.objects.link(lamp)
    lamp.location = sun.matrix_world.translation
    lamp.rotation_mode = 'XYZ'
    elevation, azimuth = aim_expressions(height, compass)
    # Lamps shine along their -Z: tilt from straight down by the elevation, turn to the compass angle.
    drive(lamp, 'rotation_euler', 0, f"1.57079633 - {elevation}", scene)
    lamp.rotation_euler[1] = 0.0
    drive(lamp, 'rotation_euler', 2, f"{azimuth} + 1.57079633", scene)
    energy = data.energy
    drive(data, 'energy', None, f"{energy:.8g} * on * {SUN_UP}", scene)
    for index, (base, warm) in enumerate(zip(sun.data.color, WARM_SUN)):
        drive(data, 'color', index, f"{base:.6g} + ({warm - base:.6g}) * 0.8 * {WARM}", scene)
    return lamp


def fade_imported_suns(scene):
    """The import's own sun lamps give way to the live sun while the hour is on."""
    faded = 0
    for obj in scene.objects:
        if obj.type != 'LIGHT' or obj.data.type != 'SUN' or obj.name == LAMP or obj.data.animation_data:
            continue
        drive(obj.data, 'energy', None, f"{obj.data.energy:.8g} * (1 - on)", scene)
        faded += 1
    return faded


def follow_sun_group(scene, sun):
    """Keep the water caustics' shared sun on the hour's sun."""
    group = bpy.data.node_groups.get("Source sun")
    if group is None:
        return
    direction = group.nodes.get("Direction")
    shade = group.nodes.get("Color")
    if direction is None or shade is None:
        return
    height, compass = sun_angles(sun)
    elevation, azimuth = aim_expressions(height, compass)
    cosine = f"sqrt(max(1 - pow(sin({elevation}), 2), 0))"
    drive(direction.inputs[0], 'default_value', None, f"{cosine} * cos({azimuth})", scene)
    drive(direction.inputs[1], 'default_value', None, f"{cosine} * sin({azimuth})", scene)
    drive(direction.inputs[2], 'default_value', None, f"sin({elevation})", scene)
    base = tuple(shade.outputs[0].default_value)[:3]
    brightness = max(base) or 1.0
    for index, (channel, warm) in enumerate(zip(base, WARM_SUN)):
        tint = channel / brightness
        drive(shade.outputs[0], 'default_value', index,
              f"{brightness:.8g} * ({tint:.6g} + ({warm - tint:.6g}) * 0.8 * {WARM} * on) * (1 - on + on * {SUN_UP})",
              scene)


def add_time_of_day(scene, sun):
    """Add the hour controls and hook every light source to them. Returns True when added."""
    if sun is None or scene.get(DONE):
        return False
    add_controls(scene)
    daytime = daytime_group(scene)
    for group in list(bpy.data.node_groups):
        if group.bl_idname == 'ShaderNodeTree' and group.name.startswith(BAKED_GROUPS):
            scale_outputs(group, daytime, 'Lightmap')
    fade_baked_sun(daytime)
    dim_world(scene.world, daytime)
    follow_sun_group(scene, sun)
    lighting = scene.collection.children.get("Lighting") or scene.collection
    collection = bpy.data.collections.new("Time of day")
    lighting.children.link(collection)
    # Copy the sun before its energy is driven, then fade every imported sun but the copy.
    add_live_sun(scene, sun, collection)
    fade_imported_suns(scene)
    scene[DONE] = True
    return True
