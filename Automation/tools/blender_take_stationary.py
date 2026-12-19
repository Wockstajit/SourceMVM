"""Add the direct light of a map's stationary lights to its baked irradiance atlas.

The map compiler keeps these lights out of the lightmap: the game shades them per pixel and only
their shadows are baked, one lightmap channel per light index. Their light is therefore
reconstructed per lightmap texel, following the barn light shading of ValveResourceFormat (MIT).
Light cookies and dynamic shadows are not rebuilt.
"""

import hashlib
import json
import math
from pathlib import Path
import re
from tempfile import TemporaryDirectory

import numpy as np


STATIONARY_KINDS = {"light_barn", "light_omni2", "light_rect"}
CHUNK = 4_000_000
VERSION = 1  # Bump when the shading changes, so cached atlases are rebuilt.


def authored(entry, name, default):
    value = entry.get("properties", {}).get(name)
    return default if value is None else value.get("value", default)


def number(entry, name, default):
    try:
        return float(authored(entry, name, default))
    except (TypeError, ValueError):
        return float(default)


def vector(entry, name, default):
    value = authored(entry, name, None)
    if value is None:
        return np.asarray(default, dtype=np.float64)
    if isinstance(value, str):
        value = re.findall(r"[-+]?\d*\.?\d+(?:[eE][-+]?\d+)?", value)
    return np.asarray([float(component) for component in value], dtype=np.float64)


def basis(angles):
    """Forward, left and up of Source pitch, yaw and roll."""
    pitch, yaw, roll = (math.radians(angle) for angle in angles)
    sp, cp, sy, cy, sr, cr = (math.sin(pitch), math.cos(pitch), math.sin(yaw), math.cos(yaw),
                              math.sin(roll), math.cos(roll))
    return (np.array((cp * cy, cp * sy, -sp)),
            np.array((sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, sr * cp)),
            np.array((cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp)))


def temperature_srgb(kelvin):
    t = kelvin / 100
    red = 329.69873 * (t - 60) ** -0.13320476 if t > 66 else 255
    green = 288.12216 * (t - 60) ** -0.075514846 if t > 66 else 99.4708 * math.log(t) - 161.11957
    if t >= 66:
        blue = 255
    else:
        blue = 138.51773 * math.log(t - 10) - 305.0448 if t > 10 else 0
    return tuple(min(max(channel, 0), 255) / 255 for channel in (red, green, blue))


def smoothstep(edge0, edge1, x):
    t = np.clip((x - edge0) / (edge1 - edge0), 0, 1)
    return t * t * (3 - 2 * t)


