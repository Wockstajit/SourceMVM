# Panorama UI architecture guide (CS2 filmmaker)

How SOURCE:MVM's native CS2 Panorama UI works (`AfxHookSource2/Filmmaker/Panorama/`). Offline/demo filmmaking only, not for live gameplay.

## As implemented in this repo

- **`PanoramaBridge.cpp`**: engine wrapper (`CUIEngine::RunScript`, attribute get/set, context-panel pinning). Engine access is resolved by byte-pattern scanning in `DeathMsg.cpp` (`getPanoramaAddrs*`), the single fragile layer a CS2 update can break.
- **One panel per file pair**: each UI surface is a C++ bridge (`*Hud.cpp` / `FilmmakerMenu.cpp`) plus its embedded Panorama JS in adjacent `*Js.h` headers (`FilmmakerGuiJs.h`, `DemoOrganizerJs.h`, `HeaderLayoutJs.h`, `DemoBarButtonsJs.h`, `WhatsNewJs.h`, `OnboardingJs.h`, and the easter eggs). The bridge builds the panel once, pushes a state JSON attribute, and reads a command attribute back (`mirv_filmmaker ...` console commands or attribute writes). The movie director, marker, aim-crosshair and FX debug HUDs are drawn by the native UI now (`Filmmaker/Ui/Huds/`). Two small registered scripts change CS2's own panels and build none: `Movie/NativeDemoBar.h` reads CS2's demo bar, and `Movie/GameplayHudPatch.h` hides and declutters it and applies the gameplay HUD's view, its scaling, the F8 blackout and the kill feed.
- **`PanoramaFindPanel.{h,cpp}`**: shared `Filmmaker::FindChildById` bounded recursive panel lookup. New bridges include this header instead of redefining it.
- **Threading rule**: all Panorama work runs on the game's main thread via `Filmmaker::RunMainThreadFrame`. Calling `RunScript` from the render thread crashes V8 (`v8::Context::Exit() - Cannot exit non-entered context`).
- **Host constraints**:
  - No mouse-move event in HUD JS (build dragging from `Slider` panels).
  - Never set `style = ''` (clear colors with `rgba(0,0,0,0)`).
  - Native `DropDown` popups are unreliable in this host; use visible option strips or cycling buttons.
  - MSVC's ~16 KB string-literal cap requires `)FMJS" R"FMJS(` splits in `*Js.h` headers.
  - Console/netcon `ui_eval` truncates at 256 bytes; drive the UI through short registered `$.*` helpers or `mirv_filmmaker livejs load`.

## Scope

Panorama now draws only the main menu, onboarding, the easter eggs, the Community header and a few small CS2 panel patches. The in-demo editor (Camera, Config, Render, Timeline, Scene editor) is the native Dear ImGui UI, described in [native-ui.md](../ui/native-ui.md).

- Edit the embedded source headers and verify through the [mockup-first workflow](mockup-first-workflow.md). Exported design handoffs are not runtime inputs or a second source of truth.

## Per-frame script caching (`RunScriptCached`)

Every open panel is pumped once per main-thread frame: C++ writes state onto the root panel as an attribute, then calls `render()` through `RunScript`.

**`CUIEngine::RunScript` caches a compiled script against its origin file, and consults that cache only when the origin line is 0.** `PanoramaBridge::RunScript` bumps the line on every call because its source varies, which forces a full V8 recompile every frame if used for constant frame-loop calls.

A script whose text is a compile-time constant must go through `RunScriptCached(source, originFile)`, which passes line 0 and a per-call-site origin:

- The origin must be unique per script text (`"mvm/onboarding.render"`, ...). Line 0 with a shared origin collides in Panorama's cache and silently runs the wrong script.
- The source passed under an origin must never vary. Pass a different string under the same origin and Panorama keeps running the first one forever.

Generated scripts (state pushes, `eval`, built fragments) keep using plain `RunScript`. `mvm_debug perf on` arms `PanoramaPerfProbe.h` (`mvm_debug perf` prints the last window; `mvm_debug start` logs `perf.ui`).

## 3D preview panels on a paused demo

`MapPlayerPreviewPanel` and `MapItemPreviewPanel` (the paused-preview helpers `PreviewRenderProbe`, `PreviewAnimTick` and `PreviewRenderFlag` serve the native Customize section) spawn real client entities driven by the game clock. On a paused demo, panel attributes alone leave a black box, a frozen character, or a missing character body.

Three engine-side gates open paused previews (`PreviewRenderProbe`, `PreviewAnimTick`, and `PreviewRenderFlag`). Before adding any 3D preview panel that runs under a paused demo, read [customize-feature.md § Paused preview](../features/customize-feature.md#paused-preview) and [panorama-player-preview-summary.md](panorama-player-preview-summary.md).
