"""The map's own sounds as speakers: ambient sounds, sound event points and soundscapes.

`MapDataTool scene-entities` lists the sound entities with the sound events they start and the
facts of every sound file those events play (rate, loop points, duration). Each event layer that
plays files becomes one speaker at its entity:

* a file with loop points plays its intro once and then loops for the whole take;
* an event with `enable_retrigger` plays again after a random wait between its retrigger
  interval bounds (seeded by the entity, so a re-import sounds the same);
* anything else plays once from the take's first frame.

Blender's sound strips cannot repeat, so each speaker plays one mono track mixed from those
repeats, written to the cache. The audio is decoded from the installed game with Source 2 Viewer
and never leaves the cache. In the game only the soundscape the player stands in plays; here every
soundscape plays at once, fading with distance from its entity (its radius as the reference
distance), so the camera hears the ones near it.

Sound event types other than the plain layered `csgo_mega` events (mixer groups, operator stacks,
pitch and filter curves, occlusion) are not rebuilt.
"""

import hashlib
import json
import random
import re
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory


RATE = 48000
MIN_SECONDS = 30.0
STARTS_SILENT = 16
NOT_LOOPED = 32


def number(value, default):
    if isinstance(value, bool):
        return float(value)
    if isinstance(value, (int, float)):
        return float(value)
    if isinstance(value, str):
        try:
            return float(value.split()[0])
        except (ValueError, IndexError):
            return default
    if isinstance(value, list) and value:
        return number(value[0], default)
    return default


def truthy(value):
    if isinstance(value, str):
        return value.strip().lower() not in ("", "0", "false", "no")
    return bool(value)


def entity_events(entity):
    """(event names, volume scale, reference distance or None) of an entity that plays at spawn,
    or None when it starts silent."""
    kind = entity.get("classname", "")
    p = entity.get("properties", {})
    if truthy(p.get("startdisabled")):
        return None
    if kind == "ambient_generic":
        flags = int(number(p.get("spawnflags"), 0))
        if flags & STARTS_SILENT:
            return None
        name = p.get("message")
        volume = number(p.get("health"), 10.0) / 10.0
        radius = number(p.get("radius"), 0.0)
        return ([name] if isinstance(name, str) and name else [], volume, radius or None)
    if kind.startswith("env_soundscape"):
        name = p.get("soundscape")
        radius = number(p.get("radius"), 0.0)
        return ([name] if isinstance(name, str) and name else [], 1.0, radius if radius > 0 else None)
    if kind.startswith("snd_event_"):
        if not truthy(p.get("startonspawn")):
            return None
        name = p.get("soundname") or p.get("soundeventname")
        volume = number(p.get("volume"), 1.0)
        return ([name] if isinstance(name, str) and name else [], volume, None)
    return None


def event_files(event):
    files = []
    for key, value in event.items():
        if not key.startswith("vsnd_files"):
            continue
        for item in value if isinstance(value, list) else [value]:
            if isinstance(item, str) and item.lower().endswith((".vsnd", ".vsnd_c")):
                files.append(item.replace('\\', '/').lower().removesuffix("_c"))
    return files


def event_layers(name, events, volume=1.0, seen=None):
    """Every event in the tree under `name` that plays files: (event, files, volume)."""
    seen = set() if seen is None else seen
    if name in seen or name not in events:
        return []
    seen.add(name)
    event = events[name]
    if not isinstance(event, dict):
        return []
    volume *= number(event.get("volume"), 1.0)
    layers = []
    files = event_files(event)
    if files:
        layers.append((event, files, volume))
    for key, value in event.items():
        if key.startswith("vsnd_files"):
            continue
        for item in value if isinstance(value, list) else [value]:
            if isinstance(item, str) and item in events:
                layers.extend(event_layers(item, events, volume, seen))
    return layers


def reach(event, fallback):
    """The distance the event fades out over, in Source units."""
    curve = event.get("distance_volume_mapping_curve")
    points = []
    if isinstance(curve, list):
        for item in curve:
            if isinstance(item, list) and len(item) >= 2:
                points.append((number(item[0], 0.0), number(item[1], 0.0)))
    if points:
        audible = [distance for distance, gain in points if gain > 0.001]
        return max(audible or [points[-1][0]])
    return number(event.get("distance_max"), fallback)


def schedule(event, facts, seconds, seed):
    """[(start seconds, loop)] the layer plays at over `seconds`."""
    looped = facts.get("loopStart", -1) >= 0
    if looped:
        return [(0.0, True)]
    if truthy(event.get("enable_retrigger")):
        low = max(number(event.get("retrigger_interval_min"), 1.0), 0.05)
        high = max(number(event.get("retrigger_interval_max"), low), low)
        rng = random.Random(seed)
        starts, at = [], rng.uniform(0.0, high)
        while at < seconds:
            starts.append((at, False))
            at += rng.uniform(low, high)
        return starts
    return [(0.0, False)]


