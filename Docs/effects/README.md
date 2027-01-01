# Effects & Lighting Documentation

Maintained contracts for CS2 world effects, atmosphere, relighting, shadows, and ragdoll physics.
Read [`update-resilience.md`](update-resilience.md) first after a CS2 update if world hooks or
schema fields break.

## Lighting, relighting & map data

| Document | Covers |
| --- | --- |
| [`whole-map-relighting.md`](whole-map-relighting.md) | Environment-owned native lighting, `mirv_relight` CLI, probe GI, reflections, smoke/VFX lights, and clustered shadows |
| [`whole-map-relighting-performance.md`](whole-map-relighting-performance.md) | Lighting frame timings, profiling workflow, and `mirv_relight` A/B performance switches |
| [`gpu-pass-profile.md`](gpu-pass-profile.md) | Per-pass GPU timing (`mirv_filmmaker gpuprofile`) |
| [`map-data-extraction.md`](map-data-extraction.md) | Native per-map extraction of authored lights, collision, and shadow casters (`MapDataTool.exe`) |
| [`interior-lighting-testing.md`](interior-lighting-testing.md) | Interior lighting camera validation, map sweep, and authored-light audit runbook |

## World, sky, shadows & atmosphere

| Document | Covers |
| --- | --- |
| [`night-mode.md`](night-mode.md) | Tonemapper exposure lock and Time-of-Day presets (`LOOK → SUN & EXPOSURE`) |
| [`sun.md`](sun.md) | Live sun direction, colour, and baked vs live shadow gates (`LOOK → SUN & EXPOSURE`) |
| [`shadow-separation.md`](shadow-separation.md) | Baked vs live shadow separation, engine shadow switches, and sun cascade ladder |
| [`skybox.md`](skybox.md) | Custom skybox import, live GPU sky rotation, and cloud overrides (`LOOK → SKYBOX & CLOUDS`) |
| [`ground-fog.md`](ground-fog.md) | Interactive 2D-fluid ground fog, fog shadows, and transparent-effect compositing |
| [`in-world-weather.md`](in-world-weather.md) | Weather in the ray tracing scene: lying snow and sand and wet ground are in; falling snow and sand that the map stops are still a plan |
| [`smoke.md`](smoke.md) | T/CT smoke colour overrides and automatic `SmokeFx_Reapply()` retriggering (`EFFECTS → SMOKE & TINT`) |
| [`smoke-parameters.md`](smoke-parameters.md) | Smoke density, radius, opacity, and volume appearance parameters |
| [`world-modulation.md`](world-modulation.md) | World, prop, model, sky, and particle colour modulation (`WorldModulation`) |

## Physics & update recovery

| Document | Covers |
| --- | --- |
| [`ragdoll-physics.md`](ragdoll-physics.md) | Ragdoll gravity, velocity, and physics overrides (`RAGDOLLS → PHYSICS`) |
| [`update-resilience.md`](update-resilience.md) | Post-update recovery layers and `mirv_filmmaker world health` triage |
