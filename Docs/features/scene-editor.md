# Scene editor

Config > Scene lays out recorded takes and placed actors as a small scene, lets you move them in the game
view, sets when each one starts and which animations it plays, and plays the whole thing. It works only in
a private match (or a demo with takes). The switch in the inspector's title turns it on and off
(`mirv_filmmaker sceneeditor on|off`). While it is off the inspector says so and offers to turn it on.

## Where things are

| Place | What lives there |
| --- | --- |
| Outliner (the list) | Everything in the scene: takes, actors, props. **Record take** and **Add actor** are the two ways to add one. The bin removes a row. |
| Timeline | Playing the scene: Play and Stop, **Loop**, the clock. Every track has a lane. Drag a bar to change when the track starts, drag a cue block to move the cue, press the ruler to scrub. The **Graph** view shows the selected track's height, speed, yaw or animation weight. |
| Inspector | The selection first: **Placement**, **Actor**, **Timing** and **Animation cues** for a track, **Placement** for a prop. Then what you add from (**Animations**, **Props**), the **Scene file** and the **Viewport**. |
| Game view | The gizmo, and one line for what is happening: placing a prop, dragging, flying. |
| Shortcuts | Every key, once: click to select or drag an arrow, Shift to snap while dragging, hold the right button and W, A, S, D to fly, G for the fly camera, Esc to cancel. |

## Number fields

Offset (X, Y, Z), Yaw, Start and a cue's Start are fields, not button grids:

- Drag sideways to scrub the value. Hold Shift to scrub a tenth as fast.
- Move the pointer over a field and arrows appear at its edges. One press is one fine step: one game unit,
  one degree, one tick. Hold to repeat.
- Double-click to type an exact value. Enter commits, Esc leaves.

A field keeps its width however the digits change, and the timeline clock and tick readout sit in slots sized
for the longest value they can show.

## Placement, actor and timing

- **Gizmo** chooses what the handles in the game view do: **Move** along an axis, or **Rotate** around the
  vertical axis. **Walk** draws the take's walk on the ground to drag it another way
  ([Directing a bot](bot-takes.md#directing-a-bot)). **Offset** and **Yaw** are the same values as numbers. **Snap to floor** rests the actor on the
  floor under it. **Reset offset** puts it back where it was recorded or placed.
- **Actor** holds the team, **Play in scene** (a muted actor stays in the scene but does not play) and, for
  recorded takes, **Never fires**.
- **Timing** holds **Start**, in seconds, and shows the track's **Length**.
- A selected prop has **Solid** (players and bots stand on it), **Snap to floor** and **Remove**. Move it with
  the arrows in the game view.

## Animation cues

A track plays its cues in order. Select a cue to edit its **Start** (seconds after the track starts), **Speed**,
**Repeat**, **Upper body only** and the blend in and out. **Add animation** opens the animation list: **Add cue**
puts the clip on the selected track at the playhead, **New actor** places a new actor that plays it. Above the
list, the [player model card](../panorama/panorama-player-preview-summary.md#the-player-model-card) plays the
clip the mouse was last on.

## Back to your own view

Under **Walk**, **Done, back to my view** keeps the walk, leaves the editor and opens Bots again. In a private
match, while the view is away from your eyes (the editor, the free camera or third person), the test bar says
so and has a **Back to my view** button. Both run `mirv_filmmaker sceneeditor myview`, which turns the editor,
the free camera and third person off.

## Scene file

**Save scene** and **Load scene** write and read the scene saved for this map (`mirv_filmmaker takes save|load
scene`). The inspector shows **Unsaved changes** (and the status card a badge) when the tracks differ from how
they were when you turned the editor on or last saved or loaded. The editor does not track props in that
comparison.

## Code

`Ui/Sections/SceneSection.cpp` (outliner, head, inspector), `SceneFields.h` (the number fields),
`SceneTimeline.cpp`, `SceneGizmo.cpp`, `Ui/Model/SceneEditorModel.h`, `Ui/Host/ModelSceneEditor.cpp`. Backend:
`SceneEditor/SceneEditor.cpp`.