def sound_facts(resource, packages, converter):
    """Read PCM sound headers when the package lacks the usual CTRL metadata."""
    for package in packages:
        result = subprocess.run([str(converter), "-i", str(package), "-f", resource + "_c",
                                 "--block", "DATA"], capture_output=True, text=True,
                                errors="replace", check=False)
        if result.returncode:
            continue
        fields = dict(re.findall(r"(?m)^[ \t]*(Sample Rate|LoopStart|LoopEnd):[ \t]*(-?\d+)", result.stdout))
        if "Sample Rate" in fields:
            return dict(rate=int(fields["Sample Rate"]), loopStart=int(fields.get("LoopStart", -1)),
                        loopEnd=int(fields.get("LoopEnd", 0)))
    return None


def decode_sound(resource, packages, converter, cache):
    """The decoded audio of a game sound, cached; None when it cannot be read."""
    folder = cache / "sounds"
    for suffix in (".wav", ".mp3"):
        existing = folder / (resource.removesuffix(".vsnd") + suffix)
        if existing.is_file() and existing.stat().st_size:
            return existing
    folder.mkdir(parents=True, exist_ok=True)
    for package in packages:
        with TemporaryDirectory(dir=folder, prefix="decode-") as directory:
            result = subprocess.run([str(converter), "-i", str(package), "-f", resource + "_c", "-d", "-o", directory,
                                     "--quiet"], capture_output=True, check=False)
            if result.returncode:
                continue
            for suffix in (".wav", ".mp3"):
                staged = Path(directory) / (resource.removesuffix(".vsnd") + suffix)
                if staged.is_file() and staged.stat().st_size:
                    target = folder / staged.relative_to(directory)
                    target.parent.mkdir(parents=True, exist_ok=True)
                    staged.replace(target)
                    return target
    return None


def lossless_track(file, memo):
    """Losslessly pack generated PCM; never transcode a user's audio. Verify exact samples.

    Blender/Audaspace builds without FLAC (or with padded final blocks) keep the WAV.
    This caps temporary memory and keeps the original long-track streaming behavior.
    """
    import aud
    import numpy as np

    if file in memo:
        return memo[file]
    memo[file] = file
    try:
        if file.stat().st_size > 16 * 1024 * 1024:
            return file
        # Cache the result with a digest, not just a nonempty-file check. Do not trust
        # stale output, or use a file that is still being written by another worker.
        with file.open("rb") as src:
            identity = hashlib.file_digest(src, "sha256").hexdigest()
        dest = file.with_name("pcm-" + identity[:32] + ".flac")
        check = dest.with_suffix(".sha256")
        if check.is_file() and dest.is_file():
            with dest.open("rb") as stream:
                if check.read_text(encoding="ascii") == identity + ":" + hashlib.file_digest(stream, "sha256").hexdigest():
                    memo[file] = dest
                    return dest
        with TemporaryDirectory(dir=file.parent, prefix="flac-") as directory:
            temp = Path(directory) / dest.name
            original = aud.Sound(str(file))
            original.write(str(temp), RATE, aud.CHANNELS_MONO, aud.FORMAT_S16,
                           aud.CONTAINER_FLAC, aud.CODEC_FLAC, 0, 4096)
            if not 0 < temp.stat().st_size < file.stat().st_size:
                return file
            verify = aud.Sound(str(temp))
            exact = original.specs == verify.specs and np.array_equal(original.data(), verify.data())
            del verify
            if not exact:
                return file
            with temp.open("rb") as stream:
                checksum = identity + ":" + hashlib.file_digest(stream, "sha256").hexdigest()
            marker = temp.with_suffix(".sha256")
            marker.write_text(checksum, encoding="ascii")
            temp.replace(dest)
            marker.replace(check)
            memo[file] = dest
            return dest
    except (OSError, AttributeError, ValueError, TypeError, aud.error):
        return file


def mix_track(file, facts, starts, seconds, target):
    """Mono track of `file` played at `starts`, written to `target`."""
    import aud
    import numpy as np
    import wave

    if target.is_file() and target.stat().st_size == 44 + 2 * round(seconds * RATE):
        return target
    # Normalize each source once. Audaspace cannot mix differing sample rates
    # and seeking through its looped resampler can silently drop later repeats.
    sound = aud.Sound(str(file)).rechannel(aud.CHANNELS_MONO).resample(RATE, 2)
    samples = sound.data().reshape(-1)
    rate = max(facts.get("rate", RATE) or RATE, 1)
    begin = round(facts.get("loopStart", -1) * RATE / rate)
    end = round(facts.get("loopEnd", 0) * RATE / rate)
    end = min(end, len(samples)) if end > begin else len(samples)
    plays = [(round(at * RATE), looped and 0 <= begin < end) for at, looped in starts]
    target.parent.mkdir(parents=True, exist_ok=True)
    # Separate workers can build the same entry concurrently.
    from uuid import uuid4
    staging = target.with_name(f"{target.stem}.{uuid4().hex}.partial.wav")
    # The FFmpeg-backed write() can pad or reject a partial final audio frame.
    # Write exact PCM sample counts and bound memory for long takes.
    count = round(seconds * RATE)
    try:
        with wave.open(str(staging), "wb") as stream:
            stream.setparams((1, 2, RATE, count, "NONE", ""))
            for start in range(0, count, 60 * RATE):
                stop = min(count, start + 60 * RATE)
                mixed = np.zeros(stop - start, dtype=np.float32)
                for at, looped in plays:
                    first = max(at, start)
                    last = min(stop, at + (end if looped else len(samples)))
                    if last > first:
                        mixed[first - start:last - start] += samples[first - at:last - at]
                    if looped and stop > at + end:
                        first = max(start, at + end)
                        indices = np.arange(first - at - end, stop - at - end) % (end - begin)
                        mixed[first - start:] += samples[begin + indices]
                pcm = np.rint(np.clip(mixed, -1, 1) * 32767).astype("<i2")
                stream.writeframesraw(pcm.tobytes())
        staging.replace(target)
    finally:
        staging.unlink(missing_ok=True)
    return target


