"""Crop a loaded map to a light area around one of its locations. No Blender imports here.

A built CS2 map is millions of triangles spread over thousands of objects: the
whole of Dust II or Mirage lands in a scene whenever a rig needs one bombsite.
A crop keeps only the geometry near the place being composed in, plus the
map's real sun and HDR sky, so the viewport and Cycles only evaluate the room
that is on camera.

The crop volume
---------------
A crop is a box of half-extent ``radius`` centred on the map location, in
Blender metres. A box is used rather than a sphere for the objects that cross
the boundary: its straight cuts read as a deliberate diorama edge, where a
sphere leaves a ragged one. Both intersection tests are here -- the box one
drives ``classify`` and the sphere one is available for callers that want a
rounded volume -- and a box that merely pokes a little way out (``EDGE_SLACK``)
is left whole, so props at the edge keep their shape.

Lights
------
Every ``SUN`` light is always kept: it is the map's real ``light_environment``
and its direction and strength are what the sky was calibrated against. The
map's interior lamps are kept within ``LIGHT_REACH`` times the radius, a small
outward margin so a lamp just inside a wall still lights the room inside the
crop.

State
-----
``CropState`` is what the panel shows and what a saved file remembers: the
location's label, the radius, and the kept/total counts of objects, lights and
triangles. It round-trips through JSON, which Blender stores as a small custom
property on the scene.
"""

from __future__ import annotations

import json
import math
from dataclasses import dataclass

MIN_RADIUS = 5.0  # metres
MAX_RADIUS = 150.0  # metres
DEFAULT_RADIUS = 25.0  # metres
LIGHT_REACH = 1.15  # interior lamps are kept within radius * this
EDGE_SLACK = 2.0  # metres an object may poke past the crop box and stay whole

KEEP = "keep"
CULL = "cull"
CUT = "cut"

MODE_CROP = "crop"
MODE_LIVE = "live"
LIVE_MIN_STEP = 0.75  # metres the camera moves before live streaming updates
LIVE_STEP_FRACTION = 0.06  # fraction of radius for larger view bubbles

STATE_VERSION = 1


def clamp_radius(value) -> float:
    """A radius kept inside the range the panel and the crop volume allow."""
    try:
        radius = float(value)
    except (TypeError, ValueError):
        return DEFAULT_RADIUS
    if not math.isfinite(radius):
        return DEFAULT_RADIUS
    return min(MAX_RADIUS, max(MIN_RADIUS, radius))


def light_reach(radius: float) -> float:
    """How far from the crop centre an interior lamp may sit and still be kept."""
    return clamp_radius(radius) * LIGHT_REACH


@dataclass(frozen=True)
class AABB:
    """An axis-aligned bounding box in Blender metres."""

    minimum: tuple[float, float, float]
    maximum: tuple[float, float, float]

    @classmethod
    def from_points(cls, points) -> "AABB":
        """The box around every point given, which may be any 3-value sequence."""
        points = [tuple(float(value) for value in point[:3]) for point in points]
        if not points:
            return cls((0.0, 0.0, 0.0), (0.0, 0.0, 0.0))
        low = tuple(min(point[axis] for point in points) for axis in range(3))
        high = tuple(max(point[axis] for point in points) for axis in range(3))
        return cls(low, high)

    @property
    def center(self) -> tuple[float, float, float]:
        return tuple((self.minimum[axis] + self.maximum[axis]) * 0.5 for axis in range(3))

    @property
    def size(self) -> tuple[float, float, float]:
        return tuple(self.maximum[axis] - self.minimum[axis] for axis in range(3))

    @property
    def diagonal(self) -> float:
        return math.dist(self.minimum, self.maximum)

    @property
    def volume(self) -> float:
        size = self.size
        return max(0.0, size[0]) * max(0.0, size[1]) * max(0.0, size[2])

    def expanded(self, margin: float) -> "AABB":
        margin = max(0.0, float(margin))
        return AABB(
            tuple(self.minimum[axis] - margin for axis in range(3)),
            tuple(self.maximum[axis] + margin for axis in range(3)),
        )

    def contains_point(self, point, margin: float = 0.0) -> bool:
        return all(
            self.minimum[axis] - margin <= point[axis] <= self.maximum[axis] + margin
            for axis in range(3)
        )


