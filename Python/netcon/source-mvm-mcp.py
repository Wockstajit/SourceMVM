"""Local stdio MCP tools for running SOURCE:MVM CS2 replays."""

import argparse
import importlib.util
import json
import math
import os
import re
import subprocess
import sys
import tempfile
import threading
from pathlib import Path
from typing import Literal

import numpy as np
from mcp.server.fastmcp import FastMCP, Image

PYTHON_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(PYTHON_DIR / "lib"), str(PYTHON_DIR / "cinematics")]
import film  # noqa: E402
from mvm_agent import Game, GameError, path_document  # noqa: E402

geometry_spec = importlib.util.spec_from_file_location(
    "mvm_camera_clear", PYTHON_DIR / "verify" / "camera-clear.py"
)
geometry = importlib.util.module_from_spec(geometry_spec)
geometry_spec.loader.exec_module(geometry)

mcp = FastMCP(
    "SOURCE:MVM",
    instructions=(
        "Direct, edit and render offline CS2 replays with SOURCE:MVM. Every tool takes a port: one CS2 copy "
        "per port, 29010 unless told otherwise. To shoot: game_launch, demo_kills and demo_track to find the "
        "moment, film_guide for how to film it, shot_scout and shot_plan offline, shot_still to see it in game, "
        "then shot_render or before_after. mvm_run sends any mirv_filmmaker command (camera paths, cuts, graph "
        "editor, weather, lights, nodes, lens, takes ...); mvm_help lists them. Look at your own work with "
        "frame_capture and take_frames before calling it done. Coordinates are Source world units, Z up. Camera "
        "positions are the eye; angles are pitch, yaw, roll."
    ),
)
default_port = 29010
games: dict[int, Game] = {}
runs_dir = REPO_ROOT / "Automation" / "runs" / "cinematics"
map_cache = geometry.default_cache()
grid_cache = REPO_ROOT / "Automation" / "runs" / "camera-clear"
geometry_lock = threading.Lock()
geometry_key = None
geometry_data = None
Vec3 = tuple[float, float, float]

# mvm_help topics: what each command family is for. The game prints the exact usage.
FAMILIES = {
    "marker": "camera path keys: place, delete, select, preview, play, speedmode, interp, timing, dollyzoom, save, load",
    "camtl": "camera timeline: scrub, movekey, setval, ease, speed",
    "camtracks": "several cameras per demo and the cuts between them",
    "grapheditor": "curves: chan, setval, addkey, handles",
    "pathshake": "a shake style on each camera key",
    "follow": "Follow / Lock-On camera",
    "handheld": "handheld drift",
    "smoothview": "smoothed first-person view",
    "lens": "lens effects and depth of field",
    "environment": "weather, puddles, fog, ground fog, sun, lights and scene objects",
    "world": "exposure, sky, clouds, sun, smoke colour, engine shadows, colour modulation",
    "worldwarp": "bend the world",
    "altenv": "play the demo on another map",
    "nodes": "effect node graph",
    "scenekeys": "keyframes for look and effect values",
    "eventfx": "effects that fire on kills, shots and bombs",
    "fx": "impacts, tracers, muzzle, blood, explosions, molotov",
    "decals": "text, images and video on the world",
    "props": "placed models",
    "rig": "attach objects and cameras to players",
    "cosmetics": "skins and agents",
    "ragdollphys": "death physics",
    "deathanim": "death animations",
    "nervous": "dying body motion",
    "timescale": "playback speed",
    "cue": "named marks on the timeline",
    "loop": "loop a range",
    "takes": "takes and overrides",
    "sceneeditor": "scene editor",
    "render": "render workspace: range, camera, passes, output, queue",
    "render blender": "export the shot to Blender",
    "effects": "carry-over and reset",
    "settings": "config presets",
    "health": "did everything hook up",
}


def game_on(port: int | None) -> Game:
    port = default_port if port is None else int(port)
    if not 1 <= port <= 65535:
        raise ValueError("port must be between 1 and 65535")
    return games.setdefault(port, Game(port))


