# Main menu and Panorama UI mockup

A browser preview of the Source MVM UI that Panorama still draws: the main-menu Demos tab, the
Workshop maps grid, the Video-settings resolution dialog, the demo bar buttons, the easter eggs and
the onboarding clapperboard. The in-demo editor (Config, Camera Editor, timelines, graph, render,
Customize) is the native Dear ImGui UI, and it is reviewed in [UiMockupNative](../UiMockupNative/README.md),
not here.

The surfaces run the scripts extracted from `AfxHookSource2/Filmmaker/Panorama/` against the
Panorama shim. The menu surfaces keep the shared extracted scripts. `shim/native-menu.js` rebuilds the
engine-owned menu shell and loads local native XML layouts, and its scoped adapter CSS comes from the
native style references. This boundary is deliberate. It makes menu interaction reviewable without
claiming one-to-one engine parity.

The preview launcher refreshes shared source edits on save. UI fixes that belong in both the browser
and the game go in the shared `*Js.h` headers; adapter CSS changes affect the browser preview only.
See the [mockup-first workflow](../Docs/panorama/mockup-first-workflow.md) for getting a reviewed
change into the game.

## Running it

Double-click `cs2-mockup.bat`, or run:

```bash
node UiMockup/fetch-assets.mjs      # CS2 icons/backgrounds out of pak01 (once)
node Automation/ui/preview.mjs cs2 --open
```

The Node server watches the shared source, extracts it, and refreshes command bindings automatically.
Pending generated-JS drafts are preserved. If using a different static server, run `extract-ui.mjs`
and `derive-bindings.mjs` yourself after source edits.

```bash
node UiMockup/build-check.mjs onboarding demobar
```

Runs a surface against a throwaway Panorama stub and renders it, so a ReferenceError shows up in
the terminal instead of as a half-built panel. A syntax check cannot catch that, because the file
parses fine.

Then open <http://localhost:8823>. It must be served over HTTP, because the surfaces are `fetch`ed.
Opening `index.html` from disk will not work.

## What is in it

| Surface | What it covers |
|---|---|
| Demos Tab (`filmmakergui`) | Main-menu demo library and organizer, scoreboard, player selection, hide and clear confirmations |
| Workshop Maps (`workshop`) | Native map grid with the shared Workshop filters, keyword editor and the GO mode popup |
| Custom Resolution (`videoresolution`) | The control injected into CS2 Video settings |
| Demo Bar Buttons (`demobar`) | The controls Source MVM docks onto CS2's own demo bar |
| Easter Eggs (`eastereggs`) | Gen X hints, E-girl sparkles, Sony Vegas intervention, the paperclip |
| Onboarding (`onboarding`) | Clappy the clapperboard and his first-launch tour |

The **Context** rows at the top of the sidebar swap the stage between the in-game surfaces and the
menu-context ones, which are a different Panorama context in game.

## Using it

- Controls are live: clicking a control issues the same console command the game would, the router
  writes it into the fake state, and the next frame renders the result.
- Fit, 100% and 200%: 100% is a true 1:1 scale against a 1920x1080 game. Use it for a like-for-like
  comparison with a screenshot from the game.
- The Dev panel shows `$.Msg` output, every console command the UI issued, and a "Gaps" tab that
  lists anything the shim did not map.
- Add `?lang=<id>` to the address (`?lang=german`, `?lang=schinese`) to see the panels in a
  [language table](../Docs/panorama/localization.md). The id is CS2's name for the language.

## How it fits together

```
AfxHookSource2/Filmmaker/Panorama/*Js.h
        |  extract-ui.mjs        (raw-string bodies + #include splicing, exactly as C++ concatenates them)
        v
generated/<surface>.js  ---- run unmodified ---->  shim/panorama.js   (Panorama -> DOM)
                                                   shim/state.js      (the per-frame state feed)
                                                   shim/commands.js   (console command -> state)
                                                   generated/bindings.json
```

