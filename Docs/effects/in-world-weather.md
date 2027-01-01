# In-world weather

## What is built

With ray tracing on, before any ray is traced:

- **Lying snow and sand** are written into the G-buffer as the ground's own colour, normal and roughness
  (`EnvironmentRender.cpp` `RenderSnowSurfaces`, through `RtLightingPipeline`'s `SurfaceCoater`). Sun, lamps, shadows
  and bounce light then treat them like any other surface.
- **Rays that hit the ground elsewhere** see the same cover. `RtGroundCover.hlsli` covers a hit that faces up and has
  open sky above it, so bounce light and reflections carry the snow's or sand's colour. That test is simpler than the
  one on screen: it knows nothing of drifts or footprints.
- **Wet ground and puddles** are material changes, reflected by rays.

Falling snow, blown sand and the `Engine overlay` rain are still drawn over the finished picture. They hide behind
walls, but rays do not see them. The 3D skybox gets no snow.

The rest of this page is the plan for those.

## Plan

Goal: every flake, grain and drift sits at a real place in the map, is stopped by the real walls,
floors, props and players, and is lit like everything else. Keep the same weather types, looks and
controls.

## Why today's weather looks fake at walls

The current weather is described in
[`environment-scene-editor.md`](../features/environment-scene-editor.md). The parts that cause this:

| Part | How it works now | What goes wrong |
| --- | --- | --- |
| Falling snow, rain, ash, sand | Each particle's position is a formula of its grid cell and the demo clock. Nothing is ever hit. Shelter is a top-down sky map and a grid of 16-unit cells, checked only where the particle is now | The wind carries a particle through a wall and it shows up on the other side. Sand grains are stretched up to about 10 times their width, so they stick into walls |
| Lying snow and sand | A coat on the drawn ground (painted onto the finished picture without ray tracing). The ground is not moved | Snow cannot stand in front of a wall foot or a prop, and drifts follow the grid, not the wall |
| Blown ground drifts | A 2D wind over a top-down floor map. The drift floor is the lowest floor within 64 units | The layer bleeds into corners and through thin walls |

## Ways to do it

**The engine's own particle system (custom `.vpcf` with world-trace collision).** Real engine
particles, but CPU simulated, so thousands of per-particle traces are expensive; random seeds, so a
seek or a second export does not repeat; compiled assets; and they do not take the ray-traced
lighting. Not recommended for the weather itself. Its collision modes are documented on
[Valve's wiki](https://developer.valvesoftware.com/wiki/Particle_System_Constraints), mostly for
Source 1, so anything relied on would need testing in CS2.

**Our ray tracing scene (recommended).** It already holds the real map, props, doors, glass and
players, and its `DXR particles` rain (`RtRainDebris.hlsl`) already stops at roofs and walls with a
ray. The rest of the weather moves into it.

## Design

| Part | In-world version |
| --- | --- |
| Falling snow, ash, sand grains | Same formula of demo time, so the look stays and seeks repeat. One ray per visible particle back toward where it came from: if it hits, the particle never got here. A short ray trims the sprite at a wall |
| Rain | Already works this way in `DXR particles` mode. Make it match the current rain look |
| Lying snow and sand | At map load, rays against the real geometry give a depth for every floor spot (open sky, lee and windward side of walls). That depth becomes a real surface in the ray tracing scene: it stops at walls, casts shadows, shows in reflections, and the existing foot tracking presses into it |
| Blown drifts and gusts | Real grains carried by the existing wind field and stopped by rays. The soft layer is kept, cut off by the real geometry |
| Tumbleweeds, splashes | Collide with the same rays |
| Wetness and puddles | Already material changes in the ray traced renderer. Keep |

Without ray tracing (off, or a card that cannot), the current weather stays, with one addition: walk
the 16-unit grid back toward the source. That catches walls thicker than 16 units.

## Order of work

1. Bring the newest weather code into the ray tracing branch.
2. Falling snow stopped by walls. Smallest change, most visible fix.
3. Sand grains and ash.
4. Lying snow and sand as a real surface.
5. Blown drifts, gusts, splashes, tumbleweeds.
6. The grid-walk fix for the renderer without ray tracing.

## Open risks

- Cost is not measured yet. It grows with the number of visible particles; `mirv_rt status` shows the
  rain and debris pass time.
- The baked snow surface needs memory per map and a budget for how far out it is built.
- A sheet of real geometry over every floor must not fight the game's own floor (it has to sit above
  the drawn surface, which can be a unit or two above the collision floor).

## Saved state

The weather as it was before this work is saved as `refs/snapshots/weather-2026-12-29-main` (the
newest weather, which was not committed) and `refs/snapshots/weather-2026-12-29-rt`. Restore one file
with `git checkout refs/snapshots/weather-2026-12-29-main -- <path>`.
