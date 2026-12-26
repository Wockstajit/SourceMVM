"""Run with Blender in background mode and --python-exit-code 1."""

import base64
from contextlib import redirect_stdout
import csv
import io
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

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "blender"))
import blender_take
import blender_take_lightmaps
import blender_take_postprocess
import blender_take_stationary
from blender_take_clutter import drawn_instances, import_clutter, parse_clutter, unpack_orientation
from blender_take_lightmaps import (FACE_MASK, UV_LAYER, LightmapLayout, add_baked_irradiance, add_sun_shadow_map,
                                  light_instances_from_ground, lightmap_material_group)
from blender_take_probes import add_probe_world, take_probe_weights
from blender_take_smoke import SIDE, import_smoke, journal_density, journal_tracks, render_density, trace_cloud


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
        if i == 2:
            row["entities"] = [{"handle": 17, "asset": 4, "role": "viewAttachment",
                                "world": pose, "bones": [pose]}]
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
    assert selected.held == {(17, 4)}
    assert not any(obj.get("source_role") == "viewAttachment" for obj in view.objects)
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

    # Two players share a model. Only the one whose glove model was recorded is marked as wearing it.
    rows[3]["tick"] = 11
    rows[3]["entities"] = [
        {"handle": 30, "asset": 4, "role": "player", "world": pose, "bones": []},
        {"handle": 31, "asset": 4, "role": "player", "world": pose, "bones": []},
        {"handle": 40, "asset": 4, "role": "gloves", "wearer": 30, "world": pose, "bones": []},
    ]
    sidecar.write_text("\n".join(map(json.dumps, rows)), encoding="utf-8")
    assets, selected = blender_take.read_scene(directory, manifest, frames)
    assert selected.gloved == {(30, 4)} and selected.bare == {4}
    bpy.ops.wm.read_factory_settings(use_empty=True)
    plain, worn = (bpy.data.objects.new(name, None) for name in ("plain", "worn"))
    bpy.ops.object.armature_add()
    weapon = bpy.context.object
    templates = {("weapons/test.vmdl_c", 1): [plain, weapon], ("weapons/test.vmdl_c", 1, True): [worn]}
    blender_take.import_animation(bpy.context.scene, frames, manifest, selected, assets, templates, distance=45)
    players = [obj for obj in bpy.context.scene.collection.children["Players"].objects if "source_role" in obj]
    copies = {root["source_entity_handle"]: [child.name.split(".")[0] for child in root.children] for root in players}
    assert copies["30"] == ["worn"] and "plain" in copies["31"] and "plain" in copies["40"], copies
    assert next(root for root in players if root["source_entity_handle"] == "40")["source_role"] == "gloves"

    package = directory / "pak01_dir.vpk"
    package.write_bytes(b"VPK")
    requested = []

    def variants(package, converter, resource, mask, cache, inspected, gloved=False):
        requested.append((resource, mask, gloved))
        return ("worn",) if gloved else ("plain",)

    with patch.object(blender_take, 'model_variants', side_effect=variants), \
            patch.object(blender_take, 'convert_resource', side_effect=lambda *call: call[-1]), \
            patch.object(blender_take, 'load_cached_model', side_effect=lambda meshes: [meshes]):
        loaded = blender_take.load_models(assets, directory / "map.glb", None, directory, directory / "gameinfo.gi",
                                          selected.gloved, selected.bare)
        assert loaded == {("weapons/test.vmdl_c", 1): [("plain",)], ("weapons/test.vmdl_c", 1, True): [("worn",)]}
        # A model worn only by gloved players is not loaded a second time with its own gloves.
        only = blender_take.load_models(assets, directory / "map.glb", None, directory, directory / "gameinfo.gi",
                                        selected.gloved)
        assert list(only) == [("weapons/test.vmdl_c", 1, True)]

    # A model the game cannot supply is named with the reason and left out, not fatal.
    def one_missing(package, converter, resource, mask, cache, inspected, gloved=False):
        if gloved:
            raise ValueError("no such model here")
        return ("plain",)

    log = io.StringIO()
    with patch.object(blender_take, 'model_variants', side_effect=one_missing), \
            patch.object(blender_take, 'convert_resource', side_effect=lambda *call: call[-1]), \
            patch.object(blender_take, 'load_cached_model', side_effect=lambda meshes: [meshes]), \
            redirect_stdout(log):
        some = blender_take.load_models(assets, directory / "map.glb", None, directory, directory / "gameinfo.gi",
                                        selected.gloved, selected.bare)
    assert list(some) == [("weapons/test.vmdl_c", 1)]
    assert "weapons/test.vmdl_c" in log.getvalue() and "no such model here" in log.getvalue(), log.getvalue()

    # When no model loads at all, the export fails instead of saving an empty scene.
    with patch.object(blender_take, 'model_variants', side_effect=ValueError("no such model here")), \
            redirect_stdout(io.StringIO()):
        try:
            blender_take.load_models(assets, directory / "map.glb", None, directory, directory / "gameinfo.gi")
        except RuntimeError as error:
            assert "no such model here" in str(error)
        else:
            raise AssertionError("an export with no models must fail")
    bpy.ops.wm.read_factory_settings(use_empty=True)
    blender_take.import_animation(bpy.context.scene, frames, manifest, selected, assets, {}, distance=45)
    assert not any("source_role" in obj for obj in bpy.data.objects)


    # A view attachment can change while the same first-person arm model stays live.
    rows[1]["assets"].extend([dict(asset, id=5, model="agents/ctm.vmdl", meshMask="33"),
                              dict(asset, id=6, model="arms/glove_slick/glove_slick.vmdl", meshMask="2")])
    arms = {"handle": 99, "asset": 5, "role": "viewArms", "world": pose, "bones": []}
    rows[2]["entities"].append(arms)
    rows[3]["entities"].extend([arms, dict(arms, handle=100, asset=6, role="viewAttachment")])
    sidecar.write_text("\n".join(map(json.dumps, rows)), encoding="utf-8")
    assets, selected = blender_take.read_scene(directory, manifest, frames)
    assert (99, 5) in selected.gloved and 5 in selected.bare
    assert [blender_take.has_view_gloves(row["entities"], assets) for row in selected] == [False, True, False]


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
    # A model that hides its own gloves for skinned ones keeps them unless the skinned pair was recorded.
    named = data + ('\nm_meshGroups = ["x_@0_#&thirdperson_default", "x_@1_#&thirdperson_hide_default_gloves", '
                    '"x_@2_#&firstperson_default", "x_@3_#&firstperson_hide_default_gloves"]')
    assert blender_take.mesh_variant(named, control, 2) == ("body", "gloves")
    assert blender_take.mesh_variant(named, control, 1) == ("body", "gloves")
    assert blender_take.mesh_variant(named, control, 8) == ("view_gloves", "view_sleeves")
    assert blender_take.mesh_variant(named, control, 8, gloved=True) == ("view_sleeves",)
    assert blender_take.mesh_variant(named, control, 2, gloved=True) == ("body",)
    assert blender_take.mesh_variant(named, control, 1, gloved=True) == ("body", "gloves")


def check_mesh_mask_cache(directory):
    package, converter = directory / "game.vpk", directory / "viewer.exe"
    package.write_bytes(b"VPK")
    converter.write_bytes(b"viewer")
    cache = directory / "cache"
    resource = "weapons/test.vmdl_c"
    data = 'm_modelSkeleton = {}\nm_refMeshGroupMasks = [1, 2]'
    control = 'm_Name = "body"\nm_nMeshIndex = 0\nm_Name = "slide"\nm_nMeshIndex = 1'
    with patch.object(blender_take, 'inspect_model_block', side_effect=[data, control] * 2) as inspect:
        assert blender_take.model_variants(package, converter, resource, 2, cache, {}) == ("slide",)
        assert inspect.call_count == 2
        assert blender_take.model_variants(package, converter, resource, 2, cache, {}) == ("slide",)
        assert inspect.call_count == 2
        # The copy for a player with recorded gloves is cached apart from the plain one.
        assert blender_take.model_variants(package, converter, resource, 2, cache, {}, True) == ("slide",)
        assert inspect.call_count == 4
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
    previous, samples = {}, {}
    for frame, x in enumerate((0, 0, 0, 5, 5, 5), 1):
        blender_take.key_transform(obj, Matrix.Translation((x, 0, 0)), frame, previous, samples)
    blender_take.flush_transforms(samples)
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
    # Baked surfaces take the game's brightness as it is; the live Sun is raised by Blender's pi.
    baked_sun = next(node for node in group.nodes if node.label == "Baked direct sunlight")
    assert abs(baked_sun.inputs[0].default_value[0] - 3.0) < 1e-6 and abs(light.energy - 3.0 * math.pi) < 1e-5
    shadow = next(node for node in group.nodes if node.label == "Source direct-light shadows")
    filter_input = next(node for node in group.nodes if node.label == "Baked sunlight visibility").inputs[1]
    assert filter_input.links[0].from_socket.name == "Green"
    assert shadow.inputs['Vector'].links[0].from_node.uv_map == UV_LAYER
    assert shadow.image.colorspace_settings.name == 'Non-Color' and shadow.image.alpha_mode == 'CHANNEL_PACKED'
    excluded = sun.light_linking.receiver_collection
    assert obj.name in excluded.objects and receiver.name not in excluded.objects
    assert all(item.light_linking.link_state == 'EXCLUDE' for item in excluded.collection_objects)
    normal = material.node_tree.nodes.new("ShaderNodeNormalMap")
    material.node_tree.links.new(normal.outputs['Normal'], shader.inputs['Normal'])
    assert blender_take_lightmaps.add_surface_detail(scene) == 1
    assert blender_take_lightmaps.add_surface_detail(scene) == 0
    instance = shader.inputs['Emission Color'].links[0].from_node
    assert instance.inputs["Surface normal"].links[0].from_node == normal
    indirect = next(node for node in group.nodes if node.label == "Contact strength")
    assert indirect.inputs[2].links[0].from_node.label == "Local contact shadows"
    combined = baked_sun.outputs['Vector'].links[0].to_node
    assert combined.inputs[0].links[0].from_node == indirect
    assert combined.inputs[1].links[0].from_node == baked_sun


