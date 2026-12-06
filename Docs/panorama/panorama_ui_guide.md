# Panorama UI architecture guide (CS2 filmmaker)

How SOURCE:MVM's native CS2 Panorama UI works (`AfxHookSource2/Filmmaker/Panorama/`). Offline/demo filmmaking only, not for live gameplay.

## As implemented in this repo

- **`PanoramaBridge.cpp`**: engine wrapper (`CUIEngine::RunScript`, attribute get/set, context-panel pinning). Engine access is resolved by byte-pattern scanning in `DeathMsg.cpp` (`getPanoramaAddrs*`), the single fragile layer a CS2 update can break.
- **One panel per file pair**: each UI surface is a C++ bridge (`*Hud.cpp` / `FilmmakerMenu.cpp`) plus its embedded Panorama JS in adjacent `*Js.h` headers (`FilmmakerGuiJs.h`, `DemoOrganizerJs.h`, `PlayMenuJs.h`, `WorkspaceHeaderJs.h`, `WorkspaceShellJs.h`, `MovieHudJs.h`, `MarkerHudJs.h`, `CameraTimelineJs.h`, `CameraEditorJs.h` + `CameraEditor*Js.h`, `ConfigHudJs.h` + `ConfigHud*Js.h`, `GraphEditorJs.h`, `DemoBarButtonsJs.h`, `AimCrosshairJs.h`, `WhatsNewJs.h`, `OnboardingJs.h`). The bridge builds the panel once, pushes a state JSON attribute, and reads a command attribute back (`mirv_filmmaker ...` console commands or attribute writes).
- **`PanoramaFindPanel.{h,cpp}`**: shared `Filmmaker::FindChildById` bounded recursive panel lookup. New bridges include this header instead of redefining it.
- **Threading rule**: all Panorama work runs on the game's main thread via `Filmmaker::RunMainThreadFrame`. Calling `RunScript` from the render thread crashes V8 (`v8::Context::Exit() - Cannot exit non-entered context`).
- **Host constraints**:
  - No mouse-move event in HUD JS (build dragging from `Slider` panels).
  - Never set `style = ''` (clear colors with `rgba(0,0,0,0)`).
  - Native `DropDown` popups are unreliable in this host; use visible option strips or cycling buttons.
  - MSVC's ~16 KB string-literal cap requires `)FMJS" R"FMJS(` splits in `*Js.h` headers.
  - Console/netcon `ui_eval` truncates at 256 bytes; drive the UI through short registered `$.*` helpers or `mirv_filmmaker livejs load`.

## Shared workspace contract

- Config, Camera Editor and Render share the chrome, header chips and timeline dock builders; workspace accents must not create separate implementations of those controls. The dock is bottom-anchored; its design heights (ribbon included) are 126 for the native bar and 476 for the TIMELINE dock ([camera-editor-feature.md](../features/camera-editor-feature.md)).
- Workspace tabs are text on a rule, not filled pill buttons. Action rows use named, bordered groups; selections and supported options stay visible rather than hiding behind dead dropdowns.
- Config and Camera Editor inspectors use a rail and one selected pane. Scroll vertically within the pane; never scroll the whole workspace sideways or move pinned headers and footers.
- The rail is 180px wide with 52px rows whose title and summary wrap (`UI.rail` in `PanoramaUiMetricsJs.h`). A card is one page with group headings (`card.__group`); sub-tabs stay only where a page would not fit the pane. Every control is one row in the same box (label 130, control, value 66). Booleans are square switches in that row, never chips.
- Nothing truncates. A segment or option grid whose captions do not fit beside the label drops under it at full width; buttons size to their caption; labels wrap. Fit beats column alignment.
- A single colour field is a full-width bar of that colour and nothing over it, so the colour stays readable; a palette's custom chip is wider and carries the diagonal custom mark, which tells it apart from the preset chips. Icons come from one outline set (Lucide, compiled into the FX pack as `panorama/images/sourcemvm/ol_*`), never drawn from panels.
- Mouse-wheel input scrolls only. Value drags are relative to the value at press, never jump to the click, and retain their finer Shift gain. Every control exposes its tooltip over the control.
- Card actions, Reset and master switches remain available in the pane header (order: action -> Reset -> switch -> chevron). Selecting a rail item does not reset or recreate its controls; hydration continues for hidden cards.
- Edit the embedded source headers and verify through the [mockup-first workflow](mockup-first-workflow.md). Exported design handoffs are not runtime inputs or a second source of truth.