class StationaryLight:
    """One light whose shadow is baked into `channel` of the lightmap's direct light shadows."""

    def __init__(self, entry):
        self.kind = entry["kind"]
        self.channel = entry["bakedShadowIndex"]
        self.origin = np.asarray(entry["origin"], dtype=np.float64)
        self.forward, left, self.up = basis(entry["angles"])
        # The game builds the frustum with a left handed look-at, whose x axis is up x forward.
        self.right = left
        self.range = float(entry.get("range") or 512)
        srgb = [component / 255 for component in entry["color"][:3]]
        if number(entry, "colormode", 0):
            srgb = temperature_srgb(number(entry, "colortemperature", 6600))
        linear = np.array([value / 12.92 if value <= 0.04045 else ((value + 0.055) / 1.055) ** 2.4
                           for value in srgb])
        scale = entry.get("brightnessScale")
        brightness = 2.0 ** float(entry.get("brightness") or 0) * (1 if scale is None else scale)
        self.skirt = number(entry, "skirt", 0.1)
        self.barn = self.kind == "light_barn"
        if self.barn:
            size = vector(entry, "size_params", (16, 16, 0.0625))
            shear = vector(entry, "shear", (0, 0))
            self.half = size[:2]
            self.orthographic = size[2] <= 0
            self.soft = (1 - number(entry, "soft_x", 0.25), 1 - number(entry, "soft_y", 0.25))
            shape = number(entry, "shape", 0)
            self.roundness = min(shape, 1) * 0.875 + 0.125 if shape > 0 else 0
            skirt_near = number(entry, "skirt_near", 0.05)
            if self.orthographic:
                self.near, self.center = 0.0, np.zeros(2)
                self.eye = self.origin
                self.far = self.range
                self.shear = shear
                self.falloff = 0.0
                self.skirt_near = 1 / skirt_near if skirt_near > 0 else 0
                self.skirt_far = 1 / self.skirt if self.skirt > 0 else 0
            else:
                self.near = 1 / size[2]
                self.far = self.near + self.range
                self.center = shear / self.range * self.near
                self.eye = (self.origin - self.near * self.forward - self.center[0] * self.right
                            - self.center[1] * self.up)
                self.falloff = float(self.center @ self.center + self.near * self.near)
                self.skirt_near = ((self.near + skirt_near * self.range) / (self.far * skirt_near)
                                   if skirt_near > 0 else 0)
                self.skirt_far = ((self.near + (1 - self.skirt) * self.range) / (self.near * self.skirt)
                                  if self.skirt > 0 else 0)
            intensity = brightness
            if self.falloff > 0:
                intensity *= (math.sqrt(self.falloff) + 100) ** 2 / self.falloff
        else:
            intensity = brightness * 100.0 ** 2
            outer = 90.0 if self.kind == "light_rect" else min(max(number(entry, "outerconeangle", 180), 1), 180)
            inner = min(max(number(entry, "innerconeangle", 0), 0), outer - 0.001)
            if outer >= 180:
                self.angle_fade = (1.0, 0.0)
            else:
                cos_outer = math.cos(math.radians(outer))
                cos_inner = math.cos(math.radians(inner)) if inner > 0 else 1.0
                cos_outer = min(cos_outer, 1 - 1e-7)
                denominator = min(cos_outer - cos_inner, -1e-7)
                self.angle_fade = (cos_outer / denominator, 1 / denominator)
        self.color = linear * intensity
        self.box = None
        if str(authored(entry, "precomputedfieldsvalid", "0")).lower() in {"1", "true"}:
            extent = vector(entry, "precomputedobbextent", (0, 0, 0))
            if np.all(extent > 0):
                self.box = (vector(entry, "precomputedobborigin", (0, 0, 0)),
                            np.stack(basis(vector(entry, "precomputedobbangles", (0, 0, 0)))), extent / 0.999)

    def bounds(self):
        """A Source-space box around everything the light can reach."""
        if self.barn:
            corners = []
            for depth in (self.near, self.far):
                stretch = 1 if self.orthographic else depth / self.near
                for x in (-1, 1):
                    for y in (-1, 1):
                        sideways = (x * self.half[0] + self.center[0]) * stretch
                        upwards = (y * self.half[1] + self.center[1]) * stretch
                        if self.orthographic:
                            sideways += self.shear[0] * depth / self.range
                            upwards += self.shear[1] * depth / self.range
                        corners.append(self.eye + depth * self.forward + sideways * self.right + upwards * self.up)
            low, high = np.min(corners, axis=0), np.max(corners, axis=0)
        else:
            low, high = self.origin - self.range, self.origin + self.range
        if self.box:
            center, axes, extent = self.box
            reach = np.abs(axes).T @ extent
            low, high = np.maximum(low, center - reach), np.minimum(high, center + reach)
        return low, high

    def shade(self, points, normals):
        """Irradiance the unshadowed light gives `points` with unit `normals`, as (N, 3)."""
        inside = np.ones(len(points), dtype=bool)
        if self.box:
            center, axes, extent = self.box
            inside &= np.all(np.abs((points - center) @ axes.T) <= extent, axis=1)
        if self.barn:
            relative = points - self.eye
            depth = relative @ self.forward
            x = relative @ self.right
            y = relative @ self.up
            if self.orthographic:
                z = depth / self.range
                x = (x - self.shear[0] * z) / self.half[0]
                y = (y - self.shear[1] * z) / self.half[1]
                inside &= z > 0
            else:
                safe = np.where(depth > 1e-4, depth, 1)
                x = (self.near * x / safe - self.center[0]) / self.half[0]
                y = (self.near * y / safe - self.center[1]) / self.half[1]
                z = self.far / (self.far - self.near) * (1 - self.near / safe)
                inside &= (depth > 1e-4) & (z > 0)
            inside &= (np.abs(x) < 1) & (np.abs(y) < 1) & (z < 1)
            strength = np.ones(len(points))
            if self.skirt_near > 0:
                strength *= smoothstep(0, 1, z * self.skirt_near)
            if self.skirt_far > 0:
                strength *= smoothstep(0, 1, (1 - z) * self.skirt_far)
            x, y = np.abs(x), np.abs(y)
            if self.roundness == 0:
                for value, soft in ((x, self.soft[0]), (y, self.soft[1])):
                    if soft < 1:
                        strength *= smoothstep(1, soft, value)
            else:
                power, inverse = 2 / self.roundness, -0.5 * self.roundness
                sx, sy = self.soft
                inner = sx * sy * np.maximum((sy * x) ** power + (sx * y) ** power, 1e-38) ** inverse
                outer = np.maximum(x ** power + y ** power, 1e-38) ** inverse
                faded = smoothstep(outer, np.where(inner < outer, inner, outer - 1), 1)
                strength *= np.where(inner < outer, faded, outer > 1)
            if self.falloff > 0:
                to_light = self.eye - points
                distance = np.linalg.norm(to_light, axis=1)
                strength *= self.falloff / np.maximum(distance * distance, self.falloff)
                direction = to_light / np.maximum(distance, 1e-6)[:, None]
            else:
                projection = self.range * self.forward + self.shear[0] * self.right + self.shear[1] * self.up
                direction = np.broadcast_to(-projection / np.linalg.norm(projection), points.shape)
        else:
            to_light = self.origin - points
            distance = np.linalg.norm(to_light, axis=1)
            direction = to_light / np.maximum(distance, 1e-6)[:, None]
            start = (1 - self.skirt) * self.range
            length = max(self.range - start, 1e-4)
            strength = smoothstep(0, 1, (self.range - distance) / length)
            strength /= np.maximum(distance * distance, 1)
            strength *= np.clip(self.angle_fade[0] + self.angle_fade[1] * (direction @ self.forward), 0, 1)
        facing = np.clip(np.einsum('ij,ij->i', normals, direction), 0, None)
        return (strength * facing * inside)[:, None] * self.color


