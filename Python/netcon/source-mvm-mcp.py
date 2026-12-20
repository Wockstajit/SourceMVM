"""Local stdio MCP tools for a running SOURCE:MVM CS2 replay."""

import argparse
import importlib.util
import json
import math
import re
import secrets
import socket
import threading
import time
from pathlib import Path
from typing import Literal

import numpy as np
from mcp.server.fastmcp import FastMCP

PYTHON_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = Path(__file__).resolve().parents[2]
geometry_spec = importlib.util.spec_from_file_location(
    "mvm_camera_clear", PYTHON_DIR / "verify" / "camera-clear.py"
)
geometry = importlib.util.module_from_spec(geometry_spec)
geometry_spec.loader.exec_module(geometry)

mcp = FastMCP(
    "SOURCE:MVM",
    instructions=(
        "Control an open offline CS2 replay. Start with scene_state or scene_players. "
        "Use world_check and world_trace to compose a shot. Move the camera with camera_place, "
        "and use models_search to find real CS2 assets before placing a prop. Coordinates are "
        "Source world units, Z up. Camera coordinates refer to the eye and angles are pitch, yaw, roll."
    ),
)
port = 29010
map_cache = geometry.default_cache()
grid_cache = (REPO_ROOT / "Automation" / "runs" / "camera-clear" if (REPO_ROOT / "AGENTS.md").is_file()
              else map_cache.parent / "agent-clearance")
geometry_lock = threading.Lock()
geometry_key = None
geometry_data = None
Vec3 = tuple[float, float, float]


def request(action: str, *args: str) -> dict:
    """Read a correlated native reply while continually draining the game's console."""
    nonce = secrets.token_hex(8)
    line = " ".join(("mirv_filmmaker", "agent", nonce, action, *args)).encode("ascii")
    if len(line) > 255:
        raise ValueError("The request exceeds the CS2 console's 255-byte command limit")
    prefix = f"MVM_AGENT {nonce} ".encode("ascii")
    payload = bytearray()
    pending = b""
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=3) as net:
            net.sendall(line + b"\n")
            deadline = time.monotonic() + 12
            while True:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError("SOURCE:MVM agent command did not reply")
                net.settimeout(remaining)
                part = net.recv(16384)
                if not part:
                    raise ConnectionError("CS2 closed the console before replying")
                lines = (pending + part).split(b"\n")
                pending = lines.pop()
                if len(pending) > 65536:
                    raise ValueError("CS2 console sent an oversized line")
                for record in lines:
                    if not record.startswith(prefix):
                        continue
                    chunk = record[len(prefix):].strip()
                    if chunk == b"END":
                        result = json.loads(payload.decode("utf-8", errors="replace"))
                        if not result["ok"]:
                            raise ValueError(result["error"])
                        return result
                    payload.extend(bytes.fromhex(chunk.decode("ascii")))
                    if len(payload) > 2 * 1024 * 1024:
                        raise ValueError("SOURCE:MVM reply is too large")
    except OSError as error:
        raise RuntimeError(
            f"Couldn't read a SOURCE:MVM reply on localhost:{port}. "
            "Open a replay with the updated CS2 hook and the launcher's netcon enabled. "
            f"If this was a write, inspect the scene before retrying. ({error})"
        ) from error


def vector(value: Vec3, limit: float = 32768) -> np.ndarray:
    if len(value) != 3 or any(not math.isfinite(x) or abs(x) > limit for x in value):
        raise ValueError(f"Expected three finite components within ±{limit:g}")
    return np.array(value, dtype=np.float64)


def numbers(values) -> list[str]:
    return [format(float(value), ".6g") for value in values]


def bounded(value: float, low: float, high: float, name: str) -> float:
    if not math.isfinite(value) or not low <= value <= high:
        raise ValueError(f"{name} must be between {low:g} and {high:g}")
    return value


