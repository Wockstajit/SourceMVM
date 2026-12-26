# Export a CS2 map or demo clip to Blender

The [Blender importer](../../Python/blender/blender_take.py) builds an editable `.blend` from an
installed map or a completed Render workspace take. Recorded takes add the camera, evaluated
model poses and gameplay event cues when available. The capture movie opens in a reference scene.

## Export from the launcher

Open **Advanced → Blender** and choose a source.

- **Installed map** reads a map package directly from the installation's `game/csgo/maps`
  folder. Blender builds the whole map in the background. No demo, running game or replay
  runtime is required. Install the runtime's MapDataTool for lighting, cables and ambient sounds.
  To use another 3D app, select **Export GLB for other apps** and pick a destination.
  Source 2 Viewer CLI creates a new subfolder with the map geometry and textures.
  Keep that folder together. This mode skips Blender, lighting setup and audio.
  **Workshop** entries show the map name and item ID from installed single or split archives
  in the same Steam library. Both output formats can use shared models and textures stored
  alongside the inner map. Workshop exports use a local asset cache and omit baked lighting,
  cables and ambient sound. Dependencies from separate Workshop items may need additional assets.
- **Demo clip** needs the CS2 runtime and demo parser. Choose a demo, player POV and tick range.
  The renderer reserves 64 ticks for warm-up. The end tick is exclusive.
  Close CS2 before starting. The launcher opens an offline replay,
  records at 64 fps, verifies the POV and tick sequence, and closes the replay after capture.
  When supported, older CS2 demos are upgraded and checked for obsolete decal messages
  in the capture session folder. The converter leaves the original demo intact. CS:GO demos
  need a target map in the port picker before they can be used for CS2 playback.
  **Record a half-second lead-in** captures another 32 ticks when there is room after warm-up.
  The importer trims these by the actual frame timestamps. Disable this option if the player
  only becomes available at the start of the shot.
  **Keep the full map** starts off for demos. Turn it on for unrestricted camera moves.
  Standalone map exports still include the entire map.

Use **Cancel export** to stop at the next safe point. If recording completed but Blender
failed, choose **Reuse a completed capture** and the same output name. The launcher checks
the source file, player and range before retrying the import. Choose a fresh output name
for an incomplete recording or an existing Blender project.

Check **Blender and asset paths** on first use. The launcher looks for Blender in Steam libraries
and reads `SOURCEMVM_VRF_CLI` for Source 2 Viewer CLI. Choose any missing tools. The cache defaults
to a **SourceMVM Cache** folder beside the output. A shared cache can be selected instead.
Select **Export Blender file** and choose a new `.blend` on a drive with room for the scene and cache.
Full maps retain map textures up to 2048 pixels without reducing detail based on the recorded camera.

Both Blender modes pack retained file textures and sounds. For demo clips, keep the adjacent
`-capture` and, when present, `-volumes` folders with the project. Blender reads movies and smoke
image sequences from those folders. Move them together and keep their relative names.

For a standalone map from the command line, omit `--take`. This also accepts a prepared
`.glb`, `.gltf` or `.blend` with `--map`. Prepared maps only need `--map`, `--output` and
optionally `--pack-textures`.

```powershell
& $Blender -b --factory-startup -Y --python-exit-code 1 --python Python/blender/blender_take.py -- `
    --map $MapVpk --gameinfo $GameInfo --vrf $Source2ViewerCli --cache $Cache --output $Output `
    --map-data-tool $MapDataTool --baked-lighting --map-sounds --pack-textures
```

## Capture and import in one command

The [export script](../../Automation/cinematics/export-blender-take.ps1) launches an offline replay,
selects the player, records the exact range, then opens the take in Blender in background mode.
`$Blender` and `$Source2ViewerCli` are executable paths. `$Cache` and `$Output` should use the
project's heavy storage drive. Out is exclusive.

```powershell
& Automation/cinematics/export-blender-take.ps1 -Demo $Demo -SteamId $PlayerSteamId `
    -InTick $InTick -OutTick $OutTick -Output $Output -Cache $Cache `
    -Blender $Blender -Vrf $Source2ViewerCli -FullMap -PackTextures -LeadInTicks 32
```

The example requires a start tick of at least 96. For ticks 64 through 95, omit
`-LeadInTicks 32`. Use `-ResumeCapture` for a completed recording from the same command.

For a take recorded manually, `mirv_filmmaker render scenedata 1` enables the native sidecar.
`mirv_filmmaker render scenedata 1 <SteamID>` records that player's point of view; the render
fails with a clear message if the player is dead or unavailable at a captured tick. The importer
can resolve the installed map when the manifest has its name and the command supplies
`--gameinfo $GameInfo`, `--vrf $Source2ViewerCli`, and `--cache $MapCache`. Use `--map` to choose a
particular Workshop package or a prepared map.

