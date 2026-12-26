# CS2 native UI mockup

A browser copy of the CS2 native UI (Dear ImGui), for reviewing layouts and logic without launching the
game. It compiles the same engine-free C++ the game runs (`AfxHookSource2/Filmmaker/Ui/`, never `Ui/Host/`)
to WebAssembly with Emscripten and draws it with WebGL2. Only the two ends differ: the stand-ins in
`standins/` fill the read model instead of the CS2 host, and `mockup-host.cpp` and `mockup-render.cpp`
play the part of the D3D11 host. Layout, paint, widgets and which control gets a click come from the
game's code, so the mockup cannot drift from the game. See [native-ui.md](../Docs/ui/native-ui.md) for
the architecture.

## Running it

```bash
node Automation/ui/preview.mjs native --open
```

or double-click `native-mockup.bat`. The first start builds the WebAssembly (about 15 s). Saving a UI
source file or a stand-in rebuilds it (only the changed files compile); reload the page to see it.
The page is at <http://127.0.0.1:8826/>.

It needs Node.js and [Emscripten](https://emscripten.org/docs/getting_started/downloads.html): the build
looks for emsdk in `SOURCEMVM_EMSDK`, then `EMSDK`, then `%USERPROFILE%\emsdk`. To build without the
server, run `node UiMockupNative/build-mockup.mjs` (`--force` rebuilds everything). The output, a
complete site, is `build/ui-mockup-native/`.

The side drawer (collapsible, not part of the product UI) sets the viewport (fit to the window, or
1920x1080, 2560x1369 and 1280x720 scaled down to fit), the layout (Studio or Viewfinder), the workspace
and section, the language, the UI size and reduced motion, and runs console lines. Its action log lists
every console line a control queued, with unhandled lines in red: a control whose line no stand-in
takes is either missing a stand-in or sending a line the game would not know.

## Capturing

```bash
node UiMockupNative/capture.mjs                 # Studio and Viewfinder, camera.path, 1920x1080 and 2560x1369
node UiMockupNative/capture.mjs --layout studio --section config.camera --size 1920x1080 --language german
node UiMockupNative/capture.mjs --run "mirv_filmmaker camtl select 1" --frames 60
node UiMockupNative/capture.mjs --section config.effects --value config.effects.card=2 --tag warp
node UiMockupNative/capture.mjs --section camera.path --flag camera.path.dolly=1 --list-flags
```

Headless Chrome (or Edge) is driven over the DevTools protocol with no npm packages, at the real
viewport size. Each shot is read from the canvas itself (`toDataURL`), so it shows the UI and nothing
of the page around it. PNGs go to
`build/ui-mockup-native/captures/` as `<layout>-<section>-<WxH>[-<language>][-<tag>].png`, and the
lines no stand-in took are printed. `--build` builds first.

`--flag id=1` opens a group and `--value id=n` sets a panel value, such as the selected card
(`config.<section>.card`), before the shot. Both repeat. `--list-flags` prints the ids each section
drew, so you can find the one to set.

## What is real and what stands in

| Part | In the mockup |
| --- | --- |
| Layouts, panels, widgets, text, timeline, sections | The game's code, unchanged |
| Fonts | CS2's own, chosen as the game does (Stratum2 if the install has it loose, or else Noto Sans), read from the CS2 install at build time (`SOURCEMVM_CS2_DIR`, or Steam's library list) and packed into the ignored build output |
| Localization | The game's `lang/*.json` tables, loaded by the language picker. English is the source text |
| The game picture | A local capture of Mirage (`UiMockupNative/assets/backdrop.jpg`, or `UiMockup/assets/backdrop.jpg`), copied into the ignored build output; a drawn street stands in without it. Game pixels are never committed |
| The panels' blurred game | A GPU gaussian of that picture as the viewer shows it, sized like CSS `backdrop-filter: blur(28px)` at 1080p |
| The player model on animation cards | Only CS2 can draw it: `standins/ModelStageStandin.cpp` draws a plain standing person where it goes, and the loop line still moves |
| The demo and the camera path | `standins/DemoStandin.cpp` and `PathStandin.cpp`: the boards' data, and every console line the controls queue (camtl, marker, camtracks, demo transport) answered the way the game answers it |
| Other surfaces | The other files in `standins/`, each with an `Init*` and a `Simulate*` (see `Standins.h`) |

## What it cannot show

- Real blur of game frames: the blur is of one still picture, and moving pictures can look different.
- Game-world scaling: the viewer scales a still image, not the engine viewport, so aspect changes,
  true view and the game's own HUD placement need live captures.
- Renderer behaviour: D3D11 state, texture filtering, colour and the sizes of real text on a real
  monitor come from the game build. WebGL antialiasing and font hinting differ slightly.
- Real console results: a simulated line changes the stand-in only. The game's feature may refuse it.