`derive-bindings.mjs` reads the widget declarations out of the extracted code. A rename in the UI
source shows up as a dropped binding in that script's report instead of a mockup that silently lies.

## Fidelity notes

- Layout is emulated on two rules: a panel with no `flowChildren` stacks its children at its origin
  and sizes to the largest (CSS grid, one cell), and a flowing panel never shrinks its children
  (flex with `flex-shrink: 0`).
- Fonts are the real Stratum2 faces; icons, the dotted panel background and the fade masks are the
  real CS2 assets pulled from `pak01_dir.vpk`.
- The native CS2 demo playback bar is rebuilt from the decompiled
  `reference/cs2 refs/layout/hud/huddemocontroller.xml` and its stylesheet, because the demo bar
  buttons dock into it by panel id and would otherwise render nothing.
- The game render behind the UI follows the published `previewrect`. Drop a `backdrop.jpg` next to
  `index.html` for a real capture; without one it is a gradient.

## Changing the UI here and carrying it into the mod

The generated JS is the game's UI code, pulled out of the headers with a marker on every C++ literal
it came from. To edit the script, open `generated/<surface>.js` in any editor and change it. The
page polls that file and reloads the surface within about 1.5 s of a save. When it is right:

```
node UiMockup/apply-ui.mjs onboarding     # or no argument for every surface
```

That writes each edited literal back into the header it came from and changes nothing else. Every
byte of C++ around the literals is preserved, and so are each header's own line endings.
`--dry-run` reports what would change. `--check` exits non-zero if generated/ and the headers
disagree.

Then run the fast hook-only rebuild and install from CLAUDE.md, and relaunch CS2. Applying a draft
changes the source, not the DLL already loaded in the game.

To edit in devtools, tweak a panel in the Elements panel, then open **Dev > Edits**. It lists every
panel you touched, the Panorama line that produces the same result, and a `rg` that finds the panel
in `AfxHookSource2/Filmmaker/Panorama`. `window.MvmCompare.styleDiff()` returns the same thing as data.

## Checking it against the real game

Screenshots come from `node UiMockup/capture-mock.mjs`, which renders every view at a true 1920x1080
through headless Chrome into `Automation/output/ui-compare/mock/`. Game-side captures go beside it in
`.../game/` via `Automation/capture/capture-game-window.ps1`.

`node UiMockup/verify-flow.mjs` drives the mockup headless the way a person would and asserts what
the game shows. It covers the menu flows: selecting a demo, picking a player, delete and clear
confirmations, the Workshop hide control and the GO mode popup.

### Not reproducible here

- The world's content. `assets/backdrop.jpg` is one still, so the picture never moves with the camera.
- The native bar's round number. CS2 feeds its own bar from the demo's interval list, which never
  reaches the Panorama state feed.

## Regenerating

`generated/` and `assets/` are derived and git-ignored. Re-run the three scripts after changing any
Panorama source. `fetch-assets.mjs` needs the Source2Viewer CLI (a `ValveResourceFormat` checkout
next to this repository) and a CS2 install found through Steam; override the paths with the
`SOURCEMVM_VRF_CLI` and `CS2_PAK` environment variables.

## Native CS2 menu surfaces

The menu review covers Workshop Maps (`surface=workshop`) and Downloaded demos
(`surface=filmmakergui`). The shell is rebuilt in `shim/native-menu.js`. `prepare-menu.mjs` prepares
the native XML bundle from `reference/cs2 refs/layout`, and the adapter uses manually scoped CSS
from `reference/cs2 refs/styles`. `WorkshopFilterJs.h`, `WorkshopKeywordEditorJs.h`, and
`FilmmakerGuiJs.h` remain extracted and executed unmodified. The browser therefore runs the same
filtering, keyword editing, demo selection, player selection, and organizer code paths as the
game-facing scripts.
The Workshop manifest uses `sourceDir: ../PlayMenu` and combines the three PlayMenu headers;
`node UiMockup/apply-ui.mjs workshop` round-trips edits back to those headers with their original
line endings.