def template_speaker(scene):
    """A speaker with a sound strip; only the operator makes strips, copies keep theirs."""
    import bpy

    with bpy.context.temp_override(scene=scene, view_layer=scene.view_layers[0]):
        bpy.ops.object.speaker_add(location=(0.0, 0.0, 0.0))
        template = bpy.context.view_layer.objects.active
    for track in template.animation_data.nla_tracks:
        for strip in track.strips:
            strip.frame_start = scene.frame_start
    return template


def add_map_sounds(scene, scene_document, collection, packages, converter, cache, source_position, unit, pack=False):
    """Speakers for the map's sounds at spawn. Returns (speakers, layers that could not be played)."""
    import aud
    import bpy

    from blender_take_cache import cached_metadata, source_stamp

    input_stamp = source_stamp((*packages, converter))
    events = scene_document.get("soundEvents", {})
    facts_by_file = dict(scene_document.get("sounds", {}))
    fps = scene.render.fps / scene.render.fps_base
    seconds = max((scene.frame_end - scene.frame_start + 1) / fps, MIN_SECONDS)
    template = None
    packed_tracks = {}
    made, missing = 0, 0
    for index, entity in enumerate(scene_document.get("entities", [])):
        found = entity_events(entity)
        if not found:
            continue
        names, volume, radius = found
        for name in names:
            for layer, (event, files, layer_volume) in enumerate(event_layers(name, events, volume)):
                files = [item for item in files if re.fullmatch(r"[a-z0-9_./ -]+", item)
                         and not item.startswith("/") and ".." not in Path(item).parts]
                file = next((item for item in files if facts_by_file.get(item)), None)
                if file is None:
                    for item in files:
                        if item not in facts_by_file:
                            facts_by_file[item] = cached_metadata(
                                cache, "sound", [item, input_stamp], lambda: sound_facts(item, packages, converter))
                        if facts_by_file[item]:
                            file = item
                            break
                if file is None:
                    missing += 1
                    continue
                facts = facts_by_file[file]
                decoded = decode_sound(file, packages, converter, cache)
                if decoded is None:
                    missing += 1
                    continue
                seed = f"{entity.get('origin')}:{name}:{layer}"
                starts = schedule(event, facts, seconds, seed)
                key = hashlib.sha256(json.dumps(["pcm-v2", file, facts, starts, seconds, RATE]).encode()).hexdigest()[:16]
                try:
                    track = mix_track(decoded, facts, starts, seconds, cache / "sounds" / "tracks" / f"{key}.wav")
                except aud.error as error:
                    print(f"SourceMVM: skipped map sound {file}: {error}", flush=True)
                    missing += 1
                    continue
                if pack:
                    track = lossless_track(track, packed_tracks)
                if template is None:
                    template = template_speaker(scene)
                    if template.animation_data is None or not template.animation_data.nla_tracks:
                        raise RuntimeError("Blender did not give the new speaker a sound strip.")
                obj = template.copy()
                obj.animation_data.nla_tracks[0].strips[0].frame_start = scene.frame_start
                obj.data = bpy.data.speakers.new(f"{name} {layer + 1}")
                obj.data.sound = bpy.data.sounds.load(str(track), check_existing=True)
                obj.data.volume = min(max(layer_volume, 0.0), 10.0)
                distance = reach(event, 0.0)
                reference = radius if radius else (distance * 0.1 if distance > 0 else 0.0)
                obj.data.distance_reference = max(reference, 16.0) * unit
                if distance > 0:
                    obj.data.distance_max = max(distance, reference) * unit
                obj.name = obj.data.name
                obj.location = source_position(entity.get("origin", (0.0, 0.0, 0.0)))
                obj["source_sound_event"] = name
                obj["source_sound_file"] = file
                for users in obj.users_collection:
                    users.objects.unlink(obj)
                collection.objects.link(obj)
                made += 1
    if template is not None:
        data = template.data
        bpy.data.objects.remove(template)
        if data is not None and not data.users:
            bpy.data.speakers.remove(data)
    return made, missing
