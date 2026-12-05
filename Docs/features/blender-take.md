# Import a SourceMVM take into Blender

The [Blender importer](../../Automation/tools/blender_take.py) builds a `.blend` from a completed
CS2 Render workspace take. It fits the camera to the recorded frames and removes map mesh objects
outside the shot before saving. Takes with native scene data also carry evaluated model poses
and gameplay event cues. The capture movie opens as a separate reference scene for comparison.

## Export from the launcher

Open **Advanced → Blender**. Choose a demo, select the player POV, and set the start and end
ticks with the sliders or number fields. The end tick is exclusive. On first use, choose the
Blender executable, the Source 2 Viewer CLI executable, and a shared asset cache folder. The
launcher remembers those paths. Choose a new output file and select **Export Blender file**.
Blender runs in background mode to build and check the saved project.
The exporter records at 64 fps by default, checks that each selected CS2 tick has a corresponding
frame, and crops the map to the shot. Use **Keep the full map** if the shot depends on off-camera
shadows or reflections.

The Blender tab appears when the launcher's CS2 runtime and demo parser are installed. If CS2 is
already running, close that session before starting an export. The launcher uses a separate offline
replay window for the capture and closes it after recording.

## Capture and import in one command

The [export script](../../Automation/cinematics/export-blender-take.ps1) launches an offline replay,
selects the player, records the exact range, then opens the take in Blender in background mode.
`$Blender` and `$Source2ViewerCli` are executable paths. `$Cache` and `$Output` should use the
project's heavy storage drive. Out is exclusive.

```powershell
& Automation/cinematics/export-blender-take.ps1 -Demo $Demo -SteamId $PlayerSteamId `
    -InTick $InTick -OutTick $OutTick -Output $Output -Cache $Cache `
    -Blender $Blender -Vrf $Source2ViewerCli
```

For a take recorded manually, `mirv_filmmaker render scenedata 1` enables the native sidecar.
The importer can resolve the installed map when the manifest has its name and the command supplies
`--gameinfo $GameInfo`, `--vrf $Source2ViewerCli`, and `--cache $MapCache`. Use `--map` to choose a
particular Workshop package or a prepared map.

The launcher records at 1920×1080.
The script accepts `-Width` and `-Height` to choose a different CS2 capture window.
`-MapDataTool $MapDataTool` selects the utility for map lighting if a local build is unavailable.
The capture defaults to compact MP4 plates. `-LosslessPlates` selects HuffYUV AVI.

For installed maps with a supported HDR atlas, the importer caches the compiled map's baked
irradiance and transfers its authored UV coordinates to matching Blender triangles. When
coincident triangles use different atlas charts, their imported lightmap UVs resolve the match.
When the map stores a sun-shadow channel, static meshes use its shadow texture for the diffuse
sunlight. Blender's live Sun still lights replay models and other objects without lightmaps.
Directional irradiance, sunlight highlights, material shading and exposure can still differ from
Source. Lamps and window lights that the map keeps out of the lightmap, with only their shadows
baked, are added to a cached copy of the irradiance atlas: each barn, rect or omni2 light is
shaded per lightmap texel and masked by its baked shadow channel. Their light cookies and specular
highlights are not rebuilt. The authored fixture collection remains editable and is hidden while baked lighting is active. Use
`-BakedLighting:$false` to light the map with the imported fixtures. Fixture positions and
dimensions come from the map, and brightness uses an approximation of Source photometric values.
The exporter also loads supported HDR skies and places any separately packaged 3D skybox
using its authored scale and origin. When baked irradiance is active, the 3D skybox is lit from
its own baked atlas, static props without lightmap coordinates take the baked light of the ground
below them, and the HDR sky is used as a visible backdrop so its light is not applied a second
time. Players, weapons and entities take the same ground light, keyed over the shot, and the
first-person models take it from below the camera. Players, weapons and entities also shadow the
baked sunlight: a very faint copy of the Sun, **Replay shadows on baked surfaces**, lights only
lightmapped meshes and is blocked only by replayed models, and the share of it a surface still
receives multiplies the baked sunlight. Walls and props keep their lightmap shadows.

Frames from baked maps then go through the map's own CS2 post processing in the compositor: the
master post processing volume's exposure range, the tonemap curve of its `.vpost` file and that
file's color correction table, read from the installed game. Captured CS2 layers are mixed in
afterwards, because they already carry it. The **CS2 post processing** compositor nodes are
ordinary node groups; mute them to see the untonemapped render, and turn the viewport's
compositor on to preview them. Bloom, vignette and dither are not rebuilt.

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
3. Run Blender 5.3 in background mode from the repository root. `$Blender` is the executable path.
   `$Take`, `$Map`, and `$Output` are the take folder, map asset, and new `.blend` path.

```powershell
& $Blender -b --factory-startup -Y --python-exit-code 1 --python Automation/tools/blender_take.py -- `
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

Map textures larger than 2048 pixels on a side are used through smaller copies kept in the
cache, which keeps a full-map shot renderable on a 12 GB graphics card with default Blender
preferences. Textures of players, weapons and hands, lighting atlases and the cached originals
keep their size, and no geometry is changed. `--max-texture 0` keeps every texture at full size;
the renderer then needs far more memory.

The exporter combines compatible opaque world fragments in 16-metre tiles. Each joined mesh
keeps the original faces, material and lightmap coordinates, and lists its source objects
under **Custom Properties → Source fragments**. Use `--keep-map-fragments` or
`-KeepMapFragments` to keep the original object boundaries for editing.

