"""Shoot planned shots in a running CS2: stills, takes, and matched Before/After pairs.

    python Python/cinematics/film.py still <shots.json> <shot> <tick,tick,...> [--port N]
    python Python/cinematics/film.py take  <shots.json> <shot> <folder> [--fps N] [--look FILE] [--port N]
    python Python/cinematics/film.py pair  <shots.json> <shot> <folder> --look FILE [--fps N]
                                           [--after-map "NAME [WORKSHOP-ITEM]"]
                                           [--port N] [--after-port N]

The shots file is shotplan.py's. A look file holds the console commands that make the After picture,
one per line (# starts a comment). `pair` renders the same path, ticks and frame rate twice, first
as stock CS2 with every SOURCE:MVM effect off, then with the look, and fails when the two takes'
cameras differ. --after-map plays the After on another map. With --after-port the After renders in a second CS2 at the same time.
"""
import argparse
import csv
import json
import re
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "lib"))
from mvm_agent import Game, GameError  # noqa: E402

SHOTPLAN = HERE / "shotplan.py"

# Everything SOURCE:MVM draws or changes, off. The same list runs before every take, so a look
# never inherits what the last one left behind.
STOCK = (
    "mirv_filmmaker effects reset camera",
    "mirv_filmmaker effects reset effects",
    "mirv_filmmaker effects reset look",
    "mirv_filmmaker effects reset ragdolls",
    "mirv_filmmaker handheld off",
    "mirv_filmmaker smoothview off",
    "mirv_filmmaker deathanim off",
    "mirv_filmmaker nervous off",
    "mirv_filmmaker methodacting off",
    "mirv_filmmaker environment off",
    "mirv_filmmaker nodes off",
    "mirv_filmmaker eventfx off",
    "mirv_filmmaker worldwarp off",
    "mirv_filmmaker cosmetics enabled 0",
    "mirv_relight off",
)
CLEAN = ("mirv_filmmaker hud off", "mirv_filmmaker xray off", "cl_hud_telemetry_frametime_show 0")

# Percentiles 10/25/50/75/90 of the 130 studied montage camera paths (Docs/features/film-craft.md).
REFERENCE = {
    "seconds": (0.58, 0.78, 1.36, 5.2, 7.9),
    "fov": (26, 45, 54, 90, 90),
    "roll": (0, 0, 4.8, 16, 29),
    "peak_speed": (114, 134, 295, 380, 689),
    "peak_turn": (13, 30, 50, 127, 617),
}


def quoted(text) -> str:
    text = str(text)
    if '"' in text or "\n" in text:
        raise ValueError("A path or name cannot hold quotes or line breaks")
    return f'"{text}"'


def shotplan(*args: str, timeout: float = 900) -> str:
    """Run the planner; its text output, or an error holding that output."""
    done = subprocess.run([sys.executable, str(SHOTPLAN), *map(str, args)], stdin=subprocess.DEVNULL,
                          capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=timeout)
    if done.returncode:
        raise RuntimeError((done.stdout + done.stderr).strip()[-4000:])
    return done.stdout


def planned(shots: Path, name: str) -> dict:
    """{campath, shakes, range, fps} of one shot, as the planner solved it."""
    return json.loads(shotplan("markers", shots, name))


def look_lines(path: Path) -> list[str]:
    lines = [line.strip() for line in Path(path).read_text(encoding="utf-8-sig").splitlines()]
    return [line for line in lines if line and not line.startswith("#")]


def go_stock(game: Game) -> None:
    game.say(*STOCK, *CLEAN)
    status = game.say("mirv_filmmaker environment status")
    if "enabled=0" not in status:
        raise GameError("The environment effects did not switch off: " + status[:200])


def apply_look(game: Game, look: list[str]) -> None:
    """Run a look's commands. A world scene keeps the map it was made on, so it is bound to this one first."""
    for line in ["mirv_filmmaker environment bind", *look]:
        said = game.say(line).strip()
        if said.startswith("environment: "):  # the environment answers a refused line only
            raise GameError(f"The game refused '{line}': {said[13:200]}")


