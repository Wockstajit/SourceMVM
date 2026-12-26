# Config panel

The **CONFIG** workspace of the native UI ([native-ui.md](../ui/native-ui.md)) exposes general camera,
effects, and ragdoll settings without opening the full Camera Editor. Toggle it with:

```text
mirv_filmmaker config on|off|toggle
```

It opens in a demo or a private match. Elsewhere the command answers with one line saying so.
In a demo it scales the world into a preview rect, the same way the Camera Editor does, through
`Render/WorkspacePreview.{h,cpp}`. Config does not host a timeline or edit camera paths. The
bottom actions open Render or Customize Player. Customize Player opens the Camera workspace's
Customize section (`mirv_filmmaker editor customize`), and the button is live whenever there is a
player to customize ([customize-feature.md](customize-feature.md)).

## Layout and files

The workspace's top-level tabs are **CAMERA**, **LOOK**, **EFFECTS**, **NODES** and **RAGDOLLS**. A private match adds
**BOTS** ([bot takes](bot-takes.md)), which a demo has no use for.

Cards are grouped by what the user wants to change, not by which renderer drives them:

- **LOOK** (page key `environment`) holds everything that changes how the scene looks: Looks;
  Time & sky (SKY, and CS2's own SKYBOX & CLOUDS); Lighting (the Environment's LIGHTING, and CS2's
  own SUN & EXPOSURE); Fog and Weather; Scene objects, Event FX and the round heat map; Map.
- **EFFECTS** holds what is added on top: Particle packs, Smoke & Tint, World effects.

The code stays split by renderer: SUN & EXPOSURE and SKYBOX & CLOUDS still drive
`mirv_filmmaker world ...`, the Environment cards drive `mirv_filmmaker environment ...`. The
Camera Editor's Scene Keys rail follows the same Camera / Look / Effects groups. The cards are the
native sections in `Ui/Sections/`; how the rail, rows and tooltips behave is in
[native-ui.md](../ui/native-ui.md).

All paths below are under `AfxHookSource2/Filmmaker/`.

| File | Responsibility |
| --- | --- |
| `Ui/Sections/`, `Ui/Host/` | The native sections and the models the host fills each frame |
| `Config/FilmmakerSettingsStore.{h,cpp}` | Persistent feature and UI preferences |
| `Config/CameraFeelSettings.{h,cpp}` | The camera feel groups (Smooth View, Handheld, Weapon Recoil and its presets, Weapon Bob), written and read the same by CS2's store and the Source 1 hook's |
| `Config/EffectsPersistence.{h,cpp}` | Carrying EFFECTS state across a demo change |

## Persistence

Preferences are written to `%APPDATA%\HLAE\filmmaker_settings.json` with a 500 ms debounce and a
shutdown flush. The store includes feature toggles/sliders, selected tabs, and disclosure state.
Opening Config does not reset or expand cards.

Particle category choices remain in `filmmaker_fx.json`. Camera targets, path keys, and
Follow/Attach transforms are shot state and do not belong in global Config preferences.

ENVIRONMENT uses explicit named presets rather than global Config autosave. See the
[Scene editor contract](environment-scene-editor.md) for its controls, reset scope and render limits.

## CAMERA tab

