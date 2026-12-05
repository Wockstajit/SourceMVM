"""Create a Blender scene from a SourceMVM render take and a map asset."""

import argparse
import csv
from dataclasses import dataclass
import hashlib
import json
import math
from pathlib import Path
import re
import struct
import subprocess
import sys
from tempfile import NamedTemporaryFile, TemporaryDirectory
from urllib.parse import unquote, urlsplit

import bpy
from mathutils import Matrix, Quaternion, Vector


SOURCE_UNIT = 0.0254
SOURCE_TO_BLENDER = Matrix(((0, 1, 0), (-1, 0, 0), (0, 0, 1)))
CAMERA_TO_SOURCE = Matrix(((0, 0, -1), (-1, 0, 0), (0, 1, 0)))
FRAME_COLUMNS = ("camera_x", "camera_y", "camera_z", "pitch", "yaw", "roll", "fov")
MODEL_RESOURCE = re.compile(r"[a-z0-9_][\w./-]+\.vmdl(?:_c)?", re.ASCII)
MAP_MESH_CHUNK = re.compile(r"n\d+_lr\d+_c\d+_s_(.+)")
MAP_GEOMETRY_AGGREGATE = re.compile(r"(n\d+_lr\d+)_agg_merge_")


@dataclass
class Bounds:
    low: Vector
    high: Vector

    @classmethod
    def enclosing(cls, points):
        points = tuple(points)
        return cls(Vector(min(p[i] for p in points) for i in range(3)),
                   Vector(max(p[i] for p in points) for i in range(3)))

    def intersects(self, other):
        return all(self.low[i] <= other.high[i] and other.low[i] <= self.high[i] for i in range(3))


@dataclass
class CameraFrame:
    tick: int
    position: Vector
    rotation: Matrix
    horizontal_slope: float
    vertical_slope: float
    index: int = 0
    shift_x: float = 0.0
    shift_y: float = 0.0


@dataclass
class CameraRegion:
    bounds: Bounds
    origin: Vector
    planes: tuple

    @classmethod
    def from_frame(cls, frame, distance, padding):
        right, up, back = frame.rotation.col
        forward = -back
        slopes = (frame.horizontal_slope, frame.vertical_slope)
        corners = [frame.position]
        for x in (-1, 1):
            for y in (-1, 1):
                ray = forward + right * (x * slopes[0]) + up * (y * slopes[1])
                corners.append(frame.position + ray * distance)
        bounds = Bounds.enclosing(corners)
        margin = Vector((padding,) * 3)
        bounds.low -= margin
        bounds.high += margin

        # Retain any mesh whose bounds might intersect the padded view volume.
        # Normals point outwards and limits are relative to the camera origin.
        sides = [axis * sign - forward * slope
                 for axis, slope in zip((right, up), slopes) for sign in (-1, 1)]
        planes = [(normal.normalized(), padding) for normal in sides]
        planes.extend(((-forward, padding), (forward, distance + padding)))
        return cls(bounds, frame.position, tuple(planes))

    def intersects(self, bounds):
        if not self.bounds.intersects(bounds):
            return False
        for normal, limit in self.planes:
            nearest = sum(normal[i] * ((bounds.low[i] if normal[i] >= 0 else bounds.high[i])
                                       - self.origin[i]) for i in range(3))
            if nearest > limit + 1e-5:
                return False
        return True


def source_position(coordinates):
    if len(coordinates) != 3 or not all(math.isfinite(value) for value in coordinates):
        raise ValueError("A Source position must contain three finite coordinates.")
    return (SOURCE_TO_BLENDER @ Vector(coordinates)) * SOURCE_UNIT


def camera_frame(tick, values, aspect):
    x, y, z, pitch, yaw, roll, fov = values
    if not all(math.isfinite(value) for value in values) or not 0 < fov < 180:
        raise ValueError(f"Invalid camera sample at demo tick {tick}.")
    pitch, yaw, roll = map(math.radians, (pitch, yaw, roll))
    rotation = (Matrix.Rotation(yaw, 3, 'Z') @ Matrix.Rotation(pitch, 3, 'Y')
                @ Matrix.Rotation(roll, 3, 'X'))
    rotation = SOURCE_TO_BLENDER @ rotation @ CAMERA_TO_SOURCE
    vertical_slope = math.tan(math.radians(fov) * 0.5) * 0.75
    return CameraFrame(tick, source_position((x, y, z)), rotation,
                       vertical_slope * aspect, vertical_slope)


def rendered_viewmodel_camera(camera, row, aspect):
    """Unproject the renderer's viewmodel viewport into a Blender camera."""
    if "viewProjectionToWorld" not in row:
        vertical = math.tan(math.radians(row["viewFov"]) * 0.5) * 0.75 if "viewFov" in row else camera.vertical_slope
        return CameraFrame(camera.tick, camera.position, camera.rotation, vertical * aspect, vertical, camera.index)

    values = row["viewProjectionToWorld"]
    if len(values) != 16 or not all(math.isfinite(value) for value in values):
        raise ValueError("The take has an invalid native viewmodel projection.")
    inverse = Matrix(tuple(values[index:index + 4] for index in range(0, 16, 4))).transposed()
    def unproject(clip):
        point = inverse @ Vector(clip)
        if abs(point.w) < 1e-8:
            raise ValueError("The native viewmodel projection could not be evaluated.")
        # The shader matrix already returns absolute Source world coordinates. Its accompanying
        # world-to-camera offset is for rebasing shader inputs and must not translate the eye again.
        return source_position(point.xyz / point.w)

    eye = unproject((0, 0, 1, 0))
    middle = unproject((0, 0, 0.5, 1))
    horizontal = unproject((1, 0, 0.5, 1)) - middle
    vertical = unproject((0, 1, 0.5, 1)) - middle
    right, up = horizontal.normalized(), vertical.normalized()
    back = right.cross(up).normalized()
    delta = middle - eye
    depth = -delta.dot(back)
    if depth <= 0 or horizontal.length < 1e-7 or vertical.length < 1e-7:
        raise ValueError("The native viewmodel projection is not a supported perspective camera.")
    if not math.isclose(horizontal.length / vertical.length, aspect, rel_tol=0.02):
        raise ValueError("The native viewmodel projection and captured picture have different aspect ratios.")
    rotation = Matrix((right, up, back)).transposed()
    return CameraFrame(camera.tick, eye, rotation, horizontal.length / depth, vertical.length / depth,
                       camera.index, delta.dot(right) / (2 * horizontal.length), delta.dot(up) / (2 * horizontal.length))


def read_take(directory, in_tick, out_tick):
    manifest = json.loads((directory / "manifest.json").read_text(encoding="utf-8-sig"))
    if manifest.get("tool") != "SOURCE:MVM render" or manifest.get("status") != "completed":
        raise ValueError("Select a completed SourceMVM render take.")
    first, after_last = (manifest[key] for key in ("startTick", "endTickExclusive"))
    start = first if in_tick is None else in_tick
    end = after_last if out_tick is None else out_tick
    if not first <= start < end <= after_last:
        raise ValueError(f"Select a nonempty tick range inside [{first}, {after_last}).")

    fps, width, height, count = (manifest[key] for key in ("outputFps", "width", "height", "framesWritten"))
    if not all(type(value) is int and value > 0 for value in (fps, width, height, count)):
        raise ValueError("The take has an invalid frame rate, image size, or frame count.")
    # These bounds also keep Blender from silently clamping the imported timing.
    if fps > 32767 or min(width, height) < 4 or max(width, height) > 65536:
        raise ValueError("The take's frame rate or image size is outside Blender's supported range.")
    frames = []
    with (directory / "frames.csv").open(newline="", encoding="utf-8-sig") as stream:
        reader = csv.DictReader(stream)
        previous_tick = None
        row_count = 0
        for index, row in enumerate(reader):
            tick = int(row["demo_tick"])
            if int(row["frame_index"]) != index or (previous_tick is not None and tick < previous_tick):
                raise ValueError("The take has missing or out-of-order camera frames.")
            previous_tick = tick
            row_count += 1
            if start <= tick < end:
                values = tuple(float(row[column]) for column in FRAME_COLUMNS)
                frame = camera_frame(tick, values, width / height)
                frame.index = index
                frames.append(frame)
    if row_count != count:
        raise ValueError(f"The take reports {count} frames, but frames.csv contains {row_count}.")
    if not frames:
        raise ValueError("There are no captured frames inside the requested tick range.")
    return manifest, frames, start, end


@dataclass(frozen=True)
class SceneRows:
    path: Path
    offsets: tuple

    def __len__(self):
        return len(self.offsets)

    def __iter__(self):
        with self.path.open('rb') as stream:
            current = 0
            for offset in self.offsets:
                if offset != current:
                    stream.seek(offset)
                line = stream.readline()
                current = offset + len(line)
                yield json.loads(line)


def read_scene(directory, manifest, frames):
    """Validate all native scene rows and return the assets and selected frame records."""
    if "sceneData" not in manifest:
        return {}, []
    if manifest["sceneData"] != "scene.jsonl":
        raise ValueError("Unrecognized scene sidecar in the take manifest.")
    wanted = {frame.index: frame.tick for frame in frames}
    assets, selected, used = {}, [], set()
    path = (directory / "scene.jsonl").resolve()
    with path.open('rb') as stream:
        if json.loads(stream.readline().decode('utf-8-sig')) != {"format": "SourceMVM scene", "version": 1}:
            raise ValueError("Unsupported SourceMVM scene format.")
        offset = stream.tell()
        count = 0
        for index, line in enumerate(stream):
            row = json.loads(line)
            if row["frame"] != index:
                raise ValueError(f"Missing or out-of-order scene frame {index}.")
            count += 1
            for asset in row["assets"]:
                asset_id = asset["id"]
                if asset_id in assets:
                    raise ValueError(f"Duplicate scene asset ID {asset_id}.")
                assets[asset_id] = asset
            for entity in row["entities"]:
                asset = assets.get(entity["asset"])
                if asset is None:
                    raise ValueError(f"Scene frame {index} refers to an unknown asset.")
                if entity["bones"] and len(entity["bones"]) != len(asset["bones"]):
                    raise ValueError(f"Scene frame {index} has an invalid bone palette.")
            if index in wanted:
                if row["tick"] != wanted[index]:
                    raise ValueError(f"The scene and camera disagree at frame {index}.")
                selected.append(offset)
                used.update(entity["asset"] for entity in row["entities"])
            offset += len(line)
    if count != manifest["framesWritten"] or len(selected) != len(frames):
        raise ValueError("The scene sidecar does not match the take's frame count.")
    return {index: assets[index] for index in sorted(used)}, SceneRows(path, tuple(selected))


def actor_regions(track_file, players, start, end, padding):
    tracks = json.loads(track_file.read_text(encoding="utf-8-sig"))["players"]
    radius = Vector((padding,) * 3)
    regions = []
    for player in dict.fromkeys(players):
        if player not in tracks:
            raise ValueError(f"Player {player} is missing from the track file.")
        points = [source_position(sample["pos"]) for sample in tracks[player]["samples"]
                  if start <= sample["tick"] < end and sample["alive"]]
        if not points:
            raise ValueError(f"Player {player} has no living samples in the requested range.")
        regions.extend(Bounds(point - radius, point + radius) for point in points)
    return regions


def convert_map(package, converter, cache, gameinfo):
    gameinfo = (gameinfo or package.parent.parent / "gameinfo.gi").resolve()
    if not gameinfo.is_file():
        raise ValueError("Pass --gameinfo with the installed CS2 gameinfo.gi to resolve map materials.")
    return convert_resource(package, f"maps/{package.stem}.vmap_c", converter, cache, gameinfo)


def asset_input_stamp(inputs):
    stamp = []
    for path in inputs:
        if path.is_file():
            info = path.stat()
            stamp.append((str(path), info.st_size, info.st_mtime_ns))
    return stamp


def stamp_key(stamp):
    return hashlib.sha256(json.dumps(stamp).encode()).hexdigest()[:16]


def glb_missing_textures(file):
    """Check that the converter's external image payload is present beside its GLB."""
    with file.open('rb') as stream:
        magic, version, size, json_size, kind = struct.unpack("<4sIII4s", stream.read(20))
        if magic != b'glTF' or version != 2 or size != file.stat().st_size or kind != b'JSON':
            raise ValueError(f"Invalid converted asset {file.name}.")
        contents = json.loads(stream.read(json_size))
    directory = file.parent.resolve()
    missing = []
    for image in contents.get("images", ()):
        uri = image.get("uri")
        if not uri or uri.startswith("data:"):
            continue
        parts = urlsplit(uri)
        target = (directory / unquote(parts.path)).resolve()
        if parts.scheme or parts.netloc or not target.is_relative_to(directory):
            raise ValueError(f"Converted asset {file.name} refers to a texture outside its cache.")
        if not target.is_file() or not target.stat().st_size:
            missing.append(target.relative_to(directory))
    return missing


def convert_resource(package, resource, converter, cache, gameinfo, meshes=()):
    # Use the installed game's asset index in the key because many map textures live outside the VPK.
    stamp = asset_input_stamp((package, converter, gameinfo, gameinfo.with_name("pak01_dir.vpk")))
    if resource.endswith(".vmdl_c"):
        stamp.append((resource, meshes))
    key = stamp_key(stamp)
    cache.mkdir(parents=True, exist_ok=True)
    stem = Path(resource).stem
    output = cache / f"{stem}-{key}" / f"{stem}.glb"
    if output.is_file():
        try:
            if not glb_missing_textures(output):
                return output
        except (OSError, ValueError, struct.error):
            pass    # Recreate an incomplete asset cache using the original package.

    with TemporaryDirectory(dir=cache, prefix="map-export-") as directory:
        staging = Path(directory) / "assets" / output.name
        staging.parent.mkdir()
        command = [str(converter), "-i", str(package), "-f", resource, "-o", str(staging),
                   "--gltf_export_format", "glb", "--gltf_textures_adapt", "--game", str(gameinfo), "--quiet"]
        if meshes:
            command += ["--gltf_mesh_list", ','.join(meshes)]
        result = subprocess.run(command, check=False)
        if result.returncode or not staging.is_file() or not staging.stat().st_size:
            raise ValueError(f"Source 2 Viewer could not export {resource} from {package.name}.")
        missing = glb_missing_textures(staging)
        if missing:
            raise ValueError(f"Source 2 Viewer left {len(missing)} textures out of {resource}: "
                             + ', '.join(str(texture) for texture in missing[:3]))
        # VRF stores image URIs beside the GLB. Publish the complete export together.
        try:
            staging.parent.rename(output.parent)
        except OSError:
            if not output.parent.is_dir():
                raise
            # Existing takes can share this directory. Repair missing payload files without
            # removing the folder or overwriting valid textures while Blender can use them.
            for source in staging.parent.rglob('*'):
                if not source.is_file() or source == staging:
                    continue
                target = output.parent / source.relative_to(staging.parent)
                if not target.is_file() or not target.stat().st_size:
                    target.parent.mkdir(parents=True, exist_ok=True)
                    source.replace(target)
            try:
                repaired = not glb_missing_textures(output)
            except (OSError, ValueError, struct.error):
                repaired = False
            if not repaired:
                staging.replace(output)
    return output


