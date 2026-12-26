# CS2 native UI

CS2's filmmaker UI is drawn natively with Dear ImGui, not with Panorama. It has two layouts over one
set of panels:

- **Studio** (the default) frames the game picture in a viewer between docked columns: a top bar, a
  72 px rail, an outliner, an inspector and a full-width timeline. Its panels sit on a softly blurred
  copy of the game picture. The frame around the viewer carries the line map: faint contour lines
  over a fine grid whose cells light up and fade, washed in the workspace accent (`UiLinemap.h`).
- **Viewfinder** keeps the game picture full screen and floats glass cards over it: a status card, a
  command bar, a dock, an inspector card with a list flyout, and a slim round timeline. Cards can be
  dragged, and their places are saved. A drag keeps the whole card on screen. Double-click a card's
  grip to put it back.

Both layouts can be resized. In Studio, drag the inspector's left edge or the outliner's right edge
to make that column wider or narrower, and drag the timeline's top edge to make it taller or shorter.
The game picture shrinks and stays centred between the columns. In Viewfinder, drag the inspector
card's left edge or the list flyout's edge. Double-click an edge to go back to the default size. The
sizes are saved with the other UI settings (`studio.inspW`, `studio.listW`, `studio.timelineH`,
`vf.inspW`, `vf.listW`).

`mirv_filmmaker layout studio|viewfinder|toggle` switches them, and so do the top bar and the command
bar. A switch changes only where things are drawn. Every value, picked tab, open group and selection
stays.

Both timelines mark the demo's kills from the demo scan. A filled green dot is a kill by the watched
player, a red cross on a dark disc is the watched player's death, and a hollow ring is any other kill.
A dot in the middle means a headshot. Studio shows them in the round's kill lane, and its whole-demo
overview under the lanes ticks the watched player's kills in green and deaths in red. Viewfinder shows
them on its slim strip. Hovering a mark names the killer, the victim and the weapon.

Both transports carry the speed dial (`Ui/UiTimelineDial.cpp`). Its track runs from 0.05x to 20x on
a log scale, with 1x in the middle. Drag it to scrub the speed, click to jump to the zone under the
pointer (0.1x, 0.25x, 1x, 4x, 10x), or scroll to step through presets. While the demo plays, its ribs
turn at a rate that follows the playback speed, and they stop when it pauses. The readout in the
middle uses tabular figures on a pill that keeps one size. The dial sends `mirv_filmmaker timescale`.

**Exit** closes the editor and leaves CS2's own demo bar. The bar's **Open editor** button
(`Panorama/DemoBarButtonsJs.h`) runs `mirv_filmmaker ui open` to bring the editor back.

Deadlock keeps its Panorama UI. Counter-Strike: Source has its own ImGui workspaces in
`AfxHookSource/Filmmaker/Ui/`.

## Folders

| Path | What | Engine-free |
| --- | --- | --- |
| `AfxHookSource2/Filmmaker/Ui/` | theme, fonts, drawing, widgets, text, model, actions, sections, shell | yes |
| `AfxHookSource2/Filmmaker/Ui/Model/` | one read-model header per surface | yes |
| `AfxHookSource2/Filmmaker/Ui/Sections/` | one file per section, plus the registry `UiSections.cpp` | yes |
| `AfxHookSource2/Filmmaker/Ui/Huds/` | one file per HUD, plus the registry `UiHuds.cpp` | yes |
| `AfxHookSource2/Filmmaker/Ui/Host/` | the CS2 host: model fill, input, the D3D11 renderer, settings | no |
| `UiMockupNative/` | the browser mockup: the same engine-free code compiled to WebAssembly | n/a |

Engine-free code includes only the standard library, ImGui and other engine-free UI headers. It never
includes a feature module, an engine header or Windows headers, because the mockup compiles it too.

## How a panel works

The UI reads one struct and writes through one queue.