def request(port: int | None, action: str, *args: str) -> dict:
    return game_on(port).request(action, *args)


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


def paged(port: int | None, action: str):
    """Every prop or object in the scene, page by page."""
    offset = 0
    while True:
        page = request(port, action, str(offset), "40")
        items = page.get(action, [])
        yield from items
        offset += len(items)
        if not items or offset >= page.get("total", 0):
            return


def dynamic_overlaps(port: int | None, point: np.ndarray, clearance: float, exclude_prop_id: int | None = None,
                     exclude_object_id: int | None = None) -> list[dict]:
    """Check proximity against living replay players and placed props/objects."""
    overlaps: list[dict] = []
    for p in request(port, "players").get("players", []):
        origin = np.array(p["origin"], dtype=np.float64)
        eye = np.array(p.get("eye", [origin[0], origin[1], origin[2] + 64.0]), dtype=np.float64)
        z_low = min(origin[2], eye[2])
        z_high = max(origin[2] + 72.0, eye[2] + 8.0)
        nearest = np.array([origin[0], origin[1], np.clip(point[2], z_low, z_high)])
        dist = float(np.linalg.norm(point - nearest))
        # Player body capsule radius is ~16 units.
        if dist < clearance + 16.0:
            overlaps.append({"kind": "player", "pawn": p["pawn"], "name": p.get("name", ""),
                             "distance": round(dist, 1)})
    for prop in paged(port, "props"):
        if not prop.get("visible", True) or prop["id"] == exclude_prop_id:
            continue
        dist = float(np.linalg.norm(point - np.array(prop["position"], dtype=np.float64)))
        if dist < clearance + 16.0:
            overlaps.append({"kind": "prop", "id": prop["id"], "model": prop.get("model", ""),
                             "distance": round(dist, 1)})
    for item in paged(port, "objects"):
        if not item.get("enabled", True) or item["id"] == exclude_object_id:
            continue
        position = np.array(item.get("worldPosition", item["position"]), dtype=np.float64)
        dist = float(np.linalg.norm(point - position))
        if dist < clearance + 8.0:
            overlaps.append({"kind": item.get("kind", "object"), "id": item["id"], "name": item.get("name", ""),
                             "distance": round(dist, 1)})
    return overlaps


# ---------------------------------------------------------------- games

def powershell(script: str, *args: str, timeout: float, env: dict | None = None) -> str:
    # Output goes to a file: a launched CS2 inherits a pipe and would keep this waiting until it quits.
    with tempfile.TemporaryFile() as output:
        done = subprocess.run(
            ["powershell.exe", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File",
             str(REPO_ROOT / script), *args],
            stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT, timeout=timeout,
            env={**os.environ, **(env or {})})
        output.seek(0)
        text = output.read().decode("utf-8", errors="replace").strip()
    if done.returncode:
        raise GameError(text[-3000:])
    return text


@mcp.tool()
def game_launch(demo: str, port: int | None = None, width: int = 1280, height: int = 720, max_fps: int = 60) -> dict:
    """Open a replay in its own CS2, offline (-insecure), and wait until it plays. Takes a minute or two.

    A copy started here keeps its own settings and projects, so it never changes the user's. Copies on different
    ports run side by side; two is the sensible limit on a 12 GB card. Renders come out at the window's size.
    """
    path = Path(demo)
    if not path.is_file() or path.suffix.lower() != ".dem":
        raise ValueError(f"No .dem file at {demo}")
    game = game_on(port)
    bounded(width, 640, 7680, "width")
    bounded(height, 360, 4320, "height")
    bounded(max_fps, 10, 1000, "max_fps")
    powershell("Automation/launch/launch-demo.ps1", "-Demo", str(path.resolve()), "-Port", str(game.port), "-Beside",
               "-Width", str(width), "-Height", str(height), timeout=600,
               env={"SOURCEMVM_CS2_ARGS": f"-mvmMaxFps {max_fps}"})
    return game.wait(lambda s: s["demo"] and s["tick"] >= 0, 120, "The replay")