def still_there(game: Game) -> list[str]:
    """What a stock pass cannot switch off: things placed in this demo's scene."""
    left = []
    count = game.request("props", "0", "1").get("total", 0)
    if count:
        left.append(f"{count} placed prop(s)")
    return left


def play_on(game: Game, world: str | None, timeout: float = 240) -> str:
    """Play the replay on another map ("de_mirage_rain 3415616810": map, Workshop item), or with None
    on its own. Returns what the game says it plays on. The replay reloads, so this is not a look."""
    status = game.say("mirv_filmmaker altenv status")
    now = game.status()["map"]
    if not world and status.startswith("altenv: off"):
        return now
    if world:
        if not re.fullmatch(r"[\w./-]+( \d+)?", world):
            raise ValueError('Write the map as "name" or "name workshop-item"')
        if now == world.split()[0].rsplit("/", 1)[-1]:
            return now
        game.say(f"mirv_filmmaker altenv pick {world}", "mirv_filmmaker altenv auto")
        def aligned(_):
            line = game.say("mirv_filmmaker altenv status")
            if "do not share a layout" in line or "could not be matched" in line:
                raise GameError(f"{world} does not line up with the replay's map")
            return "already line up" in line or "Matched." in line
        game.wait(aligned, 90, "The map alignment", every=1)
    told = game.say("mirv_filmmaker altenv apply" if world else "mirv_filmmaker altenv off")
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:  # the hook cannot answer while the level loads
        time.sleep(1)
        try:
            state = game.status()
        except GameError:
            continue
        if state["map"] != now and state["tick"] >= 0 and not state["busy"]:
            return state["map"]
    raise GameError(f"The replay did not move to {world or 'its own map'}: {told.strip()[:400]}")


def snapshot(game: Game, target: Path, timeout: float = 15) -> Path:
    """Save the next frame the game presents, as a PNG."""
    target = Path(target)
    target.parent.mkdir(parents=True, exist_ok=True)
    raw = target.with_suffix(".frame.bmp").resolve()
    raw.unlink(missing_ok=True)
    game.say(f"mirv_filmmaker snapshot {quoted(raw)}")
    deadline = time.monotonic() + timeout
    while True:
        try:
            with Image.open(raw) as image:
                image.load()
                image.convert("RGB").save(target)
            break
        except (OSError, SyntaxError):  # not there yet, or half written
            if time.monotonic() > deadline:
                raise GameError(f"The game did not write a frame within {timeout:g} s (is it minimized?)")
            time.sleep(0.1)
    raw.unlink(missing_ok=True)
    return target


def release_view(game: Game) -> None:
    """Take the view back from whatever holds it, so the next camera is the only one."""
    game.say("mirv_filmmaker follow stop", "mirv_filmmaker follow clear", "mirv_filmmaker marker previewstop",
             "mirv_filmmaker camtl stop", "mirv_input end")


def stills(game: Game, shots: Path, name: str, ticks: list[int], folder: Path) -> list[Path]:
    """The game's own frame on a planned shot's pose, at each tick."""
    release_view(game)
    game.say("mirv_filmmaker editor off", "r_drawviewmodel 0", "mirv_filmmaker blackout on", "cl_drawhud 0", *CLEAN)
    out = []
    try:
        for tick in ticks:
            game.seek(tick)
            pose = shotplan("pose", shots, name, tick).splitlines()[0]
            game.say("mirv_input camera", *pose.split(";;"))
            time.sleep(0.6)  # the pose, then a few frames of streaming and temporal history
            out.append(snapshot(game, Path(folder) / f"{name}_{tick}.png"))
    finally:
        game.say("mirv_input end", "mirv_filmmaker blackout off", "cl_drawhud 1", "r_drawviewmodel 1")
    return out