def session_for_write(state: dict, expected_session: str | None) -> str:
    session = state["session"]
    if expected_session is not None and session != expected_session:
        raise ValueError("The replay changed; refresh scene_state before editing")
    if not re.fullmatch(r"[A-Za-z0-9_.-]+", session):
        raise ValueError("The replay session ID cannot be sent through the console")
    return session


def map_geometry(state: dict, need_grid: bool = False):
    global geometry_key, geometry_data
    if state["worldMoved"]:
        raise ValueError("Static map clearance is unavailable for this moved environment")
    name = state["map"]
    if not re.fullmatch(r"[A-Za-z0-9_-]+", name):
        raise ValueError("The current map has no supported cache name")
    manifest = map_cache / f"{name}.json"
    with geometry_lock:
        if not manifest.is_file():
            raise ValueError(f"No map cache for {name}. Wait for the in-game map extraction")
        stamp = manifest.stat()
        key = (name, stamp.st_mtime_ns, stamp.st_size)
        if geometry_key != key:
            # A partial extraction cannot prove a volume clear.
            info = json.loads(manifest.read_text(encoding="utf-8-sig"))
            for field, suffix in (("physicsDigest", ".mvmocclusion"), ("visualDigest", ".mvmcasters")):
                digest = str(info.get(field, ""))
                if not re.fullmatch(r"[A-Za-z0-9_-]+", digest) or not (map_cache / (digest + suffix)).is_file():
                    raise ValueError(f"The map cache for {name} is missing {field} data")
            mesh = geometry.load(map_cache, name)
            if mesh is None:
                raise ValueError(f"No usable map triangles for {name}")
            geometry_data = (mesh, None, info)
            geometry_key = key
        mesh, cells, info = geometry_data
        if need_grid and cells is None:
            geometry_data = (mesh, geometry.grid(mesh, grid_cache), info)
        return geometry_data


def placement_check(state: dict, point: np.ndarray, clearance: float,
                    target: np.ndarray | None, nearest: bool) -> dict:
    mesh, cells, _ = map_geometry(state, need_grid=True)
    result = geometry.check(mesh, cells, point, clearance)
    if target is not None:
        hit = geometry.blocked(mesh, point, target)
        result["line_of_sight"] = hit is None
        if hit is not None:
            result["sight_blocked_at"] = hit
    if nearest and not result["clear"]:
        result["nearest_clear"] = geometry.nearest_clear(mesh, cells, point, clearance)
    return result


def require_clear(result: dict) -> None:
    if not result["clear"] or result.get("line_of_sight") is False:
        raise ValueError("Placement rejected: " + json.dumps(result, ensure_ascii=False))


def dynamic_overlaps(point: np.ndarray, clearance: float, exclude_prop_id: int | None = None,
                     exclude_object_id: int | None = None) -> list[dict]:
    """Check proximity against living replay players and placed props/objects."""
    overlaps: list[dict] = []
    players = request("players").get("players", [])
    for p in players:
        origin = np.array(p["origin"], dtype=np.float64)
        eye = np.array(p.get("eye", [origin[0], origin[1], origin[2] + 64.0]), dtype=np.float64)
        z_low = min(origin[2], eye[2])
        z_high = max(origin[2] + 72.0, eye[2] + 8.0)
        clamped_z = float(np.clip(point[2], z_low, z_high))
        dx = float(point[0] - origin[0])
        dy = float(point[1] - origin[1])
        dz = float(point[2] - clamped_z)
        dist = math.sqrt(dx * dx + dy * dy + dz * dz)
        # Player body capsule radius is ~16 units.
        if dist < clearance + 16.0:
            overlaps.append({
                "kind": "player",
                "pawn": p["pawn"],
                "name": p.get("name", ""),
                "distance": round(dist, 1),
            })

    offset = 0
    while True:
        page = request("props", str(offset), "40")
        props = page.get("props", [])
        for pr in props:
            if not pr.get("visible", True) or pr["id"] == exclude_prop_id:
                continue
            pos = np.array(pr["position"], dtype=np.float64)
            dist = float(np.linalg.norm(point - pos))
            if dist < clearance + 16.0:
                overlaps.append({
                    "kind": "prop",
                    "id": pr["id"],
                    "model": pr.get("model", ""),
                    "distance": round(dist, 1),
                })
        offset += len(props)
        if not props or offset >= page.get("total", 0):
            break

    offset = 0
    while True:
        page = request("objects", str(offset), "40")
        objs = page.get("objects", [])
        for obj in objs:
            if not obj.get("enabled", True) or obj["id"] == exclude_object_id:
                continue
            pos = np.array(obj.get("worldPosition", obj["position"]), dtype=np.float64)
            dist = float(np.linalg.norm(point - pos))
            if dist < clearance + 8.0:
                overlaps.append({
                    "kind": obj.get("kind", "object"),
                    "id": obj["id"],
                    "name": obj.get("name", ""),
                    "distance": round(dist, 1),
                })
        offset += len(objs)
        if not objs or offset >= page.get("total", 0):
            break

    return overlaps