def model_resource(path):
    normalized = path.replace('\\', '/').lower()
    if not MODEL_RESOURCE.fullmatch(normalized) or any(part in ('', '.', '..') for part in normalized.split('/')):
        raise ValueError(f"Invalid model resource name {path!r}.")
    return normalized if normalized.endswith("_c") else normalized + "_c"


def inspect_model_block(package, resource, converter, block):
    result = subprocess.run([str(converter), "-i", str(package), "-f", resource, "--block", block],
                            capture_output=True, text=True, encoding="utf-8", errors="replace", check=False)
    if result.returncode or 'File not found' in result.stdout:
        raise ValueError(f"Unable to read the {block} block for {resource}.")
    return result.stdout


def mesh_variant(data, control, active_mask):
    masks_value = re.search(r"\bm_refMeshGroupMasks\s*=\s*\[([^\]]*)\]", data)
    masks = [int(value) for value in re.findall(r"\d+", masks_value.group(1))] if masks_value else []
    if len(set(masks)) <= 1:
        return ()
    if not active_mask:
        default = re.search(r"\bm_nDefaultMeshGroupMask\s*=\s*(\d+)", data)
        active_mask = int(default.group(1)) if default else 0
    if not active_mask:
        return ()

    names = {int(index): name for name, index in re.findall(
        r'^\s*(?:m_Name|name)\s*=\s*"([^"\r\n]+)"\s*\n\s*(?:m_nMeshIndex|mesh_index)\s*=\s*(\d+)',
        control, re.MULTILINE)}
    references = re.search(r"\bm_refMeshes\s*=\s*\[([^\]]*)\]", data)
    if references:
        references_by_index = re.findall(r'"([^"\r\n]*)"', references.group(1))
        names.update((index, Path(name).stem) for index, name in enumerate(references_by_index) if name)
    visible = [index for index, mask in enumerate(masks) if mask == 0 or active_mask & mask]
    if any(index not in names for index in visible) or not visible:
        raise ValueError(f"Could not identify the replay model's visible meshes for mask {active_mask}.")
    return tuple(names[index].rsplit('.', 1)[-1] for index in visible)


def infer_map(manifest, gameinfo):
    label = manifest.get("map", "").replace('\\', '/')
    name = Path(label).stem
    if not re.fullmatch(r"[a-zA-Z0-9_]+", name) or not gameinfo:
        raise ValueError("Pass --map, or pass --gameinfo for a take with a recorded map name.")
    return gameinfo.resolve().parent / "maps" / f"{name}.vpk"


def read_map_lighting(tool, map_name, gameinfo):
    if not re.fullmatch(r"[a-zA-Z0-9_]+", map_name):
        raise ValueError("Authored lighting resolution requires a valid map name.")
    cs2 = gameinfo.resolve().parent.parent.parent
    result = subprocess.run([str(tool), "entities", map_name, "--cs2", str(cs2)],
                            capture_output=True, encoding="utf-8", check=False)
    if result.returncode:
        raise ValueError(f"MapDataTool failed to read authored lights for {map_name}.")
    return json.loads(result.stdout)


def convert_baked_lighting(package, converter, tool, cache, gameinfo, skybox=None):
    """The map's lightmap coordinates and HDR irradiance; `skybox` names its 3D skybox world
    (`maps/...`), whose own package and atlas are read instead."""
    map_name = package.stem
    if package != gameinfo.parent / "maps" / f"{map_name}.vpk":
        raise ValueError("Automatic baked lighting requires an installed map package.")
    world = skybox or f"maps/{map_name}"
    source = gameinfo.parent / f"{world}.vpk" if skybox else package
    key = stamp_key(asset_input_stamp((source, converter, tool, gameinfo, gameinfo.with_name("pak01_dir.vpk"))))
    cache.mkdir(parents=True, exist_ok=True)
    destination = cache / f"{Path(world).name}-baked-{key}"
    names = ("triangles.bin", "irradiance.exr")
    paths = tuple(destination / name for name in names)
    if all(path.is_file() for path in paths):
        return paths
    with TemporaryDirectory(dir=cache, prefix="lightmap-export-") as directory:
        staging = Path(directory) / "atlas"
        staging.mkdir()
        layout, atlas = (staging / name for name in names)
        cs2 = gameinfo.parent.parent.parent
        commands = [
            [str(converter), "-i", str(source), "-f", f"{world}/lightmaps/irradiance.vtex_c",
             "-d", "-o", str(atlas), "--texture_decode_flags", "auto", "--quiet"],
            [str(tool), "skybox-lightmap-uv" if skybox else "lightmap-uv", map_name, "--cs2", str(cs2),
             "--out", str(layout)],
        ]
        for command, expected in zip(commands, (atlas, layout)):
            result = subprocess.run(command, capture_output=True, check=False)
            if result.returncode or not expected.is_file() or not expected.stat().st_size:
                raise ValueError(f"Could not extract {expected.name} for {map_name}.")
        with atlas.open('rb') as stream:
            if stream.read(4) != b"v/1\x01":
                raise ValueError(f"{map_name} does not provide an HDR irradiance atlas in a supported format.")
        try:
            staging.rename(destination)
        except FileExistsError:
            if not all(path.is_file() for path in paths):
                raise
    return paths


def convert_baked_sun_shadows(package, converter, baked_folder):
    atlas = baked_folder / "sun-shadows.png"
    if atlas.is_file():
        return atlas
    resource = f"maps/{package.stem}/lightmaps/direct_light_shadows"
    with TemporaryDirectory(dir=baked_folder, prefix="sun-shadows-") as directory:
        command = [str(converter), "-i", str(package), "-f", resource + ".vtex_c",
                   "-d", "-o", directory, "--texture_decode_flags", "auto", "--quiet"]
        result = subprocess.run(command, capture_output=True, check=False)
        staged = Path(directory) / (resource + ".png")
        if result.returncode or not staged.is_file() or not staged.stat().st_size:
            return None
        try:
            staged.replace(atlas)
        except PermissionError:
            if not atlas.is_file():
                raise
    return atlas


def authored_property(light, field, default):
    value = light.get("properties", {}).get(field, {}).get("value")
    if value is None:
        return default
    return json.loads(value)


def take_collection(parent, name):
    collection = parent.children.get(name)
    if collection is None:
        collection = bpy.data.collections.new(name)
        parent.children.link(collection)
    return collection


def organize_map(scene, map_name, converted):
    root = scene.collection
    objects, collections = list(root.objects), list(root.children)
    imported_objects = list(scene.objects)
    protected = {obj for collection in root.children_recursive
                 if collection.hide_render or collection.hide_viewport or collection.name == "glTF_not_exported"
                 for obj in collection.all_objects}
    map_root = take_collection(take_collection(root, "Map"), map_name)
    geometry = take_collection(map_root, "Geometry")
    for child in collections:
        geometry.children.link(child)
        root.children.unlink(child)
    for obj in objects:
        geometry.objects.link(obj)
        root.objects.unlink(obj)
    if not converted:
        return geometry
    for obj in imported_objects:
        if obj in protected:
            continue
        if obj.type == 'LIGHT':
            name = "Lighting"
            parent = root
        else:
            parent = map_root
            mesh_chunk = MAP_MESH_CHUNK.match(obj.name)
            if mesh_chunk and mesh_chunk[1].startswith("mesh_overlay"):
                name = "Decals and overlays"
                # Overlays lie on other surfaces; their shadows only add acne and noise.
                obj.visible_shadow = False
            elif mesh_chunk or MAP_GEOMETRY_AGGREGATE.match(obj.name):
                name = "Geometry"
            else:
                name = "Static props"
        target = take_collection(parent, name)
        # Moving collection membership leaves parenting, transforms, and material slots intact.
        if obj.name not in target.objects:
            target.objects.link(obj)
        for collection in list(obj.users_collection):
            if collection != target:
                collection.objects.unlink(obj)
    # The glTF import creates a generic collection even when its objects have been moved.
    for child in collections:
        if not child.objects and not child.children and child.users == 1:
            bpy.data.collections.remove(child)
    return geometry


def can_batch_material(material):
    if material is None or material.node_tree is None:
        return False
    shader = next((node for node in material.node_tree.nodes if node.type == 'BSDF_PRINCIPLED'), None)
    if (shader is None or shader.inputs['Alpha'].is_linked or shader.inputs['Alpha'].default_value < 1
            or shader.inputs['Transmission Weight'].is_linked or shader.inputs['Transmission Weight'].default_value):
        return False
    pending = [material.node_tree]
    seen = set()
    while pending:
        tree = pending.pop()
        if tree in seen:
            continue
        seen.add(tree)
        for node in tree.nodes:
            if (node.type in {'OBJECT_INFO', 'BSDF_TRANSPARENT'}
                    or (node.type == 'ATTRIBUTE' and node.attribute_type != 'GEOMETRY')):
                return False
            if node.type == 'TEX_COORD' and any(node.outputs[label].is_linked for label in ('Generated', 'Object')):
                return False
            if node.type == 'NEW_GEOMETRY' and any(socket.is_linked and "island" in socket.name.lower()
                                                    for socket in node.outputs):
                return False
            if node.type == 'GROUP' and node.node_tree is not None:
                pending.append(node.node_tree)
    return True


def batch_world_geometry(geometry):
    """Join nearby compatible Source world fragments without welding or simplifying faces."""
    groups = {}
    material_support = {}
    cell_size = 16.0
    for obj in geometry.objects:
        match = MAP_GEOMETRY_AGGREGATE.match(obj.name)
        if (not match or obj.type != 'MESH' or len(obj.material_slots) != 1 or obj.material_slots[0].link != 'DATA'
                or obj.parent or obj.children
                or obj.animation_data or obj.modifiers or obj.constraints or obj.rigid_body
                or obj.hide_render or obj.hide_viewport or obj.hide_get() or obj.keys()):
            continue
        mesh = obj.data
        if (mesh.users != 1 or mesh.shape_keys or mesh.animation_data or mesh.keys() or obj.vertex_groups
                or max(obj.dimensions) > 1.5 * cell_size or obj.matrix_world.to_3x3().determinant() <= 0):
            continue
        material = obj.material_slots[0].material
        if material not in material_support:
            material_support[material] = can_batch_material(material)
        if not material_support[material]:
            continue
        center = obj.matrix_world @ ((Vector(obj.bound_box[0]) + Vector(obj.bound_box[6])) / 2)
        tile = tuple(math.floor(component / cell_size) for component in center)
        layout = tuple((attr.name, attr.domain, attr.data_type) for attr in mesh.attributes if not attr.is_internal)
        uv_selection = (mesh.uv_layers.active_index, tuple(layer.active_render for layer in mesh.uv_layers))
        color_selection = (mesh.color_attributes.active_color_name, mesh.color_attributes.default_color_name)
        visibility = (obj.visible_camera, obj.visible_diffuse, obj.visible_glossy, obj.visible_transmission,
                      obj.visible_volume_scatter, obj.visible_shadow, obj.display_type, tuple(obj.color))
        key = (match[1], tile, material, layout, uv_selection, color_selection, visibility,
               tuple(tuple(row) for row in obj.matrix_world), frozenset(obj.users_collection))
        groups.setdefault(key, []).append(obj)
    batches = [(key, group) for key, group in groups.items() if len(group) > 1]
    if not batches:
        return 0

    # Updating the evaluated scene for every join is expensive on large maps. Use a temporary
    # scene containing just the active batch and retain the active object in the take.
    window = bpy.context.window
    original = window.scene
    temporary = bpy.data.scenes.new("Temporary world geometry")
    removed = 0
    try:
        window.scene = temporary
        for key, group in batches:
            node, tile, material = key[:3]
            active, *rest = group
            names = [obj.name for obj in group]
            erased_meshes = [obj.data.name for obj in rest]
            faces = sum(len(obj.data.polygons) for obj in group)
            for obj in group:
                temporary.collection.objects.link(obj)
            with bpy.context.temp_override(active_object=active, object=active, selected_objects=group,
                                           selected_editable_objects=group):
                if 'FINISHED' not in bpy.ops.object.join() or len(active.data.polygons) != faces:
                    raise ValueError("Could not combine the static map fragments without changing face counts.")
            temporary.collection.objects.unlink(active)
            for name in names[1:]:
                obj = bpy.data.objects.get(name)
                if obj is not None:
                    bpy.data.objects.remove(obj, do_unlink=True)
            for name in erased_meshes:
                mesh = bpy.data.meshes.get(name)
                if mesh is not None and not mesh.users:
                    bpy.data.meshes.remove(mesh)
            active.name = f"{node} {tile[0]},{tile[1]},{tile[2]} - {material.name}"
            active.data.name = active.name
            active["Source fragments"] = "\n".join(names)
            removed += len(rest)
    finally:
        window.scene = original
        bpy.data.scenes.remove(temporary)
    original["mvm_map_objects_combined"] = removed
    return removed


def source_texture_key(resource, package, converter, gameinfo):
    if not isinstance(resource, str) or not re.fullmatch(r"[\w./-]+\.vtex", resource) \
            or resource.startswith('/') or '..' in Path(resource).parts:
        return None
    shared = gameinfo.with_name("pak01_dir.vpk")
    return stamp_key([resource, *asset_input_stamp((package, shared, converter))])