`mirv_filmmaker render blender` drives the same export from the console while CS2 runs. Its
subcommands (`mode`, `scope`, `engine`, `res`, `fps`, `lighting`, `quality`, `pack`, `compare`,
`area`, `rendernative`, `start`, `cancel`) choose a map, area or demo export, and `start` runs
the recorder and then the Blender importer as a background job. Run it with no arguments to print
the usage line.

The launcher records at 1920×1080.
The script accepts `-Width` and `-Height` to choose a different CS2 capture window.
`-MapDataTool $MapDataTool` selects the utility for map lighting if a local build is unavailable.
The capture defaults to compact MP4 plates. `-LosslessPlates` selects HuffYUV AVI.

For installed maps with a supported HDR atlas, the importer caches the compiled map's baked
irradiance and transfers its authored UV coordinates to matching Blender triangles. When
coincident triangles use different atlas charts, their imported lightmap UVs resolve the match.
When the map stores a sun-shadow channel, static meshes use its shadow texture for the diffuse
sunlight. Blender's live Sun still lights replay models and other objects without lightmaps; its
strength is the map's sun brightness times pi, because Blender divides a Sun's strength by pi
before lighting a surface and the game does not.
Directional irradiance, sunlight highlights, material shading and exposure can still differ from
Source. Lamps and window lights that the map keeps out of the lightmap, with only their shadows
baked, are added to a cached copy of the irradiance atlas: each barn, rect or omni2 light is
shaded per lightmap texel and masked by its baked shadow channel. Each of these lights also gets a spot light in the
`Stationary light highlights` collection that adds only its glossy highlight, because the atlas
already holds its diffuse light. Light cookies are not rebuilt; neither Cache nor Baggage authors
one. Parallel-beam barn lights get no highlight. The authored fixture collection remains editable and is hidden while baked lighting is active. Use
`-BakedLighting:$false` to light the map with the imported fixtures. Fixture positions and
dimensions come from the map, and brightness uses an approximation of Source photometric values.
The exporter also loads supported HDR skies and places any separately packaged 3D skybox
using its authored scale and origin. When baked irradiance is active, the 3D skybox is lit from
its own baked atlas, static props without lightmap coordinates take the baked light of the ground
below them, and the HDR sky is used as a visible backdrop so its light is not applied a second
time. Players, weapons and entities take the same ground light, keyed over the shot, and the
first-person models take it from below the camera. Where the map has light probe volumes, those
replace the ground light, as in the game: each prop takes the ambient cube at the middle of its
box, six colors for the six world directions, and each replayed model takes one that follows it
over the shot. The values are stored on the object as `source_probe_px` to `source_probe_nz` and
read by the **Source probe irradiance** node group. Leaves that pass light through also take the
cube behind them, tinted by their transmissive color. The game samples the volumes per pixel, so
a tall prop is lit a little more evenly here, and the volumes' baked shadow masks are not read.
Instanced grass and debris keep the ground light. Players, weapons and entities also shadow the
baked sunlight: a very faint copy of the Sun, **Replay shadows on baked surfaces**, lights only
lightmapped meshes and is blocked only by replayed models, and the share of it a surface still
receives multiplies the baked sunlight. Walls and props keep their lightmap shadows.

The map's distance fog is rebuilt on every material as the **Source map fog** node group, for maps
compiled with current CS2 lighting. `env_gradient_fog` mixes a surface toward its fog color and
`env_cubemap_fog` toward a blurred copy of the sky in the view direction, by the game's distance
and height terms measured from the scene camera. Only the camera sees the fog. Fog entities that
start disabled, volumetric fog and the dimming of additive effects are not rebuilt. Mute the group
in a material, or set the fog layers' factors to zero inside it, to remove the fog.

Frames from baked maps then go through the map's own CS2 post processing in the compositor: the
master post processing volume's exposure range, the tonemap curve of its `.vpost` file, that
file's bloom and its color correction table, read from the installed game. The bloom keeps the
game's threshold, strength and blend, and blurs with one Gaussian per blur weight where the game
uses a chain of quarter-resolution mips. Captured CS2 layers are mixed in
afterwards, because they already carry it. The **CS2 post processing** compositor nodes are
ordinary node groups; mute them to see the untonemapped render, and turn the viewport's
compositor on to preview them. Vignette and dither are not rebuilt; the exporter says so when the
map has a vignette.

For baked maps, the exporter reuses up to four authored HDR reflection slices from volumes
that overlap the selected camera path. It blends them at probe boundaries and applies the result
to glossy rays. This is a shot-wide approximation of Source's per-surface probe selection and
parallax. Use `-ReflectionProbes:$false` or `--no-reflection-probes` to omit it.

## Import a completed take

