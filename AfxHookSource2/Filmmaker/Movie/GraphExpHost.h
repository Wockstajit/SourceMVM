#pragma once

// GRAPH EXP HOST: the camera graph model's owner, with no UI of its own.
//
// It owns the GraphExpModel (per-channel keyframes + Bezier handles) next to the camera path it is
// seeded from, adopts path changes made elsewhere, bakes every graph edit back into the camera path,
// and flies the camera while a scrub or an edit needs it (the Drive flag, the TIMELINE dock's
// CAMERA PATH layer switch). CS2's native timeline (Ui/Host/ModelTimeline.cpp) shows and edits the
// curves through it.
//
// The model runs while either of two wants it: `mirv_filmmaker grapheditor model on` (ModelCommand)
// or the native timeline's Graph view (SetUiModel, once a frame from the native UI host). It needs a
// demo: when the demo really closes the model, the command flag is dropped, so the next demo seeds
// fresh.
//
// Main thread: RunFrame once a frame from Filmmaker::RunMainThreadFrame, after the native UI host
// (which sets the UI flag) and NativeDemoBar (whose debounced demo flag it reads). Every other call
// is main-thread too, except OwnsView and Drive, which the setup-view hook reads.

#include "CamMarkers.h"
#include "GraphExpModel.h"

#include <string>
#include <vector>

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker {

class GraphExpHost {
public:
	void RunFrame();

	// `grapheditor model on|off|toggle`.
	void SetModelCommand(bool v) { m_modelCmd = v; }
	bool ModelCommand() const { return m_modelCmd; }
	// The native timeline's Graph view is up (NativeUiHost.cpp, once a frame).
	void SetUiModel(bool v) { m_uiModel = v; }
	bool ModelActive() const { return m_modelCmd || m_uiModel; }
	// The model has entered (adopted the path) and is running this frame.
	bool ModelRunning() const { return m_running; }

	void SetDrive(bool v) { m_drive = v; }
	void ToggleDrive() { m_drive = !m_drive; }
	bool Drive() const { return m_drive; }
	// Read-only curves (keys + Bezier handles per channel).
	const GraphExpModel& Model() const { return m_model; }
	// Bumped on every model edit (a view gates its curve rebuild on it).
	unsigned Rev() const { return m_rev; }
	// Advances when a view should re-apply its suggested tick window (enter, reseed, clear, a fresh
	// seed, demo change).
	unsigned ViewEpoch() const { return m_viewEpoch; }
	// A debounced "a demo is loaded" (NativeDemoBar's reading: a demo_gototick seek is not a close).
	bool DemoLoaded() const;

	// View ownership while live-driving (read by main.cpp's setup-view hook, OR'd with the stable
	// path's owner).
	bool OwnsView() const;
	// A playhead drag flies the camera path: only while the path layer's AUTO is on.
	bool ScrubDrives() const;
	double PlayheadTick() const; // the SHARED cursor (Movie/TimelinePlayhead.h)

	// --- command surface (GraphEditorCommand.cpp) ---
	void CmdChannel(int ch, int op);          // op: 0 hide,1 show,2 solo,3 unsolo
	void CmdSelect(int ch, int id, bool add);
	void CmdSelectAll();
	void CmdSelectSet(const char* csv);       // "ch:id,ch:id,..." (drag-select result)
	void CmdSelectClear();
	void CmdEditBegin();                      // undo snapshot for the upcoming gesture
	void CmdMoveSelectedBy(double dTick, double dValue);
	void CmdMoveKeyAbs(int ch, int id, double tick, double value);
	void CmdSetValue(int ch, int id, double value);
	void CmdAddKey(int ch, double tick, double value);
	void CmdDeleteKey(int ch, int id);
	void CmdDeleteSelected();
	void CmdClear();
	void CmdSetHandle(int ch, int id, int side, double tx, double dv, bool reflect);
	void CmdClearHandles(int ch, int id);
	void CmdEase(int mode, bool selectedOnly); // 0 ease-in, 1 ease-out, 2 ease-in/out (selection or all)
	void CmdSetInterp(bool smooth, bool selectedOnly); // graph-wide (or selection) Smooth / Linear; graph-wide also sets CameraPath::Interp
	// Reshape the graph's handles to a path-side interp change (camtl interp) WITHOUT baking or
	// pushing undo. No-op on a never-seeded model (a sync there would bake zero keys over the path).
	void MirrorPathInterp(bool smooth);
	void CmdAlignSelection(int ch, int id);    // snap every selected key to (ch,id)'s tick (right-click Align)
	void CmdAlignSelectionToTick(double tick); // snap every selected key to an explicit tick
	void CmdAlignSelectionToPlayhead() { CmdAlignSelectionToTick(PlayheadTick()); }
	void CmdPlayhead(double tick, bool seek);
	void CmdUndo();
	void CmdRedo();
	void CmdReseed();                         // re-seed from the current stable path

	// One-line dump of the model and its gates for the mvm_debug log (`state.graph`, emitted by
	// MvmCommandTrace after any `mirv_filmmaker grapheditor ...`).
	std::string DebugStateLine() const;

private:
	void OnEnter();   // adopt path changes, sync drive mode, stop stable scrub only when graph has keys
	void OnExit();    // stop driving
	// Seed (empty model) or reconcile (kept model) from the camera path when its markers differ
	// from the last set this graph seeded from or baked. `why` names the caller in the log.
	// Returns true if the model changed.
	bool AdoptPathChanges(const char* why);
	void DriveCameraThisFrame();
	bool DrivingNow() const; // a playhead scrub or a key edit is in progress (the only times the graph flies the camera)
	void BumpRev() { ++m_rev; }
	// Project the graph model back into the stable camera path (CameraPath markers), so the camera
	// timeline / playback / sidecar always mirror the curves edited in the graph. Markers are baked
	// at the UNION of all channels' key ticks, each channel sampled at those ticks. Called from every
	// data-mutating command. One camera-path curve-undo entry is pushed per graph gesture (armed by
	// CmdEditBegin / internal BeginEdit callers).
	void SyncToCameraPath();
	// mvm_debug probe for a model mutation: formats `detail` and appends the resulting model shape.
	// No-op when the log is off. Drag-rate callers throttle at the call site.
	void DebugLogEdit(const char* op, const char* fmt, ...);

	GraphExpModel m_model;
	bool m_pathUndoPending = false; // arm one CameraPath curve-undo push for the next sync
	// The camera path's markers as of this graph's last seed or bake. Anything else that differs
	// from this changed the path behind the graph's back (see AdoptPathChanges).
	std::vector<CamMarker> m_pathSeen;
	bool m_pathSeenValid = false;
	uint64_t m_seenRebuildSeq = 0;
	int m_editDriveFrames = 0;    // frames left of "show the edit" drive after a bake
	bool m_releaseDrive = false;  // our playhead was released: keep flying the released tick until the world lands

	bool m_modelCmd = false;      // `grapheditor model on`
	bool m_uiModel = false;       // the native timeline's Graph view is up
	bool m_drive = true;          // live-drive the camera from the curves
	bool m_running = false;       // enter/exit edge detection of ModelActive

	unsigned m_rev = 0;
	unsigned m_viewEpoch = 0;
};

GraphExpHost& GraphExpHostRef();

// Console command entry: handles "mirv_filmmaker grapheditor ..." (GraphEditorCommand.cpp). argc/args/
// cmd are forwarded from FilmmakerCommand.cpp's dispatcher (ArgV(1) == "grapheditor").
void GraphEditor_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);

} // namespace Filmmaker