Resolution controls live in native CS2 Video settings, not Config or the launcher.
The camera-motion cards are **Smooth View**, **Handheld Camera**, **Weapon Recoil** and **Weapon Bob**;
lens controls and Viewmodel settings remain on this tab as well.
Each Camera effect card has its own **Reset** action. It resets only that card, including its
master toggle and card-specific companion controls (Smooth View's crosshair and fisheye, and
Weapon Recoil's scoped overrides). Reset is dimmed and cannot be clicked while the complete
card is already at its shipped defaults.

### Smooth View

Smooth View provides aim following, optional **Viewmodel Decoupling** (the weapon and true aim
lead ahead of the camera, which catches up smoothly), breathing, strafe tilt,
fall/jump effects, the fisheye lens toggle, and viewmodel follow controls. The **True Aim
Crosshair** shows the recorded aim direction while the camera trails it. Jump/fall pitch is
derived from the viewed pawn's own ground flag and vertical velocity but smoothed on the render
clock, so takeoff, falling velocity steps, and landing do not become camera-pitch steps.
Smooth View moves only the spectated player's own view. It stands down while one of our cameras
owns the view (a camera path, the Follow camera, a looked-through camera object, the free cam):
its sway on a camera riding a gun or a player moved the camera off what it rides, so the rider
seemed to jitter in frame.

**Strafe tilt leans INTO the strafe and runs on the pawn's real velocity.** Positive roll leans the
view right (measured in game: free camera at roll +10 rotates the world counterclockwise), and the
lean target has the same sign as velocity (`SmoothViewTiltMath.h`). Reverse Tilt leans away.
The camera-derived values remain only as the fallback for when no pawn is under the
camera (`SampleMotion`, using `CameraShake_ViewedPawnMotion`). Speed for the breathing amplitude
and the ground flag for jump/fall pitch use the same source, so climbing stairs does not read as a
jump.

**Adaptive Stabilization** runs the camera as a weighted operator: a critically damped follow that
trails the recorded aim, carries its momentum through a flick and settles without overshoot. The
`SmoothViewCinematicMath.h` header carries the measurements; the short version is what the two
sliders mean.

- **Aim Tightness** is the follow's time constant, and the whole slider is usable: 1 -> 600 ms
  (a heavy gimbal), 25 -> 178 ms, 50 -> 50 ms, 75 -> 14 ms, 100 -> locked to the aim. Steady-state
  camera/aim separation is simply `tightness time constant x turn rate`, bounded by Cone Size, at
  any frame rate. The default 50 saturates the 10 degree cone at 200 deg/s, so ordinary aim
  adjustments read proportionally on the weapon and a real flick reaches the full cone.
- **Stabilization Amount** is a straight wet/dry mix of that stabilized camera against the
  unstabilized one: 0% is the recorded aim exactly, 50% is exactly half the separation of 100%.

**Fisheye Lens** on the CAMERA tab (under Smooth View) toggles the standalone barrel-distortion D3D pass. It is
its own module and command; Smooth View's Reset switches it off along with the crosshair.

Console: `mirv_filmmaker smoothview ...`, `mirv_filmmaker xhair ...` and
`mirv_filmmaker fisheye on|off|toggle|state`.

### Handheld and Recoil

Handheld provides deterministic procedural and baked camera motion, with viewmodel decoupling and
Centre Lock. Weapon Recoil kicks the gun itself.

The CAMERA tab has effect cards for **Smooth View**, **Handheld Camera**, **Weapon Recoil** and **Weapon Bob**.
Weapon Recoil's camera share is split three ways on its own tab.

Weapon Recoil's card has three tabs: **Weapon** (with the scope and preset rows above it),
**Camera Shake** and **Pivot**. Handheld Camera has Movement, Curves and Detail, and Weapon Bob has
Walk, Look and Pivot. The first two Recoil tabs hold:

- **Weapon**: the gun's own kick: Amount, Punch, Rotation, Snappiness, Recovery.
- **Camera Shake**: how much of that kick the camera takes with it: **Rotation**, **Punch** and
  **Barrel Roll**.
  **These take movement away from the weapon. They add none.** The gun is placed at
  `eyeOrigin + kick` inside `CalcViewModelView`, and that eye origin does NOT contain our camera
  shake. It is bit-identical across a kick on a paused demo. The camera then
  moves separately by `share x kick`, so what reaches the screen is `(1 - share) x kick`: at 0 the
  camera holds still and the whole kick reads on the gun, at 100 gun and camera move together and
  the kick reads as the world moving instead. It is a crossfade at constant total recoil, and it
  is deliberate. Handheld Camera publishes an explicit viewmodel compensation (`handheldVmComp`)
  precisely so its drift does NOT do this, and Weapon Recoil's share does not.

- **Applies to** and **Style** sit at the top of the page, and **Test Shot** is the header action,
  so all three are visible whatever you are tuning. They are not a third topic. They say what the
  groups below are editing, and you fire a test while tuning any of them. **T** (rebindable,
  `recoil.test`) does the same while Config is open; in a private match only while the menu has the
  mouse.

The scope picker is **All / Slot / Type**.
Picking Slot or Type preselects the category of the gun currently in shot, and the note under the
picker names that gun, plus, when the selected scope does not cover it, says so outright. An
override on a category nothing on screen belongs to behaves exactly like a broken one: the
sliders move, the card says the scope owns its values, and no shot ever uses them.

**Style** (**Style 1** default, **Style 2**) picks the reference channel table every per-weapon
tuning multiplies on top of, so switching rescales all of them rather than replacing any. Style 1 is
springy (heavier, punch-led, rides up and settles back), Style 2 is snappier (sharper, wider,
rollier). The names are deliberately numbers. The MW build years the two tables were derived from are
provenance for whoever retunes `WeaponRecoilStyles.h`, and in the card they read as a version picker
for something the tool does not ship. **Show Pivot Orb** under the Pivot slider draws the point the
weapon actually rotates around, in first person. It also flashes on its own for a couple of seconds
whenever Pivot changes, so dragging the slider shows you what you are dragging. The orb needs
Weapon Recoil enabled to draw anything.

Full behaviour and command grammar:
[filmmaker_camera_shake.md](filmmaker_camera_shake.md).

### Viewmodel and shot FOV

The **VIEWMODEL** card owns two different FOVs. **Field of view** is `mirv_fov`: the shot
itself, whole degrees only (5 to 170). **Weapon FOV** is the first-person gun projection and is
already stored with the rest of the viewmodel override.

Shot FOV is written to `%APPDATA%\\HLAE\\filmmaker_settings.json` as
`camFovOn` / `camFov` with the other camera preferences. Keep on carries both shot FOV and the
viewmodel override into the next demo; Keep off, and the CAMERA tab RESET, restore them to the
construction defaults (`mirv_fov default` and a released viewmodel).

**First-person legs** (also `mirv_filmmaker legs on|off|toggle`) is CS2's `cl_firstperson_legs`, so
third person keeps the legs. It is saved and reset with the viewmodel settings. The convar is written
only after the switch changes, so a value from the user's own game config stands until then.

## EFFECTS tab

Particle categories include impacts, tracers, muzzle FX, blood, HE/bomb, molotov, and map
ambience. The backend uses the runtime particle-create hook and category-specific precaching.
Fresh defaults are master Off and every category Off.

Console: `mirv_filmmaker fx ...`.

Full documentation:
[filmmaker_effects_modifiers.md](filmmaker_effects_modifiers.md).

### EFFECTS structure

Every card on the four sub-tabs collapses, and its header carries a live readout of its own state
(`TIME OF DAY  Dusk`, `CLOUDS  0.40x · 12 mats`, `GUNFIRE  2 of 3 on`). Set it from the card's
render hook with `body.__note(text)`; it is hidden while the card is open, because the card's own
controls already say it. A status line that
restates a control the operator is looking at is noise, so what remains says only what the
controls cannot: an unavailable engine hook, or a map with no cloud materials.

Consequences to preserve:

- **Card open/shut state persists generically.** `section()` registers any card with a `persistKey`
  in `cfgSections`; `render()` restores them all in one pass from the state JSON's `ui` object
  (`FilmmakerSettings_AppendUiJson`). A key absent from `ui` means the operator never toggled that
  card, so it keeps the `startOpen` it was built with. Defaults live only in the `section()` call.
- **Undo is not a primary action.** Reset/Auto/Hide are `actionBtn`s in a trailing `actionRowEnd`,
  sized to their words and right-aligned. `wideBtn` is reserved for a card's primary action.

- **Groups inside a card use `subHead`, never a nested card.** A caption trailed by a hairline
  (`SUN` → COLOUR / DIRECTION / DISC, `SKY ORIENTATION` → APPLIES TO). Pass `.style.marginTop='0px'`
  on the first one in a card.
- **The VFX mode controls share one fixed 224px column** (`FXSEG_W`) with cells splitting it
  evenly, joined into a single segmented control.
- **`SHADOWS` and `SKY ORIENTATION` are separate cards.** The skybox card's inner strip is CUSTOM | CS2 only.
- **ATMOSPHERE has one strip of sub-pages:** Smoke | Look | World tint, so the card fits
  the column without scrolling. Look carries the smoke's volume sliders (spread, voxel size, voxels
  per side) as its last group; they used to be a fourth page with a second copy of Look's switch
  and reset button.
