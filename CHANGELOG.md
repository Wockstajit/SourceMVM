# Changelog

What changed in each SOURCE:MVM release, newest first. The in-game What's new popup reads this file,
so every release heading keeps the form `## <version> - <date>` (a hotfix is `## 0.3.1 Hotfix 1 - <date>`)
and every change is one `- ` bullet under a `### ` group. Releases older than 0.2.0 are on the
[releases page](https://github.com/Wockstajit/SourceMVM/releases).

## Unreleased

### Crash fixes

- A demo the scoreboard reader cannot follow can no longer use up the PC's memory and freeze or
  crash CS2. Each reader is capped at 2 GB, fewer run at once, and a demo that fails is not read
  again on every launch (thanks @MrEgg1gg for reporting and @koruprod-wq for tracking it down, #235).
- Converted 2014 CS:GO demos no longer crash CS2 when they load. Convert older ones again to get the fix.
- A damaged converted CS:GO demo no longer crashes or freezes CS2. It is checked before it plays, and
  one that is damaged or did not load last time is deleted and converted again from the original.
- The gun climbs during a spray in converted CS:GO demos, as it does in CS2.

### World effects

- Little Planet, Inception, Horizon, Wave and World Fold bend only the world. The camera, your weapon
  and the HUD behave as normal. Little Planet is now a ball you stand on.
- New weather: rain, snow, ash, sand, sandstorm and storm. Snow settles on steps and ledges and
  leaves walls bare. Rain stays out of roofed places.
- Relighting lights smokes properly.

### Timeline

- Right-click the timeline or a track for its menu, fold or hide tracks, and choose what is shown
  from TRACKS.
- Camera shake has its own rows with undo, and undo takes one step at a time across the camera path,
  graph and scene keys.
- The timeline stays where you scroll it while the demo plays.

### Bots

- Bots that follow you act like teammates now. They spread out, look around, take their own routes and
  detours to where you are heading, and shoot at enemies they see.
- Their shots hurt nobody and only you can kill them, unless you turn on Following bots do damage.
  How far they spread sets how far from you they may go.

### Getting around

- Clappy, a new guide, shows you around in a minute. Type `mvm_onboarding` to see the tour again.
- Escape closes the blackout, the easter eggs and the other modes that hide the UI. Opening the editor
  also ends the blackout.
- A private match started from a demo opens in your own view, not in the free camera you left behind.

### Playback

- Death animations and ragdolls keep their real speed when your frame rate is low. Renders are unchanged.
- A gun a dying player holds no longer drops through the floor or into a wall. It is moved clear of the
  map when it leaves the hand, and bounces.

### Rendering

- Fixed depth of field and other effects covering only the top left of the screen when CS2's
  FidelityFX Super Resolution is on (thanks @pEterA1eXander, #237).

### Camera

- New switch to hide your legs in first person: Config, Viewmodel, First-person legs, or
  `mirv_filmmaker legs off`. Third person keeps them. CS2 also drops your own first-person
  shadow while they are hidden (thanks @leetly-dev, #232).

## 0.4.4 - 2026-12-02

### Rendering

- Fixed ReShade effects not showing up in renders when `ReShade.ini` already had a custom
  `AddonPath` (or `.`). ReShade reads `AddonPath` as a single folder rather than a comma-separated
  list, so appending `.\` stopped `mvm_reshade_state.addon64` from loading. The launcher now forces
  `AddonPath=.\` on launch and reinstall and clears stray ReShade proxy DLLs. Hopefully this fixes
  your issue. Sorry bro (@0002000B000A000).

## 0.4.3 - 2026-12-01

### CS2 update

- Updated the kill-feed (death message) and shadow signatures (thanks @SpasaevDonut, #213) for the CS2 1.42.0.1 update, removing
  the signature error popups at launch.

### Rendering

- ReShade effects stay included in renders after updates or ReShade reinstalls. Starting CS2 with
  Use DLSS 5 on now refreshes the bundled ReShade DLL, removes stray ReShade `dxgi.dll` proxies in
  the private folder, keeps the private folder in `AddonPath`, and re-enables the SOURCE:MVM add-on
  if it was disabled in `ReShade.ini`.

### Crash fixes

- Shader compilation no longer crashes CS2 with an out-of-memory abort on 16 GB PCs, caps parallel
  background compiles, waits when commit memory is tight, stops keeping up to 512 MB of raw shader
  bytecode unless debug logging is on, and drains worker threads cleanly when quitting CS2.
- Fixed a crash during shutdown or window/swapchain teardown when `g_pSwapChain` was released.
- Fixed a crash in sky orientation checks when loading or seeking a demo over non-spatial entities.
- Bounds-checked smoke shader bytecode scanning so malformed shaders cannot crash compilation.

### Demo playback

- Fixed the demo bar scrub slider getting stuck when a mouse release was missed, which could stop
  pause/play or seeks from working until the slider was clicked again.

## 0.4.2 - 2026-11-22

### CS2 update

- SOURCE:MVM works with the 20 November CS2 update. Every launch stopped on a "Problem in
  ViewModel.cpp" box that came back each time it was closed.
- Map data loads again after the same update. Inferno stopped with "unknown KV3 node type 27", which
  left surface relighting, shadows and coatings off. Each map's data is read again once on its first
  load, and shadow casters on maps like Train and Italy now get the material each draw uses.

### Crash fixes

- Dynamic lighting no longer crashes CS2 inside the NVIDIA driver a few seconds after it turns on.

### Rendering

- ReShade effects show up in renders. They used to be drawn after the recorder had already taken its
  frame.
- The Render tab shows the real capture size (the game window's size), warns when it is low, and has
  buttons to set it.
- When an FFmpeg render fails, the job names the reason, such as a missing encoder, and stops
  instead of finishing the whole take and reporting only a failure count.
- The launcher can import an existing ReShade setup and open its folder.

### Camera paths

- J jumps to the camera path and plays it in one press, lined up with the tick. A demo that was
  playing used to start again in the middle of the jump.
- AUTO is on by default, so Space plays a camera path. It starts only inside the path's keys, and it
  no longer takes the view back right after you stop a path.

### Weather

- Rain, snow and ash move smoothly at a low demo timescale. They used to jump once per tick.
- Snow follows the scene's light, so it no longer paints white flakes and a grey haze over a dark sky.

## 0.4.1 - 2026-11-03

### Crash fixes

- Resetting the lighting after turning the sun could crash CS2 a moment later. The reset wrote into
  lights the game had already removed. Loading a demo restores the lighting this way too.
- CS2 no longer crashes while quitting when the ReShade overlay add-on is installed.
- CS2 no longer crashes at startup on NVIDIA PCs with Ansel (photo mode) turned on.
- The scrub keyframe builder uses about half the memory, starts only when the PC has room, and no
  longer reruns on every marker change for a demo it already failed on. On 16 GB PCs it could push
  CS2 out of memory.
- When CS2 crashes during startup, the launcher now names the crash report to send, and that crash
  also saves its dump file. It used to only say to verify the game files.

### Rendering

- START RENDER stays at the bottom of the job column. Previous renders show as many whole rows as fit,
  and ◀ ▶ in their heading page through the rest. Before, a few renders pushed the button out of sight.

### Timeline

- Typing a value in the TIMELINE dock works: the first key replaces the number, Enter keeps it, Esc
  cancels. Typed keys no longer reached it.
- Weather type shows its name and changes from a menu of names. It could not be changed before.
- A typed field of view stays what you typed, instead of snapping to the edge of the graph.
- The dock's menus stay above its bottom edge in a small window. A long one, such as Sky, lists the
  rest under More.

## 0.4.0 - 2026-10-25

### Play a demo on another map

- CONFIG > ENVIRONMENT > World > MAP plays the demo on another map, such as a night or rain version
  from the Workshop or another map you have installed. Players, weapons, grenades and effects stay
  where the demo recorded them, and the new map is moved under them.
- When the two maps don't line up, move and turn the new map with the sliders, or drag and turn it
  in the map view. AUTO ALIGN lines them up for you, and says so when two maps don't share a layout.
- The map view colours the paths the players walk: green on the floor, yellow floating above it,
  purple under it and red over nothing, so you can see at a glance whether they land on the map.
- Demo map props hides the doors, props and ERROR models the demo brings from its own map. Turn it on
  to keep them on a remake of the same map, where they sit in the right place.
- Workshop maps load with all their textures. Reset puts the map back where it was, and BACK TO
  returns the demo to its own map.
- Night maps lit by lamps can look dark on another map's demo, because their lamps are not in the
  demo.

### Customize Player

- The player's name in the title bar opens a menu with every player, one column per team. Dead
  players stay in it, dimmed. Picking a living player switches to first person on them; picking a
  dead one shows the view from where they died, with the loadout they last had.
- CONFIG and the Camera Editor now pick the same player in first person, third person and free cam.
  CUSTOMIZE PLAYER in CONFIG opens the window over CONFIG.
- Drag the window by its title bar, and switch it between full size, compact (no 3D preview) and
  just the title bar. Clicks inside the window no longer close it.
- Switching players no longer stalls the game for a moment.
- The picker shows three tiles per row at every window size. Below 1080p the third tile used to drop
  to the next row.

### Rendering

- Green screen, depth and normal passes no longer pick up depth of field or lens flare. Those
  effects only touch the Beauty pass now, so Players only and Gun only keys stay clean.
- The Gun only green screen and depth passes no longer show stray pixels from the world around the
  gun.
- The live preview of a pass other than Beauty hides the HUD, so it looks like the render.
- The Render page can play a sound when a render ends. Switch it with SOUND at the top, next to
  Back. The volume and a test button are under OUTPUT. A finished render rises, a failed one falls,
  and a render you cancel stays quiet.
- PREVIOUS RENDERS on the Render page lists the last renders of the demo you have open. Use loads
  that render's range, camera, passes and output settings, so you can render a shot again with one
  change.
- The In and Last frame of the render range have -1 and +1 buttons that move them one tick, never
  past the start or end of the demo.

### Timeline

- The In and Out flags are thin lines with small I and O tabs, so they no longer cover the frames
  around them. Drag a flag to move it and hold Shift for fine steps. A readout shows the exact time
  while you drag.

### Skins

- Skins on older weapon models, such as the Dragon Lore and Gungnir, stay on the first-person gun
  after a loop or a jump back.

### Config

- The Atmosphere card in CONFIG > EFFECTS has SMOKE, LOOK, VOLUME and WORLD TINT tabs, so it fits
  without scrolling.

### Version and changes

- A WHAT'S NEW button in the top bar, left of INVENTORY, shows which version you have, on the main
  menu and in the pause menu. After an update, CS2's news popup shows what changed, once. The
  button opens it again. HC TRACKER sits in the matching spot on the right.

### Stability

- Death Animations no longer read a body after the game has removed its ragdoll. With the debug
  log on (`mvm_debug`), that crashed CS2 within a few minutes on demos with many deaths.

## 0.3.1 Hotfix 1 - 2026-10-21

### Fixed

- Tooltips and dropdown lists in CONFIG draw on top of the demo bar instead of behind it.
- Skins stay on when a loop jumps back to its start, and a render has them from its first frame.
- Skin picks are saved with each demo and come back when you open that demo again, even after
  restarting CS2.
- Clicking the wear bar in Customize sets the wear where you click instead of jumping to Factory New.
- A skin change, a picked-up gun or a newly drawn skinned gun pauses the demo for a much shorter
  moment, about a tenth of a second for a drawn gun.
- With Keep between demos on, Environment keeps its sky, lighting, fog and weather settings for the
  next demo. Those effects still start off, and switching one back on brings its settings back.
  With Keep between demos off, opening a demo no longer overwrites the map's saved Environment
  settings.

## 0.3.1 - 2026-10-20

### Updates are now up to you

- The launcher no longer checks for updates on its own. Turn checks on under ADVANCED > UPDATES if
  you want them; the UPDATES button still checks once whenever you press it.
- When a check finds a new version, the launcher asks first. UPDATE downloads, installs and
  restarts; NOT NOW keeps the version you have, and the button reads DOWNLOAD UPDATE until you want
  it.
- GO works without internet. If the update server cannot be reached, the launcher says so once and
  starts CS2 with what is installed. Steam still has to be open and signed in.

### Cleaner sidebar in Config and the Camera Editor

- Every control is one row in the same box, switches are square, and a card is one page with group
  headings.
- Nothing is cut off any more. Option rows that do not fit beside their label drop under it, and
  the rows refit when you drag the inspector wider or narrower.
- The Config rail and the camera-key rail scroll when the window is short, so every entry stays
  reachable at 480p and 720p.
- The outliner has its own icons for eye, kind, render, lock, folder and chevron.
- The Nervous System switch in Death Animations only arms when Death Animations is on.
- The custom colour mark in the colour picker follows the inspector width.

### Lens flare stays off the green screen

- On a Players only or Gun only green screen frame, live preview or render job, the lens flare now
  sits the frame out, so the chroma background and the subject's edges stay clean for keying. Depth
  of field keeps working, and the flare comes back on every other frame.

## 0.3.0 - 2026-10-20

### Round heat map

- CONFIG > ENVIRONMENT > Scene Objects has a new Round heat map switch. It paints the floor red
  wherever players walked during the round you're watching, around the camera, so you can see where
  a placed object won't get in anyone's way.
- It covers the whole round, read from the demo file, so it's complete even at the start of a round.
- Each strip is as wide as a player, and floor nobody stood on stays untouched. Brighter red means
  more people went there. Upper floors keep their own paths.
- Area sets how far around the camera it paints. Players picks everyone, T or CT. Recordings never
  show it.
- The status line shows the match round, counted the way the scoreboard counts it. During warmup it
  says so.

### One TIMELINE dock

- A single TIMELINE dock replaces the separate camera timeline, camera graph and Scene Graph. The
  camera path and every keyed Config card sit side by side as layers, with KEYFRAMES and GRAPH
  views, a ruler that shows the render range, an overview strip, FIT and zoom, eases, SNAP, and undo
  and redo.
- Key icons show their ease. Smooth is a disc. Easy Ease, or a handle you dragged in GRAPH, is an
  hourglass.
- Camera shake has its own keys. Open Camera Shake to see Intensity and Speed rows, select and drag
  the keys, and the shake ramps smoothly from one key to the next.
- The shake menu is grouped by style, with Stronger, Weaker, Faster and Slower steps that keep the
  menu open.
- The frame Cache switch is in the transport, next to the speed control.

### Scene objects you can attach and key

- Cameras, lights and meshes can ride a player at a body point, a held or dropped weapon, a thrown
  grenade or another object, and you can key them on the TIMELINE dock.
- You can look through a camera object, give it its own camera shake, and jump to it with Go to
  camera.
- Every scene camera and light has its own layer with all its settings. Right-click > Add places a
  new one, and Delete removes it.
- Scene cameras, lights, camera paths and the follow camera are solid shapes in one set of colours
  instead of wireframes, with a dot where the camera is at the playhead.
- Space plays the demo and J plays the camera path. AUTO on the camera layer follows the path while
  the timeline plays.

### Clippy tutorial and practice mode

- Clippy walks you through the basics inside CS2's own menus. He dims the screen, lights up the
  control to use next, takes you into a practice demo, and moves on when you do each step. Start it
  with `mvm_onboarding`.
- The tutorial runs as a practice session that saves nothing. Your settings, demo projects and
  scenes are left exactly as they were.

### Scrubbing and the camera path

- Clicking a tick on the demo bar or the timeline now lands on it, still paused if you were paused.
  It used to play on, pause, jump back and play forward again, and sometimes stopped short of where
  you clicked.
- Dragging back over a shot you've already played shows it from a frame cache at full frame rate.
- Each demo gets a fast-seek copy with extra keyframes around your camera keys, so backward drags
  keep up.
- The camera graph and the path stay in step. The graph's curves drive the camera, the path line
  follows them, and markers no longer get merged together.
- Leaving camera path playback always works, and your field of view comes back afterwards.
- Scene keys stay with the original demo when the fast-seek copy is playing.
- The demo no longer reloads itself every time a new fast-seek copy finishes.
- A rebuild of the fast-seek copy no longer wipes your camera path, and a camera key with a broken
  angle no longer freezes CS2.
- At the end of a demo, playback holds about a second after the final round and stays there.

### Depth of field and lens flare

- Smoke is blurred at its own distance, so the blurred background no longer shows through it, and
  autofocus can focus on a smoke.
- New depth of field controls: Sharp band, Focus speed for Auto, bent-in aperture blades, a soft
  centre-weighted disc, and a Zebra view that shows what's sharp.
- The first-person gun no longer gets a dark ragged halo with depth of field on.
- The lens flare now fires on the sun, and has a Sun control.

### Lighting and Environment

- Lighting is faster. In a heavy molotov fight on de_ancient the typical frame went from about 26 to
  30 FPS, and the stutters of 20 ms or more are gone.
- Each light stops where it can no longer change the picture, and lamp shadows cost less, which
  helps busy views.
- A placed light at night no longer turns the floor into a brown, banded crust.
- On the ENVIRONMENT tab, left click selects and moves objects and never turns the camera. Hold right
  click in the view to look around.
- The scroll wheel scrolls the panel under the pointer instead of switching the camera.
- The bright square under a placed lamp with Dynamic shadows on is gone.
- After you close Config, clicks in the game view work again.
- Painting with several models no longer hitches. A brush can mix up to 16 models and go up to 400%
  density.

### Other fixes

- Money on headshot works on heads without a helmet too.
- Weapon recoil catches every shot of the player you're watching, and look sway no longer stutters
  in fast turns.
- Cameras riding a gun no longer pick up Smooth View's breathing and sway.
- The Gun only render pass no longer has green patches where the gun is as bright as the background.
- The follow camera's target box disappears 5 seconds after you pick a target.
- Clicks and look-around keep working after a click during camera path playback. A click there also
  gives you the mouse back, and W, A, S or D stops the path.
- Graph value drags move a steady amount per pixel, clicking a layer's name selects all its keys,
  and the wheel scrolls the open developer console.
- Turning on an Environment scene key switches the Environment on.

## 0.2.1 - 2026-10-16

### Cameras and mouse

- The scroll wheel now cycles CS2's own demo cameras. Click and drag on the game to look around, and
  click a panel to use the UI. The G key and the MOUSE button are gone.
- Shift or Ctrl with the wheel, and holding X or Z, still change fly speed, FOV and roll, even while
  you drag.
- The overview map is hidden.
- Camera keyframe diamonds can be clicked on every tab, and they're easier to hit.

### Scene Keys and the Scene Graph

- Every property shows up in the Scene Graph list. A colour property used to hide everything listed
  after it.
- Clicking a key moves the playhead to it. Dragging a key takes the playhead with it, so you see the
  lighting at that key while you move it.
- Changing a value right after jumping to a key changes that key. Before, it could add a second key
  one tick away.
- Curves fill the graph and stay on screen. The new FIT button frames all your keys, and a key you
  add or jump to off screen scrolls into view.
- Colour properties open the same colour picker as Config.
- Names match Config. The procedural sun is "Sun azimuth" and "Sun elevation" now, and the groups
  follow Config's tabs and cards.

### Lighting

- Lights placed with Scene Objects work again under Environment lighting.
- Placed CS2 props cast shadows again.

### Startup and stability

- Startup and map loading are faster. Lighting setup for CS2's materials now runs in the background.
  It used to run on CS2's own loading threads, where it could add 20 to 50 seconds.
- Effects stay off at the main menu. They turn on once a demo or practice map loads.
- Fixed the game being forced fullscreen and hanging for a while at launch on some PCs.
- A normal quit after a slow start is no longer reported as a crash.

### Launcher

- Upgrading over an older install no longer fails with "Failed to uninstall old application files:
  2". Some bundled files had paths too long for the old uninstaller.
- If Windows blocks CS2 from starting, or CS2 closes right after GO, the launcher now says so and
  links its log. Before, it reported a successful launch.

## 0.2.0 - 2026-10-15

### Open source

- SOURCE:MVM is open source now. The full source code is in this repository.

### CS2 update

- Works with the CS2 update from October 14, which changed the demo controls.

### Demo bar

- The speed control now sits in the middle of the bar. CS2's own speed slider is hidden so there
  aren't two.
- -5s / +5s now skip 5 seconds, and so do the Left and Right arrow keys.
- CS2's new player picker, next-kill button and camera-mode button stay on the bar.
- Our buttons are smaller and LOOP is now an icon. It turns green while a loop is on.
- The bar stays readable over bright scenes. Before, opening and closing Config or the Camera Editor
  could leave it see-through.
- Time, tick and the player name are smaller to make room for the speed control.
- In the Camera Editor, Config and Render, the bar fits with a gap at the edge. The player list and
  round menu open on top of the editor, at the right size, and the loop markers stay visible.

### Rendering

- Render jobs start again. Some jobs failed with "the recorder failed to start".
- The Render panel shows one button that switches between START RENDER and CANCEL RENDER.
- mirv_streams: a stream now puts back every setting it changes when it finishes, so a matte pass no
  longer turns decals or overlays back on, and grouped streams no longer undo each other's settings.
- Fixed a possible crash in the mirv_streams scene picker while recording.

### Lighting and Environment

- New auto exposure: the image adjusts its brightness as you move between dark and bright areas,
  like your eyes do. Turn it on in Environment > Lighting > Exposure, where you can also set its
  speed and compensation.
- Player bodies no longer flicker or shadow themselves from the sun, and their shadow edges no
  longer crawl.
- Less speckle on bumpy stone in sunlight.
- Players near the camera keep their sun shadow in first person.
- Fog now sits behind the sniper scope. Before, it was drawn over the scope.
- Fog on its own no longer runs the full shadow system, so it costs less.

### Fixes

- Fixed a crash when quitting the game.
- Fixed a crash when Discord, Steam or another overlay was running.
- Fixed a crash at startup.
- Space and the other director keys no longer do anything while the console is open.
- In a demo, Escape closes Render, the Camera Editor and Config without opening CS2's pause menu.
- Skins on older weapon models now show on third-person world models.
- The window border can't be dragged by accident while the RenoDX add-on is loaded.
- The launcher finds NVIDIA graphics cards more reliably for the DLSS option. Some RTX cards were
  reported as "No NVIDIA GPU was found".
