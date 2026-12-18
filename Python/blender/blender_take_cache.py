"""Small immutable export inputs, never scene state, scripts or Blender datablocks."""

import hashlib
import json
from pathlib import Path
from tempfile import TemporaryDirectory


def source_stamp(files):
    """Invalidate metadata when any source/tool moves, changes, appears or disappears."""
    stamp = []
    for path in files:
        path = Path(path).resolve()
        try:
            stat = path.stat()
            stamp.append((str(path), stat.st_size, stat.st_mtime_ns))
        except FileNotFoundError:
            stamp.append((str(path), None, None))
    return stamp


def digest(data):
    return hashlib.sha256(data).hexdigest()


def cached_metadata(cache, kind, inputs, read):
    """Cache successful JSON results only. A torn/corrupt or unavailable cache is a miss."""
    if cache is None:
        return read()
    tag = digest(json.dumps(["metadata-1", kind, inputs], sort_keys=True).encode())
    folder = Path(cache) / "metadata"
    target = folder / (tag + ".json")
    try:
        if target.stat().st_size <= 64 * 1024 * 1024:
            header, payload = target.read_bytes().split(b"\n", 1)
            if header == digest(tag.encode() + payload).encode():
                return json.loads(payload)
    except (OSError, ValueError, RecursionError):
        pass
    result = read()
    if result is not None:
        try:
            payload = json.dumps(result, separators=(",", ":"), allow_nan=False).encode()
            if len(payload) + 65 <= 64 * 1024 * 1024:
                folder.mkdir(exist_ok=True, parents=True)
                with TemporaryDirectory(dir=folder, prefix="publish-") as tmp:
                    staged = Path(tmp) / "metadata.json"
                    staged.write_bytes(digest(tag.encode() + payload).encode() + b"\n" + payload)
                    staged.replace(target)
        except (OSError, TypeError, ValueError, RecursionError):
            pass
    return result