@mcp.tool()
def game_status(ports: list[int] | None = None) -> list[dict]:
    """What each CS2 copy is doing: replay, map, tick, pause state and render progress."""
    out = []
    for port in ports or sorted({default_port, *games}):
        try:
            out.append({"port": port, "running": True, **game_on(port).status()})
        except GameError as error:
            out.append({"port": port, "running": False, "detail": str(error)})
    return out


@mcp.tool()
def game_quit(port: int) -> str:
    """Close one CS2 copy the clean way (console quit)."""
    game = game_on(port)
    if game.status()["rendering"]:
        raise ValueError("That copy is rendering. Cancel the render first")
    game.quit()
    games.pop(port, None)
    return f"CS2 on port {port} closed"


# ---------------------------------------------------------------- editing

@mcp.tool()
def mvm_run(commands: list[str], port: int | None = None) -> list[dict]:
    """Run console commands in order, of any length, and read each one's output.

    This is the whole editor: `mirv_filmmaker environment weather rain`, `mirv_filmmaker camtracks cut 5200 1`,
    `mirv_filmmaker scenekeys ...`, `mirv_filmmaker lens ...`, `mirv_relight on`. See mvm_help. Hook commands
    (mirv_*) reply at once. Engine commands are queued: they take effect a frame later and return no output.
    Commands that would join a server or quit the game are refused.
    """
    if not 1 <= len(commands) <= 200:
        raise ValueError("Send 1-200 commands")
    return game_on(port).run(*commands)


@mcp.tool()
def mvm_help(family: str = "", port: int | None = None) -> str:
    """List the command families, or print one family's exact usage from the running game."""
    if not family:
        return "\n".join(f"mirv_filmmaker {name}: {what}" for name, what in FAMILIES.items())
    if family not in FAMILIES:
        raise ValueError("Families: " + ", ".join(FAMILIES))
    return game_on(port).say(f"mirv_filmmaker {family}" + (" help" if family == "environment" else "")) or "(no output)"


@mcp.tool()
def path_get(port: int | None = None) -> dict:
    """Read the whole camera path: markers with tick, position, angles, FOV, ease, and its speed and interp modes."""
    text = request(port, "path")["path"]
    return json.loads(text) if text else {"markers": []}


@mcp.tool()
def path_set(markers: list[dict], interp: Literal["linear", "smooth"] = "smooth", port: int | None = None,
             session: str | None = None) -> dict:
    """Replace the camera path in one step. Each marker: tick, x, y, z, pitch, yaw, roll, fov; optional speedmul, ease, curve.

    shot_plan builds and checks a path for you; use this for a path you already have, such as an edited path_get.
    """
    if not 1 <= len(markers) <= 512:
        raise ValueError("A path holds 1-512 markers")
    clean = []
    for marker in sorted(markers, key=lambda m: m["tick"]):
        vector((marker["x"], marker["y"], marker["z"]))
        vector((marker["pitch"], marker["yaw"], marker["roll"]), 720)
        bounded(marker["fov"], 1, 179, "fov")
        clean.append({"speedmul": 1, "ease": 0, "curve": 0, "time": marker["tick"] / 64, **marker})
    session = session_for_write(request(port, "state"), session)
    return request(port, "set_path", session,
                   json.dumps(path_document(clean, interp == "smooth"), separators=(",", ":")))


@mcp.tool()
def frame_capture(port: int | None = None, save_as: str | None = None) -> Image:
    """Look at the frame the game is showing now."""
    if save_as:
        return Image(path=film.snapshot(game_on(port), Path(save_as).with_suffix(".png")))
    with tempfile.TemporaryDirectory() as folder:
        return Image(data=film.snapshot(game_on(port), Path(folder) / "frame.png").read_bytes(), format="png")


# ---------------------------------------------------------------- film craft

