"""Fast first import for VRF map GLBs without modifying the converter's files.

Each imported armature switches Blender edit mode twice. Building those before thousands
of unrelated static scene nodes avoids repeatedly evaluating a complete map. Node IDs are
remapped in JSON only; material, accessor and binary payload order does not change.
"""
from contextlib import contextmanager
import json
from pathlib import Path
from shutil import copyfileobj
import struct
from tempfile import NamedTemporaryFile


def rigs_first(document):
    nodes = document.get("nodes", [])
    # Unknown extensions can refer to a node ID in a field we do not know about.
    # Keep prepared user files and any non-standard layouts on the ordinary path.
    if (len(nodes) < 128 or not document.get("skins") or document.get("animations")
            or len(document.get("scenes", [])) != 1
            or (set(document.get("extensionsUsed", [])) | set(document.get("extensionsRequired", [])))
                - {"KHR_lights_punctual"}):
        return False
    parents = {child: i for i, node in enumerate(nodes) for child in node.get("children", ())}
    roots = set(document["scenes"][0].get("nodes", ()))
    armatures = set()
    for skin in document["skins"]:
        for joint in skin["joints"]:
            seen = set()
            while joint in parents:
                if joint in seen:
                    return False
                seen.add(joint)
                joint = parents[joint]
            if joint not in roots or "mesh" in nodes[joint] or not nodes[joint].get("name"):
                return False
            armatures.add(joint)
    # A stable partition preserves ordering within the rigs and within the world.
    order = sorted(range(len(nodes)), key=lambda i: i not in armatures)
    if not armatures or order == list(range(len(nodes))):
        return False
    indices = {old: new for new, old in enumerate(order)}
    document["nodes"] = [nodes[i] for i in order]
    for node in nodes:
        if "children" in node:
            node["children"] = [indices[i] for i in node["children"]]
    scene = document["scenes"][0]
    scene["nodes"] = [indices[i] for i in scene["nodes"]]
    for skin in document["skins"]:
        skin["joints"] = [indices[i] for i in skin["joints"]]
        if "skeleton" in skin:
            skin["skeleton"] = indices[skin["skeleton"]]
    return True


def stage(asset):
    """A same-directory temporary keeps all relative texture URIs valid."""
    with asset.open("rb") as src:
        magic, version, size, length, kind = struct.unpack("<4sIII4s", src.read(20))
        if (magic != b"glTF" or version != 2 or kind != b"JSON" or size != asset.stat().st_size
                or length > min(64 << 20, size - 20)):
            return None
        document = json.loads(src.read(length))
        if not rigs_first(document):
            return None
        data = json.dumps(document, separators=(",", ":"), ensure_ascii=False).encode()
        data += b" " * (-len(data) % 4)
        with NamedTemporaryFile(dir=asset.parent, prefix="mvm-map-", suffix=".glb", delete=False) as out:
            path = Path(out.name)
            try:
                out.write(struct.pack("<4sIII4s", magic, version, size - length + len(data), len(data), kind))
                out.write(data)
                copyfileobj(src, out, 1024 * 1024)
                out.flush()
            except BaseException:
                out.close()
                path.unlink(missing_ok=True)
                raise
        return path


@contextmanager
def import_order(asset):
    try:
        staged = stage(asset)
    except (ValueError, KeyError, IndexError, TypeError, OSError, struct.error, RecursionError):
        staged = None
    try:
        yield staged or asset
    finally:
        if staged:
            staged.unlink(missing_ok=True)

