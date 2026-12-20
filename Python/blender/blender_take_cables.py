"""Hanging cables and power lines of a map (`path_particle_rope*` entities).

The game stores no mesh for a cable. The entity holds a Bezier path (position, in and out tangent
per node); the cable's particle effect lays particles along it about `particle_spacing` apart, pins
the ones on the path nodes, and lets the rest hang under the effect's gravity while a soft spring
(`C_OP_RopeSpringConstraint`) holds each gap near `slack` times its spawn length. The effect's
`C_OP_RenderCables` renderer then draws a round tube through the settled particles. This module
does the same once at import, following the reference port in Source 2 Viewer
(ValveResourceFormat, MIT): CableMeshBuilder, CableSceneNode and RopeSpringConstraint.

The simulation and the tube are plain numpy in Source units, so they run without Blender.
The cable material is a plain dark Principled BSDF named after the effect's material and tinted by
`color_tint`; the authored cable texture is not loaded.
"""

import math
import re

import numpy as np


DEFAULT_EFFECT = "particles/entity/path_particle_cable_default.vpcf"
DEFAULT_RADIUS = 4.0
DEFAULT_SLACK = 0.5
DEFAULT_SPACING = 32.0
MAX_SAMPLES = 5000
MAX_STEPS_PER_SEGMENT = 256
STEP = 1.0 / 64.0
SETTLE_SECONDS = 10.0
NUMBER = re.compile(r"[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?")


def flat_numbers(value):
    """Every number in a property, whether stored as KV3 arrays or as text."""
    if value is None:
        return []
    if isinstance(value, bool):
        return [float(value)]
    if isinstance(value, (int, float)):
        return [float(value)]
    if isinstance(value, (list, tuple)):
        return [number for item in value for number in flat_numbers(item)]
    return [float(text) for text in NUMBER.findall(str(value))]


def path_nodes(properties):
    """(n, 9) rows of position, in tangent and out tangent, in the entity's space."""
    values = flat_numbers(properties.get("pathnodes"))
    count = len(values) // 9
    return np.array(values[:count * 9], dtype=np.float64).reshape(count, 9)


def per_node(values, count, default):
    values = values[:count]
    return np.array(values + [default] * (count - len(values)), dtype=np.float64)


def node_pins(properties, count):
    """Every node is pinned unless the entity says otherwise."""
    raw = properties.get("pathnodepinsenabled")
    if raw is None:
        return np.ones(count, dtype=bool)
    if isinstance(raw, (list, tuple)):
        flags = [bool(item) if not isinstance(item, str) else item.strip().lower() not in ("false", "0")
                 for item in raw]
    else:
        flags = [token not in ("false", "0") for token in re.findall(r"true|false|\d+", str(raw).lower())]
    return np.array((flags + [True] * count)[:count], dtype=bool)


def bezier(p0, p1, p2, p3, t):
    t = np.asarray(t, dtype=np.float64)[:, None]
    u = 1.0 - t
    return u ** 3 * p0 + 3.0 * u * u * t * p1 + 3.0 * u * t * t * p2 + t ** 3 * p3


def sample_rope(nodes, radii, pins, spacing, cap=1000):
    """SampleRope: (positions, radii, pinned) of the particles before they hang.

    Each segment gets max(4, ceil(arc length / spacing)) particles; the end node of a segment is
    the start of the next. A cable over the effect's particle budget is cut and its last particle
    pinned."""
    cap = min(max(cap, 2), MAX_SAMPLES)
    positions, sizes, pinned = [], [], []
    capped = False
    for segment in range(len(nodes) - 1):
        p0, p3 = nodes[segment, :3], nodes[segment + 1, :3]
        p1, p2 = p0 + nodes[segment, 6:9], p3 + nodes[segment + 1, 3:6]
        chords = bezier(p0, p1, p2, p3, np.linspace(0.0, 1.0, 17))
        length = float(np.linalg.norm(np.diff(chords, axis=0), axis=1).sum())
        steps = min(MAX_STEPS_PER_SEGMENT, max(4, math.ceil(length / spacing)) - 1)
        t = np.arange(steps) / steps
        for index, point in enumerate(bezier(p0, p1, p2, p3, t)):
            positions.append(point)
            sizes.append(radii[segment] + (radii[segment + 1] - radii[segment]) * t[index])
            pinned.append(index == 0 and bool(pins[segment]))
            if len(positions) >= cap:
                capped = True
                break
        if capped:
            break
    if capped:
        pinned[-1] = True
    else:
        positions.append(nodes[-1, :3])
        sizes.append(radii[-1])
        pinned.append(bool(pins[-1]))
    return np.array(positions), np.array(sizes), np.array(pinned)