1. **Model** (`UiModel.h`). The host fills `Ui::Model` on the main thread once a frame, before the
   shell draws. Each surface has its own header in `Model/` and its own fill function in
   `Host/Model<Surface>.cpp` (declared in `Host/UiModelFill.h`). The mockup fills the same struct from
   stand-ins in `UiMockupNative/standins/`.
2. **Actions** (`UiActions.h`). A control never calls a feature. It queues the console line the
   feature already answers to, for example `mirv_filmmaker camtl select 3`. The host runs the queue on
   the main thread after the frame. So every control is also a scriptable command, automation keeps
   working, and the mockup simulates exactly what the game receives.
3. **Sections** (`UiSection.h`). A section is one thing a workspace edits (Camera › Path, Config ›
   Look). It provides a rail item, an optional list, an inspector head, the inspector rows, a status
   line and shortcuts. Both layouts draw the same sections and differ only in where each part goes.
   A section never asks which layout it is in.
4. **Shell** (`UiShell.h`). The shell lays the sections out in Studio or Viewfinder, draws the bars,
   the timeline and the transport, and tells the host where the game picture goes.
5. **HUDs** (`UiHud.h`). A HUD draws over the game picture on its own, whether or not the editor is
   open: the camera marker, the movie director HUD, the true-aim crosshair, the FX debug squares.
   HUDs sit under the editor's panels, read `Model::hud` and write through Actions like sections. A
   display-only HUD never takes the pointer; an interactive one opens its own window over the game.

`Sections/PathSection.cpp` is the reference section. Copy its structure for a new one.

CS2's main menu, the onboarding guide and the easter eggs stay in Panorama. The native UI replaces
the filmmaker UI inside a demo.

## Rules for sections

- Design a section from the task it serves, not from the layout of the surface it replaces. Keep every
  command the old surface could send, and send the same command for each. Read the old script's
  handlers to find the commands and the order they run in. A feature with no command yet gets a
  `mirv_filmmaker` subcommand in the feature's own command file.
- Mutually exclusive settings are segmented controls. Toggles are switches.
- A row never appears or disappears because a value changed. A control that does not apply is
  disabled in place, so nothing moves under the pointer.
- Group rows with `Group()`. A primary group is what the section is about. A secondary group is used
  less.
- A section with more groups than fit on a screen lists sub-tabs in `Tabs()`. Both layouts draw them
  at the top of the inspector, and they stay there while the rows scroll. A tab shows only its own
  groups, always open, with a caption over each when it has more than one. A group no tab names is
  not drawn, so add every new group to a tab. Rows outside any group show on every tab. The picked
  tab is saved, and a list search can lead to a tab (`InspectorTab::find`).
- Without tabs, a primary group is always open and a secondary group is a drawer that opens in
  place. Studio and Viewfinder do the same.
  `ui-inspector-tabs-tests.mjs` checks the tab tables against the groups.
- Wrap every piece of copy in `T("English")` or `TF("English {0}", ...)`. The English text is the
  key: `Localization/lang/<id>.json` maps it to each language, and English has no table. Reuse the
  English the old surface used, so its translations carry over. New copy gets an entry in every
  language table. A count with a noun is `TN(n, "{0} key", "{0} keys")`, which picks the
  language's plural form from the table's `"{0} key || {0} keys"` entry. `T("Clear##weather")`
  names one sense of a word used in two senses; the part after `##` is never shown.
- Never truncate UI copy. Widths fit the text. `Ellipsize` is only for user data, such as file names.
- A changing number never moves anything. Draw it in a role with tabular figures (`Num`, `NumSmall`,
  or `Clock` for a running clock), or with `TabularText` in another role. Size its slot from the widest
  value it can show (the demo's last tick, the slider's range, every round or player a picker can
  name), never from the value shown now, and right-align numbers in their slot. `SliderRow` does this
  for its value column.
- Sizes are 1080p pixels passed through `S()`. Colours, radii and metrics come from `UiTheme.h`:
  `Ink::` for text, `Tone::` for colours that mean something (teams, the environment teal),
  `Edge::` for a Config card's edge, `Wash()` for white at an alpha. Don't hardcode a colour in a
  section.