@mcp.tool()
def film_guide(topic: str = "") -> str:
    """How to film it: lenses, roll, speed, framing, pacing, cuts and Before/After rules, measured on 130 montage
    camera paths. Read it before planning a shot. Give a heading's words as topic to get one section."""
    text = (REPO_ROOT / "Docs" / "features" / "film-craft.md").read_text(encoding="utf-8")
    if not topic:
        return text
    sections = [s for s in re.split(r"(?m)^(?=## )", text) if s.startswith("## ")]
    found = [s for s in sections if topic.lower() in s.split("\n", 1)[0].lower()]
    return "\n".join(found) or "Sections: " + ", ".join(s.split("\n", 1)[0][3:] for s in sections)


def demo_tool(tool: str, *args: str) -> str:
    done = subprocess.run(["go", "run", f"./{tool}", *args], cwd=REPO_ROOT / "FilmmakerDemoInfoGo",
                          stdin=subprocess.DEVNULL, capture_output=True, text=True, encoding="utf-8",
                          errors="replace", timeout=300)
    if done.returncode:
        raise RuntimeError(done.stderr.strip()[-2000:])
    return done.stdout


@mcp.tool()
def demo_kills(demo: str, player: str = "", weapon: str = "") -> str:
    """Every kill in a demo file with tick, weapon, headshot and position; bursts are flagged. No game needed."""
    lines = demo_tool("killscan", str(Path(demo).resolve(strict=True))).splitlines()
    kept = [line for line in lines[1:] if player.lower() in line.lower() and weapon.lower() in line.lower()]
    return "\n".join(kept[:400]) or f"No matching kills ({lines[0] if lines else 'empty demo'})"


@mcp.tool()
def demo_track(demo: str, start_tick: int, end_tick: int, name: str) -> dict:
    """Extract every player's movement and the events of a tick range, and start a shots file for it.

    Take about 300 ticks of margin on each side of the moment. Returns the shots file for shot_plan and the rest.
    """
    if not re.fullmatch(r"[A-Za-z0-9_-]{1,48}", name):
        raise ValueError("name may hold letters, numbers, - and _")
    if not 0 <= start_tick < end_tick <= start_tick + 20000:
        raise ValueError("Give a range of up to 20000 ticks")
    folder = runs_dir / name
    folder.mkdir(parents=True, exist_ok=True)
    path = Path(demo).resolve(strict=True)
    demo_tool("trackscan", str(path), str(start_tick), str(end_tick), str(folder / "track.json"))
    track = json.loads((folder / "track.json").read_text(encoding="utf-8"))
    shots = folder / "shots.json"
    if not shots.exists():
        shots.write_text(json.dumps({"map": track["map"], "demoPath": str(path), "track": "track.json", "shots": []},
                                    indent=1), encoding="utf-8")
    return {"shots_file": str(shots), "map": track["map"],
            "players": [p["name"] for p in track["players"].values()],
            "events": [e for e in track["events"] if e["kind"] not in ("smoke_start", "smoke_end")][:120]}


@mcp.tool()
def shot_styles() -> str:
    """The director presets a shot can name as its style, with their lens, roll, framing and pacing."""
    return film.shotplan("styles")


@mcp.tool()
def shot_scout(shots_file: str, subject: str, start_tick: int, end_tick: int,
               distances: str = "250,450,700,1000", heights: str = "20,90,220") -> str:
    """Rank camera positions around a player by how much of the range they are in clear view."""
    return film.shotplan("scout", shots_file, "--subject", subject, "--ticks", f"{start_tick}-{end_tick}",
                         "--dist", distances, "--height", heights)