def number(provider, control_points, default):
    """A particle number provider: a literal, or a control point component."""
    if isinstance(provider, (int, float)) and not isinstance(provider, bool):
        return float(provider)
    if not isinstance(provider, dict):
        return default
    kind = provider.get("m_nType", "PF_TYPE_LITERAL")
    if kind == "PF_TYPE_LITERAL":
        return float(provider.get("m_flLiteralValue", default))
    if kind == "PF_TYPE_CONTROL_POINT_COMPONENT":
        point = control_points.get(int(provider.get("m_nControlPoint", 0)), (0.0, 0.0, 0.0))
        component = int(provider.get("m_nVectorComponent", 0))
        value = point[component] if 0 <= component < 3 else 0.0
        # Remapped providers scale the component linearly from their input to their output range.
        low, high = provider.get("m_flInputMin"), provider.get("m_flInputMax")
        out_low, out_high = provider.get("m_flOutputMin"), provider.get("m_flOutputMax")
        if None not in (low, high, out_low, out_high) and high != low:
            value = out_low + (value - low) * (out_high - out_low) / (high - low)
        return float(value)
    return default


def operator(effect, group, name):
    return next((item for item in effect.get(group) or [] if isinstance(item, dict) and item.get("_class") == name), None)


class CableEffect:
    """The parts of a cable effect the hanging and the tube need."""

    def __init__(self, effect, radius, slack):
        points = {1: (radius, slack, 0.0)}
        movement = operator(effect, "m_Operators", "C_OP_BasicMovement") or {}
        gravity = movement.get("m_Gravity", (0.0, 0.0, 0.0))
        if isinstance(gravity, dict):
            gravity = gravity.get("m_vLiteralValue", (0.0, 0.0, 0.0))
        self.gravity = np.array(flat_numbers(gravity)[:3] or [0.0, 0.0, 0.0], dtype=np.float64)
        self.drag = float(movement.get("m_fDrag", 0.0) or 0.0)
        spring = operator(effect, "m_Constraints", "C_OP_RopeSpringConstraint") or {}
        self.rest = number(spring.get("m_flRestLength"), points, 1.0)
        self.minimum = number(spring.get("m_flMinDistance"), points, 0.9)
        self.maximum = number(spring.get("m_flMaxDistance"), points, 1.1)
        self.initial = number(spring.get("m_flInitialRestingLength"), points, -1.0)
        self.adjustment = float(spring.get("m_flAdjustmentScale", 15.0))
        self.passes = max(1, int(effect.get("m_nMaxConstraintPasses", 3) or 3))
        self.max_particles = int(effect.get("m_nMaxParticles", 1000) or 1000)
        settle = float(effect.get("m_flPreSimulationTime", 0.0) or 0.0)
        stop = float(effect.get("m_flStopSimulationAfterTime", 0.0) or 0.0)
        # Effects that freeze after a while settle until then; the rest settle long enough to rest.
        self.seconds = min(max(settle, stop if 0 < stop < 1e6 else 0.0, SETTLE_SECONDS), 60.0)
        renderer = operator(effect, "m_Renderers", "C_OP_RenderCables") or {}
        self.material = renderer.get("m_hMaterial") or None
        self.radius_scale = number(renderer.get("m_flRadiusScale"), points, 1.0)
        self.around = float(renderer.get("m_flTextureRepetitionsCircumference", 1.0) or 1.0)
        self.along = number(renderer.get("m_flTextureRepetitionsLength"), points, 1.0)
        self.sides = (1 << min(max(int(renderer.get("m_nRoundness", 2)), 0), 3)) * 4
        self.draws = bool(renderer)