def crop_volume(center, radius: float) -> AABB:
    """The box a crop of ``radius`` around ``center`` keeps."""
    radius = clamp_radius(radius)
    center = tuple(float(value) for value in center[:3])
    return AABB(
        tuple(center[axis] - radius for axis in range(3)),
        tuple(center[axis] + radius for axis in range(3)),
    )


def box_distance(box: AABB, point) -> float:
    """The distance from a point to the nearest point of a box; 0 when inside."""
    total = 0.0
    for axis in range(3):
        if point[axis] < box.minimum[axis]:
            total += (box.minimum[axis] - point[axis]) ** 2
        elif point[axis] > box.maximum[axis]:
            total += (point[axis] - box.maximum[axis]) ** 2
    return math.sqrt(total)


def aabb_intersects_sphere(box: AABB, center, radius: float) -> bool:
    """Whether a box and a sphere share any space, touching included."""
    return box_distance(box, tuple(float(value) for value in center[:3])) <= max(0.0, float(radius))


def aabb_intersects_box(a: AABB, b: AABB) -> bool:
    """Whether two boxes share any space, touching included."""
    return all(a.minimum[axis] <= b.maximum[axis] and a.maximum[axis] >= b.minimum[axis] for axis in range(3))


def box_contains_box(outer: AABB, inner: AABB) -> bool:
    """Whether every point of ``inner`` is inside ``outer``."""
    return all(outer.minimum[axis] <= inner.minimum[axis] and outer.maximum[axis] >= inner.maximum[axis] for axis in range(3))


def box_overshoot(box: AABB, outer: AABB) -> float:
    """How far a box reaches past another, in metres; 0 when it does not."""
    worst = 0.0
    for axis in range(3):
        worst = max(worst, outer.minimum[axis] - box.minimum[axis], box.maximum[axis] - outer.maximum[axis])
    return max(0.0, worst)


def classify(box: AABB, volume: AABB, edge_slack: float = EDGE_SLACK) -> str:
    """What a crop does with an object's world bounding box: keep, cull, or cut.

    A box wholly inside the crop is kept, one that shares no space with it is
    culled, and one that crosses the boundary is cut back to it -- unless it
    only pokes a little way out, in which case it is small enough to keep whole
    without spoiling the edge.
    """
    if not aabb_intersects_box(box, volume):
        return CULL
    if box_contains_box(volume, box):
        return KEEP
    if box_overshoot(box, volume) <= edge_slack:
        return KEEP
    return CUT


def keep_light(kind: str, location, center, radius: float) -> bool:
    """Whether a light of this kind at this place survives a crop.

    Sun light is the map's own ``light_environment``: it is kept wherever it
    is, because the sky world was calibrated against it. Interior lamps are
    kept inside ``LIGHT_REACH`` times the radius.
    """
    if str(kind).upper() == "SUN":
        return True
    return math.dist(tuple(float(value) for value in location[:3]), tuple(float(value) for value in center[:3])) <= light_reach(radius)


def live_needs_update(last_center, center, last_radius: float, radius: float) -> bool:
    """Whether the camera moved or the radius changed enough to refresh Live View."""
    if last_center is None:
        return True
    radius = clamp_radius(radius)
    if abs(radius - clamp_radius(last_radius)) >= 0.25:
        return True
    step = max(LIVE_MIN_STEP, radius * LIVE_STEP_FRACTION)
    a = tuple(float(value) for value in last_center[:3])
    b = tuple(float(value) for value in center[:3])
    return math.dist(a, b) >= step


def format_metres(value: float) -> str:
    """A radius for the panel, without a trailing ``.0``."""
    return f"{round(float(value), 1):g} m"


def format_count(value: int) -> str:
    """A count with thousands separators, as the panel shows them."""
    return f"{int(value):,}"


