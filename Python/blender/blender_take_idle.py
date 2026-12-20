"""Loop the idle animations of map props (fans, flags, machinery).

Source 2 Viewer exports each map entity that names an animation (`startinganim`, `defaultanim` or
`idleanim`) with its skeleton and that one clip. Blender's glTF import keys the clip at the frame
rate the map was imported at and plays it once. The take runs at the recording's frame rate and
can be any length, so each clip is retimed to the take's rate and repeats for as long as the take
runs. Nothing is baked: the props keep their armature and play live in every frame.
"""

IMPORT_FPS = "mvm_map_import_fps"
LOOPED = "mvm_idle_animation"


def scene_fps(scene):
    return scene.render.fps / scene.render.fps_base


def remember_import_fps(scene):
    """Store the frame rate the map's animations were keyed at, once."""
    if IMPORT_FPS not in scene:
        scene[IMPORT_FPS] = scene_fps(scene)


def channelbag(action, slot):
    """The F-curves of `slot` in a layered action, or None."""
    for layer in action.layers:
        for strip in layer.strips:
            bag = strip.channelbag(slot)
            if bag is not None:
                return bag
    return None


def clip_of(animation):
    """(action, slot) the object plays: its active action, else the first one the import stashed."""
    if animation.action is not None:
        return animation.action, animation.action_slot
    for track in animation.nla_tracks:
        for strip in track.strips:
            if strip.action is not None:
                return strip.action, getattr(strip, "action_slot", None)
    return None, None


def retime(curve, factor):
    """Stretch the curve's keys about its first key, handles included."""
    keys = curve.keyframe_points
    if not keys or factor == 1:
        return
    first = keys[0].co.x
    for key in keys:
        for point in (key.co, key.handle_left, key.handle_right):
            point.x = first + (point.x - first) * factor


def loop_idle_animations(scene):
    """Play every animated map armature's clip at the take's frame rate, repeating without end.
    Returns the number of looping props."""
    factor = scene_fps(scene) / float(scene.get(IMPORT_FPS, scene_fps(scene)))
    done, looped = set(), 0
    for obj in scene.objects:
        animation = obj.animation_data
        if obj.type != 'ARMATURE' or animation is None or LOOPED in obj:
            continue
        action, slot = clip_of(animation)
        if action is None:
            continue
        if slot is None:
            slot = next(iter(action.slots), None)
        if slot is None:
            continue
        # One clip per object: the active action, never a stashed NLA copy of it on top.
        for track in list(animation.nla_tracks):
            animation.nla_tracks.remove(track)
        animation.action = action
        animation.action_slot = slot
        key = (action.name, slot.handle)
        if key not in done:
            done.add(key)
            bag = channelbag(action, slot)
            if bag is None:
                continue
            for curve in bag.fcurves:
                retime(curve, factor)
                if not any(modifier.type == 'CYCLES' for modifier in curve.modifiers):
                    curve.modifiers.new('CYCLES')
                curve.update()
        obj[LOOPED] = action.name
        looped += 1
    return looped