## Outliner and materials

The main scene groups the map, lighting, cameras, players, weapons, entities, and effects in
named collections. Map geometry, static props, and overlays have their own collections. The
**First-person models** scene keeps the arms, gloves, weapons, and viewmodel camera editable.
The **CS2 replay reference** scene holds the original capture for comparison.

Switch the viewport to **Material Preview** or **Rendered** to inspect transparent materials.
The importer keeps original cutout and alpha textures. Overlays and decals do not cast shadows.
Leaves and cards whose Source material lets light through its back face
(`F_TRANSMISSIVE_BACKFACE_NDOTL`) get a **Source back-face transmission** Translucent BSDF. It is
added to the surface and colored by the albedo or the authored transmissive texture, so backlit
foliage is no longer black. Their material thickness is set to zero, because EEVEE otherwise
treats a card as a solid and passes on only about a fifth of the light. Alpha-tested
`csgo_foliage` materials also get the game's coverage rule, which thickens distant and edge-on
leaf cutouts before the alpha test. When the conversion omits a Source glass
material's opacity input, it extracts the authored dust mask and tint from installed map assets.
These drive editable opacity and surface nodes. A uniform value from the material parameters
is used if the mask is unavailable. Colored transmission, refraction and cubemap glass can
still differ from CS2.
For supported single-layer material references, the importer reapplies authored texture
brightness, contrast and saturation using the original tint mask and texture reflectivity.
Tinted environment materials are recolored toward the model tint's hue only where their tint
mask says, with vertex paint applied the same way, instead of multiplying the whole texture.

Layered floor and wall materials are rebuilt from the installed game textures: every paint layer
with its height blending, seam borders, detail normals, facing-direction mask and color overlay,
including layers projected along the world axes. The result is an editable node group per
material. Wetness and puddles, the seam bevel and projected layers' normal maps are not rebuilt,
and a projected layer follows only the main axis a surface faces.

Grass, plants and small debris come from the map's compiled clutter. The importer places only the
instances the game would draw from the recorded camera path, using its screen-size cull, as
instances of shared meshes under **Map → Grass and debris**. They take their baked light from the
ground beneath them. Use `--full-map` to place every instance.
When the map has authored baked irradiance, surfaces supply the lighting for nearby decal faces
such as wall signs and markings that do not have their own lightmap coordinates.

## Crop controls

- By default, camera views extend to the map extents, with 8 metres of padding. Use
  `--view-distance` to impose a nearer limit and `--padding` to adjust the margin around the view.
  Use `--full-map` when off-camera geometry contributes important reflections or shadows.
  The one-command export offers the same controls as `-ViewDistanceMetres`, `-PaddingMetres`,
  and `-FullMap`.
- `--in-tick` and `--out-tick` can tighten the original range. Out is exclusive. A skipped demo tick
  can have no recorded frame, and a tick can have multiple frames at higher capture rates.
- `--tracks $TrackJson --player $SteamId` also preserves the area immediately around the selected
  player’s route from the [track scanner](../../FilmmakerDemoInfoGo/trackscan/main.go). Repeat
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

When the runtime includes the smoke reader, Blender also imports the recorded smoke shell
as an editable volume. For the recorded camera, a projected opacity estimate from those
volumes and the native beauty passes fades the Blender background behind captured smoke.
The opacity and plume edges are approximate. Turn off **Captured effects** to render the
editable volumes from a different camera. They follow the recorded shape updates and world
positions, with an approximation of CS2's density, noise, and scattering. [Smoke journal format verification](https://github.com/DrEAmSs59/CS2-insight-agent/blob/main/docs/replay-effects-validation/probe-output/smoke-geometry-r1r2-conclusion.md)

Pass `-NativeOverlay:$false` for an editable-only take with a single reference movie. For a manual
capture, enable `render pass add matte gun` and `render pass add beauty nofx` before recording,
then import with `--native-overlay`.

## Performance reports

The export script writes a `.metrics.json` beside the take. It records the file size, scene load
time, memory use, mesh and texture counts, sequential frame evaluation, and scrub latency.
Background exports measure scene evaluation and scrub latency. Solid Mode drawing requires a
separate interactive viewport measurement.
The take opens in Solid Mode with frame dropping enabled. Render materials and lighting
remain available for final output.

## Reference map import

`Automation/tools/blender_map_library.py` builds an unmodified reference `.blend` of a map with a
bundled third-party map builder. Use it to check whether a difference comes from the take's
material and lighting work or from the converted assets themselves.

```powershell
python Automation/tools/blender_map_library.py --map $Cs2Maps\de_cache.vpk --output de_cache-reference.blend --work $Folder
```

The builder files in `Automation/tools/third_party/map_library/` are byte-for-byte copies of an
MIT-licensed project, kept with its `LICENSE`. The script checks their SHA-256 before every
build and refuses to run if a file changed. Do not edit them; put SourceMVM changes in
SourceMVM files. Blender runs headless.

## Blender checks

```powershell
& $Blender -b --factory-startup -Y --python-exit-code 1 --python Automation/tests/blender-take-tests.py
& $Blender -b --factory-startup -Y --python-exit-code 1 --python Automation/tests/blender-effects-plate-tests.py -- --ffmpeg $Ffmpeg
```