@mcp.tool()
def scene_state() -> dict:
    """Read the open replay, tick, pause state, camera eye/angles/FOV, and camera ownership."""
    return request("state")


@mcp.tool()
def scene_players() -> dict:
    """Read living replay subjects and their current world-space origins and eye positions."""
    return request("players")


@mcp.tool()
def scene_objects(kind: Literal["props", "objects"] = "props", offset: int = 0, limit: int = 24) -> dict:
    """List authored objects. Use props for CS2 models and objects for Environment lights, meshes and cameras."""
    bounded(offset, 0, 1000000, "offset")
    bounded(limit, 1, 40, "limit")
    return request(kind, str(offset), str(limit))


@mcp.tool()
def models_search(query: str, limit: int = 24, category: Literal["props", "foliage"] = "props") -> dict:
    """Search CS2's mounted model catalog by words such as crate, palm tree or chair."""
    if not re.fullmatch(r"[A-Za-z0-9_ ./-]{1,80}", query) or not query.strip():
        raise ValueError("Enter 1–80 characters of model search terms")
    bounded(limit, 1, 40, "limit")
    return request("models", str(limit), category, f'"{query}"')


@mcp.tool()
def world_info() -> dict:
    """Read map bounds and static collision coverage from the current replay's cache."""
    state = request("state")
    _, _, info = map_geometry(state)
    return {"map": state["map"], "session": state["session"], "units": "Source world units, Z up",
            "collision": info.get("geometry"), "visual": info.get("visual"), "warnings": info.get("warnings", [])}


@mcp.tool()
def world_check(position: Vec3, clearance: float = 16, look_at: Vec3 | None = None,
                nearest: bool = False, check_dynamic: bool = False) -> dict:
    """Check a point against cached map geometry, with optional sightline, nearest clear point, and dynamic overlaps."""
    state = request("state")
    point = vector(position)
    target = vector(look_at) if look_at is not None else None
    radius = bounded(clearance, 1, 512, "clearance")
    result = placement_check(state, point, radius, target, nearest)
    if check_dynamic:
        result["dynamic_overlaps"] = dynamic_overlaps(point, radius)
    return {"map": state["map"], "session": state["session"], **result}


@mcp.tool()
def world_trace(start: Vec3, end: Vec3) -> dict:
    """Find the first static map surface along a segment. Trace downward to find a floor or ledge."""
    state = request("state")
    origin, destination = vector(start), vector(end)
    span = destination - origin
    length = float(np.linalg.norm(span))
    if length < 0.01:
        raise ValueError("The trace needs distinct start and end points")
    mesh, _, _ = map_geometry(state)
    distance = geometry.blocked(mesh, origin, destination)
    hit = None if distance is None else (origin + span * (distance / length)).tolist()
    return {"map": state["map"], "session": state["session"], "hit": hit, "distance": distance}