@mcp.tool()
def shot_plan(shots_file: str, shot: dict | None = None, name: str | None = None) -> list:
    """Solve and check a shot offline, and see it. Pass `shot` to add or replace one in the file, or `name` for one in it.

    A shot: {"name", "subject", "style", "range": [first, last tick], "fps", "keys": [{"tick", "pos"|"offset"|"orbit",
    "aim", "fov", "roll", "frame", "ease", "shake"}]}. Or "generate": {"type": "follow|orbit|route|walk|overhead", ...}
    in place of keys. frame is thirds-left/right, golden-left/right, center, or [x, y]; lead "auto" leaves room ahead
    of the subject. The report covers wall and smoke clearance, visibility, framing, speed and jerks; the picture is
    the camera's own view over the shot.
    """
    path = Path(shots_file).resolve(strict=True)
    if shot is not None:
        if not re.fullmatch(r"[A-Za-z0-9_-]{1,48}", str(shot.get("name", ""))):
            raise ValueError("A shot needs a name of letters, numbers, - and _")
        spec = json.loads(path.read_text(encoding="utf-8"))
        spec["shots"] = [s for s in spec["shots"] if s["name"] != shot["name"]] + [shot]
        partial = path.with_suffix(".tmp")
        partial.write_text(json.dumps(spec, indent=1), encoding="utf-8")
        partial.replace(path)
        name = shot["name"]
    if not name:
        raise ValueError("Pass shot, or the name of one in the file")
    report = film.shotplan("plan", path, "--only", name)
    folder = path.parent / json.loads(path.read_text(encoding="utf-8")).get("out", "plans")
    return [report, Image(path=folder / f"{name}.sheet.png"), Image(path=folder / f"{name}.plan.png")]


@mcp.tool()
def shot_still(shots_file: str, name: str, ticks: list[int], port: int | None = None) -> list:
    """See a planned shot in the game itself: seek to each tick, stand the camera on the path, take the frame."""
    if not 1 <= len(ticks) <= 8:
        raise ValueError("Give 1-8 ticks")
    path = Path(shots_file).resolve(strict=True)
    return [Image(path=p) for p in film.stills(game_on(port), path, name, ticks, path.parent / "stills")]


def takes_folder(folder: str | None, shots: Path) -> Path:
    return Path(folder).resolve() if folder else shots.parent / "takes"


@mcp.tool()
def shot_render(shots_file: str, name: str, look: list[str] | None = None, folder: str | None = None,
                fps: int | None = None, port: int | None = None) -> list:
    """Render a planned shot and check the take: whole, moving, and on the planned path. Blocks until it is done.

    look is the list of console commands that make the picture, applied over a clean stock state. Capture 180-240 fps
    for anything that will be slowed down.
    """
    path = Path(shots_file).resolve(strict=True)
    result = film.take(game_on(port), film.planned(path, name), takes_folder(folder, path), name, look, fps)
    check = film.shotplan("takecheck", result["take"], "--allow-whip", "--shots", path, "--shot", name)
    sheet = film.frame_sheet(Path(result["take"]), Path(result["take"]) / "sheet.png")
    return [json.dumps(result, indent=1), check, Image(path=sheet)]


@mcp.tool()
def before_after(shots_file: str, name: str, look: list[str], folder: str | None = None, fps: int | None = None,
                 port: int | None = None, after_port: int | None = None, after_map: str | None = None) -> list:
    """Render a matched pair: the same shot as stock CS2 (every SOURCE:MVM effect off) and with the look.

    Fails unless both takes hold the same frames, ticks and camera, so they can be cut or wiped into each other. Returns
    a side-by-side picture and a wipe video. With after_port, the After renders in a second CS2 at the same time; that
    copy must have the same replay open. after_map ("de_mirage_rain 3415616810": map, Workshop item) plays the After on
    another map with the same layout; look may then be empty. `mirv_filmmaker altenv maps` lists the installed maps.
    """
    path = Path(shots_file).resolve(strict=True)
    result = film.pair(game_on(port), path, name, takes_folder(folder, path), look, fps,
                       game_on(after_port) if after_port else None, after_map)
    return [json.dumps(result, indent=1), Image(path=result["sheet"])]


@mcp.tool()
def take_frames(take: str, count: int = 6) -> list:
    """Look at a rendered take: its numbers against the studied camera paths, and evenly spaced frames."""
    bounded(count, 1, 24, "count")
    folder = Path(take).resolve(strict=True)
    sheet = film.frame_sheet(folder, folder / "sheet.png", count)
    return [json.dumps(film.take_info(folder), indent=1), Image(path=sheet)]