- **Every card with settings has a Reset** in its header, and it restores that card's defaults only.
  At 1920 by 1080 every card and sub-page fits the column without scrolling except Environment >
  Fog > Ground fog (22 controls, about a quarter page of scroll).
- **Cloud shape sits behind a `Shape…` disclosure.** Density is the primary slider; size, drift and
  brightness open on demand.

### Shared EFFECTS footer

Both controls sit below the cards. LOOK and EFFECTS share one **Keep between demos** flag
(`effects`); each tab's RESET clears only its own cards: EFFECTS runs `mirv_filmmaker effects reset
effects` plus the World effects reset, LOOK runs the Environment reset, the Event FX reset and
`mirv_filmmaker effects reset look` (CS2's sun, exposure, skybox and clouds). A keep-off demo change
runs both backend lists.

**Keep between demos** decides what happens to the EFFECTS tab when you leave one demo and load
another. It defaults to on.

- On: the settings are re-asserted onto the newly loaded level. Most EFFECTS modules keep their
  values in process memory, but what they wrote is level-owned: the sky material precache, the
  cloud material parameters and the sun billboard parameters are all rebuilt by a level load. So
  they are re-applied over three passes to survive a slow load.
- Off: every EFFECTS group is reset to the map default once the new level is up.

**The settle is counted in frames where the world is actually up, never from the level-init
detour**. `LevelInitPreEntity` fires *before* the
level's entities and materials exist, so a frame count from there guarantees nothing. Both
re-assert calls walk the engine's live material array and snapshot each material the first time
they see it. Running mid-load therefore records a half-loaded material as "the map's authored
value" and multiplies against it forever, besides walking an array the engine is still growing.
`WorldReady()` is the same predicate ParticleFx uses (a demo playing or paused, or a live map with
a real level name); the counter restarts if the world goes away again.

**Nothing is re-asserted that was not overridden.** `SkyboxLibrary_Current()` empty,
`CloudFx_HasOverride()` false and `SunFx_HasOverride()` false each skip their call. An
un-overridden module has nothing to carry across, so walking its materials is pure risk for no
effect. Every pass logs which of the three it applied to the `effects.keep` channel.

`mirv_filmmaker effects off` makes the module completely inert on a level change, and
`mirv_filmmaker effects status` reports what it thinks the world and the overrides are. Both exist
so this module can be ruled in or out of a crash in one launch.

Owned by `Config/EffectsPersistence.{h,cpp}`, armed from the `LevelInitPreEntity` detour in
`main.cpp` and performed from `Filmmaker::RunFrame`. The toggle is stored in
`filmmaker_settings.json` as `effectsKeepAcrossDemos`. Console:
`mirv_filmmaker effects keep on|off|toggle`, plus `mirv_filmmaker effects reapply` to re-assert
onto the current level by hand. Progress is logged to the `effects.keep` `mvm_debug` channel.

**RESET** is scoped to the sub-tab you are on and names it (`RESET WEATHER & SKY`). It is two-step:
the first click arms, the second commits, switching sub-tab disarms, and it auto-disarms after four
seconds. It never touches the CAMERA or RAGDOLLS tabs.

The command list lives twice, and the two copies must be kept in step: the reset footer in
the native Effects section (`Ui/Sections/`, the button) and `kResetCommands` in
`Config/EffectsPersistence.cpp` (what a demo change replays when the carry-over is off). Anything
that lives only in JS, such as an open colour picker, sky brightness, or the hide-clouds latch, is
cleared by a per-sub-tab closure registered in `fxResetLocal`.

### Lighting

Lighting controls are reusable Config settings, not one-shot console state. The Sun card
persists its tint RGB, tint amount, uniform/filtered mode, sun yaw, and sun pitch; the Time of Day
exposure is stored alongside them. Values are written to `%APPDATA%\\HLAE\\filmmaker_settings.json`
with the same 500 ms debounce and shutdown flush as the rest of the Config panel, then hydrated
back into the sliders when Config is rebuilt or CS2 starts again.

The live scene-light direction still applies only while a map is loaded. A saved yaw/pitch is
re-applied as soon as the scene-light hook becomes available, so opening a demo does not require
re-entering the values.

## RAGDOLLS tab

The **Death Animations** card plays death animations 1:1, then hands the body to the ragdoll.
Its header switch turns the feature on. The **Animations** row picks MW2019, Classic CoD or
Extra (GMod). The **Nervous System** is its own card beside it, with its own header switch; it
needs Death Animations on, and its rail summary says so while they are off
([filmmaker_nervous_system.md](filmmaker_nervous_system.md)). **Running above** (default 130 u/s, CS2's walk speed) is the speed past which a dying
player only gets running clips. See [filmmaker_death_animations.md](filmmaker_death_animations.md).

The **Death Weapon** card follows the corpse model's `weapon_hand_R` attachment with the
victim's dropped world weapon. Enabling **Involuntary firing** also enables weapon hold; disabling
hold disables firing. These settings apply to new deaths:

- **Firing chance:** 0 to 100%, default 100% of armed deaths. Selection is deterministic across seeks.
- **Firing duration:** 1 to 5,000 ms, default 250 ms. Starts with a shot on the first resolved frame.
  Later shots use the gun's primary firing interval from the installed CS2 weapon data; snipers
  fire once per death. Shots are limited by rendered frames, never emitted as a catch-up burst.
- **Hold duration:** 1 to 10,000 ms, default 250 ms. Stops firing and releases the weapon from its
  last hand pose. Both timers use demo time and stop during pauses. Timing uses the sliders.

Release uses the weapon's existing native CS2 physics body. It starts at the hand's final pose
with measured linear and angular hand velocity, then CS2 simulates gravity, rotation, collision
and settling using that weapon's collision shape and filters. The scene pose follows the body
instead of the demo's recorded drop trajectory. Map-geometry preparation is not required.
The engine ABI is checked before use; if the body is unavailable or unsupported, the weapon
remains held and the card/debug log reports unavailable weapon physics.

Bone-attached cosmetics retain their original attachment-local transforms. CS2 evaluates charm,
StatTrak and bonemerge children; the hold code must not rewrite their offsets relative to the
weapon root or freeze them at the living pose captured during death.

Discharges emit a muzzle flash, casing and tracer from the dropped model's live muzzle and shell
attachments. Native particle attachment keeps the flash aligned as the corpse moves; equipped
attachment offsets are a fallback. This never creates bullets or changes demo events. Non-gun
items such as knives, grenades, C4 and the taser are ignored. Unknown firearm profiles do not
receive an invented firing rate and are logged as unresolved.

Physical arm recoil queues force through the resolved native ragdoll bone-to-body function
before client physics simulation. It targets the right lower arm and follows the weapon's
orientation. `ragdoll.weapon.arm` records `phase=physical` when that call executes, or reports
an unavailable body or fault. The control-pointer probe's `impulseApplied=0` describes
that read-only probe, not the separate physics call. Hand movement alone cannot distinguish
recoil from the corpse's existing motion.

Retention ends if a living player picks up that weapon in the recorded demo. The engine then
controls the gun for its new owner; the corpse feature must not pull that same entity between
two players. Backward seeks and round starts clear the retained poses.

The attachment updates both the interpolated scene-node source pose and its derived world
transform. CS2 can rebuild the latter after frame-stage callbacks, so writing only the final
transform causes the recorded dropped position and rotation to reappear during scene drawing.

A dying hand often ends inside the floor or a wall. When the hold ends, the gun and both its ends are
moved to the open side of the map collision before its physics starts, and its speed into the surface
becomes a bounce. A released gun that still passes through a surface is put back and bounced; after 12
of those it is left where it lies. Until the map collision grid is ready, guns drop from the hand as
they are. `ragdoll.weapon.map` in the debug log shows each correction.

For runtime verification, enable `mvm_debug start`, replay a death, then `mvm_debug stop`.
`Python/research/analyze_ragdoll_weapon_probe.py <log>` checks independent `ragdoll.weapon.draw`
samples against the intended held or falling prop pose, including quaternion sign equivalence.
Immediate `ragdoll.weapon.final` write/readback messages are diagnostic only, not evidence of a
stable draw.

```text
mirv_filmmaker ragdollweapon keep on|off|toggle
mirv_filmmaker ragdollweapon fire on|off|toggle
mirv_filmmaker ragdollweapon chance 100
mirv_filmmaker ragdollweapon firems 250
mirv_filmmaker ragdollweapon holdms 250
mirv_filmmaker ragdollweapon reset
mirv_filmmaker ragdollweapon state
```

Backend: `AfxHookSource2/Filmmaker/Movie/RagdollWeapon.cpp`, `RagdollWeaponPhysics.cpp` and
`RagdollWeaponRates.h`. Regenerate the firing table after weapon balance updates with
[`generate_ragdoll_weapon_rates.py`](../../Python/research/generate_ragdoll_weapon_rates.py)
using VRF-decompiled `scripts/weapons.vdata_c` and `scripts/items/items_game.txt`.
Switches and numeric settings persist in `filmmaker_settings.json` and participate in the RAGDOLLS
footer reset/carry-over behavior.

## Explanations are hover tooltips

Control explanations live on hover, not as printed subtext. Every slider, toggle, effect
category, and handheld preset row explains itself through a tooltip over the control's **name
label**. Do not add persistent hint lines under controls; dynamic status lines (e.g. "Effects
are still loading.") are the only standing text allowed.

## Presets and contracts

- **Config presets** (**Presets**, left of Game UI in Studio; the folder button in Viewfinder and in a
  private match). Save everything set in CONFIG under a name and load it back. Loading replaces what is
  set and has no undo, so it asks first, and so does deleting. A preset is a folder
  under `%APPDATA%\HLAE\source_mvm\config_presets` with what each owner saves: `settings.json`
  (`FilmmakerSettingsStore`: camera, effects lighting, ragdolls), `effects.json` (particle effects)
  and `environment.json` (the environment scene, as a scene preset holds it). Loading puts the
  defaults back first and the preset over them, so nothing from before it lingers. The panel's own
  layout, the render output folder and the Bots tab's takes are not part of it; a preset made on
  another map brings its look without that map's placed objects and local volumes. Console:
  `mirv_filmmaker settings preset save|load|delete "<name>" | list`.
- Live `mvm_test` cursor mode must release both the CS2 game-mouse path and relative input mode.