def load_source_texture(resource, package, converter, cache, gameinfo, role):
    key = source_texture_key(resource, package, converter, gameinfo)
    if key is None:
        return None
    shared = gameinfo.with_name("pak01_dir.vpk")
    image = cache / f"{role}-{key}.png"
    if not image.is_file():
        with TemporaryDirectory(dir=cache, prefix="material-texture-") as directory:
            staged = Path(directory) / Path(resource).with_suffix('.png')
            for source in dict.fromkeys((package, shared)):
                command = [str(converter), "-i", str(source), "-d", "-f", resource + "_c",
                           "-o", directory, "--quiet"]
                result = subprocess.run(command, capture_output=True, check=False)
                if result.returncode == 0 and staged.is_file():
                    try:
                        staged.replace(image)
                    except PermissionError:
                        if not image.is_file():
                            raise
                    break
            else:
                print(f"SourceMVM: could not extract material texture {resource}.", flush=True)
                return None
    return bpy.data.images.load(str(image), check_existing=True)


def read_texture_reflectivity(resource, package, converter, cache, gameinfo):
    key = source_texture_key(resource, package, converter, gameinfo)
    if key is None:
        return None
    index = cache / f"texture-{key}-reflectivity.json"
    if index.is_file():
        try:
            values = tuple(json.loads(index.read_text(encoding="utf-8")))
            if len(values) == 3 and all(math.isfinite(value) for value in values):
                return values
        except (OSError, TypeError, ValueError):
            pass
    for source in dict.fromkeys((package, gameinfo.with_name("pak01_dir.vpk"))):
        command = [str(converter), "-i", str(source), "-f", resource + "_c", "-b", "DATA"]
        result = subprocess.run(command, capture_output=True, encoding="utf-8", check=False)
        found = re.search(r"^Reflectivity\s*=\s*\(\s*([\d.eE+-]+),\s*([\d.eE+-]+),\s*([\d.eE+-]+),",
                          result.stdout, re.MULTILINE)
        if found:
            values = tuple(float(component) for component in found.groups())
            if not all(math.isfinite(value) for value in values):
                continue
            with NamedTemporaryFile(mode="w", dir=cache, encoding="utf-8", delete=False) as file:
                staged = Path(file.name)
                json.dump(values, file)
            try:
                staged.replace(index)
            finally:
                staged.unlink(missing_ok=True)
            return values
    return None


def restore_reference_materials(materials, load_mask, reflectivity):
    """Restore color adjustment for single-layer Source material references."""
    adjusted = 0
    for material in materials:
        source = material.get("vmat")
        if not source or source.get("ShaderName") != "csgo_environment.vfx" or not material.node_tree:
            continue
        flags = source.get("IntParams", {})
        floats = source.get("FloatParams", {})
        tint = source.get("VectorParams", {}).get("g_vTextureColorTint1", (1, 1, 1))[:3]
        brightness = floats.get("g_fTextureColorBrightness1", 1)
        contrast = floats.get("g_fTextureColorContrast1", 1)
        saturation = floats.get("g_fTextureColorSaturation1", 1)
        if (flags.get("F_MATERIAL_REFERENCE") != 1 or flags.get("g_nUVSet1", 1) != 1
                or (brightness, contrast, saturation) == (1, 1, 1) or tuple(tint) != (1, 1, 1)
                or not 0 <= saturation <= 1):
            continue
        mask_contrast = floats.get("g_fTintMaskContrast1", 1)
        mask_brightness = floats.get("g_fTintMaskBrightness1", 1)
        textures = source.get("TextureParams", {})
        color = textures.get("g_tColor1")
        if not isinstance(color, str):
            continue
        tree = material.node_tree
        texture_name = Path(color).stem
        base = next((node for node in tree.nodes if node.type == 'TEX_IMAGE' and node.image
                     and Path(node.image.name.partition('.vtex')[0]).stem == texture_name
                     and node.outputs['Color'].is_linked), None)
        if base is None:
            continue
        full = flags.get("g_nColorCorrectionMode1") == 1
        average = reflectivity(color) if contrast != 1 else (0, 0, 0)
        if average is None:
            continue
        mask = load_mask(textures.get("g_tHeight1")) if not full else None
        if not full and mask is None:
            continue

        # Keep texture adjustments upstream of the existing glTF tint and baked irradiance.
        destinations = [link.to_socket for link in base.outputs['Color'].links]
        frame = tree.nodes.new('NodeFrame')
        frame.label = "Source texture color adjustment"
        frame.location = (base.location.x, min(node.location.y for node in tree.nodes) - 220)
        scale = tree.nodes.new('ShaderNodeVectorMath')
        scale.operation = 'SCALE'
        scale.inputs['Scale'].default_value = brightness * contrast
        scale.parent = frame
        scale.location = (0, 0)
        tree.links.new(base.outputs['Color'], scale.inputs[0])
        offset = tree.nodes.new('ShaderNodeVectorMath')
        offset.operation = 'ADD'
        offset.inputs[1].default_value = tuple(channel * (1 - contrast) * brightness for channel in average)
        offset.parent = frame
        offset.location = (200, 0)
        tree.links.new(scale.outputs[0], offset.inputs[0])
        corrected = offset.outputs[0]
        if saturation != 1:
            # Projection onto the neutral axis in the game's luminance-weighted space.
            weights = (0.2125, 0.7154, 0.0721)
            norm = sum(weight ** 2 for weight in weights)
            gray = tree.nodes.new('ShaderNodeVectorMath')
            gray.operation = 'DOT_PRODUCT'
            gray.inputs[1].default_value = tuple(weight ** 2 / norm for weight in weights)
            gray.parent = frame
            gray.location = (400, -180)
            tree.links.new(corrected, gray.inputs[0])
            mix = tree.nodes.new('ShaderNodeMixRGB')
            mix.label = "Source saturation"
            mix.inputs[0].default_value = saturation
            mix.parent = frame
            mix.location = (600, 0)
            tree.links.new(gray.outputs['Value'], mix.inputs[1])
            tree.links.new(corrected, mix.inputs[2])
            corrected = mix.outputs[0]
        if mask:
            mask.colorspace_settings.name = 'Non-Color'
            mask.alpha_mode = 'CHANNEL_PACKED'
            height = tree.nodes.new('ShaderNodeTexImage')
            height.label = "Source material tint mask"
            height.image = mask
            height.extension = base.extension
            height.parent = frame
            height.location = (400, -450)
            if base.inputs['Vector'].is_linked:
                tree.links.new(base.inputs['Vector'].links[0].from_socket, height.inputs['Vector'])
            component = tree.nodes.new('ShaderNodeSeparateColor')
            component.parent = frame
            component.location = (620, -420)
            tree.links.new(height.outputs['Color'], component.inputs['Color'])
            mix = tree.nodes.new('ShaderNodeMixRGB')
            mix.label = "Apply Source tint mask"
            mix.parent = frame
            mix.location = (830, 0)
            strength = component.outputs['Green']
            if (mask_contrast, mask_brightness) != (1, 1):
                adjust = tree.nodes.new('ShaderNodeMath')
                adjust.operation = 'MULTIPLY_ADD'
                adjust.inputs[1].default_value = mask_contrast * mask_brightness
                adjust.inputs[2].default_value = 0.5 * (1 - mask_contrast) * mask_brightness
                adjust.use_clamp = True
                adjust.parent = frame
                adjust.location = (730, -300)
                tree.links.new(strength, adjust.inputs[0])
                strength = adjust.outputs[0]
            tree.links.new(strength, mix.inputs[0])
            tree.links.new(base.outputs['Color'], mix.inputs[1])
            tree.links.new(corrected, mix.inputs[2])
            corrected = mix.outputs[0]
        for socket in destinations:
            tree.links.new(corrected, socket)
        adjusted += 1
    return adjusted


def restore_source_glass(materials, load_texture=None):
    adjusted = 0
    for material in materials:
        source = material.get("vmat")
        if not source or source.get("ShaderName") != "csgo_glass.vfx" or not material.node_tree:
            continue
        shader = next((node for node in material.node_tree.nodes if node.type == 'BSDF_PRINCIPLED'), None)
        if shader is None or shader.inputs['Alpha'].is_linked or shader.inputs['Alpha'].default_value < 1:
            continue
        vectors = source.get("VectorParams", {})
        mask = vectors.get("GlassMaskTranslucency", (0.25,))[0]
        low, high = vectors.get("g_flTranslucencyRemap", (0.0, 1.0))[:2]
        shader.inputs['Alpha'].default_value = max(0.0, min(1.0, low + (high - low) * mask))
        material.surface_render_method = 'DITHERED'
        material["mvm_glass_opacity"] = "Uniform opacity from Source material parameters"
        textures = source.get("TextureParams", {})
        opaque = source.get("IntParams", {}).get("F_OPAQUE_CUBEMAP_REFRACTION")
        dust = load_texture(textures.get("g_tGlassDust")) if load_texture and not opaque else None
        if dust:
            tree = material.node_tree
            node = tree.nodes.new('ShaderNodeTexImage')
            node.label = "Source glass dust and opacity mask"
            node.image = dust
            node.location = (shader.location.x - 700, shader.location.y - 440)
            remap = tree.nodes.new('ShaderNodeMapRange')
            remap.label = "Source translucency range"
            remap.inputs['To Min'].default_value = low
            remap.inputs['To Max'].default_value = high
            remap.location = (shader.location.x - 460, shader.location.y - 470)
            tree.links.new(node.outputs['Alpha'], remap.inputs['Value'])
            tree.links.new(remap.outputs['Result'], shader.inputs['Alpha'])
            tree.links.new(node.outputs['Color'], shader.inputs['Base Color'])
            tint = load_texture(textures.get("g_tGlassTintColor"))
            if tint:
                color = tree.nodes.new('ShaderNodeTexImage')
                color.label = "Source glass tint"
                color.image = tint
                color.location = (shader.location.x - 700, shader.location.y - 720)
                # Use scalar transmittance for EEVEE's alpha blend. This keeps the authored
                # mask and tint density, while the game also colors and bends the background.
                luma = tree.nodes.new('ShaderNodeRGBToBW')
                luma.location = (shader.location.x - 460, shader.location.y - 740)
                tree.links.new(color.outputs['Color'], luma.inputs['Color'])
                opacity = tree.nodes.new('ShaderNodeMapRange')
                opacity.label = "Glass tint transmittance"
                opacity.inputs['To Max'].default_value = 1.0
                opacity.location = (shader.location.x - 220, shader.location.y - 470)
                inverse = tree.nodes.new('ShaderNodeMath')
                inverse.operation = 'SUBTRACT'
                inverse.inputs[0].default_value = 1.0
                inverse.location = (shader.location.x - 460, shader.location.y - 870)
                tree.links.new(luma.outputs['Val'], inverse.inputs[1])
                tree.links.new(inverse.outputs[0], opacity.inputs['To Min'])
                tree.links.new(remap.outputs['Result'], opacity.inputs['Value'])
                tree.links.new(opacity.outputs['Result'], shader.inputs['Alpha'])
            material["mvm_glass_opacity"] = "Source glass texture and translucency range"
        adjusted += 1
    return adjusted


def restore_foliage_coverage(materials):
    """Thicken distant leaf cutouts the way csgo_foliage does before its alpha test.

    The game multiplies the texture alpha by |view . face normal| ** g_flGrazingAngleMask and by a
    boost that grows to g_flAlphaBoostStrength over g_flAlphaBoostDistance units, so far crowns
    stay dense where the texture's smaller mips thin out."""
    adjusted = 0
    for material in materials:
        source = material.get("vmat")
        if (not source or source.get("ShaderName") != "csgo_foliage.vfx" or not material.node_tree
                or source.get("IntParams", {}).get("F_ALPHA_TEST") != 1 or "mvm_coverage" in material):
            continue
        tree = material.node_tree
        texture = next((node for node in tree.nodes if node.type == 'TEX_IMAGE' and node.outputs['Alpha'].is_linked), None)
        if texture is None:
            continue
        params = source.get("FloatParams", {})
        strength = float(params.get("g_flAlphaBoostStrength", 3.0))
        distance = float(params.get("g_flAlphaBoostDistance", 20000.0)) * SOURCE_UNIT
        grazing = float(params.get("g_flGrazingAngleMask", 0.0))
        destinations = [link.to_socket for link in texture.outputs['Alpha'].links]

        def math_node(operation, first, second, offset, clamp=False):
            node = tree.nodes.new('ShaderNodeMath')
            node.operation = operation
            node.use_clamp = clamp
            node.label = "Source foliage coverage"
            node.location = (texture.location.x + offset[0], texture.location.y + offset[1])
            for socket, value in zip(node.inputs, (first, second)):
                if isinstance(value, bpy.types.NodeSocket):
                    tree.links.new(value, socket)
                else:
                    socket.default_value = value
            return node.outputs[0]

        camera = tree.nodes.new('ShaderNodeCameraData')
        camera.location = (texture.location.x - 400, texture.location.y - 500)
        far = math_node('DIVIDE', camera.outputs['View Distance'], max(distance, 1e-3), (-200, -500), clamp=True)
        scale = math_node('MULTIPLY_ADD', far, strength - 1.0, (0, -500))
        scale.node.inputs[2].default_value = 1.0
        if grazing > 0:
            geometry = tree.nodes.new('ShaderNodeNewGeometry')
            geometry.location = (texture.location.x - 400, texture.location.y - 750)
            facing = tree.nodes.new('ShaderNodeVectorMath')
            facing.operation = 'DOT_PRODUCT'
            facing.location = (texture.location.x - 200, texture.location.y - 750)
            tree.links.new(geometry.outputs['Incoming'], facing.inputs[0])
            tree.links.new(geometry.outputs['True Normal'], facing.inputs[1])
            flat = math_node('ABSOLUTE', facing.outputs['Value'], 0.0, (0, -750))
            scale = math_node('MULTIPLY', scale, math_node('POWER', flat, grazing, (200, -750)), (200, -500))
        covered = math_node('MULTIPLY', texture.outputs['Alpha'], scale, (350, -350))
        for socket in destinations:
            tree.links.new(covered, socket)
        material["mvm_coverage"] = "Source foliage coverage"
        adjusted += 1
    return adjusted