## Per-frame script caching (`RunScriptCached`)

Every open panel is pumped once per main-thread frame: C++ writes state onto the root panel as an attribute, then calls `render()` through `RunScript`.

**`CUIEngine::RunScript` caches a compiled script against its origin file, and consults that cache only when the origin line is 0.** `PanoramaBridge::RunScript` bumps the line on every call because its source varies, which forces a full V8 recompile every frame if used for constant frame-loop calls.

A script whose text is a compile-time constant must go through `RunScriptCached(source, originFile)`, which passes line 0 and a per-call-site origin:

- The origin must be unique per script text (`"mvm/camtl.render"`, `"mvm/cameditor.render"`, ...). Line 0 with a shared origin collides in Panorama's cache and silently runs the wrong script.
- The source passed under an origin must never vary. Pass a different string under the same origin and Panorama keeps running the first one forever.

Generated scripts (state pushes, `eval`, built fragments) keep using plain `RunScript`. `mvm_debug perf on` arms `PanoramaPerfProbe.h` (`mvm_debug perf` prints the last window; `mvm_debug start` logs `perf.ui`).

## Workspace chrome: the column wash and animated wordmark

Both live in the shared `WorkspaceShellJs.h`, spliced into the Camera Editor and CONFIG scripts, so the three workspaces cannot drift apart.

- **Column wash**: every inspector column carries CS2's GO-button line map (`file://{resources}/videos/linemap.webm`) at 2% opacity over `rgba(15,17,20,1)`, tinted with the workspace accent through `washColor` (grey for Render, gold for Camera Editor, blue for CONFIG via `mvmColumnWash(inspector, S.accent, UI.col.pad)`). The wash is a separate first child (not a property of the column) so `washColor` does not tint controls, and `sync()` places it at `(-padding, -padding)` sized to the measured column.
- **Wordmark**: the letterbox title (`CONFIG / SYSTEM`, `CAMERA / EDITOR`, `RENDER / OUTPUT`) loops through In (1.25 s exponential ease-out with speed-derived horizontal Gaussian blur, trailing echoes `decorTrails`, decoded code line, accent rule), Hold (6.5 s breathing `textShadow`), and Out (0.42 s ease-in whip).
  - Animated labels are padded (`wmRoom`) with matching negative margins so Panorama does not clip blur/glow.
  - Only paint properties animate, so nothing outside the decor reflows.
  - The loop checks `IsValid()` before touching panels and catches throws so mid-loop teardown ends cleanly.
  - `$.CamEditor.wordmark(t)` / `$.ConfigHud.wordmark(t)` replay or freeze the loop at time `t` for captures (`UiMockup/capture-mock.mjs`).

## 3D preview panels on a paused demo

`MapPlayerPreviewPanel` and `MapItemPreviewPanel` (used in `CameraEditorCustomizePreviewJs.h` with `SetItemItemId` and `StartWeaponLookat`) spawn real client entities driven by the game clock. On a paused demo, panel attributes alone leave a black box, a frozen character, or a missing character body.

Three engine-side gates open paused previews (`PreviewRenderProbe`, `PreviewAnimTick`, and `PreviewRenderFlag`). Before adding any 3D preview panel that runs under a paused demo, read [customize-feature.md § Paused preview](../features/customize-feature.md#paused-preview) and [panorama-player-preview-summary.md](panorama-player-preview-summary.md).
