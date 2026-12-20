"""CS2 water (`csgo_water_fancy`): depth fog and color decay, moving waves, a Fresnel mirror,
sun caustics on the bed, foam and floating debris.

The game shades water from the scene depth behind its surface. A Blender material cannot read
that, so `measure_water` measures it once: each water mesh is cut into a grid and every vertex
gets the vertical distance down to the first solid surface (`WaterDepth`, Source units) and how
brightly the sun lights the bed there (`WaterBedLight`: the bed's albedo luminance x sun
luminance x N.L, 0 in shadow). The shader turns the vertical depth into the game's water column
along each view ray.

`restore_water_materials` then rebuilds each water material after the shader in Source 2 Viewer
(ValveResourceFormat), without its screen-space parts: the bed is seen straight through instead
of refracted and blurred, reflections come from the renderer instead of the screen, and the
interactive effects map (shots and players disturbing the water) is left neutral. Waves, foam,
debris and caustics move with the frame. One shared group, "Source sun", holds the sun direction
and color the caustics follow.
"""

import math

import bmesh
import bpy
import numpy as np
from mathutils import Vector

from blender_take_layers import Graph, Params, srgb_to_linear
from blender_take_wind import wind_group

SHADER = "csgo_water_fancy.vfx"
DEPTH = "WaterDepth"
BED_LIGHT = "WaterBedLight"
PAINT = "_TEXCOORD_4"      # x roughness, y foam, z debris, as painted
SUN = "Source sun"
MEASURED = "mvm_water_measured"
BUILT = "mvm_water"

GRID = 48.0                # Source units between grid vertices
MAX_VERTICES = 60000       # per mesh; the grid stays coarser beyond that
SUBDIVIDE_PASSES = 12
MAX_DEPTH = 2048.0         # Source units where nothing lies below (open sea)
BURIED_REACH = 512.0       # solid ground this close above a vertex means it runs into the bank
SUN_REACH = 32768.0
FILL_RINGS = 2             # grid steps a missing depth borrows from measured neighbours
HOPS = 8                   # see-through surfaces a ray passes before it gives up
WAVE_ITERATIONS = 4        # most wave octaves sampled
LUMA = (0.2125, 0.7154, 0.0721)


# Measuring

def is_water(material):
    vmat = material.get("vmat") if material else None
    return bool(vmat) and vmat.get("ShaderName") == SHADER


def water_objects(scene):
    return [obj for obj in scene.objects if obj.type == 'MESH' and obj.material_slots
            and all(is_water(slot.material) for slot in obj.material_slots)]


def scene_sun(scene):
    """The map's light_environment lamp (it may be hidden when baked light stands in for it)."""
    suns = [obj for obj in scene.objects if obj.type == 'LIGHT' and obj.data.type == 'SUN'
            and obj.get("source_kind") == "light_environment"]
    return max(suns, key=lambda obj: obj.data.energy, default=None)


def sun_light(sun):
    """(unit direction toward the sun, linear color x irradiance), Blender axes."""
    toward = (sun.matrix_world.to_3x3() @ Vector((0.0, 0.0, 1.0))).normalized()
    return toward, tuple(c * sun.data.energy for c in sun.data.color)


def subdivide(mesh, edge):
    """Split edges longer than `edge` (mesh units) until none is or the vertex budget is spent."""
    bm = bmesh.new()
    bm.from_mesh(mesh)
    try:
        for _ in range(SUBDIVIDE_PASSES):
            long_edges = [item for item in bm.edges if item.calc_length() > edge]
            if not long_edges or len(bm.verts) + len(long_edges) > MAX_VERTICES:
                break
            bmesh.ops.subdivide_edges(bm, edges=long_edges, cuts=1, use_grid_fill=True)
            bmesh.ops.triangulate(bm, faces=[face for face in bm.faces if len(face.verts) > 4])
        bm.to_mesh(mesh)
    finally:
        bm.free()
    mesh.update()


def hit_material(obj, index):
    slots = obj.material_slots
    if not slots:
        return None
    polygons = obj.data.polygons if obj.type == 'MESH' else ()
    slot = polygons[index].material_index if index < len(polygons) else 0
    return slots[slot].material if slot < len(slots) else None


def solid(obj, index):
    """Whether a ray stops here: anything drawn that is neither water nor a tool brush."""
    if obj.hide_render or obj.type != 'MESH':
        return False
    material = hit_material(obj, index)
    if material is None:
        return True
    shader = (material.get("vmat") or {}).get("ShaderName", "")
    return shader != SHADER and not shader.startswith("tools")


def casts_shadow(obj, index):
    """Solid and not see-through (glass, effect cards)."""
    if not solid(obj, index):
        return False
    material = hit_material(obj, index)
    return material is None or getattr(material, "surface_render_method", "") != 'BLENDED'


def first_hit(scene, depsgraph, origin, direction, reach, accept, eps):
    """(distance, object, polygon, normal) of the first surface `accept` stops at, or None."""
    start, travelled = origin + direction * eps, eps
    for _ in range(HOPS):
        hit, location, normal, index, obj, _ = scene.ray_cast(depsgraph, start, direction,
                                                              distance=reach - travelled)
        if not hit:
            return None
        travelled = (location - origin).length
        original = getattr(obj, "original", obj)
        if accept(original, index):
            return travelled, original, index, normal
        start = location + direction * eps
        travelled += eps
    return None