def restore_source_transmission(materials, load_texture=None):
    """Let light through the back of Source leaves and cards (F_TRANSMISSIVE_BACKFACE_NDOTL).

    The game adds max(0, -N.L) * light * transmissive color on top of the lit surface, with the
    albedo or g_tTransmissiveColor as that color. Blender's Translucent BSDF is the same
    Lambertian back-face term, so it is added to the glTF surface. The conversion drops it, which
    leaves backlit foliage black.
    """
    adjusted = 0
    for material in materials:
        source = material.get("vmat")
        flags = source.get("IntParams", {}) if source else {}
        if not source or flags.get("F_TRANSMISSIVE_BACKFACE_NDOTL") != 1 or not material.node_tree \
                or "mvm_transmission" in material:
            continue
        tree = material.node_tree
        shader = next((node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED'), None)
        output = next((node for node in tree.nodes if node.type == 'OUTPUT_MATERIAL' and node.is_active_output), None)
        if (shader is None or output is None or not output.inputs['Surface'].is_linked
                or output.inputs['Surface'].links[0].from_node != shader):
            continue
        if flags.get("F_USE_ALBEDO_FOR_TRANSMISSIVE") == 1:
            base = shader.inputs['Base Color']
            color = base.links[0].from_socket if base.is_linked else tuple(base.default_value)
        else:
            resource = source.get("TextureParams", {}).get("g_tTransmissiveColor")
            image = load_texture(resource) if load_texture and isinstance(resource, str) else None
            if image is None:
                continue
            texture = tree.nodes.new('ShaderNodeTexImage')
            texture.label = "Source transmissive color"
            texture.image = image
            texture.location = (shader.location.x - 700, shader.location.y - 900)
            albedo = shader.inputs['Base Color'].links[0].from_node if shader.inputs['Base Color'].is_linked else None
            if albedo is not None and albedo.type == 'TEX_IMAGE' and albedo.inputs['Vector'].is_linked:
                tree.links.new(albedo.inputs['Vector'].links[0].from_socket, texture.inputs['Vector'])
            color = texture.outputs['Color']
        translucent = tree.nodes.new('ShaderNodeBsdfTranslucent')
        translucent.label = "Source back-face transmission"
        translucent.location = (shader.location.x, shader.location.y - 700)
        if isinstance(color, tuple):
            translucent.inputs['Color'].default_value = color
        else:
            tree.links.new(color, translucent.inputs['Color'])
        combined = tree.nodes.new('ShaderNodeAddShader')
        combined.location = (shader.location.x + 320, shader.location.y - 200)
        tree.links.new(shader.outputs['BSDF'], combined.inputs[0])
        tree.links.new(translucent.outputs['BSDF'], combined.inputs[1])
        surface = combined.outputs['Shader']
        alpha = shader.inputs['Alpha']
        if alpha.is_linked or alpha.default_value < 1:
            # Cut the added back light with the same alpha test as the surface.
            clear = tree.nodes.new('ShaderNodeBsdfTransparent')
            clear.location = (shader.location.x + 320, shader.location.y - 420)
            mix = tree.nodes.new('ShaderNodeMixShader')
            mix.location = (shader.location.x + 560, shader.location.y - 200)
            if alpha.is_linked:
                tree.links.new(alpha.links[0].from_socket, mix.inputs['Fac'])
                tree.links.remove(alpha.links[0])
            else:
                mix.inputs['Fac'].default_value = alpha.default_value
            alpha.default_value = 1.0
            tree.links.new(clear.outputs['BSDF'], mix.inputs[1])
            tree.links.new(surface, mix.inputs[2])
            surface = mix.outputs['Shader']
        tree.links.new(surface, output.inputs['Surface'])
        thickness = output.inputs.get('Thickness')
        if thickness is not None and not thickness.is_linked:
            # EEVEE otherwise treats the card as a solid and passes on about a fifth of the back light.
            flat = tree.nodes.new('ShaderNodeValue')
            flat.label = "Source cards have no thickness"
            flat.location = (output.location.x - 200, output.location.y - 200)
            flat.outputs[0].default_value = 0.0
            tree.links.new(flat.outputs[0], thickness)
        material["mvm_transmission"] = "Source back-face transmission"
        adjusted += 1
    return adjusted


def prepare_take_images(cache, pack):
    """Verify retained file textures and reuse equivalent images from the asset cache."""
    duplicates = 0
    candidates = {}
    content = {}
    missing = []
    cache = cache.resolve() if cache is not None else None
    for image in list(bpy.data.images):
        if image.source != 'FILE' or not image.filepath or image.packed_file or image.is_multiview:
            continue
        path = Path(bpy.path.abspath(image.filepath, library=image.library))
        if image.users and not path.is_file():
            missing.append(str(path))
            continue
        if image.library:
            continue
        # Leave custom images alone. Converted cache PNGs are deterministic and include
        # the Source texture/export settings in their names.
        if (cache is not None and image.users and path.suffix.lower() == '.png'
                and not image.is_dirty and not image.use_fake_user and path.is_relative_to(cache)):
            # The converter names one texture after every material that uses it, so the
            # name says nothing; equal size, settings and content do.
            signature = (path.stat().st_size, image.colorspace_settings.name,
                         image.alpha_mode, image.use_view_as_render, image.use_half_precision)
            first = candidates.setdefault(signature, (path, image))
            if first[1] != image:
                if signature not in content:
                    with first[0].open('rb') as stream:
                        content[signature] = {hashlib.file_digest(stream, 'sha256').digest(): first[1]}
                with path.open('rb') as stream:
                    digest = hashlib.file_digest(stream, 'sha256').digest()
                canonical = content[signature].setdefault(digest, image)
                if canonical != image:
                    image.user_remap(canonical)
                    bpy.data.images.remove(image)
                    duplicates += 1
                    continue
        if not pack:
            image.filepath = str(path)
    if missing:
        examples = ', '.join(dict.fromkeys(missing[:3]))
        raise ValueError(f"The Blender scene uses {len(missing)} missing file textures: {examples}")
    return duplicates


def material_images(materials):
    """Every image the given materials sample, node groups included."""
    images, visited = set(), set()
    trees = [material.node_tree for material in materials if material.node_tree]
    while trees:
        tree = trees.pop()
        if tree in visited:
            continue
        visited.add(tree)
        for node in tree.nodes:
            if node.type in {'TEX_IMAGE', 'TEX_ENVIRONMENT'} and node.image:
                images.add(node.image)
            elif node.type == 'GROUP' and node.node_tree:
                trees.append(node.node_tree)
    return images


def limit_map_textures(map_objects, replayed_objects, limit, cache, pack):
    """Point oversized map textures at a copy no larger than limit on either side.

    Textures the players, weapons or hands also sample stay at full size, as do
    lighting atlases (float, or marked mvm_atlas). Source files are not modified.
    """
    def materials(objects):
        return {slot.material for obj in objects if obj.type == 'MESH' for slot in obj.material_slots if slot.material}

    kept = material_images(materials(replayed_objects))
    candidates = sorted((image for image in material_images(materials(map_objects)) - kept
                         if image.source == 'FILE' and image.filepath and not image.packed_file
                         and not image.is_dirty and "mvm_atlas" not in image), key=lambda image: image.name)
    folder = cache.resolve() / f"textures-{limit}"
    limited = 0
    for image in candidates:
        path = Path(bpy.path.abspath(image.filepath, library=image.library))
        if image.library or path.suffix.lower() != '.png' or not path.is_file():
            continue
        with path.open('rb') as stream:
            header = stream.read(25)
        # Only 8-bit PNGs: higher depths hold data a resave could round.
        if header[1:4] != b"PNG" or header[24] != 8:
            continue
        width, height = int.from_bytes(header[16:20]), int.from_bytes(header[20:24])
        if max(width, height) <= limit:
            continue
        info = path.stat()
        key = stamp_key([str(path), info.st_size, info.st_mtime_ns])
        smaller = folder / f"{path.stem}-{key}.png"
        if smaller.is_file():
            image.filepath = str(smaller)
            image.reload()
        else:
            factor = limit / max(width, height)
            image.scale(max(1, round(width * factor)), max(1, round(height * factor)))
            folder.mkdir(parents=True, exist_ok=True)
            staged = folder / f"{smaller.stem}.partial.png"
            image.filepath_raw = str(staged)
            image.file_format = 'PNG'
            image.save()
            staged.replace(smaller)
            image.filepath = str(smaller)
            image.reload()
        if pack:
            image.pack()
        limited += 1
    return limited


def source_sky_image(entry, package, converter, cache, gameinfo):
    sky = entry.get("properties", {}).get("skyname", {}).get("value", "")
    matched = re.search(r'"(materials/[\w./-]+\.vmat)"', sky)
    if not matched or '..' in Path(matched[1]).parts:
        raise ValueError("No valid Source sky material was recorded.")
    material = matched[1] + "_c"
    shared = gameinfo.with_name("pak01_dir.vpk")
    for source in (package, shared):
        result = subprocess.run([str(converter), "-i", str(source), "-f", material, "-b", "DATA"],
                                capture_output=True, encoding="utf-8", check=False)
        texture = re.search(r'm_name\s*=\s*"g_tSkyTexture0?"\s+m_pValue\s*=\s*resource:"([\w./-]+\.vtex)"',
                            result.stdout)
        if texture:
            break
    if not texture or '..' in Path(texture[1]).parts:
        raise ValueError(f"Could not resolve the HDR texture for {material}.")
    bias = re.search(r'm_name\s*=\s*"g_flBrightnessExposureBias"\s+m_flValue\s*=\s*([-+\d.eE]+)', result.stdout)
    strength = float(authored_property(entry, "brightnessscale", 1.0)) * 2 ** (float(bias[1]) if bias else 0.0)
    key = stamp_key([texture[1], *asset_input_stamp((package, shared, converter))])
    image = cache / f"sky-{key}.exr"
    if not image.is_file():
        with TemporaryDirectory(dir=cache, prefix="sky-export-") as directory:
            for source in (package, shared):
                command = [str(converter), "-i", str(source), "-d", "-f", texture[1] + "_c",
                           "-o", directory, "--quiet"]
                result = subprocess.run(command, capture_output=True, check=False)
                file = next(Path(directory).rglob("*.exr"), None)
                if result.returncode == 0 and file and file.stat().st_size:
                    file.replace(image)
                    break
    if not image.is_file():
        raise ValueError(f"Could not extract the HDR texture for {material}.")
    return image, strength


def add_map_sky_world(scene, metadata, package, converter, cache, gameinfo):
    sky = next((entry for entry in metadata.get("environment", ())
                if entry["kind"] == "env_sky" and not authored_property(entry, "startdisabled", False)), None)
    if sky is None:
        return
    path, strength = source_sky_image(sky, package, converter, cache, gameinfo)
    image = bpy.data.images.load(str(path), check_existing=True)
    if not image.size[1] or image.size[0] != 2 * image.size[1]:
        raise ValueError("The exported sky texture is not an equirectangular HDR image.")
    world = bpy.data.worlds.new(f"{metadata['map']} sky")
    world.use_nodes = True
    tree = world.node_tree
    background = next(node for node in tree.nodes if node.type == 'BACKGROUND')
    background.inputs["Strength"].default_value = strength
    coords = tree.nodes.new('ShaderNodeTexCoord')
    rotation = tree.nodes.new('ShaderNodeVectorRotate')
    rotation.rotation_type = 'AXIS_ANGLE'
    rotation.inputs['Axis'].default_value = (0, 0, 1)
    rotation.inputs['Angle'].default_value = math.radians(-90.0 - sky["angles"][1])
    env = tree.nodes.new('ShaderNodeTexEnvironment')
    env.image = image
    tree.links.new(coords.outputs['Generated'], rotation.inputs['Vector'])
    tree.links.new(rotation.outputs['Vector'], env.inputs['Vector'])
    tree.links.new(env.outputs['Color'], background.inputs['Color'])
    for node, x in ((coords, -680), (rotation, -470), (env, -250)):
        node.location = (x, 0)
    if scene.get("mvm_baked_lightmap_triangles"):
        use_sky_backdrop(world)
    scene.world = world
    scene["mvm_sky_file"], scene["mvm_sky_strength"] = str(path), strength
    print(f"SourceMVM: imported the authored HDR sky for {metadata['map']}.", flush=True)


def read_lightmap_minor(package, converter):
    """The world's compiled lightmap version, which selects how CS2 measures fog distance."""
    result = subprocess.run([str(converter), "-i", str(package), "-f", f"maps/{package.stem}/world.vwrld_c",
                             "-b", "DATA"], capture_output=True, encoding="utf-8", errors="replace", check=False)
    matched = re.search(r'm_worldLightingInfo\s*=\s*\{[^}]*?m_nLightmapGameVersionNumber\s*=\s*(\d+)', result.stdout)
    return int(matched[1]) if matched else None


def use_sky_backdrop(world):
    # The map lightmaps already contain the sky's diffuse contribution. Keep the
    # HDR environment visible and leave direct sun lighting to the authored lamp.
    tree = world.node_tree
    backdrop = next(node for node in tree.nodes if node.type == 'BACKGROUND')
    output = next(node for node in tree.nodes if node.type == 'OUTPUT_WORLD')
    world.sun_threshold = 0
    ray = tree.nodes.new('ShaderNodeLightPath')
    indirect = tree.nodes.new('ShaderNodeBackground')
    indirect.inputs['Strength'].default_value = 0
    mix = tree.nodes.new('ShaderNodeMixShader')
    tree.links.new(ray.outputs['Is Camera Ray'], mix.inputs[0])
    tree.links.new(indirect.outputs['Background'], mix.inputs[1])
    tree.links.new(backdrop.outputs['Background'], mix.inputs[2])
    tree.links.new(mix.outputs[0], output.inputs['Surface'])
    for node, position in ((ray, (-190, 260)), (indirect, (-10, 280)), (mix, (220, 180)), (output, (430, 180))):
        node.location = position


def add_map_skybox(scene, map_name, tool, converter, cache, gameinfo, map_package=None):
    """Place the map's authored 3D skybox. With `map_package`, also light it from its baked atlas."""
    result = subprocess.run([str(tool), "skybox", map_name, "--cs2", str(gameinfo.parent.parent.parent)],
                            capture_output=True, encoding="utf-8", check=False)
    if result.returncode:
        raise ValueError(result.stderr.strip() or f"Could not read the 3D skybox for {map_name}.")
    if not result.stdout.strip():
        return
    metadata = json.loads(result.stdout)
    resource = metadata["world"]
    package = (gameinfo.parent / (resource + '.vpk')).resolve()
    if not package.is_relative_to(gameinfo.parent.resolve()) or not package.is_file():
        raise ValueError(f"The authored 3D skybox package for {map_name} is unavailable on disk.")
    asset = convert_resource(package, resource + ".vmap_c", converter, cache, gameinfo)
    previous = set(bpy.data.objects)
    if 'FINISHED' not in bpy.ops.import_scene.gltf(filepath=str(asset), import_pack_images=False):
        raise ValueError(f"Blender could not import the 3D skybox for {map_name}.")
    imported = set(bpy.data.objects) - previous
    parent = take_collection(take_collection(scene.collection, "Map"), map_name)
    skybox = take_collection(parent, "3D skybox")
    anchor = bpy.data.objects.new("Skybox transform", None)
    skybox.objects.link(anchor)
    scale = metadata["scale"]
    anchor.scale = (scale,) * 3
    anchor.location = source_position(metadata["origin"]) - scale * source_position(metadata["camera"])
    for obj in imported:
        if obj.type == 'LIGHT':
            bpy.data.objects.remove(obj, do_unlink=True)
            continue
        if obj.parent is None:
            obj.parent = anchor
        skybox.objects.link(obj)
        for collection in list(obj.users_collection):
            if collection != skybox:
                collection.objects.unlink(obj)
    bpy.context.view_layer.update()
    scene["mvm_skybox_radius"] = max(((obj.matrix_world @ Vector(vertex)).length
                                     for obj in skybox.objects if obj.type == 'MESH'
                                     for vertex in obj.bound_box), default=0)
    print(f"SourceMVM: imported {len(skybox.objects) - 1} objects from the authored 3D skybox.", flush=True)
    if map_package is None:
        return
    try:
        paths = convert_baked_lighting(map_package, converter, tool, cache, gameinfo, skybox=resource)
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from blender_take_lightmaps import add_baked_irradiance
        meshes = [obj for obj in skybox.objects if obj.type == 'MESH']
        lit = add_baked_irradiance(scene, *paths, objects=meshes, frame=anchor.matrix_world.inverted())
        print(f"SourceMVM: transferred the 3D skybox's baked irradiance to {lit} triangles.", flush=True)
    except (OSError, RuntimeError, ValueError) as error:
        print(f"SourceMVM: 3D skybox baked lighting unavailable: {error}", flush=True)


def add_authored_lights(scene, metadata, baked=False):
    lighting = take_collection(scene.collection, "Lighting")
    collection = take_collection(lighting, "Authored map lights")
    collection.hide_render = baked
    collection.hide_viewport = baked
    imported = 0
    for entry in metadata["lights"]:
        kind = entry["kind"]
        if kind not in {"light_environment", "light_point", "light_omni", "light_omni2", "light_spot",
                        "light_rect", "light_barn", "light_ortho"}:
            continue
        if kind == "light_environment" and any(obj.type == 'LIGHT' and obj.data.type == 'SUN' for obj in scene.objects):
            continue  # Source 2 Viewer already converts the authored directional light.
        if entry.get("directLight") == 0 or authored_property(entry, "startdisabled", False) in (True, "1"):
            continue
        if authored_property(entry, "enabled", True) in (False, "0"):
            continue
        lumens = entry.get("brightnessLumens") or 0
        brightness = entry.get("brightness") or 0
        if kind != "light_environment" and lumens <= 0:
            continue
        light_type = {"light_environment": 'SUN', "light_spot": 'SPOT', "light_rect": 'AREA', "light_barn": 'AREA',
                      "light_ortho": 'AREA'}.get(kind, 'POINT')
        name = authored_property(entry, "targetname", "") or f"{kind} {imported + 1}"
        light = bpy.data.lights.new(name, light_type)
        # Convert authored color to scene-linear RGB. The luminance conversion is an
        # approximation because Blender and Source use different photometric calibrations.
        srgb = tuple(component / 255 for component in entry["color"])
        light.color = tuple(value / 12.92 if value < 0.04045 else ((value + 0.055) / 1.055) ** 2.4 for value in srgb)
        brightness_scale = entry.get("brightnessScale")
        light.energy = (brightness if light_type == 'SUN' else lumens / 683) * (1 if brightness_scale is None else brightness_scale)
        light.use_shadow = authored_property(entry, "castshadows", 1) not in (False, "0")
        if light_type != 'SUN' and entry.get("range", 0) > 0:
            light.use_custom_distance = True
            light.cutoff_distance = entry["range"] * SOURCE_UNIT
        if light_type == 'AREA':
            width, height, _ = authored_property(entry, "size_params", (1, 1, 0))
            light.shape = 'RECTANGLE'
            light.size, light.size_y = max(0.001, width * SOURCE_UNIT), max(0.001, height * SOURCE_UNIT)
        elif light_type == 'SPOT':
            outer = max(1, float(authored_property(entry, "outerconeangle", 45)))
            inner = float(authored_property(entry, "innerconeangle", 0))
            light.spot_size = math.radians(min(179, 2 * outer))
            light.spot_blend = max(0, min(1, 1 - inner / outer))
        obj = bpy.data.objects.new(name, light)
        collection.objects.link(obj)
        pose = camera_frame(0, (*entry["origin"], *entry["angles"], 90), 1)
        obj.matrix_world = Matrix.Translation(pose.position) @ pose.rotation.to_4x4()
        obj["source_light"] = entry["identity"]
        obj["source_kind"] = kind
        imported += 1
    scene["mvm_authored_light_count"] = imported


def load_map(path):
    if path.suffix.lower() == ".blend":
        bpy.ops.wm.open_mainfile(filepath=str(path), load_ui=False, use_scripts=False)
    else:
        bpy.ops.wm.read_factory_settings(use_empty=True)
        if 'FINISHED' not in bpy.ops.import_scene.gltf(filepath=str(path), import_pack_images=False):
            raise ValueError(f"Could not import {path}.")
    scene = bpy.context.scene
    if any(collection.library for collection in scene.collection.children_recursive):
        raise ValueError("Use a local map scene with editable collections. Append linked collections first.")
    scene.unit_settings.system = 'METRIC'
    scene.unit_settings.scale_length = 1.0
    bpy.context.view_layer.update()
    return scene


def load_cached_map(asset):
    version = "-".join(str(component) for component in bpy.app.version[:2])
    prepared = asset.with_name(f"{asset.stem}-blender-{version}.blend")
    if prepared.is_file():
        return load_map(prepared)
    scene = load_map(asset)
    # Save the expensive glTF import once. Takes still crop their own working copy.
    with TemporaryDirectory(dir=asset.parent, prefix="blender-map-") as directory:
        staged = Path(directory) / prepared.name
        if 'FINISHED' not in bpy.ops.wm.save_as_mainfile(filepath=str(staged), copy=True, compress=True,
                                                          relative_remap=False):
            raise ValueError(f"Blender could not cache the converted map {asset.name}.")
        try:
            staged.replace(prepared)
        except PermissionError:
            if not prepared.is_file():
                raise
    return scene


def mesh_bounds(obj, depsgraph):
    evaluated = obj.evaluated_get(depsgraph)
    box = evaluated.bound_box
    if not evaluated.data.vertices or all(vertex[:] == (-1, -1, -1) for vertex in box):
        return None
    return Bounds.enclosing(evaluated.matrix_world @ Vector(vertex) for vertex in box)


def crop_map(scene, frames, route_regions, keep_collections, full_map, distance, padding):
    objects = list(scene.objects)
    meshes = {obj for obj in objects if obj.type == 'MESH'}
    if not meshes:
        raise ValueError("The map scene contains no meshes.")
    faces_before = sum(len(obj.data.polygons) for obj in meshes)
    if full_map:
        return len(meshes), len(meshes), faces_before, faces_before

    # A prepared map can explicitly preserve distant sky meshes and other dependencies.
    keep = set()
    for name in keep_collections:
        collection = bpy.data.collections.get(name)
        if collection is None:
            raise ValueError(f"Map collection {name!r} does not exist.")
        keep.update(collection.all_objects)
    depsgraph = bpy.context.evaluated_depsgraph_get()
    bounds_by_object = {obj: mesh_bounds(obj, depsgraph) for obj in meshes}
    if distance is None:
        extents = [point for bounds in bounds_by_object.values() if bounds is not None
                   for point in (bounds.low, bounds.high)]
        extents.extend(frame.position for frame in frames)
        envelope = Bounds.enclosing(extents)
        distance = max(1.0, (envelope.high - envelope.low).length)
    camera_regions = [CameraRegion.from_frame(frame, distance, padding) for frame in frames]
    regions = (*camera_regions, *route_regions)
    for obj in objects:
        if obj.type == 'MESH' and obj not in keep:
            bounds = bounds_by_object[obj]
            if bounds is None or any(region.intersects(bounds) for region in regions):
                keep.add(obj)
        elif obj.type not in {'MESH', 'EMPTY', 'CAMERA'} or obj.instance_collection:
            # Preserve lights, curves, volumes, and collection instances.
            keep.add(obj)

    # Keep hierarchy and modifier/constraint dependencies for every retained object.
    pending = list(keep)
    while pending:
        obj = pending.pop()
        dependencies = [obj.parent]
        for component in (*obj.modifiers, *obj.constraints):
            dependencies.extend(getattr(component, prop.identifier) for prop in component.bl_rna.properties
                                if prop.type == 'POINTER' and prop.fixed_type.identifier == 'Object')
        for dependency in dependencies:
            if dependency is not None and dependency not in keep:
                keep.add(dependency)
                pending.append(dependency)

    retained = meshes & keep
    if not retained:
        raise ValueError("The crop found no map meshes. Check the map, coordinate system, and crop distance.")
    stats = (len(retained), len(meshes), sum(len(obj.data.polygons) for obj in retained), faces_before)
    # Work in the copy loaded by this Blender process. Other scenes may share an object.
    scene_collections = [scene.collection, *scene.collection.children_recursive]
    for collection in scene_collections:
        for obj in list(collection.objects):
            if obj not in keep:
                collection.objects.unlink(obj)
    bpy.data.orphans_purge(do_recursive=True)
    return stats


def add_camera(scene, frames, manifest, distance, first_person=False):
    name = "Viewmodel camera" if first_person else "POV camera"
    camera_data = bpy.data.cameras.new(name)
    camera = bpy.data.objects.new(name, camera_data)
    cameras = take_collection(scene.collection, "First-person camera" if first_person else "Cameras")
    cameras.objects.link(camera)
    scene.camera = camera
    camera.rotation_mode = 'QUATERNION'
    camera_data.sensor_fit = 'HORIZONTAL'
    radius = scene.get("mvm_skybox_radius", 0)
    camera_data.clip_end = max(1000.0, distance, radius + max(frame.position.length for frame in frames))
    scene.render.fps = manifest["outputFps"]
    scene.render.fps_base = 1.0
    scene.render.resolution_x = manifest["width"]
    scene.render.resolution_y = manifest["height"]
    scene.render.resolution_percentage = 100
    scene.render.pixel_aspect_x = scene.render.pixel_aspect_y = 1.0
    scene.frame_start = 1
    scene.frame_end = len(frames)
    previous = None
    animate_shift = any(sample.shift_x or sample.shift_y for sample in frames)
    for index, frame in enumerate(frames, 1):
        camera.location = frame.position
        rotation = frame.rotation.to_quaternion()
        if previous is not None and previous.dot(rotation) < 0:
            rotation.negate()
        camera.rotation_quaternion = previous = rotation
        camera_data.lens = camera_data.sensor_width / (2 * frame.horizontal_slope)
        camera_data.shift_x = frame.shift_x
        camera_data.shift_y = frame.shift_y
        camera.keyframe_insert(data_path="location", frame=index)
        camera.keyframe_insert(data_path="rotation_quaternion", frame=index)
        camera_data.keyframe_insert(data_path="lens", frame=index)
        if animate_shift:
            camera_data.keyframe_insert(data_path="shift_x", frame=index)
            camera_data.keyframe_insert(data_path="shift_y", frame=index)
    for animated in (camera, camera_data):
        set_key_interpolation(animated)
    scene.frame_set(1)


def configure_playback(scene):
    scene.sync_mode = 'FRAME_DROP'
    for area in bpy.context.window.screen.areas:
        if area.type == 'VIEW_3D':
            viewport = area.spaces.active
            viewport.region_3d.view_perspective = 'CAMERA'
            viewport.shading.type = 'SOLID'
            viewport.shading.color_type = 'MATERIAL'
            viewport.overlay.show_overlays = False


def set_key_interpolation(animated):
    animation = animated.animation_data
    if animation is None or animation.action is None:
        return
    for layer in animation.action.layers:
        for strip in layer.strips:
            for curve in strip.channelbag(animation.action_slot).fcurves:
                mode = 'CONSTANT' if curve.data_path in ('hide_render', 'hide_viewport') else 'LINEAR'
                for key in curve.keyframe_points:
                    key.interpolation = mode


def scene_transform(values, bone=False):
    if len(values) != 8 or not all(math.isfinite(component) for component in values):
        raise ValueError("The scene contains an invalid model transform.")
    x, y, z, qx, qy, qz, qw, scale = values
    orientation = SOURCE_TO_BLENDER @ Quaternion((qw, qx, qy, qz)).normalized().to_matrix()
    if not bone:
        orientation = orientation @ SOURCE_TO_BLENDER.transposed()
    # VRF rotates the skeleton roots into glTF space. Blender's BLENDER bone orientation
    # restores the local bone axes after glTF's Y-up conversion. Object roots are conjugated
    # because their mesh vertices are already in Blender's world basis.
    return Matrix.LocRotScale(source_position((x, y, z)), orientation.to_quaternion(), Vector((scale,) * 3))


def import_model(file):
    before = set(bpy.data.objects)
    result = bpy.ops.import_scene.gltf(filepath=str(file), import_pack_images=False, bone_heuristic='BLENDER',
                                      disable_bone_shape=True)
    if 'FINISHED' not in result:
        raise ValueError(f"Could not read the model {file.name}.")
    bpy.context.view_layer.update()
    return [obj for obj in bpy.context.scene.objects if obj not in before]


def load_cached_model(file):
    version = "-".join(str(component) for component in bpy.app.version[:2])
    key = stamp_key(asset_input_stamp((file,)))
    prepared = file.with_name(f"{file.stem}-model-blender-{version}-{key}.blend")
    name = "SourceMVM replay model template"
    if prepared.is_file():
        try:
            with bpy.data.libraries.load(str(prepared), link=False) as (source, destination):
                destination.collections = [name] if name in source.collections else []
            template = next((collection for collection in destination.collections if collection is not None), None)
            if template is not None:
                objects = list(template.objects)
                scene = bpy.context.scene
                for obj in objects:
                    scene.collection.objects.link(obj)
                bpy.data.collections.remove(template)
                if objects:
                    return objects
        except (OSError, RuntimeError) as error:
            print(f"SourceMVM: rebuilding the cached Blender model for {file.name}: {error}", flush=True)

    objects = import_model(file)
    if objects:
        template = bpy.data.collections.new(name)
        for obj in objects:
            template.objects.link(obj)
        try:
            with TemporaryDirectory(dir=file.parent, prefix="blender-model-") as directory:
                staged = Path(directory) / prepared.name
                bpy.data.libraries.write(str(staged), {template}, path_remap='ABSOLUTE', fake_user=True, compress=True)
                staged.replace(prepared)
        except (OSError, RuntimeError) as error:
            if not prepared.is_file():
                print(f"SourceMVM: could not cache the Blender model for {file.name}: {error}", flush=True)
        finally:
            bpy.data.collections.remove(template)
    return objects


def model_variants(package, converter, resource, mask, cache, inspected):
    signature = [*asset_input_stamp((package, converter)), (resource, mask)]
    index = cache / "model-variants" / (stamp_key(signature) + ".json")
    try:
        cached = json.loads(index.read_text(encoding="utf-8"))
        if isinstance(cached, list) and all(isinstance(name, str) for name in cached):
            return tuple(cached)
    except (FileNotFoundError, json.JSONDecodeError):
        pass

    key = (package, resource)
    if key not in inspected:
        data = inspect_model_block(package, resource, converter, 'DATA')
        if not re.search(r'\bm_modelSkeleton\s*=', data):
            raise ValueError(f"{resource} is not present in {package.name}.")
        inspected[key] = (data, inspect_model_block(package, resource, converter, 'CTRL'))
    meshes = mesh_variant(*inspected[key], mask)
    index.parent.mkdir(parents=True, exist_ok=True)
    with NamedTemporaryFile(dir=index.parent, suffix=".tmp", delete=False, mode='w', encoding="utf-8") as stream:
        staged_index = Path(stream.name)
        json.dump(meshes, stream)
    try:
        staged_index.replace(index)
    finally:
        staged_index.unlink(missing_ok=True)
    return meshes


def load_models(assets, map_package, converter, cache, gameinfo):
    templates = {}
    packages = [gameinfo.with_name("pak01_dir.vpk")]
    if map_package.suffix.lower() == '.vpk':
        packages.append(map_package)
    variants = {(model_resource(asset["model"]), int(asset["meshMask"])) for asset in assets.values()}
    inspected = {}
    for resource, mask in sorted(variants):
        for package in packages:
            if not package.is_file():
                continue
            try:
                meshes = model_variants(package, converter, resource, mask, cache, inspected)
                file = convert_resource(package, resource, converter, cache, gameinfo, meshes)
            except ValueError:
                continue
            templates[resource, mask] = load_cached_model(file)
            break
        if not templates.get((resource, mask)):
            raise ValueError(f"Unable to resolve the recorded model {resource} with mesh mask {mask} in the installed game.")
    bpy.context.view_layer.update()
    return templates


def add_map_clutter(scene, map_name, package, converter, cache, gameinfo, frames, route_regions, full_map, padding):
    """Place the compiled grass, leaves and debris that the glTF map conversion leaves out."""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from blender_take_clutter import drawn_instances, import_clutter, read_clutter
    key = stamp_key(asset_input_stamp((package, converter)))
    objects = read_clutter(package, converter, cache / "clutter" / f"{package.stem}-{key}.json")
    if not objects:
        return 0, 0

    def load(path):
        resource = model_resource(path)
        templates = load_cached_model(convert_resource(package, resource, converter, cache, gameinfo))
        bpy.context.view_layer.update()
        return templates

    cameras = [(frame.position, frame.rotation, frame.horizontal_slope, frame.vertical_slope) for frame in frames]

    def select(centers, radii, tiles, end_cull_size):
        return drawn_instances(centers, radii, tiles, end_cull_size, cameras, padding, route_regions)

    collection = take_collection(take_collection(take_collection(scene.collection, "Map"), map_name), "Grass and debris")
    counts = import_clutter(collection, objects, load, scene_transform, None if full_map else select)
    if scene.get("mvm_baked_lightmap_triangles"):
        from blender_take_lightmaps import light_instances_from_ground
        materials = {slot.material for obj in collection.all_objects for slot in obj.material_slots if slot.material}
        materials.update(slot.material for template in collection.children_recursive for obj in template.objects
                         for slot in obj.material_slots if slot.material)
        light_instances_from_ground(scene, [obj for obj in collection.objects if "source_instances" in obj], materials)
    return counts


def create_model_instance(collection, template, entity, asset):
    label = ' '.join(entity.get("label", "").split())
    name = label or Path(asset["model"]).stem.replace('_', ' ')
    root = bpy.data.objects.new(name, None)
    root.rotation_mode = 'QUATERNION'
    root["source_model"] = asset["model"]
    root["source_mesh_mask"] = asset["meshMask"]
    root["source_entity_handle"] = str(entity["handle"])
    root["source_role"] = entity["role"]
    collection.objects.link(root)
    copies = {obj: obj.copy() for obj in template}
    armatures = []
    for obj, copied in copies.items():
        copied.animation_data_clear()
        copied.parent = copies.get(obj.parent, root)
        collection.objects.link(copied)
        for modifier in copied.modifiers:
            if modifier.type == 'ARMATURE' and modifier.object in copies:
                modifier.object = copies[modifier.object]
        if copied.type == 'ARMATURE':
            armatures.append((copied, obj.matrix_world.copy()))
    return root, armatures, list(copies.values())


def key_transform(obj, transform, frame, previous):
    position, orientation, scale = transform.decompose()
    prior = previous.get(obj)
    if prior is not None and orientation.dot(prior[2]) < 0:
        orientation.negate()
    values = (position, orientation, scale)
    if prior is not None and values == prior[1:4]:
        previous[obj] = (frame, *values, prior[4])
        return

    def insert(at, components):
        obj.location, obj.rotation_quaternion, obj.scale = components
        for channel in ('location', 'rotation_quaternion', 'scale'):
            obj.keyframe_insert(data_path=channel, frame=at)

    # A stationary run only needs both ends when a later sample moves.
    if prior is not None and prior[0] != prior[4]:
        insert(prior[0], prior[1:4])
    insert(frame, values)
    previous[obj] = (frame, *values, frame)


def key_pose(armature, inverse_armature, source_bones, frame, previous):
    # Iterate in hierarchy order so each child can use its parent's evaluated matrix directly.
    def key_bone(bone, parent_matrix):
        rest = bone.bone.matrix_local
        parent = {} if bone.parent is None else {
            "parent_matrix": parent_matrix, "parent_matrix_local": bone.parent.bone.matrix_local,
        }
        source = source_bones.get(bone.name)
        if source:
            target = inverse_armature @ scene_transform(source, bone=True)
            basis = bone.bone.convert_local_to_pose(target, rest, invert=True, **parent)
            bone.rotation_mode = 'QUATERNION'
            key_transform(bone, basis, frame, previous)
        else:
            target = bone.bone.convert_local_to_pose(bone.matrix_basis, rest, **parent)
        for child in bone.children:
            key_bone(child, target)

    for bone in armature.pose.bones:
        if not bone.parent:
            key_bone(bone, None)


def composite_viewmodel(scene, viewmodel):
    if scene.compositing_node_group is not None:
        return
    tree = bpy.data.node_groups.new("Replay world and first person", 'CompositorNodeTree')
    tree.interface.new_socket(name="Image", in_out='OUTPUT', socket_type='NodeSocketColor')
    scene.compositing_node_group = tree
    world = tree.nodes.new('CompositorNodeRLayers')
    world.label = "Replay world"
    world.location = (-320, 120)
    foreground = tree.nodes.new('CompositorNodeRLayers')
    foreground.scene = viewmodel
    foreground.label = "First-person projection"
    foreground.location = (-320, -80)
    alpha = tree.nodes.new('CompositorNodeAlphaOver')
    output = tree.nodes.new('NodeGroupOutput')
    output.location = (220, 0)
    tree.links.new(world.outputs['Image'], alpha.inputs['Background'])
    tree.links.new(foreground.outputs['Image'], alpha.inputs['Foreground'])
    tree.links.new(alpha.outputs['Image'], output.inputs['Image'])


def visibility_transitions(visible, last_frame):
    """Convert the frames an instance was captured into constant visibility keys."""
    if not visible:
        return [(1, False)]
    transitions = [(1, visible[0] == 1)]
    if visible[0] != 1:
        transitions.append((visible[0], True))
    for previous, current in zip(visible, visible[1:]):
        if current > previous + 1:
            transitions.extend(((previous + 1, False), (current, True)))
    if visible[-1] < last_frame:
        transitions.append((visible[-1] + 1, False))
    return transitions


def import_animation(scene, frames, manifest, rows, assets, templates, distance):
    if not assets:
        return
    view_layer = None
    if any(entity["role"].startswith("view") for row in rows for entity in row["entities"]):
        view_layer = bpy.data.scenes.new("First-person models")
        view_layer.render.film_transparent = True
        view_layer.render.engine = scene.render.engine
        view_layer.world = scene.world
        lights = [obj for obj in scene.objects if obj.type == 'LIGHT']
        if lights:
            lighting = take_collection(view_layer.collection, "Viewmodel lighting")
            for light in lights:
                lighting.objects.link(light)
        aspect = manifest["width"] / manifest["height"]
        view_frames = [rendered_viewmodel_camera(frame, row, aspect) for frame, row in zip(frames, rows)]
        add_camera(view_layer, view_frames, manifest, distance, first_person=True)
        view_layer.camera.data.clip_start = 0.001
        composite_viewmodel(scene, view_layer)

    instances = {}
    for frame_number, row in enumerate(rows, 1):
        for entity in row["entities"]:
            role = entity["role"]
            key = (entity["handle"], entity["asset"], role)
            asset = assets[entity["asset"]]
            if key not in instances:
                if role.startswith("view"):
                    parent = take_collection(view_layer.collection, "Viewmodel")
                    category = {"viewWeapon": "Held weapons", "viewArms": "Arms", "viewAttachment": "Gloves and attachments"}
                    collection = take_collection(parent, category.get(role, "Other attachments"))
                elif role == "player":
                    collection = take_collection(scene.collection, "Players")
                elif role in {"weapon", "droppedWeapon"}:
                    parent = take_collection(scene.collection, "Weapons")
                    collection = take_collection(parent, "Carried" if role == "weapon" else "Dropped")
                else:
                    parent = take_collection(scene.collection, "Entities")
                    collection = take_collection(parent, {"projectile": "Grenade projectiles", "plantedBomb": "Bomb"}.get(role, "Other entities"))
                template = templates[model_resource(asset["model"]), int(asset["meshMask"])]
                instance = create_model_instance(collection, template, entity, asset)
                instances[key] = (*instance, [], {})
            root, armatures, _, visible, previous = instances[key]
            visible.append(frame_number)
            transform = scene_transform(entity["world"])
            key_transform(root, transform, frame_number, previous)
            if entity["bones"]:
                source_bones = dict(zip(asset["bones"], entity["bones"]))
                for armature, relative in armatures:
                    key_pose(armature, (transform @ relative).inverted_safe(), source_bones, frame_number, previous)

    for root, armatures, objects, visible, _ in instances.values():
        transitions = visibility_transitions(visible, len(rows))
        for obj in objects:
            for frame_number, shown in transitions:
                obj.hide_render = obj.hide_viewport = not shown
                obj.keyframe_insert(data_path="hide_render", frame=frame_number)
                obj.keyframe_insert(data_path="hide_viewport", frame=frame_number)
            set_key_interpolation(obj)
        set_key_interpolation(root)

    for template in templates.values():
        for obj in reversed(template):
            bpy.data.objects.remove(obj, do_unlink=True)
    if view_layer is not None:
        bpy.context.window.scene = view_layer
        view_layer.frame_set(1)
        bpy.context.window.scene = scene
    scene.frame_set(1)
    return view_layer


def event_cue(collection, frame, event, transform, label):
    cue = bpy.data.objects.new(f"{label} at frame {frame}", None)
    cue.empty_display_type = 'CIRCLE'
    cue.empty_display_size = 0.15
    cue.matrix_world = transform
    cue["mvm_frame"] = frame
    for field in ("kind", "eventTick", "userid", "attacker", "entityid", "definition"):
        if field in event:
            cue["mvm_" + field] = event[field]
    collection.objects.link(cue)
    if frame > 1:
        cue.hide_viewport = True
        cue.keyframe_insert(data_path="hide_viewport", frame=1)
    cue.hide_viewport = False
    cue.keyframe_insert(data_path="hide_viewport", frame=frame)
    cue.hide_viewport = True
    cue.keyframe_insert(data_path="hide_viewport", frame=frame + 1)
    set_key_interpolation(cue)


def add_event_cues(scene, rows, viewmodel=None):
    for frame, row in enumerate(rows, 1):
        for event in row.get("events", ()):
            kind = event["kind"]
            if kind in {"weapon_fire", "weapon_reload", "hegrenade_detonate", "smokegrenade_detonate", "player_death"}:
                scene.timeline_markers.new(event.get("weapon") or kind.replace('_', ' '), frame=frame)
            target = scene
            label = kind
            if "position" in event:
                transform = Matrix.Translation(source_position(event["position"]))
            elif viewmodel is not None and kind == "particle_spawn" and event.get("firstPerson"):
                label = Path(event["definition"]).stem
                muzzle = next((entity.get("muzzle") for entity in row["entities"]
                               if entity["role"] == "viewWeapon"), None)
                if 'muzzle' not in label or not muzzle:
                    continue
                transform = scene_transform(muzzle)
                target = viewmodel
                viewmodel.timeline_markers.new(label, frame=frame)
            else:
                continue
            if target == viewmodel:
                parent = take_collection(target.collection, "First-person effects")
                cue_group = "Muzzle flash cues"
            else:
                effects = take_collection(target.collection, "Effects")
                parent = take_collection(effects, "World event cues")
                if kind == "bullet_impact":
                    cue_group = "Bullet impacts"
                elif kind.startswith(('smokegrenade_', 'hegrenade_', 'decoy_', 'flashbang_', 'inferno_')):
                    cue_group = "Grenade effects"
                else:
                    cue_group = "Other world events"
            event_cue(take_collection(parent, cue_group), frame, event, transform, label)


def stream_movie(take, manifest, stream_type, elements):
    stream = next((stream for stream in manifest.get("streams", ())
                   if stream.get("type") == stream_type and stream.get("elements") == elements), None)
    if not stream or "file" not in stream:
        return None
    video = (take / stream["file"].replace('\\', '/')).resolve()
    if not video.is_relative_to(take.resolve()) or not video.is_file():
        raise ValueError(f"The recorded CS2 {stream_type} pass is missing from the take folder.")
    return video


def compositor_movie(tree, file, label, first_frame, last_frame, location, data=False):
    movie = tree.nodes.new('CompositorNodeMovieClip')
    movie.clip = bpy.data.movieclips.load(str(file))
    if movie.clip.frame_duration < first_frame + last_frame:
        raise ValueError(f"The recorded CS2 {label} movie ends before the take's final frame.")
    movie.clip.frame_start = 1 - first_frame
    if data:
        movie.clip.colorspace_settings.name = 'Non-Color'
    movie.label = label
    movie.location = location
    scale = tree.nodes.new('CompositorNodeScale')
    scale.location = (location[0] + 200, location[1])
    scale.inputs['Type'].default_value = 'Render Size'
    tree.links.new(movie.outputs['Image'], scale.inputs['Image'])
    return scale.outputs['Image']


def drive_capture_switch(switch, controls, name, description):
    controls[name] = True
    controls.id_properties_ui(name).update(description=description)
    state = switch.inputs['Switch']
    state.default_value = True
    driver = state.driver_add('default_value').driver
    driver.type = 'AVERAGE'
    target = driver.variables.new()
    target.type = 'SINGLE_PROP'
    target.targets[0].id = controls
    target.targets[0].data_path = f'["{name}"]'


def add_capture_controls(scene, viewmodel_switch, effect_switch):
    controls = bpy.data.objects.new("Native capture controls", None)
    controls.empty_display_size = 0.05
    controls.hide_render = True
    effects = take_collection(scene.collection, "Effects")
    effects.objects.link(controls)
    drive_capture_switch(viewmodel_switch, controls, "Captured viewmodel",
                         "Use CS2's original weapon, hands and gloves at the recorded camera")
    if effect_switch is not None:
        drive_capture_switch(effect_switch, controls, "Captured effects",
                             "Composite the visible CS2 effects at the recorded camera")


def add_native_viewmodel_overlay(scene, beauty, matte, clean, first_frame, smoke_opacity=None):
    """Provide an optional screen-space layer using the original rendered gun matte."""
    tree = scene.compositing_node_group
    alpha = next((node for node in tree.nodes if node.type == 'ALPHAOVER'), None) if tree else None
    if alpha is None or not alpha.inputs['Foreground'].links:
        raise ValueError("The native overlay requires the replay's editable viewmodel compositor.")
    editable = alpha.inputs['Foreground'].links[0].from_socket
    end = scene.frame_end
    color = compositor_movie(tree, beauty, "CS2 beauty capture", first_frame, end, (-900, -160))
    gun_mask = compositor_movie(tree, matte, "CS2 gun matte", first_frame, end, (-900, -340), data=True)
    mask = tree.nodes.new('CompositorNodeSetAlpha')
    mask.label = "Native viewmodel colour"
    mask.location = (-500, -260)
    tree.links.new(color, mask.inputs['Image'])
    tree.links.new(gun_mask, mask.inputs['Alpha'])
    # Beauty is opaque, so applying the matte replaces its effective alpha.
    choice = tree.nodes.new('CompositorNodeSwitch')
    choice.label = "Use the native overlay at the captured camera"
    choice.location = (-220, -80)
    tree.links.new(editable, choice.inputs['Off'])
    tree.links.new(mask.outputs['Image'], choice.inputs['On'])
    tree.links.new(choice.outputs['Image'], alpha.inputs['Foreground'])
    effect_switch = (add_native_effects(tree, alpha, color, clean, first_frame, end, smoke_opacity)
                     if clean is not None else None)
    add_capture_controls(scene, choice, effect_switch)
    scene.render.compositor_device = 'CPU'
    scene.view_settings.view_transform = 'Standard'


def add_native_effects(tree, alpha, beauty, clean, first_frame, last_frame, smoke_opacity=None):
    plate = compositor_movie(tree, clean, "Same frame without effects", first_frame, last_frame, (-900, 160))
    difference = tree.nodes.new('ShaderNodeVectorMath')
    difference.operation = 'SUBTRACT'
    difference.label = "CS2 effects colour difference"
    difference.location = (-500, 230)
    tree.links.new(beauty, difference.inputs[0])
    tree.links.new(plate, difference.inputs[1])
    world = alpha.inputs['Background'].links[0].from_socket
    base = world
    if smoke_opacity is not None:
        sequence = tree.nodes.new('CompositorNodeImage')
        sequence.image = bpy.data.images.load(str(smoke_opacity))
        sequence.image.source = 'SEQUENCE'
        sequence.image.colorspace_settings.name = 'Non-Color'
        sequence.frame_start = 1
        sequence.frame_duration = last_frame
        sequence.use_auto_refresh = True
        sequence.label = "Projected smoke opacity"
        sequence.location = (-900, 660)
        opacity = tree.nodes.new('CompositorNodeScale')
        opacity.inputs['Type'].default_value = 'Render Size'
        opacity.location = (-710, 660)
        tree.links.new(sequence.outputs['Image'], opacity.inputs['Image'])
        change = tree.nodes.new('ShaderNodeVectorMath')
        change.operation = 'LENGTH'
        change.location = (-510, 480)
        tree.links.new(difference.outputs['Vector'], change.inputs[0])
        confidence = tree.nodes.new('ShaderNodeMath')
        confidence.operation = 'MULTIPLY_ADD'
        confidence.label = "Visible changes in the native plates"
        confidence.inputs[1].default_value = 1 / 0.027
        confidence.inputs[2].default_value = -0.008 / 0.027
        confidence.use_clamp = True
        confidence.location = (-310, 520)
        tree.links.new(change.outputs['Value'], confidence.inputs[0])
        weight = tree.nodes.new('ShaderNodeMath')
        weight.operation = 'MULTIPLY'
        weight.location = (-120, 640)
        tree.links.new(opacity.outputs['Image'], weight.inputs[0])
        tree.links.new(confidence.outputs[0], weight.inputs[1])
        # When smoke is opaque, the captured clean background must cancel out.
        # Mix only the background term so additive effects still use the signed delta.
        blend = tree.nodes.new('ShaderNodeMixRGB')
        blend.label = "Attenuate the background behind captured smoke"
        blend.location = (70, 540)
        tree.links.new(weight.outputs[0], blend.inputs[0])
        tree.links.new(world, blend.inputs[1])
        tree.links.new(plate, blend.inputs[2])
        base = blend.outputs[0]
    composite = tree.nodes.new('ShaderNodeVectorMath')
    composite.operation = 'ADD'
    composite.label = "Apply the difference to Blender's world"
    composite.location = (-310, 320)
    tree.links.new(base, composite.inputs[0])
    tree.links.new(difference.outputs['Vector'], composite.inputs[1])
    choice = tree.nodes.new('CompositorNodeSwitch')
    choice.label = "Use captured effects at the recorded camera"
    choice.location = (-100, 260)
    tree.links.new(world, choice.inputs['Off'])
    tree.links.new(composite.outputs['Vector'], choice.inputs['On'])
    tree.links.new(choice.outputs['Image'], alpha.inputs['Background'])
    return choice


def add_capture_reference(take, manifest, frames):
    """Link the real CS2 beauty capture for frame-by-frame comparisons."""
    video = stream_movie(take, manifest, "beauty", "all")
    if video is None:
        return
    reference = bpy.data.scenes.new("CS2 replay reference")
    reference.render.fps = manifest["outputFps"]
    reference.render.resolution_x = manifest["width"]
    reference.render.resolution_y = manifest["height"]
    reference.render.resolution_percentage = 100
    reference.view_settings.view_transform = 'Standard'
    reference.frame_start, reference.frame_end = 1, len(frames)
    editor = reference.sequence_editor_create()
    strip = editor.strips.new_movie("CS2 beauty capture", str(video), channel=1,
                                   frame_start=1 - frames[0].index)
    if strip.frame_final_end < len(frames) + 1:
        raise ValueError("The CS2 reference movie ends before the take's final frame.")
    strip.frame_final_start = 1
    strip.frame_final_end = len(frames) + 1
    audio = take.resolve() / "audio.wav"
    if audio.is_file():
        sound = editor.strips.new_sound("CS2 replay audio", str(audio), channel=2,
                                        frame_start=1 - frames[0].index)
        if sound.frame_final_end <= 1:
            editor.strips.remove(sound)
        else:
            sound.frame_final_start = 1
            sound.frame_final_end = min(sound.frame_final_end, len(frames) + 1)
    reference.frame_set(1)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--take", type=Path, required=True, help="Folder with manifest.json and frames.csv")
    parser.add_argument("--map", type=Path, help="Map asset override for the map recorded in the take")
    parser.add_argument("--vrf", type=Path, help="Path to Source2Viewer-CLI.exe for .vpk input")
    parser.add_argument("--cache", type=Path, help="Map conversion cache folder for .vpk input")
    parser.add_argument("--gameinfo", type=Path, help="Installed CS2 gameinfo.gi, if outside the VPK's game folder")
    authored = parser.add_mutually_exclusive_group()
    authored.add_argument("--map-lights", type=Path, help="MapDataTool authored entities JSON")
    authored.add_argument("--map-data-tool", type=Path, help="MapDataTool executable for authored lights")
    parser.add_argument("--lightmap-layout", type=Path, help="MapDataTool original triangle UV layout")
    parser.add_argument("--irradiance-atlas", type=Path, help="Original map irradiance decoded as EXR")
    parser.add_argument("--baked-lighting", action="store_true", help="Extract the installed map's baked irradiance")
    parser.add_argument("--no-reflection-probes", action="store_true", help="Skip shot-wide baked reflections")
    parser.add_argument("--output", type=Path, required=True, help="New .blend file")
    parser.add_argument("--max-texture", type=int, default=2048,
                        help="Largest side of a map texture in pixels (default 2048; 0 keeps full size)")
    parser.add_argument("--in-tick", type=int, help="First demo tick to import")
    parser.add_argument("--out-tick", type=int, help="Exclusive end demo tick")
    parser.add_argument("--padding", type=float, default=8.0, help="Margin around the camera views, in metres (default 8)")
    parser.add_argument("--view-distance", type=float, help="Manual forward crop limit in metres (default covers the map extents)")
    parser.add_argument("--tracks", type=Path, help="Player routes from SourceMVM trackscan")
    parser.add_argument("--player", action="append", default=[], help="Also keep the route of this trackscan SteamID")
    parser.add_argument("--keep-collection", action="append", default=[], help="Keep this named map collection in full")
    parser.add_argument("--full-map", action="store_true", help="Keep all map geometry")
    parser.add_argument("--keep-map-fragments", action="store_true", help="Keep original static world object boundaries")
    parser.add_argument("--pack-textures", action="store_true", help="Embed retained textures for a portable .blend")
    parser.add_argument("--native-overlay", action="store_true", help="Composite the captured CS2 gun matte and beauty")
    args = parser.parse_args(argv)
    if not (math.isfinite(args.padding) and args.padding >= 0) or (args.view_distance is not None and
            not (math.isfinite(args.view_distance) and args.view_distance > 0)):
        parser.error("padding must be finite and nonnegative, and view-distance must be finite and positive")
    if bool(args.tracks) != bool(args.player):
        parser.error("--tracks and --player must be supplied together")
    if bool(args.lightmap_layout) != bool(args.irradiance_atlas):
        parser.error("--lightmap-layout and --irradiance-atlas must be supplied together")
    if args.baked_lighting and (args.lightmap_layout or not args.map_data_tool):
        parser.error("--baked-lighting requires --map-data-tool and cannot be combined with a manual atlas")

    output = args.output.resolve()
    manifest, frames, start, end = read_take(args.take, args.in_tick, args.out_tick)
    assets, scene_rows = read_scene(args.take, manifest, frames)
    map_path = args.map.resolve() if args.map else infer_map(manifest, args.gameinfo)
    if not map_path.is_file() or map_path.suffix.lower() not in {".vpk", ".glb", ".gltf", ".blend"}:
        parser.error("--map must be an existing .vpk, .glb, .gltf, or .blend file")
    if (assets or map_path.suffix.lower() == ".vpk") and (not args.vrf or not args.vrf.is_file() or not args.cache):
        parser.error("Game asset extraction requires --vrf with the CLI executable and --cache with a cache folder")
    if output.suffix.lower() != ".blend" or output.exists():
        parser.error("--output must name a new .blend file")

    routes = actor_regions(args.tracks, args.player, start, end, args.padding) if args.tracks else []
    map_asset = (convert_map(map_path, args.vrf.resolve(), args.cache.resolve(), args.gameinfo)
                 if map_path.suffix.lower() == ".vpk" else map_path)
    scene = load_cached_map(map_asset) if map_path.suffix.lower() == '.vpk' else load_map(map_asset)
    stats = crop_map(scene, frames, routes, args.keep_collection, args.full_map, args.view_distance, args.padding)
    mapped_name = Path(manifest.get("map", map_path.stem).replace('\\', '/')).stem
    converted_map = map_path.suffix.lower() == '.vpk'
    map_geometry = organize_map(scene, mapped_name, converted=converted_map)
    gameinfo = args.gameinfo.resolve() if args.gameinfo else (map_path.parent.parent / "gameinfo.gi" if map_path.suffix.lower() == '.vpk' else None)
    baked_paths = (args.lightmap_layout, args.irradiance_atlas) if args.lightmap_layout else ()
    if args.baked_lighting and map_path.suffix.lower() == '.vpk':
        try:
            baked_paths = convert_baked_lighting(map_path, args.vrf.resolve(), args.map_data_tool.resolve(),
                                                 args.cache.resolve(), gameinfo)
        except ValueError as error:
            print(f"SourceMVM: baked lighting unavailable: {error}", flush=True)
    lighting = None
    if args.map_lights or args.map_data_tool:
        if args.map_lights:
            lighting = json.loads(args.map_lights.read_text(encoding="utf-8-sig"))
        else:
            if not gameinfo or not gameinfo.is_file():
                raise ValueError("Pass --gameinfo to read the map's authored lights.")
            lighting = read_map_lighting(args.map_data_tool.resolve(), map_path.stem, gameinfo)
        expected = Path(manifest.get("map", map_path.stem).replace('\\', '/')).stem
        if lighting["map"] != expected:
            raise ValueError(f"The authored lighting file is for {lighting['map']}, while the take uses {expected}.")
    baked_triangles = 0
    if baked_paths:
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from blender_take_lightmaps import add_baked_irradiance, add_sun_shadow_map
        if lighting and args.baked_lighting and map_path.suffix.lower() == '.vpk':
            from blender_take_stationary import stationary_irradiance
            try:
                shadow = convert_baked_sun_shadows(map_path, args.vrf.resolve(), baked_paths[0].parent)
                if shadow:
                    atlas, added = stationary_irradiance(*baked_paths, shadow, lighting)
                    baked_paths = (baked_paths[0], atlas)
                    if added:
                        print(f"SourceMVM: added {added} stationary lights to the baked irradiance.", flush=True)
            except (OSError, RuntimeError, ValueError) as error:
                print(f"SourceMVM: stationary lights unavailable: {error}", flush=True)
        try:
            baked_triangles = add_baked_irradiance(scene, *baked_paths)
        except ValueError as error:
            if not args.baked_lighting:
                raise
            print(f"SourceMVM: baked lighting unavailable: {error}", flush=True)
        if baked_triangles:
            print(f"SourceMVM: transferred baked irradiance to {baked_triangles} retained map triangles.", flush=True)
            if scene.get("mvm_ground_lit_props"):
                print(f"SourceMVM: lit {scene['mvm_ground_lit_props']} props without lightmaps from the ground below.",
                      flush=True)
            if scene.get("mvm_lit_decal_triangles"):
                print(f"SourceMVM: transferred surface lighting to {scene['mvm_lit_decal_triangles']} decal triangles.",
                      flush=True)
    if lighting:
        add_authored_lights(scene, lighting, baked=bool(baked_triangles))
        if map_path.suffix.lower() == '.vpk':
            if baked_triangles:
                sun = next((obj for obj in scene.objects if obj.type == 'LIGHT' and obj.data.type == 'SUN'
                            and not obj.hide_render and all(not c.hide_render for c in obj.users_collection)), None)
                entry = next((entry for entry in lighting["lights"] if entry["kind"] == "light_environment"), None)
                channel = entry.get("bakedShadowIndex", -1) if entry else -1
                if sun and channel in range(4):
                    try:
                        shadow = convert_baked_sun_shadows(map_path, args.vrf.resolve(), baked_paths[0].parent)
                        if shadow and add_sun_shadow_map(scene, sun, shadow, channel):
                            print("SourceMVM: restored the map's baked sunlight and static shadows.", flush=True)
                    except (OSError, RuntimeError, ValueError) as error:
                        print(f"SourceMVM: baked sun shadows unavailable: {error}", flush=True)
            try:
                add_map_sky_world(scene, lighting, map_path, args.vrf.resolve(), args.cache.resolve(), gameinfo)
            except ValueError as error:
                print(f"SourceMVM: HDR sky unavailable: {error}", flush=True)
            if baked_triangles and not args.no_reflection_probes:
                from blender_take_probes import add_map_reflections
                try:
                    probes = add_map_reflections(scene, lighting, frames, map_path, args.vrf.resolve(), args.cache.resolve())
                    if probes:
                        print(f"SourceMVM: loaded {probes} authored reflection probes for the selected range.", flush=True)
                except (OSError, RuntimeError, ValueError) as error:
                    print(f"SourceMVM: baked reflections unavailable: {error}", flush=True)
            if args.map_data_tool:
                try:
                    add_map_skybox(scene, expected, args.map_data_tool.resolve(), args.vrf.resolve(),
                                   args.cache.resolve(), gameinfo, map_path if baked_triangles else None)
                except ValueError as error:
                    print(f"SourceMVM: 3D skybox unavailable: {error}", flush=True)
    camera_distance = args.view_distance or 1000.0
    add_camera(scene, frames, manifest, camera_distance)
    viewmodel = None
    if assets:
        if not gameinfo or not gameinfo.is_file():
            raise ValueError("Pass --gameinfo to extract the take's animated models from the installed game.")
        templates = load_models(assets, map_path, args.vrf.resolve(), args.cache.resolve(), gameinfo.resolve())
        viewmodel = import_animation(scene, frames, manifest, scene_rows, assets, templates, camera_distance)
    if baked_triangles:
        from blender_take_lightmaps import light_models_from_ground
        replayed = [obj for name in ("Players", "Weapons", "Entities")
                    if (collection := scene.collection.children.get(name)) for obj in collection.all_objects]
        arms = viewmodel.collection.children.get("Viewmodel") if viewmodel else None
        # Ground light changes slowly enough that long takes need only a few samples a second.
        step = max(1, len(frames) // 240)
        models = light_models_from_ground(scene, replayed, bpy.data.images.load(str(baked_paths[1]), check_existing=True),
                                          range(1, len(frames) + 1, step), arms.all_objects if arms else ())
        if models:
            print(f"SourceMVM: lit {models} replayed models from the ground below them.", flush=True)
    if map_path.suffix.lower() == '.vpk' and gameinfo:
        try:
            placed, total = add_map_clutter(scene, mapped_name, map_path, args.vrf.resolve(), args.cache.resolve(),
                                            gameinfo, frames, routes, args.full_map, args.padding)
            if total:
                print(f"SourceMVM: placed {placed} of {total} compiled grass and debris instances.", flush=True)
        except (OSError, ValueError, KeyError) as error:
            print(f"SourceMVM: map clutter unavailable: {error}", flush=True)
    load_glass_texture = None
    if map_path.suffix.lower() == '.vpk' and gameinfo:
        def load_glass_texture(resource):
            return load_source_texture(resource, map_path, args.vrf.resolve(), args.cache.resolve(), gameinfo, "glass")

        def load_material_mask(resource):
            return load_source_texture(resource, map_path, args.vrf.resolve(), args.cache.resolve(), gameinfo, "tint-mask")

        def material_reflectivity(resource):
            return read_texture_reflectivity(resource, map_path, args.vrf.resolve(), args.cache.resolve(), gameinfo)

        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from blender_take_layers import restore_blend_materials, restore_environment_tint

        # Tint first: the color adjustment below then lands upstream of the rebuilt tint.
        tinted = restore_environment_tint(bpy.data.materials, load_material_mask)
        if tinted:
            print(f"SourceMVM: restored masked model tint on {tinted} environment materials.", flush=True)
        references = restore_reference_materials(bpy.data.materials, load_material_mask, material_reflectivity)
        if references:
            print(f"SourceMVM: restored installed-game color adjustments on {references} material references.", flush=True)

        def load_layer_texture(resource):
            return load_source_texture(resource, map_path, args.vrf.resolve(), args.cache.resolve(), gameinfo, "layer")

        shown = {slot.material for obj in scene.objects if obj.type == 'MESH'
                 for slot in obj.material_slots if slot.material}
        layered = restore_blend_materials(sorted(shown, key=lambda material: material.name), load_layer_texture, material_reflectivity, SOURCE_TO_BLENDER)
        if layered:
            print(f"SourceMVM: rebuilt every paint layer of {layered} Source blend materials.", flush=True)
    glass_count = restore_source_glass(bpy.data.materials, load_glass_texture)
    if glass_count:
        print(f"SourceMVM: restored missing opacity on {glass_count} glass materials.", flush=True)

    def load_transmissive_texture(resource):
        return load_source_texture(resource, map_path, args.vrf.resolve(), args.cache.resolve(), gameinfo,
                                   "transmissive")

    thickened = restore_foliage_coverage(bpy.data.materials)
    if thickened:
        print(f"SourceMVM: restored distant leaf coverage on {thickened} foliage materials.", flush=True)
    transmissive = restore_source_transmission(bpy.data.materials,
                                               load_transmissive_texture if load_glass_texture else None)
    if transmissive:
        print(f"SourceMVM: restored back-face transmission on {transmissive} foliage and card materials.", flush=True)
    if baked_triangles:
        from blender_take_lightmaps import sync_irradiance_albedo
        synced = sync_irradiance_albedo(bpy.data.materials)
        if synced:
            print(f"SourceMVM: matched baked light to the rebuilt color of {synced} materials.", flush=True)
    if converted_map and not args.keep_map_fragments:
        merged = batch_world_geometry(map_geometry)
        if merged:
            print(f"SourceMVM: combined {merged} static map objects while preserving their faces.", flush=True)
    if baked_triangles and "mvm_sun_shadow_channel" in scene:
        from blender_take_lightmaps import add_replay_shadows
        sun = next(obj for obj in scene.objects if obj.type == 'LIGHT' and obj.data.type == 'SUN'
                   and obj.light_linking.receiver_collection is not None)
        replayed = [obj for name in ("Players", "Weapons", "Entities")
                    if (collection := scene.collection.children.get(name)) for obj in collection.all_objects]
        casting = add_replay_shadows(scene, sun, replayed)
        if casting:
            print(f"SourceMVM: {casting} replayed meshes shadow the baked sunlight.", flush=True)
    if lighting and baked_triangles and map_path.suffix.lower() == '.vpk':
        from blender_take_fog import add_map_fog
        minor = read_lightmap_minor(map_path, args.vrf.resolve())
        if minor is not None and minor >= 2:
            fogged = add_map_fog(scene, lighting, scene.get("mvm_sky_file"), scene.get("mvm_sky_strength", 1.0),
                                 authored_property, horizontal=minor >= 3)
            if fogged:
                print(f"SourceMVM: rebuilt the map's distance fog on {fogged} materials.", flush=True)
        else:
            print("SourceMVM: map fog not rebuilt for this older lightmap version.", flush=True)
    add_event_cues(scene, scene_rows, viewmodel)
    add_capture_reference(args.take, manifest, frames)
    smoke_slots = None
    smoke_file = args.take / "smoke-journal.json"
    if smoke_file.is_file():
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from blender_take_smoke import import_smoke, journal_tracks, write_smoke_opacity
        try:
            smoke_slots = journal_tracks(smoke_file, [frame.tick for frame in frames])
        except ValueError as error:
            print(f"SourceMVM: editable smoke unavailable: {error}", flush=True)
    smoke_folder = output.with_name(f"{output.stem}-volumes")
    if args.native_overlay:
        beauty = stream_movie(args.take, manifest, "beauty", "all")
        matte = stream_movie(args.take, manifest, "matte", "gun")
        if beauty is None or matte is None:
            raise ValueError("The native overlay requires recorded Beauty All and Matte Gun movies.")
        clean = stream_movie(args.take, manifest, "beauty", "nofx")
        smoke_opacity = (write_smoke_opacity(smoke_folder / "native-opacity", frames, smoke_slots,
                                              manifest["width"], manifest["height"])
                         if clean is not None and smoke_slots else None)
        add_native_viewmodel_overlay(scene, beauty, matte, clean, frames[0].index, smoke_opacity)
        if smoke_opacity is not None:
            print("SourceMVM: projected smoke opacity for the captured effects layer.", flush=True)
    if smoke_slots:
        clouds = import_smoke(scene, smoke_folder, args.native_overlay, len(frames), smoke_slots)
        print(f"SourceMVM: imported {clouds} editable smoke volumes.", flush=True)
    if converted_map and baked_triangles:
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from blender_take_postprocess import add_post_processing, read_post_process
        settings = read_post_process(map_path.stem, map_path, args.vrf.resolve(), gameinfo)
        if settings:
            add_post_processing(scene, settings, map_path.stem)
            scene["mvm_post_processing"] = settings["resource"]
            print(f"SourceMVM: applied the map's CS2 post processing, {Path(settings['resource']).name}.", flush=True)
        else:
            print("SourceMVM: the map authors no readable post processing, so frames stay untonemapped.", flush=True)
    configure_playback(scene)
    scene.frame_set(1)
    scene["mvm_demo_in_tick"] = start
    scene["mvm_demo_out_tick_exclusive"] = end
    scene["mvm_map_asset"] = map_path.name
    shared_images = prepare_take_images(args.cache if map_path.suffix.lower() == '.vpk' else None, args.pack_textures)
    if shared_images:
        print(f"SourceMVM: reused {shared_images} duplicate image datablocks.", flush=True)
    if args.max_texture and converted_map:
        replayed = [obj for name in ("Players", "Weapons", "Entities", "Cameras")
                    if (collection := scene.collection.children.get(name)) for obj in collection.all_objects]
        if viewmodel:
            replayed += list(viewmodel.collection.all_objects)
        map_collections = [c for name in ("Map",) if (c := scene.collection.children.get(name))]
        limited = limit_map_textures([obj for c in map_collections for obj in c.all_objects], replayed,
                                     args.max_texture, args.cache, False)
        if limited:
            print(f"SourceMVM: limited {limited} map textures to {args.max_texture} pixels; "
                  "--max-texture 0 keeps full size.", flush=True)
    if args.pack_textures:
        bpy.ops.file.pack_all()
    output.parent.mkdir(parents=True, exist_ok=True)
    if 'FINISHED' not in bpy.ops.wm.save_as_mainfile(filepath=str(output), compress=True):
        raise ValueError(f"Blender could not save {output}.")
    kept, total, kept_faces, faces = stats
    print(f"SourceMVM: ticks [{start}, {end}), {len(frames)} frames, "
          f"{kept}/{total} map meshes and {kept_faces}/{faces} polygons kept. Saved {output}.", flush=True)


if __name__ == "__main__":
    if not bpy.app.background:
        raise SystemExit("SourceMVM: run the Blender take exporter with --background.")
    try:
        main(sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else [])
    except (OSError, ValueError, KeyError) as error:
        raise SystemExit(f"SourceMVM: {error}") from None
