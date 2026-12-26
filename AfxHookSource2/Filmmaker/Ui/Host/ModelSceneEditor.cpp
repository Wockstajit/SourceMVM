// Fills Ui::SceneEditorModel from the Scene Editor's snapshot (SceneEditor::Snapshot: the selection,
// gizmo mode, scrub tick, drag, the tracks with their cues, the projected gizmo and the curve), the
// takes' availability (Takes/Takes.h) and the actor animation library (Takes/ActorAnimations.h). Main
// thread.
//
// While the editor is on, the snapshot is read every frame the section shows. While it is off, a few
// times a second, so the section can list the tracks (disabled).
//
// The animation catalog is copied in once `mirv_filmmaker sceneeditor catalog` asked for it
// (SceneEditor::CatalogRequested, which stays set), the way the Panorama editor loaded it on demand.

#include "UiModelFill.h"

#include "../../SceneEditor/SceneEditor.h"
#include "../../Takes/ActorAnimations.h"
#include "../../Takes/Takes.h"

#include <utility>

namespace Filmmaker {
namespace Ui {

namespace {

using SE = SceneEditorModel;
using SV = SceneEditor::View;

SE::Pt Point(const SV::Pt& p) {
	SE::Pt o;
	o.x = p.x;
	o.y = p.y;
	o.visible = p.visible;
	return o;
}

void Copy(const SV& v, SE& out) {
	out.enabled = v.enabled;
	out.streamRecording = v.streamRecording;
	out.cursor = v.cursor;
	out.flyCam = v.flyCam;
	out.playing = v.playing;
	out.recording = v.recording;
	out.loop = v.loop;
	out.phase = v.phase;
	out.status = v.status;
	out.tickRate = v.tickRate;
	out.playheadTick = v.playheadTick;
	out.lengthTicks = v.lengthTicks;
	out.rotate = v.rotate;
	out.pathMode = v.pathMode;
	out.pathEditable = v.pathEditable;
	out.pathBends = v.pathBends;
	out.pathFastest = v.pathFastest;
	out.pathSelected = false;
	out.pathLine.clear();
	for (const SV::Pt& p : v.pathLine) out.pathLine.push_back(Point(p));
	out.pathMarks.clear();
	for (const SV::PathMark& k : v.pathMarks) {
		out.pathMarks.push_back({ Point(k.at), k.selected });
		out.pathSelected = out.pathSelected || k.selected;
	}
	out.graphView = v.graphView;
	out.channel = (SE::Channel)(int)v.channel;
	out.selKind = v.selKind == SV::Sel::Track ? SE::Sel::Track : v.selKind == SV::Sel::Prop ? SE::Sel::Prop : SE::Sel::None;
	out.selTrack = v.selTrack;
	out.selProp = v.selProp;
	out.dragging = v.dragging;
	out.dragTurn = v.dragTurn;

	out.tracks.resize(v.tracks.size());
	for (size_t i = 0; i < v.tracks.size(); ++i) {
		const SV::Track& t = v.tracks[i];
		SE::Track& k = out.tracks[i];
		k.name = t.name;
		k.team = t.team;
		k.enabled = t.enabled;
		k.holdFire = t.holdFire;
		k.placedActor = t.placedActor;
		k.delayTicks = t.delayTicks;
		k.durationTicks = t.durationTicks;
		for (int a = 0; a < 3; ++a) k.offsetPos[a] = t.offsetPos[a];
		k.offsetYaw = t.offsetYaw;
		k.startScreen = t.projected ? Point(t.startScreen) : SE::Pt();
		k.scrubScreen = t.projected ? Point(t.scrubScreen) : SE::Pt();
		k.cues.resize(t.cues.size());
		for (size_t c = 0; c < t.cues.size(); ++c) {
			const SV::Cue& q = t.cues[c];
			SE::Cue& o = k.cues[c];
			o.startTick = q.startTick;
			o.durationTicks = q.durationTicks;
			o.clip = q.clip;
			o.display = q.display;
			o.speed = q.speed;
			o.loop = q.loop;
			o.upper = q.upper;
			o.blendIn = q.blendIn;
			o.blendOut = q.blendOut;
			o.duration = q.duration;
		}
	}

	out.trackGizmo = SE::Gizmo();
	if (v.gizmoValid) {
		out.trackGizmo.valid = true;
		out.trackGizmo.origin = Point(v.gizmoOrigin);
		for (int a = 0; a < 3; ++a) out.trackGizmo.axes[a] = Point(v.gizmoAxes[a]);
		out.trackGizmo.yawRing.reserve(v.gizmoYawRing.size());
		for (const SV::Pt& p : v.gizmoYawRing) out.trackGizmo.yawRing.push_back(Point(p));
	}

	out.graph = SE::Graph();
	if (v.graphValid) {
		out.graph.valid = true;
		out.graph.startTick = v.graphStart;
		out.graph.endTick = v.graphEnd;
		out.graph.minVal = v.graphMin;
		out.graph.maxVal = v.graphMax;
		out.graph.samples.reserve(v.graphSamples.size());
		for (const SV::Sample& s : v.graphSamples) out.graph.samples.push_back({ s.tick, s.value });
	}
}

} // namespace

void FillSceneEditorModel(SceneEditorModel& out) {
	static SV s_view;
	static unsigned s_offFrames = 0;

	out.available = SceneEditor::Available();
	const Takes::SceneFileState file = Takes::GetSceneFileState();
	out.sceneSaved = file.saved;
	out.takesUnsaved = file.unsaved;
	if (SceneEditor::Enabled()) {
		s_offFrames = 0;
		SceneEditor::Snapshot(s_view);
		Copy(s_view, out);
	} else if (s_offFrames++ % 20 == 0) {
		// A few times a second is plenty for a list nobody can edit (the overlay draws nothing then).
		if (out.available) {
			SceneEditor::Snapshot(s_view);
			Copy(s_view, out);
		} else {
			out.tracks.clear();
		}
		out.enabled = false;
		out.dragging = false;
		out.pathLine.clear();
		out.pathMarks.clear();
		out.trackGizmo = SE::Gizmo();
		out.graph = SE::Graph();
	}

	if (SceneEditor::CatalogRequested()) {
		const ActorAnim::Library& lib = ActorAnim::GetLibrary();
		if (lib.clips.size() != out.catalog.size()) {
			out.catalog.clear();
			out.catalog.reserve(lib.clips.size());
			for (const ActorAnim::Clip& c : lib.clips) {
				SE::Clip k;
				k.id = c.id;
				k.name = c.displayName;
				k.category = (int)c.category;
				k.duration = c.Duration();
				k.loopable = c.loopable;
				out.catalog.push_back(std::move(k));
			}
		}
	}
}

} // namespace Ui
} // namespace Filmmaker