def hang(positions, pinned, effect):
    """The settled particles: Verlet steps under gravity, then the soft spring passes."""
    x = positions.astype(np.float64).copy()
    previous = x.copy()
    free = (~pinned)[:, None].astype(np.float64)
    if effect.initial >= 0:
        base = effect.initial
    else:
        base = float(np.linalg.norm(np.diff(x, axis=0), axis=1).sum()) / len(x)
    rest = base * effect.rest
    low, high = effect.minimum * rest, effect.maximum * rest
    scale = STEP * effect.adjustment
    pull = effect.gravity * STEP * STEP
    keep = 1.0 - min(max(effect.drag, 0.0), 1.0)
    a_free, b_free = free[:-1], free[1:]
    both = a_free * b_free
    # Shares of a correction: split when both ends move, all of it on the free end otherwise.
    a_share = np.where(both > 0, 0.5, a_free)
    b_share = np.where(both > 0, 0.5, b_free)
    for _ in range(int(round(effect.seconds / STEP))):
        x, previous = x + (x - previous) * keep * free + pull * free, x
        for _ in range(effect.passes):
            delta = x[1:] - x[:-1]
            distance = np.linalg.norm(delta, axis=1)
            target = np.clip(distance, low, high)
            correction = delta * (((target - distance) / np.maximum(distance, 1e-7)) * scale)[:, None]
            # Applied link after link in the game; at this softness the order does not matter.
            x[:-1] -= correction * a_share
            x[1:] += correction * b_share
    return x


def tube(points, radii, sides, around=1.0, along_unit=None):
    """CableMeshBuilder.BuildTubeGeometry: (vertices, normals, uvs, quads) of a round tube with a
    duplicated seam, plus flat end caps (triangle fans)."""
    count = len(points)
    if count < 2:
        return None
    tangents = np.empty_like(points)
    tangents[0] = points[1] - points[0]
    tangents[-1] = points[-1] - points[-2]

    def unit(v):
        length = np.linalg.norm(v, axis=-1, keepdims=True)
        return np.divide(v, length, out=np.zeros_like(v), where=length > 1e-9)

    if count > 2:
        tangents[1:-1] = unit(points[1:-1] - points[:-2]) + unit(points[2:] - points[1:-1])
    tangents = unit(tangents)
    normals, bitangents = np.empty_like(points), np.empty_like(points)
    previous = None
    for i, tangent in enumerate(tangents):
        normal = None
        if previous is not None:
            projected = previous - tangent * np.dot(previous, tangent)
            if np.dot(projected, projected) > 1e-12:
                normal = projected / np.linalg.norm(projected)
        if normal is None:
            up = np.array((1.0, 0.0, 0.0)) if abs(tangent[2]) > 0.98 else np.array((0.0, 0.0, 1.0))
            normal = unit(np.cross(tangent, up))
        bitangent = np.cross(tangent, normal)
        normals[i], bitangents[i] = normal, unit(bitangent)
        previous = normal
    angles = 2.0 * math.pi * np.arange(sides + 1) / sides
    radial = (np.cos(angles)[None, :, None] * normals[:, None] + np.sin(angles)[None, :, None] * bitangents[:, None])
    vertices = points[:, None] + radial * radii[:, None, None]
    distance = np.concatenate([[0.0], np.cumsum(np.linalg.norm(np.diff(points, axis=0), axis=1))])
    v = distance / along_unit if along_unit else np.zeros(count)
    u = np.arange(sides + 1) / sides * around
    uvs = np.stack(np.broadcast_arrays(u[None, :], v[:, None]), axis=-1)
    ring = sides + 1
    quads = [(i * ring + j, i * ring + j + 1, (i + 1) * ring + j + 1, (i + 1) * ring + j)
             for i in range(count - 1) for j in range(sides)]
    caps = [tuple(reversed(range(0, sides))), tuple((count - 1) * ring + j for j in range(sides))]
    return (vertices.reshape(-1, 3), radial.reshape(-1, 3), uvs.reshape(-1, 2), quads, caps)


def entity_matrix(origin, angles, basis):
    """Rows: the entity's forward, left and up in the world; and its origin."""
    forward, left, up = basis(angles)
    return np.stack((forward, left, up)), np.asarray(origin, dtype=np.float64)