def stationary_entries(lighting):
    entries = []
    for entry in lighting["lights"]:
        if entry["kind"] not in STATIONARY_KINDS or entry.get("bakedShadowIndex", -1) not in range(4):
            continue
        # Direct light 0 is off and 1 is already part of the irradiance atlas.
        if entry.get("directLight") in (0, 1):
            continue
        if str(authored(entry, "enabled", "1")).lower() in {"0", "false"}:
            continue
        if str(authored(entry, "startdisabled", "0")).lower() in {"1", "true"}:
            continue
        if str(authored(entry, "renderdiffuse", "1")).lower() in {"0", "false"}:
            continue
        entries.append(entry)
    return entries


def stationary_lights(lighting):
    return [StationaryLight(entry) for entry in stationary_entries(lighting)]


def covered_texels(corners, size):
    """Yield (triangle, column, row, weights) for atlas texels on or beside each triangle.

    `corners` holds (N, 3, 2) positions in texels. Texels within three quarters of a texel outside a
    triangle come first, so a triangle that really covers a texel overwrites a neighbour's border."""
    low = np.floor(corners.min(axis=1) - 1).astype(np.int64)
    high = np.ceil(corners.max(axis=1) + 1).astype(np.int64)
    low = np.clip(low, 0, np.array(size) - 1)
    high = np.clip(high, 0, np.array(size) - 1)
    extent = high - low + 1
    counts = extent[:, 0] * extent[:, 1]
    edge_a = corners[:, 1] - corners[:, 0]
    edge_b = corners[:, 2] - corners[:, 0]
    area = edge_a[:, 0] * edge_b[:, 1] - edge_a[:, 1] * edge_b[:, 0]
    borders = []
    exact = []
    start = 0
    total = np.cumsum(counts)
    while start < len(corners):
        before = total[start - 1] if start else 0
        end = max(int(np.searchsorted(total, before + CHUNK, side='right')), start + 1)
        rows = np.arange(start, end)
        rows = rows[np.abs(area[rows]) > 1e-9]
        start = end
        if not len(rows):
            continue
        triangle = np.repeat(rows, counts[rows])
        offset = np.arange(len(triangle)) - np.repeat(np.cumsum(counts[rows]) - counts[rows], counts[rows])
        column = low[triangle, 0] + offset % extent[triangle, 0]
        row = low[triangle, 1] + offset // extent[triangle, 0]
        px = column + 0.5 - corners[triangle, 0, 0]
        py = row + 0.5 - corners[triangle, 0, 1]
        second = (px * edge_b[triangle, 1] - py * edge_b[triangle, 0]) / area[triangle]
        third = (py * edge_a[triangle, 0] - px * edge_a[triangle, 1]) / area[triangle]
        weights = np.stack((1 - second - third, second, third), axis=1)
        # A weight is the distance to the opposite edge over the triangle's height from that edge.
        opposite = np.stack((corners[:, 2] - corners[:, 1], edge_b, edge_a), axis=1)
        heights = np.abs(area)[:, None] / np.maximum(np.linalg.norm(opposite, axis=2), 1e-9)
        outside = np.max(-weights * heights[triangle], axis=1)
        for bucket, keep in ((exact, outside <= 1e-6), (borders, (outside > 1e-6) & (outside <= 0.75))):
            if keep.any():
                clamped = np.clip(weights[keep], 0, None)
                clamped /= clamped.sum(axis=1, keepdims=True)
                bucket.append((triangle[keep], column[keep], row[keep], clamped))
    yield from borders
    yield from exact


