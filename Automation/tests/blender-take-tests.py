"""Run with Blender in background mode and --python-exit-code 1."""

import base64
import csv
import json
import math
from pathlib import Path
import struct
import sys
from tempfile import TemporaryDirectory
from unittest.mock import patch

try:
    import bpy
except ImportError:
    # Runs inside Blender (Docs/features/blender-take.md); plain Python, as in CI, skips it.
    print("skipped: blender-take-tests.py needs Blender's Python")
    sys.exit(0)
import numpy as np
from bpy_extras.object_utils import world_to_camera_view
from mathutils import Matrix, Vector

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import blender_take
import blender_take_lightmaps
import blender_take_postprocess
import blender_take_stationary
from blender_take_clutter import drawn_instances, import_clutter, parse_clutter, unpack_orientation
from blender_take_lightmaps import (FACE_MASK, UV_LAYER, LightmapLayout, add_baked_irradiance, add_sun_shadow_map,
                                  light_instances_from_ground, lightmap_material_group)
from blender_take_probes import add_probe_world, take_probe_weights
from blender_take_smoke import SIDE, import_smoke, journal_density, journal_tracks, trace_cloud


def write_take(directory):
    manifest = dict(tool="SOURCE:MVM render", status="completed", startTick=9, endTickExclusive=13,
                    outputFps=60, width=1920, height=1080, framesWritten=5)
    (directory / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
    # Source +Y moves right across the map once converted to Blender. Repeating a demo tick
    # is valid at high output rates and both frames must survive the import.
    with (directory / "frames.csv").open("w", newline="", encoding="utf-8") as stream:
        writer = csv.writer(stream)
        writer.writerow(("frame_index", "demo_tick", "demo_time", *blender_take.FRAME_COLUMNS))
        for index, (tick, x, fov) in enumerate(((9, -200, 90), (10, 0, 90), (11, 100, 68),
                                               (11, 100, 68), (12, 200, 90))):
            writer.writerow((index, tick, tick / 64, 0, x / 0.0254, 0, 0, 0, 0, fov))


def build_map(blend, gltf):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.world = bpy.data.worlds.new("Map World")
    sky = bpy.data.collections.new("Keep sky")
    scene.collection.children.link(sky)
    for name, position in {
        "first": (0, -10, 0), "second": (100, -10, 0), "between": (50, -10, 0),
        "in_broad_phase_only": (39, -3, 0), "behind_near": (0, 1.5, 0),
        "behind_far": (0, 10, 0), "beyond_distance": (0, -60, 0),
        "before_range": (-200, -10, 0), "exclusive_end": (200, -10, 0),
        "actor_route": (-80, 0, 0), "sky": (1000, 0, 0),
    }.items():
        bpy.ops.mesh.primitive_cube_add(size=1, location=position)
        obj = bpy.context.object
        obj.name = name
        obj.data.name = name + " mesh"
        if name == "sky":
            sky.objects.link(obj)
            scene.collection.objects.unlink(obj)

    for name, value in (("first", 0.3), ("between", 0.7)):
        image = bpy.data.images.new(f"{name}-color", width=2, height=2)
        image.pixels[:] = (value, 0.4, 0.6, 1.0) * 4
        image.filepath_raw = str(blend.parent / f"{name}-color.png")
        image.file_format = 'PNG'
        image.save()
        material = bpy.data.materials.new(name)
        texture = material.node_tree.nodes.new('ShaderNodeTexImage')
        texture.image = image
        material.node_tree.links.new(texture.outputs['Color'],
                                     material.node_tree.nodes['Principled BSDF'].inputs['Base Color'])
        bpy.data.objects[name].data.materials.append(material)

    parent = bpy.data.objects.new("Transformed parent", None)
    scene.collection.objects.link(parent)
    parent.location = (1000, 0, 0)
    obj = bpy.data.objects["second"]
    obj.parent = parent
    obj.location.x -= 1000
    bpy.ops.object.light_add(type='SUN', location=(1000, 0, 0))
    bpy.context.object.name = "Map Sun"
    bpy.ops.wm.save_as_mainfile(filepath=str(blend))
    bpy.ops.export_scene.gltf(filepath=str(gltf), export_format='GLTF_SEPARATE', export_lights=True)


def meshes():
    return {obj.name for obj in bpy.context.scene.objects if obj.type == 'MESH'}


def check_cached_model(asset):
    def describe(objects):
        return sorted((obj.name, obj.parent.name if obj.parent else "",
                       tuple(tuple(row) for row in obj.matrix_world)) for obj in objects)

    bpy.ops.wm.read_factory_settings(use_empty=True)
    original = describe(blender_take.load_cached_model(asset))
    assert original
    assert any(parent for _, parent, _ in original)
    bpy.ops.wm.read_factory_settings(use_empty=True)
    with patch.object(blender_take, 'import_model', side_effect=AssertionError("Warm model cache imported glTF")):
        models = blender_take.load_cached_model(asset)
    bpy.context.view_layer.update()
    assert describe(models) == original
    assert all(not obj.library for obj in models)
    textures = [image for image in bpy.data.images if image.source == 'FILE' and image.users]
    assert textures and all(Path(bpy.path.abspath(image.filepath)).is_file() for image in textures)


def check_camera():
    scene = bpy.context.scene
    assert (scene.frame_start, scene.frame_end, scene.render.fps) == (1, 3, 60)
    assert (scene.render.resolution_x, scene.render.resolution_y) == (1920, 1080)
    assert (scene["mvm_demo_in_tick"], scene["mvm_demo_out_tick_exclusive"]) == (10, 12)
    scene.frame_set(1)
    camera = scene.camera
    assert camera.location.length < 1e-5
    forward = world_to_camera_view(scene, camera, Vector((0, -10, 0)))
    assert (forward.xy - Vector((0.5, 0.5))).length < 1e-5, forward
    right_edge = world_to_camera_view(scene, camera, Vector((-40 / 3, -10, 0)))
    assert math.isclose(right_edge.x, 1, abs_tol=1e-5), right_edge
    scene.frame_set(3)
    assert math.isclose(camera.location.x, 100, abs_tol=1e-4)
    assert math.isclose(camera.data.lens, 36 / (2 * math.tan(math.radians(34)) * 4 / 3), rel_tol=1e-5)


def check_scene_capture(directory):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    bpy.ops.object.armature_add()
    template = bpy.context.object
    template.pose.bones[0].name = "weapon_root"
    asset = {"id": 4, "model": "weapons/test.vmdl", "meshMask": "1", "bones": ["weapon_root"]}
    rows = [{"format": "SourceMVM scene", "version": 1}]
    for i, tick in enumerate((9, 10, 11, 11, 12)):
        pose = [0, i * 100, 0, 0, 0, 0, 1, 1]
        row = {"frame": i, "tick": tick, "assets": [asset] if i == 0 else [], "entities": []}
        if i in (1, 3):
            row["entities"] = [{"handle": 17, "asset": 4, "role": "viewWeapon",
                                "world": pose, "bones": [pose], "muzzle": pose}]
        if i == 3:
            row["events"] = [
                {"kind": "bullet_impact", "eventTick": 11.75, "position": [100, 0, 20]},
                {"kind": "particle_spawn", "definition": "particles/muzzle_flash.vpcf",
                 "firstPerson": True, "eventTick": 11.75},
            ]
        row["viewFov"] = 60
        rows.append(row)

    sidecar = directory / "scene.jsonl"
    sidecar.write_text("\n".join(map(json.dumps, rows)), encoding="utf-8")
    manifest, frames, _, _ = blender_take.read_take(directory, 10, 12)
    manifest["sceneData"] = sidecar.name
    assets, selected = blender_take.read_scene(directory, manifest, frames)
    assert list(assets) == [4] and [row["frame"] for row in selected] == [1, 2, 3]
    assert len(selected) == 3 and [row["frame"] for row in selected] == [1, 2, 3]
    assert blender_take.visibility_transitions([2, 3, 6], 8) == [
        (1, False), (2, True), (4, False), (6, True), (7, False),
    ]
    assert blender_take.visibility_transitions([1, 2], 2) == [(1, True)]
    view = blender_take.import_animation(scene, frames, manifest, selected, assets,
                                         {("weapons/test.vmdl_c", 1): [template]}, distance=45)
    blender_take.add_event_cues(scene, selected, view)
    bpy.context.view_layer.update()
    cue = scene.objects["bullet_impact at frame 3"]
    assert cue["mvm_frame"] == 3 and cue["mvm_eventTick"] == 11.75
    assert (cue.location - Vector((0, -2.54, 0.508))).length < 1e-5
    scene.frame_set(2)
    assert cue.hide_viewport
    scene.frame_set(3)
    assert not cue.hide_viewport
    assert view.name == "First-person models"
    tree = scene.compositing_node_group
    assert len(tree.links) == 3 and any(getattr(node, "scene", None) == view for node in tree.nodes)
    bpy.context.window.scene = view
    rig = next(obj for obj in view.objects if obj.type == 'ARMATURE')
    view.frame_set(1)
    assert not rig.hide_render and math.isclose(rig.parent.location.x, 2.54, abs_tol=1e-4)
    view.frame_set(2)
    assert rig.hide_render
    muzzle = view.objects["muzzle_flash at frame 3"]
    assert muzzle.hide_viewport
    view.frame_set(3)
    bpy.context.view_layer.update()
    assert not muzzle.hide_viewport and math.isclose(muzzle.location.x, 7.62, abs_tol=1e-4)
    bone_world = rig.matrix_world @ rig.pose.bones["weapon_root"].matrix
    assert not rig.hide_render and math.isclose(bone_world.translation.x, 7.62, abs_tol=1e-4), bone_world
    assert (bone_world.to_3x3() @ Vector((1, 0, 0)) - Vector((0, -1, 0))).length < 1e-5
    assert math.isclose(view.camera.data.lens, 36 / (2 * math.tan(math.radians(30)) * 4 / 3), rel_tol=1e-5)

    rows[3]["tick"] = 12
    sidecar.write_text("\n".join(map(json.dumps, rows)), encoding="utf-8")
    try:
        blender_take.read_scene(directory, manifest, frames)
    except ValueError as error:
        assert "disagree" in str(error)
    else:
        raise AssertionError("A mismatched native scene tick was accepted")


def check_renderer_projection():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    base = blender_take.camera_frame(10, (0, 0, 0, 0, 0, 0, 90), 16 / 9)
    # Inverse of a reversed-depth Source camera. It faces +X and the optical axis
    # is shifted in the image. Serialize as shader constant-buffer columns.
    inverse = [0, -0.8, 0, 0, 0, 0, 0.45, 0, 0, 0, 0, 1, 1, -0.1, -0.09, 0]
    view = blender_take.rendered_viewmodel_camera(base, {"viewProjectionToWorld": inverse,
                                                          "viewWorldOffset": [15, -50, -20]}, 16 / 9)
    blender_take.add_camera(scene, [view], {"width": 1920, "height": 1080, "outputFps": 30}, 45)
    expected_center = blender_take.source_position((2, -0.2, -0.18))
    coordinates = world_to_camera_view(scene, scene.camera, expected_center)
    assert (coordinates.xy - Vector((0.5, 0.5))).length < 1e-5, coordinates
    assert math.isclose(scene.camera.data.shift_x, 0.0625, abs_tol=1e-5)
    assert math.isclose(scene.camera.data.shift_y, -0.05625, abs_tol=1e-5)


def check_mesh_masks():
    data = 'm_refMeshGroupMasks = [3, 1, 4, 12]\nm_nDefaultMeshGroupMask = 1'
    control = '\n'.join(f'm_Name = "{name}"\nm_nMeshIndex = {i}'
                        for i, name in enumerate(("body", "gloves", "view_gloves", "view_sleeves")))
    assert blender_take.mesh_variant(data, control, 8) == ("view_sleeves",)
    assert blender_take.mesh_variant(data, control, 4) == ("view_gloves", "view_sleeves")
    assert blender_take.mesh_variant(data, control, 0) == ("body", "gloves")


def check_mesh_mask_cache(directory):
    package, converter = directory / "game.vpk", directory / "viewer.exe"
    package.write_bytes(b"VPK")
    converter.write_bytes(b"viewer")
    cache = directory / "cache"
    resource = "weapons/test.vmdl_c"
    data = 'm_modelSkeleton = {}\nm_refMeshGroupMasks = [1, 2]'
    control = 'm_Name = "body"\nm_nMeshIndex = 0\nm_Name = "slide"\nm_nMeshIndex = 1'
    with patch.object(blender_take, 'inspect_model_block', side_effect=[data, control]) as inspect:
        assert blender_take.model_variants(package, converter, resource, 2, cache, {}) == ("slide",)
        assert inspect.call_count == 2
        assert blender_take.model_variants(package, converter, resource, 2, cache, {}) == ("slide",)
        assert inspect.call_count == 2
    package.write_bytes(b"new VPK")
    with patch.object(blender_take, 'inspect_model_block', side_effect=[data, control]) as inspect:
        assert blender_take.model_variants(package, converter, resource, 2, cache, {}) == ("slide",)
        assert inspect.call_count == 2


def check_constant_pose():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    obj = bpy.data.objects.new("Static weapon rack prop", None)
    obj.rotation_mode = 'QUATERNION'
    scene.collection.objects.link(obj)
    previous = {}
    for frame, x in enumerate((0, 0, 0, 5, 5, 5), 1):
        blender_take.key_transform(obj, Matrix.Translation((x, 0, 0)), frame, previous)
    blender_take.set_key_interpolation(obj)
    animation = obj.animation_data
    channel = animation.action.layers[0].strips[0].channelbag(animation.action_slot)
    location_x = next(curve for curve in channel.fcurves if curve.data_path == 'location' and curve.array_index == 0)
    assert [key.co.x for key in location_x.keyframe_points] == [1, 3, 4]
    for frame, wanted in enumerate((0, 0, 0, 5, 5, 5), 1):
        scene.frame_set(frame)
        assert obj.location.x == wanted


def check_baked_lighting(directory):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    atlas = directory / "irradiance.png"
    image = bpy.data.images.new("Fixture irradiance", 4, 4)
    image.filepath_raw = str(atlas)
    image.file_format = 'PNG'
    image.save()
    source = ((0, 0, 0), (0, 100, 0), (-100, 0, 0))
    coordinates = ((0.2, 0.3, 0), (0.4, 0.3, 0), (0.2, 0.5, 0))
    nearer = [(x, y, z + 0.1) for x, y, z in source]
    alternate = [(u + 0.3, v, page) for u, v, page in coordinates]
    layout = directory / "lightmap.bin"
    layout.write_bytes(struct.pack('<8s5I54f9I', b'MVMUV001', 4, 4, 1, 9, 9,
                                   *(value for point in (*source, *source, *nearer, *coordinates, *alternate,
                                                         *alternate) for value in point), *range(9)))
    loaded = LightmapLayout(layout)
    ambiguous = np.array([[blender_take.source_position(point) for point in source]])
    separated = np.array([[blender_take.source_position(point) for point in nearer]])
    assert not len(loaded.match(ambiguous)[0])
    assert loaded.match(separated)[0].tolist() == [0]
    mesh = bpy.data.meshes.new("Test lightmapped mesh")
    mesh.from_pydata([blender_take.source_position(point) for point in source] + [(80, 80, 0)], [],
                    [(2, 0, 1), (1, 2, 3)])
    obj = bpy.data.objects.new("Test lightmapped prop", mesh)
    scene.collection.objects.link(obj)
    material = bpy.data.materials.new("Fixture material")
    material.use_nodes = True
    mesh.materials.append(material)
    mesh.uv_layers.new(name="UVMap")
    imported = mesh.uv_layers.new(name="UVMap.001")
    expected = [(0.2, 0.5), (0.2, 0.7), (0.4, 0.7)]
    for i, pair in enumerate(expected):
        imported.uv[i].vector = pair
    decal_mesh = bpy.data.meshes.new("Decal")
    decal_mesh.from_pydata([(0.2, 0.2, 0.003), (0.4, 0.2, 0.003), (0.2, 0.4, 0.003),
                           (-0.21, 0.2, 0.003), (-0.15, 0.2, 0.003), (-0.21, 0.4, 0.003)],
                          [], [(0, 1, 2), (3, 4, 5)])
    decal_mesh.materials.append(material)
    scene.collection.objects.link(bpy.data.objects.new("n0_lr0_c2_s_mesh_overlay2", decal_mesh))
    prop_mesh = bpy.data.meshes.new("Unlit prop")
    prop_mesh.from_pydata([(0.5, 0.5, 0.5), (0.7, 0.5, 0.5), (0.5, 0.7, 0.5)], [], [(0, 1, 2)])
    prop_material = bpy.data.materials.new("Unlit prop material")
    prop_material.use_nodes = True
    prop_mesh.materials.append(prop_material)
    prop = bpy.data.objects.new("Unlit prop", prop_mesh)
    scene.collection.objects.link(prop)
    assert add_baked_irradiance(scene, layout, atlas) == 1
    assert scene["mvm_ground_lit_props"] == 1 and prop["source_ground_light"][2] == 1.0
    prop_shader = next(node for node in prop_material.node_tree.nodes if node.type == 'BSDF_PRINCIPLED')
    prop_group = prop_shader.inputs['Emission Color'].links[0].from_node.node_tree
    assert next(node for node in prop_group.nodes if node.type == 'ATTRIBUTE').attribute_type == 'OBJECT'
    assert [mask.value for mask in mesh.attributes[FACE_MASK].data] == [1, 0]
    assert scene["mvm_lit_decal_triangles"] == 2
    assert all(face.value == 1 for face in decal_mesh.attributes[FACE_MASK].data)
    uv = mesh.uv_layers[UV_LAYER].uv
    assert all((uv[i].vector - Vector(pair)).length < 1e-6 for i, pair in enumerate(expected))
    shader = next(node for node in material.node_tree.nodes if node.type == 'BSDF_PRINCIPLED')
    assert shader.inputs['Emission Color'].is_linked
    receiver = bpy.data.objects.new("Animated receiver", bpy.data.meshes.new("Unbaked mesh"))
    scene.collection.objects.link(receiver)
    light = bpy.data.lights.new("Static shadow light", 'SUN')
    light.energy = 3.0
    sun = bpy.data.objects.new("Sun", light)
    scene.collection.objects.link(sun)
    shadows = directory / "shadows.png"
    shadows.write_bytes(atlas.read_bytes())
    assert add_sun_shadow_map(scene, sun, shadows, 1)
    group = shader.inputs['Emission Color'].links[0].from_node.node_tree
    shadow = next(node for node in group.nodes if node.label == "Source direct-light shadows")
    filter_input = next(node for node in group.nodes if node.label == "Baked sunlight visibility").inputs[1]
    assert filter_input.links[0].from_socket.name == "Green"
    assert shadow.inputs['Vector'].links[0].from_node.uv_map == UV_LAYER
    assert shadow.image.colorspace_settings.name == 'Non-Color' and shadow.image.alpha_mode == 'CHANNEL_PACKED'
    excluded = sun.light_linking.receiver_collection
    assert obj.name in excluded.objects and receiver.name not in excluded.objects
    assert all(item.light_linking.link_state == 'EXCLUDE' for item in excluded.collection_objects)


def check_smoke_journal(directory):
    grid_seed = (5, 4, 4)
    # Brick 7 is at (4, 4, 4) and its bit 7 is local cell (1, 1, 1).
    keyframe = bytes((0, 3, 1, *grid_seed, 0, 0, 0, 0, 0)) + struct.pack('<HHQB', 1, 7, 128, 0)
    delta = struct.pack('<2sHHQB', b'\0\2', 1, 7, 1, 0)
    journal = struct.pack('<HH', 0, len(keyframe)) + keyframe + struct.pack('<HH', 1, len(delta)) + delta
    density = journal_density(journal)
    assert density.sum() == 2 and density[4, 4, 5] and density[4, 4, 4] and not density[5, 5, 5]
    file = directory / "smoke-journal.json"
    cloud = {"id": "2-7", "center": [100, 200, 300], "raw": base64.b64encode(journal).decode()}
    file.write_text(json.dumps({"version": 1, "frames": [{"tick": 11, "clouds": [cloud]},
                                                        {"tick": 13, "clouds": []}]}), encoding="utf-8")
    tracks = journal_tracks(file, [10, 11, 12, 13])
    assert list(tracks["2-7"]) == [2, 3]
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    folder = directory / "volumes"
    assert import_smoke(scene, folder, True, 4, tracks) == 1
    obj = scene.objects["Smoke volume 1"]
    assert obj.users_collection[0].hide_render
    scene.frame_set(1)
    assert obj.hide_viewport
    scene.frame_set(2)
    assert not obj.hide_viewport and (obj.location - blender_take.source_position(cloud["center"])).length < 1e-6
    scene.frame_set(4)
    assert obj.hide_viewport
    assert len(list(folder.rglob('*.png'))) == 4
    camera = blender_take.camera_frame(11, (0, 0, 0, 0, 0, 0, 90), 1)
    core = np.zeros((SIDE,) * 3, dtype=np.uint8)
    core[12:20, 12:20, 13:19] = 1
    depth = np.zeros((65, 65), dtype=np.float32)
    assert trace_cloud(camera, (-500, 0, 0), core, depth) is None and not depth.any()
    assert trace_cloud(camera, (500, 0, 0), core, depth)
    assert abs(depth[32, 32] - 72 * 0.0254 * 2.5) < 1e-4
    assert depth[0, 0] == 0
    try:
        journal_density(journal[:-1])
    except ValueError as error:
        assert "Invalid" in str(error)
    else:
        raise AssertionError("Accepted a truncated smoke journal.")


def check_cached_texture_validation(directory):
    folder = directory / "cache validation"
    folder.mkdir()
    asset = folder / "map.glb"
    content = json.dumps({"images": [{"uri": "colour%20image.png"}, {"bufferView": 3}]}).encode()
    asset.write_bytes(struct.pack("<4sIII4s", b'glTF', 2, 20 + len(content), len(content), b'JSON') + content)
    assert blender_take.glb_missing_textures(asset) == [Path("colour image.png")]
    (folder / "colour image.png").write_bytes(b"test texture")
    assert blender_take.glb_missing_textures(asset) == []
    cache = directory / "cache repair"
    cache.mkdir()
    stamp = blender_take.stamp_key([])
    exported = cache / f"map-{stamp}"
    exported.mkdir()
    export = exported / asset.name
    export.write_bytes(asset.read_bytes())
    (exported / "used-by-another-take.txt").write_text("keep", encoding="utf-8")

    def convert(arguments, check):
        target = Path(arguments[arguments.index("-o") + 1])
        target.write_bytes(asset.read_bytes())
        (target.parent / "colour image.png").write_bytes(b"test texture")
        return blender_take.subprocess.CompletedProcess(arguments, 0)

    with patch.object(blender_take.subprocess, 'run', side_effect=convert) as process:
        config = (folder / "map.vpk", "maps/map.vmap_c", folder / "viewer.exe", cache, folder / "gameinfo.gi")
        assert blender_take.convert_resource(*config) == export
        assert blender_take.convert_resource(*config) == export
    assert process.call_count == 1
    assert (exported / "used-by-another-take.txt").read_text(encoding="utf-8") == "keep"


def check_take_image_reuse(directory):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    cache = directory / "image reuse"
    cache.mkdir()
    generated = bpy.data.images.new("Test PNG", 1, 1, alpha=True)
    generated.filepath_raw = str(cache / "test.png")
    generated.file_format = 'PNG'
    generated.save()
    png = (cache / "test.png").read_bytes()
    material = bpy.data.materials.new("Test image users")
    material.use_nodes = True

    def image_user(folder, suffix, name="texture.png"):
        target = cache / folder / name
        target.parent.mkdir()
        target.write_bytes(png + suffix)
        node = material.node_tree.nodes.new('ShaderNodeTexImage')
        node.image = bpy.data.images.load(str(target), check_existing=False)
        return node

    first = image_user("A", b'A')
    duplicate = image_user("B", b'A')
    alternate = image_user("C", b'B')
    data = image_user("D", b'A')
    data.image.colorspace_settings.name = 'Non-Color'
    renamed = image_user("E", b'A', "another-material.png")
    assert blender_take.prepare_take_images(cache, False) == 2
    assert first.image == duplicate.image == renamed.image
    assert len({first.image, alternate.image, data.image}) == 3
    Path(alternate.image.filepath).unlink()
    try:
        blender_take.prepare_take_images(cache, False)
    except ValueError as error:
        assert "1 missing file textures" in str(error)
    else:
        raise AssertionError("A missing texture was accepted")


def check_texture_limit(directory):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    cache = directory / "texture limit"
    cache.mkdir()

    def textured(name, width, height):
        generated = bpy.data.images.new(name, width, height, alpha=True)
        generated.filepath_raw = str(cache / f"{name}.png")
        generated.file_format = 'PNG'
        generated.save()
        bpy.data.images.remove(generated)
        material = bpy.data.materials.new(name)
        material.use_nodes = True
        node = material.node_tree.nodes.new('ShaderNodeTexImage')
        node.image = bpy.data.images.load(str(cache / f"{name}.png"))
        mesh = bpy.data.meshes.new(name)
        mesh.materials.append(material)
        obj = bpy.data.objects.new(name, mesh)
        bpy.context.scene.collection.objects.link(obj)
        return obj, node.image

    wall, large = textured("wall", 16, 8)
    sign, small = textured("sign", 4, 4)
    lightmap, atlas = textured("lightmap", 16, 16)
    atlas["mvm_atlas"] = True
    player, skin = textured("skin", 16, 16)
    original = Path(large.filepath)
    before = original.read_bytes()
    assert blender_take.limit_map_textures([wall, sign, lightmap, player], [player], 4, cache, False) == 1
    assert tuple(large.size) == (4, 2) and original.read_bytes() == before
    assert [tuple(image.size) for image in (small, atlas, skin)] == [(4, 4), (16, 16), (16, 16)]
    # A second export finds the smaller copy again instead of rescaling.
    large.filepath = str(original)
    large.reload()
    assert blender_take.limit_map_textures([wall], [], 4, cache, False) == 1
    assert tuple(large.size) == (4, 2) and len(list((cache / "textures-4").iterdir())) == 1


def check_stationary_lights(directory):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    folder = directory / "stationary"
    folder.mkdir()
    size = 64
    # A 200 unit floor at the origin, facing up, spread over the whole atlas.
    positions = np.array(((-100, -100, 0), (100, -100, 0), (100, 100, 0), (-100, 100, 0)), '<f4')
    uvs = np.array(((0, 1, 0), (1, 1, 0), (1, 0, 0), (0, 0, 0)), '<f4')  # The file counts v downwards.
    indices = np.array((0, 1, 2, 0, 2, 3), '<u4')
    layout = folder / "triangles.bin"
    layout.write_bytes(struct.pack('<8s5I', b'MVMUV001', size, size, 1, 4, 6)
                       + positions.tobytes() + uvs.tobytes() + indices.tobytes())

    def write_atlas(name, pixels, file_format):
        image = bpy.data.images.new(name, size, size, alpha=True, float_buffer=file_format == 'OPEN_EXR')
        image.colorspace_settings.name = 'Non-Color'
        image.alpha_mode = 'CHANNEL_PACKED'
        image.pixels.foreach_set(pixels.astype(np.float32).ravel())
        image.filepath_raw = str(folder / name)
        image.file_format = file_format
        image.save()
        bpy.data.images.remove(image)
        return folder / name

    base = np.zeros((size, size, 4))
    base[:, :, :3] = 0.25
    base[:, :, 3] = 1
    irradiance = write_atlas("irradiance.exr", base, 'OPEN_EXR')
    shadows = np.zeros((size, size, 4))
    shadows[:, :size // 2, 1] = 1  # The light in channel 1 is hidden from the western half.
    shadows[:, :, 3] = 1
    shadow = write_atlas("shadows.png", shadows, 'PNG')
    barn = {"kind": "light_barn", "origin": [0, 0, 100], "angles": [90, 0, 0], "color": [255, 255, 255],
            "brightness": 0, "brightnessScale": 1, "range": 200, "bakedShadowIndex": 1, "directLight": 3,
            "properties": {name: {"type": "string", "value": value} for name, value in
                           (("size_params", "[ 50.0, 50.0, 0.01 ]"), ("soft_x", "0"), ("soft_y", "0"),
                            ("skirt", "0"), ("skirt_near", "0"))}}
    baked = dict(barn, directLight=1)  # Already in the atlas.
    atlas, count = blender_take_stationary.stationary_irradiance(layout, irradiance, shadow,
                                                                {"lights": [barn, baked]})
    assert count == 1 and atlas != irradiance, (atlas, count)
    lit = blender_take_stationary.load_pixels(atlas)
    # Texel (48, 32) sits at x 51.6, y 1.6. The frustum's apex is 200 units above the floor.
    x, y = (48.5 / size) * 200 - 100, (32.5 / size) * 200 - 100
    squared = x * x + y * y + 200 * 200
    expected = 0.25 + 4 * 10000 / squared * 200 / math.sqrt(squared)
    assert abs(float(lit[32, 48, 0]) - expected) < 0.01, (lit[32, 48], expected)
    assert abs(float(lit[32, 16, 0]) - 0.25) < 0.001, lit[32, 16]
    assert blender_take_stationary.stationary_irradiance(layout, irradiance, shadow,
                                                         {"lights": [barn, baked]})[0] == atlas
    assert blender_take_stationary.stationary_irradiance(layout, irradiance, shadow,
                                                         {"lights": [baked]}) == (irradiance, 0)

    omni = blender_take_stationary.StationaryLight(
        {"kind": "light_omni2", "origin": [0, 0, 100], "angles": [0, 0, 0], "color": [255, 255, 255],
         "brightness": 0, "brightnessScale": 1, "range": 1000, "bakedShadowIndex": 0, "properties": {}})
    values = omni.shade(np.array(((0.0, 0, 0), (0, 0, 200))), np.array(((0.0, 0, 1), (0, 0, 1))))
    assert abs(values[0, 0] - 1) < 1e-6 and not values[1].any(), values


def check_post_processing(directory):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    entities = ('====0====\nclassname  "post_processing_volume"\nmaster  false\n'
                'postprocessing  resource_name:"local.vpost"\n'
                '====1====\nclassname  "post_processing_volume"\nmaster  true\nenableexposure  true\n'
                'minexposure  1.0\nmaxexposure  1.2\npostprocessing  resource_name:"lighting/map.vpost"\n')
    volume = blender_take_postprocess.master_volume(entities)
    assert volume == {"resource": "lighting/map.vpost", "exposure": (1.0, 1.2)}, volume
    size = 4
    table = bytes(value for blue in range(size) for green in range(size) for red in range(size)
                  for value in (red * 85, green * 85, blue * 85, 255))
    curve = dict(ExposureBias=0.0, ShoulderStrength=0.15, LinearStrength=0.5, LinearAngle=0.1, ToeStrength=0.2,
                 ToeNum=0.02, ToeDenom=0.3, WhitePoint=4.0)
    text = "m_bHasTonemapParams = true\n" + "".join(f"m_fl{k} = {v}\n" for k, v in curve.items())
    text += (f"m_bHasColorCorrection = true\nm_nColorCorrectionVolumeDim = {size}\n"
             f"m_colorCorrectionVolumeData = \n#[\n{table.hex(' ')}\n]\n")
    parsed = blender_take_postprocess.parse_post_process(text)
    assert parsed == {"curve": curve, "lut": table, "size": size}

    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.render.resolution_x, scene.render.resolution_y = 32, 18
    scene.eevee.taa_render_samples = 1
    scene.camera = bpy.data.objects.new("Camera", bpy.data.cameras.new("Camera"))
    scene.collection.objects.link(scene.camera)
    scene.world = bpy.data.worlds.new("Flat")
    scene.world.use_nodes = True
    background = next(node for node in scene.world.node_tree.nodes if node.type == 'BACKGROUND')
    color = (0.5, 0.2, 0.05)
    background.inputs['Color'].default_value = (*color, 1)
    assert blender_take_postprocess.add_post_processing(
        scene, {**parsed, "resource": "lighting/map.vpost", "exposure": (1.0, 1.0)}, "test") == 1
    scene.render.image_settings.file_format = 'PNG'
    scene.render.filepath = str(directory / "post.png")
    bpy.ops.render.render(write_still=True)
    image = bpy.data.images.load(scene.render.filepath)
    image.colorspace_settings.name = 'Non-Color'

    def curved(x):
        return (x * (x * 0.15 + 0.05) + 0.004) / (x * (x * 0.15 + 0.5) + 0.06) - 0.02 / 0.3

    for value, shown in zip(color, image.pixels[:3]):
        linear = curved(min(value * 2.8, 16)) / curved(16)
        expected = linear * 12.92 if linear <= 0.0031308 else 1.055 * linear ** (1 / 2.4) - 0.055
        assert abs(shown - expected) < 0.01, (value, shown, expected)


def check_reference_material():
    material = bpy.data.materials.new("Reference material")
    material.use_nodes = True
    material["vmat"] = {"ShaderName": "csgo_environment.vfx", "IntParams": {"F_MATERIAL_REFERENCE": 1},
                        "FloatParams": {"g_fTextureColorBrightness1": 2.0, "g_fTextureColorContrast1": 0.25,
                                        "g_fTextureColorSaturation1": 0.0},
                        "TextureParams": {"g_tColor1": "materials/sample_color.vtex",
                                          "g_tHeight1": "materials/sample_height.vtex"}}
    tree = material.node_tree
    base = tree.nodes.new('ShaderNodeTexImage')
    base.image = bpy.data.images.new("sample_color.vtex", 2, 2)
    shader = next(node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED')
    tree.links.new(base.outputs['Color'], shader.inputs['Base Color'])
    mask = bpy.data.images.new("Tint mask", 2, 2, alpha=True)
    assert blender_take.restore_reference_materials([material], lambda _: None, lambda _: (0.2, 0.3, 0.4)) == 0
    assert shader.inputs['Base Color'].links[0].from_node == base
    assert blender_take.restore_reference_materials([material], lambda _: mask, lambda _: (0.2, 0.3, 0.4)) == 1
    blend = shader.inputs['Base Color'].links[0].from_node
    assert blend.inputs[0].links[0].from_socket.name == "Green"
    assert blend.inputs[1].links[0].from_node == base
    saturation = blend.inputs[2].links[0].from_node
    assert saturation.inputs[0].default_value == 0.0
    offset = saturation.inputs[2].links[0].from_node
    assert (Vector(offset.inputs[1].default_value) - Vector((0.3, 0.45, 0.6))).length < 1e-6
    assert mask.colorspace_settings.name == 'Non-Color' and mask.alpha_mode == 'CHANNEL_PACKED'


def check_model_tint():
    from blender_take_layers import model_tint, restore_environment_tint, tint_chain

    def tinted_material(name, vmat):
        material = bpy.data.materials.new(name)
        material.use_nodes = True
        material["vmat"] = vmat
        tree = material.node_tree
        base = tree.nodes.new('ShaderNodeTexImage')
        base.image = bpy.data.images.new("tinted_color.vtex", 2, 2)
        multiply = tree.nodes.new('ShaderNodeMix')
        multiply.data_type, multiply.blend_type = 'RGBA', 'MULTIPLY'
        multiply.inputs['Factor'].default_value = 1.0
        tree.links.new(base.outputs['Color'], next(item for item in multiply.inputs if item.identifier == 'A_Color'))
        next(item for item in multiply.inputs if item.identifier == 'B_Color').default_value = (0.5, 0.25, 0.0, 1.0)
        shader = next(node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED')
        tree.links.new(next(item for item in multiply.outputs if item.identifier == 'Result_Color'),
                       shader.inputs['Base Color'])
        return material, base, shader

    vmat = {"ShaderName": "csgo_environment.vfx", "FloatParams": {"g_flModelTintAmount": 1.0},
            "TextureParams": {"g_tColor1": "materials/tinted_color.vtex",
                              "g_tHeight1": "materials/tinted_height.vtex"}}
    material, base, shader = tinted_material("Tinted prop", vmat)
    nodes, _, factor, attribute = tint_chain(base.outputs['Color'])
    assert len(nodes) == 1 and attribute is None and (Vector(factor) - Vector((0.5, 0.25, 0.0))).length < 1e-6
    tint = model_tint(vmat, factor, attribute)
    assert (Vector(tint.color) - Vector((0.5, 0.25, 0.0))).length < 1e-6 and tint.amount == 1.0
    # A pale tint barely recolors; a tint amount of zero never does.
    assert abs(model_tint(vmat, (1.0, 1.0, 0.9), None).amount - 0.1) < 1e-6
    assert model_tint({"FloatParams": {"g_flModelTintAmount": 0.0}}, (1.0, 1.0, 1.0), None).amount == 0.0

    mask = bpy.data.images.new("tinted mask", 2, 2, alpha=True)
    assert restore_environment_tint([material], lambda _: mask) == 1
    source = shader.inputs['Base Color'].links[0].from_node
    assert source.type == 'VECT_MATH', "the plain multiply should be replaced by a masked hue tint"
    assert not any(node.type == 'MIX' for node in material.node_tree.nodes)
    assert mask.colorspace_settings.name == 'Non-Color' and mask.alpha_mode == 'CHANNEL_PACKED'
    assert restore_environment_tint([material], lambda _: mask) == 0


def check_organization():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    for name in ("n0_lr0_c1_s_mesh_regular1.meshset_0", "n0_lr0_c2_s_mesh_overlay2.meshset_0", "desk"):
        bpy.ops.mesh.primitive_cube_add()
        bpy.context.object.name = name
    bpy.ops.object.light_add(type='SUN')
    blender_take.organize_map(scene, "Test map", converted=True)
    map_collections = scene.collection.children["Map"].children["Test map"].children
    assert set(map_collections.keys()) == {"Geometry", "Decals and overlays", "Static props"}
    assert map_collections["Static props"].objects["desk"]
    assert len(scene.collection.children["Lighting"].objects) == 1
    assert not scene.collection.objects

    material = bpy.data.materials.new("Source glass")
    material.use_nodes = True
    material["vmat"] = {"ShaderName": "csgo_glass.vfx", "VectorParams": {
        "GlassMaskTranslucency": [0.5, 0.5, 0.5, 0.0], "g_flTranslucencyRemap": [0.1, 0.5, 0.0, 0.0],
    }}
    original_alpha = material.copy()
    shader = next(node for node in material.node_tree.nodes if node.type == 'BSDF_PRINCIPLED')
    linked_shader = next(node for node in original_alpha.node_tree.nodes if node.type == 'BSDF_PRINCIPLED')
    opacity = original_alpha.node_tree.nodes.new("ShaderNodeTexImage")
    original_alpha.node_tree.links.new(opacity.outputs["Alpha"], linked_shader.inputs["Alpha"])
    assert blender_take.restore_source_glass((material, original_alpha)) == 1
    assert abs(shader.inputs["Alpha"].default_value - 0.3) < 1e-6
    assert material.surface_render_method == 'DITHERED' and linked_shader.inputs["Alpha"].is_linked
    with_mask = material.copy()
    with_mask["vmat"]["TextureParams"] = {"g_tGlassDust": "dust.vtex", "g_tGlassTintColor": "tint.vtex"}
    dust = bpy.data.images.new("Dust", 1, 1, alpha=True)
    tint = bpy.data.images.new("Tint", 1, 1)
    sources = {"dust.vtex": dust, "tint.vtex": tint}
    assert blender_take.restore_source_glass((with_mask, original_alpha), sources.get) == 0
    masked_shader = next(node for node in with_mask.node_tree.nodes if node.type == 'BSDF_PRINCIPLED')
    masked_shader.inputs["Alpha"].default_value = 1.0
    assert blender_take.restore_source_glass((with_mask,), sources.get) == 1
    opacity_filter = masked_shader.inputs["Alpha"].links[0].from_node
    assert opacity_filter.label == "Glass tint transmittance"
    remap = opacity_filter.inputs["Value"].links[0].from_node
    assert abs(remap.inputs["To Min"].default_value - 0.1) < 1e-6
    assert remap.inputs["Value"].links[0].from_node.image == dust
    assert masked_shader.inputs["Base Color"].links[0].from_node.image == dust

    frames = [blender_take.camera_frame(10, (0, 0, 0, 0, 0, 0, 90), 16 / 9)]
    manifest = {"width": 1920, "height": 1080, "outputFps": 64}
    template = bpy.data.objects.new("Model", None)
    asset = {"model": "models/example.vmdl", "meshMask": "1"}
    roles = ("player", "weapon", "droppedWeapon", "projectile", "plantedBomb", "viewWeapon", "viewArms", "viewAttachment")
    entities = [{"role": role, "handle": index, "asset": 1, "label": "Player one" if role == "player" else "",
                 "world": [0, 0, 0, 0, 0, 0, 1, 1], "bones": []}
                for index, role in enumerate(roles, 1)]
    rows = [{"entities": entities, "events": [{"kind": "bullet_impact", "position": [0, 0, 0]}]}]
    first_person = blender_take.import_animation(scene, frames, manifest, rows, {1: asset},
                                                 {(blender_take.model_resource(asset["model"]), 1): [template]}, 30)
    blender_take.add_event_cues(scene, rows, first_person)
    groups = scene.collection.children
    assert "Player one" in groups["Players"].objects
    assert set(groups["Weapons"].children.keys()) == {"Carried", "Dropped"}
    assert set(groups["Entities"].children.keys()) == {"Bomb", "Grenade projectiles"}
    assert len(groups["Effects"].children["World event cues"].children["Bullet impacts"].objects) == 1
    assert set(first_person.collection.children["Viewmodel"].children.keys()) == {
        "Arms", "Gloves and attachments", "Held weapons",
    }
    assert first_person.render.film_transparent


def check_map_batching():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    opaque = bpy.data.materials.new("Opaque map material")
    transparent = bpy.data.materials.new("Transparent map material")
    transparent.node_tree.nodes['Principled BSDF'].inputs['Alpha'].default_value = 0.5
    for suffix, x, material in (("first", 1, opaque), ("second", 2, opaque), ("distant", 30, opaque),
                                ("glass", 3, transparent), ("other glass", 4, transparent)):
        bpy.ops.mesh.primitive_cube_add(size=1, location=(x, 1, 1))
        obj = bpy.context.object
        obj.name = "n0_lr0_agg_merge_" + suffix
        obj.data.materials.append(material)
        # Imported static aggregates use the same world-space basis.
        bpy.ops.object.transform_apply(location=True, rotation=False, scale=False)
    geometry = blender_take.organize_map(scene, "Batch fixture", converted=True)
    faces = sum(len(obj.data.polygons) for obj in geometry.objects)
    assert blender_take.batch_world_geometry(geometry) == 1
    assert bpy.context.scene == scene and len(bpy.data.scenes) == 1
    assert len(geometry.objects) == 4 and sum(len(obj.data.polygons) for obj in geometry.objects) == faces
    combined = next(obj for obj in geometry.objects if "Source fragments" in obj)
    assert len(combined.data.polygons) == 12
    assert len(combined["Source fragments"].splitlines()) == 2
    assert set(tuple(round(v, 2) for v in vert.co) for vert in combined.data.vertices) >= {(0.5, 0.5, 0.5), (2.5, 0.5, 0.5)}


def check_map_clutter():
    dump = """
        m_clutterSceneObjects =
        [
            {
                m_instancePositions = [ [ 1.0, 2.0, 3.0 ], [ 4.0, 5.0, 6.0 ], ]
                m_instanceScales = [ 1.0, 2.0 ]
                m_InstanceOrientations32 = [ 1074791423, 1074791423 ]
                m_instanceTintSrgb = [ [ 255, 255, 255 ], [ 255, 255, 255 ] ]
                m_tiles = [ { m_nFirstInstance = 0 m_nLastInstance = 2 } ]
                m_flEndCullSize = 0.01
                m_renderableModel = resource:"maps/test/clutter_grass.vmdl"
                m_materialGroup = ""
            },
        ]
    """
    entry, = parse_clutter(dump)
    assert entry["model"] == "maps/test/clutter_grass.vmdl" and entry["tiles"] == [[0, 2]]
    assert entry["endCullSize"] == 0.01 and entry["scales"] == [1.0, 2.0]
    # The packed value holds the middle of every component range: the identity rotation.
    x, y, z, w = unpack_orientation(entry["orientations"][0])
    assert max(abs(x), abs(y), abs(z)) < 0.002 and w > 0.999
    assert unpack_orientation(entry["orientations"][0] | 0x80000000)[3] < -0.999

    # A level camera looking along -Z with a 90 degree horizontal view.
    camera = (Vector((0, 0, 0)), Matrix.Identity(3), 1.0, 0.5625)
    centers = [(0, 0, -5), (0, 0, -500), (0, 0, 20), (40, 0, -5), (0, 0, 0.5), (0, 0, 300)]
    tiles = [[index, index + 1] for index in range(len(centers))]
    keep = drawn_instances(centers, [0.2] * len(centers), tiles, 0.01, [camera], padding=1.0)
    assert list(keep) == [True, False, False, False, True, False], list(keep)
    # Later instances of a tile need a larger screen size, as the game thins them out.
    crowd = [(0, 0, -19.0)] * 200
    keep = drawn_instances(crowd, [0.2] * 200, [[0, 200]], 0.01, [camera], padding=0.0)
    assert keep[0] and 0 < keep.sum() < 200, keep.sum()
    route = blender_take.Bounds(Vector((-1, -1, 299)), Vector((1, 1, 301)))
    keep = drawn_instances(centers, [0.2] * len(centers), tiles, 0.01, [camera], 1.0, [route])
    assert keep[5] and not keep[1]

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    collection = bpy.data.collections.new("Grass")
    scene.collection.children.link(collection)

    def load(resource):
        mesh = bpy.data.meshes.new(resource)
        mesh.from_pydata([(0, 0, 0), (0.1, 0, 0), (0, 0, 0.2)], [], [(0, 1, 2)])
        obj = bpy.data.objects.new("blade", mesh)
        scene.collection.objects.link(obj)
        bpy.context.view_layer.update()
        return [obj]

    placed, total = import_clutter(collection, [entry], load, blender_take.scene_transform,
                                   lambda centers, radii, tiles, size: [True, False])
    assert (placed, total) == (1, 2)
    instancer, = collection.objects
    assert instancer["source_instances"] == 1 and instancer.modifiers[0].type == 'NODES'
    bpy.context.view_layer.update()
    instances = [item.matrix_world.translation.copy()
                 for item in bpy.context.evaluated_depsgraph_get().object_instances
                 if item.is_instance and item.object.type == 'MESH']
    assert len(instances) == 1, len(instances)
    assert (instances[0] - blender_take.source_position((1.0, 2.0, 3.0))).length < 1e-5, instances[0]

    # A lightmapped floor under the instance supplies its baked light.
    floor_point = instances[0]
    mesh = bpy.data.meshes.new("floor")
    mesh.from_pydata([floor_point + Vector(offset) for offset in ((-1, -1, -0.01), (1, -1, -0.01), (0, 1, -0.01))],
                     [], [(0, 1, 2)])
    scene.collection.objects.link(bpy.data.objects.new("floor", mesh))
    uv = mesh.uv_layers.new(name=UV_LAYER)
    for loop in range(3):
        uv.uv[loop].vector = (0.25, 0.75)
    mesh.attributes.new(FACE_MASK, 'FLOAT', 'FACE').data[0].value = 1
    lightmap_material_group(bpy.data.images.new("irradiance", 4, 4, float_buffer=True))
    material = bpy.data.materials.new("blade")
    material.use_nodes = True
    assert light_instances_from_ground(scene, [instancer], [material]) == 1
    value = instancer.data.attributes["source_ground_light"].data[0].vector
    assert (value - Vector((0.25, 0.75, 1.0))).length < 1e-5, value
    shader = next(node for node in material.node_tree.nodes if node.type == 'BSDF_PRINCIPLED')
    assert shader.inputs['Emission Color'].links[0].from_node.node_tree.name == "Source ground irradiance"
    assert not instancer.hide_viewport


def check_source_transmission():
    def leaf_material(name, flags, textures=None):
        material = bpy.data.materials.new(name)
        material.use_nodes = True
        material["vmat"] = {"ShaderName": "csgo_foliage.vfx", "IntParams": flags, "TextureParams": textures or {}}
        tree = material.node_tree
        shader = next(node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED')
        color = tree.nodes.new("ShaderNodeTexImage")
        color.image = bpy.data.images.new(f"{name} color", 2, 2, alpha=True)
        cutout = tree.nodes.new("ShaderNodeMath")
        tree.links.new(color.outputs["Color"], shader.inputs["Base Color"])
        tree.links.new(color.outputs["Alpha"], cutout.inputs[0])
        tree.links.new(cutout.outputs[0], shader.inputs["Alpha"])
        return material, shader, color, cutout

    albedo, albedo_shader, albedo_color, cutout = leaf_material(
        "Albedo leaves", {"F_TRANSMISSIVE_BACKFACE_NDOTL": 1, "F_USE_ALBEDO_FOR_TRANSMISSIVE": 1})
    textured, _, _, _ = leaf_material("Textured leaves", {"F_TRANSMISSIVE_BACKFACE_NDOTL": 1},
                                      {"g_tTransmissiveColor": "trans.vtex"})
    solid, _, _, _ = leaf_material("Front-lit only", {})
    back = bpy.data.images.new("Back light", 2, 2)
    assert blender_take.restore_source_transmission((albedo, textured, solid), {"trans.vtex": back}.get) == 2
    assert "mvm_transmission" not in solid
    output = next(node for node in albedo.node_tree.nodes if node.type == 'OUTPUT_MATERIAL')
    mix = output.inputs["Surface"].links[0].from_node
    assert mix.type == 'MIX_SHADER' and mix.inputs["Fac"].links[0].from_node == cutout
    assert not albedo_shader.inputs["Alpha"].is_linked and albedo_shader.inputs["Alpha"].default_value == 1
    added = mix.inputs[2].links[0].from_node
    assert added.type == 'ADD_SHADER' and added.inputs[0].links[0].from_node == albedo_shader
    translucent = added.inputs[1].links[0].from_node
    assert translucent.type == 'BSDF_TRANSLUCENT' and translucent.inputs["Color"].links[0].from_node == albedo_color
    textured_translucent = next(node for node in textured.node_tree.nodes if node.type == 'BSDF_TRANSLUCENT')
    assert textured_translucent.inputs["Color"].links[0].from_node.image == back
    assert blender_take.restore_source_transmission((albedo, textured)) == 0


def check_replay_shadows(directory):
    """Replayed models must darken the baked sunlight where they block it, and nowhere else."""
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.world = bpy.data.worlds.new("black")
    scene.world.use_nodes = True
    next(n for n in scene.world.node_tree.nodes if n.type == 'BACKGROUND').inputs['Color'].default_value = (0, 0, 0, 1)

    def atlas(name, value):
        image = bpy.data.images.new(name, 4, 4, alpha=True, float_buffer=True)
        image.colorspace_settings.name = 'Non-Color'
        image.pixels.foreach_set(np.tile(np.array((*value, 1), np.float32), 16))
        image.filepath_raw = str(directory / f"{name}.exr")
        image.file_format = 'OPEN_EXR'
        image.save()
        return image

    group = lightmap_material_group(atlas("replay irradiance", (0, 0, 0)))
    atlas("replay shadows", (0, 0, 0))
    bpy.ops.mesh.primitive_plane_add(size=10)
    floor = bpy.context.object
    floor.data.uv_layers[0].name = UV_LAYER
    floor.data.attributes.new(FACE_MASK, 'FLOAT', 'FACE').data[0].value = 1
    material = bpy.data.materials.new("floor")
    material.use_nodes = True
    shader = next(n for n in material.node_tree.nodes if n.type == 'BSDF_PRINCIPLED')
    shader.inputs['Base Color'].default_value = (1, 1, 1, 1)
    shader.inputs['Specular IOR Level'].default_value = 0
    floor.data.materials.append(material)
    blender_take_lightmaps.apply_irradiance(material, group)
    bpy.ops.mesh.primitive_cube_add(size=2, location=(-2, 0, 2))
    player = bpy.context.object
    bpy.ops.mesh.primitive_cube_add(size=2, location=(2, 0, 2))
    wall = bpy.context.object
    sun = bpy.data.lights.new("sun", 'SUN')
    sun.energy = 2.0
    lamp = bpy.data.objects.new("sun", sun)
    scene.collection.objects.link(lamp)
    bpy.context.view_layer.update()
    assert add_sun_shadow_map(scene, lamp, directory / "replay shadows.exr", 0)
    assert blender_take_lightmaps.add_replay_shadows(scene, lamp, [player]) == 1
    assert blender_take_lightmaps.add_replay_shadows(scene, lamp, [player]) == 0
    camera = bpy.data.cameras.new("top")
    camera.type = 'ORTHO'
    camera.ortho_scale = 10
    eye = bpy.data.objects.new("top", camera)
    eye.location = (0, 0, 10)
    scene.collection.objects.link(eye)
    scene.camera = eye
    player.visible_camera = wall.visible_camera = False
    scene.render.engine = 'BLENDER_EEVEE'
    scene.render.resolution_x = scene.render.resolution_y = 50
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.filepath = str(directory / "replay.exr")
    bpy.ops.render.render(write_still=True)
    rendered = bpy.data.images.load(scene.render.filepath)
    pixels = np.empty(50 * 50 * 4, np.float32)
    rendered.pixels.foreach_get(pixels)
    pixels = pixels.reshape(50, 50, 4)
    under_player, under_wall, open_floor = (float(pixels[row, column, 0]) for row, column in ((25, 15), (25, 35), (45, 25)))
    assert under_player < 0.05, under_player
    assert abs(open_floor - 2.0) < 0.1 and abs(under_wall - 2.0) < 0.1, (open_floor, under_wall)


def check_foliage_coverage(directory):
    """A far leaf below the alpha cutoff must pass it once the game's distance boost applies."""
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    material = bpy.data.materials.new("leaf")
    material.use_nodes = True
    material["vmat"] = {"ShaderName": "csgo_foliage.vfx", "IntParams": {"F_ALPHA_TEST": 1},
                        "FloatParams": {"g_flAlphaBoostStrength": 6, "g_flAlphaBoostDistance": 1000,
                                        "g_flGrazingAngleMask": 0.2}}
    tree = material.node_tree
    tree.nodes.remove(next(node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED'))
    output = next(node for node in tree.nodes if node.type == 'OUTPUT_MATERIAL')
    image = bpy.data.images.new("thin leaf", 4, 4, alpha=True, float_buffer=True)
    image.pixels.foreach_set(np.tile(np.array((1, 1, 1, 0.3), np.float32), 16))
    texture = tree.nodes.new('ShaderNodeTexImage')
    texture.image = image
    cutoff = tree.nodes.new('ShaderNodeMath')
    cutoff.operation = 'GREATER_THAN'
    cutoff.inputs[1].default_value = 0.4
    emission = tree.nodes.new('ShaderNodeEmission')
    tree.links.new(texture.outputs['Alpha'], cutoff.inputs[0])
    tree.links.new(cutoff.outputs[0], emission.inputs['Strength'])
    tree.links.new(emission.outputs[0], output.inputs['Surface'])
    assert blender_take.restore_foliage_coverage((material,)) == 1
    assert blender_take.restore_foliage_coverage((material,)) == 0
    bpy.ops.mesh.primitive_plane_add(size=10, rotation=(math.pi / 2, 0, 0))
    bpy.context.object.data.materials.append(material)
    camera = bpy.data.cameras.new("view")
    camera.type = 'ORTHO'
    eye = bpy.data.objects.new("view", camera)
    eye.rotation_euler = (math.pi / 2, 0, 0)
    scene.collection.objects.link(eye)
    scene.camera = eye
    scene.render.engine = 'BLENDER_EEVEE'
    scene.render.resolution_x = scene.render.resolution_y = 16
    scene.render.image_settings.file_format = 'OPEN_EXR'
    values = []
    # 1000 Source units are 25.4 metres: the boost is slight close up and complete beyond that.
    for distance in (0.5, 40.0):
        eye.location = (0, -distance, 0)
        scene.render.filepath = str(directory / f"coverage-{distance}.exr")
        bpy.ops.render.render(write_still=True)
        rendered = bpy.data.images.load(scene.render.filepath)
        pixels = np.empty(16 * 16 * 4, np.float32)
        rendered.pixels.foreach_get(pixels)
        values.append(float(pixels.reshape(16, 16, 4)[8, 8, 0]))
    assert values[0] < 0.05 and values[1] > 0.9, values


def check_back_light(directory):
    """A back-lit card must pass on the game's Lambertian back-face light."""
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    material = bpy.data.materials.new("leaf")
    material.use_nodes = True
    material["vmat"] = {"IntParams": {"F_TRANSMISSIVE_BACKFACE_NDOTL": 1, "F_USE_ALBEDO_FOR_TRANSMISSIVE": 1}}
    shader = next(node for node in material.node_tree.nodes if node.type == 'BSDF_PRINCIPLED')
    shader.inputs["Base Color"].default_value = (0.5, 0.5, 0.5, 1)
    shader.inputs["Specular IOR Level"].default_value = 0
    assert blender_take.restore_source_transmission((material,)) == 1
    bpy.ops.mesh.primitive_plane_add(size=2, rotation=(math.pi / 2, 0, 0))
    bpy.context.object.data.materials.append(material)
    camera = bpy.data.cameras.new("front")
    camera.type = 'ORTHO'
    eye = bpy.data.objects.new("front", camera)
    eye.location, eye.rotation_euler = (0, -3, 0), (math.pi / 2, 0, 0)
    sun = bpy.data.lights.new("behind", 'SUN')
    sun.energy = math.pi
    lamp = bpy.data.objects.new("behind", sun)
    lamp.rotation_euler = (math.radians(-55), 0, 0)  # 35 degrees above the horizon behind the card.
    for obj in (eye, lamp):
        scene.collection.objects.link(obj)
    scene.camera = eye
    scene.render.engine = 'BLENDER_EEVEE'
    scene.render.resolution_x = scene.render.resolution_y = 16
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.filepath = str(directory / "back-light.exr")
    bpy.ops.render.render(write_still=True)
    image = bpy.data.images.load(scene.render.filepath)
    pixels = np.empty(16 * 16 * 4, np.float32)
    image.pixels.foreach_get(pixels)
    value = float(pixels.reshape(16, 16, 4)[8, 8, 0])
    assert abs(value - 0.5 * math.sin(math.radians(55))) < 0.02, value


def check_baked_sky_backdrop():
    world = bpy.data.worlds.new("Authored HDR sky")
    world.use_nodes = True
    tree = world.node_tree
    background = next(node for node in tree.nodes if node.type == 'BACKGROUND')
    background.inputs['Strength'].default_value = 8
    blender_take.use_sky_backdrop(world)
    output = next(node for node in tree.nodes if node.type == 'OUTPUT_WORLD')
    mix = output.inputs['Surface'].links[0].from_node
    assert mix.inputs[0].links[0].from_socket.name == "Is Camera Ray"
    assert mix.inputs[1].links[0].from_node.inputs['Strength'].default_value == 0
    assert background.inputs['Strength'].default_value == 8, "the visible sky keeps its authored brightness"
    assert world.sun_threshold == 0


def check_authored_reflections():
    resource = 'maps/test/cubemaps/env_cubemap_array.vtex_c'

    def probe(index, low, high, *, angles=(0, 0, 0), disabled=False):
        fields = {"array_index": index, "box_mins": low, "box_maxs": high, "startdisabled": disabled}
        properties = {key: {"value": json.dumps(value)} for key, value in fields.items()}
        properties["cubemaptexture"] = {"value": 'resource_name:"' + resource.removesuffix('_c') + '"'}
        return {"kind": "env_combined_light_probe_volume", "origin": (0, 0, 0),
                "angles": angles, "properties": properties}

    metadata = {"environment": [probe(0, (-40, -40, -40), (40, 40, 40)),
                                probe(1, (-8, -20, -20), (8, 20, 20), angles=(0, 90, 0)),
                                probe(2, (-4, -4, -4), (4, 4, 4), disabled=True)]}
    samples = [blender_take.camera_frame(i, (x, y, 0, 0, 0, 0, 90), 16 / 9)
               for i, (x, y) in enumerate(((0, 0), (14, 4), (0, 9), (44, 0)), 1)]
    weights = take_probe_weights(metadata, samples)
    assert set(weights) == {(resource, 0), (resource, 1)}
    assert np.allclose(weights[(resource, 0)], [0.0, 0.5, 1.0, 0])
    assert np.allclose(weights[(resource, 1)], [1.0, 0.5, 0, 0])
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    images = {asset: bpy.data.images.new(f"Probe {asset[1]}", width=4, height=2) for asset in weights}
    add_probe_world(scene, images, weights)
    tree = scene.world.node_tree
    assert scene['mvm_reflection_probe_count'] == 2
    assert any(link.from_socket.name == 'Is Glossy Ray' and link.to_node.type == 'MIX_SHADER' for link in tree.links)
    group = next(node.node_tree for node in tree.nodes if node.type == 'GROUP')
    assert {node.image for node in group.nodes if node.type == 'TEX_ENVIRONMENT'} == set(images.values())
    curves = group.animation_data.action.layers[0].strips[0].channelbag(group.animation_data.action_slot).fcurves
    assert len(curves) == 2
    assert sorted(curve.evaluate(3) for curve in curves) == [0.0, 1.0]


def run():
    pose_cases = [((0, 90, 0), (0, 0, -1), (1, 0, 0)),
                  ((90, 0, 0), (0, 0, -1), (0, 0, -1)),
                  ((0, 0, 90), (0, 1, 0), (-1, 0, 0))]
    for angles, axis, expected in pose_cases:
        frame = blender_take.camera_frame(10, (0, 0, 0, *angles, 90), 16 / 9)
        assert ((frame.rotation @ Vector(axis)) - Vector(expected)).length < 1e-5, angles

    with TemporaryDirectory(prefix="mvm-blender-take-") as root:
        directory = Path(root)
        source = directory / "map.blend"
        gltf = directory / "map.gltf"
        cropped = directory / "cropped.blend"
        cues = directory / "tracks.json"
        write_take(directory)
        build_map(source, gltf)
        tracks = {"players": {"42": {"samples": [{"tick": 10, "pos": [0, -80 / 0.0254, 0], "alive": True},
                                                 {"tick": 12, "pos": [0, 200 / 0.0254, 0], "alive": True}]}}}
        cues.write_text(json.dumps(tracks), encoding="utf-8")
        common = ["--take", str(directory), "--in-tick", "10", "--out-tick", "12",
                  "--view-distance", "40", "--padding", "2"]
        blender_take.main([*common, "--map", str(source), "--output", str(cropped),
                           "--tracks", str(cues), "--player", "42", "--keep-collection", "Keep sky"])
        bpy.ops.wm.open_mainfile(filepath=str(cropped))
        assert meshes() == {"first", "second", "behind_near", "actor_route", "sky"}, meshes()
        assert "between mesh" not in bpy.data.meshes
        assert bpy.context.scene.world.name == "Map World"
        assert bpy.data.objects["Map Sun"].data.type == 'SUN'
        check_camera()
        bpy.ops.wm.open_mainfile(filepath=str(source))
        assert len(meshes()) == 11

        shared = directory / "shots" / "gltf-crop.blend"
        blender_take.main([*common, "--map", str(gltf), "--output", str(shared)])
        bpy.ops.wm.open_mainfile(filepath=str(shared))
        assert meshes() == {"first", "second", "behind_near"}, meshes()
        textures = [image for image in bpy.data.images if image.source == 'FILE' and image.users]
        assert len(textures) == 1 and textures[0].name.startswith("first-color")
        assert not textures[0].packed_file and Path(bpy.path.abspath(textures[0].filepath)).is_file()
        check_camera()
        blender_take.main([*common, "--map", str(gltf), "--output", str(directory / "full.blend"),
                           "--full-map", "--pack-textures"])
        assert len(meshes()) == 11
        textures = [image for image in bpy.data.images if image.source == 'FILE' and image.users]
        assert len(textures) == 2 and all(image.packed_file for image in textures)
        blender_take.main(["--take", str(directory), "--map", str(gltf), "--in-tick", "10", "--out-tick", "11",
                           "--padding", "2", "--output", str(directory / "automatic.blend")])
        assert "beyond_distance" in meshes() and "behind_far" not in meshes(), meshes()
        _, frames, _, _ = blender_take.read_take(directory, None, None)
        assert len(frames) == 5
        try:
            blender_take.read_take(directory, 8, 10)
        except ValueError as error:
            assert "inside" in str(error)
        else:
            raise AssertionError("An out-of-bounds range was accepted")
        check_scene_capture(directory)
        check_renderer_projection()
        check_mesh_masks()
        check_mesh_mask_cache(directory)
        check_constant_pose()
        check_baked_lighting(directory)
        check_smoke_journal(directory)
        check_cached_texture_validation(directory)
        check_take_image_reuse(directory)
        check_texture_limit(directory)
        check_post_processing(directory)
        check_stationary_lights(directory)
        check_reference_material()
        check_model_tint()
        check_organization()
        check_source_transmission()
        check_back_light(directory)
        check_foliage_coverage(directory)
        check_replay_shadows(directory)
        check_map_clutter()
        check_baked_sky_backdrop()
        check_authored_reflections()
        check_map_batching()
        check_cached_model(gltf)


run()
print("Blender take tests passed.")