def check_map_audio_rate(directory):
    import wave
    from blender_take_sounds import RATE, mix_track

    source = directory / "ambient.wav"
    with wave.open(str(source), "wb") as audio:
        audio.setparams((2, 2, 44100, 0, "NONE", ""))
        audio.writeframes(struct.pack("<hh", 2500, 2500) * 4410)
    track = mix_track(source, {"rate": 44100, "loopStart": 441, "loopEnd": 4410},
                      [(0, True), (0.05, False)], 0.3, directory / "ambient-mix.wav")
    with wave.open(str(track), "rb") as audio:
        assert audio.getframerate() == RATE and audio.getnchannels() == 1
        assert audio.getnframes() == round(0.3 * RATE)
        audio.setpos(RATE // 4)
        assert any(audio.readframes(100)), "The resampled loop dropped out"


def check_fire_journal(directory):
    from blender_take_fire import fire_tracks, import_fire
    from blender_take_smoke import smoke_floor
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.fps = 64
    scene.frame_end = 5
    file = directory / "fire.json"
    cell = {"id": "17-1-0", "position": [50, 30, 0]}
    file.write_text(json.dumps({"version": 1, "frames": [
        {"tick": 9, "fires": [cell]}, {"tick": 12},
        {"tick": 13, "fires": [dict(cell, position=[120, 0, 0])]}, {"tick": 14}]}))
    tracks = fire_tracks(file, [10, 11, 12, 13, 14])
    assert list(tracks[cell["id"]]) == [1, 2, 4]
    assert import_fire(scene, tracks, 5) == 1
    obj = scene.objects["Fire 17-1-0"]
    for frame, shown in enumerate((True, True, False, True, False), 1):
        scene.frame_set(frame)
        assert obj.hide_render != shown
        if shown:
            assert (obj.location - blender_take.source_position(tracks[cell["id"]][frame])).length < .0001
    bpy.ops.mesh.primitive_plane_add(size=4)
    record = {"center": (0, 0, 0), "seeds": ((16, 16, 16),)}
    assert abs(smoke_floor(scene, {1: record}) - .5) < .001
    assert smoke_floor(scene, {1: dict(record, seeds=((16, 16, 12),))}) is None


def check_particles(directory):
    import blender_take_particles as ps
    sheet = directory / "fire.mks"
    sheet.write_text('sequence 0\nframe "a.png" 1\nframe "b.png" 1\nsequence 1\nframe c.png 1\n')
    assert [[f.name for f in seq] for seq in ps.sheet_frames(sheet)] == [["a.png", "b.png"], ["c.png"]]
    sheet.write_text("sequence 0\nframe ../a.png 1\n")
    try:
        ps.sheet_frames(sheet)
    except ValueError:
        pass
    else:
        raise AssertionError("Invalid particle path was accepted")

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    bpy.ops.object.camera_add()
    scene.camera = bpy.context.object
    controls = bpy.data.objects.new("Native capture controls", None)
    scene.collection.objects.link(controls)
    controls["Captured effects"] = False
    material = bpy.data.materials.new("Test particle")
    samples = [((0, 0, 0), start, 2, 20, 0, 1, 0, 4, 0) for start in (2, 3)]
    mesh = ps.particle_mesh("Sprites", samples, material)
    obj = bpy.data.objects.new("Sprites", mesh)
    scene.collection.objects.link(obj)
    obj.modifiers.new("Playback", "NODES").node_group = ps.geometry(scene, ps.FLAMES[0], {}, controls)

    def visible(frame):
        scene.frame_set(frame)
        evaluated = obj.evaluated_get(bpy.context.evaluated_depsgraph_get()).data
        assert all(p.area > 0 for p in evaluated.polygons)
        return len(evaluated.polygons)

    assert [visible(i) for i in (1, 2, 3, 4, 5, 3)] == [0, 1, 2, 1, 0, 2]
    controls["Captured effects"] = True
    controls.update_tag()
    assert visible(3) == 0


def check_smoke_journal(directory):
    grid_seed = (5, 4, 4)
    # Brick 7 is at (4, 4, 4) and its bit 7 is local cell (1, 1, 1).
    keyframe = bytes((0, 3, 1, *grid_seed, 0, 0, 0, 0, 0)) + struct.pack('<HHQB', 1, 7, 128, 0)
    delta = struct.pack('<2sHHQB', b'\0\2', 1, 7, 1, 0)
    journal = struct.pack('<HH', 0, len(keyframe)) + keyframe + struct.pack('<HH', 1, len(delta)) + delta
    density = journal_density(journal)
    assert density.sum() == 2 and density[4, 4, 5] and density[4, 4, 4] and not density[5, 5, 5]
    edge = np.zeros((32, 32, 32), dtype=np.uint8)
    edge[0, 0, 0] = 1
    plume = render_density(np.packbits(edge).tobytes())
    assert plume[0, 0, 0] == 1 and 0 < plume[1, 0, 0] < 1 and plume[-1, 0, 0] == 0
    file = directory / "smoke-journal.json"
    cloud = {"id": "2-7", "color": [180, 129, 50], "center": [100, 200, 300], "raw": base64.b64encode(journal).decode()}
    file.write_text(json.dumps({"version": 1, "frames": [{"tick": 11, "clouds": [cloud]},
                                                        {"tick": 13, "clouds": []}]}), encoding="utf-8")
    tracks = journal_tracks(file, [10, 11, 12, 13])
    assert list(tracks["2-7"]) == [2, 3]
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    folder = directory / "volumes"
    assert import_smoke(scene, folder, True, 4, tracks) == 1
    obj = scene.objects["Smoke volume 1"]
    assert tuple(obj["mvm_smoke_color"]) == (180, 129, 50)
    shader = next(node for node in obj.data.materials[0].node_tree.nodes if node.type == 'PRINCIPLED_VOLUME')
    r, g, b, _ = shader.inputs["Color"].default_value
    assert r > g > b
    assert obj.users_collection[0].hide_render
    scene.frame_set(1)
    assert obj.hide_viewport
    scene.frame_set(2)
    assert not obj.hide_viewport and (obj.location - blender_take.source_position(cloud["center"])).length < 1e-6
    scene.frame_set(4)
    assert obj.hide_viewport
    assert len(list(folder.rglob('*.png'))) == 4
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    changed = dict(tracks["2-7"][2], density=np.packbits(np.ones((SIDE,) * 3, dtype='u1')).tobytes())
    states = {1: tracks["2-7"][2], 320: tracks["2-7"][2], 321: changed, 640: tracks["2-7"][2]}
    assert import_smoke(scene, directory / "packed-smoke", False, 640, {"cloud": states}, pack=True) == 1
    scene.frame_end = 640
    output = directory / "smoke.blend"
    bpy.ops.wm.save_as_mainfile(filepath=str(output))
    (directory / "packed-smoke" / "volume-01" / "density.png").unlink()
    bpy.ops.wm.open_mainfile(filepath=str(output), use_scripts=False)
    scene = bpy.context.scene
    material = scene.objects["Smoke volume 1"].data.materials[0]
    image = bpy.data.images["Smoke density 1"]
    assert image.packed_file and tuple(image.size) == (272, 272)
    state = next(node for node in material.node_tree.nodes if node.label == "Recorded smoke state")
    nodes = material.node_tree.nodes
    detail = next(node for node in nodes if node.label == "Smoke plume detail")
    assert detail.noise_dimensions == '4D'
    assert {"Smoke density", "Edge movement", "Skylight", "Ambient fill"} <= {n.label for n in nodes}
    for frame, expected in [(1, 0), (320, 0), (321, 1), (639, 1), (640, 0)]:
        scene.frame_set(frame)
        seconds = (frame - 1) * scene.render.fps_base / scene.render.fps
        assert abs(detail.inputs['W'].default_value - seconds * .35) < .0001
        assert state.outputs[0].default_value == expected, (frame, state.outputs[0].default_value)
    assert image.pixels[0] == 0 and image.pixels[272 * 136 * 4] == 1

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


def check_view_textures(directory):
    """A texture keeps the texels its closest view spreads over the screen, and no more."""
    from types import SimpleNamespace

    from blender_take_textures import fitted_side, view_texture_needs

    bpy.ops.wm.read_factory_settings(use_empty=True)
    cache = directory / "view textures"
    cache.mkdir()

    def panel(name, repeat=None, generated=False):
        saved = bpy.data.images.new(name, 256, 128, alpha=True)
        saved.filepath_raw = str(cache / f"{name}.png")
        saved.file_format = 'PNG'
        saved.save()
        bpy.data.images.remove(saved)
        material = bpy.data.materials.new(name)
        material.use_nodes = True
        tree = material.node_tree
        node = tree.nodes.new('ShaderNodeTexImage')
        node.image = bpy.data.images.load(str(cache / f"{name}.png"))
        if repeat:
            scaled = tree.nodes.new('ShaderNodeVectorMath')
            scaled["mvm_uv_map"], scaled["mvm_uv_repeat"] = "UVMap", repeat
            tree.links.new(scaled.outputs['Vector'], node.inputs['Vector'])
        if generated:
            coordinates = tree.nodes.new('ShaderNodeTexCoord')
            tree.links.new(coordinates.outputs['Generated'], node.inputs['Vector'])
        bpy.ops.mesh.primitive_plane_add(size=2)  # Two metres across one UV unit.
        bpy.context.object.data.materials.append(material)
        return bpy.context.object, node.image

    plain, plain_image = panel("plain")
    tiled, tiled_image = panel("tiled", repeat=4)
    odd, odd_image = panel("odd", generated=True)
    # 960 pixels per metre at one metre; the closest camera is four metres above the panels.
    frames = [SimpleNamespace(position=Vector((0, 0, height)), horizontal_slope=1.0) for height in (10, 4)]
    needs = view_texture_needs([plain, tiled, odd], frames, 1920, 1.0)
    reach = 960 * 2 / (4 - math.sqrt(2))  # The panel's far corners are nearer than its centre suggests.
    assert reach * 0.6 < needs[plain_image] < reach * 1.5, needs[plain_image]
    assert abs(needs[tiled_image] - needs[plain_image] / 4) < 1e-6
    assert needs[odd_image] is None
    assert [fitted_side(need, 2048) for need in (700, 100, 3, None, 5000)] == [1024, 128, 64, 2048, 2048]
    assert blender_take.limit_map_textures([plain, tiled, odd], [], 0, cache, False,
                                           {plain_image: 300, tiled_image: 70, odd_image: None}) == 1
    assert [tuple(image.size) for image in (plain_image, tiled_image, odd_image)] == [(256, 128), (128, 64), (256, 128)]
    # Shrinking averages the texels, so fine patterns keep their mean instead of aliasing.
    checker = bpy.data.images.new("checker", 64, 64, alpha=True)
    pattern = np.indices((64, 64)).sum(0) % 2
    checker.pixels.foreach_set(np.repeat(pattern[..., None], 4, 2).astype(np.float32).ravel())
    checker.scale(8, 8)
    pixels = np.empty(8 * 8 * 4, np.float32)
    checker.pixels.foreach_get(pixels)
    assert np.abs(pixels.reshape(-1, 4)[:, 0] - 0.5).max() < 0.05, pixels.reshape(-1, 4)[:, 0]


def check_map_fog(directory):
    """A black wall ten metres away takes half of a fog that ends at twenty."""
    import blender_take_fog

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene

    def entity(kind, **properties):
        return {"kind": kind, "properties": {key: {"value": json.dumps(value)} for key, value in properties.items()}}

    metadata = {"environment": [
        entity("env_gradient_fog", fogstart=0.0, fogend=20 / 0.0254, fogfalloffexponent=1.0, fogmaxopacity=1.0,
               fogstrength=1.0, fogcolor=[255, 255, 255], heightfog=False, startdisabled=False),
        entity("env_gradient_fog", fogstart=0.0, fogend=1.0, fogcolor=[255, 0, 0], startdisabled=True)]}
    wall = bpy.data.materials.new("wall")
    wall.use_nodes = True
    shader = next(node for node in wall.node_tree.nodes if node.type == 'BSDF_PRINCIPLED')
    shader.inputs['Base Color'].default_value = (0, 0, 0, 1)
    shader.inputs['Specular IOR Level'].default_value = 0
    glass = bpy.data.materials.new("glass")
    glass.use_nodes = True
    next(node for node in glass.node_tree.nodes if node.type == 'BSDF_PRINCIPLED').inputs['Alpha'].default_value = 0.25
    bpy.ops.mesh.primitive_plane_add(size=40, rotation=(math.pi / 2, 0, 0))
    bpy.context.object.data.materials.append(wall)
    bpy.ops.mesh.primitive_plane_add(size=1, location=(100, 0, 0))
    bpy.context.object.data.materials.append(glass)
    camera = bpy.data.cameras.new("view")
    eye = bpy.data.objects.new("view", camera)
    eye.location, eye.rotation_euler = (0, -10, 0), (math.pi / 2, 0, 0)
    scene.collection.objects.link(eye)
    scene.camera = eye
    assert blender_take_fog.add_map_fog(scene, metadata, None, 1.0, blender_take.authored_property) == 2
    assert blender_take_fog.add_map_fog(scene, metadata, None, 1.0, blender_take.authored_property) == 0
    # The pane stays a quarter opaque: the fog sits on its visible part only.
    surface = next(n for n in glass.node_tree.nodes if n.type == 'OUTPUT_MATERIAL').inputs['Surface'].links[0].from_node
    assert surface.type == 'MIX_SHADER' and abs(surface.inputs[0].default_value - 0.25) < 1e-6
    assert surface.inputs[1].links[0].from_node.type == 'BSDF_TRANSPARENT'
    assert surface.inputs[2].links[0].from_node.node_tree.name.startswith(blender_take_fog.FOG_GROUP)
    scene.render.engine = 'BLENDER_EEVEE'
    scene.render.resolution_x = scene.render.resolution_y = 16
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.filepath = str(directory / "fog.exr")
    bpy.ops.render.render(write_still=True)
    image = bpy.data.images.load(scene.render.filepath)
    pixels = np.empty(16 * 16 * 4, np.float32)
    image.pixels.foreach_get(pixels)
    value = float(pixels.reshape(16, 16, 4)[8, 8, 0])
    assert abs(value - 0.5) < 0.02, value
    # Cache's sky fog: nothing at its start distance, and thinner above its height start.
    sky = blender_take_fog.cubemap_fog(entity(
        "env_cubemap_fog", cubemapfogstartdistance=256.0, cubemapfogenddistance=17636.2,
        cubemapfogfalloffexponent=1.4, cubemapheightfog=True, cubemapfogheightstart=1900.0,
        cubemapfogheightend=6285.72, cubemapfogheightexponent=1.0, cubemapfogmaxopacity=1.0),
        blender_take.authored_property)
    assert blender_take_fog.cubemap_amount(sky, 256.0, 1700.0) < 1e-4
    low, high = (blender_take_fog.cubemap_amount(sky, 8946.1, height) for height in (1700.0, 4092.86))
    assert abs(low - 0.5 ** 1.4) < 1e-3 and abs(high - low / 2) < 1e-3, (low, high)


def check_irradiance_albedo():
    """Baked light must follow a base color that was rebuilt after the light was attached."""
    bpy.ops.wm.read_factory_settings(use_empty=True)
    group = bpy.data.node_groups.new(blender_take_lightmaps.GROUND_GROUP, 'ShaderNodeTree')
    group.interface.new_socket(name="Diffuse colour", in_out='INPUT', socket_type='NodeSocketColor')
    material = bpy.data.materials.new("pane")
    material.use_nodes = True
    tree = material.node_tree
    shader = next(node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED')
    light = tree.nodes.new('ShaderNodeGroup')
    light.node_tree = group
    dust = tree.nodes.new('ShaderNodeTexImage')
    tree.links.new(dust.outputs['Color'], shader.inputs['Base Color'])
    assert blender_take_lightmaps.sync_irradiance_albedo([material]) == 1
    assert light.inputs['Diffuse colour'].links[0].from_node == dust
    assert blender_take_lightmaps.sync_irradiance_albedo([material]) == 0
    from blender_take_layers import restore_lightmapped_layers
    material["vmat"] = {"ShaderName": "csgo_lightmappedgeneric.vfx",
                        "IntParams": {"F_LAYERS": 1, "F_FANCY_BLENDING": 1},
                        "TextureParams": {"g_tLayer2Color": "paint", "g_tBlendModulation": "mask"}}
    images = {key: bpy.data.images.new(key, 4, 4) for key in ("paint", "mask")}
    assert restore_lightmapped_layers([material], lambda name: None) == 0
    assert restore_lightmapped_layers([material], images.get) == 1
    assert restore_lightmapped_layers([material], images.get) == 0
    assert images["mask"].colorspace_settings.name == 'Non-Color'
    assert blender_take_lightmaps.sync_irradiance_albedo([material]) == 1
    assert light.inputs['Diffuse colour'].links[0].from_node.label == "Lightmapped surface layers"
    tree.links.remove(shader.inputs['Base Color'].links[0])
    shader.inputs['Base Color'].default_value = (0.2, 0.3, 0.4, 1)
    assert blender_take_lightmaps.sync_irradiance_albedo([material]) == 1
    assert not light.inputs['Diffuse colour'].is_linked
    assert abs(light.inputs['Diffuse colour'].default_value[1] - 0.3) < 1e-6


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

    # The same light only adds its glossy highlight in Blender: its diffuse light is in the atlas.
    scene = bpy.context.scene
    lights = {"lights": [dict(barn, identity="barn"), dict(baked, identity="baked")]}
    assert blender_take.add_stationary_highlights(scene, lights) == 1
    highlight = next(obj for obj in scene.objects if obj.type == 'LIGHT')
    assert highlight.data.type == 'SPOT' and highlight.data.diffuse_factor == 0, highlight.data.type
    assert highlight.data.specular_factor == 1 and highlight["source_light"] == "barn"
    # Strength 4 at the 100 unit apex distance is 40000 at one unit.
    assert abs(highlight.data.energy - 4 * math.pi ** 3 * 40000 * 0.0254 ** 2) < 1e-3, highlight.data.energy
    assert (highlight.location - Vector((0, 0, 200 * 0.0254))).length < 1e-5, highlight.location
    down = highlight.matrix_world.to_3x3() @ Vector((0, 0, -1))
    assert (down - Vector((0, 0, -1))).length < 1e-5, down
    assert abs(highlight.data.spot_size - 2 * math.atan(math.hypot(50, 50) / 100)) < 1e-5
    assert abs(highlight.data.cutoff_distance - 300 * 0.0254) < 1e-5, highlight.data.cutoff_distance


FINISH_PARAMETERS = """
	float3 g_vColor0 < Default3(0.5, 0.5, 0.5); UiType(Color); Expression(SrgbGammaToLinear(this)); >;
	int nMode < UiType(Slider); Expression(F_MODE); >;
	float g_flPaintRoughness < Default(0.6); UiType(Slider); >;
	float g_flPaintRoughness < Default(0.2); UiType(Slider); >;
	Texture2D g_tPattern < Channel(RGBA, None(TexturePattern), Linear); OutputFormat(BC7); SrgbRead(false); >;
	Texture2D g_tPattern < Channel(RGBA, None(TexturePattern), Linear); OutputFormat(BC7); SrgbRead(true); >;
	float4 g_vPatternTexCoordXform0 < UiType(VectorText); Expression(v0 = floor((g_flPatternTexCoordRotation+.005)*100)/100;
		v1 = floor((g_flPatternTexCoordScale*(g_bIgnoreWeaponSizeScale || g_flUvScale1)+.005)*100)/100;
		float4(v4*v1,-v5*v1,0,v1*v4*v9+v1*-v5*v10+(v2-.5))); >;
	float4 g_vPatternTexCoordXform0 < UiType(VectorText); Expression(v0 = floor((g_flPatternTexCoordRotation+.005)*100)/100;
		v1 = floor((g_flPatternTexCoordScale*(g_bIgnoreWeaponSizeScale || g_flWeaponLength1/36)+.005)*100)/100;
		float4(v4*v1,-v5*v1,0,v1*v4*v9+v1*-v5*v10+(v2-.5))); >;
	float4 g_vPatternTexCoordXform1 < UiType(VectorText); Expression(v0 = floor((g_flPatternTexCoordRotation+.005)*100)/100;
		v1 = floor((g_flPatternTexCoordScale*(g_bIgnoreWeaponSizeScale || g_flUvScale1)+.005)*100)/100;
		float4(v5*v1,v4*v1,0,v1*v5*v9+v1*v4*v10+(v2-.5))); >;
	float4 g_vPatternTexCoordXform1 < UiType(VectorText); Expression(v0 = floor((g_flPatternTexCoordRotation+.005)*100)/100;
		v1 = floor((g_flPatternTexCoordScale*(g_bIgnoreWeaponSizeScale || g_flWeaponLength1/36)+.005)*100)/100;
		float4(v5*v1,v4*v1,0,v1*v5*v9+v1*v4*v10+(v2-.5))); >;
	#if (S_PAINT_STYLE == 1)
		Texture2D g_tPattern < Channel(RGBA, None(TexturePattern), Linear); OutputFormat(BC7); SrgbRead(false); >;
	#endif
	#if (S_PAINT_STYLE == 2)
		float g_flPaintRoughness < Default(0.2); UiType(Slider); >;
		float4 g_vPatternTexCoordXform0 < UiType(VectorText); Expression(v0 = floor((g_flPatternTexCoordRotation+.005)*100)/100;
			v1 = floor((g_flPatternTexCoordScale*(g_bIgnoreWeaponSizeScale || g_flWeaponLength1/36)+.005)*100)/100;
			float4(v4*v1,-v5*v1,0,v1*v4*v9+v1*-v5*v10+(v2-.5))); >;
		float4 g_vPatternTexCoordXform1 < UiType(VectorText); Expression(v0 = floor((g_flPatternTexCoordRotation+.005)*100)/100;
			v1 = floor((g_flPatternTexCoordScale*(g_bIgnoreWeaponSizeScale || g_flWeaponLength1/36)+.005)*100)/100;
			float4(v5*v1,v4*v1,0,v1*v5*v9+v1*v4*v10+(v2-.5))); >;
	#endif
"""

FINISH_VERTEX = """
#version 460
struct _1
{
    vec4 g_vPatternTexCoordXform0;
    vec4 g_vPatternTexCoordXform1;
};

layout(set = 0) uniform _1 _Globals_;

layout(location = 2) in vec2 vTexCoord;
layout(location = 1) out vec4 output_1;

void main()
{
    float _5 = dot(vTexCoord.xy, _Globals_.g_vPatternTexCoordXform0.xy) + _Globals_.g_vPatternTexCoordXform0.w;
    output_1 = vec4(vTexCoord, _5, dot(vTexCoord.xy, _Globals_.g_vPatternTexCoordXform1.xy) + _Globals_.g_vPatternTexCoordXform1.w);
}
"""

FINISH_PIXEL = """
#version 460
#if defined(GL_EXT_control_flow_attributes)
#define SPIRV_CROSS_BRANCH [[dont_flatten]]
#endif
struct _2
{
    vec3 g_vColor0;
    float g_flWearAmount;
    int nMode;
};

layout(set = 1) uniform _2 _Globals_;

layout(set = 1, binding = 37) uniform texture2D g_tPattern;
layout(set = 1, binding = 23) uniform sampler g_sTrilinearWrap;

layout(location = 1) in vec4 input_1;
layout(location = 0) out vec4 output_0;

void main()
{
    vec4 _10 = texture(sampler2D(g_tPattern, g_sTrilinearWrap), input_1.zw);
    vec3 _11;
    SPIRV_CROSS_BRANCH
    if (input_1.x < 0.5)
    {
        _11 = _Globals_.g_vColor0;
    }
    else
    {
        _11 = mix(_10.xyz, vec3(1.0), vec3(float(input_1.y > 2.0)));
    }
    vec4 _12 = vec4(_11, 1.0);
    switch (_Globals_.nMode)
    {
        case 1:
        {
            _12.w = _Globals_.g_flWearAmount;
            break;
        }
        default:
        {
            break;
        }
    }
    output_0 = _12;
}
"""


GLOVE_PARAMETERS = """
VS
{
	float g_fGain < Expression(this*100); >;
}
PS
{
	float g_fGain < Expression(this*4); >;
	float g_fFlip < Expression(g_bFlip ? -1 : 1); >;
	int g_nPick < Default(1); Expression(this-1); >;
	float4 g_vXform0 < Expression(v0 = g_fTurn*3.14159/180;
		v1 = cos(v0);
		float4(v1*g_fScale,-sin(v0),0,(g_vOffset.x-.5))); >;
	float4x4 g_mTint < Expression(MatrixColorTint2(g_vOffset,1)); >;
	Texture2D g_tMask < SrgbRead(false); >;
}
"""

GLOVE_VERTEX = """
// SPIR-V source, HLSL reflection with SPIRV-Cross by KhronosGroup
static float4 output_0;
struct PS_INPUT
{
    float4 output_0 : TEXCOORD0;
    float4 gl_Position : SV_Position;
};
void MainVs_inner()
{
    float2 _1 = vPositionSs.xy;
    output_0 = float4(vTextureCoords.xyxy);
    gl_Position = float4(_1.x, _1.y, 1.0f, 1.0f);
}
"""

GLOVE_PIXEL = """
#version 460
const vec2 _5[2] = vec2[](vec2(1.0, 0.25), vec2(2.0, 0.5));
struct _9
{
    float g_fGain;
    float g_fFlip;
    int g_nPick;
    vec4 g_vXform0;
};
uniform _9 _Globals_;
layout(set = 1, binding = 0) uniform texture2D g_tMask;
layout(set = 1, binding = 1) uniform sampler g_sPoint;
layout(location = 0) in vec4 input_0;
layout(location = 0) out vec4 output_0;

void main()
{
    float _10[2] = float[](0.0, 0.0);
    int _11 = 0;
    for (;;)
    {
        if (!(_11 < 2))
        {
            break;
        }
        vec4 _12 = texture(sampler2D(g_tMask, g_sPoint), input_0.xy);
        if (_12.x > 0.5)
        {
            _10[_11] += _5[_11].y;
        }
        _11 = _11 + 1;
        continue;
    }
    float _13;
    do
    {
        if (input_0.x > 0.5)
        {
            _13 = _10[0] + _10[1];
            break;
        }
        else
        {
            _13 = _10[_Globals_.g_nPick];
            break;
        }
        break; // unreachable workaround
    } while(false);
    float _14 = dFdx(input_0.x) * _Globals_.g_fGain;
    _13 *= _Globals_.g_fFlip;
    output_0 = vec4(_13, _14, _Globals_.g_vXform0.x, 1.0);
}
"""


def check_weapon_finishes(directory):
    import blender_take_items as recorded_items
    import blender_take_skins as skins

    # The game's text formats.
    document = skins.parse_kv3('<!-- kv3 encoding:text -->\n{ a = 1 b = [ 1.5, resource_name:"x/y.vmat", true, ] '
                               'c = { d = "e\\"f" } }')
    assert document == {"a": 1, "b": [1.5, "x/y.vmat", True], "c": {"d": 'e"f'}}
    # A model keeps its sticker positions in a second document inside a triple-quoted string.
    embedded = skins.parse_kv3('{ text = """\n<!-- kv3 -->\n{ StickerMarkup = [ { Index = 4 Mesh = "body_legacy" } ] }\n""" '
                               'n = 2 }')
    assert embedded["n"] == 2
    assert skins.parse_kv3(embedded["text"]) == {"StickerMarkup": [{"Index": 4, "Mesh": "body_legacy"}]}
    items =('"items_game"\r\n{\r\n\t"paint_kits"\r\n\t{\r\n\t\t"7"\r\n\t\t{\r\n\t\t\t"name"\t\t"first"\r\n\t\t}\r\n\t}\r\n'
             '\t"sticker_kits"\r\n\t{\r\n\t\t"9"\r\n\t\t{\r\n\t\t\t"name"\t\t"sticker"\r\n\t\t}\r\n\t}\r\n'
             '\t"paint_kits"\r\n\t{\r\n\t\t"9"\r\n\t\t{\r\n\t\t\t"name"\t\t"second"\r\n'
             '\t\t\t"composite_material_path"\t\t"weapons/paints/set/second.vcompmat"\r\n\t\t}\r\n\t}\r\n}\r\n')
    assert skins.find_paint_kit(items, 9)["name"] == "second" and skins.find_paint_kit(items, 8) is None
    assert skins.recipe_resource(skins.find_paint_kit(items, 7)) == "weapons/paints/legacy/first.vcompmat"
    assert skins.recipe_resource(skins.find_paint_kit(items, 9)) == "weapons/paints/set/second.vcompmat"

    # The seed always places a pattern the same way, inside the recipe's limits.
    first, again, other = (skins.UniformRandomStream(seed) for seed in (661, 661, 662))
    rolled = [first.uniform(-50.0, -70.0) for _ in range(40)]
    assert rolled == [again.uniform(-50.0, -70.0) for _ in range(40)] != [other.uniform(-50.0, -70.0) for _ in range(40)]
    assert all(-70.0 <= value <= -50.0 for value in rolled) and len(set(rolled)) == 40

    def procedure(**fields):
        return {"m_Points": [{"m_vecCompositeMaterialAssemblyProcedures": [fields]}]}

    def variable(name, kind, **fields):
        return dict(m_strName=name, m_nVariableType="LOOSE_VARIABLE_TYPE_" + kind, **fields)

    def container(kind, alias, **fields):
        return dict(m_nCompositeMaterialInputContainerSourceType="CONTAINER_SOURCE_TYPE_" + kind, m_strAlias=alias, **fields)

    def copy_keys(source):
        return dict(m_nMutatorCommandType="COMP_MAT_PROPERTY_MUTATOR_COPY_MATCHING_KEYS",
                    m_strCopyMatchingKeys_InputContainerSrc=source)

    separate = dict(m_nMutatorCondition="COMP_MAT_MUTATOR_CONDITION_INPUT_CONTAINER_VALUE_EQUALS",
                    m_strMutatorConditionContainerName="composite_inputs",
                    m_strMutatorConditionContainerVarName="F_SEPARATE_CHANNEL_INPUTS",
                    m_strMutatorConditionContainerVarValue="1")
    documents = {
        "shared.vcompmat": procedure(
            m_vecMatchFilters=[dict(m_nCompositeMaterialMatchFilterType="MATCH_FILTER_MATERIAL_ATTRIBUTE_EXISTS",
                                    m_strMatchFilter="composite_inputs"),
                               dict(m_nCompositeMaterialMatchFilterType="MATCH_FILTER_MATERIAL_NAME_SUBSTR",
                                    m_strMatchFilter="sticker_gaps", m_bPassWhenTrue=False)],
            m_vecCompositeInputContainers=[
                container("TARGET_MATERIAL", "target"),
                container("MATERIAL_FROM_TARGET_ATTR", "composite_inputs", m_strAttrName="composite_inputs"),
                container("SPECIFIC_MATERIAL", "paint", m_strSpecificContainerMaterial="placeholder.vmat"),
                container("LOOSE_VARIABLES", "econ_instance", m_vecLooseVariables=[
                    variable("g_nRandomSeed", "INTEGER1", m_nValueIntX=0),
                    variable("g_flWearAmount", "FLOAT1", m_flValueFloatX=0.0)])],
            m_vecPropertyMutators=[
                dict(m_nMutatorCommandType="COMP_MAT_PROPERTY_MUTATOR_CONDITIONAL_MUTATORS", m_vecConditionalMutators=[
                    dict(m_nMutatorCommandType="COMP_MAT_PROPERTY_MUTATOR_RANDOM_ROLL_INPUT_VARIABLES",
                         m_strRandomRollInputVars_SeedInputVar="econ_instance.g_nRandomSeed",
                         m_vecRandomRollInputVars_InputVarsToRoll=["econ_instance.g_vPatternTexCoordOffset.xy",
                                                                   "econ_instance.g_flPatternTexCoordRotation.x",
                                                                   "missing.g_flScale.x"])]),
                dict(m_nMutatorCommandType="COMP_MAT_PROPERTY_MUTATOR_INIT", m_strInitWith_Container="target"),
                dict(m_nMutatorCommandType="COMP_MAT_PROPERTY_MUTATOR_GENERATE_TEXTURE",
                     m_strGenerateTexture_TargetParam="g_tColor", m_strGenerateTexture_InitialContainer="paint",
                     m_vecTexGenInstructions=[
                         copy_keys("composite_inputs"), copy_keys("econ_instance"),
                         dict(m_nMutatorCommandType="COMP_MAT_PROPERTY_MUTATOR_SET_VALUE", m_vecConditions=[separate],
                              m_nSetValue_Value=variable("F_SEPARATE_CHANNEL_INPUTS", "INTEGER1", m_nValueIntX=1)),
                         dict(m_nMutatorCommandType="COMP_MAT_PROPERTY_MUTATOR_COPY_PROPERTY",
                              m_strCopyProperty_InputContainerSrc="target",
                              m_strCopyProperty_InputContainerProperty="g_tMetalness",
                              m_strCopyProperty_TargetProperty="g_tSubstrate")]),
                dict(m_nMutatorCommandType="COMP_MAT_PROPERTY_MUTATOR_COPY_PROPERTY",
                     m_strCopyProperty_InputContainerSrc="paint", m_strCopyProperty_InputContainerProperty="g_flPearlescentScale",
                     m_strCopyProperty_TargetProperty="g_flPearlescentScale")]),
        "kit.vcompmat": procedure(
            m_vecCompMatIncludes=["shared.vcompmat"],
            m_vecCompositeInputContainers=[
                container("LOOSE_VARIABLES", "econ_instance", m_vecLooseVariables=[
                    variable("g_flPatternTexCoordRotation", "FLOAT1", m_bHasFloatBounds=True, m_flValueFloatX=-50.0,
                             m_flValueFloatX_Min=-50.0, m_flValueFloatX_Max=-70.0),
                    variable("g_vPatternTexCoordOffset", "FLOAT2", m_bHasFloatBounds=True, m_flValueFloatX_Min=0.0,
                             m_flValueFloatX_Max=0.0, m_flValueFloatY_Min=0.0, m_flValueFloatY_Max=1.0)]),
                container("SPECIFIC_MATERIAL", "paint", m_strSpecificContainerMaterial="paint.vmat")]),
    }

    def material(name, attributes=(), **values):
        return skins.Material(dict(
            m_materialName=name, m_shaderName="paint.vfx",
            m_intParams=[dict(m_name=key, m_nValue=value) for key, value in values.items() if isinstance(value, int)],
            m_floatParams=[dict(m_name=key, m_flValue=value) for key, value in values.items() if isinstance(value, float)],
            m_textureParams=[dict(m_name=key, m_pValue=value) for key, value in values.items() if isinstance(value, str)],
            m_stringAttributes=[dict(m_name=key, m_value=value) for key, value in attributes]))

    materials = {
        "paint.vmat": material("paint.vmat", F_PAINT_STYLE=4, g_tMasks="default_masks.vtex", g_flPearlescentScale=0.4),
        "inputs.vmat": material("inputs.vmat", F_SEPARATE_CHANNEL_INPUTS=1, g_tMasks="weapon_masks.vtex", g_flUvScale1=0.5),
    }
    weapon = material("weapon.vmat", (("composite_inputs", "inputs.vmat"),), g_tMetalness="weapon_rough.vtex")
    recipe = skins.load_recipe("kit.vcompmat", documents.__getitem__)
    outcome = skins.run_recipe(recipe, weapon, materials.__getitem__, 661, 0.25)
    job = outcome["jobs"]["g_tColor"]
    assert job["material"] == "paint.vmat" and outcome["properties"]["g_flPearlescentScale"] == 0.4
    values = job["values"]
    assert values["g_nRandomSeed"] == 661 and values["g_flWearAmount"] == 0.25 and values["F_PAINT_STYLE"] == 4
    assert values["g_tMasks"] == "weapon_masks.vtex" and values["F_SEPARATE_CHANNEL_INPUTS"] == 1
    assert values["g_tSubstrate"] == "weapon_rough.vtex"
    # The rolls follow the recipe's order: offset x, offset y, then rotation, each inside its own limits.
    expected = skins.UniformRandomStream(661)
    assert values["g_vPatternTexCoordOffset"] == (expected.uniform(0.0, 0.0), expected.uniform(0.0, 1.0))
    assert values["g_flPatternTexCoordRotation"] == expected.uniform(-50.0, -70.0)
    assert skins.run_recipe(recipe, weapon, materials.__getitem__, 662, 0.25)["jobs"]["g_tColor"]["values"][
        "g_flPatternTexCoordRotation"] != values["g_flPatternTexCoordRotation"]
    assert skins.run_recipe(recipe, material("plain.vmat"), materials.__getitem__, 1, 0.0) is None
    assert skins.run_recipe(recipe, material("weapon_sticker_gaps.vmat", (("composite_inputs", "inputs.vmat"),)),
                            materials.__getitem__, 1, 0.0) is None

    # A glove recipe reads which hand a material is from the material itself. The right hand rolls its
    # placement from a second seed the recording does not hold, so it stays unrolled and is reported.
    def worn_on(name, value, **fields):
        return dict(m_nMutatorCondition="COMP_MAT_MUTATOR_CONDITION_INPUT_CONTAINER_VALUE_EQUALS",
                    m_strMutatorConditionContainerName=name, m_strMutatorConditionContainerVarName=name,
                    m_strMutatorConditionContainerVarValue=value, **fields)

    def rolled_from(seed, **fields):
        return dict(m_nMutatorCommandType="COMP_MAT_PROPERTY_MUTATOR_RANDOM_ROLL_INPUT_VARIABLES",
                    m_strRandomRollInputVars_SeedInputVar="econ_instance." + seed,
                    m_vecRandomRollInputVars_InputVarsToRoll=["placed.g_fTurn.x"], **fields)

    documents["glove.vcompmat"] = procedure(
        m_vecCompositeInputContainers=[
            container("SPECIFIC_MATERIAL", "paint", m_strSpecificContainerMaterial="paint.vmat"),
            container("VARIABLE_FROM_TARGET_ATTR", "left", m_strAttrNameForVar="left"),
            container("VARIABLE_FROM_TARGET_ATTR", "second", m_strAttrNameForVar="second"),
            container("LOOSE_VARIABLES", "econ_instance", m_vecLooseVariables=[
                variable("g_nRandomSeed", "INTEGER1", m_nValueIntX=0), variable("g_nRandomSeedAlt", "INTEGER1", m_nValueIntX=0)]),
            container("LOOSE_VARIABLES", "placed", m_vecLooseVariables=[
                variable("g_fTurn", "FLOAT1", m_bHasFloatBounds=True, m_flValueFloatX=0.0, m_flValueFloatX_Min=0.0,
                         m_flValueFloatX_Max=360.0),
                variable("g_fMirrored", "FLOAT1", m_flValueFloatX=7.0), variable("g_fSide", "FLOAT1", m_flValueFloatX=0.0)])],
        m_vecPropertyMutators=[
            rolled_from("g_nRandomSeed", m_vecConditions=[worn_on("second", "1", m_bPassWhenTrue=False)]),
            rolled_from("g_nRandomSeedAlt", m_vecConditions=[worn_on("second", "1")]),
            dict(m_nMutatorCommandType="COMP_MAT_PROPERTY_MUTATOR_COPY_PROPERTY", m_vecConditions=[worn_on("left", "1")],
                 m_strCopyProperty_InputContainerSrc="placed", m_strCopyProperty_InputContainerProperty="g_fMirrored",
                 m_strCopyProperty_TargetProperty="placed.g_fSide"),
            dict(m_nMutatorCommandType="COMP_MAT_PROPERTY_MUTATOR_GENERATE_TEXTURE",
                 m_strGenerateTexture_TargetParam="g_tColor", m_strGenerateTexture_InitialContainer="paint",
                 m_vecTexGenInstructions=[copy_keys("placed")])])
    glove_recipe = skins.load_recipe("glove.vcompmat", documents.__getitem__)
    hand = skins.Material(dict(m_materialName="left.vmat", m_intAttributes=[dict(m_name="left", m_nValue=1)]))
    left = skins.run_recipe(glove_recipe, hand, materials.__getitem__, 9, 0.0)
    assert left["unrolled"] == [] and left["jobs"]["g_tColor"]["values"]["g_fSide"] == 7.0
    assert left["jobs"]["g_tColor"]["values"]["g_fTurn"] == skins.UniformRandomStream(9).uniform(0.0, 360.0)
    other = skins.Material(dict(m_materialName="right.vmat", m_floatAttributes=[dict(m_name="second", m_flValue=1.0)]))
    right = skins.run_recipe(glove_recipe, other, materials.__getitem__, 9, 0.0)
    assert right["unrolled"] == ["g_nRandomSeedAlt"]
    assert right["jobs"]["g_tColor"]["values"]["g_fTurn"] == 0.0 and right["jobs"]["g_tColor"]["values"]["g_fSide"] == 0.0

    # Shader parameters: the declaration that belongs to the variant decides defaults, color space and scale.
    parameters = skins.ShaderParameters(FINISH_PARAMETERS)
    assert parameters.default("g_flPaintRoughness", {"S_PAINT_STYLE": 2}) == (0.2,)
    assert parameters.default("g_flPaintRoughness", {"S_PAINT_STYLE": 6}) == (0.6,)
    assert not parameters.reads_srgb("g_tPattern", {"S_PAINT_STYLE": 1}) and parameters.reads_srgb("g_tPattern", {"S_PAINT_STYLE": 6})
    identity = skins.texcoord_transform(0.0, 1.0, 0.0, 0), skins.texcoord_transform(0.0, 1.0, 0.0, 1)
    assert np.allclose(identity, ((1, 0, 0, 0), (0, 1, 0, 0)), atol=1e-6)
    quarter = skins.texcoord_transform(90.0, 1.0, 0.0, 0), skins.texcoord_transform(90.0, 1.0, 0.0, 1)
    turned = [float(np.dot((0.5, 0.5), row[:2]) + row[3]) % 1.0 for row in quarter]
    assert np.allclose(turned, (0.5, 0.5), atol=1e-5)  # A repeating pattern turns about the middle of the texture.
    shared = dict(g_flPatternTexCoordScale=2.0, g_flUvScale1=0.5, g_flWeaponLength1=9.0)
    by_uv = skins.Uniforms(dict(shared, F_PAINT_STYLE=6), parameters, {"S_PAINT_STYLE": 6})
    by_length = skins.Uniforms(dict(shared, F_PAINT_STYLE=2), parameters, {"S_PAINT_STYLE": 2})
    ignored = skins.Uniforms(dict(shared, F_PAINT_STYLE=2, g_bIgnoreWeaponSizeScale=1), parameters, {"S_PAINT_STYLE": 2})
    assert np.allclose(by_uv.get("g_vPatternTexCoordXform0")[:2], (1.0, 0.0), atol=1e-6)
    assert np.allclose(by_length.get("g_vPatternTexCoordXform0")[:2], (0.5, 0.0), atol=1e-6)
    assert np.allclose(ignored.get("g_vPatternTexCoordXform0")[:2], (2.0, 0.0), atol=1e-6)

    # Texture sampling blends neighbours and wraps or clamps at the edge.
    ramp = np.zeros((1, 2, 4), dtype=np.float32)
    ramp[0, 1] = 1.0
    wrapped, clamped = skins.Texture(ramp, ("wrap", "wrap")), skins.Texture(ramp, ("clamp", "clamp"))
    assert np.allclose(skins.sample(wrapped, [(0.25, 0.5), (0.5, 0.5), (0.0, 0.5)])[:, 0], (0.0, 0.5, 0.5), atol=1e-6)
    assert np.allclose(skins.sample(clamped, [(0.0, 0.5), (1.0, 0.5)])[:, 0], (0.0, 1.0), atol=1e-6)

    # The shader runs for every texel: a branch per texel, a switch on a setting, a sampled sRGB texture.
    requested = []

    def load_pixels(resource):
        requested.append(resource)
        return np.full((2, 2, 4), (0.2, 0.4, 0.6, 1.0), dtype=np.float32)

    settings = dict(F_PAINT_STYLE=6, F_MODE=1, g_vColor0=(1.0, 0.4, 0.0, 1.0), g_flWearAmount=0.25,
                    g_tPattern="pattern.vtex", g_flPatternTexCoordScale=2.0, g_flUvScale1=0.5)
    painted = skins.evaluate_shader(FINISH_VERTEX, FINISH_PIXEL, settings, parameters, load_pixels, size=4, rows=3)
    assert requested == ["pattern.vtex"] and painted.shape == (4, 4, 4) and painted.dtype == np.uint8
    assert (painted[:, :2] == (255, 102, 0, 64)).all() and (painted[:, 2:] == (51, 102, 153, 64)).all()
    plain = skins.evaluate_shader(FINISH_VERTEX, FINISH_PIXEL, dict(settings, F_MODE=0), parameters, load_pixels, size=4)
    assert (plain[..., 3] == 255).all()
    for broken in (FINISH_PIXEL.replace("mix(", "refract("), FINISH_PIXEL.replace("output_0 = _12;", "discard;")):
        try:
            skins.evaluate_shader(FINISH_VERTEX, broken, settings, parameters, load_pixels, size=4)
        except skins.Unsupported:
            pass
        else:
            raise AssertionError("A shader the evaluator can not run was painted anyway")
    try:
        skins.evaluate_shader(FINISH_VERTEX, FINISH_PIXEL, dict(settings, g_tPattern=None), parameters, load_pixels, size=4)
    except skins.Unsupported:
        pass
    else:
        raise AssertionError("A paint without its pattern texture was painted anyway")

    # The glove shader: its pixel stage has its own formulas, a vertex stage that only passes the texture
    # coordinates on, lists, counted loops, blocks left early, point sampling and screen-space derivatives.
    glove_parameters = skins.ShaderParameters(GLOVE_PARAMETERS)
    glove_settings = dict(g_fGain=0.5, g_bFlip=0, g_fTurn=0.0, g_fScale=0.5, g_vOffset=(0.75, 0.0, 0.0, 0.0),
                          g_tMask="mask.vtex")
    assert skins.Uniforms(glove_settings, glove_parameters, {}).get("g_fGain") == 2.0
    assert skins.Uniforms(dict(glove_settings, g_bFlip=1), glove_parameters, {}).get("g_fFlip") == -1
    assert skins.Uniforms(glove_settings, glove_parameters, {}).get("g_nPick") == 0
    assert np.allclose(skins.Uniforms(glove_settings, glove_parameters, {}).get("g_vXform0"), (0.5, 0.0, 0.0, 0.25))
    try:
        skins.Uniforms(glove_settings, glove_parameters, {}).get("g_mTint")
    except skins.Unsupported:
        pass
    else:
        raise AssertionError("A formula the evaluator does not know was given a value")

    def load_mask(resource):
        mask = np.zeros((2, 2, 4), dtype=np.float32)
        mask[:, 1] = 1.0
        return mask

    gloved = skins.evaluate_shader(GLOVE_VERTEX, GLOVE_PIXEL, glove_settings, glove_parameters, load_mask, size=4, rows=3)
    stored = np.rint(skins.linear_to_srgb(np.array([[0.0, 0.5, 0.5], [0.75, 0.5, 0.5]])) * 255)
    assert (np.abs(gloved[:, :2, :3] - stored[0]) <= 1).all() and (np.abs(gloved[:, 2:, :3] - stored[1]) <= 1).all(), gloved
    for broken in (GLOVE_VERTEX.replace("vTextureCoords.xyxy", "vTextureCoords.xyxy * 2.0f"),
                   GLOVE_PIXEL.replace("if (!(_11 < 2))", "if (!(_11 < 2000))")):
        try:
            skins.evaluate_shader(broken if "MainVs" in broken else GLOVE_VERTEX,
                                  GLOVE_PIXEL if "MainVs" in broken else broken, glove_settings, glove_parameters,
                                  load_mask, size=4)
        except (skins.Unsupported, IndexError):
            pass
        else:
            raise AssertionError("A glove shader the evaluator can not run was painted anyway")

    # The stored texture reads back unchanged, top row first.
    bpy.ops.wm.read_factory_settings(use_empty=True)
    marked = painted.copy()
    marked[0, 0] = (10, 20, 30, 255)
    files = {"g_tColor": directory / "finish-color.png", "g_tMetalness": directory / "finish-surface.png", "kit": "test_kit"}
    skins.write_png(files["g_tColor"], marked)
    skins.write_png(files["g_tMetalness"], painted)
    read = skins.read_image_pixels(files["g_tColor"])
    assert np.array_equal(np.rint(read * 255).astype(np.uint8), marked)

    # The painted textures go on a copy, assigned to the one model that carries the finish.
    source = bpy.data.materials.new("pist_glock18")
    source.use_nodes = True
    source["vmat"] = {"Name": "weapon.vmat"}
    shader = next(node for node in source.node_tree.nodes if node.type == 'BSDF_PRINCIPLED')
    color = source.node_tree.nodes.new('ShaderNodeTexImage')
    color.image = bpy.data.images.new("plain color", 2, 2)
    coordinates = source.node_tree.nodes.new('ShaderNodeUVMap')
    tint = source.node_tree.nodes.new('ShaderNodeMix')
    tint.data_type = 'RGBA'
    source.node_tree.links.new(coordinates.outputs['UV'], color.inputs['Vector'])
    source.node_tree.links.new(color.outputs['Color'], tint.inputs['A'])
    source.node_tree.links.new(tint.outputs['Result'], shader.inputs['Base Color'])
    mesh = bpy.data.meshes.new("glock")
    mesh.materials.append(source)

    def weapon_instance(name, finish):
        root = bpy.data.objects.new(name, None)
        part = bpy.data.objects.new(name + " body", mesh)
        part.parent = root
        for obj in (root, part):
            bpy.context.scene.collection.objects.link(obj)
        root["source_role"] = "weapon"
        if finish:
            root["source_finish"] = json.dumps(finish)
        return root, part

    finish = {"item": 4, "paintKit": 9, "seed": 661, "wear": 0.25}
    (skinned, skinned_part), (twin, twin_part), (stock, stock_part), (unknown, unknown_part) = (
        weapon_instance("skinned", finish), weapon_instance("twin", finish), weapon_instance("stock", None),
        weapon_instance("unknown", dict(finish, paintKit=8)))
    bpy.context.view_layer.update()
    baked = []

    def bake(assets, material_name, wanted, size, glove):
        baked.append((material_name, wanted["paintKit"], wanted["seed"], glove))
        if wanted["paintKit"] == 8:
            raise skins.Unsupported("paint kit 8 is not in the installed game")
        return files

    with patch.object(skins, "bake_finish", bake):
        count, notes = skins.apply_finishes([skinned, twin, stock, unknown], None)
    assert count == 2 and baked == [("weapon.vmat", 9, 661, False), ("weapon.vmat", 8, 661, False)]
    assert len(notes) == 1 and "paint kit 8" in notes[0] and "unknown" in notes[0]
    repainted = skinned_part.material_slots[0].material
    assert repainted is not source and repainted is twin_part.material_slots[0].material
    assert skinned_part.material_slots[0].link == 'OBJECT' and mesh.materials[0] is source
    assert stock_part.material_slots[0].material is source and unknown_part.material_slots[0].material is source
    assert color.image.name == "plain color"   # The shared material keeps the plain weapon.
    tree = repainted.node_tree
    new_shader = next(node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED')
    images = {Path(node.image.filepath).name: node for node in tree.nodes if node.type == 'TEX_IMAGE'}
    assert set(images) == {"finish-color.png", "finish-surface.png"}
    surface = images["finish-surface.png"]
    assert surface.image.colorspace_settings.name == 'Non-Color' and surface.image.alpha_mode == 'CHANNEL_PACKED'
    assert surface.inputs['Vector'].links[0].from_node.type == 'UVMAP'
    assert new_shader.inputs['Roughness'].links[0].from_socket.name == 'Red'
    assert new_shader.inputs['Metallic'].links[0].from_socket.name == 'Green'
    assert new_shader.inputs['Roughness'].links[0].from_node.inputs['Color'].links[0].from_node == surface
    assert repainted["mvm_finish"] == "test_kit seed 661"

    # An unexpected error costs that one finish or item, and the note says which error it was.
    (broken, broken_part), (fine, fine_part) = (
        weapon_instance("broken", dict(finish, paintKit=7)), weapon_instance("fine", finish))
    bpy.context.view_layer.update()

    def odd_bake(assets, material_name, wanted, size, glove):
        if wanted["paintKit"] == 7:
            raise KeyError("m_vecLooseVariables")
        return files

    with patch.object(skins, "bake_finish", odd_bake):
        count, notes = skins.apply_finishes([broken, fine], None)
    assert count == 1 and broken_part.material_slots[0].material is source
    assert len(notes) == 1 and "broken" in notes[0] and "KeyError: 'm_vecLooseVariables'" in notes[0], notes

    class Game:
        def items_game(self):
            raise StopIteration("no sticker kits")

    broken["source_stickers"] = json.dumps([{"id": 1}])
    broken["source_item_part"] = json.dumps(["unknownModule", 1])
    fine["source_item_part"] = json.dumps(["statTrak", 5])
    with patch.object(recorded_items, "show_stattrak") as counter:
        changed, notes = recorded_items.apply_items([broken, fine], Game())
    assert changed == 1 and counter.call_count == 1
    assert len(notes) == 2 and all("broken" in note for note in notes), notes
    assert "StopIteration" in notes[0] and "KeyError" in notes[1], notes


def check_prepared_map_skins(directory, source):
    """A prepared map has no VPK, so skins depend only on the game paths that were passed."""
    import blender_take_skins as skins
    bpy.ops.wm.open_mainfile(filepath=str(source))
    bpy.data.objects["first"]["source_finish"] = json.dumps({"paintKit": 9})
    skinned = directory / "skinned.blend"
    bpy.ops.wm.save_as_mainfile(filepath=str(skinned), copy=True)
    # A journal left by an earlier check would send the stand-in converter after particle assets.
    (directory / "smoke-journal.json").unlink(missing_ok=True)
    gameinfo = directory / "gameinfo.gi"
    gameinfo.touch()
    common = ["--take", str(directory), "--in-tick", "10", "--out-tick", "12", "--map", str(skinned),
              "--full-map", "--vrf", sys.executable, "--cache", str(directory)]
    with patch.object(skins, "GameAssets"), patch.object(skins, "apply_finishes", return_value=(1, [])) as painted:
        blender_take.main([*common, "--gameinfo", str(gameinfo), "--output", str(directory / "painted.blend")])
        assert painted.call_count == 1
        log = io.StringIO()
        with redirect_stdout(log):
            blender_take.main([*common, "--output", str(directory / "unpainted.blend")])
        assert painted.call_count == 1
    assert "were left out: --gameinfo not found" in log.getvalue(), log.getvalue()


def check_malformed_smoke_journal(directory, source):
    journal = directory / "smoke-journal.json"
    journal.write_text('{"version": 1}', encoding="utf-8")
    log = io.StringIO()
    with redirect_stdout(log):
        blender_take.main(["--take", str(directory), "--in-tick", "10", "--out-tick", "12", "--map", str(source),
                           "--full-map", "--output", str(directory / "bad-smoke.blend")])
    journal.unlink()
    assert "editable smoke unavailable" in log.getvalue(), log.getvalue()


def check_camera_keys():
    """Bulk camera curves hold what a keyframe_insert on every frame would."""
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    frames = []
    for i in range(20):
        frame = blender_take.camera_frame(i, (i, 0, 0, 0, i * 40, 0, 90 - i), 16 / 9)
        frame.shift_x = i / 100
        frames.append(frame)
    blender_take.add_camera(scene, frames, {"width": 1920, "height": 1080, "outputFps": 30}, 45)
    camera = scene.camera
    assert camera.animation_data.action == camera.data.animation_data.action
    for owner, count in ((camera, 7), (camera.data, 3)):
        animation = owner.animation_data
        curves = animation.action.layers[0].strips[0].channelbag(animation.action_slot).fcurves
        assert len(curves) == count
        for curve in curves:
            keys = curve.keyframe_points
            assert [key.co.x for key in keys] == list(range(1, 21))
            assert {(key.interpolation, key.handle_left_type, key.handle_right_type) for key in keys} \
                == {('LINEAR', 'AUTO_CLAMPED', 'AUTO_CLAMPED')}
    for i, frame in enumerate(frames, 1):
        scene.frame_set(i)
        assert (camera.location - frame.position).length < 1e-6
        assert camera.matrix_world.to_3x3().col[2].dot(frame.rotation.col[2]) > .99999
        assert math.isclose(camera.data.lens, 36 / (2 * frame.horizontal_slope), rel_tol=1e-6)
        assert math.isclose(camera.data.shift_x, frame.shift_x, abs_tol=1e-6)


def check_blender_version():
    blender_take.require_blender((5, 0, 0), "5.0.0")
    try:
        blender_take.require_blender((4, 5, 3), "4.5.3 LTS")
    except SystemExit as error:
        assert "5.0 or newer" in str(error) and "4.5.3 LTS" in str(error)
    else:
        raise AssertionError("An old Blender was accepted")


def check_cloth_shading():
    from blender_take_characters import restore_cloth_shading

    bpy.ops.wm.read_factory_settings(use_empty=True)

    def character(name, cloth=1, shader_name="csgo_character.vfx"):
        material = bpy.data.materials.new(name)
        material.use_nodes = True
        material["vmat"] = {"ShaderName": shader_name, "IntParams": {"F_CLOTH_SHADING": cloth},
                            "FloatParams": {"g_flSheenScale": 0.5},
                            "VectorParams": {"g_flSheenTintColor": [1.0, 0.5, 0.25, 0.0]},
                            "TextureParams": {"g_tMetalness": "characters/test/legs_metal.vtex"}}
        return material

    cloth, plain, prop = character("legs"), character("visor", cloth=0), character("crate", shader_name="csgo_complex.vfx")
    shader = next(node for node in cloth.node_tree.nodes if node.type == 'BSDF_PRINCIPLED')
    color = cloth.node_tree.nodes.new('ShaderNodeTexImage')
    coordinates = cloth.node_tree.nodes.new('ShaderNodeUVMap')
    cloth.node_tree.links.new(coordinates.outputs['UV'], color.inputs['Vector'])
    cloth.node_tree.links.new(color.outputs['Color'], shader.inputs['Base Color'])
    shader.inputs['Roughness'].default_value = 0.7
    requested = []

    def load(resource):
        requested.append(resource)
        return bpy.data.images.new("mask", 2, 2)

    assert restore_cloth_shading(bpy.data.materials, load) == 1 and requested == ["characters/test/legs_metal.vtex"]
    assert "mvm_cloth" in cloth and "mvm_cloth" not in plain and "mvm_cloth" not in prop
    mask = next(node for node in cloth.node_tree.nodes if node.type == 'TEX_IMAGE' and node != color)
    assert mask.image.colorspace_settings.name == 'Non-Color' and mask.image.alpha_mode == 'CHANNEL_PACKED'
    assert mask.inputs['Vector'].links[0].from_node == coordinates  # The mask follows the color's UVs.
    # Gloss is 0.5 * (1 - cloth), sheen weight is cloth = blue * (1 - green).
    gloss = shader.inputs['Specular IOR Level'].links[0].from_node
    assert gloss.operation == 'MULTIPLY' and gloss.inputs[1].default_value == 0.5
    weight = shader.inputs['Sheen Weight'].links[0].from_node
    assert weight.operation == 'MULTIPLY' and gloss.inputs[0].links[0].from_node.inputs[1].links[0].from_node == weight
    channels = weight.inputs[0].links[0].from_node
    assert weight.inputs[0].links[0].from_socket.name == 'Blue' and channels.inputs['Color'].links[0].from_node == mask
    without_metal = weight.inputs[1].links[0].from_node
    assert without_metal.operation == 'SUBTRACT' and without_metal.inputs[1].links[0].from_socket.name == 'Green'
    assert abs(shader.inputs['Sheen Roughness'].default_value - 0.7) < 1e-6
    # The sheen color is min(1, tint * scale * sqrt(albedo)).
    limit = shader.inputs['Sheen Tint'].links[0].from_node
    tint = limit.inputs[0].links[0].from_node
    root = tint.inputs[0].links[0].from_node
    assert limit.operation == 'MINIMUM' and tint.operation == 'MULTIPLY' and root.operation == 'POWER'
    assert np.allclose(tint.inputs[1].default_value, (0.5, 0.25, 0.125)) and root.inputs[0].links[0].from_node == color
    assert np.allclose(root.inputs[1].default_value, 0.5)
    assert restore_cloth_shading(bpy.data.materials, load) == 0  # Already rebuilt.


def check_light_probes():
    import blender_take_lightprobes as probes

    bpy.ops.wm.read_factory_settings(use_empty=True)

    def volume(origin, level, atlas_z):
        values = {"lightprobetexture": 'resource_name:"maps/test/lightmaps/probes.vtex"', "box_mins": "[ -100.0, -100.0, 0.0 ]",
                  "box_maxs": "[ 100.0, 100.0, 200.0 ]", "light_probe_size_x": "2", "light_probe_size_y": "2",
                  "light_probe_size_z": "2", "light_probe_atlas_x": "0", "light_probe_atlas_y": "0",
                  "light_probe_atlas_z": str(atlas_z), "indoor_outdoor_level": str(level)}
        return {"kind": "env_combined_light_probe_volume", "origin": origin, "angles": [0, 0, 0],
                "properties": {name: {"value": value} for name, value in values.items()}}

    metadata = {"environment": [volume([0, 0, 0], 0, 0), volume([1000, 0, 0], 0, 2), {"kind": "env_cs_place"}]}
    volumes = probes.authored_volumes(metadata)
    assert len(volumes) == 2 and volumes[0].texture == "maps/test/lightmaps/probes.vtex"
    assert probes.choose_volume(volumes, (10, 0, 50)) is volumes[0]
    assert probes.choose_volume(volumes, (700, 0, 50)) is volumes[1]  # Outside both: the nearest.
    indoor = probes.ProbeVolume(volume([0, 0, 0], 1, 0))
    assert probes.choose_volume([volumes[0], indoor], (10, 0, 50)) is indoor

    # Four probe layers per face. Face f of layer z holds f + 1 in red and z in green; blue rises with x.
    pixels = np.zeros((24, 2, 2, 3), np.float16)
    for face in range(6):
        for layer in range(4):
            pixels[face * 4 + layer, :, :, 0] = face + 1
            pixels[face * 4 + layer, :, :, 1] = layer
            pixels[face * 4 + layer, :, 1, 2] = 1
    texture = probes.ProbeTexture(pixels)
    sampler = probes.ProbeSampler(volumes, {volumes[0].texture: texture})
    faces = sampler.cube((0, 0, 100))  # The middle of the first volume, between its two layers.
    assert np.allclose(faces[:, 0], range(1, 7)) and np.allclose(faces[:, 1], 0.5), faces
    assert np.allclose(faces[:, 2], 0.5), faces
    assert np.allclose(sampler.cube((99, 0, 199))[:, 1:], (1, 1)), sampler.cube((99, 0, 199))
    assert np.allclose(sampler.cube((1000, 0, 1))[:, 1], 2)  # The second volume starts two layers in.
    assert np.allclose(sampler.cube((5000, 0, -50))[:, 1:], (2, 1))  # Clamped to its nearest probe.
    assert np.allclose(probes.ambient(faces, (0, 0, 1)), faces[2])
    assert np.allclose(probes.ambient(faces, (-1, 0, 0)), faces[3])
    assert np.allclose(probes.ambient(faces, (0.6, -0.8, 0)), 0.36 * faces[0] + 0.64 * faces[4])

    scene = bpy.context.scene
    mesh = bpy.data.meshes.new("leaf")
    mesh.from_pydata([(0, 0, 0), (1, 0, 0), (0, 1, 0)], [], [(0, 1, 2)])
    material = bpy.data.materials.new("leaf")
    material.use_nodes = True
    shader = next(node for node in material.node_tree.nodes if node.type == 'BSDF_PRINCIPLED')
    shader.inputs['Base Color'].default_value = (0.2, 0.4, 0.6, 1)
    image = bpy.data.images.new("atlas", 4, 4)
    blender_take_lightmaps.apply_irradiance(material, blender_take_lightmaps.ground_irradiance_group(image, 'OBJECT'))
    mesh.materials.append(material)
    prop = bpy.data.objects.new("prop", mesh)
    shared = bpy.data.objects.new("shares the material", mesh)
    for obj in (prop, shared):
        scene.collection.objects.link(obj)
    # The triangle's box is centred on Blender (2.54, 0, 2.54) m, which is Source (0, 100, 100).
    prop.location = (2.54 - 0.5, -0.5, 2.54)
    to_source = blender_take.SOURCE_TO_BLENDER.transposed() * (1 / blender_take.SOURCE_UNIT)
    lit = probes.light_from_probes(scene, sampler, [prop], [], [], (), lambda place: tuple(to_source @ place))
    assert lit == 2, lit  # The prop, and the object that would otherwise read an empty cube.
    assert np.allclose(prop[probes.PROBE_FACES[4]], (5, 0.5, 0.5), atol=0.01), list(prop[probes.PROBE_FACES[4]])
    assert probes.PROBE_FACES[0] in shared
    node = next(n for n in material.node_tree.nodes if n.type == 'GROUP')
    assert node.node_tree.name == probes.PROBE_GROUP
    assert shader.inputs['Emission Color'].links[0].from_socket == node.outputs['Irradiance']
    assert tuple(node.inputs['Diffuse colour'].default_value)[:3] == tuple(shader.inputs['Base Color'].default_value)[:3]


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
    assert parsed == {"curve": curve, "lut": table, "size": size, "bloom": None, "vignette": False}
    glow_text = text + ("m_bHasBloomParams = true\nm_bloomParams = \n\t{\n\t\tm_flBloomStrength = 0.0\n"
                        "\t\tm_flScreenBloomStrength = 0.5\n\t\tm_flBlurBloomStrength = 0.0\n"
                        "\t\tm_flBloomThreshold = 0.1\n\t\tm_flBloomThresholdWidth = 0.2\n"
                        "\t\tm_flBlurWeight = \n\t\t[\n\t\t\t0.5, 0.25, 0.25, 0.0,\n\t\t\t0.0,\n\t\t]\n\t}\n"
                        "m_bHasVignetteParams = true\nm_flVignetteStrength = -0.4\n")
    glowing = blender_take_postprocess.parse_post_process(glow_text)
    assert glowing["vignette"] and glowing["bloom"] == {
        "add": 0.0, "screen": 0.5, "blur": 0.0, "threshold": 0.1, "width": 0.2, "weights": [0.5, 0.25, 0.25, 0.0, 0.0]}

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

    def displayed(value):
        linear = curved(min(value * 2.8, 16)) / curved(16)
        return linear * 12.92 if linear <= 0.0031308 else 1.055 * linear ** (1 / 2.4) - 0.055

    for value, shown in zip(color, image.pixels[:3]):
        assert abs(shown - displayed(value)) < 0.01, (value, shown, displayed(value))

    # A flat frame blurs to itself, so its glow is the thresholded color screened back over it.
    bpy.data.node_groups.remove(scene.compositing_node_group)
    assert blender_take_postprocess.add_post_processing(
        scene, {**glowing, "resource": "lighting/map.vpost", "exposure": (1.0, 1.0)}, "glow") == 1
    scene.render.filepath = str(directory / "post-glow.png")
    bpy.ops.render.render(write_still=True)
    image = bpy.data.images.load(scene.render.filepath)
    image.colorspace_settings.name = 'Non-Color'
    centre = 4 * (9 * 32 + 16)
    weight = min(max((0.3 * color[0] + 0.59 * color[1] + 0.11 * color[2]) / 0.2 - 0.5, 0), 1)
    for value, shown in zip(color, image.pixels[centre:centre + 3]):
        glow = value * weight * 0.5
        blend = min(glow / (glow + 0.187) * 1.035, 1)
        expected = displayed(value) + blend - displayed(value) * blend
        assert abs(shown - expected) < 0.012, (value, shown, expected)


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
    roles = ("player", "weapon", "droppedWeapon", "projectile", "plantedBomb", "viewWeapon", "viewArms", "viewAttachment", "povPlayer", "povGloves", "povWeapon")
    entities = [{"role": role, "handle": index, "asset": 1, "label": "Player one" if role == "player" else "",
                 "world": [0, 0, 0, 0, 0, 0, 1, 1], "bones": []}
                for index, role in enumerate(roles, 1)]
    rows = [{"entities": entities, "events": [{"kind": "bullet_impact", "position": [0, 0, 0]}]}]
    first_person = blender_take.import_animation(scene, frames, manifest, rows, {1: asset},
                                                 {(blender_take.model_resource(asset["model"]), 1): [template]}, 30)
    blender_take.add_event_cues(scene, rows, first_person)
    groups = scene.collection.children
    assert "Player one" in groups["Players"].objects
    body = groups["Players"].children["POV body and equipment"]
    assert body.hide_viewport and body.hide_render and len(body.objects) >= 3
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
    # The game's transmissive textures have an empty alpha, which must not black out the color.
    assert back.alpha_mode == 'CHANNEL_PACKED'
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


    # Cycles cannot read EEVEE's Shader to RGB. Render the same floor under
    # a movable plume and verify both the shadow and the capture switch.
    from blender_take_smoke import light_smoke
    controls = bpy.data.objects.new("Native capture controls", None)
    scene.collection.objects.link(controls)
    controls["Captured effects"] = False
    player["mvm_smoke_geometry"] = "Test shell"
    player.scale = (4, 4, 4)
    player.location.z = 5
    assert light_smoke(scene) and not light_smoke(scene)
    assert scene.render.engine == 'CYCLES' and scene.cycles.diffuse_bounces == 0
    scene.cycles.samples = 2
    scene.cycles.use_denoising = False
    for capture in (False, True):
        controls["Captured effects"] = capture
        controls.update_tag()
        scene.frame_set(1)
        scene.render.filepath = str(directory / f"plume-{capture}.exr")
        bpy.ops.render.render(write_still=True)
        rendered = bpy.data.images.load(scene.render.filepath)
        rendered.pixels.foreach_get(pixels.ravel())
        shade, lit = pixels[25, 15, 0], pixels[45, 25, 0]
        assert lit > 1.5, lit
        assert abs(shade - (lit if capture else 0)) < .1, (capture, shade, lit)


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


def check_visible_area():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    mesh = bpy.data.meshes.new("Wall")
    mesh.from_pydata([(-20, 0, -20), (20, 0, -20), (20, 0, 20), (-20, 0, 20)], [], [(0, 1, 2, 3)])
    wall = bpy.data.objects.new("n0_lr0_agg_merge_wall", mesh)
    scene.collection.objects.link(wall)
    wall.location.y = -5
    bpy.context.view_layer.update()
    frames = [blender_take.camera_frame(0, (0, 0, 0, 0, 0, 0, 90), 1.5)]
    assert blender_take.shot_surfaces([], frames, 90, 4) is None
    near = blender_take.shot_surfaces([wall], frames, 90, 4)
    assert near and near(blender_take.Bounds(Vector((-1, -6, -1)), Vector((1, -5, 1))))
    assert not near(blender_take.Bounds(Vector((-1, -30, -1)), Vector((1, -29, 1))))


def check_crop_every_frame():
    """A mesh only one barely different frame sees is kept: no frame may be left out of the crop."""
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    bpy.ops.mesh.primitive_cube_add(size=1)
    data = bpy.context.object.data
    bpy.data.objects.remove(bpy.context.object)
    frames = [blender_take.camera_frame(i, (0, 0, 0, 0, yaw, 0, 90), 1.5) for i, yaw in enumerate((0, 2, 0))]
    # 300 m out, 1.5 degrees past the left edge of the unturned view: only the middle frame reaches it.
    edge = math.atan(frames[0].horizontal_slope)
    for name, angle in (("centre", 0), ("glimpsed", edge + math.radians(1.5)), ("outside", edge + math.radians(5))):
        obj = bpy.data.objects.new(name, data)
        scene.collection.objects.link(obj)
        obj.location = (math.sin(angle) * 300, -math.cos(angle) * 300, 0)
    bpy.context.view_layer.update()
    depsgraph = bpy.context.evaluated_depsgraph_get()
    regions = [blender_take.CameraRegion.from_frame(frame, 400, 8) for frame in frames]
    seen = {obj.name for obj in scene.objects
            if any(region.intersects(blender_take.mesh_bounds(obj, depsgraph)) for region in regions)}
    assert seen == {"centre", "glimpsed"}, seen
    blender_take.crop_map(scene, frames, [], [], False, 400, 8)
    assert meshes() == seen, meshes()


def check_take_preview():
    from blender_take_preview import activate_colors, limit_render_size, prepare_eevee, tune_viewport
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    foreground = bpy.data.scenes.new("First-person models")
    for item in (scene, foreground):
        item.render.resolution_x, item.render.resolution_y = 3840, 2160
        item.render.resolution_percentage = 100
        item.render.use_persistent_data = True
        samples = item.cycles.samples
        tune_viewport(item)
        assert item.cycles.samples == samples and item.cycles.preview_samples == 8
        assert item.cycles.device == 'GPU' and item.render.resolution_percentage == 100
        assert item.eevee.taa_samples == 1
    limit_render_size(bpy.data.scenes)
    assert all(sc.render.resolution_percentage == 25 and not sc.render.use_persistent_data
               for sc in (scene, foreground))
    scene.render.resolution_percentage = 10
    foreground.render.resolution_y = 4320
    limit_render_size(bpy.data.scenes)
    assert scene.render.resolution_percentage == 10 and foreground.render.resolution_percentage == 12
    material = bpy.data.materials.new("Workbench preview")
    material.use_nodes = True
    tree = material.node_tree
    shader = next(node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED')
    tex = tree.nodes.new("ShaderNodeTexImage")
    tex.image = bpy.data.images.new("Albedo", 2, 2)
    tree.links.new(tex.outputs["Color"], shader.inputs["Base Color"])
    normal = tree.nodes.new("ShaderNodeTexImage")
    normal.image = bpy.data.images.new("Normal", 2, 2, is_data=True)
    tree.nodes.active = normal
    links = len(tree.links)
    activate_colors()
    assert tree.nodes.active == tex and len(tree.links) == links
    volume = bpy.data.objects.new("Smoke test", bpy.data.meshes.new("Box"))
    scene.collection.objects.link(volume)
    volume["mvm_smoke_geometry"] = "Recorded smoke shell"
    volume.data.materials.append(material)
    density = tree.nodes.new("ShaderNodeTexImage")
    density.image = bpy.data.images.new("Smoke density 1", 4, 4, is_data=True)
    sprite = bpy.data.materials.new("Fire test")
    sprite["mvm_vpcf"] = "flame"
    scene["mvm_vpcf_sprites"] = 1
    prepare_eevee(scene)
    assert density.interpolation == 'Closest' and tex.interpolation == 'Linear'
    assert sprite.surface_render_method == 'BLENDED' and sprite.use_transparency_overlap
    assert scene.eevee.volumetric_samples >= 128
    assert all(sc.render.engine == 'BLENDER_EEVEE' for sc in (scene, foreground))


def check_preview_and_breaks(directory):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.camera = bpy.data.objects.new("Camera", bpy.data.cameras.new("Camera"))
    scene.collection.objects.link(scene.camera)
    fg = bpy.data.scenes.new("Foreground")
    collection = blender_take.take_collection(fg.collection, "Viewmodel")
    mesh = bpy.data.meshes.new("Preview triangle")
    mesh.from_pydata([(0, 0, -1), (1, 0, -1), (0, 1, -1)], [], [(0, 1, 2)])
    obj = bpy.data.objects.new("Foreground mesh", mesh)
    collection.objects.link(obj)
    frames = [blender_take.camera_frame(i, (0, 0, 0, 0, 0, 0, 90), 1.5) for i in range(3)]
    views = [blender_take.camera_frame(i, (1, 2, 3, 0, 20*i, 0, 70), 1.5) for i in range(3)]
    views[1].shift_x, views[1].shift_y = .08, -.02
    preview = blender_take.add_viewmodel_preview(scene, fg, frames, views)
    assert preview.hide_render and not preview.hide_viewport and preview.instance_collection == collection
    for i, view in enumerate(views):
        scene.frame_set(i+1)
        axis = Vector((2*view.horizontal_slope*view.shift_x, 2*view.horizontal_slope*view.shift_y, -1))
        projected = preview.matrix_world @ (view.position + view.rotation @ axis)
        assert (projected - Vector((0, 0, -.25))).length < .0001, projected
    assert any(dup.is_instance and dup.object.original == obj for dup in bpy.context.evaluated_depsgraph_get().object_instances)
    # Only one of two windows with the same model breaks. The engine leaves
    # the intact entity in the list on the event tick.
    panels = []
    for x in (0, 3):
        panel = bpy.data.objects.new("window.window_mesh", mesh)
        panel.location.x = x
        scene.collection.objects.link(panel)
        panels.append(panel)
    ent = dict(role="breakable", handle=450, entityIndex=9, asset=1, world=[0, 0, 0, 0, 0, 0, 1, 1])
    rows = [dict(entities=[ent]), dict(entities=[ent], events=[dict(kind="break_prop", entindex=9)]),
            dict(entities=[]), dict(entities=[ent])]
    assert blender_take.animate_breakables(scene, rows, {1: {"model": "props/window.vmdl"}}) == 1
    for i in (1, 2, 3, 4, 1):
        scene.frame_set(i)
        assert panels[0].hide_render == panels[0].hide_viewport == (i >= 2)
        assert not panels[1].hide_render

    # Some brush models are available only in server snapshots. Verify that
    # an unnamed brush stays hidden after destruction and reappears on seek.
    maps = blender_take.take_collection(scene.collection, "Map")
    brush = bpy.data.objects.new("unnamed.hammer_mesh_0", mesh)
    maps.objects.link(brush)
    pos = [120, 80, 3]
    brush.location = blender_take.source_position(pos)
    journal = directory / "breakables.json"
    journal.write_text(json.dumps({"breakables": {"10-4": {"class": "CBreakable", "changes": [
        {"tick": 10, "hidden": False, "position": pos}, {"tick": 12, "hidden": True, "position": pos}]}}}))
    samples = [blender_take.camera_frame(i, (0, 0, 0, 0, 0, 0, 90), 1.5) for i in range(10, 14)]
    assert blender_take.apply_breakable_journal(scene, journal, samples) == 1
    for frame in [2, 3, 4, 1]:
        scene.frame_set(frame)
        assert brush.hide_render == brush.hide_viewport == (frame >= 3)


def check_shared_lighting():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    lm = blender_take_lightmaps
    image = bpy.data.images.new("Light atlas", 4, 4)
    mat = bpy.data.materials.new("Panel")
    mat.use_nodes = True
    shader = next(node for node in mat.node_tree.nodes if node.type == 'BSDF_PRINCIPLED')
    rgb = mat.node_tree.nodes.new("ShaderNodeRGB")
    mat.node_tree.links.new(rgb.outputs[0], shader.inputs["Base Color"])
    lm.apply_irradiance(mat, lm.lightmap_material_group(image))
    mesh = bpy.data.meshes.new("Panel")
    mesh.materials.append(mat)
    prop = bpy.data.objects.new("Uncharted prop", mesh)
    shared = bpy.data.objects.new("Other panel", mesh)
    prop[lm.GROUND_LIGHT] = (0.1, 0.5, 1)
    ground = lm.ground_irradiance_group(image, "OBJECT")
    assert lm.separate_prop_lighting([prop, shared], ground) == 1
    assert shared.material_slots[0].material == mat
    nodes = prop.material_slots[0].material.node_tree.nodes
    node = next(n for n in nodes if n.type == "GROUP")
    assert node.node_tree == ground and node.inputs["Diffuse colour"].is_linked
    assert node.outputs["Irradiance"].is_linked
    assert lm.separate_prop_lighting([prop, shared], ground) == 0
    sky = blender_take.take_collection(scene.collection, "3D skybox")
    cards = []
    for name in ("clouds_001", "dust_002_skybox", "sun_glow_001", "sun_disc_glow_001", "tower"):
        material = bpy.data.materials.new(name)
        material["vmat"] = {"Name": "materials/" + name + ".vmat", "ShaderName": "csgo_effects.vfx"}
        card = bpy.data.objects.new(name, bpy.data.meshes.new(name))
        card.data.materials.append(material)
        sky.objects.link(card)
        cards.append(card)
    assert blender_take.hide_opaque_sky_cards(scene) == 0
    scene["mvm_sky_file"] = "sky.exr"
    bpy.context.view_layer.update()
    assert blender_take.hide_opaque_sky_cards(scene) == 4
    assert all(card.hide_render and not card.visible_shadow for card in cards[:-1])
    assert not cards[-1].hide_render and cards[-1].visible_shadow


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
        blender_take.main(["--take", str(directory), "--in-tick", "10", "--out-tick", "12", "--map", str(gltf),
                           "--output", str(directory / "full.blend"), "--full-map", "--pack-textures"])
        assert len(meshes()) == 11
        textures = [image for image in bpy.data.images if image.source == 'FILE' and image.users]
        assert len(textures) == 2 and all(image.packed_file for image in textures)
        standalone = directory / "standalone.blend"
        blender_take.main(["--map", str(gltf), "--output", str(standalone), "--pack-textures"])
        bpy.ops.wm.open_mainfile(filepath=str(standalone), use_scripts=False)
        assert len(meshes()) == 11 and bpy.context.scene.camera is None
        assert "mvm_demo_in_tick" not in bpy.context.scene
        assert "Map" in bpy.context.scene.collection.children
        textures = [image for image in bpy.data.images if image.source == 'FILE' and image.users]
        assert len(textures) == 2 and all(image.packed_file for image in textures)
        # Exercise the installed-map path with a local glTF in place of game data.
        package = directory / "de_fixture.vpk"
        package.touch()
        with patch.object(blender_take, "convert_map", return_value=gltf), \
                patch.object(blender_take, "add_map_clutter", return_value=(0, 0)) as clutter, \
                patch.object(blender_take, "read_take", side_effect=AssertionError("map requested a demo")):
            blender_take.main(["--map", str(package), "--vrf", sys.executable, "--cache", str(directory),
                               "--output", str(directory / "map-only.blend"), "--pack-textures"])
            assert clutter.call_args.args[-2] is True
            assert bpy.context.scene["mvm_map_asset"] == package.name
            assert len(meshes()) == 11 and not bpy.context.scene.camera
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
        check_map_audio_rate(directory)
        check_smoke_journal(directory)
        check_fire_journal(directory)
        check_particles(directory)
        check_cached_texture_validation(directory)
        check_take_image_reuse(directory)
        check_texture_limit(directory)
        check_view_textures(directory)
        check_map_fog(directory)
        check_irradiance_albedo()
        check_post_processing(directory)
        check_stationary_lights(directory)
        check_light_probes()
        check_cloth_shading()
        check_weapon_finishes(directory)
        check_prepared_map_skins(directory, source)
        check_malformed_smoke_journal(directory, source)
        check_camera_keys()
        check_blender_version()
        check_reference_material()
        check_model_tint()
        check_organization()
        check_source_transmission()
        check_back_light(directory)
        check_foliage_coverage(directory)
        check_replay_shadows(directory)
        check_map_clutter()
        check_visible_area()
        check_crop_every_frame()
        check_take_preview()
        check_preview_and_breaks(directory)
        check_shared_lighting()
        check_baked_sky_backdrop()
        check_authored_reflections()
        check_map_batching()
        check_cached_model(gltf)


run()
print("Blender take tests passed.")
