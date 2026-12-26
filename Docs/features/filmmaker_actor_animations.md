# Actor Animations

Half-Life: Alyx's Combine soldier animations, played on CS2 player models. The player can preview
them in third person, play one on themselves while moving or recording, or give one to a placed
actor or a recorded bot. The clips are third-party game data: the pack is built from the
maintainer's own copy of Half-Life: Alyx, stays in the git-ignored `FX/actor-animations/`, and is
shipped from there, never committed.

Code: `AfxHookSource2/Filmmaker/Takes/ActorAnimations.{h,cpp}` (engine side) and
`ActorAnimationsMath.h` (pack loader, cue timeline, retarget, leg IK, root motion; tests in
`Automation/tests/actor-animations-math-tests.cpp`). The picker is
`Ui/Sections/BotsPicker.cpp` in the native UI, opened from the BOTS tab.

## Building the pack

`python Python/fx/extract-alyx-anims.py` reads `pak01_dir.vpk` of Half-Life: Alyx and of CS2 through
Source2Viewer-CLI and writes `FX/actor-animations/actor_animations.mvmanim` (`MVMACT02`). Per clip
and frame it stores:

- the rotation of 51 core bones (21 for the body, 30 for the fingers), relative to **CS2's bind pose** (taken from the CS2 agent model, not
  from whatever pose the character happens to be in);
- the direction each arm and leg bone points, so limbs can be steered onto the Alyx pose even though
  the two skeletons rest in different arm and leg poses;
- the pelvis travel, and how far the lowest foot is above the standing floor.

Per clip it stores the weapon the clip was posed for (rifle, grenade, none) and the root speed.
Every clip is turned to start facing the way the model faces at rest. Pass
`--merge-deaths <path that does not exist>` to leave the death-animation library alone.

## How a pose reaches the screen

Everything runs in the late frame, after the engine's own pose (`RunLateFrame`, and again at the end
of the pass, because the engine's pose can land after the first write).

1. The bone pose is built from the bind pose, the clip rotation and the limb direction fix, keeping
   CS2's own bone lengths.
2. The lowest foot of a full-body clip is put on the floor, and on uneven ground the legs blend to CS2's
   own. Only the Alyx walk below looks at the map under each foot.
3. The world-space pose at `CModelState+0x80` is written from the bone hook (`New_CalcWorldSpaceBones`),
   through the model-to-world transform found from the engine's own two buffers. The draw and every
   bone-merged weapon read this buffer. The parent-local pose at `+0x18` (and its copy at `+0x48`) is
   only written when the hook or the transform is missing.

A pose with a NaN, an infinity or a collapsed rotation is skipped for that frame.

## Alyx walking

With **Alyx walking** on (the default, a switch in the picker), everyone who walks, runs or crouch-walks in a
private match does it on Half-Life: Alyx legs. CS2 keeps the whole upper body, so the gun is held, aimed, fired
and reloaded exactly as before. It also runs in the demo of a take (one with a companion file, below), and never
in anyone else's demo unless `takes anim legs all` asks for it.

`ActorLegsMath.h` holds the maths, engine-free, with tests in `Automation/tests/actor-legs-math-tests.cpp`:

- **Steps come from the ground covered.** `BuildGaits` measures each directional clip once: the phase of its
  left mid-stance, how far a planted foot travels in a cycle, and which way. One phase then advances by distance,
  so feet neither slide nor patter, and clips of different length blend in step. A sprint lengthens the step and
  a slow start shortens it, inside fixed limits.
- **Eight directions, and walk, run and crouch, are blended**, each clip's step turned and stretched to the
  wanted one first. The crouch follows CS2's own duck amount.
- **A planted foot is held** where it came down until its clip lifts it, the body goes 9 units past it or turns
  0.7 rad over it. Each foot then stands on the height and slope the map's collision data has under it.
- **The upper body only moves up or down.** `ApplyLegsLayer` writes the pelvis and legs over the finished pose;
  every bone above keeps its rotation. When a leg cannot reach, the heel lifts before the hips drop far.

Legs fade in with speed (8 to 38 units a second) and hand back to CS2 when the character stands still, jumps,
climbs or dies. They run on game time, so slow motion, pause and movie renders keep the steps in place.

What a clip does to the legs:

| Clip | On you, or on a recorded bot | On a placed actor |
|---|---|---|
| Directional walk, run or crouch-walk | picks the set of legs (soldier, heavy, metrocop) | plays as it is |
| Idle and crouch stances | you: hips and legs only, the gun stays on your aim. Bots: whole body, upper body while walking | whole body |
| Walks with their own travel (patrols) | whole body, at the real speed | whole body, along its path |
| Everything else | whole body when standing, upper body while walking | whole body |

## Playing a clip

- The picker previews the row under the mouse, else the chosen clip, on the real player model
  ([The player model card](../panorama/panorama-player-preview-summary.md#the-player-model-card)).
  Drag sideways to turn it.
- **Play on me** plays the clip on the local player, as the table above says.
- **Weapon.** Auto equips what the clip was posed for: an AK-47 for the rifle clips, a grenade, or the
  knife when the hands are free. The picker also offers an M4A1-S, AWP, Nova, or **Keep mine**.
  A weapon is given once, not on every press. Walks and stances only take the legs, so they leave the
  weapon alone.
- **Place new actor here** and **Assign to selected bot** give a placed actor the same weapon and walk
  it along the clip's root path (loops add a cycle of travel each time round). A recorded bot keeps
  its recorded movement.
- Recorded performances keep the animation cues beside the take. For a demo, a companion file
  (`demo_companion`) carries the cues, because the demo itself does not. It is loaded when that demo
  opens. Its start is a server tick, matched against the demo's own clock.
- **Third-person preview** sets `cam_idealyaw 0`. With a leftover offset the camera sits at the
  player's side, the character looks sideways and W walks toward the camera's left.

## Console

```
mirv_filmmaker takes thirdperson [on|off]
mirv_filmmaker takes anim play <clip> [speed] [loop] [start] [dur] [blendIn] [blendOut]
mirv_filmmaker takes anim stop | status | catalog
mirv_filmmaker takes anim legs on|off|all|status   (Alyx walking; all: in every demo)
mirv_filmmaker takes anim weapon auto|keep|weapon_<name>
mirv_filmmaker takes anim assign <take#> <clip|off> ...
mirv_filmmaker takes actor place [clip] ...
mirv_filmmaker takes anim dbg <mask> [mod] [k]    (test switches: 1 skip world write, 2 skip copy,
                                                   64 log the feet each frame)
```

## Checking it in game

A burst capture (`Automation/capture/capture-game-burst.ps1`) of the posed character, with the
frame-to-frame difference of the body region, shows flicker that a single screenshot cannot. The
engine's own pose sits about 5 apart from ours on that measure; steady playback stays under 3. The
`mvm_debug` log carries `actoranim` lines: the bind-pose check, the model-to-world transform, pose
bounds and ground probes.

## Known gaps

- A few clips still twist the torso (for example the run turns); the pelvis yaw of those clips is
  not normalised past the start.
- Placed actors walk through walls: the path is not collision checked.
- Not checked against real stairs yet: the foot IK was checked on flat ground and with fake uneven
  ground.