Set up or refresh the local assets and extracted bundle with:

```powershell
node UiMockup/fetch-assets.mjs
node UiMockup/extract-ui.mjs
node Automation/ui/preview.mjs cs2 --port 8833 --open
```

This review uses the temporary server override `8833`; the documented default remains `8823`
(`node Automation/ui/preview.mjs cs2 --port 8823 --open`). For a browser comparison at a native
menu viewport, use `bare=1`, disable source watching with `watch=0`, and choose `1440`, `1728`, or
`1920` design width. `zoom=fit` shows the complete stage; use matching capture dimensions for
one-to-one screenshots:

```text
http://127.0.0.1:8833/index.html?bare=1&watch=0&surface=workshop&aspect=1440&zoom=fit
http://127.0.0.1:8833/index.html?bare=1&watch=0&surface=filmmakergui&aspect=1920&zoom=fit
```

For automated captures, keep the browser and game dimensions identical, for example
`node UiMockup/capture-mock.mjs --width 1440 --height 1080 workshop_menu downloaded_menu`.

The Workshop surface supports sorting, the hide-training option, editable keywords, map selection,
and the native mode popup from GO. Downloaded supports demo and player selection, folder grouping,
rename, watch activity, and the hide/clear confirmation dialogs. The backend command shim simulates
sorting, `ws hide`, keyword edits, demo/player selection, folder creation/collapse/rename/delete and
assignment, rename, watch, hide/clear confirmations, and mode-popup choices. Rescan/refresh,
playback, and external Steam/browser links report their status only; no disk, Steam, or playback
operation is performed. `Reset menu fixtures` in the sidebar (or `window.MvmNativeMenu.reset()`)
restores the loaded fixture.

### Fixtures and native captures

Keep CS2 open with the native main-menu context and UI on screen. From a netcon client, load
`Automation/livejs/dump-menu-fixture.js` into that menu context; the script only reads panel
attributes and emits chunked JSON. Save the netcon response, then import it:

```powershell
powershell.exe -File Automation\netcon\cs2-netcon.ps1 `
  -CommandBatch 'context menu;;mirv_filmmaker livejs load "<repo>\Automation\livejs\dump-menu-fixture.js"' `
  -LogPath 'C:\temp\menu-capture.log'
node UiMockup/import-menu-fixture.mjs 'C:\temp\menu-capture.log'  # add --no-thumbnails when offline
```

The importer strips install and workshop paths and writes the local generated fixture. Private
generated captures are ignored; `fixtures/menu-default.json` is the committed anonymized sample.
Only the selected Anubis demo carries a complete `perRound` capture for all 10 players. Other
round data is intentionally omitted. Optional cached Steam thumbnails can be materialized with
`UiMockup/cache-menu-thumbnails.ps1`.

For captured menu artwork, pass a JSON crop spec to `Python/tools/import-menu-artwork.py`. It writes
PNG metadata identifying the local source and crop in `assets/menu/`; the spec must use local files
and explicit rectangles. The captured CS2 background and portraits are frozen in the local fixture.

### Comparison status

Exact `Stratum2Condensed` Regular/Medium/Bold (including the 700 binding), `Stratum2`
Regular/Medium/Bold, and Regular/Bold Monodigit faces, plus the shipped CS2 SVG symbols, are
validated against the installed game assets (matching hashes). Browser font antialiasing, the
animated 3D scene, and the frozen background naturally differ; the preview is an interaction and
comparison aid. It does not claim zero drift or full pixel-perfect engine parity.

Current check: `node UiMockup/verify-flow.mjs "menu:" --default-menu` (menu flow).

The hook-only CMake build keeps CS2 open while testing the shared header path. `build.bat` closes the
game and should be avoided for this iteration. Menu backend commands are simulated against the
fixture, so use the live game only for read-only capture and geometry comparison.
