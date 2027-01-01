# SOURCE:MVM documentation

This index separates maintained feature contracts from research and inherited notes. Code shows
current behavior. The user's request and the maintained contracts show intended behavior. When
they disagree, follow the intent, then update the implementation and the documentation.

## Start here

| Area | Maintained document |
| --- | --- |
| Cloning, building and launching on a new machine | [`collaborator-setup.md`](setup/collaborator-setup.md) |
| First local launch | [`local-quickstart.md`](features/local-quickstart.md) |
| Clappy's first-launch tour (`mvm_onboarding`) | [`filmmaker_onboarding.md`](features/filmmaker_onboarding.md) |
| Build and repository layout | [`../BUILDING.md`](../BUILDING.md), [`../CONTENTS.md`](../CONTENTS.md), [`../CLAUDE.md`](../CLAUDE.md) |
| Demo browser | [`filmmaker_demos_feature.md`](features/filmmaker_demos_feature.md) |
| Blender export for installed maps and demo clips | [`blender-take.md`](features/blender-take.md) |
| Play page + workshop map sorting | [`filmmaker_play_menu.md`](features/filmmaker_play_menu.md) |
| HC Tracker link + Report Bugs (main menu, launcher) | [`filmmaker_community.md`](features/filmmaker_community.md) |
| Version button and the What's new popup (`CHANGELOG.md`) | [`filmmaker_whats_new.md`](features/filmmaker_whats_new.md) |
| Movie director and cameras | [`filmmaker_movie_controls.md`](features/filmmaker_movie_controls.md), [`camera-editor-feature.md`](features/camera-editor-feature.md), [`filmmaker_camera_path_shake.md`](features/filmmaker_camera_path_shake.md) |
| Player POV: the In-game HUD as the player saw it (round radar, their crosshair), and the plan for the rest | [`player-pov.md`](features/player-pov.md) |
| Film craft: lenses, roll, speed, framing, cuts and Before/After pairs (the MCP `film_guide`) | [`film-craft.md`](features/film-craft.md) |
| Recording FPS (mux + host_framerate; dial preview-only) | [`filmmaker_render_fps.md`](features/filmmaker_render_fps.md) |
| Render passes (Beauty / Depth / Normal / Matte × visibility, synchronized multipass) | [`filmmaker_render_passes.md`](features/filmmaker_render_passes.md) |
| Render workspace: range nudges, the done sound, previous renders | [`filmmaker_render_workspace.md`](features/filmmaker_render_workspace.md) |
| Window resize and engine video mode | [`filmmaker_window_resize.md`](features/filmmaker_window_resize.md) |
| Live demo scrubbing (the world follows timeline and demo-bar drags) | [`filmmaker_demo_scrubbing.md`](features/filmmaker_demo_scrubbing.md) |
| Follow / Attach camera | [`follow-camera/README.md`](follow-camera/README.md) |
| Config and camera effects | [`filmmaker_config_panel.md`](features/filmmaker_config_panel.md), [`filmmaker_camera_shake.md`](features/filmmaker_camera_shake.md) |
| Death animations (clip-exact, then ragdoll) | [`filmmaker_death_animations.md`](features/filmmaker_death_animations.md) |
| Actor animations (Half-Life: Alyx clips on CS2 players) | [`filmmaker_actor_animations.md`](features/filmmaker_actor_animations.md) |
| Nervous System (post-death reactions: reach for the wound, breathe, writhe, twitch) | [`filmmaker_nervous_system.md`](features/filmmaker_nervous_system.md) |
| Method Acting (ragdoll pose and behavior overrides) | [`filmmaker_method_acting.md`](features/filmmaker_method_acting.md) |
| Lens: depth of field, bokeh iris, lens flare, lens rain | [`filmmaker_lens.md`](features/filmmaker_lens.md) |
| Cosmetics / Customize | [`cosmetics-overview.md`](cosmetics/cosmetics-overview.md), [`customize-feature.md`](features/customize-feature.md) |
| The in-demo editor: the native UI (workspaces, layouts, `mirv_filmmaker layout`) | [`native-ui.md`](ui/native-ui.md) |
| SOURCE:MVM settings tab, languages, rebindable shortcuts (`mirv_filmmaker language`, `mirv_filmmaker keybind`) | [`localization.md`](panorama/localization.md) |
| Panorama architecture and mockup-first workflow | [`panorama_ui_guide.md`](panorama/panorama_ui_guide.md), [`mockup-first-workflow.md`](panorama/mockup-first-workflow.md), [`panorama-player-preview-summary.md`](panorama/panorama-player-preview-summary.md) |
| Particle FX | [`filmmaker_effects_modifiers.md`](features/filmmaker_effects_modifiers.md), [`../FX/README.md`](../FX/README.md) |
| Environment, volumetrics, surface tests and props | [`environment-scene-editor.md`](features/environment-scene-editor.md) |
| Effects index (night mode, sun, skybox, smoke, world modulation, ragdoll physics) | [`effects/README.md`](effects/README.md) |
| Ground fog (low fog players push aside), fog light shafts, transparents in fog | [`ground-fog.md`](effects/ground-fog.md) |
| Bot takes: record yourself in a private match, bots perform it, kill them, record the demo | [`bot-takes.md`](features/bot-takes.md) |
| Scene editor (Config > Scene): place recorded takes and actors, move them with the gizmo or numbers, set when they start and what they animate, play and save the scene (`mirv_filmmaker sceneeditor`) | [`scene-editor.md`](features/scene-editor.md) |
| Round heat map (where the round's players walked, on the floor) | [`round-heatmap.md`](features/round-heatmap.md) |
| Alternative environment (play a demo on another map, alignment and AUTO ALIGN) | [`alternative-environment.md`](features/alternative-environment.md) |
| World Effects: Little Planet and the vertex-shader warps (`mirv_filmmaker worldwarp`) | [`world-warp.md`](features/world-warp.md) |
| Effect Nodes: mask and effect graph (`mirv_filmmaker nodes`) | [`effect-nodes.md`](features/effect-nodes.md) |
| Decals and media on map surfaces (`mirv_filmmaker decals`) | [`world-decals.md`](features/world-decals.md) |
| Event FX: CS2 explosions, fire, blood and sparks on kills, grenades, the bomb and markers, at the event or placed in the map (`mirv_filmmaker eventfx`) | [`event-fx.md`](features/event-fx.md) |
| Scene object rigs: attachments, pose keys and camera objects | [`scene-object-rigs.md`](features/scene-object-rigs.md) |
| Runtime map lighting, smoke, VFX and shadows | [`whole-map-relighting.md`](effects/whole-map-relighting.md) |
| Lighting frame timings, speed changes and their A/B switches | [`whole-map-relighting-performance.md`](effects/whole-map-relighting-performance.md) |
| GPU cost of the hook's own render passes (`mirv_filmmaker gpuprofile`) | [`gpu-pass-profile.md`](effects/gpu-pass-profile.md) |
| Interior lighting camera validation, map sweep and authored-light audit | [`interior-lighting-testing.md`](effects/interior-lighting-testing.md) |
| Map lights, collision and shadow casters (native extraction on map load) | [`map-data-extraction.md`](effects/map-data-extraction.md) |
| Deadlock port | [`deadlock/README.md`](deadlock/README.md) |
| Deadlock deferred audit backlog | [`deadlock/audit-backlog.md`](deadlock/audit-backlog.md) |

## Document classes

Every document lives in exactly one of these folders. Nothing but this index sits loose in `Docs/`.

**Maintained feature contracts**

- `Docs/setup/`: new-machine setup, GitHub workflow, CI, release publishing, and audit tracking.
- `Docs/features/`: the filmmaker features, including the demo browser, play menu, movie controls,
  camera editor, config panel, camera shake, effects modifiers, window resize, customize, and
  [Method Acting](features/filmmaker_method_acting.md).
- `Docs/cosmetics/`: skin, model and glove behavior, and the legacy weapon-skin index.
- `Docs/panorama/`: Panorama UI architecture, mockup-first workflow, and in-game preview scenes.
- `Docs/follow-camera/`: the Follow/Attach camera subsystem.
- `Docs/effects/`: ragdolls, world/atmosphere effects, map lighting, and map data extraction.
- `Docs/deadlock/`: the Deadlock port, with resolved signatures and offsets, the UI style contract,
  and how the Panorama reference is extracted.

**Rules and operations**

- [Repository guidance](../CLAUDE.md) and [build instructions](../BUILDING.md) own setup and runtime diagnosis.
- [How we finish work](setup/finishing-work.md) covers tracking issues, labels, commits, branch pushes and PRs.
- [GitHub workflow and contribution policy](setup/git-workflow.md) covers branches, PRs, AI-assisted contributions, required checks, releases and issues.
- [Continuous integration](setup/ci.md) covers which CI jobs a change runs, the native build caches and `ci-gate`.
- [Publishing releases](setup/publishing-releases.md) covers builds, the direct executable scan and public assets.
- [Repository audit roadmap](setup/audit-roadmap.md) tracks multi-batch bug, performance, launcher and UI improvements across sessions.
- [Performance audit report](setup/performance-audit-report.md) records the 22-batch zero-trade-off performance optimization pass, live before/after benchmarks across all 10 metrics, and the segregated trade-off decision queue.
- [Preventative performance optimization standards](setup/performance-optimization-standards.md) defines the enforceable engineering rules and PR performance checklist for SOURCE:MVM.
- [Automation hygiene](../Automation/docs/AUTOMATION_HYGIENE.md) covers generated output and retained evidence.
- [Relighting regression fixtures](../Automation/fixtures/relight-regressions/README.md) describe saved visual checks.

**Reference, not contracts**

- `Docs/porting/`: notes on external mods and assets ported in (MW2019 FX mapping, Povarehok).
  Read alongside `../FX/README.md`, which owns the current build pipeline.
- `Docs/archive/`: research kept as evidence. It is not current implementation guidance.
- `Docs/notes_cs2/`, `Docs/notes_source/`, `Docs/notes_goldsrc/`, `Docs/notes_goldsrc_SteamLegacy/`:
  inherited upstream HLAE/advancedfx engine notes.
Chat transcripts, private machine paths, generated output and session handoff files do not belong
in the documentation tree. Fold durable conclusions into the matching feature document.

## Validation

Run:

```batch
node --test Automation/tests/documentation-integrity-tests.mjs
```

The check scans every tracked Markdown file, validates repository-relative links, rejects private
machine and agent-memory references in maintained docs, and prevents generated build output from
being tracked in project-owned paths.