def albedo_luma(material, cache):
    """Mean linear luminance of a material's base color: its color texture, else its value."""
    if material is None:
        return 0.5
    if material.name in cache:
        return cache[material.name]
    value = None
    tree = material.node_tree
    shader = next((node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED'), None) if tree else None
    if shader is not None:
        socket = shader.inputs['Base Color']
        pending, seen = [socket], set()
        while pending and value is None:
            current = pending.pop()
            for link in current.links:
                node = link.from_node
                if node.name in seen:
                    continue
                seen.add(node.name)
                if node.type == 'TEX_IMAGE' and node.image is not None:
                    value = image_luma(node.image)
                    break
                pending.extend(item for item in node.inputs if item.is_linked)
        if value is None and not socket.is_linked:
            value = sum(c * w for c, w in zip(socket.default_value[:3], LUMA))
    cache[material.name] = 0.5 if value is None else value
    return cache[material.name]


def image_luma(image):
    try:
        width, height = image.size
        if not width or not height or image.channels < 3:
            return None
        pixels = np.empty(width * height * image.channels, np.float32)
        image.pixels.foreach_get(pixels)
        rgb = pixels.reshape(-1, image.channels)[::max(1, width * height // 65536), :3].astype(np.float64)
        if image.colorspace_settings.name == 'sRGB' and not image.is_float:
            rgb = np.where(rgb <= 0.04045, rgb / 12.92, ((rgb + 0.055) / 1.055) ** 2.4)
        return float(np.clip(rgb, 0.0, None).mean(axis=0) @ np.asarray(LUMA))
    except (RuntimeError, ValueError):
        return None


def welded(positions, edges, tolerance):
    """Index of each vertex among distinct positions, and the edges between those positions.
    Converted water comes as loose triangles, so neighbours share positions, not vertices."""
    keys = np.round(np.asarray(positions, np.float64) / tolerance).astype(np.int64)
    _, inverse = np.unique(keys, axis=0, return_inverse=True)
    inverse = inverse.reshape(-1)
    return inverse, inverse[np.asarray(edges, np.int64).reshape(-1, 2)]


def spread(values, known, edges, rings, unlimited=None):
    """Unknown values next to known ones take the mean of those, ring by ring: `rings` rings for
    every vertex, without a limit for the `unlimited` ones. Returns the values and what is known."""
    values = np.asarray(values, np.float64).copy()
    known = np.asarray(known, bool).copy()
    unlimited = np.zeros(len(values), bool) if unlimited is None else np.asarray(unlimited, bool)
    edges = np.asarray(edges, np.int64).reshape(-1, 2)
    if not len(edges):
        return values, known
    a, b = edges[:, 0], edges[:, 1]
    for ring in range(len(values)):
        if known.all() or not known.any():
            break
        open_ = ~known if ring < rings else ~known & unlimited
        total = np.zeros(len(values))
        count = np.zeros(len(values), np.int64)
        for u, v in ((a, b), (b, a)):
            take = known[v] & open_[u]
            np.add.at(total, u[take], values[v[take]])
            np.add.at(count, u[take], 1)
        fill = count > 0
        if not fill.any():
            break
        values[fill] = total[fill] / count[fill]
        known |= fill
    return values, known


def measure_object(scene, depsgraph, obj, unit, sun, luma_cache):
    mesh = obj.data
    matrix = obj.matrix_world.copy()
    count = len(mesh.vertices)
    local = np.empty(count * 3, np.float32)
    mesh.vertices.foreach_get("co", local)
    local = local.reshape(-1, 3)
    edges = np.empty(len(mesh.edges) * 2, np.int64)
    mesh.edges.foreach_get("vertices", edges)
    down, up = Vector((0.0, 0.0, -1.0)), Vector((0.0, 0.0, 1.0))
    eps = 0.01 * unit
    depth = np.full(count, MAX_DEPTH)
    found = np.zeros(count, bool)
    buried = np.zeros(count, bool)
    light = np.zeros(count)
    lit_known = np.zeros(count, bool)
    toward = sun_luma = None
    if sun is not None:
        toward, color = sun
        sun_luma = sum(c * w for c, w in zip(color, LUMA))
    world = [matrix @ Vector(point) for point in local]
    for index, point in enumerate(world):
        bed = first_hit(scene, depsgraph, point, down, MAX_DEPTH * unit, solid, eps)
        if bed is None:
            buried[index] = first_hit(scene, depsgraph, point, up, BURIED_REACH * unit, solid, eps) is not None
            continue
        distance, hit, polygon, normal = bed
        depth[index], found[index] = distance / unit, True
        if toward is None:
            continue
        facing = max(normal.normalized().dot(toward), 0.0)
        if facing <= 0.0:
            lit_known[index] = True
            continue
        bed_point = point + down * distance + normal.normalized() * eps
        blocker = first_hit(scene, depsgraph, bed_point, toward, SUN_REACH * unit, casts_shadow, eps)
        if blocker is not None and blocker[3].dot(toward) > 0.0:
            continue        # the bed point lies inside geometry; its neighbours decide
        lit_known[index] = True
        if blocker is None:
            light[index] = albedo_luma(hit_material(hit, polygon), luma_cache) * sun_luma * facing
    positions, joined = welded(np.asarray([tuple(p) for p in world]), edges, 0.1 * unit)
    distinct = int(positions.max()) + 1 if count else 0

    def per_position(values, mask):
        merged = np.zeros(distinct)
        known = np.zeros(distinct, bool)
        merged[positions[mask]] = values[mask]
        known[positions[mask]] = True
        return merged, known

    merged, known = per_position(depth, found)
    under = np.zeros(distinct, bool)
    under[positions[buried]] = True
    merged, known = spread(merged, known, joined, FILL_RINGS, under)
    depth = np.where(known[positions], merged[positions], MAX_DEPTH)
    attribute = mesh.attributes.get(DEPTH) or mesh.attributes.new(DEPTH, 'FLOAT', 'POINT')
    attribute.data.foreach_set("value", depth.astype(np.float32))
    if toward is not None:
        merged, known = per_position(light, lit_known)
        merged, known = spread(merged, known, joined, FILL_RINGS)
        light = np.where(known[positions], merged[positions], 0.0)
        attribute = mesh.attributes.get(BED_LIGHT) or mesh.attributes.new(BED_LIGHT, 'FLOAT', 'POINT')
        attribute.data.foreach_set("value", light.astype(np.float32))
    obj[MEASURED] = True
    return int(found.sum())


def measure_water(scene, unit):
    """Cut every water mesh into a grid and store its depth and bed light. Returns the meshes
    measured."""
    waters = [obj for obj in water_objects(scene) if MEASURED not in obj]
    if not waters:
        return 0
    sun = scene_sun(scene)
    light = sun_light(sun) if sun else None
    for obj in waters:
        if obj.data.users > 1:
            obj.data = obj.data.copy()
        scale = max(obj.matrix_world.to_scale()) or 1.0
        subdivide(obj.data, GRID * unit / scale)
    bpy.context.view_layer.update()
    depsgraph = bpy.context.evaluated_depsgraph_get()
    cache = {}
    for obj in waters:
        measure_object(scene, depsgraph, obj, unit, light, cache)
    return len(waters)


# Shading

def sun_group(scene):
    """Direction toward the sun (Blender axes) and its color x irradiance, shared by every
    material that follows the sun."""
    group = bpy.data.node_groups.get(SUN)
    if group is not None:
        return group
    sun = scene_sun(scene)
    if sun is None:
        return None
    toward, color = sun_light(sun)
    group = bpy.data.node_groups.new(SUN, 'ShaderNodeTree')
    group.interface.new_socket(name="Direction", in_out='OUTPUT', socket_type='NodeSocketVector')
    group.interface.new_socket(name="Color", in_out='OUTPUT', socket_type='NodeSocketColor')
    output = group.nodes.new('NodeGroupOutput')
    output.location = (300, 0)
    direction = group.nodes.new('ShaderNodeCombineXYZ')
    direction.name = direction.label = "Direction"
    for socket, value in zip(direction.inputs, toward):
        socket.default_value = value
    shade = group.nodes.new('ShaderNodeRGB')
    shade.name = shade.label = "Color"
    shade.outputs[0].default_value = (*color, 1.0)
    shade.location = (0, -200)
    group.links.new(direction.outputs[0], output.inputs['Direction'])
    group.links.new(shade.outputs[0], output.inputs['Color'])
    return group


class Water:
    """The node math of one csgo_water_fancy material, in Source units and axes."""

    def __init__(self, material, load_texture, scene, unit, fps):
        self.material = material
        self.tree = material.node_tree
        self.g = Graph(self.tree)
        self.p = Params(material["vmat"])
        self.unit = unit
        self.fps = fps
        self.scene = scene
        self.images = {}
        for name, color in (("g_tWavesNormalHeight", False), ("g_tDebris", True), ("g_tDebrisNormal", False),
                            ("g_tFoam", False)):
            resource = self.p.t(name)
            image = load_texture(resource) if resource else None
            if image is not None:
                image.colorspace_settings.name = 'sRGB' if color else 'Non-Color'
                image.alpha_mode = 'CHANNEL_PACKED'
            self.images[name] = image

    # helpers
    def linear(self, name, default):
        return tuple(srgb_to_linear(c) for c in self.p.v(name, default))

    def tex(self, image, uv, label):
        """Sample at a game UV (rows run top down in the game, bottom up in Blender)."""
        flipped = self.g.vmul(uv, (1.0, -1.0, 0.0))
        return self.g.texture(image, flipped, label)

    def xy(self, x, y):
        return self.g.combine(x, y, 0.0)

    def to_source(self, vector):
        x, y, z = self.g.separate(vector)
        return self.g.combine(self.g.mul(y, -1.0), x, z)

    def to_blender(self, vector):
        x, y, z = self.g.separate(vector)
        return self.g.combine(y, self.g.mul(x, -1.0), z)

    def build(self):
        g, p = self.g, self.p
        time = g.node('ShaderNodeGroup', node_tree=wind_group(self.fps)).outputs['Time']
        geometry = g.node('ShaderNodeNewGeometry')
        position = g.vscale(self.to_source(geometry.outputs['Position']), 1.0 / self.unit)
        px, py, _ = g.separate(position)
        incoming = self.to_source(geometry.outputs['Incoming'])     # toward the camera
        inv_x, inv_y, inv_z = g.separate(incoming)
        camera = g.node('ShaderNodeCameraData')
        view_distance = g.div(camera.outputs['View Distance'], self.unit)
        _, _, forward = g.separate(g.normalize(camera.outputs['View Vector']))
        paint = g.node('ShaderNodeAttribute', attribute_type='GEOMETRY', attribute_name=PAINT).outputs['Vector']
        paint_rough, paint_foam, paint_debris = g.separate(paint)
        depth = g.node('ShaderNodeAttribute', attribute_type='GEOMETRY', attribute_name=DEPTH).outputs['Fac']

        roughness = g.max(g.mix(p.f("g_flWaterRoughnessMin", 0.25), p.f("g_flWaterRoughnessMax", 1.0), paint_rough), 0.0)
        foam_amount = g.max(g.mix(p.f("g_flFoamMin", 0.0), p.f("g_flFoamMax", 1.0), paint_foam), 0.0)
        debris_amount = g.max(g.mix(p.f("g_flDebrisMin", 0.0), p.f("g_flDebrisMax", 1.0), paint_debris), 0.0)

        # The water column: the vertical depth along the view ray, measured as view depth like the game.
        cos_up = g.max(g.abs(inv_z), 0.05)
        ray = g.div(depth, cos_up)
        column = g.mul(g.mul(ray, g.abs(forward)), 0.01)
        fog_depth = g.min(column, max(p.f("g_flWaterMaxDepth", 100.0), 0.0))
        coarse = g.sat(g.mul(g.max(g.sub(column, 0.02), 0.0), 4.0))
        fine = g.sat(g.mul(g.max(g.sub(column, 0.02), 0.0), 10.0))
        parallax = g.vscale(self.xy(g.mul(inv_x, -1.0), g.mul(inv_y, -1.0)), g.div(1.0, g.add(inv_z, 0.25)))

        waves = self.waves(time, position, roughness, parallax)
        phase = g.vscale(waves["phase"], 0.1)
        rough_xy = g.vscale(waves["normal"], roughness)
        wave_height = g.mul(g.mul(waves["height"], roughness), 60.0)

        anim = g.add(g.mul(time, 3.0), g.mul(g.math('SINE', g.mul(time, 0.5)), 0.1))
        wobble = self.xy(g.math('SINE', g.add(g.mul(py, 0.07), anim)), g.math('COSINE', g.add(g.mul(px, 0.07), anim)))
        plane = self.xy(px, py)

        foam = self.foam(plane, phase, foam_amount, wave_height, fine, anim, px, py)
        debris = self.debris(plane, phase, debris_amount, wobble, coarse)
        combined = g.sat(g.add(g.mul(g.mul(debris["mask"], debris["edge"]), -1.0),
                               g.add(g.mul(g.mul(foam["intensity"], foam["texture"]), 0.25),
                                     g.mul(g.sat(g.sub(foam["intensity"], g.sub(1.0, foam["texture"]))), 0.75))))
        coverage = g.sat(g.add(debris["edge"], combined))

        # Normals: the waves, steeper in shallow water, plus debris and foam.
        normal_xy = g.vscale(rough_xy, 2.0 * p.f("g_flWavesNormalStrength", 1.0))
        normal_xy = g.vscale(normal_xy, g.add(1.0, g.mul(g.sat(g.sub(0.2, column)), 8.0)))
        if debris["normal"] is not None:
            normal_xy = g.vadd(normal_xy, g.vscale(debris["normal"], g.mul(debris["factor"], 1.5)))
        if foam["normal"] is not None:
            normal_xy = g.vadd(normal_xy, g.vscale(foam["normal"], combined))
        normal = self.lift(normal_xy, 1.0)
        perturbed = self.lift(normal_xy, 3.0)
        if p.i("F_REFRACTION"):
            limit = g.div(g.sat(g.add(g.sat(g.mul(g.sub(1.0 / 120.0, column), 120.0)),
                                      g.sat(g.mul(g.sub(0.025, column), 8.0)))),
                          g.add(1.0, g.mul(view_distance, 0.002)))
            limit = g.mul(limit, 0.6)
            normal = g.normalize(g.vmix(normal, (0.0, 0.0, 1.0), limit))
            perturbed = g.normalize(g.vmix(perturbed, (0.0, 0.0, 1.0), limit))
        facing = g.sat(g.dot(incoming, perturbed))
        fresnel = g.math('POWER', g.sub(1.0, facing), max(p.f("g_flFresnelExponent", 5.0), 0.0))

        # Fog and color decay of the water column.
        fog_strength = p.f("g_flWaterFogStrength", 0.5)
        decay_rgb = p.v("g_vWaterDecayColor", (1.0, 1.0, 1.0))
        decay_strength = p.f("g_flWaterDecayStrength", 8.0)
        decay = g.combine(*(g.math('EXPONENT', g.mul(fog_depth, (c - 1.0) * decay_strength)) for c in decay_rgb))
        fog_alpha = g.add(g.sub(1.0, g.math('EXPONENT', g.mul(fog_depth, -fog_strength))),
                          g.mul(foam["intensity"], 0.1))
        fog_alpha = g.sat(fog_alpha)
        foam_color = g.vscale(self.linear("g_vFoamColor", (0.7, 0.7, 0.7)), g.add(1.0, g.mul(combined, 0.5)))
        fog_color = g.vmix(self.linear("g_vWaterFogColor", (0.5, 0.5, 0.5)), foam_color, g.mul(foam["intensity"], 0.1))
        fog_color = g.vmul(fog_color, g.vmix(decay, (1.0, 1.0, 1.0), min(max(fog_strength * 0.04, 0.0), 1.0)))
        shadow_share = min(max(p.f("g_flWaterFogShadowStrength", 0.5), 0.0), 1.0)
        opacity = g.mul(g.mul(g.sat(g.add(g.sub(1.0, debris["edge"]), debris["suppression"])),
                              g.sat(g.sub(1.0, g.mul(combined, 4.0)))), g.sub(1.0, fog_alpha))
        albedo = g.vmix(g.vscale(fog_color, g.mul(fog_alpha, shadow_share)), foam_color, combined)
        if debris["color"] is not None:
            albedo = g.vmix(albedo, debris["color"], g.sat(g.sub(debris["edge"], debris["suppression"])))
        darkening = p.f("g_flUnderwaterDarkening", 0.6)
        behind = g.vscale(decay, darkening)
        caustics = self.caustics(time, position, incoming, depth, cos_up, roughness, coarse, wobble, debris)
        if caustics is not None:
            behind = g.vmul(behind, caustics)
        indirect_share = g.mul(g.mul(fog_alpha, g.sat(g.add(g.sub(1.0, coverage), debris["suppression"]))),
                               1.0 - shadow_share)
        reflectance = g.mix(p.f("g_flReflectance", 0.2), p.f("g_flDebrisReflectance", 0.1), debris["factor"])
        reflection = g.sat(g.mul(g.mul(g.add(g.mul(fresnel, g.sub(1.0, reflectance)), reflectance),
                                       g.sub(g.sub(1.0, g.mul(combined, 2.0)), g.mul(coverage, 0.75))), 1.5))
        edge = g.sat(g.add(g.add(g.mul(fog_depth, p.f("g_flEdgeHardness", 10.0)), combined),
                           g.sub(g.mul(debris["height"], 2.0), 0.5)))
        vertical = g.mul(column, inv_z)
        shore = g.sub(1.0, g.mul(0.4, g.div(g.sat(g.mul(vertical, 60.0)), g.add(1.0, g.mul(view_distance, 0.002)))))
        self.shade(albedo, behind, fog_color, opacity, indirect_share, reflection, edge, shore,
                   g.normalize(self.to_blender(normal)), g.normalize(self.to_blender(perturbed)))

    def lift(self, xy, scale):
        """A unit normal from its xy part: (s xy, sqrt(1 - |s xy|^2))."""
        g = self.g
        xy = g.vscale(xy, scale)
        x, y, _ = g.separate(xy)
        return g.combine(x, y, g.math('SQRT', g.sub(1.0, g.sat(g.dot(xy, xy)))))

    def waves(self, time, position, roughness, parallax):
        """GetWaves: octaves of the wave texture, each smaller and turned from the last, the second
        sample of each taken where the first one displaces the water to."""
        g, p = self.g, self.p
        image = self.images["g_tWavesNormalHeight"]
        flat = {"normal": (0.0, 0.0, 0.0), "height": 0.0, "phase": (0.0, 0.0, 0.0)}
        if image is None:
            return flat
        px, py, _ = g.separate(position)
        base = g.vscale(self.xy(px, py), 1.0 / 30.0)
        scale = tuple(max(s, 1e-3) for s in p.v("g_vWaveScale", (15.0, 15.0)))
        angle = p.f("g_flWaterInitialDirection", 1.5)
        speed = p.f("g_flWavesSpeed", 1.0)
        step = p.f("g_flWavesPhaseOffset", 0.4)
        iterations = max(1, min(p.i("g_nWaveIterations", 3), WAVE_ITERATIONS))
        low, medium, high = (p.f("g_flLowFreqWeight", 0.5), p.f("g_flMedFreqWeight", 0.5),
                             p.f("g_flHighFreqWeight", 0.5))
        offset_strength = p.f("g_flWavesHeightOffset", 1.0)
        sharpness = p.f("g_flWavesSharpness", 0.5)
        accumulated = (0.0, 0.0, 0.0)
        result = dict(flat)
        for i in range(iterations):
            progress = i / (iterations - 1) if iterations > 1 else 0.0
            weight = g.mix(low + (medium - low) * min(max(progress * 2, 0.0), 1.0), g.mul(high, roughness),
                           min(max(progress * 2 - 1, 0.0), 1.0))
            drift = g.vscale((math.sin(angle) * 0.5 * speed / math.sqrt(scale[0]),
                              math.cos(angle) * 0.5 * speed / math.sqrt(scale[1]), 0.0), time)
            inverse = (1.0 / scale[0], 1.0 / scale[1], 0.0)

            def octave(uv):
                color, _ = self.tex(image, uv, "g_tWavesNormalHeight")
                nx, ny, h = g.separate(g.vsub(color, (0.5, 0.5, 0.5)))
                height = g.mul(g.mul(h, weight), math.hypot(*scale) * 0.01)
                stretch = (2.0 * min(1.0, scale[1] / scale[0]), 2.0 * min(1.0, scale[0] / scale[1]), 0.0)
                normal = g.vscale(g.vmul(self.xy(nx, ny), stretch), g.mul(weight, 0.1))
                return normal, height

            first, height1 = octave(g.vadd(drift, g.vmul(g.vadd(g.vadd(base, g.vscale(accumulated, 3.0)),
                                                                result["phase"]), inverse)))
            gerstner = g.vscale(parallax, g.mul(g.mul(height1, -offset_strength), roughness))
            displaced = g.vmul(g.vscale(first, sharpness * step), (scale[0], scale[1], 0.0))
            second, height2 = octave(g.vadd(drift, g.vmul(g.vadd(g.vadd(g.vadd(base, g.vscale(g.vadd(accumulated, gerstner), 3.0)),
                                                                        result["phase"]), displaced), inverse)))
            accumulated = g.vadd(accumulated, gerstner)
            result["phase"] = g.vadd(result["phase"], displaced)
            result["normal"] = g.vadd(result["normal"], second)
            result["height"] = g.add(result["height"], height2)
            scale = (scale[0] * step, scale[1] * step)
            angle += 3.5 / (i + 1)
        return result

    def foam(self, plane, phase, amount, wave_height, fine, anim, px, py):
        g, p = self.g, self.p
        image = self.images["g_tFoam"]
        none = {"intensity": 0.0, "texture": 0.0, "normal": None}
        if image is None or p.f("g_flFoamMax", 1.0) <= 0:
            return none
        scale = max(p.f("g_flFoamScale", 1.0), 1e-3)
        base = g.vscale(plane, 1.0 / scale)
        moved = g.vadd(base, g.vscale(phase, g.mul(g.sub(1.0, amount), p.f("g_flFoamWobble", 1.0) * 0.5)))
        wobble = self.xy(g.math('SINE', g.add(g.mul(py, 0.07), anim)), g.math('COSINE', g.add(g.mul(px, 0.07), anim)))
        first, _ = self.tex(image, g.vmix(base, g.vadd(moved, g.vscale(wobble, 0.05 * 0.03)), fine), "g_tFoam")
        bx, by, _ = g.separate(base)
        mx, my, _ = g.separate(moved)
        drift = self.xy(g.math('SINE', g.add(g.mul(py, 0.06), anim)), g.math('COSINE', g.add(g.mul(px, 0.06), anim)))
        second, _ = self.tex(image, g.vmix(g.vscale(self.xy(by, bx), 0.731),
                                            g.vadd(g.vscale(self.xy(my, mx), 0.731), g.vscale(drift, 0.05 * 0.02)),
                                            fine), "g_tFoam")
        f1x, f1y, f1z = g.separate(first)
        f2x, f2y, f2z = g.separate(second)
        pick = g.greater(f2z, f1z)
        normal = g.vmix(g.vsub(self.xy(f1x, f1y), (0.5, 0.5, 0.0)), g.vsub(self.xy(f2x, f2y), (0.5, 0.5, 0.0)), pick)
        intensity = g.sat(g.mul(amount, g.add(1.0, g.mul(wave_height, 0.008))))
        return {"intensity": intensity, "texture": g.max(f1z, f2z), "normal": normal}

    def debris(self, plane, phase, amount, wobble, coarse):
        """GetFoamAndDebris, the debris half: algae, leaves and scum floating where painted."""
        g, p = self.g, self.p
        image = self.images["g_tDebris"]
        result = {"color": None, "normal": None, "edge": 0.0, "suppression": 0.0, "mask": 1.0, "factor": 0.0,
                  "height": 0.0, "visibility": g.sub(1.0, amount), "uv": None}
        if image is None:
            return result
        scale = max(p.f("g_flDebrisScale", 1.0), 1e-3)
        base = g.vscale(plane, 1.0 / scale)
        offset = g.vscale(phase, p.f("g_flDebrisWobble", 1.0))
        moved = g.vadd(g.vadd(base, g.vscale(offset, g.sub(1.0, amount))), g.vscale(wobble, 0.1 * 0.02))
        uv = g.vmix(base, moved, coarse)
        color, alpha = self.tex(image, uv, "g_tDebris")
        height = g.sub(alpha, 0.5)
        visibility = result["visibility"]
        edge = g.sat(g.mul(g.sub(alpha, visibility), p.f("g_flDebrisEdgeSharpness", 10.0)))
        suppression = g.max(g.mul(height, -2.0), 0.0)
        mask = g.sat(g.sub(1.0, g.mul(suppression, 10.0)))
        factor = g.mul(mask, edge)
        tint = self.linear("g_vDebrisTint", (0.7, 0.7, 0.7))
        result.update(color=g.vmul(g.vscale(color, g.add(g.mul(factor, 0.5), 0.5)), tint), edge=edge,
                      suppression=suppression, mask=mask, factor=factor, height=height, offset=offset)
        normal_image = self.images["g_tDebrisNormal"]
        if normal_image is not None:
            sample, _ = self.tex(normal_image, uv, "g_tDebrisNormal")
            nx, ny, _ = g.separate(g.vsub(sample, (0.5, 0.5, 0.5)))
            result["normal"] = g.vscale(self.xy(nx, g.mul(ny, -1.0)), p.f("g_flDebrisNormalStrength", 1.0))
        return result

    def caustics(self, time, position, incoming, depth, cos_up, roughness, coarse, wobble, debris):
        """GetCaustics: the light the waves focus onto the bed, as a factor on what is seen there.

        The view ray reaches the bed B; the caustics are looked up at T = B + L L.z depth, L toward
        the sun. Where the game reads the brightness of the refracted scene to decide where caustics
        show, this reads the sunlit bed brightness measured per vertex."""
        g, p = self.g, self.p
        image = self.images["g_tWavesNormalHeight"]
        sun = sun_group(self.scene)
        if not p.i("F_CAUSTICS") or image is None or sun is None:
            return None
        node = g.node('ShaderNodeGroup', node_tree=sun)
        toward = self.to_source(node.outputs['Direction'])
        triplanar = p.i("g_bUseTriplanarCaustics")
        if triplanar:
            toward = g.vmix(toward, (0.0, 0.0, 1.0), 0.65)
        _, _, rise = g.separate(toward)
        direction = g.vscale(incoming, -1.0)
        bed = g.vadd(position, g.vscale(direction, g.div(depth, cos_up)))
        target = g.vadd(bed, g.vscale(toward, g.mul(rise, depth)))
        distance = g.mul(g.mul(g.vector('LENGTH', toward), g.max(rise, 0.0)), depth)
        before = g.div(distance, max(p.f("g_flCausticDepthFallOffDistance", 100.0), 1e-3))
        falloff = g.sat(g.sub(1.0, before))
        bed_light = g.node('ShaderNodeAttribute', attribute_type='GEOMETRY', attribute_name=BED_LIGHT).outputs['Fac']
        cutoff = p.f("g_flCausticShadowCutOff", 0.2)
        seen = g.mul(g.math('POWER', g.max(bed_light, 0.0), 1.1), p.f("g_flUnderwaterDarkening", 0.6))
        visible = g.sat(g.mul(g.sub(seen, cutoff), 2.0 + cutoff))
        strength = g.mul(g.mul(visible, g.sat(g.mul(distance, 0.05))), falloff)
        if not triplanar:
            strength = g.mul(strength, g.sat(rise))
        tx, ty, _ = g.separate(target)
        base = g.vscale(self.xy(tx, ty), p.f("g_flCausticUVScaleMultiple", 2.5) / 30.0)
        wave_scale = tuple(max(s, 1e-3) for s in p.v("g_vWaveScale", (15.0, 15.0)))
        step = p.f("g_flWavesPhaseOffset", 0.4)
        speed = p.f("g_flWavesSpeed", 1.0)
        start_angle = p.f("g_flWaterInitialDirection", 1.5)
        distortion = p.f("g_flCausticDistortion", 0.5)

        def wave_uv(angle, scale, uv):
            drift = g.vscale((math.sin(angle) * 0.5 * speed / math.sqrt(scale[0]),
                              math.cos(angle) * 0.5 * speed / math.sqrt(scale[1]), 0.0), time)
            return g.vadd(drift, g.vmul(uv, (1.0 / scale[0], 1.0 / scale[1], 0.0)))

        shift, scale, angle = (0.0, 0.0, 0.0), wave_scale, start_angle
        for i in range(3):
            color, _ = self.tex(image, wave_uv(angle, scale, g.vadd(base, shift)), "g_tWavesNormalHeight")
            sx, sy, _ = g.separate(g.vsub(color, (0.5, 0.5, 0.5)))
            push = g.vmul(self.xy(sx, sy), (0.5 * distortion * (1 + scale[0]), 0.5 * distortion * (1 + scale[1]), 0.0))
            shift = g.vadd(shift, g.vscale(push, g.add(before, 0.25)))
            scale = (scale[0] * step, scale[1] * step)
            angle += 3.5 / (i + 1)
        sharpness = p.f("g_flCausticSharpness", 0.5)
        exponent = g.mul(falloff, sharpness * 5.0)
        iterations = max(p.i("g_nWaveIterations", 3), 2)
        low, medium, high = (p.f("g_flLowFreqWeight", 0.5), p.f("g_flMedFreqWeight", 0.5),
                             p.f("g_flHighFreqWeight", 0.5))
        total, scale, angle = 0.0, wave_scale, start_angle
        for i in range(3):
            progress = i / (iterations - 1)
            weight = g.mix(low + (medium - low) * min(max(progress * 2, 0.0), 1.0), g.mul(high, roughness),
                           min(max(progress * 2 - 1, 0.0), 1.0))
            weight = g.min(g.max(weight, 0.1), 0.4)
            color, _ = self.tex(image, wave_uv(angle, scale, g.vadd(base, shift)), "g_tWavesNormalHeight")
            _, _, h = g.separate(color)
            term = g.mul(g.mul(g.math('POWER', g.max(h, 0.0), exponent), weight), g.add(1.0, g.mul(total, 2.0)))
            term = g.mul(g.mul(g.mul(term, falloff), g.mul(falloff, sharpness)), 2.0)
            total = g.add(total, term)
            scale = (scale[0] * step, scale[1] * step)
            angle += 3.5 / (i + 1)
        if debris["color"] is not None:
            # Debris floating above the target shades its caustics.
            dscale = max(p.f("g_flDebrisScale", 1.0), 1e-3)
            where = g.vscale(self.xy(tx, ty), 1.0 / dscale)
            moved = g.vadd(g.vadd(where, g.vscale(debris["offset"], debris["visibility"])), g.vscale(wobble, 0.1 * 0.04))
            _, alpha = self.tex(self.images["g_tDebris"], g.vmix(where, moved, coarse), "g_tDebris")
            cover = g.sat(g.mul(g.sub(g.sub(alpha, g.mul(debris["visibility"], 0.9)), debris["edge"]), 1.1))
            total = g.mul(total, g.sub(1.0, g.sat(g.mul(cover, 2.0))))
        focus = g.mul(g.max(total, 0.001), 8.0)
        amount = g.mul(g.mul(g.math('POWER', focus, 2.5), strength), p.f("g_flCausticsStrength", 40.0) * 0.1)
        tint = p.v("g_vCausticsTint", (0.5, 0.5, 0.5))     # used as stored
        light = g.vmul(node.outputs['Color'], tint)
        return g.vadd((1.0, 1.0, 1.0), g.vscale(light, amount))

    def irradiance(self):
        """The baked light group the lightmap transfer gave this surface, if any."""
        return next((node.node_tree for node in self.tree.nodes if node.type == 'GROUP' and node.node_tree
                     and 'Diffuse colour' in node.inputs and 'Irradiance' in node.outputs), None)

    def lit(self, color, group, normal):
        """A diffuse surface of `color`, lit live and, with baked light, by the lightmap too."""
        g = self.g
        diffuse = g.node('ShaderNodeBsdfDiffuse')
        g.set(diffuse.inputs['Color'], color)
        g.set(diffuse.inputs['Normal'], normal)
        if group is None:
            return diffuse.outputs[0]
        baked = g.node('ShaderNodeGroup', node_tree=group)
        g.set(baked.inputs['Diffuse colour'], color)
        glow = g.node('ShaderNodeEmission')
        g.set(glow.inputs['Color'], baked.outputs['Irradiance'])
        both = g.node('ShaderNodeAddShader')
        g.set(both.inputs[0], diffuse.outputs[0])
        g.set(both.inputs[1], glow.outputs[0])
        return both.outputs[0]

    def mix(self, factor, first, second, label=""):
        node = self.g.node('ShaderNodeMixShader', label=label)
        self.g.set(node.inputs['Fac'], factor)
        self.g.set(node.inputs[1], first)
        self.g.set(node.inputs[2], second)
        return node.outputs[0]

    def clear(self, color=(1.0, 1.0, 1.0)):
        node = self.g.node('ShaderNodeBsdfTransparent')
        self.g.set(node.inputs['Color'], color)
        return node.outputs[0]

    def shade(self, albedo, behind, fog_color, opacity, indirect_share, reflection, edge, shore, normal, perturbed):
        """The game's color blends as shader mixes: the lit surface over the bed seen through the
        water, the fog lit by indirect light, the mirror on top, and shallow edges fading into
        what lies below. Back faces and shadow rays see nothing."""
        g, p = self.g, self.p
        group = self.irradiance()
        surface = self.lit(albedo, group, normal)
        body = self.mix(opacity, surface, self.clear(behind), "Water body")
        fogged = (self.lit(g.vscale(fog_color, 4.0), group, normal) if group is None else None)
        if group is not None:
            baked = g.node('ShaderNodeGroup', node_tree=group)
            g.set(baked.inputs['Diffuse colour'], g.vscale(fog_color, 4.0))
            glow = g.node('ShaderNodeEmission')
            g.set(glow.inputs['Color'], baked.outputs['Irradiance'])
            fogged = glow.outputs[0]
        body = self.mix(indirect_share, body, fogged, "Water fog")
        mirror = g.node('ShaderNodeBsdfGlossy')
        mirror.distribution = 'GGX'
        mirror.inputs['Roughness'].default_value = max(0.01, 1.0 - p.f("g_flGlossiness", 0.75))
        g.set(mirror.inputs['Normal'], perturbed)
        top = self.mix(reflection, body, mirror.outputs[0], "Water surface")
        water = self.mix(edge, self.clear(g.combine(shore, shore, shore)), top, "Water edge")
        geometry = g.node('ShaderNodeNewGeometry')
        path = g.node('ShaderNodeLightPath')
        hidden = g.max(geometry.outputs['Backfacing'], path.outputs['Is Shadow Ray'])
        # The visible water stays in the second input, where the map fog looks for it.
        result = self.mix(g.sub(1.0, hidden), self.clear(), water, "Source back faces")
        output = next((node for node in self.tree.nodes if node.type == 'OUTPUT_MATERIAL' and node.is_active_output), None)
        if output is None:
            output = g.node('ShaderNodeOutputMaterial')
        self.tree.links.new(result, output.inputs['Surface'])
        material = self.material
        if hasattr(material, "surface_render_method"):
            material.surface_render_method = 'BLENDED'
        material.use_backface_culling = False
        material[BUILT] = "Source water"


def restore_water_materials(scene, materials, load_texture, unit, fps):
    """Rebuild every csgo_water_fancy material. Returns the number rebuilt."""
    rebuilt = 0
    for material in materials:
        if not is_water(material) or not material.node_tree or BUILT in material:
            continue
        Water(material, load_texture, scene, unit, fps).build()
        rebuilt += 1
    return rebuilt