def take(game: Game, shot: dict, folder: Path, name: str, look: list[str] | None = None,
         fps: int | None = None, timeout: float = 1800) -> dict:
    """Render one take: stock first, then `look` on top. Returns the take's folder and motion."""
    folder = Path(folder).resolve()
    folder.mkdir(parents=True, exist_ok=True)
    first, last = shot["range"]
    fps = int(fps or shot["fps"])
    status = game.status()
    if status["rendering"]:
        raise GameError("This game is already rendering")
    if not status["demo"]:
        raise GameError("Open the replay first")
    # The replay returns to where it was after every render, so wait for it just before the shot.
    game.wait(lambda s: not s["busy"], 300, "The end of the last seek")
    if not 0 <= first - game.status()["tick"] <= 2000:
        game.seek(max(first - 200, 1))
    release_view(game)
    go_stock(game)
    if look:
        apply_look(game, look)
    # The editor saves the path it holds when it opens, so it opens before the new path goes in.
    game.say("mirv_filmmaker editor on", "mirv_filmmaker render open")
    session = game.request("state")["session"]
    game.request("set_path", session, json.dumps(shot["campath"], separators=(",", ":")))
    game.say("mirv_filmmaker pathshake clearall", "mirv_filmmaker pathshake on",
             *(f"mirv_filmmaker pathshake set {index} {style} {intensity} {speed}"
               for index, style, intensity, speed in shot["shakes"]))
    checked = game.say(
        f"mirv_filmmaker render output path {quoted(folder)}", f"mirv_filmmaker render output project {quoted(name)}",
        f"mirv_filmmaker render output fps {fps}", "mirv_filmmaker render pass hud none",
        # The path camera sets the range to the whole path, so the shot's own range goes in after it.
        "mirv_filmmaker render camera path", f"mirv_filmmaker render range custom {first} {last + 1}",
        "mirv_filmmaker render validate")
    if "validation failed" in checked:
        raise GameError(checked[-1500:])
    before = {p for p in folder.iterdir() if p.is_dir()}
    started = time.monotonic()
    reply = game.say("mirv_filmmaker render start")
    if "cannot start" in reply or "open the Render workspace" in reply:
        raise GameError(reply.strip())
    try:
        game.wait(lambda s: s["rendering"], 60, "The render start")
    except GameError:
        if not {p for p in folder.iterdir() if p.is_dir()} - before:  # a very short take can already be done
            raise
    status = game.wait(lambda s: not s["rendering"], timeout, "The render", every=1)
    made = sorted((p for p in folder.iterdir() if p.is_dir() and p not in before), key=lambda p: p.stat().st_mtime)
    if not made:
        raise GameError(f"The render left no take in {folder}: {status['render']['error']}")
    info = take_info(made[-1])
    info["render_seconds"] = round(time.monotonic() - started, 1)
    if info["status"] != "completed" or info["frames"] != info["frames_expected"]:
        raise GameError(f"The take is not whole: {json.dumps(info)}; {status['render']['error']}")
    return info


def frames_csv(folder: Path) -> dict[str, np.ndarray]:
    with open(Path(folder) / "frames.csv", newline="") as file:
        rows = list(csv.DictReader(file))
    if not rows:
        raise RuntimeError(f"{folder} has no recorded frames")
    return {key: np.array([float(row[key]) for row in rows]) for key in rows[0]}


def video_of(folder: Path) -> Path | None:
    return next((p for pattern in ("*.mp4", "*.mov", "*.avi") for p in sorted(Path(folder).rglob(pattern))), None)


def take_info(folder: Path) -> dict:
    """What a rendered take is, and how its camera moved next to the studied montage paths."""
    folder = Path(folder)
    manifest = json.loads((folder / "manifest.json").read_text(encoding="utf-8-sig"))
    rows = frames_csv(folder)
    fps = manifest.get("captureFps") or 64
    position = np.stack([rows["camera_x"], rows["camera_y"], rows["camera_z"]], 1)
    speed = np.linalg.norm(np.diff(position, axis=0), axis=1) * fps
    turn = angle_between(rows, rows, 1) * fps
    motion = {
        "seconds": len(rows["fov"]) / fps,
        "fov": float(np.median(rows["fov"])),
        "roll": float(np.median(np.abs(rows["roll"]))),
        "peak_speed": float(speed.max(initial=0)),
        "peak_turn": float(turn.max(initial=0)),
    }
    video = video_of(folder)
    return {
        "take": str(folder), "video": str(video) if video else None, "status": manifest.get("status"),
        "frames": manifest.get("framesWritten"), "frames_expected": manifest.get("framesExpected"),
        "fps": fps, "size": [manifest.get("width"), manifest.get("height")],
        "ticks": [manifest.get("startTick"), manifest.get("endTickExclusive")],
        "motion": {key: round(value, 2) for key, value in motion.items()},
        "against_references": {key: place(value, REFERENCE[key]) for key, value in motion.items()},
    }