@dataclass(frozen=True)
class CropState:
    """What a crop kept, for the panel and for a saved file."""

    map_name: str
    spot_key: str
    spot_label: str
    radius: float
    center: tuple[float, float, float]
    kept_objects: int = 0
    total_objects: int = 0
    cut_objects: int = 0
    kept_lights: int = 0
    total_lights: int = 0
    kept_triangles: int = 0
    total_triangles: int = 0
    mode: str = MODE_CROP
    version: int = STATE_VERSION

    @property
    def active(self) -> bool:
        return self.kept_objects > 0 and self.spot_label != ""

    @property
    def is_live(self) -> bool:
        return self.mode == MODE_LIVE

    def as_dict(self) -> dict:
        data = {
            "version": int(self.version),
            "map": self.map_name,
            "spot": self.spot_key,
            "label": self.spot_label,
            "radius": round(float(self.radius), 3),
            "center": [round(float(value), 3) for value in self.center],
            "kept_objects": int(self.kept_objects),
            "total_objects": int(self.total_objects),
            "cut_objects": int(self.cut_objects),
            "kept_lights": int(self.kept_lights),
            "total_lights": int(self.total_lights),
            "kept_triangles": int(self.kept_triangles),
            "total_triangles": int(self.total_triangles),
        }
        if self.mode != MODE_CROP:
            data["mode"] = self.mode
        return data

    @classmethod
    def from_dict(cls, data: dict) -> "CropState":
        if not isinstance(data, dict):
            raise TypeError("a crop state must be a mapping")
        center = tuple(float(value) for value in (data.get("center") or (0.0, 0.0, 0.0))[:3])
        mode = str(data.get("mode") or MODE_CROP)
        if mode not in (MODE_CROP, MODE_LIVE):
            mode = MODE_CROP
        return cls(
            map_name=str(data.get("map") or ""),
            spot_key=str(data.get("spot") or ""),
            spot_label=str(data.get("label") or ""),
            radius=clamp_radius(data.get("radius")),
            center=(center + (0.0, 0.0, 0.0))[:3],
            kept_objects=_count(data.get("kept_objects")),
            total_objects=_count(data.get("total_objects")),
            cut_objects=_count(data.get("cut_objects")),
            kept_lights=_count(data.get("kept_lights")),
            total_lights=_count(data.get("total_lights")),
            kept_triangles=_count(data.get("kept_triangles")),
            total_triangles=_count(data.get("total_triangles")),
            mode=mode,
            version=_count(data.get("version")) or STATE_VERSION,
        )

    def to_json(self) -> str:
        return json.dumps(self.as_dict(), separators=(",", ":"))

    @classmethod
    def from_json(cls, text) -> "CropState | None":
        """A state read back from JSON, or None when the text is not one."""
        try:
            data = json.loads(text)
        except (TypeError, ValueError):
            return None
        if not isinstance(data, dict):
            return None
        try:
            return cls.from_dict(data)
        except (TypeError, ValueError):
            return None

    def header_summary(self) -> str:
        """A short label for a collapsed Map section header."""
        prefix = "Live" if self.is_live else "Crop"
        return f"{prefix} {format_metres(self.radius)}"

    def status_line(self) -> str:
        """The panel's status line for an active crop."""
        prefix = "Live View" if self.is_live else "Cropped"
        return (
            f"{prefix}: {self.spot_label} · {format_metres(self.radius)} "
            f"({format_count(self.kept_objects)} / {format_count(self.total_objects)} objects)"
        )

    def detail_line(self) -> str:
        """The second panel line: what happened to lights and triangles."""
        lights = f"{format_count(self.kept_lights)} / {format_count(self.total_lights)} lights"
        triangles = f"{format_count(self.kept_triangles)} / {format_count(self.total_triangles)} triangles"
        if self.is_live:
            tail = "streaming"
        else:
            tail = f"{format_count(self.cut_objects)} cut" if self.cut_objects else "none cut"
        return f"{lights} · {triangles} · {tail}"


def _count(value) -> int:
    try:
        return max(0, int(value))
    except (TypeError, ValueError):
        return 0
