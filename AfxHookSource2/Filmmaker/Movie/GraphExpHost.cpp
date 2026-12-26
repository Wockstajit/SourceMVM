#include "GraphExpHost.h"

#include "CameraBridge.h"
#include "CameraPath.h"
#include "DemoScrub.h"
#include "NativeDemoBar.h"     // the debounced demo flag
#include "ScrubFrameCache.h"   // the camera flies the world's own tick while the world chases a drag
#include "TimelinePlayhead.h"  // the ONE cursor shared with the camera timeline

#include "../Debug/MvmDebugLog.h" // MvmDebugLog_* (the only diagnostic channel; console prints nothing)

#include "../../MirvTime.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <utility>
#include <vector>

namespace Filmmaker {

namespace {

// --- mvm_debug helpers -------------------------------------------------------------------
// The graph BAKES BACK into the stable camera path, so two things fail silently: an edit that never
// reaches the path (gated out in SyncToCameraPath), and a bake that produces the wrong markers.
// Every probe below therefore carries the model shape, the gate state that could have suppressed
// the sync, and the resulting path count -- not just the outcome.
std::string ChKeyCounts(const GraphExpModel& m) {
	std::ostringstream o;
	for (int c = 0; c < GraphExpModel::kChannelCount; ++c) {
		if (c) o << '/';
		o << m.GetChannel(c).keys.size();
	}
	return o.str();
}
// Bit c set = channel c visible / soloed. Compact enough to eyeball a solo-isolation bug.
unsigned ChVisMask(const GraphExpModel& m) {
	unsigned mask = 0;
	for (int c = 0; c < GraphExpModel::kChannelCount; ++c)
		if (m.GetChannel(c).visible) mask |= (1u << c);
	return mask;
}
unsigned ChSoloMask(const GraphExpModel& m) {
	unsigned mask = 0;
	for (int c = 0; c < GraphExpModel::kChannelCount; ++c)
		if (m.GetChannel(c).solo) mask |= (1u << c);
	return mask;
}

} // namespace

GraphExpHost& GraphExpHostRef() {
	static GraphExpHost s_instance;
	return s_instance;
}

// A demo is loaded, riding out the few frames a demo_gototick seek reports no demo. Taken raw, the
// seek a scrub issues ended that scrub and dropped the model (Codex review on #137).
bool GraphExpHost::DemoLoaded() const { return NativeDemoBar_DemoLoaded(); }

bool GraphExpHost::AdoptPathChanges(const char* why) {
	const CameraPath& cp = CameraPathRef();
	const uint64_t seq = cp.RebuildSeq();
	if (m_pathSeenValid && seq == m_seenRebuildSeq)
		return false;
	if (m_pathSeenValid && GraphExpModel::SameMarkers(cp.Markers(), m_pathSeen)) {
		m_seenRebuildSeq = seq;
		return false;
	}
	const int keysBefore = m_model.TotalKeys();
	const bool smooth = cp.GetInterp() == CameraPath::Interp::Bezier;
	bool changed;
	if (keysBefore == 0) {
		m_model.SeedFromMarkers(cp.Markers());
		// Seeded keys carry no handles, i.e. they read as Linear -- but the PATH may be in Smooth
		// mode. Shape the fresh handles to the path's interp so the graph opens showing the curve
		// the camera is actually flying (the other half of the Smooth/Linear sync). A path that
		// already carries the graph's handles opens on exactly those (SeedFromMarkers).
		if (smooth && !GraphExpModel::MarkersHaveCurves(cp.Markers()))
			m_model.SetInterpAll(true, false);
		++m_viewEpoch;
		changed = m_model.TotalKeys() > 0;
	} else {
		changed = m_model.ReconcileWithMarkers(cp.Markers(), smooth);
	}
	m_pathSeen = cp.Markers();
	m_pathSeenValid = true;
	m_seenRebuildSeq = cp.RebuildSeq();
	if (changed) BumpRev();
	if (MvmDebugLog_Active())
		MvmDebugLog_Linef("graph.adopt", "why=%s pathCount=%d keysBefore=%d keys=%s changed=%d seeded=%d",
			why, cp.Count(), keysBefore, ChKeyCounts(m_model).c_str(), changed ? 1 : 0, keysBefore == 0 ? 1 : 0);
	return changed;
}

void GraphExpHost::OnEnter() {
	// THE PATH IS THE SHOT. The model is kept between visits so graph-only shape (Bezier handles,
	// a channel keyed on its own) survives flipping the dock to the timeline and back -- but
	// markers can change while the graph is closed (placed from the marker key, dragged on the
	// camera timeline, edited in the inspector, undone). Keeping the model as it was is what
	// turned a 5-marker path into 2: the graph reopened on the 2 keys it saw last time, and the
	// next key click baked those 2 back over the path. AdoptPathChanges brings the model in line
	// with any marker change this graph did not make, keeping handles on keys that still exist.
	AdoptPathChanges("enter");
	++m_viewEpoch; // ask a view to take the fresh suggestion
	TimelinePlayhead_EndScrub();
	// Under CS2's native UI the pointer is the UI's, so edits fly the camera. (The Panorama Camera
	// Editor's own cursor mode once decided this; that editor no longer opens.)
	m_drive = true;
	BumpRev();

	// Do not force free cam here: opening an empty graph should leave the viewer in its current
	// mode. DriveCameraThisFrame enables it only once there are graph keys to sample.
	if (m_model.TotalKeys() > 0)
		CameraPathRef().StopScrub();

	// The graph.adopt line above says whether the model was seeded, reconciled or kept; this one
	// records the result next to the path count.
	if (MvmDebugLog_Active())
		MvmDebugLog_Linef("graph.mode", "enter keys=%s total=%d pathCount=%d drive=%d",
			ChKeyCounts(m_model).c_str(), m_model.TotalKeys(), CameraPathRef().Count(), m_drive ? 1 : 0);
}

void GraphExpHost::OnExit() {
	m_releaseDrive = false;
	if (MvmDebugLog_Active())
		MvmDebugLog_Linef("graph.mode", "exit keys=%s total=%d pathCount=%d drive=%d ownsView=%d",
			ChKeyCounts(m_model).c_str(), m_model.TotalKeys(), CameraPathRef().Count(),
			m_drive ? 1 : 0, OwnsView() ? 1 : 0);
	TimelinePlayhead_EndScrub();
	// Free cam is left as it is; live-drive simply stops because the model is no longer running.
}

double GraphExpHost::PlayheadTick() const {
	// The SHARED cursor, not a private one: the graph and the camera timeline are two views of the
	// same shot, so a drag in either must move the other. See Movie/TimelinePlayhead.h.
	return TimelinePlayhead_Tick();
}

bool GraphExpHost::DrivingNow() const {
	// ONLY WHILE THE USER IS STEERING THE PLAYHEAD OR A KEY. The graph used to push the path pose
	// every frame the playhead sat inside the path, with free cam forced on, so the view could not
	// leave the path while the graph was open. A scrub or an edit is what the preview is for;
	// between them the camera belongs to whatever the user picked.
	//
	// ...and after the graph's own release until the world has landed: the camera flies the released
	// tick through the settle, so the last pose it is left with is the tick the playhead shows.
	//
	// A scrub flies the path only while the camera path layer's AUTO is on (mvm_debug 2026-10-17
	// 08:11: ownsView=1 on every scene-key drag inside 1848..2332 with AUTO off). J and a camera key
	// edit still show the path.
	return ScrubDrives() || m_editDriveFrames > 0 || m_releaseDrive;
}

bool GraphExpHost::ScrubDrives() const {
	return TimelinePlayhead_Scrubbing() && CameraPath_AutoPath();
}

bool GraphExpHost::OwnsView() const {
	return ModelActive() && m_drive && m_model.TotalKeys() > 0 && CameraBridge_GetFreeCamEnabled() && DrivingNow();
}

void GraphExpHost::DriveCameraThisFrame() {
	const bool editDrive = m_editDriveFrames > 0 || m_releaseDrive;
	if (m_editDriveFrames > 0) --m_editDriveFrames;
	// This frame still drives (the world landed this frame at the latest); the next one does not.
	if (m_releaseDrive && !DemoScrub_Active()) m_releaseDrive = false;
	if (!ModelActive() || !m_drive || m_model.TotalKeys() == 0)
		return;
	if (!ScrubDrives() && !editDrive)
		return;

	// ONLY INSIDE THE PATH'S OWN RANGE. EvalPoseAtTick never fails once there are >= 2 markers (it
	// clamps), so outside the range this per-frame write would pin the camera to the first or last
	// keyframe for the rest of the demo.
	{
		const CameraPath& cp = CameraPathRef();
		if (cp.HasPathRange()) {
			const double tick = PlayheadTick();
			if (tick < (double)cp.FirstPathTick() || tick > (double)cp.LastPathTick())
				return;
		}
	}
	double origin[3] = { 0,0,0 }, angles[3] = { 0,0,0 }, fov = 90.0;
	CameraBridge_GetCurrentCamera(origin, angles, fov);
	const double defaults[7] = { origin[0], origin[1], origin[2], angles[0], angles[1], angles[2], fov };
	double pose[7];

	// ONE CAMERA, ONE CURVE. Sample the CAMERA PATH, not the graph model: the path is what renders
	// (natural cubic spline + quaternion rotation, chord-length parameterised), and every graph edit
	// already bakes into it (SyncToCameraPath). Falls back to the model ONLY when the path cannot
	// evaluate at all (<2 markers), so a graph with keys still previews something.
	//
	// With the scrub frame cache on, the path is flown at the WORLD's time while the world chases a
	// drag (ScrubFrameCache_CameraTick), so every frame shows one tick as the render would.
	const double camTick = ScrubFrameCache_CameraTick(PlayheadTick());
	const bool onPath = CameraPathRef().EvalPoseAtTick(camTick, pose);
	if (!onPath)
		m_model.SamplePose(PlayheadTick(), defaults, pose);
	CameraBridge_SetFreeCamEnabled(true);
	CameraBridge_SetCameraPose(pose[0], pose[1], pose[2], pose[3], pose[4], pose[5], pose[6]);
	if (onPath) ScrubFrameCache_NoteCamera(camTick, pose);

	// Per-frame: heavily throttled. Carries the INPUT next to the sampled OUTPUT.
	if (MvmDebugLog_Active()) {
		static unsigned s_n = 0;
		if ((s_n++ % 30) == 0)
			MvmDebugLog_Linef("graph.drive",
				"t=%.2f scrub=%d keys=%s in=%.1f,%.1f,%.1f/%.1f,%.1f,%.1f/%.1f out=%.1f,%.1f,%.1f/%.1f,%.1f,%.1f/%.1f",
				PlayheadTick(), TimelinePlayhead_Scrubbing() ? 1 : 0, ChKeyCounts(m_model).c_str(),
				defaults[0], defaults[1], defaults[2], defaults[3], defaults[4], defaults[5], defaults[6],
				pose[0], pose[1], pose[2], pose[3], pose[4], pose[5], pose[6]);
	}
}

void GraphExpHost::RunFrame() {
	if (!DemoLoaded()) {
		if (m_running) { m_modelCmd = false; OnExit(); m_running = false; }
		// Demo gone: drop the model so the NEXT demo/session seeds fresh instead of reconciling the
		// previous demo's handles onto a different shot.
		if (m_model.TotalKeys() > 0) { m_model.Clear(); ++m_viewEpoch; }
		m_pathSeenValid = false;
		return;
	}

	// Enter / exit edge transitions of the MODEL.
	const bool modelActive = ModelActive();
	if (modelActive && !m_running) { OnEnter(); m_running = true; }
	else if (!modelActive && m_running) { OnExit(); m_running = false; }
	if (!modelActive)
		return;

	// The path can also change WHILE the graph is open: a marker placed with the marker key, a value
	// typed in the path inspector, the path's own undo. Every frame, so the graph never shows (or
	// bakes) a marker set the path no longer has.
	AdoptPathChanges("path");

	// Live-drive runs every frame so the camera keeps following an edit or a scrub.
	DriveCameraThisFrame();
}

// ---- command surface --------------------------------------------------------

void GraphExpHost::CmdChannel(int ch, int op) {
	switch (op) {
	case 0: m_model.SetVisible(ch, false); break;
	case 1: m_model.SetVisible(ch, true); break;
	case 2: m_model.SetSolo(ch, true); break;
	case 3: m_model.SetSolo(ch, false); break;
	}
	BumpRev();
	// vis/solo masks come from DebugLogEdit: solo isolation is "vis unchanged, solo set, and the
	// view draws only the solo channel", which is only checkable with both masks present.
	DebugLogEdit("channel", "ch=%d op=%d", ch, op);
}
void GraphExpHost::CmdSelect(int ch, int id, bool add) { m_model.Select(ch, id, add); BumpRev(); DebugLogEdit("select", "ch=%d id=%d add=%d", ch, id, add ? 1 : 0); }
void GraphExpHost::CmdSelectAll() { m_model.SelectAll(); BumpRev(); DebugLogEdit("selectAll", ""); }
void GraphExpHost::CmdSelectClear() { m_model.ClearSelection(); BumpRev(); DebugLogEdit("selectClear", ""); }

void GraphExpHost::CmdSelectSet(const char* csv) {
	m_model.ClearSelection();
	if (csv && *csv) {
		const char* p = csv;
		while (*p) {
			int ch = std::atoi(p);
			const char* colon = std::strchr(p, ':');
			if (!colon) break;
			int id = std::atoi(colon + 1);
			m_model.SelectAdd(ch, id);
			const char* comma = std::strchr(colon, ',');
			if (!comma) break;
			p = comma + 1;
		}
	}
	BumpRev();
	DebugLogEdit("selectSet", "csv='%s'", csv ? csv : "");
}

// Project the graph model into the stable camera path so the camera timeline, playback and the
// per-demo sidecar always mirror the curves edited here. Markers are baked at the union of all
// channels' key ticks (channels sampled at those ticks), so channels that are still in sync produce
// exactly one marker per shared key tick. Per-marker ease/speedMul (path-side concepts the graph
// does not model) carry over on an exact tick match.
void GraphExpHost::SyncToCameraPath() {
	// Every edit lands here: re-solve the Auto Bezier sides first, so what is drawn and baked is the
	// curve after the move, not the tangents from before it.
	if (m_model.RefreshAutoTangents()) BumpRev();
	if (!ModelActive() || !DemoLoaded()) {
		// Not an error, but it IS the number-one reason a graph edit appears to do nothing to the
		// camera timeline, so it must be visible rather than inferred.
		if (MvmDebugLog_Active())
			MvmDebugLog_Linef("graph.sync", "skipped model=%d demo=%d keys=%s undoPend=%d",
				ModelActive() ? 1 : 0, DemoLoaded() ? 1 : 0, ChKeyCounts(m_model).c_str(),
				m_pathUndoPending ? 1 : 0);
		return;
	}

	CameraPath& cp = CameraPathRef();
	// A bake from a model that missed a path change would put the old marker set back, so adopt
	// first. In the normal flow this is a no-op: the per-frame check already caught up.
	AdoptPathChanges("sync");
	const float ipt = g_MirvTime.interval_per_tick_get();
	const std::vector<CamMarker> baked = m_model.BakeMarkers(cp.Markers(), (double)ipt);

	const bool pushUndo = m_pathUndoPending;
	m_pathUndoPending = false;
	const int pathBefore = cp.Count();
	const int selBefore = cp.Selected();
	cp.ReplaceMarkersFromGraph(baked, pushUndo);
	m_pathSeen = cp.Markers();
	m_pathSeenValid = true;
	m_seenRebuildSeq = cp.RebuildSeq();
	// Show the edit: a dragged key or handle reshapes the path at the playhead, so the camera
	// follows the gesture for as long as it keeps baking (see DrivingNow).
	m_editDriveFrames = 2;

	// Logged AFTER the write so one line carries inputs and the real effect. Drag-rate callers hit
	// this per mouse-move, so throttle -- but never skip a line where the marker COUNT changed.
	if (MvmDebugLog_Active()) {
		static unsigned s_n = 0;
		static size_t s_lastBaked = (size_t)-1;
		const bool structural = (baked.size() != s_lastBaked);
		s_lastBaked = baked.size();
		if (structural || (s_n++ % 8) == 0)
			MvmDebugLog_Linef("graph.sync",
				"baked keys=%s markers=%zu pathCount=%d->%d sel=%d->%d undo=%d "
				"tick0=%d tickN=%d ipt=%.5f",
				ChKeyCounts(m_model).c_str(), baked.size(),
				pathBefore, cp.Count(), selBefore, cp.Selected(), pushUndo ? 1 : 0,
				baked.empty() ? -1 : baked.front().tick, baked.empty() ? -1 : baked.back().tick,
				(double)ipt);
	}
}

void GraphExpHost::DebugLogEdit(const char* op, const char* fmt, ...) {
	if (!MvmDebugLog_Active())
		return;
	char detail[192];
	detail[0] = 0;
	if (fmt && *fmt) {
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(detail, sizeof(detail), fmt, ap);
		va_end(ap);
	}
	MvmDebugLog_Linef("graph.edit",
		"op=%s %s keys=%s total=%d sel=%d rev=%u undoPend=%d canUndo=%d vis=%02x solo=%02x",
		op, detail, ChKeyCounts(m_model).c_str(), m_model.TotalKeys(), m_model.SelectionCount(),
		m_rev, m_pathUndoPending ? 1 : 0, m_model.CanUndo() ? 1 : 0,
		ChVisMask(m_model), ChSoloMask(m_model));
}

std::string GraphExpHost::DebugStateLine() const {
	int selCh = -1, selId = -1;
	m_model.FirstSelected(selCh, selId);
	std::ostringstream o;
	o << "model=" << (ModelActive() ? 1 : 0) << " (cmd " << (m_modelCmd ? 1 : 0) << ", ui " << (m_uiModel ? 1 : 0)
		<< ", running " << (m_running ? 1 : 0) << ")"
		<< " drive=" << (m_drive ? 1 : 0)
		<< " ownsView=" << (OwnsView() ? 1 : 0)
		<< " freeCam=" << (CameraBridge_GetFreeCamEnabled() ? 1 : 0)
		<< " scrubbing=" << (TimelinePlayhead_Scrubbing() ? 1 : 0)
		<< " scrubTick=" << TimelinePlayhead_Tick()
		<< " playhead=" << PlayheadTick()
		<< " keys=" << ChKeyCounts(m_model)
		<< " total=" << m_model.TotalKeys()
		<< " minTick=" << m_model.MinTick()
		<< " maxTick=" << m_model.MaxTick()
		<< " sel=" << m_model.SelectionCount()
		<< " selCh=" << selCh << " selId=" << selId
		<< " vis=" << ChVisMask(m_model) << " solo=" << ChSoloMask(m_model)
		<< " anySolo=" << (m_model.AnySolo() ? 1 : 0)
		<< " canUndo=" << (m_model.CanUndo() ? 1 : 0)
		<< " canRedo=" << (m_model.CanRedo() ? 1 : 0)
		<< " undoPend=" << (m_pathUndoPending ? 1 : 0)
		<< " rev=" << m_rev
		<< " viewEpoch=" << m_viewEpoch
		<< " pathCount=" << CameraPathRef().Count()
		<< " pathSel=" << CameraPathRef().Selected();
	return o.str();
}

// Gesture boundary. Always logged (it is cheap and it is what makes the throttled drag samples
// readable: everything between two editBegin lines is one undo step).
void GraphExpHost::CmdEditBegin() { m_model.BeginEdit(); m_pathUndoPending = true; DebugLogEdit("editBegin", ""); }

// The next three fire once per mouse-move during a drag, so they sample 1-in-8. The settled
// end-of-gesture value is always available from `state.graph` (any mirv_filmmaker command).
void GraphExpHost::CmdMoveSelectedBy(double dTick, double dValue) {
	m_model.MoveSelectedBy(dTick, dValue); BumpRev(); SyncToCameraPath();
	static unsigned s_n = 0;
	if ((s_n++ % 8) == 0) DebugLogEdit("moveSel", "dT=%.3f dV=%.3f", dTick, dValue);
}
void GraphExpHost::CmdMoveKeyAbs(int ch, int id, double tick, double value) {
	m_model.MoveKeyAbs(ch, id, tick, value); BumpRev(); SyncToCameraPath();
	static unsigned s_n = 0;
	if ((s_n++ % 8) == 0) DebugLogEdit("moveAbs", "ch=%d id=%d t=%.3f v=%.3f", ch, id, tick, value);
}
void GraphExpHost::CmdSetValue(int ch, int id, double value) {
	m_model.SetKeyValue(ch, id, value); BumpRev(); SyncToCameraPath();
	static unsigned s_n = 0;
	if ((s_n++ % 8) == 0) DebugLogEdit("setValue", "ch=%d id=%d v=%.3f", ch, id, value);
}

void GraphExpHost::CmdAddKey(int ch, double tick, double value) {
	// No internal undo snapshot: callers that mutate per-frame (the number-field scrub, typed
	// commit) bracket the gesture with editbegin themselves, so this stays one undo step.
	int id = m_model.AddKey(ch, tick, value);
	m_model.Select(ch, id, false);
	BumpRev();
	SyncToCameraPath();
	DebugLogEdit("addKey", "ch=%d t=%.3f v=%.3f -> id=%d", ch, tick, value, id);
}
void GraphExpHost::CmdDeleteKey(int ch, int id) { m_model.BeginEdit(); m_pathUndoPending = true; m_model.DeleteKey(ch, id); BumpRev(); SyncToCameraPath(); DebugLogEdit("deleteKey", "ch=%d id=%d", ch, id); }

void GraphExpHost::CmdDeleteSelected() {
	m_model.BeginEdit();
	m_pathUndoPending = true;
	// Collect (ch,id) of selected first, then delete (deleting mutates the selection set).
	std::vector<std::pair<int, int>> doomed;
	for (int c = 0; c < GraphExpModel::kChannelCount; ++c)
		for (const auto& k : m_model.GetChannel(c).keys)
			if (m_model.IsSelected(c, k.id)) doomed.emplace_back(c, k.id);
	const size_t doomedCount = doomed.size();
	for (auto& d : doomed) m_model.DeleteKey(d.first, d.second);
	m_model.ClearSelection();
	BumpRev();
	SyncToCameraPath();
	DebugLogEdit("deleteSel", "doomed=%zu", doomedCount);
}

void GraphExpHost::CmdClear() {
	m_model.BeginEdit();
	m_model.Clear();
	++m_viewEpoch;
	TimelinePlayhead_EndScrub();
	BumpRev();
	// No SyncToCameraPath: clearing the GRAPH is not deleting the shot. The path keeps its markers,
	// so the next frame re-seeds this model from them (graph.adopt) -- the graph and the camera
	// timeline must never disagree about what markers exist.
	m_pathSeenValid = false;
	DebugLogEdit("clear", "noSync");
}

void GraphExpHost::CmdSetHandle(int ch, int id, int side, double tx, double dv, bool reflect) {
	m_model.SetHandle(ch, id, side, tx, dv, reflect); BumpRev(); SyncToCameraPath();
	static unsigned s_n = 0; // handle drag: same 1-in-8 sampling as the key drags
	if ((s_n++ % 8) == 0) DebugLogEdit("setHandle", "ch=%d id=%d side=%d tx=%.3f dv=%.3f refl=%d", ch, id, side, tx, dv, reflect ? 1 : 0);
}
void GraphExpHost::CmdClearHandles(int ch, int id) { m_model.BeginEdit(); m_pathUndoPending = true; m_model.ClearHandles(ch, id); BumpRev(); SyncToCameraPath(); DebugLogEdit("clearHandles", "ch=%d id=%d", ch, id); }

void GraphExpHost::CmdPlayhead(double tick, bool seek) {
	// Writes the SHARED cursor, so the camera timeline's readout and slider follow this drag even
	// though it started on the graph's ruler.
	if (seek) {
		const bool wasScrubbing = TimelinePlayhead_Scrubbing();
		TimelinePlayhead_EndScrub();         // release: follow the demo tick again
		if (wasScrubbing && CameraPath_AutoPath()) m_releaseDrive = true;
	}
	else {
		TimelinePlayhead_BeginScrub(tick);   // drag: preview the camera at this tick...
		DemoScrub_Drag(tick);                // ...and the world follows (Movie/DemoScrub.h)
	}
	// The release (seek=1) is the interesting edge -- always log it; the drag samples.
	if (MvmDebugLog_Active()) {
		static unsigned s_n = 0;
		if (seek || (s_n++ % 8) == 0)
			MvmDebugLog_Linef("graph.playhead", "t=%.2f seek=%d scrubbing=%d demoTick=%.0f",
				tick, seek ? 1 : 0, TimelinePlayhead_Scrubbing() ? 1 : 0, PlayheadTick());
	}
}

void GraphExpHost::CmdEase(int mode, bool selectedOnly) { m_model.BeginEdit(); m_pathUndoPending = true; m_model.SetEase(mode, selectedOnly); BumpRev(); SyncToCameraPath(); DebugLogEdit("ease", "mode=%d selOnly=%d", mode, selectedOnly ? 1 : 0); }
void GraphExpHost::CmdSetInterp(bool smooth, bool selectedOnly) {
	m_model.BeginEdit(); m_pathUndoPending = true;
	m_model.SetInterpAll(smooth, selectedOnly);
	// Whole-graph Smooth/Linear IS the shot's interpolation, so it must reach the camera path's own
	// Interp too -- the timeline scrubs/plays through CamPathEval, which only knows THAT setting.
	// Selection-only smoothing has no global equivalent, so it stays graph-local. Set BEFORE the
	// bake so the rebuild inside SyncToCameraPath already runs with the new mode.
	if (!selectedOnly)
		CameraPathRef().SetInterp(smooth ? CameraPath::Interp::Bezier : CameraPath::Interp::Linear);
	BumpRev(); SyncToCameraPath();
	DebugLogEdit("interp", "smooth=%d selOnly=%d", smooth ? 1 : 0, selectedOnly ? 1 : 0);
}

void GraphExpHost::MirrorPathInterp(bool smooth) {
	// The camera timeline's Linear/Smooth control changed CameraPath::Interp; reshape our handles to
	// match. Handles only: no path bake (the path is already correct), no undo push. A never-seeded
	// model has nothing to reshape -- and calling SyncToCameraPath on one would bake ZERO keys over
	// the real markers, so it must stay a plain no-op here.
	if (m_model.TotalKeys() == 0)
		return;
	m_model.SetInterpAll(smooth, false);
	BumpRev();
}

void GraphExpHost::CmdAlignSelection(int ch, int id) {
	const GraphExpModel::Keyframe* k = m_model.FindKeyConst(ch, id);
	if (!k) {
		// Right-clicking a key the model no longer has (stale id after a reseed/undo) is a silent
		// no-op from the UI side; make it visible.
		if (MvmDebugLog_Active())
			MvmDebugLog_Linef("graph.align", "skipped noKey ch=%d id=%d keys=%s",
				ch, id, ChKeyCounts(m_model).c_str());
		return;
	}
	CmdAlignSelectionToTick(k->tick);
}

void GraphExpHost::CmdAlignSelectionToTick(double tick) {
	if (m_model.SelectionCount() == 0) {
		if (MvmDebugLog_Active())
			MvmDebugLog_Linef("graph.align", "skipped sel=0 tick=%.3f", tick);
		return;
	}
	const int selBefore = m_model.SelectionCount();
	m_model.BeginEdit();
	m_pathUndoPending = true;
	const int moved = m_model.AlignSelectionToTick(tick);
	BumpRev();
	SyncToCameraPath();
	// Post-condition, computed rather than assumed: every selected key must now sit on `tick`.
	// offTick != 0 IS the align bug (keys that refused to move), not a symptom of one.
	int offTick = 0;
	for (int c = 0; c < GraphExpModel::kChannelCount; ++c)
		for (const auto& k : m_model.GetChannel(c).keys)
			if (m_model.IsSelected(c, k.id) && std::abs(k.tick - tick) > 0.5) ++offTick;
	if (MvmDebugLog_Active())
		MvmDebugLog_Linef("graph.align", "tick=%.3f sel=%d moved=%d offTick=%d keys=%s",
			tick, selBefore, moved, offTick, ChKeyCounts(m_model).c_str());
}

void GraphExpHost::CmdUndo() { m_model.Undo(); BumpRev(); SyncToCameraPath(); DebugLogEdit("undo", ""); }
void GraphExpHost::CmdRedo() { m_model.Redo(); BumpRev(); SyncToCameraPath(); DebugLogEdit("redo", ""); }
void GraphExpHost::CmdReseed() {
	const int pathCount = CameraPathRef().Count();
	m_model.SeedFromMarkers(CameraPathRef().Markers());
	// Same as the enter seed: fresh keys have no handles, so a Smooth path must re-shape them or the
	// reseed silently downgrades the graph's view of the shot to Linear.
	if (CameraPathRef().GetInterp() == CameraPath::Interp::Bezier && !GraphExpModel::MarkersHaveCurves(CameraPathRef().Markers()))
		m_model.SetInterpAll(true, false);
	m_pathSeen = CameraPathRef().Markers();
	m_pathSeenValid = true;
	++m_viewEpoch; BumpRev();
	DebugLogEdit("reseed", "fromPathCount=%d", pathCount);
}

} // namespace Filmmaker