- UI-only state (open groups, pages, values that only feed a later command) lives in
  `PanelCtx::Flag` and `PanelCtx::Value`, which the shell saves.

## Sliders

Every slider is the shared `Slider`, so they all behave alike:

- A drag moves the value from where it is, wherever on the track it is pressed. Shift makes it five times
  finer, and can go down or up in the middle of a drag.
- A click on the track, let go without moving, sets the value there. A click on the knob does nothing.
- Double-click or Ctrl+click the number of a `SliderRow` to type it. Enter or a click elsewhere applies it,
  Esc leaves it. The number is held to the slider's range, and a comma works as the decimal point.

The typed number is the row's own value, so a row that shows percent takes a value of 0 to 100, not 0 to 1.
After `SliderRow`, ImGui's last item is the slider: a caller that commits at the end of a drag must also
commit a change that comes while the slider is not held (a click or a typed number).

## Esc

Esc goes back one layer a press: the blackout, then a field being typed in, an open popup, the section's tool
(placing, dragging), the search text, a playing camera path, the Render workspace (back to the workspace
before it), and last the editor. The blackout hides the UI, so `MovieMode::OnKey` takes that press; the rest is
`Shell::Keys`. A running render keeps its workspace: Cancel is the way out.

## Threads

| Work | Thread | Where |
| --- | --- | --- |
| Model fill, `Shell::Frame`, running queued actions | main | `Filmmaker::RunMainThreadFrame` |
| Draw-data snapshot hand-over | main to render | the host's double buffer |
| Backdrop blur, ImGui draw | render | `Before_Present` |

Input arrives on the window thread and is queued for the main thread's next frame. While the UI has
the pointer, CS2 does not get mouse look or clicks.

## When it may show

Nothing of the UI or its HUDs is drawn over the main menu or a loading screen. `WorldReady.h` decides, from
two things the game says itself: its console line `ChangeGameUIState`, and the Panorama events of the loading
screen. The engine reports "in game" up to three seconds before the loading screen is gone, so the second one
is what counts. Each has a time limit, so a game update that drops one shows the UI late, never not at all.
`mirv_filmmaker health` prints the answer as `world on screen`.

While CS2's pause menu (Esc) is open, the UI and every HUD are hidden and the game picture takes the
full window. They come back as they were when the menu closes.

## Rendering

The host renders ImGui draw lists with its own D3D11 pipeline and restores the game's state afterwards.
The font atlas is a single-channel texture. Texture id `kTexBackdrop` is the blurred copy of the game
picture: Studio samples the viewer area and Viewfinder samples the full screen. Panels draw it under
their translucent fill (`FrostedPanel`). A snapshot can also ask for a part of the frame to be kept as a
picture before the UI is drawn (`DrawSnapshot::Shot`). The
[player model card](../panorama/panorama-player-preview-summary.md#the-player-model-card) and the clip rows
show the game's own player model that way.

Fonts are the game's own files, read from the CS2 install at runtime. Nothing is shipped. The text face is
Stratum2 where the install has it as loose files, and Noto Sans, which every current install has, where it
does not. Glyphs for new text are added to the atlas on demand.

Icons are Lucide outlines, the same set the Panorama menus use. `Automation/ui/gen-lucide-icons.mjs`
flattens each glyph into lines and circles in `Ui/UiIconsLucide.inc`, and `DrawIcon` strokes them
with ImGui, so no icon texture ships. Lucide's license sits beside the table in `Ui/LUCIDE-LICENSE`.
To add an icon, add its `Icon` value and map it to a Lucide name in the generator, then rerun it.

The line map is baked once per atlas build into a custom rect of the font atlas, so both renderers
draw it without a texture or shader of their own.

## The mockup

`UiMockupNative/` compiles the engine-free code with Emscripten and renders it with WebGL. Use it to
review layout and logic before building the game. Fonts, blur and game-world scaling still need live
captures.