def add_stationary_light(irradiance, shadows, positions, uvs, lights):
    """Add each light to `irradiance` (rows bottom-up, RGB first) in place.

    `positions` are (N, 3, 3) Source-space triangle corners and `uvs` their (N, 3, 2) atlas
    coordinates with a bottom-left origin. `shadows` is the baked shadow atlas in the same layout.
    Returns the number of lit texels per light."""
    height, width = irradiance.shape[:2]
    low = positions.min(axis=1)
    high = positions.max(axis=1)
    normals = np.cross(positions[:, 1] - positions[:, 0], positions[:, 2] - positions[:, 0])
    lengths = np.linalg.norm(normals, axis=1)
    normals /= np.maximum(lengths, 1e-12)[:, None]
    results = []
    for light in lights:
        reach_low, reach_high = light.bounds()
        near = np.flatnonzero(np.all((high >= reach_low) & (low <= reach_high), axis=1) & (lengths > 1e-8))
        if not len(near):
            results.append(0)
            continue
        added = {}
        pieces = []
        for triangle, column, row, weights in covered_texels(uvs[near] * (width, height), (width, height)):
            source = near[triangle]
            points = np.einsum('ij,ijk->ik', weights, positions[source])
            value = light.shade(points, normals[source])
            lit = np.any(value > 1e-6, axis=1)
            pieces.append((row * width + column, np.where(lit[:, None], value, 0)))
        if not pieces:
            results.append(0)
            continue
        texels = np.concatenate([piece[0] for piece in pieces])
        values = np.concatenate([piece[1] for piece in pieces])
        # The last write wins, which keeps a covering triangle over a neighbour's border.
        _, last = np.unique(texels[::-1], return_index=True)
        last = len(texels) - 1 - last
        texels, values = texels[last], values[last]
        rows, columns = texels // width, texels % width
        shadow_rows = (rows * shadows.shape[0]) // height
        shadow_columns = (columns * shadows.shape[1]) // width
        visible = np.clip(1 - shadows[shadow_rows, shadow_columns, light.channel], 0, 1)
        values = values * visible[:, None]
        irradiance[rows, columns, :3] += values.astype(irradiance.dtype)
        results.append(int(np.count_nonzero(np.any(values > 1e-4, axis=1))))
    return results


def load_pixels(file):
    import bpy

    image = bpy.data.images.load(str(file), check_existing=False)
    try:
        image.colorspace_settings.name = 'Non-Color'
        image.alpha_mode = 'CHANNEL_PACKED'
        pixels = np.empty(image.size[0] * image.size[1] * 4, np.float32)
        image.pixels.foreach_get(pixels)
        return pixels.reshape(image.size[1], image.size[0], 4)
    finally:
        bpy.data.images.remove(image)


def save_irradiance(pixels, destination):
    """Write the atlas as a compressed half-float EXR, replacing `destination` only when complete."""
    import bpy

    image = bpy.data.images.new("stationary irradiance", pixels.shape[1], pixels.shape[0],
                                alpha=True, float_buffer=True)
    scene = bpy.data.scenes.new("stationary irradiance")
    try:
        image.colorspace_settings.name = 'Non-Color'
        image.pixels.foreach_set(np.ascontiguousarray(pixels, np.float32).ravel())
        settings = scene.render.image_settings
        settings.file_format = 'OPEN_EXR'
        settings.color_mode = 'RGB'
        settings.color_depth = '16'
        settings.exr_codec = 'ZIP'
        with TemporaryDirectory(dir=destination.parent, prefix="stationary-") as directory:
            staged = Path(directory) / destination.name
            image.save_render(str(staged), scene=scene)
            try:
                staged.replace(destination)
            except PermissionError:
                if not destination.is_file():
                    raise
    finally:
        bpy.data.scenes.remove(scene)
        bpy.data.images.remove(image)


def stationary_irradiance(layout_file, irradiance_file, shadow_file, lighting):
    """The irradiance atlas with the stationary lights added, cached beside the map's atlas.

    Returns (atlas file, number of lights), or the original atlas when the map has none."""
    from blender_take_lightmaps import read_layout

    entries = stationary_entries(lighting)
    if not entries:
        return Path(irradiance_file), 0
    stamp = json.dumps([VERSION, entries], sort_keys=True).encode()
    destination = Path(irradiance_file).with_name(f"irradiance-stationary-{hashlib.sha256(stamp).hexdigest()[:16]}.exr")
    if destination.is_file():
        return destination, len(entries)
    size, positions, uvs = read_layout(layout_file)
    irradiance = load_pixels(irradiance_file)
    if (irradiance.shape[1], irradiance.shape[0]) != size:
        raise ValueError("The baked irradiance atlas does not match the map's UV layout.")
    add_stationary_light(irradiance, load_pixels(shadow_file), np.asarray(positions, np.float64),
                         np.asarray(uvs, np.float64), [StationaryLight(entry) for entry in entries])
    save_irradiance(irradiance, destination)
    return destination, len(entries)