@mcp.tool()
def camera_place(position: Vec3, angles: Vec3 | None = None, look_at: Vec3 | None = None,
                 fov: float | None = None, clearance: float = 16, session: str | None = None) -> dict:
    """Move the free-camera eye to a checked destination. Supply pitch/yaw/roll or a visible look-at target."""
    state = request("state")
    session = session_for_write(state, session)
    if state["cameraOwned"]:
        raise ValueError("Stop the camera path, follow camera, or scene camera first")
    point = vector(position)
    if angles is not None and look_at is not None:
        raise ValueError("Specify angles or look_at")
    target = vector(look_at) if look_at is not None else None
    if target is None:
        orientation = vector(state["angles"] if angles is None else angles, 180)
    else:
        delta = target - point
        if np.linalg.norm(delta) < 0.01:
            raise ValueError("The target must differ from the camera position")
        orientation = (-math.degrees(math.atan2(delta[2], math.hypot(delta[0], delta[1]))),
                       math.degrees(math.atan2(delta[1], delta[0])), 0)
    fov = bounded(state["fov"] if fov is None else fov, 1, 179, "fov")
    radius = bounded(clearance, 4, 512, "clearance") + 0.125
    require_clear(placement_check(state, point, radius, target, False))
    return request("camera", session, *numbers((*point, *orientation, fov)))


@mcp.tool()
def camera_release(session: str | None = None) -> dict:
    """Release the free-camera override and return camera control to the replay."""
    return request("release_camera", session_for_write(request("state"), session))


@mcp.tool()
def prop_place(position: Vec3, clearance: float, model: str | None = None,
               prop_id: int | None = None, angles: Vec3 = (0, 0, 0), scale: float = 1,
               ground_snap: bool = False, avoid_dynamic: bool = False,
               session: str | None = None) -> dict:
    """Create a model prop by catalog path, or move an existing prop by ID.

    When ground_snap is False, clearance is a sphere radius about the model origin, including scale.
    When ground_snap is True, the prop's bottom rests on the floor below position and clearance is
    checked in open space above that floor (covering the model's horizontal radius and half-height).
    Set avoid_dynamic=True to reject overlaps with living players or other placed scene objects.
    """
    state = request("state")
    session = session_for_write(state, session)
    if (model is None) == (prop_id is None):
        raise ValueError("Specify exactly one of model or prop_id")
    if model is not None and not re.fullmatch(r"models/(?:[A-Za-z0-9_.-]+/)*[A-Za-z0-9_.-]+\.vmdl", model):
        raise ValueError("Use a model path returned by models_search")
    if prop_id is not None:
        bounded(prop_id, 1, 1000000, "prop_id")
    point = vector(position)
    orientation = vector(angles, 180)
    scale = bounded(scale, 0.05, 20, "scale")
    clearance = bounded(clearance, 1, 512, "clearance")
    check_point = point
    if ground_snap:
        mesh, _, _ = map_geometry(state, need_grid=True)
        probe_start = np.array([point[0], point[1], point[2] + 16.0], dtype=np.float64)
        probe_end = np.array([point[0], point[1], point[2] - 512.0], dtype=np.float64)
        floor_dist = geometry.blocked(mesh, probe_start, probe_end)
        if floor_dist is None:
            raise ValueError("Placement rejected: no static floor found below position for ground_snap")
        floor_z = float(probe_start[2] - floor_dist)
        point = np.array([point[0], point[1], floor_z], dtype=np.float64)
        check_point = np.array([point[0], point[1], floor_z + clearance + 0.25], dtype=np.float64)
        require_clear(placement_check(state, check_point, clearance + 0.125, None, False))
        # Also verify no low wall/curb intrudes horizontally just above the floor.
        low_z = floor_z + min(8.0, clearance * 0.5)
        low_origin = np.array([point[0], point[1], low_z], dtype=np.float64)
        for dx, dy in ((1.0, 0.0), (-1.0, 0.0), (0.0, 1.0), (0.0, -1.0)):
            hit = geometry.blocked(mesh, low_origin, low_origin + np.array([dx, dy, 0.0]) * (clearance + 0.125))
            if hit is not None:
                raise ValueError(f"Placement rejected: low surface {hit:.1f} units from ground-snapped prop base")
    else:
        require_clear(placement_check(state, check_point, clearance + 0.125, None, False))
    if avoid_dynamic:
        overlaps = dynamic_overlaps(check_point, clearance, exclude_prop_id=prop_id)
        if overlaps:
            raise ValueError("Placement rejected: overlaps dynamic scene objects: "
                             + json.dumps(overlaps, ensure_ascii=False))
    return request("place_prop", session, str(prop_id or 0), model or "-",
                   *numbers((*point, *orientation, scale, clearance)), "1" if ground_snap else "0")