def place(value: float, percentiles: tuple) -> str:
    """Where a number sits in the studied paths."""
    low, q1, _, q3, high = percentiles
    if value < low:
        return f"lower than 90% of the references (typical {q1:g}-{q3:g})"
    if value > high:
        return f"higher than 90% of the references (typical {q1:g}-{q3:g})"
    return f"in their usual range (typical {q1:g}-{q3:g})"


def angle_between(a: dict, b: dict, shift: int = 0) -> np.ndarray:
    """Degrees between a's view and b's, frame by frame; `shift` compares with a later frame of b."""
    def rotation(rows):
        from scipy.spatial.transform import Rotation
        return Rotation.from_euler("ZYX", np.stack([rows["yaw"], rows["pitch"], rows["roll"]], 1), degrees=True)
    first, second = rotation(a), rotation(b)
    count = min(len(first), len(second)) - shift
    if count <= 0:
        return np.zeros(0)
    return np.degrees((first[:count].inv() * second[shift:shift + count]).magnitude())


def same_camera(before: Path, after: Path) -> dict:
    """Whether two takes can be cut or wiped into each other: same frames, ticks and camera."""
    a, b = frames_csv(before), frames_csv(after)
    frames = len(a["fov"]), len(b["fov"])
    count = min(frames)
    apart = np.linalg.norm(np.stack([a[k][:count] - b[k][:count] for k in ("camera_x", "camera_y", "camera_z")]), axis=0)
    result = {
        "frames": frames,
        "position_error": round(float(apart.max()), 3),
        "angle_error": round(float(angle_between(a, b).max()), 3),
        "fov_error": round(float(np.abs(a["fov"][:count] - b["fov"][:count]).max()), 3),
        "tick_error": int(np.abs(a["demo_tick"][:count] - b["demo_tick"][:count]).max()),
    }
    result["match"] = (frames[0] == frames[1] and result["position_error"] <= 0.5 and result["angle_error"] <= 0.1
                       and result["fov_error"] <= 0.1 and result["tick_error"] <= 1)
    return result


def ffmpeg(*args) -> None:
    done = subprocess.run(["ffmpeg", "-v", "error", "-y", *map(str, args)], stdin=subprocess.DEVNULL,
                          capture_output=True, text=True)
    if done.returncode:
        raise RuntimeError("ffmpeg: " + done.stderr.strip()[-1500:])