# ---------------------------------------------------------------- scene

@mcp.tool()
def scene_state(port: int | None = None) -> dict:
    """Read the open replay, tick, pause state, camera eye/angles/FOV, and camera ownership."""
    return request(port, "state")


@mcp.tool()
def scene_players(port: int | None = None) -> dict:
    """Read living replay subjects and their current world-space origins and eye positions."""
    return request(port, "players")


@mcp.tool()
def scene_objects(kind: Literal["props", "objects"] = "props", offset: int = 0, limit: int = 24,
                  port: int | None = None) -> dict:
    """List authored objects. Use props for CS2 models and objects for Environment lights, meshes and cameras."""
    bounded(offset, 0, 1000000, "offset")
    bounded(limit, 1, 40, "limit")
    return request(port, kind, str(offset), str(limit))


@mcp.tool()
def models_search(query: str, limit: int = 24, category: Literal["props", "foliage"] = "props",
                  port: int | None = None) -> dict:
    """Search CS2's mounted model catalog by words such as crate, palm tree or chair."""
    if not re.fullmatch(r"[A-Za-z0-9_ ./-]{1,80}", query) or not query.strip():
        raise ValueError("Enter 1–80 characters of model search terms")
    bounded(limit, 1, 40, "limit")
    return request(port, "models", str(limit), category, query)


@mcp.tool()
def world_info(port: int | None = None) -> dict:
    """Read map bounds and static collision coverage from the current replay's cache."""
    state = request(port, "state")
    _, _, info = map_geometry(state)
    return {"map": state["map"], "session": state["session"], "units": "Source world units, Z up",
            "collision": info.get("geometry"), "visual": info.get("visual"), "warnings": info.get("warnings", [])}


@mcp.tool()
def world_check(position: Vec3, clearance: float = 16, look_at: Vec3 | None = None,
                nearest: bool = False, check_dynamic: bool = False, port: int | None = None) -> dict:
    """Check a point against cached map geometry, with optional sightline, nearest clear point, and dynamic overlaps."""
    state = request(port, "state")
    point = vector(position)
    target = vector(look_at) if look_at is not None else None
    radius = bounded(clearance, 1, 512, "clearance")
    result = placement_check(state, point, radius, target, nearest)
    if check_dynamic:
        result["dynamic_overlaps"] = dynamic_overlaps(port, point, radius)
    return {"map": state["map"], "session": state["session"], **result}


@mcp.tool()
def world_trace(start: Vec3, end: Vec3, port: int | None = None) -> dict:
    """Find the first static map surface along a segment. Trace downward to find a floor or ledge."""
    state = request(port, "state")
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
                 fov: float | None = None, clearance: float = 16, session: str | None = None,
                 port: int | None = None) -> dict:
    """Move the free-camera eye to a checked destination. Supply pitch/yaw/roll or a visible look-at target."""
    state = request(port, "state")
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
    return request(port, "camera", session, *numbers((*point, *orientation, fov)))


@mcp.tool()
def camera_release(session: str | None = None, port: int | None = None) -> dict:
    """Release the free-camera override and return camera control to the replay."""
    return request(port, "release_camera", session_for_write(request(port, "state"), session))


@mcp.tool()
def prop_place(position: Vec3, clearance: float, model: str | None = None,
               prop_id: int | None = None, angles: Vec3 = (0, 0, 0), scale: float = 1,
               ground_snap: bool = False, avoid_dynamic: bool = False,
               session: str | None = None, port: int | None = None) -> dict:
    """Create a model prop by catalog path, or move an existing prop by ID.

    When ground_snap is False, clearance is a sphere radius about the model origin, including scale.
    When ground_snap is True, the prop's bottom rests on the floor below position and clearance is
    checked in open space above that floor (covering the model's horizontal radius and half-height).
    Set avoid_dynamic=True to reject overlaps with living players or other placed scene objects.
    """
    state = request(port, "state")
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
        overlaps = dynamic_overlaps(port, check_point, clearance, exclude_prop_id=prop_id)
        if overlaps:
            raise ValueError("Placement rejected: overlaps dynamic scene objects: "
                             + json.dumps(overlaps, ensure_ascii=False))
    return request(port, "place_prop", session, str(prop_id or 0), model or "-",
                   *numbers((*point, *orientation, scale, clearance)), "1" if ground_snap else "0")


