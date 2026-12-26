# World Effects (World Warp)

`CONFIG > EFFECTS > WORLD EFFECTS` bends the whole scene. Every mode is off by default and costs
nothing while off. Main menu and loading screens are never affected.

| Mode | What the world does |
| --- | --- |
| Little Planet | The ground closes into a small ball that the player stands on |
| Inception | The far street curls up and overhead |
| Rolling Horizon | The far street bends up or down |
| World Wave | A wave rolls through the map |
| World Fold | One side of the street stands up along a hinge |

CS2's own geometry is cut finer on the graphics card and bent before it is drawn. The picture itself
is never stretched, blurred or filled in.

## The camera stays normal

Only the world is bent. No mode changes the view angles, the field of view, the position or the
demo's speed, so looking, walking and every camera tool feel as they do with the effect off.

Where the bend stands is decided by `BendAnchor` in
[WorldWarpMath.h](../../AfxHookSource2/Filmmaker/WorldWarp/WorldWarpMath.h):

- It is placed when the mode is switched on, at the height of the real floor below. Looking around,
  jumping, crouching and view bob never move it.
- In first person and chase view the ground around the player is never bent. Little Planet, Inception
  and Rolling Horizon walk along under the player (not under a circling chase camera). World Fold gives
  way to a player walking toward it and stays put otherwise.
- A jump to another player or place puts the bend there, on the new floor.
- A free camera or a camera path leaves the bend where it is, so a planet can be filmed from outside.
- "Place at camera" pins it to one place in the map. "Auto" returns to the rules above. A player who
  walks onto the bent part of a pinned bend sees the world turned so the floor under them is level.

## The bend

- Triangle lists keep the game's vertex shader. A generated hull and domain shader behind it cuts
  each triangle so its bent edges stay within half a pixel of the true curve, then moves the points.
  One pair serves every vertex shader with the same output signature. Strips use a patched copy of
  the game's vertex shader instead.
- The world position is worked out from the clip position with the draw's own
  `PerViewConstantBuffer_t`. CS2 stores `g_matWorldToProjection` there by columns: its shaders
  compute `c0 * x + c1 * y + c2 * z + c3` of the world position plus `g_vWorldToCameraOffset`.
- An edge gets the same number of cuts from both triangles that share it, so no crack opens.
- The depth pre-pass and the color pass are bent by the same exact math, so depth, ambient
  occlusion and soft particles agree with the picture.
- Only draws in the world's depth range and at the world's own size are bent. That size is the
  scaled one below 100% render scale. Arms, weapon, HUD, panels and shadow maps are left alone.
- The area around the player is flat in every mode.
- The 3D skybox follows a bend that drops, Little Planet and World Wave, and stays put for a bend that
  rises.

### Turning it on

Shaders are examined and built on a background thread. Meanwhile the normal picture is drawn, and
the driver meets at most eight new shader pairs per frame through a bend of zero. The bend appears
in one step when everything on screen is ready.

### Engine settings

The game skips what its straight view cannot see, and the bend may bring exactly that into sight.
While a mode is on, a table in
[WorldWarpConvars.cpp](../../AfxHookSource2/Filmmaker/WorldWarp/WorldWarpConvars.cpp) holds the
convars for culling, occlusion, small objects, light binning and player labels. Each one returns to
its earlier value when the mode, the demo or the map ends. The log category `worldwarp.convar` shows
every old and new value.

## Console

```text
mirv_filmmaker worldwarp mode <off|littleplanet|inception|horizon|wave|fold> [preset]
mirv_filmmaker worldwarp set <key> <value>
mirv_filmmaker worldwarp origin camera|clear|<x> <y> <z>
mirv_filmmaker worldwarp reset | status
mirv_filmmaker worldwarp debug <switch> <0|1>
mirv_filmmaker worldwarp probe
```

`debug` turns one part off to find a fault:

| Switch | Part |
| --- | --- |
| `tess` | Cutting triangles finer. Off, only their corners are bent |
| `prepass` | The bent depth pre-pass |
| `exactdepth` | The game's own depth test for the color pass. Off, it is relaxed a little |
| `skybox` | The 3D skybox following the bend |
| `backfaces` | Drawing one-sided walls from behind (off by default) |
| `picture` | Paints every surface with the world position the bend works out for it: lines every 128 units, and a magenta ball at a pinned origin (off by default) |
| `straight` | Runs everything with a bend of zero (off by default). Together with `picture`, the lines must lie still on the walls while the camera moves |
| `cull`, `gpu`, `occlusion`, `size`, `light`, `hud` | One group of engine settings |

`probe` reads the per-view constants of one frame's bent draws back from the graphics card. For each
different set, `worldwarp.probe` logs the eye it stands for next to the engine's, and the pixel a
point 512 units ahead lands on next to the pixel the engine's own matrix gives.

`status` and the `worldwarp` log category print the same counters. `shown=1` means the bend is on
screen. `pending` counts draws waiting for a shader, `dropped` draws left out for that reason,
`otherSize` and `noDepth` draws that were not taken for the world, and `deferred` draws that came
through a deferred context and could not be bent. `stands at` is the middle of the bend on the floor.

## Code and tests

- [WorldWarp/](../../AfxHookSource2/Filmmaker/WorldWarp): `WorldWarp.cpp` (state, where the bend
  stands), `WorldWarpMath.h` (the bends), `WorldWarpShader.h` (the same math in
  HLSL), `WorldWarpDxbcMath.h` (generated and patched shaders), `WorldWarpRender.cpp` (draws),
  `WorldWarpConvars.cpp` (engine settings).
- `WorldWarpMathTests` covers the bends, the subdivision and where the bend stands while a player looks,
  jumps, walks and is switched.
- `WorldWarpShaderHarness` draws a scene through the real shaders without the game and compares
  each pixel with the exact bend. Its scene shader declares the per-view constants as CS2 does. `--hardware` uses the graphics card, `--images <folder>` writes
  pictures and `--signatures <folder>` tries a folder of vertex shaders dumped from the game.

## Known limits

- The map has no geometry where players never look: backs of buildings and open roofs show as
  gaps when a bend turns them toward the camera. `debug backfaces 1` closes one-sided walls.
- A triangle can be cut 64 times per edge, so ones much larger than about 1,000 units show facets.
- Smoke, fire and projected decals are rebuilt from the unbent scene. They stay at their old place
  or disappear on the bent part. The Environment lighting, wall media, camera path and map markers
  use the unbent scene as well.
- Tall buildings run into each other on the inside of a tight fold.
- Overhead player names and target names are hidden in every mode, because the game places them for the
  straight world.
- Drawing the whole map without culling and light binning costs frame rate.
