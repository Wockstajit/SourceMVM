#pragma once

// Config › Scene (the Scene Editor): what its files share. SceneSection.cpp holds the section (the
// outliner list, the head, the inspector, the status and the shortcuts), SceneTimeline.cpp the track
// timeline drawn in the shell's timeline slot, SceneGizmo.cpp what draws and takes the pointer over the
// game picture (the move arrows, the yaw ring, the track badges, the selected prop's box and arrows,
// placing a prop).
//
// Ported from SceneEditor/SceneEditorJs.h, SceneEditorGizmoJs.h and SceneEditorTimelineJs.h. Every
// console line is the one those scripts sent (`mirv_filmmaker sceneeditor ...`, `mirv_filmmaker props
// ...`, `mirv_filmmaker takes save|load scene`), in the same order.
//
// Engine-free.

#include "../UiSection.h"
#include "../UiShell.h"
#include "../UiTimeline.h"

#include <imgui.h>

namespace Filmmaker {
namespace Ui {
namespace SceneEd {

using SE = SceneEditorModel;

constexpr const char* kKey = "config.scene";

// A track's colour: a placed actor in the "ok" green, a recorded take in its team's colour (the old
// editor's dots and lanes).
inline ImU32 TrackInk(const SE::Track& t) { return t.placedActor ? Ink::Ok : Tone::Team(t.team); }

// The cue the inspector shows open (the timeline's click picks it): PanelCtx::Value "config.scene.cue".
int SelectedCue(PanelCtx& c);
void SelectCue(PanelCtx& c, int cue);

// SceneTimeline.cpp: the track lanes and cue blocks (or the selected track's curve) in the shell's
// timeline slot, in the given mode.
void Timeline(PanelCtx& c, const Rect& area, TimelineMode mode);

// SceneGizmo.cpp: over the game picture while the editor is on.
void Overlay(PanelCtx& c, const Rect& game);
// Esc while a drag or a placement runs: `sceneeditor cancel` puts it back. True when it used the press.
bool GizmoEscape(PanelCtx& c);
// The section stops showing: let go of a held handle, end a placement.
void GizmoLeave(PanelCtx& c);

} // namespace SceneEd
} // namespace Ui
} // namespace Filmmaker