def build_cable(entity, effects, basis, cache=None):
    """One cable in world Source units: (tube, effect), or None when it draws nothing."""
    properties = entity.get("properties", {})
    nodes = path_nodes(properties)
    if len(nodes) < 2:
        return None
    radius = flat_numbers(properties.get("radius"))
    radius = radius[0] if radius else DEFAULT_RADIUS
    spacing = flat_numbers(properties.get("particle_spacing"))
    spacing = spacing[0] if spacing else DEFAULT_SPACING
    slack = flat_numbers(properties.get("slack"))
    slack = slack[0] if slack else DEFAULT_SLACK
    if radius <= 0 or spacing <= 0:
        return None
    name = properties.get("effect_name") or DEFAULT_EFFECT
    effect = CableEffect(effects.get(name, {}), radius, slack)
    if not effect.draws:
        return None
    radii = radius * per_node(flat_numbers(properties.get("pathnoderadiusscales")), len(nodes), 1.0)
    positions, sizes, pinned = sample_rope(nodes, radii, node_pins(properties, len(nodes)), spacing,
                                           effect.max_particles)
    if len(positions) < 2:
        return None
    rows, origin = entity_matrix(entity.get("origin", (0, 0, 0)), entity.get("angles", (0, 0, 0)), basis)
    world = positions @ rows + origin
    if cache is None:
        settled = hang(world, pinned, effect)
    else:
        from blender_take_cache import cached_metadata
        # Cache only the expensive simulation, not the mesh or any shared Blender state.
        # All solver inputs, including pins, gravity and pass count, participate in the key.
        inputs = [world.tolist(), pinned.tolist(), STEP, effect.initial, effect.rest,
                  effect.minimum, effect.maximum, effect.adjustment, effect.gravity.tolist(),
                  effect.drag, effect.seconds, effect.passes]
        settled = np.asarray(cached_metadata(cache, "cable-verlet-v1", inputs,
                                            lambda: hang(world, pinned, effect).tolist()), dtype=np.float64)
    along = None
    if effect.along > 0:
        # The renderer repeats the texture along the cable once per this many units.
        along = 1.0 / effect.along if effect.along < 1 else effect.along
    shape = tube(settled, sizes * effect.radius_scale, effect.sides, effect.around, along)
    return (shape, effect) if shape else None


def add_map_cables(scene, scene_document, collection, basis, source_to_blender, unit, cache=None):
    """Build every cable of the map as one mesh per effect material under `collection`."""
    import bpy
    from mathutils import Matrix, Vector

    effects = scene_document.get("effects", {})
    grouped = {}
    for entity in scene_document.get("entities", []):
        if not str(entity.get("classname", "")).startswith("path_particle_rope"):
            continue
        properties = entity.get("properties", {})
        if properties.get("startdisabled") in (True, 1, "1", "true"):
            continue
        built = build_cable(entity, effects, basis, cache)
        if built is None:
            continue
        shape, effect = built
        tint = flat_numbers(properties.get("color_tint"))[:3] or [255.0, 255.0, 255.0]
        key = (effect.material, tuple(round(c) for c in tint))
        grouped.setdefault(key, []).append(shape)

    transform = Matrix(source_to_blender) * unit
    made = 0
    for (material_name, tint), shapes in grouped.items():
        vertices, uvs, faces, offset = [], [], [], 0
        for points, _normals, coords, quads, caps in shapes:
            vertices.extend(points.tolist())
            uvs.extend(coords.tolist())
            faces.extend(tuple(index + offset for index in face) for face in quads)
            faces.extend(tuple(index + offset for index in face) for face in caps)
            offset += len(points)
        label = (material_name or "cable").replace('\\', '/').rsplit('/', 1)[-1].removesuffix(".vmat")
        mesh = bpy.data.meshes.new(f"Cables - {label}")
        mesh.from_pydata([tuple(transform @ Vector(v)) for v in vertices], [], faces)
        layer = mesh.uv_layers.new(name="UVMap")
        loop_vertices = np.empty(len(mesh.loops), dtype=np.int32)
        mesh.loops.foreach_get("vertex_index", loop_vertices)
        layer.data.foreach_set("uv", np.asarray(uvs, dtype=np.float32)[loop_vertices].ravel())
        mesh.shade_smooth()
        material = bpy.data.materials.get(f"Source cable - {label}")
        if material is None:
            material = bpy.data.materials.new(f"Source cable - {label}")
            material.use_nodes = True
            shader = next(node for node in material.node_tree.nodes if node.type == 'BSDF_PRINCIPLED')
            srgb = [min(max(c / 255.0, 0.0), 1.0) for c in tint]
            linear = [c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4 for c in srgb]
            shader.inputs['Base Color'].default_value = (*(0.03 * c for c in linear), 1.0)
            shader.inputs['Roughness'].default_value = 0.6
            material["source_material"] = material_name or ""
        mesh.materials.append(material)
        obj = bpy.data.objects.new(mesh.name, mesh)
        obj["source_cables"] = len(shapes)
        collection.objects.link(obj)
        made += len(shapes)
    return made