1. In SourceMVM, choose the range and camera in the Render workspace and render the take. The
   take folder contains `frames.csv` and `manifest.json`. The importer streams the native
   scene sidecar as it builds animation, so large ranges do not keep every decoded pose in memory.
2. Use the map's VPK from the CS2 install or an existing Source 2 Viewer `.glb`/`.gltf` export.
   A prepared, locally editable map `.blend` also works when it uses the same metre scale and axes.
   Put the conversion cache and large scene files on the project's heavy storage drive.
3. Run Blender in background mode from the repository root. `$Blender` is the executable path.
   `$Take`, `$Map`, and `$Output` are the take folder, map asset, and new `.blend` path. Blender
   export needs Blender 5.0 or newer; the importer and the capture script stop on an older one.
   A replayed model the installed game cannot supply is named in the log and left out.

```powershell
& $Blender -b --factory-startup -Y --python-exit-code 1 --python Python/blender/blender_take.py -- `
    --take $Take --map $Map --output $Output
```

For VPK input, add `--vrf $Source2ViewerCli --cache $MapCache`. The importer caches the full map
export, textures, and prepared Blender map and model data for later takes. `--gameinfo $GameInfo` resolves assets when the VPK sits
outside its normal game folder. When supplying a pre-exported glTF, keep its texture files beside it.
By default, each take reuses external textures at their original paths. Keep the map cache or
export folder available when reopening the scene. Add `--pack-textures` if the `.blend` needs to
carry its own texture files. Cached glTF exports are checked for missing external images before
reuse and repaired from the installed game assets when needed. The final scene checks that its
retained file textures still exist. Identical cached PNGs with the same color and alpha handling
share a Blender image datablock, whatever material they were named after.

Map textures are sized for the take's camera and used through smaller copies kept in the cache.
For every map triangle the exporter takes the closest the camera comes to it over the whole range
and keeps two texels per pixel of a 1920-wide frame there, rounded up to a power of two, so a wall
the camera walks past stays sharp and one across the map does not hold a full-size texture in
memory. Surfaces hidden behind others are sized as if they were visible. No texture is ever
enlarged, and none exceeds 2048 pixels on a side. Textures of players, weapons and hands, lighting
atlases and the cached originals keep their size, and no geometry is changed. Move the camera much
closer to a distant surface than the take did and its texture shows the smaller copy; export again
with a higher `--texture-detail` (texels per pixel), or with `--texture-detail 0` to give every map
texture the `--max-texture` size. `--texture-detail 0 --max-texture 0` keeps everything at full
size; the renderer then needs far more memory.

The exporter combines compatible opaque world fragments in 16-metre tiles. Each joined mesh
keeps the original faces, material and lightmap coordinates, and lists its source objects
under **Custom Properties → Source fragments**. Use `--keep-map-fragments` or
`-KeepMapFragments` to keep the original object boundaries for editing.

## Outliner and materials

The main scene groups the map, lighting, cameras, players, weapons, entities, and effects in
named collections. Map geometry, static props, and overlays have their own collections. The
**First-person models** scene keeps the arms, gloves, weapons, and viewmodel camera editable.
The main scene's **First-person preview** instances that collection in the camera viewport.
It follows the recorded projection and stays out of renders. Hide this preview when moving the
camera away from the POV. The compositor still uses the separate first-person scene.
The **CS2 replay reference** scene holds the original capture for comparison.

**Players → Ragdolls** contains recorded death poses where a rendered body was available.
A capture made before death poses were recorded needs a fresh replay. A death event alone
does not contain bone transforms. Recorded breakable props use the matching map meshes.
The importer matches the render track by model name and starting position. It follows
transforms and keys visibility from break events and entity lifetimes. Some map entities
only appear in the demo's network snapshots. For those, the demo helper records the origin,
position changes, hidden state and destruction tick alongside the smoke and fire tracks.
A map mesh within 2.5 cm of that origin can follow the translation and visibility even
when the brush has no model name. The snapshot path does not animate rotation or generate
individual glass shards, client-only debris or objects with no matching map mesh.

Static props sharing a material with a lightmapped wall get their own lighting input.
The wall keeps its atlas coordinates and the prop can receive light from probes. With an
HDR sky, unsupported cloud, dust and sun-glow cards in the 3D skybox are hidden to prevent
opaque rectangles and false shadows.

Switch the viewport to **Material Preview** or **Rendered** to inspect transparent materials.
The importer keeps original cutout and alpha textures. Overlays and decals do not cast shadows.
Leaves and cards whose Source material lets light through its back face
(`F_TRANSMISSIVE_BACKFACE_NDOTL`) get a **Source back-face transmission** Translucent BSDF. It is
added to the surface and colored by the albedo or the authored transmissive texture, so backlit
foliage is no longer black. Their material thickness is set to zero, because EEVEE otherwise
treats a card as a solid and passes on only about a fifth of the light. Alpha-tested
`csgo_foliage` materials also get the game's coverage rule, which thickens distant and edge-on
leaf cutouts before the alpha test. Objects with a `csgo_foliage` material cast no shadows,
because Blender's shadow maps darken nearly every leaf inside a crown where the game keeps it
sunlit; the shadows they cast on the map are already baked. They no longer shade players that
walk under them. When the conversion omits a Source glass
material's opacity input, it extracts the authored dust mask and tint from installed map assets.
These drive editable opacity and surface nodes. A uniform value from the material parameters
is used if the mask is unavailable. Colored transmission, refraction and cubemap glass can
still differ from CS2.
For supported single-layer material references, the importer reapplies authored texture
brightness, contrast and saturation using the original tint mask and texture reflectivity.
Tinted environment materials are recolored toward the model tint's hue only where their tint
mask says, with vertex paint applied the same way, instead of multiplying the whole texture.

Player clothing that the game shades as cloth (`F_CLOTH_SHADING` on `csgo_character`) gets a sheen
layer in place of its glossy highlight, so fabric does not look wet or plastic.

### Weapon and glove skins

The recording stores, for each carried, dropped and first-person weapon, the item it is and the
paint it wears: item definition, paint kit, pattern seed and wear. A player's skinned gloves are
recorded as their own model with the same data and the player they belong to. They import into
**Players** and follow that player's hands. The player's model keeps its built-in gloves hidden
only when the glove model was recorded. Without it, the built-in gloves are shown instead of bare
wrists.

On import, `blender_take_skins.py` looks the paint kit up in the installed game's
`scripts/items/items_game.txt`, follows it to the kit's paint recipe and textures, and runs the
game's own paint shader (`csgo_customweapon` for weapons, `csgo_customglove` for gloves) over the
model's texture layout. The result is a painted color texture plus roughness and metalness per
finish, saved under `skins/baked` in the cache folder and reused by later imports. Each painted
model gets its own copy of the material with a
`mvm_finish` property, so the unpainted original stays in the file. The import log says how many
finishes were rebuilt, and names any finish it had to leave unpainted and why. Nothing is guessed:
a kit, recipe, texture or shader step that cannot be read from the game leaves that weapon with its
default look.

What is not rebuilt: the pearlescent and glitter lighting some finishes add, a finish's own normal
map, and a glove finish's occlusion and gloss textures. These parts follow the game's data as
written rather than a measurement against a CS2 frame, so check them by eye on a pattern-based
finish:

- The pattern seed is turned into offset and rotation with Valve's uniform random stream, rolled
  in the order the recipe lists them.
- The recorded wear value is used directly as the shader's wear amount.
- Pattern, wear and grunge tiling follow the size rule written in the shader for each paint style.
- The glove shader's two unnamed samplers are taken to repeat the texture, as Source 2's stock
  samplers do.

The first-person rig can record a separate glove model as a view attachment. The importer
keeps the arm model's hidden-glove mesh selection while that attachment is present. Otherwise
the default pair covers the wrists. The glove finish reads packed normal channels before the
paint shader runs and decodes the painted result for the Blender normal input.

A right-hand glove places its pattern and wear from a second seed that the game does not expose.
That glove is painted with the paint's own placement instead, and the import log says so. Its
colors and materials are right; where a pattern or scuff sits can differ from the game.

### Stickers, charms, name tags and StatTrak

The recording stores what each carried, dropped and first-person weapon carries, painted or not:
every sticker's kit, slot, wear, rotation, offset and position index; the charm's id, position and
pattern number; the name tag text; and the StatTrak count. A value the item does not record is left
out of `scene.jsonl`. The game hangs the counter, the name plate and the charm on a weapon as
separate models, and those are recorded as entities of their own, so they sit and swing where the
game had them.

The game only sets up what it draws, so the importer corrects what it recorded for the rest:

- The spectated player's own world weapon is not drawn in first person. Its counter, name plate and
  charm take their place from the first-person copy, and are hidden with the rest of that body.
- A world charm or plate whose skeleton was never set up rests in its model's own shape at the
  recorded position, without the swing.
- A module left behind away from every weapon is skipped.

On import, models, materials, textures and positions come from the installed game:

- **Stickers** are node layers over the weapon's material, placed with the model's own sticker
  positions (its `StickerMarkup`, which has a separate set for each body mesh) and the material's
  sticker mask on the model's second UV set, following the sticker block of the `csgo_weapon.vfx`
  shader, including wear.
- **StatTrak** digits show the recorded count. A count that changes during a take switches to a
  second copy of the counter on that frame.
- **Name tags** have the recorded text drawn onto the plate's color texture, at the position and
  color of the game's composite recipe, in its font (Arial Narrow). The recipe stores no weight or
  size, so the importer draws it bold at a fixed size, both matched to a game view of a short name.
  How the game fits a very long name has not been checked.
- **Charms** get the color their material computes from the pattern number (the number over 100000).

Not rebuilt: a sticker's normal map and glitter, holographic color beyond an approximation, the
sticker inside a sticker slab charm, and charm material effects other than color (liquid level,
detail offset, metalness). The import log names anything it had to leave out. A finish or item that
fails keeps its default look and is named with the reason. Skins, items and cloth shading come from
the installed game, so a prepared map needs `--gameinfo`, `--vrf` and `--cache` for them too.

Layered floor and wall materials are rebuilt from the installed game textures: every paint layer
with its height blending, seam borders, detail normals, facing-direction mask and color overlay,
including layers projected along the world axes. The result is an editable node group per
material. The seam bevel and projected layers' normal maps are not rebuilt, and a projected layer
follows only the main axis a surface faces.

Ground the map paints wet (`F_WETNESS` materials, layered or single-layer) gets its wet surfaces
and puddles. The painted wetness raises a water line, and water pools where the layer height map
lies below it on nearly level ground. A damp rim forms around each puddle, and the rest of the
painted area darkens and turns glossy. Puddles lie flat and take the puddle roughness and the
silt color the material sets. Maps that use the newer layer blending follow the game's newer
wetness rule, and all others follow the older one. One value dries the whole map: **Drying** in
the shared **Source wetness weather** node group (0 as the map ships, 1 dry). Ripples and rain
impacts are not rebuilt, because the game animates them only while it is raining.

Foliage that moves in the game moves in Blender too, through material displacement, so no keys,
modifiers or baking are needed. Plants with sway and flutter use the painted foliage values in their
vertex color. Plants with noise animation (flags and cloth cards) use their two noise layers.
Trees with deflection bend at the trunk, and their frond tips wave. The shared **Source wind**
node group holds the time (driven by the frame), the wind direction in Source axes, the wind
strength (the game's 0.5), and the density of the procedural noise that stands in for the game's
noise texture. Branch bending is not rebuilt, because the conversion does not keep each branch's
pivot. Displacement needs **Displacement Only** or **Displacement and Bump** on the material,
which the importer sets. A strip of the take played at speed shows the motion; one frame cannot.

Hanging cables and power lines (`path_particle_rope` entities) are rebuilt when the import has
`--map-data-tool`. The cable's particles are laid along its authored path and pinned at the path
nodes, and the importer runs the effect's own gravity and soft spring for ten seconds of game time
so the cable sags as it does in the game. The result is a round tube through the settled particles,
with the sides the cable renderer asks for. Cables go under **Map → Cables**, one mesh per cable
material. The material is a dark Principled BSDF named after the game's cable material and
tinted by the entity's color; the cable texture is not loaded. Use `--no-map-cables` or
`-MapCables:$false` to leave them out.

`--map-sounds` (`-MapSounds` in the export script) adds the map's own ambient sounds,
soundscapes and sound event points as speakers under **Map → Sounds**. Each layer of a sound event
becomes one speaker at its entity. A sound with loop points plays its intro and then loops for the
whole take. A retriggered sound plays again after random waits within its authored interval, and
anything else plays once from the first frame. Volume and fade distance come from the event and the
entity. In the game only the soundscape the player stands in plays; here every soundscape plays,
fading with distance, so the camera hears the ones near it. The audio is decoded from the
installed game into the cache. Pitch, filter and occlusion settings are not rebuilt.

Props that move on their own in the game (fans, flags, machinery: an entity that names a
`startinganim`, `defaultanim` or `idleanim`) keep their skeleton and that clip. The importer
retimes the clip from the frame rate the map was converted at to the take's frame rate and loops
it for the whole take. Skeletons of props the crop removes go with them.

Water (`csgo_water_fancy`) is rebuilt from the game's water shader. The importer cuts each water
mesh into a grid of about 48 units and measures, at every grid point, how deep the bed lies below
(`WaterDepth`, in Source units) and how brightly the sun lights it (`WaterBedLight`). From those
the water darkens and takes its fog color with depth, decays toward its decay color, fades out at
shallow edges, and mirrors the scene by its Fresnel term. Its waves move, and so do the painted
foam and floating debris. Where the material has caustics, the sun's light focused by the waves
plays on the bed. The caustics follow the shared **Source sun** node group. The bed is seen
straight through instead of refracted, reflections come from Blender instead of the screen, and
the splashes and ripples that players and shots make in the game are not rebuilt. A bed the crop
removed reads as deep water.

Overlays that only change the color below them (graffiti, grime and dirt using the mod2x, multiply,
additive or mod-then-add blend modes) multiply or brighten the surface below as in the game,
instead of covering it with a grey film. Train's graffiti is the clearest case. They let shadows
through and take the fog of the surface below. Single-sided materials hide their back faces from
Cycles cameras too, as they already did in EEVEE, while still casting shadows from both sides.
With the shot's reflection probes loaded, metal that reflects metal (vent ducts, pipes) shows the
map's cubemap after two reflections, so closed metal spaces keep the game's light instead of going
black when Cycles runs out of bounces.

The scene gets two custom properties for the time of day, under **Scene → Custom Properties**.
**Time of day** at 0 keeps the map as imported. At 1 the light follows **Hour** (0 to 24; 12 is
the map as built). Every hour turns the sun 15 degrees, and it sets at 6 and 18. Its color warms
near the horizon and its strength fades after sunset. The sky and every baked light (lightmaps,
ground and probe light, reflection cubemaps) dim and tint toward dusk and night. The baked
sunlight keeps the shadows of the map's sun, so while Time of day is on it switches off, and the
**Time of day sun** lamp lights and shadows everything from the hour's angle instead. Both
properties can be keyed to change the light during a shot. The hour is not game data: CS2 maps
have one fixed sun. The lamps and light sources baked into the lightmaps dim with the rest at
night, and live shadows render slower than baked ones.

Grass, plants and small debris come from the map's compiled clutter. The importer places only the
instances the game would draw from the recorded camera path, using its screen-size cull, as
instances of shared meshes under **Map → Grass and debris**. They take their baked light from the
ground beneath them. Use `--full-map` to place every instance.
When the map has authored baked irradiance, surfaces supply the lighting for nearby decal faces
such as wall signs and markings that do not have their own lightmap coordinates.

## Crop controls

- The launcher selects `--visible-area` (`-VisibleArea` in PowerShell) with a four-metre margin
  for demo shots. This samples the camera path against opaque map geometry. It retains meshes
  near the filmable surfaces and the camera, along with protected collections and routes.
  Narrow openings and off-camera shadows can need a larger margin. If there is no usable
  surface sample, the crop falls back to the camera frusta.
- The direct command without this option uses camera views extending to the map extents
  with 8 metres of padding. Use
  `--view-distance` to impose a nearer limit and `--padding` to adjust the margin around the view.
  Use `--full-map` when off-camera geometry contributes important reflections or shadows.
  The one-command export offers the same controls as `-ViewDistanceMetres`, `-PaddingMetres`,
  and `-FullMap`.
- `--in-tick` and `--out-tick` can tighten the original range. Out is exclusive. A skipped demo tick
  can have no recorded frame, and a tick can have multiple frames at higher capture rates.
- `--tracks $TrackJson --player $SteamId` also preserves the area immediately around the selected
  player's route from the [track scanner](../../FilmmakerDemoInfoGo/trackscan/main.go). Repeat
  `--player` for additional routes.
- The crop preserves lights and the map World. `--keep-collection 'Sky'` protects a named collection
  in a prepared map. Distant sky geometry can live there even when it falls beyond the crop distance.

The crop removes whole mesh objects. A large object spanning several areas stays if its bounds
touch a retained area. The first-person scene uses the renderer's projection when the take
contains it, along with the rendered arm, weapon, glove, and attachment poses. Muzzle cues use
the recorded weapon attachment transform. Other gameplay event cues use positions when the game
supplies them.

The one-command export records **Matte → Gun only** and **Beauty → Without effects** by default.
Blender uses the gun matte to carry the original first-person pixels and the difference between
the two beauty movies to preserve visible effects from the original camera. Both layers have
independent switches under **Effects → Native capture controls → Object Properties → Custom Properties**.
Turn them off when changing the camera or rendering the editable
arms and weapon. Semi-transparent effects can retain color from the original background when
the Blender background changes. The capture at the original camera preserves the look and timing,
and gameplay event cues remain editable. The CS2 reference scene includes recorded audio when
the take contains it.

For a different camera, disable **Captured viewmodel** and **Captured effects**.
The recorded player's third-person mesh lives under **Players → POV body and equipment**
when available. Enable that collection for both viewport and rendering to show the player.
Disable the first-person foreground in the compositor for a third-person shot.

When the runtime includes the smoke reader, Blender also imports the recorded smoke shell
as an editable volume. For the recorded camera, a projected opacity estimate from those
volumes and the native beauty passes fades the Blender background behind captured smoke.
The opacity and plume edges are approximate. Turn off **Captured effects** to render the
editable volumes from a different camera. They follow the recorded shape updates and world
positions. The importer reads each cloud's RGB tint and uses the shell and seed positions
to estimate density, with a tapered boundary and procedural detail. The game does not store
the full rendered light field here. The editable result can differ in color, dissipation and
edge shape, especially when a camera passes through smoke. With texture packing enabled, each distinct volume state is stored once
in a packed image with stepped animation. Large sheets fall back to an external sequence.
For a map with baked sun visibility and recorded smoke, the importer sets the main
scene and first-person scene to Cycles with 32 samples and denoising. Diffuse bounces are
disabled because indirect light is already in the atlas. The EEVEE replay shadow probe uses
Shader to RGB, so its player shadows on baked meshes are unavailable in this setup.
The **Smoke sun visibility** group estimates soft shadows from plume bounds along the authored
sun direction. It follows plume transforms and render visibility. It does not trace individual
voxels or react to density edits. Hide a plume in renders to remove its shadow as well.

Select a plume under **Effects → Recorded smoke volumes**. In its Shader Editor, the four teal
nodes above the material set **Smoke density**, **Edge movement**, **Skylight** and **Ambient fill**.
Change **Emission Color** on the Principled Volume to retint the scattered light. Animated 4D
noise moves continuously while recorded occupancy uses stepped keys. The upper part of the
volume receives more skylight. A lower skirt extends the density by up to one recorded cell.
On maps with an HDR sky the importer hides unsupported opaque cloud cards in the 3D skybox.
Legacy two-layer lightmapped materials use vertex weights and the blend modulation texture
to recover painted areas. This restores base colour without a separate second-layer normal.

When the recorded seeds stay above the detonation plane, the importer checks five points
on the map below the cloud. A flat supporting surface limits leakage through raised walkways.
Sloped floors, doorways and clouds with seeds below that plane keep the full volume.

### Editable Source 2 particles

For CS2 with a readable local package and Source 2 Viewer, the importer follows selected
child references in the installed smoke and ground-fire particle definitions. It packs the
sprite sequences into texture atlases when texture packing is enabled. The export cache
depends on the installed package and converter. Missing definitions or unsupported sprite
sheets leave the volume and ribbon effects available.

- **Effects → Recorded fire** holds animated control points from the demo. Each follows a
  cell's recorded position and active ticks. The procedural ribbons are hidden in the final
  render when the particle layers are available. Older journals without fire data need
  regeneration from the demo for these layers.
- **Effects → Source 2 particles** contains flame, gas, ground and smoke sprites. Select
  a sprite object to adjust **Size** in its Geometry Nodes modifier. **Movement** adjusts
  flame travel or surface playback. The shared materials expose flame brightness and smoke
  detail. For a different camera, change the camera object in the billboard node groups.
- The smoke sprites follow the sampled outer shell. Keep the corresponding volume for the
  dense interior. **Captured effects** suppresses the editable sprites and volumes when
  the recorded layer is selected.

The exporter implements these four children and a subset of their operators. It reconstructs
individual sprites deterministically from the journal. It has no per-particle game state,
heat distortion, collision solver or slope alignment. Sequences play at a uniform frame
spacing within each cycle. Clips starting mid-effect can differ during the first seconds.

With a captured foreground mask, a sun and FFmpeg on PATH, the importer estimates the
brightness of the first-person models from the recorded camera. It keys a separate
**First-person sunlight** and a **First-person reflected light** compositor node. The
calibration tracks changes in the visible foreground, so switching models can affect
exposure. Edit those curves when changing the lighting. The resulting keys work without
FFmpeg or the original video. The native overlay still requires the recorded media.

Keep the projected opacity sequence with the movie files for the recorded camera. [Smoke journal format verification](https://github.com/DrEAmSs59/CS2-insight-agent/blob/main/docs/replay-effects-validation/probe-output/smoke-geometry-r1r2-conclusion.md)

Pass `-NativeOverlay:$false` for an editable-only take with a single reference movie. For a manual
capture, enable `render pass add matte gun` and `render pass add beauty nofx` before recording,
then import with `--native-overlay`.

## Surface detail and contact shadows

On maps with baked sun visibility, the **Source baked irradiance** shader group uses the
material normal for sunlight and keeps the geometric normal for the shadow probe.
**Local contact shadows** measures nearby geometry within 0.65 metres. Adjust the factor
on **Contact strength** to blend this occlusion into the indirect lighting. Set the factor
to zero for the unmodified indirect light. The atlas still determines sunlight visibility.
These controls are separate from the first-person lighting and the recorded smoke.

## Compare the same ticks

Use a 64 fps take with one frame per tick and all three passes. Set `$Take` to its
`Blender_*` directory, `$Output` to the project and `$Comparison` to an empty folder.

For editable frames on Windows with an NVIDIA GPU, the preview script checks for a
running Blender instance, estimates available memory from the packed file size and checks
GPU load before launching Blender. It uses four samples, four host threads and a temporary
1024-pixel limit on ordinary packed PNG textures. It leaves the project and original images
untouched. Memory checks are estimates. For example, add `-WaitSeconds 600` to wait up to
ten minutes for Blender to close and for 30 seconds of stable resources. A different
application can start during a render. The script checks again before each frame and
leaves completed PNGs available to resume the same job. For EEVEE use `-Engine eevee` and a different output folder.

```powershell
./Automation/cinematics/preview-blender-take.ps1 -Blender $Blender -Project $Output -Take $Take `
    -Output $Comparison -Tick $InTick -Engine optix
```