def frame_sheet(folder: Path, out: Path, count: int = 6, columns: int = 2, width: int = 640) -> Path:
    """Evenly spaced frames of a take's video in one picture."""
    video = video_of(folder)
    if video is None:
        raise RuntimeError(f"{folder} has no video")
    total = len(frames_csv(folder)["fov"])
    count = max(1, min(count, total))
    wanted = sorted({round(i * (total - 1) / max(1, count - 1)) for i in range(count)})
    pick = "+".join(f"eq(n\\,{n})" for n in wanted)
    rows = -(-len(wanted) // columns)
    ffmpeg("-i", video, "-vf", f"select='{pick}',scale={width}:-2,tile={columns}x{rows}", "-fps_mode", "vfr",
           "-frames:v", 1, out)
    return Path(out)


def pair_sheet(before: Path, after: Path, out: Path, count: int = 4) -> Path:
    """Before on the left, After on the right, at the same frames."""
    out = Path(out)
    halves = [out.with_name(f"{out.stem}.{side}.png") for side in ("before", "after")]
    for folder, half in zip((before, after), halves):
        frame_sheet(folder, half, count, columns=1)
    ffmpeg("-i", halves[0], "-i", halves[1], "-filter_complex", "hstack=inputs=2", "-frames:v", 1, out)
    for half in halves:
        half.unlink(missing_ok=True)
    return out


def wipe_video(before: Path, after: Path, out: Path) -> Path:
    """A clean left-to-right wipe from Before to After over the middle of the shot."""
    seconds = take_info(before)["motion"]["seconds"]
    start, span = seconds * 0.35, seconds * 0.3
    edge = f"W*clip((T-{start:.4f})/{span:.4f}\\,0\\,1)"
    # Both takes hold the same frames, so setpts only drops the container's start offset.
    ffmpeg("-i", video_of(before), "-i", video_of(after), "-filter_complex",
           f"[0:v]setpts=PTS-STARTPTS[a];[1:v]setpts=PTS-STARTPTS[b];[a][b]blend=all_expr='if(lt(X\\,{edge})\\,B\\,A)'",
           "-c:v", "libx264", "-crf", 16, "-pix_fmt", "yuv420p", "-an", out)
    return Path(out)


def pair(game: Game, shots: Path, name: str, folder: Path, look: list[str], fps: int | None = None,
         after_game: Game | None = None, after_map: str | None = None) -> dict:
    """The same shot as stock CS2 and with the look, the other map, or both, checked to be the same camera."""
    if not look and not after_map:
        raise ValueError("A Before/After pair needs the look's commands or another map")
    shot, folder = planned(shots, name), Path(folder).resolve()
    left = still_there(game)
    two = after_game is not None and after_game.port != game.port
    if two:
        demos = [Path(g.status()["demo"]).name for g in (game, after_game)]
        if demos[0] != demos[1] and not after_map:
            raise GameError(f"The two games play different replays: {demos[0]} and {demos[1]}")

    def side(g: Game, part: str, lines: list[str] | None, world: str | None) -> dict:
        play_on(g, world)
        return take(g, shot, folder / part, f"{name}-{part}", lines, fps)
    jobs = ((game, "before", None, None), (after_game or game, "after", look, after_map))
    if two:
        with ThreadPoolExecutor(2) as pool:
            takes = [job.result() for job in [pool.submit(side, *job) for job in jobs]]
    else:
        takes = [side(*job) for job in jobs]
    before, after = (Path(info["take"]) for info in takes)
    result = {"before": takes[0], "after": takes[1], "camera": same_camera(before, after)}
    if left:
        result["warning"] = "The Before still shows " + ", ".join(left)
    if not result["camera"]["match"]:
        raise RuntimeError("The two takes do not line up, so they cannot be cut together: " + json.dumps(result["camera"]))
    result["sheet"] = str(pair_sheet(before, after, folder / f"{name}-pair.png"))
    result["wipe"] = str(wipe_video(before, after, folder / f"{name}-wipe.mp4"))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    for command in ("still", "take", "pair"):
        p = commands.add_parser(command)
        p.add_argument("shots", type=Path)
        p.add_argument("shot")
        p.add_argument("--port", type=int, default=29010)
        if command == "still":
            p.add_argument("ticks", type=lambda text: [int(t) for t in text.split(",")])
            p.add_argument("--folder", type=Path)
        else:
            p.add_argument("folder", type=Path)
            p.add_argument("--fps", type=int)
            p.add_argument("--look", type=Path)
        if command == "pair":
            p.add_argument("--after-map")
            p.add_argument("--after-port", type=int)
    args = parser.parse_args()
    game = Game(args.port)
    if args.command == "still":
        print("\n".join(map(str, stills(game, args.shots, args.shot, args.ticks, args.folder or args.shots.parent / "stills"))))
        return
    look = look_lines(args.look) if args.look else []
    if args.command == "take":
        result = take(game, planned(args.shots, args.shot), args.folder, args.shot, look, args.fps)
        print(shotplan("takecheck", result["take"], "--allow-whip", "--shots", args.shots, "--shot", args.shot))
    else:
        result = pair(game, args.shots, args.shot, args.folder, look, args.fps,
                      Game(args.after_port) if args.after_port else None, args.after_map)
    print(json.dumps(result, indent=1))


if __name__ == "__main__":
    main()