@mcp.tool()
def prop_remove(prop_id: int, session: str | None = None, port: int | None = None) -> dict:
    """Remove a placed CS2 model prop by ID through the scene's undo and save path."""
    session = session_for_write(request(port, "state"), session)
    bounded(prop_id, 1, 1000000, "prop_id")
    return request(port, "remove_prop", session, str(prop_id))


@mcp.tool()
def scene_add_object(kind: Literal["point", "spot", "area", "camera"], position: Vec3,
                     angles: Vec3 = (0, 0, 0), fov: float = 90, clearance: float = 16,
                     session: str | None = None, port: int | None = None) -> dict:
    """Place an Environment light or saved camera with a clear anchor. Angles are pitch, yaw, roll."""
    state = request(port, "state")
    session = session_for_write(state, session)
    point, orientation = vector(position), vector(angles, 180)
    fov = bounded(fov, 1, 179, "fov")
    radius = bounded(clearance, 4, 512, "clearance") + 0.125
    require_clear(placement_check(state, point, radius, None, False))
    return request(port, "add_object", session, kind, *numbers((*point, *orientation, fov)))


@mcp.tool()
def scene_move_object(object_id: int, position: Vec3, angles: Vec3 = (0, 0, 0), fov: float = 90,
                      clearance: float = 16, session: str | None = None, port: int | None = None) -> dict:
    """Move an existing Environment light, mesh, or saved camera to a checked world pose."""
    state = request(port, "state")
    session = session_for_write(state, session)
    bounded(object_id, 1, 1000000, "object_id")
    point, orientation = vector(position), vector(angles, 180)
    fov = bounded(fov, 1, 179, "fov")
    radius = bounded(clearance, 4, 512, "clearance") + 0.125
    require_clear(placement_check(state, point, radius, None, False))
    return request(port, "move_object", session, str(object_id), *numbers((*point, *orientation, fov)))


@mcp.tool()
def scene_remove_object(object_id: int, session: str | None = None, port: int | None = None) -> dict:
    """Remove an existing Environment light, mesh, or saved camera by ID."""
    session = session_for_write(request(port, "state"), session)
    bounded(object_id, 1, 1000000, "object_id")
    return request(port, "remove_object", session, str(object_id))


@mcp.tool()
def scene_undo(session: str | None = None, port: int | None = None) -> dict:
    """Undo the most recent prop or Environment scene edit."""
    return request(port, "undo", session_for_write(request(port, "state"), session))


@mcp.tool()
def replay_control(action: Literal["pause", "resume", "seek"], tick: int | None = None,
                   session: str | None = None, port: int | None = None) -> dict:
    """Pause or resume the replay, or go to a tick and wait until it is there, paused."""
    session = session_for_write(request(port, "state"), session)
    if action == "seek":
        if tick is None:
            raise ValueError("seek requires a tick")
        bounded(tick, 0, 2147483647, "tick")
        return game_on(port).seek(tick)
    if tick is not None:
        raise ValueError("Only seek takes a tick")
    return request(port, action, session)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=default_port)
    parser.add_argument("--map-cache", type=Path, default=map_cache)
    parser.add_argument("--grid-cache", type=Path, default=grid_cache)
    options = parser.parse_args()
    if not 1 <= options.port <= 65535:
        parser.error("--port must be between 1 and 65535")
    default_port, map_cache, grid_cache = options.port, options.map_cache, options.grid_cache
    mcp.run(transport="stdio")