@mcp.tool()
def prop_remove(prop_id: int, session: str | None = None) -> dict:
    """Remove a placed CS2 model prop by ID through the scene's undo and save path."""
    session = session_for_write(request("state"), session)
    bounded(prop_id, 1, 1000000, "prop_id")
    return request("remove_prop", session, str(prop_id))


@mcp.tool()
def scene_add_object(kind: Literal["point", "spot", "area", "camera"], position: Vec3,
                     angles: Vec3 = (0, 0, 0), fov: float = 90, clearance: float = 16,
                     session: str | None = None) -> dict:
    """Place an Environment light or saved camera with a clear anchor. Angles are pitch, yaw, roll."""
    state = request("state")
    session = session_for_write(state, session)
    point, orientation = vector(position), vector(angles, 180)
    fov = bounded(fov, 1, 179, "fov")
    radius = bounded(clearance, 4, 512, "clearance") + 0.125
    require_clear(placement_check(state, point, radius, None, False))
    return request("add_object", session, kind, *numbers((*point, *orientation, fov)))


@mcp.tool()
def scene_move_object(object_id: int, position: Vec3, angles: Vec3 = (0, 0, 0), fov: float = 90,
                      clearance: float = 16, session: str | None = None) -> dict:
    """Move an existing Environment light, mesh, or saved camera to a checked world pose."""
    state = request("state")
    session = session_for_write(state, session)
    bounded(object_id, 1, 1000000, "object_id")
    point, orientation = vector(position), vector(angles, 180)
    fov = bounded(fov, 1, 179, "fov")
    radius = bounded(clearance, 4, 512, "clearance") + 0.125
    require_clear(placement_check(state, point, radius, None, False))
    return request("move_object", session, str(object_id), *numbers((*point, *orientation, fov)))


@mcp.tool()
def scene_remove_object(object_id: int, session: str | None = None) -> dict:
    """Remove an existing Environment light, mesh, or saved camera by ID."""
    session = session_for_write(request("state"), session)
    bounded(object_id, 1, 1000000, "object_id")
    return request("remove_object", session, str(object_id))


@mcp.tool()
def scene_undo(session: str | None = None) -> dict:
    """Undo the most recent prop or Environment scene edit."""
    session = session_for_write(request("state"), session)
    return request("undo", session)


@mcp.tool()
def replay_control(action: Literal["pause", "resume", "seek"], tick: int | None = None,
                   session: str | None = None) -> dict:
    """Pause or resume the replay, or seek to a tick while already paused. Read scene_state after a seek."""
    session = session_for_write(request("state"), session)
    if action == "seek":
        if tick is None:
            raise ValueError("seek requires a tick")
        bounded(tick, 0, 2147483647, "tick")
        return request(action, session, str(tick))
    if tick is not None:
        raise ValueError("Only seek takes a tick")
    return request(action, session)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=port)
    parser.add_argument("--map-cache", type=Path, default=map_cache)
    parser.add_argument("--grid-cache", type=Path, default=grid_cache)
    options = parser.parse_args()
    if not 1 <= options.port <= 65535:
        parser.error("--port must be between 1 and 65535")
    port, map_cache, grid_cache = options.port, options.map_cache, options.grid_cache
    mcp.run(transport="stdio")