Pass an array such as `-Tick $InTick,($OutTick - 1)` to render multiple frames in the same
session. The direct Blender command below bypasses the process and memory
checks. The two ticks are the start and last included tick. Use the Python command on
either result folder to build the viewer.

```powershell
& $Blender -b --factory-startup -Y $Output --python-exit-code 1 --python Python/blender/blender_take_compare.py -- `
    --take $Take --output $Comparison --ticks $InTick ($OutTick - 1) --modes capture volume editable
python Python/verify/compare-blender-take.py --take $Take --output $Comparison --in-tick $InTick --out-tick $OutTick
```

Background comparisons default to 75% or the saved percentage, whichever is lower, and cap
both axes at 960 × 540. Use `--percentage` to choose a smaller preview. For an unscaled
comparison of an 854 × 480 take, use `--percentage 100` with a project saved at 100%.
The renderer records the actual percentage in `render-settings.json`. Keep it beside the
PNGs so the verifier can scale the native passes and matte to match. Use a separate directory
per engine and setting. `--optix` uses Cycles on NVIDIA GPUs and stops if OptiX is unavailable.
`--eevee` selects EEVEE for both the world and first-person layers. With neither option the
project engine determines the choice. Run the two tests sequentially. EEVEE previews
use nearest sampling on the packed smoke slices, alpha blending for the sprite layers and
a lower shadow resolution scale to fit more lights into the shadow buffer. Use the other
engine's folder as `--baseline` to label both sets in the comparison viewer.

The second command needs OpenCV and NumPy. Open `Compare.html` to slide between native and
rendered pixels. The CSV measures mean absolute error in display RGB on a 0–255 scale.
The effects mask includes all changes above 15 levels in any channel between the two native
beauty passes, excluding the first-person matte. It includes fire as well as smoke.
Use `--baseline` with the previous comparison folder on the second command to include the
previous editable and volume renders for the same ticks in the viewer and CSV.
The renderer skips existing PNGs. Use a new directory when settings or assets change.

## Performance reports

The export script writes a `.metrics.json` beside the take. It records the file size, scene load
time, memory use, mesh and texture counts, sequential frame evaluation, and scrub latency.
Background exports measure scene evaluation and scrub latency. Run
`blender_take_benchmark.py` with `--solid` to also time Solid Mode's renderer (Workbench) on
consecutive frames at preview resolution without opening a window. That covers evaluation and
drawing, but not the interface or the timeline's frame dropping, which only `--viewport` in a
Blender window measures.
Add `--shading texture` to `--solid` for Workbench with base colors. In a Blender window,
`--viewport --shading texture`, `material` or `rendered` measures timeline redraws with
textured Solid, Material Preview or the saved render engine. Redraw rate includes partially
converged frames and differs from completed renders per second.

The take opens in textured Solid mode with frame dropping enabled. Workbench uses an
active base-color image where available. Use Rendered mode to see shader layers, lighting
and volumes. The viewport uses eight Cycles samples with preview denoising or four EEVEE
samples with temporal reprojection. These settings leave final samples and packed textures
unchanged. For interactive Cycles GPU rendering, enable your device in Blender's System
preferences. The comparison script only selects devices in its own process.

## Reference map import

`Python/blender/blender_map_library.py` builds an unmodified reference `.blend` of a map with a
bundled third-party map builder. Use it to check whether a difference comes from the take's
material and lighting work or from the converted assets themselves.

```powershell
python Python/blender/blender_map_library.py --map $Cs2Maps\de_cache.vpk --output de_cache-reference.blend --work $Folder
```

The builder files in `Python/blender/third_party/map_library/` are byte-for-byte copies of an
MIT-licensed project, kept with its `LICENSE`. The script checks their SHA-256 before every
build and refuses to run if a file changed. Do not edit them; put SourceMVM changes in
SourceMVM files. Blender runs headless.

## Blender checks

```powershell
& $Blender -b --factory-startup -Y --python-exit-code 1 --python Python/tests/blender-take-tests.py
& $Blender -b --factory-startup -Y --python-exit-code 1 --python Python/tests/blender-effects-plate-tests.py -- --ffmpeg $Ffmpeg
```

The cable hanging, tube, sound scheduling, water depth fill and time-of-day sun run without
Blender:

```powershell
py -3 Python/tests/blender-take-map-scene-tests.py
```

```powershell
py -3 Python/tests/blender-take-water-daytime-tests.py
```

```powershell
py -3 Python/tests/blender-take-item-math-tests.py
```
