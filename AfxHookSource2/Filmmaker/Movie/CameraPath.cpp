#include "CameraPath.h"

#include "PlaybackLoop.h"
#include "DemoScrub.h"
#include "../Render/RenderCommand.h"

#include "CameraBridge.h"
#include "TimelinePlayhead.h" // the ONE cursor shared with the graph editor
#include "FollowCamera.h"
#include "MovieMode.h"     // SetMode: the end of a playback gives CS2 its camera back
#include "../Config/FilmmakerSettingsStore.h" // editor.timeline.autopath: the layer's AUTO button
#include "../Filmmaker.h"            // PlayingDemoPath()
#include "../Demo/DemoProjectStore.h"
#include "CameraTracks.h"         // the other cameras and the cuts between them
#include "../Debug/MvmDebugLog.h" // MvmDebugLog_*
#include "../Cosmetics/CosmeticOverrideSystem.h" // SeekHoldActive: a restart's pause that is not the seek's
#include "../../MirvTime.h"

#include "../../../Shared/AfxConsole.h"

#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

// Engine pointer (same one MovieMode uses) for demo pause/seek during preview/scrub.
extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {
	bool DemoIsPlaying() {
		if (!g_pEngineToClient) return false;
		if (auto pDemo = g_pEngineToClient->GetDemoFile()) return pDemo->IsPlayingDemo();
		return false;
	}
	bool DemoIsPaused() {
		if (!g_pEngineToClient) return false;
		if (auto pDemo = g_pEngineToClient->GetDemoFile()) return pDemo->IsDemoPaused();
		return false;
	}
	void DemoCmd(const char* c) {
		if (g_pEngineToClient) g_pEngineToClient->ExecuteClientCmd(0, c, true);
	}
	double MarkerValue(const CamMarker& m, int c) {
		switch (c) {
		case 0: return m.x; case 1: return m.y; case 2: return m.z;
		case 3: return m.pitch; case 4: return m.yaw; case 5: return m.roll;
		default: return m.fov;
		}
	}
	bool AnyCurve(const CamMarkers& data) {
		for (int i = 0; i < data.Count(); ++i) if (data.At(i).HasCurve()) return true;
		return false;
	}
	// The graph's Smooth on the markers themselves: Catmull-Rom handles per channel
	// (GraphCurve::AutoTangent, the function GraphExpModel uses), on marker `only` or on all (-1).
	void AutoTangentMarkers(CamMarkers& data, int only) {
		const int n = data.Count();
		std::vector<double> ticks(n), values(n);
		for (int i = 0; i < n; ++i) ticks[i] = (double)data.At(i).tick;
		for (int c = 0; c < 7; ++c) {
			for (int i = 0; i < n; ++i) {
				values[i] = MarkerValue(data.At(i), c);
				if (i > 0 && GraphCurve::IsAngleChannel(c)) values[i] = GraphCurve::Unwrap(values[i - 1], values[i]);
			}
			for (int i = 0; i < n; ++i)
				if (only < 0 || i == only) GraphCurve::AutoTangent(ticks.data(), values.data(), n, i, data.At(i).in[c], data.At(i).out[c]);
		}
	}
}

CameraPath& CameraPathRef() {
	static CameraPath s_instance;
	return s_instance;
}

void CameraPath::MarkDirty() {
	m_dirty = true;
	m_saveAt = GetTickCount64() + 300;
	++m_pathRevision;
	++m_rebuildSeq;
}

void CameraPath::Flush() {
	if (m_dirty) {
		Save();
		m_dirty = false;
		m_saveAt = 0;
	}
}

// --- name / read helpers ---

const char* CameraPath::SpeedModeName() const {
	switch (m_speedMode) {
	case SpeedMode::Constant: return "Constant";
	case SpeedMode::PerSegment: return "Per-Segment";
	default: return "Manual";
	}
}
const char* CameraPath::TimingName() const { return m_timing == Timing::Freeze ? "Freeze" : "Live"; }
// "Bezier" is the natural-cubic mode; the UI label is "Smooth" (no draggable handles).
const char* CameraPath::InterpName() const { return m_interp == Interp::Bezier ? "Smooth" : "Linear"; }

// The cubic needs three markers to bend at all (CamPathEval::Rebuild). A two-marker
// Smooth path still eases its timing, so it is not simply Linear -- the name stays
// Smooth and this flag is what the UI dims to say "no curve until a third key".
bool CameraPath::InterpDegraded() const {
	return m_interp == Interp::Bezier && m_data.Count() < 3;
}
const char* CameraPath::EffectiveInterpName() const {
	return InterpName();
}
const char* CameraPath::ModeName() const {
	switch (GetMode()) {
	case Mode::Reposition: return "Reposition";
	case Mode::PreviewArmed: return "PreviewArmed";
	case Mode::PreviewPlaying: return "PreviewPlaying";
	default: return "Editing";
	}
}

bool CameraPath::PreviewHudHidden() const {
	Mode m = GetMode();
	// Only the user's Tab toggle hides HUD. Playing the path by itself must not hide
	// the HUD, and editor/timeline auto-play must keep the editor visible.
	return m_hudHidden && (m == Mode::PreviewArmed || (m == Mode::PreviewPlaying && !m_editorPlay));
}

int CameraPath::FirstPathTick() const {
	return m_data.Empty() ? 0 : m_data.Front().tick;
}

int CameraPath::LastPathTick() const {
	return m_data.Empty() ? 0 : m_data.Back().tick;
}

int CameraPath::PlayFirstTick() const {
	int first = 0, last = 0;
	if (m_timing == Timing::Live && CameraTracks_ProgramRange(first, last)) return first;
	return FirstPathTick();
}

int CameraPath::PlayLastTick() const {
	int first = 0, last = 0;
	if (m_timing == Timing::Live && CameraTracks_ProgramRange(first, last)) return last;
	return LastPathTick();
}

bool CameraPath::CanPlayPath() const {
	return (m_timing == Timing::Live && CameraTracks_ProgramActive()) || m_data.Count() >= 2;
}

bool CameraPath::PathPoseAtTick(double tick, double out[7]) const {
	CamPathEval::Pose p;
	if (m_timing == Timing::Live && CameraTracks_ProgramActive()) {
		if (!CameraTracks_ProgramPose(tick, p)) return false;
		out[0] = p.x; out[1] = p.y; out[2] = p.z;
		out[3] = p.pitch; out[4] = p.yaw; out[5] = p.roll; out[6] = p.fov;
		return true;
	}
	return EvalPoseAtTick(tick, out);
}

bool CameraPath::LoadPathPayload(const std::string& payload) {
	m_curveUndo.clear(); m_curveRedo.clear();
	PathSettings st; // a new camera starts from the defaults
	int sel = -1;
	bool ok = true;
	if (payload.empty()) {
		m_data.DeleteAll();
	} else {
		st = MakeSettings();
		ok = m_data.Parse(payload, st, sel);
	}
	if (ok) {
		m_speedMode = (SpeedMode)st.speedMode;
		m_timing = (Timing)st.timing;
		m_interp = (Interp)st.interp;
		m_constSpeed = st.constSpeed;
		m_autoSnap = st.autoSnap;
	}
	RebuildCamPath();
	EnsureDrawState();
	MarkDirty(); // the campath section holds the edited camera: it is this one now
	return ok;
}

void CameraPath::StopForTrackSwitch() {
	EndCurveValueEdit();
	if (GetMode() != Mode::Editing || m_play.Playing()) StopPreview();
	if (m_play.Scrubbing()) StopScrub();
	m_editorPoseHoldFrames = 0;
}

int CameraPath::ClampToPathTick(int tick) const {
	if (!HasPathRange())
		return tick < 0 ? 0 : tick;
	const int first = FirstPathTick();
	const int last = LastPathTick();
	if (tick < first) return first;
	if (tick > last) return last;
	return tick;
}

float CameraPath::SelectedSpeedMul() const {
	int sel = m_data.Selected();
	if (!m_data.ValidIndex(sel)) return 1.0f;
	return m_data.At(sel).speedMul;
}

PathSettings CameraPath::MakeSettings() const {
	PathSettings s;
	s.speedMode = (int)m_speedMode;
	s.timing = (int)m_timing;
	s.interp = (int)m_interp;
	s.constSpeed = m_constSpeed;
	s.autoSnap = m_autoSnap;
	return s;
}

CamPlayback::Context CameraPath::MakeContext() const {
	CamPlayback::Context c;
	c.timing = (int)m_timing;
	c.speedMode = (int)m_speedMode;
	c.interpName = InterpName();
	c.speedModeName = SpeedModeName();
	c.constSpeed = m_constSpeed;
	c.debug = m_debug;
	int first = 0, last = 0;
	if (m_timing == Timing::Live && CameraTracks_ProgramRange(first, last)) {
		c.programPose = &CameraTracks_ProgramPose;
		c.programFirst = first;
		c.programLast = last;
	}
	return c;
}

// True while the dolly is actively driving the final view: PreviewPlaying + playing AND
// free cam engaged. The free-cam requirement keeps range-gated playpath honest -- it
// releases free cam outside the marker range, so OwnsView() is false there (the normal
// demo view is kept); inside the range (free cam on) the dolly owns the view.
bool CameraPath::OwnsView() const {
	return GetMode() == Mode::PreviewPlaying && m_play.Playing()
		&& CameraBridge_GetFreeCamEnabled();
}

// --- internal frame helpers ---

void CameraPath::RebuildCamPath() {
	++m_rebuildSeq;
	m_eval.Rebuild(m_data, MakeSettings());
	// The revision moves only when the path now FLIES differently: the pose at every key and every
	// segment's middle tick. Entering a scrub rebuilds an unchanged path, and counting that as an
	// edit dropped the whole scrub frame cache on every new drag (measured 2026-10-16: a click
	// halfway kept 26 frames below it, the drag back dropped them all and restored instead).
	{
		uint64_t h = 0xcbf29ce484222325ull;
		auto mix = [&h](double v) {
			const long long q = (long long)std::llround(v * 1000.0);
			h = (h ^ (uint64_t)q) * 0x100000001b3ull;
		};
		mix((double)m_data.Count());
		for (int i = 0; i < m_data.Count(); ++i) {
			const int t0 = m_data.At(i).tick;
			double ticks[2] = { (double)t0, -1.0 };
			if (i + 1 < m_data.Count()) ticks[1] = 0.5 * (t0 + m_data.At(i + 1).tick);
			for (double t : ticks) {
				if (t < 0.0) continue;
				double p[7];
				mix(t);
				if (EvalPoseAtTick(t, p)) for (double v : p) mix(v);
			}
		}
		if (h != m_pathFingerprint) {
			m_pathFingerprint = h;
			++m_pathRevision;
		}
	}
	// What the camera will fly after this rebuild: whether it follows the graph's curves and the
	// pose at each segment's middle tick -- where a handle edit shows (a key's own tick does not
	// move). Graph drags rebuild at drag rate, so this samples unless the mode or count changed.
	if (MvmDebugLog_Active()) {
		static unsigned s_n = 0;
		static int s_lastCount = -1, s_lastCurves = -1;
		const int curves = m_eval.FollowsCurves() ? 1 : 0;
		const bool structural = m_data.Count() != s_lastCount || curves != s_lastCurves;
		s_lastCount = m_data.Count(); s_lastCurves = curves;
		if (structural || (s_n++ % 8) == 0) {
			std::ostringstream mids;
			for (int i = 0; i + 1 < m_data.Count() && i < 4; ++i) {
				const double mid = 0.5 * (m_data.At(i).tick + m_data.At(i + 1).tick);
				const CamPathEval::Pose p = m_eval.EvalAtTick(m_data, mid);
				char buf[160];
				std::snprintf(buf, sizeof(buf), " mid%d@%.1f=%.2f,%.2f,%.2f/%.2f,%.2f/%.2f",
					i, mid, p.x, p.y, p.z, p.pitch, p.yaw, p.fov);
				mids << buf;
			}
			MvmDebugLog_Linef("path.curves", "markers=%d curves=%d interp=%s%s",
				m_data.Count(), curves, InterpName(), mids.str().c_str());
		}
	}
}

void CameraPath::EnsureDrawState() {
	// Show in-world path visuals while editing, but hide them while any live camera owns the
	// shot. Master m_Draw gates the shared drawer, so this removes path gizmos for path playback
	// and for Follow/Attach live previews.
	//
	// The follow-target highlight rides the same pass, so a selected target is a second reason to
	// run it -- asked for here rather than set directly by the follow code, because this function
	// only writes m_Draw on a change and anything writing it behind that cache stays stuck. Both
	// gates below still apply: an editing aid has no business in a playing shot or a live preview.
	const bool wantHighlight = FollowCameraRef().WantsTargetHighlight();
	bool want = (!m_data.Empty() || wantHighlight) && GetMode() != Mode::PreviewPlaying && !FollowCameraRef().OwnsView();
	if (want != m_drawOn) {
		CameraBridge_SetPathDrawEnabled(want);
		m_drawOn = want;
	}
}

void CameraPath::SyncDrawerStyle() {
	const bool hasData = !m_data.Empty();
	const bool freeze = (m_timing == Timing::Freeze);
	const int hov = m_hovered.load();
	if (!m_drawerStyleInit || hasData != m_lastDrawerHasData || freeze != m_lastDrawerFreeze || hov != m_lastDrawerHover) {
		m_drawerStyleInit = true;
		m_lastDrawerHasData = hasData;
		m_lastDrawerFreeze = freeze;
		m_lastDrawerHover = hov;
		CameraBridge_SetMarkerStyle(hasData, freeze, hov);
	}
	// The playhead's place on the path: shown inside its keys (the drawer hides it with the rest of
	// the path's markers while a path plays). Skip evaluation when hidden or stationary on same rev.
	if (!m_drawOn || !HasPathRange()) {
		if (!m_lastHeadInit || m_lastHeadOn) {
			m_lastHeadInit = true;
			m_lastHeadOn = false;
			CameraBridge_SetPathHead(false, 0, 0, 0);
		}
		m_lastHeadRev = 0; // shown again on the same tick (a Freeze path played): publish it again
		return;
	}
	const double tick = TimelinePlayhead_Tick();
	if (m_lastHeadInit && tick == m_lastHeadTick && m_pathRevision == m_lastHeadRev)
		return;
	m_lastHeadInit = true;
	m_lastHeadTick = tick;
	m_lastHeadRev = m_pathRevision;
	double pose[7];
	const bool head = tick >= FirstPathTick() && tick <= LastPathTick() && EvalPoseAtTick(tick, pose);
	m_lastHeadOn = head;
	CameraBridge_SetPathHead(head, head ? pose[0] : 0, head ? pose[1] : 0, head ? pose[2] : 0);
}

double CameraPath::NowSec() {
	LARGE_INTEGER freq, now;
	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&now);
	return (double)now.QuadPart / (double)freq.QuadPart;
}

void CameraPath::Notify(const char* msg) {
	m_notice = msg ? msg : "";
	m_noticeExpireSec = NowSec() + 3.5;
}

const char* CameraPath::Notice() const { return m_notice.c_str(); }

void CameraPath::PushPose(const CamMarker& m) {
	CameraBridge_SetCameraPose(m.x, m.y, m.z, m.pitch, m.yaw, m.roll, m.fov);
}

void CameraPath::SeekDemoTick(int tick) {
	if (tick < 0) tick = 0;
	DemoScrub_Cancel();
	std::ostringstream oss;
	oss << "demo_gototick " << tick;
	DemoCmd(oss.str().c_str());
}

void CameraPath::HoldEditorAtMarker(int index) {
	if (!m_data.ValidIndex(index))
		return;
	const CamMarker& marker = m_data.At(index);
	m_data.SetSelected(index);
	CameraBridge_SetFreeCamEnabled(true);
	PushPose(marker);
	m_editorPoseHoldFrames = 4;
	if (m_data.Count() >= 2) {
		m_play.BeginScrub(marker.tick);
		// Hold the pose only while the seek to this key lands, then hand the free cam back -- the
		// same handshake SelectForEditor uses. Without it the end of every playback left a scrub
		// that pushed the last key's pose every frame forever: the "stuck in the cam path view"
		// report, escapable only by a camera switch that turned free cam off.
		// Freeze timing never moves the world to the key, so wait for the tick it is on instead of
		// one it will not reach.
		int releaseTick = marker.tick;
		int nowTick = -1;
		if (m_timing == Timing::Freeze && g_MirvTime.GetCurrentDemoTick(nowTick))
			releaseTick = nowTick;
		ArmScrubRelease(releaseTick);
	}
}

// End of the path with LOOP on: rewind to the first marker and play the dolly again.
//
// Deliberately NOT the tick loop. A camera path already knows its own range -- the markers ARE
// the range -- so looping it means replaying the path, not seeking to some separately-set
// region. PlaybackLoop stands down entirely while a path is playing for the same reason: two
// things seeking the same playhead would fight, and the dolly is the one that owns the shot.
void CameraPath::RestartPathPlayback() {
	const int firstTick = PlayFirstTick();
	m_play.EndScrub();
	if (m_timing == Timing::Live && firstTick >= 0) {
		SeekDemoTick(firstTick);
		// The seek auto-pauses; resume, and hold the guard open long enough to outlast it (the
		// same reason PlayPath sets it).
		DemoCmd("demo_resume");
		m_liveResumeGuard = 120;
	}
	m_play.StartPlay(m_eval.Duration(), /*rangeGated*/ m_timing == Timing::Live);
	SetMode(Mode::PreviewPlaying, "RestartPathPlayback");
}

void CameraPath::FinishPlaybackAtLastKey() {
	const bool program = ProgramLive();
	const int lastTick = PlayLastTick();
	if (m_timing == Timing::Live) {
		// Land on the last key the way a timeline release does (DemoScrub: restore 8 ticks short,
		// play in, pause), not with a bare demo_gototick. On a keyframed copy the key's tick has its
		// own snapshot, and a bare seek showed that restore as the final frame: players in bind pose
		// (2026-10-16). The scrub also pauses the demo (demo_pause toggles, so it is not sent here)
		// and holds the preview on the last played frame while it lands.
		m_liveResumeGuard = 0;
		DemoScrub_Release((double)lastTick, false);
	}
	StopPreview();
	// The cut edit ends on the camera live there: that is the one to edit next.
	if (program) CameraTracks_EditTrackAt(lastTick);
	const int lastIndex = m_data.Count() - 1;
	if (program && (lastIndex < 0 || m_data.At(lastIndex).tick != lastTick)) {
		// It ends on a cut past that camera's last key: no key sits where the demo lands, so the view goes
		// straight back to CS2's camera instead of waiting on a key tick it never reaches.
		if (lastIndex >= 0) m_data.SetSelected(lastIndex);
		HandBackAtLastKey();
		return;
	}
	HoldEditorAtMarker(lastIndex);
	// Once the last key has landed, the view goes back to CS2's own camera (HandBackAtLastKey).
	m_handBackOnRelease = m_scrubReleasePending;
}

// The path has played to its end and the demo sits on the last key: CS2's own camera takes the view
// back, so CS2's look-around and movement work again. Leaving our free cam parked on the last key
// left users stuck in the path's camera with no mouse control (2026-10-17). The camera CS2 was
// showing is re-applied, the same restore closing the Camera Editor does. CS2 cannot be placed at
// the last key instead: `spec_goto` turns its roaming camera but leaves the position where it was
// (measured 2026-10-17, paused and playing). A render job or the follow camera drives the view
// itself, so neither is touched.
void CameraPath::HandBackAtLastKey() {
	if (Render_IsJobActive() || FollowCameraRef().OwnsView())
		return;
	MovieModeRef().SetMode(MovieModeRef().GetMode());
	advancedfx::Message("[campath] end of path: the view is back on CS2's own camera (%s).\n", MovieModeRef().ModeName());
}

// --- AUTO: follow the path while the timeline plays through it ---
//
// The camera path layer's AUTO button (`camtl autopath`, saved as editor.timeline.autopath, on by
// default). While the Camera Editor or the TIMELINE dock is up and the demo plays in Live timing, the
// view follows the path once the playhead is inside its keys: the range-gated playback the timeline's Play uses,
// whose gate hands the view back before the first key. At the last key the view goes back to CS2's
// camera and the demo plays on. Space no longer starts a path preview (user request 2026-10-17);
// J still plays the path, AUTO or not.

void CameraPath::SetMode(Mode m, const char* why) {
	const Mode was = (Mode)m_mode.exchange((int)m);
	// A playback AUTO started that someone else ends: who, at which tick (campath.mode).
	if (m_autoPlaying && was == Mode::PreviewPlaying && m != Mode::PreviewPlaying && MvmDebugLog_Active()) {
		int tick = -1;
		g_MirvTime.GetCurrentDemoTick(tick);
		MvmDebugLog_Linef("campath.mode", "AUTO playback left PreviewPlaying for %d by %s at tick %d (scrub=%d pending=%d paused=%d)",
			(int)m, why ? why : "?", tick, m_play.Scrubbing() ? 1 : 0, PlaybackPending() ? 1 : 0, DemoIsPaused() ? 1 : 0);
	}
}

bool CameraPath::AutoWaiting() const {
	return m_autoPlaying && GetMode() == Mode::PreviewPlaying && !CameraBridge_GetFreeCamEnabled();
}

bool CameraPath_AutoPath() { return FilmmakerSettings_UiBool("editor.timeline.autopath", true); }
void CameraPath_SetAutoPath(bool on) { FilmmakerSettings_SetUi("editor.timeline.autopath", on ? "1" : "0"); }
bool CameraPath_PauseAfterCapture() { return FilmmakerSettings_UiBool("editor.timeline.pauseaftercapture", false); }
void CameraPath_SetPauseAfterCapture(bool on) { FilmmakerSettings_SetUi("editor.timeline.pauseaftercapture", on ? "1" : "0"); }

namespace {
// demo_pause toggles, so it is only sent while the demo is actually playing.
void PauseAfterCaptureIfAsked() {
	if (!CameraPath_PauseAfterCapture() || !DemoIsPlaying() || DemoIsPaused()) return;
	DemoCmd("demo_pause");
	if (MvmDebugLog_Active()) MvmDebugLog_LinefAlways("campath.capture", "pause after capture: demo paused");
}
} // namespace

void CameraPath::EndAutoPath(const char* why) {
	if (!m_autoPlaying) return;
	m_autoPlaying = false;
	m_play.Stop();
	m_liveResumeGuard = 0;
	SetMode(Mode::Editing, "EndAutoPath");
	HandBackAtLastKey();
	if (MvmDebugLog_Active()) MvmDebugLog_Linef("campath.auto", "end (%s): the view is CS2's again", why);
}

// AUTO off and the demo plays through the path: the view stays on CS2's camera (or a parked free cam)
// on purpose, but to someone who just made a path it reads as a path that does not play. Say how to
// watch it, once per demo.
void CameraPath::HintWhenPathIsNotPlaying() {
	// AUTO only follows with the editor up, in Live timing (RunAutoPath).
	const bool autoFollows = CameraPath_AutoPath() && CameraEditor_Active() && m_timing == Timing::Live;
	if (m_pathHintShown || autoFollows || !CanPlayPath() || GetMode() != Mode::Editing
		|| m_play.Scrubbing() || PlaybackPending() || !DemoIsPlaying() || DemoIsPaused()
		|| Render_IsJobActive() || FollowCameraRef().OwnsView())
		return;
	int tick = -1;
	if (!g_MirvTime.GetCurrentDemoTick(tick) || tick < PlayFirstTick() || tick > PlayLastTick())
		return;
	m_pathHintShown = true;
	if (CameraPath_AutoPath())
		Notify("The demo is playing, not your camera path. Press J to play the path from its first key, or open the Camera Editor so it follows by itself.");
	else
		Notify("The demo is playing, not your camera path. Press J to play the path from its first key, or turn on AUTO in the TIMELINE dock.");
	m_noticeExpireSec = NowSec() + 7.0; // two sentences to read while the shot plays
	if (MvmDebugLog_Active()) MvmDebugLog_LinefAlways("campath.hint", "demo playing through the path at tick %d, not following it (AUTO %d)", tick, CameraPath_AutoPath() ? 1 : 0);
}

void CameraPath::RunAutoPath() {
	// The user stopped a path inside its keys (J, Esc, flying, the wheel). With the demo still playing
	// AUTO would take the view straight back, so it waits for a pause or for the playhead to leave.
	if (m_autoStandDown) {
		// A real pause only: the cosmetics seek hold pauses the demo by itself shortly after a landing,
		// and reading that as the user's pause let AUTO take the view back right after a J stop.
		if (DemoIsPaused() && !CosmeticsRef().SeekHoldActive()) ++m_autoStandDownPausedFrames;
		else m_autoStandDownPausedFrames = 0;
		int standTick = -1;
		if (!DemoIsPlaying() || m_autoStandDownPausedFrames >= 10 || !g_MirvTime.GetCurrentDemoTick(standTick)
			|| standTick < PlayFirstTick() || standTick >= PlayLastTick()) {
			m_autoStandDown = false;
			m_autoStandDownPausedFrames = 0;
		} else {
			return;
		}
	}
	const bool want = CameraPath_AutoPath() && CameraEditor_Active() && m_timing == Timing::Live
		&& CanPlayPath() && DemoIsPlaying() && !DemoIsPaused() && !Render_IsJobActive()
		&& !FollowCameraRef().OwnsView();
	if (m_autoPlaying) {
		// J, Esc, a pause or a seek ended it: that playback is not AUTO's any more.
		if (GetMode() != Mode::PreviewPlaying) { m_autoPlaying = false; return; }
		if (!want) EndAutoPath(!CameraPath_AutoPath() ? "AUTO off" : !CameraEditor_Active() ? "the editor closed"
			: m_timing != Timing::Live ? "Freeze timing" : !CanPlayPath() ? "under two camera keys"
			: !DemoIsPlaying() ? "the demo stopped" : DemoIsPaused() ? "the demo paused"
			: Render_IsJobActive() ? "a render started" : "the Follow Camera owns the view");
		return;
	}
	if (!want || GetMode() != Mode::Editing || m_play.Scrubbing() || PlaybackPending()) return;
	int tick = -1;
	// Inside the keys only. Starting earlier would take a free cam away from someone flying ahead of
	// the path while the demo plays.
	if (!g_MirvTime.GetCurrentDemoTick(tick) || tick < PlayFirstTick() || tick >= PlayLastTick()) return;
	RebuildCamPath();
	if (!ProgramLive() && !m_eval.CanEval()) return; // the cut edit flies the other cameras' own splines
	m_hudHidden = false;
	m_editorPlay = false;
	m_timelinePlayPending = false;
	m_play.StartPlay(m_eval.Duration(), /*rangeGated*/ true);
	SetMode(Mode::PreviewPlaying, "RunAutoPath");
	m_autoPlaying = true;
	if (MvmDebugLog_Active())
		MvmDebugLog_Linef("campath.auto", "start at tick %d: the view follows the path inside %d..%d%s", tick, PlayFirstTick(), PlayLastTick(),
			ProgramLive() ? " (the cut edit)" : "");
}

// --- editing actions ---

void CameraPath::PlaceMarker() {
	CamMarker m;
	double o[3], a[3], fov;
	CameraBridge_GetCurrentCamera(o, a, fov);
	m.x = o[0]; m.y = o[1]; m.z = o[2];
	m.pitch = a[0]; m.yaw = a[1]; m.roll = a[2]; m.fov = fov;
	int tick = 0; if (g_MirvTime.GetCurrentDemoTick(tick)) m.tick = tick;
	double dt = 0.0; if (g_MirvTime.GetCurrentDemoTime(dt)) m.time = dt;
	m.speedMul = 1.0f; m.ease = Ease::None;

	// ONE MARKER PER TICK. A second marker on a tick that already has one is a zero-length segment
	// the path cannot time, and the graph -- which keys by tick -- merges the two on its next bake,
	// so the timeline and the graph stopped agreeing about how many cameras there are. Placing on
	// an occupied tick re-poses that marker instead, keeping its speed and easing.
	for (int i = 0; i < m_data.Count(); ++i) {
		CamMarker& existing = m_data.At(i);
		if (existing.tick != m.tick) continue;
		PushCurveUndo(); // re-posing is an edit like any other: Ctrl+Z puts the old pose back
		existing.x = m.x; existing.y = m.y; existing.z = m.z;
		existing.pitch = m.pitch; existing.yaw = m.yaw; existing.roll = m.roll; existing.fov = m.fov;
		m_data.SetSelected(i);
		RebuildCamPath();
		MarkDirty();
		advancedfx::Message("[campath] marker #%d re-posed @ tick %d (%.1f %.1f %.1f) fov %.1f -- one marker per tick.\n",
			i, m.tick, m.x, m.y, m.z, m.fov);
		PauseAfterCaptureIfAsked();
		return;
	}

	const bool curves = AnyCurve(m_data);
	PushCurveUndo();
	int idx = m_data.Add(m);
	// On a path that follows the graph's curves, a new Smooth marker gets the graph's Smooth
	// handles too, so it joins the curve instead of making a corner. Its neighbours keep theirs.
	if (curves && m_interp == Interp::Bezier) AutoTangentMarkers(m_data, idx);
	RebuildCamPath();
	EnsureDrawState();
	MarkDirty();
	advancedfx::Message("[campath] marker #%d placed @ tick %d (%.1f %.1f %.1f) fov %.1f.\n",
		idx, m.tick, m.x, m.y, m.z, m.fov);
	PauseAfterCaptureIfAsked();
}

int CameraPath::PlaceMarkerAt(int tick, double x, double y, double z, double pitch, double yaw, double fov) {
	CamMarker m;
	m.x = x; m.y = y; m.z = z;
	m.pitch = pitch; m.yaw = yaw; m.roll = 0.0; m.fov = fov;
	m.tick = tick;
	m.time = tick * (double)g_MirvTime.interval_per_tick_get();
	m.speedMul = 1.0f; m.ease = Ease::None;

	PushCurveUndo();
	int idx = m_data.Add(m);
	RebuildCamPath();
	EnsureDrawState();
	MarkDirty();
	advancedfx::Message("[campath] marker #%d placed @ tick %d (%.1f %.1f %.1f) fov %.1f.\n",
		idx, m.tick, m.x, m.y, m.z, m.fov);
	return idx;
}

void CameraPath::DeleteIndex(int index) {
	if (!m_data.ValidIndex(index)) {
		advancedfx::Message("[campath] delete: no marker #%d.\n", index);
		return;
	}
	PushCurveUndo();
	m_data.DeleteIndex(index);
	if (m_data.Empty()) m_menuOpen = false;
	RebuildCamPath();
	EnsureDrawState();
	MarkDirty();
	advancedfx::Message("[campath] marker #%d deleted (%d left).\n", index, Count());
}

void CameraPath::DeleteAll(bool confirmed) {
	if (!confirmed) {
		advancedfx::Message("[campath] deleteall: pass 'confirm' to clear all markers.\n");
		return;
	}
	int c = Count();
	if (c > 0) PushCurveUndo(); // a cleared path can be brought back with Ctrl+Z
	m_data.DeleteAll();
	m_menuOpen = false;
	m_play.Stop();
	SetMode(Mode::Editing, "DeleteAll");
	RebuildCamPath();
	EnsureDrawState();
	MarkDirty();
	advancedfx::Message("[campath] all markers deleted (%d).\n", c);
}

void CameraPath::SelectIndex(int index, bool teleport) {
	if (m_data.Empty()) return;
	m_data.SetSelected(index);
	int sel = m_data.Selected();
	// Only move the viewer to the marker when Auto-Snap is on.
	if (teleport && m_autoSnap) {
		CameraBridge_SetFreeCamEnabled(true);
		PushPose(m_data.At(sel));
	}
	advancedfx::Message("[campath] selected marker #%d%s.\n", sel,
		(teleport && !m_autoSnap) ? " (auto-snap off, viewer not moved)" : "");
}

void CameraPath::SelectDelta(int delta) {
	if (m_data.Empty()) return;
	int base = (m_data.Selected() < 0) ? 0 : m_data.Selected();
	SelectIndex(base + delta, /*teleport*/ true);
}

void CameraPath::SelectForEditor(int index) {
	if (m_data.Empty()) return;
	EndCurveValueEdit();
	m_timelinePlayPending = false;
	m_editorPlayPending = false;
	m_editorPlay = false;
	SetMode(Mode::Editing, "SelectForEditor");
	m_data.SetSelected(index);
	const CamMarker& marker = m_data.At(m_data.Selected());

	// The editor always navigates to the selected camera, independent of the optional
	// marker-menu Auto-Snap setting.
	CameraBridge_SetFreeCamEnabled(true);
	// Through the scrub controller, not a raw demo_gototick: a forward gototick on a paused demo
	// never runs, so clicking a diamond right of the playhead did not move the world.
	DemoScrub_Release(marker.tick, /*resume*/ false);
	PushPose(marker);
	m_editorPoseHoldFrames = 4;

	// Rebuilding invalidates the drawer's cached trajectory/keyframes. This prevents a
	// stale camera-path draw packet from surviving an editor jump until the view moves.
	RebuildCamPath();
	CameraBridge_SetPathDrawEnabled(true);
	m_drawOn = true;

	if (m_data.Count() >= 2) {
		m_play.BeginScrub(marker.tick);
		// Hold the pose only while the seek above settles, then hand the free cam back --
		// selecting a marker must not pin the viewport to that key indefinitely.
		ArmScrubRelease(marker.tick);
	} else {
		m_play.Stop();
		m_scrubReleasePending = false;
	}

	advancedfx::Message("[campath] editor selected camera #%d @ tick %d.\n",
		m_data.Selected(), marker.tick);
}

void CameraPath::SelectEditorDelta(int delta) {
	if (m_data.Empty()) return;
	int base = m_data.Selected() < 0 ? 0 : m_data.Selected();
	int next = base + delta;
	if (next < 0) next = 0;
	if (next >= m_data.Count()) next = m_data.Count() - 1;
	SelectForEditor(next);
}

void CameraPath::OpenMenu(int index) {
	if (m_data.Empty()) return;
	SetMode(Mode::Editing, "OpenMenu");
	SelectIndex(index, /*teleport*/ false);
	CameraBridge_SetFreeCamEnabled(true);
	m_menuOpen = true;
	EnsureDrawState();
	advancedfx::Message("[campath] edit menu open for marker #%d.\n", m_data.Selected());
}

void CameraPath::CloseMenu() { m_menuOpen = false; }

// --- settings ---

void CameraPath::SetSpeedMode(SpeedMode m) { m_speedMode = m; RebuildCamPath(); MarkDirty(); advancedfx::Message("[campath] speed mode -> %s.\n", SpeedModeName()); }
void CameraPath::SetTiming(Timing t) { m_timing = t; MarkDirty(); advancedfx::Message("[campath] timing -> %s (all cameras).\n", TimingName()); }
void CameraPath::SetInterp(Interp i) {
	m_interp = i;
	// A path that follows the graph's curves takes the mode as a reshape of those curves, the way
	// the graph's own Smooth/Linear does: Smooth puts Catmull-Rom handles on every marker, Linear
	// clears them (and the path flies straight segments again). A path the graph never shaped
	// keeps the spline it always had.
	if (AnyCurve(m_data)) {
		if (i == Interp::Bezier) {
			AutoTangentMarkers(m_data, -1);
		} else {
			for (int k = 0; k < m_data.Count(); ++k)
				for (int c = 0; c < 7; ++c) { m_data.At(k).in[c] = GraphCurve::Handle(); m_data.At(k).out[c] = GraphCurve::Handle(); }
		}
	}
	RebuildCamPath(); MarkDirty(); advancedfx::Message("[campath] interpolation -> %s.\n", InterpName());
}
void CameraPath::CycleSpeedMode() { SetSpeedMode((SpeedMode)(((int)m_speedMode + 1) % 3)); }
void CameraPath::ToggleTiming() { SetTiming(m_timing == Timing::Live ? Timing::Freeze : Timing::Live); }
void CameraPath::CycleInterp() { SetInterp(m_interp == Interp::Linear ? Interp::Bezier : Interp::Linear); }

void CameraPath::SetSelectedSpeedMul(float mul) {
	int sel = m_data.Selected();
	if (!m_data.ValidIndex(sel)) return;
	if (m_data.SelectedIsLast()) {
		Notify("The last camera key has no speed of its own.");
		advancedfx::Message("[campath] marker #%d is the last marker: no outgoing segment.\n", sel);
		return;
	}
	if (mul < 0.2f) mul = 0.2f; else if (mul > 1.0f) mul = 1.0f;
	if (m_data.At(sel).speedMul == mul) return;
	PushCurveUndo();
	m_data.At(sel).speedMul = mul;
	RebuildCamPath();
	MarkDirty();
	advancedfx::Message("[campath] marker #%d outgoing segment speed x%.2f.\n", sel, mul);
}

void CameraPath::SetConstSpeed(float mul) {
	if (mul < 0.2f) mul = 0.2f; else if (mul > 1.0f) mul = 1.0f;
	m_constSpeed = mul;
	RebuildCamPath();
	MarkDirty();
	advancedfx::Message("[campath] constant speed x%.2f (whole path).\n", m_constSpeed);
}

void CameraPath::CycleConstSpeed() {
	// 1.0 -> 0.8 -> 0.5 -> 0.2 -> 1.0
	float next;
	if (m_constSpeed > 0.9f) next = 0.8f;
	else if (m_constSpeed > 0.65f) next = 0.5f;
	else if (m_constSpeed > 0.35f) next = 0.2f;
	else next = 1.0f;
	SetConstSpeed(next);
}

void CameraPath::SetAutoSnap(bool on) {
	m_autoSnap = on;
	MarkDirty();
	advancedfx::Message("[campath] auto-snap to selected camera -> %s.\n", on ? "ON" : "OFF");
}
void CameraPath::ToggleAutoSnap() { SetAutoSnap(!m_autoSnap); }

// --- reposition ---

void CameraPath::BeginReposition() {
	int sel = m_data.Selected();
	if (!m_data.ValidIndex(sel)) {
		advancedfx::Message("[campath] reposition: select/aim at a marker first.\n");
		return;
	}
	// Seek the demo to the selected marker's tick FIRST, so you reposition the camera at
	// the exact moment it is supposed to be placed (issue: reposition didn't seek).
	SeekDemoTick(m_data.At(sel).tick);
	m_menuOpen = false;
	CameraBridge_SetFreeCamEnabled(true);
	if (CameraEditor_Active())
		CameraEditor_SetCursorMode(false);
	SetMode(Mode::Reposition, "BeginReposition");
	advancedfx::Message("[campath] repositioning marker #%d @ tick %d: move + left-click to place (Esc cancels).\n",
		sel, m_data.At(sel).tick);
}

void CameraPath::PlaceReposition() {
	if (GetMode() != Mode::Reposition) return;
	int sel = m_data.Selected();
	if (!m_data.ValidIndex(sel)) { SetMode(Mode::Editing, "PlaceReposition"); return; }
	CamMarker& m = m_data.At(sel);
	double o[3], a[3], fov;
	CameraBridge_GetCurrentCamera(o, a, fov);
	m.x = o[0]; m.y = o[1]; m.z = o[2];
	m.pitch = a[0]; m.yaw = a[1]; m.roll = a[2]; m.fov = fov;
	int tick = 0; if (g_MirvTime.GetCurrentDemoTick(tick)) m.tick = tick;
	double dt = 0.0; if (g_MirvTime.GetCurrentDemoTime(dt)) m.time = dt;
	RebuildCamPath();
	MarkDirty();
	SetMode(Mode::Editing, "PlaceReposition");
	if (CameraEditor_Active())
		CameraEditor_SetCursorMode(true);
	advancedfx::Message("[campath] marker #%d repositioned @ tick %d (%.1f %.1f %.1f).\n",
		sel, m.tick, m.x, m.y, m.z);
}

void CameraPath::CancelReposition() {
	if (GetMode() != Mode::Reposition) return;
	SetMode(Mode::Editing, "CancelReposition");
	if (CameraEditor_Active())
		CameraEditor_SetCursorMode(true);
	advancedfx::Message("[campath] reposition cancelled.\n");
}

// --- camera-path playback ---

// Playing the cuts while the camera being edited has no path of its own: edit the camera the cut edit
// opens on, so every playback check below (two keys, a built spline) holds.
void CameraPath::PrepareProgram() {
	if (ProgramLive() && m_data.Count() < 2) CameraTracks_EditTrackAt(PlayFirstTick());
}

bool CameraPath::ProgramLive() const {
	return m_timing == Timing::Live && CameraTracks_ProgramActive();
}

void CameraPath::ArmPreview() {
	PrepareProgram();
	const int n = m_data.Count();
	if (n < 2) {
		Notify("Need at least 2 camera keys to play the path.");
		advancedfx::Message("[campath] preview refused: need >=2 markers (have %d).\n", n);
		return;
	}

	m_data.SetSelected(0);     // marker #1 is always the start of the rebuilt path
	RebuildCamPath();
	if (!m_eval.CanEval()) {
		Notify("Camera path could not be built.");
		advancedfx::Message("[campath] preview refused: path not evaluable (add markers).\n");
		return;
	}

	m_menuOpen = false;
	m_hudHidden = false;
	m_editorPlay = false; // J preview is the FULL preview (banner shown), not an editor test
	m_timelinePlayPending = false;
	m_editorPlayPending = false;
	m_play.Stop();

	// Land paused on the first marker. A bare demo_gototick here raced demo_pause on a playing demo:
	// the seek pauses on its own, the toggle then resumed it, so the world ran on under a camera held
	// at the first key, and the play that followed started mid-path or found the path already over
	// (reproduced 2026-11-08: armed at 12000, world at 12281 five seconds later).
	// With cuts, the start is the first cut (PlayFirstTick).
	DemoScrub_Release((double)PlayFirstTick(), /*resume*/ false);

	CameraBridge_SetFreeCamEnabled(true);
	m_play.Reset();
	SetMode(Mode::PreviewArmed, "ArmPreview");

	advancedfx::Message(
		"[campath] preview ARMED: jumped to the start (tick %d%s). Press SPACE to play, Esc to cancel.\n",
		PlayFirstTick(), ProgramLive() ? ", the first cut" : "");
}

void CameraPath::PlayFromFirstKey() {
	ArmPreview();
	if (GetMode() != Mode::PreviewArmed)
		return; // refused, and the notice says why
	// The same handshake the timeline's play uses; m_editorPlay stays off, so this is the full preview.
	m_timelinePlayPending = true;
	m_timelinePlayWaitFrames = 0;
}

void CameraPath::StartPreviewPlay() {
	if (GetMode() != Mode::PreviewArmed) {
		ArmPreview();
		if (GetMode() != Mode::PreviewArmed) return; // arm failed (e.g. <2 markers)
	}
	// A play can beat the landing, even with J's start already queued. Starting now reads the tick the
	// world left, which past the last key ends the path on its first frame, and the landing would then
	// pause it. RunFrame's handshake only calls this once the scrub is done, so it never waits here.
	if (DemoScrub_Active()) {
		m_timelinePlayPending = true;
		m_timelinePlayWaitFrames = 0;
		return;
	}
	m_timelinePlayPending = false;
	RebuildCamPath();
	if (!m_eval.CanEval()) { advancedfx::Message("[campath] cannot evaluate path.\n"); return; }

	m_play.StartPlay(m_eval.Duration());
	SetMode(Mode::PreviewPlaying, "StartPreviewPlay");
	m_liveStartPauseGuard = 30; // brief window where a stray pause (held/repeated Space) can't kill the start

	// Insurance: the dolly drives the camera through MirvInput's free-cam override, so make
	// sure free cam is on before we hand poses to it. Without this, if free cam was dropped
	// between arming and playing, TickPlay's poses would no-op and the demo would play from
	// the normal spectator view -- the "demo plays but the camera doesn't fly the path" bug.
	CameraBridge_SetFreeCamEnabled(true);

	// The pause state can lag immediately after demo_gototick. Resuming an already
	// running demo is harmless; doing it unconditionally prevents an armed path from
	// remaining frozen when playback starts. The guard re-resumes for the next ~2s in
	// case the seek's auto-pause lands a frame or two later (see m_liveResumeGuard).
	if (m_timing == Timing::Live) { DemoCmd("demo_resume"); m_liveResumeGuard = 120; }
	// Freeze flies the path over a still world, so nothing lines up with the demo's ticks. Say so:
	// to the person looking for the kill it reads as a path that plays at the wrong time.
	else Notify("Freeze timing: the camera flies while the demo stays still. Switch to Live to play it with the action.");

	advancedfx::Message(
		"[campath] PLAY: %d markers, speedMode=%s, interp=%s, timing=%s, duration=%.2fs.\n",
		Count(), SpeedModeName(), InterpName(), TimingName(), m_eval.Duration());
	if (MvmDebugLog_Active()) {
		int tick = -1;
		g_MirvTime.GetCurrentDemoTick(tick);
		MvmDebugLog_LinefAlways("campath.play", "start at tick %d, path %d..%d, timing=%s", tick, FirstPathTick(), LastPathTick(), TimingName());
	}
}

void CameraPath::PlayFromTimeline() {
	// Match J then Space, but automatically: arm/seek first, let the asynchronous
	// demo_gototick settle for a couple of frames, then start playback.
	ArmPreview();
	if (GetMode() != Mode::PreviewArmed)
		return;
	m_editorPlay = true; // keep the timeline HUD visible; suppress the armed prompt
	m_timelinePlayPending = true;
	m_timelinePlayWaitFrames = 0;
}

// Timeline "play": play the path from the demo's CURRENT position without jumping to
// the first marker. In Live timing the dolly only takes over once the playhead reaches
// the first marker's tick (CamPlayback range-gating), so the camera isn't forced onto
// the path before its first keyframe; in Freeze it glides on wall-clock as usual.
void CameraPath::PlayPath() {
	PrepareProgram();
	const int n = m_data.Count();
	if (n < 2) {
		Notify("Need at least 2 camera keys to play the path.");
		advancedfx::Message("[campath] play refused: need >=2 markers (have %d).\n", n);
		return;
	}
	RebuildCamPath();
	if (!m_eval.CanEval()) {
		Notify("Camera path could not be built.");
		return;
	}
	m_menuOpen = false;
	m_hudHidden = false;
	m_editorPlay = false; // timeline Play button is a normal play (banner shown)
	// A leftover scrub (from dragging the timeline/curve playhead) leaves the demo PAUSED
	// and the playback state in scrub mode. Clear it before playing or the dolly never
	// advances -- this is why pressing Play after scrubbing looked "frozen".
	m_play.EndScrub();
	// Freeze plays self-contained on wall-clock and needs the free cam on now; Live
	// range-gating toggles the free cam itself as the playhead enters/leaves the range.
	if (m_timing == Timing::Freeze) CameraBridge_SetFreeCamEnabled(true);
	m_play.StartPlay(m_eval.Duration(), /*rangeGated*/ m_timing == Timing::Live);
	SetMode(Mode::PreviewPlaying, "PlayPath");
	m_liveStartPauseGuard = 30; // brief window where a stray pause (held/repeated Space) can't kill the start
	// Resume UNCONDITIONALLY in Live: the demo is usually paused here (from a prior scrub)
	// and the cached pause check could miss it, leaving the playhead stuck. demo_resume on
	// an already-playing demo is a harmless no-op. The guard re-resumes for ~2s to defeat
	// a lingering seek auto-pause (see m_liveResumeGuard).
	if (m_timing == Timing::Live) { DemoCmd("demo_resume"); m_liveResumeGuard = 120; }
	advancedfx::Message(
		"[campath] timeline PLAY: %d markers, timing=%s, interp=%s (no jump; dolly active within marker range).\n",
		Count(), TimingName(), InterpName());
}

// Editor TEST playback (Space inside the editor / the "Test" button). Seeks the demo to
// the CURRENT editor playhead tick, then plays the demo AND the dolly together from that
// exact tick so you can preview the camera live, synchronized with the replay. Unlike J's
// ArmPreview this does NOT show the big "Camera Path Preview" banner (m_editorPlay), does
// not jump to the first marker, and engages the dolly immediately (not range-gated).
void CameraPath::PlayFromEditor(int startTick) {
	EndCurveValueEdit();
	PrepareProgram();
	const int n = m_data.Count();
	if (n < 2) {
		Notify("Need at least 2 camera keys to play the path.");
		advancedfx::Message("[campath] editor play refused: need >=2 markers (have %d).\n", n);
		return;
	}
	RebuildCamPath();
	if (!m_eval.CanEval()) { Notify("Camera path could not be built."); return; }

	// Current editor tick = the scrub playhead if we were scrubbing, else the live tick.
	int tick = m_data.Front().tick;
	const bool scrubbing = m_play.Scrubbing();
	const double scrubTick = m_play.ScrubTick();
	int demoTickRaw = -1;
	bool demoTickOk = false;
	if (startTick >= 0) tick = startTick;
	else if (scrubbing) tick = (int)(scrubTick + 0.5);
	else { int dt = 0; demoTickOk = g_MirvTime.GetCurrentDemoTick(dt); if (demoTickOk) { demoTickRaw = dt; tick = dt; } }
	const int tickBeforeClamp = tick;
	// What plays: the cut edit's span while it is on, else this camera's keys.
	const int firstTick = PlayFirstTick();
	const int lastTick = PlayLastTick();
	tick = tick < firstTick ? firstTick : (tick > lastTick ? lastTick : tick);
	const bool wrappedFromEnd = startTick < 0 && tick >= lastTick;
	// WHERE DID THE START TICK COME FROM? A second play after a pause was observed wrapping to
	// the first keyframe as if the playhead were past the end, when it was in the middle -- and
	// the state line said scrubbing=0, so the usual stale-scrub suspect is not it. Print every
	// input to that decision rather than inferring it from the outcome.
	if (MvmDebugLog_Active())
		MvmDebugLog_LinefAlways("campath.playstart",
			"scrubbing=%d scrubTick=%.1f demoTickOk=%d demoTick=%d preClamp=%d clamped=%d first=%d last=%d wrapped=%d",
			scrubbing ? 1 : 0, scrubTick, demoTickOk ? 1 : 0, demoTickRaw,
			tickBeforeClamp, tick, firstTick, lastTick, wrappedFromEnd ? 1 : 0);
	if (wrappedFromEnd)
		tick = firstTick;

	m_menuOpen = false;
	m_hudHidden = false;
	m_editorPlay = true; // keep the editor HUD visible; suppress preview banners
	m_timelinePlayPending = false;
	m_editorPlayPending = true;
	m_editorPlayTargetTick = tick;
	m_editorPlayWaitFrames = 0;
	m_editorPlayStartTiming = m_eval.TimingAtTick(m_data, tick);

	// Keep deterministic scrub active while the asynchronous seek settles. Playback starts from
	// RunFrame only after the requested tick has landed, through the scrub controller: the demo may
	// be playing here, and a bare demo_gototick on a playing demo runs on past its tick.
	m_play.Stop();
	m_liveResumeGuard = 0;
	DemoScrub_Release(tick, /*resume*/ false);
	CameraBridge_SetFreeCamEnabled(true);
	m_play.BeginScrub(tick);
	m_scrubReleasePending = false; // editor play owns this scrub until its own handshake ends it
	SetMode(Mode::Editing, "PlayFromEditor");

	advancedfx::Message(
		"[campath][INPUT] editor play queued: start tick=%d, plays to LAST keyframe tick=%d (#%d), then stops; waiting for seek.\n",
		tick, lastTick, n);
	if (wrappedFromEnd)
		advancedfx::Message("[campath][INPUT] playhead was at/after the last keyframe -- wrapped to first keyframe tick %d.\n",
			firstTick);
}

void CameraPath::PausePreview() {
	// Swallow the stray pause that a held / auto-repeating Space fires the instant the mode
	// flips to PreviewPlaying (MovieMode's PreviewPlaying branch emits "camtl pause"). Without
	// this, Live playback paused itself one frame after starting. Esc (StopPreview) still cancels.
	if (m_liveStartPauseGuard > 0) {
		advancedfx::Message("[campath] ignored early pause during start guard (%d frames left).\n",
			m_liveStartPauseGuard);
		return;
	}
	if (GetMode() != Mode::PreviewPlaying && !PlaybackPending())
		return;
	m_play.Stop();
	if (m_timing == Timing::Live)
		DemoCmd("demo_pause");
	m_hudHidden = false;
	m_editorPlay = false;
	m_timelinePlayPending = false;
	m_editorPlayPending = false;
	SetMode(Mode::Editing, "PausePreview");
	advancedfx::Message("[campath] playback paused at current tick.\n");
}

void CameraPath::StopPreview() {
	m_autoPlaying = false;
	EndCurveValueEdit();
	bool was = (GetMode() == Mode::PreviewArmed || GetMode() == Mode::PreviewPlaying);
	if (was) m_autoStandDown = true;
	// Stopped while still landing on the first key: the landing was only for this playback. Armed
	// only, because the end of a path stops from PreviewPlaying with its own landing on the last key.
	if (GetMode() == Mode::PreviewArmed) DemoScrub_Cancel();
	m_play.Stop();
	m_hudHidden = false;
	m_editorPlay = false;
	m_timelinePlayPending = false;
	m_editorPlayPending = false;
	SetMode(Mode::Editing, "StopPreview");
	if (was) advancedfx::Message("[campath] preview stopped (back to editing).\n");
}

void CameraPath::TogglePreviewHud() {
	Mode m = GetMode();
	if (m != Mode::PreviewArmed && m != Mode::PreviewPlaying) return;
	m_hudHidden = !m_hudHidden;
	advancedfx::Message("[campath] preview HUD %s.\n", m_hudHidden ? "hidden" : "shown");
}

// --- camera timeline / curve editor ---

void CameraPath::ScrubToTick(double tick, bool seek) {
	if (m_data.Count() < 2) {
		Notify("Need at least 2 camera keys to scrub the path.");
		return;
	}
	tick = (double)ClampToPathTick((int)(tick + 0.5));

	// Deterministic scrub happens while PAUSED so the same tick always lands the same
	// pose. The pure EvalAtTick path (TickScrub) bypasses the clock + pose low-pass, so
	// dragging glides the CAMERA smoothly; the WORLD follows through DemoScrub (it plays forward
	// and seeks only backward -- a per-tick demo_gototick was the choppy part). On release the
	// scrub lands exactly on the tick. Rebuild/pause/free-cam only when ENTERING scrub so
	// per-drag previews stay cheap.
	if (!m_play.Scrubbing()) {
		RebuildCamPath();
		if (!m_eval.CanEval()) return;
		if (DemoIsPlaying() && !DemoIsPaused()) DemoCmd("demo_pause");
		CameraBridge_SetFreeCamEnabled(true);
	}
	if (seek) DemoScrub_Release(tick);
	else DemoScrub_Drag(tick);
	m_play.BeginScrub(tick);
	// Publish to the SHARED cursor so the graph editor's ruler follows this drag too. On release
	// (seek=true) the demo has just been moved to `tick`, so the cursor can hand back to the demo
	// tick -- which is now the same number, leaving both panels agreeing with no special case.
	if (seek) {
		TimelinePlayhead_EndScrub();
		// Release the scrub once the seek lands (RunFrame handshake) instead of latching the
		// viewport to the path pose until some unrelated action calls StopScrub.
		ArmScrubRelease((int)(tick + 0.5));
	} else {
		TimelinePlayhead_BeginScrub(tick);
		m_scrubReleasePending = false; // drag continues; a pending release must not fire mid-drag
	}
}

void CameraPath::ArmScrubRelease(int targetTick) {
	m_scrubReleasePending = true;
	m_handBackOnRelease = false;
	m_scrubReleaseTargetTick = targetTick;
	m_scrubReleaseWaitFrames = 0;
}

void CameraPath::StopScrub() {
	m_scrubReleasePending = false;
	m_handBackOnRelease = false;
	m_play.EndScrub();
	TimelinePlayhead_EndScrub();
}

void CameraPath::PushCurveUndo() {
	// Between editbegin and editend every edit is part of one step (several keys moved together).
	if (m_curveEditActive) { m_curveEditChanged = true; return; }
	if (m_curveUndo.size() >= 64)
		m_curveUndo.erase(m_curveUndo.begin());
	m_curveUndo.push_back(CaptureCurveState(EditOrder::NextStamp(EditOrder::History::Camera)));
	m_curveRedo.clear(); // a fresh edit invalidates the redo stack
}

void CameraPath::PushShakeUndo() {
	if (!m_curveEditActive && !m_curveUndo.empty() && EditOrder::TheClock().FromThisFrame(m_curveUndo.back().stamp)) return;
	PushCurveUndo();
}

CameraPath::CurveUndoState CameraPath::CaptureCurveState(uint64_t stamp) const {
	return { m_data.All(), m_data.Selected(), stamp, CamPathShake_PathTrack() };
}

void CameraPath::RestoreCurveState(const CurveUndoState& state) {
	m_data.Restore(state.markers, state.selected);
	CamPathShake_RestorePathTrack(state.shakes);
	m_play.EndScrub();
	RebuildCamPath();
	MarkDirty();
}

double* CameraPath::ChannelTarget(CamMarker& marker, int channel) {
	switch (channel) {
	case 0: return &marker.x;
	case 1: return &marker.y;
	case 2: return &marker.z;
	case 3: return &marker.pitch;
	case 4: return &marker.yaw;
	case 5: return &marker.roll;
	case 6: return &marker.fov;
	default: return nullptr;
	}
}

void CameraPath::BeginCurveValueEdit() {
	if (m_curveEditActive) return;
	m_curveEditStart = CaptureCurveState(0);
	m_curveEditActive = true;
	m_curveEditChanged = false;
}

void CameraPath::PreviewChannelValue(int index, int channel, double v) {
	if (!m_data.ValidIndex(index)) return;
	if (!m_curveEditActive) BeginCurveValueEdit();
	CamMarker& marker = m_data.At(index);
	double* target = ChannelTarget(marker, channel);
	if (!target || *target == v) return;
	*target = v;
	m_curveEditChanged = true;
	RebuildCamPath();
	CameraBridge_SetFreeCamEnabled(true);
	PushPose(marker);
	if (m_play.Scrubbing()) m_play.SetScrubTick(marker.tick);
}

void CameraPath::EndCurveValueEdit() {
	if (!m_curveEditActive) return;
	if (m_curveEditChanged) {
		if (m_curveUndo.size() >= 64) m_curveUndo.erase(m_curveUndo.begin());
		m_curveEditStart.stamp = EditOrder::NextStamp(EditOrder::History::Camera);
		m_curveUndo.push_back(m_curveEditStart);
		m_curveRedo.clear(); // a fresh edit invalidates the redo stack
		MarkDirty();
	}
	m_curveEditActive = false;
	m_curveEditChanged = false;
}

void CameraPath::CancelCurveValueEdit() {
	if (!m_curveEditActive) return;
	m_curveEditActive = false;
	if (!m_curveEditChanged) return;
	m_curveEditChanged = false;
	RestoreCurveState(m_curveEditStart);
}

void CameraPath::CopyMarkers(const std::vector<int>& indices) {
	std::vector<CamMarker> copied;
	for (int i : indices)
		if (m_data.ValidIndex(i)) copied.push_back(m_data.At(i));
	if (copied.empty()) return;
	std::sort(copied.begin(), copied.end(), [](const CamMarker& a, const CamMarker& b) { return a.tick < b.tick; });
	const int first = copied.front().tick;
	for (CamMarker& m : copied) m.tick -= first;
	m_copied = std::move(copied);
}

void CameraPath::PasteMarkers(int tick) {
	if (m_copied.empty() || tick < 0) return;
	PushCurveUndo();
	const float ipt = g_MirvTime.interval_per_tick_get();
	for (CamMarker m : m_copied) {
		m.tick += tick;
		if (ipt > 0.0f) m.time = (double)m.tick * ipt;
		// One marker per tick, as PlaceMarker keeps it.
		for (int i = m_data.Count(); i-- > 0;)
			if (m_data.At(i).tick == m.tick) m_data.DeleteIndex(i);
		m_data.Add(m);
	}
	RebuildCamPath();
	EnsureDrawState();
	MarkDirty();
	advancedfx::Message("[campath] %zu marker(s) pasted at tick %d.\n", m_copied.size(), tick);
}

void CameraPath::UndoCurveEdit() {
	EndCurveValueEdit();
	if (m_curveUndo.empty()) {
		Notify("Nothing to undo.");
		return;
	}
	if (m_curveRedo.size() >= 64) m_curveRedo.erase(m_curveRedo.begin());
	m_curveRedo.push_back(CaptureCurveState(m_curveUndo.back().stamp)); // current state, so Redo can return here
	CurveUndoState state = m_curveUndo.back();
	m_curveUndo.pop_back();
	RestoreCurveState(state);
	advancedfx::Message("[campath] curve edit undone.\n");
}

void CameraPath::RedoCurveEdit() {
	if (m_curveRedo.empty()) {
		Notify("Nothing to redo.");
		return;
	}
	if (m_curveUndo.size() >= 64) m_curveUndo.erase(m_curveUndo.begin());
	m_curveUndo.push_back(CaptureCurveState(m_curveRedo.back().stamp)); // so this redo is itself undoable
	CurveUndoState state = m_curveRedo.back();
	m_curveRedo.pop_back();
	RestoreCurveState(state);
	advancedfx::Message("[campath] curve edit redone.\n");
}

void CameraPath::MoveKey(int index, int newTick) {
	if (!m_data.ValidIndex(index)) return;
	const int n = m_data.Count();
	// Keep markers ordered: clamp between the neighbours' ticks.
	int lo = (index > 0) ? m_data.At(index - 1).tick + 1 : 0;
	if (newTick < lo) newTick = lo;
	if (index < n - 1) { int hi = m_data.At(index + 1).tick - 1; if (newTick > hi) newTick = hi; }
	if (newTick < 0) newTick = 0;
	if (newTick == m_data.At(index).tick) return;

	PushCurveUndo();
	CamMarker& m = m_data.At(index);
	m.tick = newTick;
	float ipt = g_MirvTime.interval_per_tick_get();
	if (ipt > 0.0f) m.time = (double)newTick * ipt;
	RebuildCamPath();
	MarkDirty();
	advancedfx::Message("[campath] marker #%d moved to tick %d.\n", index, newTick);
}

void CameraPath::SetChannelValue(int index, int channel, double v) {
	if (!m_data.ValidIndex(index)) return;
	CamMarker& m = m_data.At(index);
	double* target = ChannelTarget(m, channel);
	if (!target) return;
	if (*target == v) return;
	PushCurveUndo();
	*target = v;
	SanitizeMarker(m); // a typed or dragged value past the marker limits (CamMarkers.h)
	RebuildCamPath();
	MarkDirty();
	advancedfx::Message("[campath] marker #%d channel %d -> %.3f.\n", index, channel, v);
}

void CameraPath::ReplaceMarkersFromGraph(const std::vector<CamMarker>& markers, bool pushUndo) {
	const int countBefore = m_data.Count();
	const int selIn = m_data.Selected();
	if (pushUndo) PushCurveUndo();
	int sel = m_data.Selected();
	if (sel >= (int)markers.size()) sel = (int)markers.size() - 1;
	if (!markers.empty() && sel < 0) sel = 0;
	m_data.Restore(markers, sel);
	RebuildCamPath();
	EnsureDrawState();
	MarkDirty();
	// The graph editor is the only caller. It bakes at drag rate, so this samples -- except
	// when the marker count changed, which is the structural event. Logged after the rebuild
	// so a "markers arrived but the curve did not rebuild" case is distinguishable.
	if (MvmDebugLog_Active()) {
		static unsigned s_n = 0;
		static int s_lastCount = -1;
		const bool structural = ((int)markers.size() != s_lastCount);
		s_lastCount = (int)markers.size();
		if (structural || (s_n++ % 8) == 0)
			MvmDebugLog_Linef("path.graphbake",
				"in=%zu count=%d->%d sel=%d->%d pushUndo=%d tick0=%d tickN=%d",
				markers.size(), countBefore, m_data.Count(), selIn, m_data.Selected(),
				pushUndo ? 1 : 0,
				markers.empty() ? -1 : markers.front().tick,
				markers.empty() ? -1 : markers.back().tick);
	}
}

void CameraPath::SetEaseIndex(int index, Ease e) {
	if (!m_data.ValidIndex(index)) return;
	if (m_data.At(index).ease == e) return;
	PushCurveUndo();
	m_data.At(index).ease = e;
	MarkDirty(); // easing is applied at eval time; no geometry rebuild needed
	advancedfx::Message("[campath] marker #%d ease -> %d.\n", index, (int)e);
}

void CameraPath::SetSpeedMulIndex(int index, float mul) {
	if (!m_data.ValidIndex(index)) return;
	if (index == m_data.Count() - 1) {
		Notify("The last camera key has no speed of its own.");
		return;
	}
	if (mul < 0.2f) mul = 0.2f; else if (mul > 1.0f) mul = 1.0f;
	if (m_data.At(index).speedMul == mul) return;
	PushCurveUndo();
	m_data.At(index).speedMul = mul;
	RebuildCamPath();
	MarkDirty();
	advancedfx::Message("[campath] marker #%d outgoing segment speed x%.2f.\n", index, mul);
}

bool CameraPath::CurrentPathTick(double& outTick) const {
	if (!m_play.Playing() && !m_play.Scrubbing())
		return false;
	outTick = m_play.LastEvalTick();
	return true;
}

bool CameraPath::CurvePointAtSegment(int seg, double s0, double s1, double p, double out[3]) const {
	if (!m_eval.FollowsCurves() || seg < 0 || seg >= m_data.Count() - 1)
		return false;
	const auto& ss = m_eval.ShapeS();
	if ((int)ss.size() != m_data.Count())
		return false;
	if (std::fabs(ss[seg] - s0) > 1e-6 || std::fabs(ss[seg + 1] - s1) > 1e-6)
		return false;
	return m_eval.CurvePointAtSegment(m_data, seg, p, out);
}

bool CameraPath::EvalPoseAtTick(double tick, double out[7]) const {
	CamPathEval::Pose p = m_eval.EvalAtTick(m_data, tick);
	if (!p.valid) return false;
	out[0] = p.x; out[1] = p.y; out[2] = p.z;
	out[3] = p.pitch; out[4] = p.yaw; out[5] = p.roll;
	out[6] = p.fov;
	return true;
}

// --- hover picking: CameraPath::UpdateHover lives in CameraPathPicking.cpp (the
// viewport-dependent crosshair pick; everything else in this file is viewport-free) ---

// --- per-frame ---

void CameraPath::RunFrame() {
	// Auto-load when the active demo changes. Keyed off the demo the ENGINE is actually
	// playing (PlayingDemoPath), so the SAME .dem gets the SAME markers whether it was opened
	// from our Downloaded tab, CS2's native Your Matches tab, or a console playdemo.
	std::wstring cur = PlayingDemoPath();
	if (cur != m_demoPath) {
		// Flush any unsaved edits to the OUTGOING demo's project.mvm before we wipe the markers.
		// Per-frame autosave (end of RunFrame) almost always beats us here, but an edit and a
		// demo switch in the same frame would otherwise silently drop the edit. Save() keys off
		// m_demoPath, so this must run while it still points at the previous demo.
		if (m_dirty) { Save(); m_dirty = false; }
		m_demoPath = cur;
		m_pathHintShown = false;
		m_data.DeleteAll();
		m_curveUndo.clear(); m_curveRedo.clear();
		m_menuOpen = false;
		m_play.Stop();
		m_hudHidden = false;
		m_editorPlay = false;
		m_timelinePlayPending = false;
		m_editorPlayPending = false;
		SetMode(Mode::Editing, "RunFrame");
		Load();              // no-op if the project has no campath section
		RebuildCamPath();
		EnsureDrawState();
		CameraTracks_OnDemoLoaded(m_demoPath); // the other cameras and the cuts, around the one just loaded
	}

	// Count down the post-start pause guard so PausePreview() ignores the stray "camtl pause"
	// a held / repeated Space fires right after playback begins, then accepts pauses normally.
	if (m_liveStartPauseGuard > 0) --m_liveStartPauseGuard;

	// Fail-safe: if a mode/scrub was left active when the demo stopped, return to a
	// clean editing state so MirvInput isn't left suspended with no closable panel.
	// IsPlayingDemo() reports false transiently during a demo_gototick seek, so debounce:
	// only tear down after the demo has been stopped for several consecutive frames. A
	// single mid-seek blip must NOT kill a play/scrub that just started.
	if (GetMode() != Mode::Editing || m_menuOpen || m_play.Playing() || m_play.Scrubbing()) {
		if (!DemoIsPlaying()) ++m_demoStoppedFrames; else m_demoStoppedFrames = 0;
		if (m_demoStoppedFrames >= 20) {
			m_menuOpen = false;
			m_play.Stop();
			m_hudHidden = false;
			m_editorPlay = false;
			m_timelinePlayPending = false;
			m_editorPlayPending = false;
			m_liveResumeGuard = 0;
			SetMode(Mode::Editing, "RunFrame");
		}
	} else {
		m_demoStoppedFrames = 0;
	}

	// Expire the transient notice banner.
	if (!m_notice.empty() && NowSec() >= m_noticeExpireSec) m_notice.clear();

	UpdateHover();

	if (m_editorPlayPending) {
		// The scrub controller is still landing the start tick: starting now would resume a demo it
		// is pausing and stepping.
		if (!DemoScrub_Active()) ++m_editorPlayWaitFrames;
		int tick = -1;
		const bool atTarget = g_MirvTime.GetCurrentDemoTick(tick)
			&& std::abs(tick - m_editorPlayTargetTick) <= 1;
		// Start as soon as the seek lands, but NEVER cancel into a stuck scrub if it doesn't
		// settle exactly -- after a short fallback, start anyway. During a match tech-pause the
		// demo tick churns (CGameRules pause/unpause every tick) so an exact-tick settle can
		// never match; the old "seek did not settle" cancel left the editor stuck in SCRUBBING
		// with the play button frozen on the play icon. Live playback binds the camera to demo
		// time, so starting from wherever the demo actually is still flies the path; the resume
		// guard keeps the demo rolling.
		if (!DemoScrub_Active() && ((atTarget && m_editorPlayWaitFrames >= 2) || m_editorPlayWaitFrames >= 30)) {
			m_editorPlayPending = false;
			m_play.EndScrub();
			CameraBridge_SetFreeCamEnabled(true);
			m_play.StartPlay(m_eval.Duration(), /*rangeGated*/ false, m_editorPlayStartTiming);
			SetMode(Mode::PreviewPlaying, "RunFrame");
			m_liveStartPauseGuard = 30; // brief window where a stray pause (held/repeated Space) can't kill the start
			if (m_timing == Timing::Live) { DemoCmd("demo_resume"); m_liveResumeGuard = 120; }
			advancedfx::Message("[campath] editor play started from tick %d (atTarget=%d, waited %d frames, freecam=%d, guard=%d).\n",
				m_editorPlayTargetTick, atTarget ? 1 : 0, m_editorPlayWaitFrames,
				CameraBridge_GetFreeCamEnabled() ? 1 : 0, m_liveStartPauseGuard);
		}
	}

	RunAutoPath();
	HintWhenPathIsNotPlaying();

	Mode mode = GetMode();
	if (m_debug) {
		static Mode s_lastLoggedMode = (Mode)-1;
		if (mode != s_lastLoggedMode) {
			s_lastLoggedMode = mode;
			advancedfx::Message("[campath][state] mode=%s timing=%s playing=%d pending=%d scrubbing=%d guard=%d\n",
				ModeName(), TimingName(), m_play.Playing() ? 1 : 0, PlaybackPending() ? 1 : 0,
				m_play.Scrubbing() ? 1 : 0, m_liveStartPauseGuard);
		}
	}
	if (mode == Mode::PreviewArmed && !m_data.Empty()) {
		// Hold the camera at the start frame: the first cut's camera while the cut edit plays.
		double start[7];
		if (ProgramLive() && PathPoseAtTick((double)PlayFirstTick(), start))
			CameraBridge_SetCameraPose(start[0], start[1], start[2], start[3], start[4], start[5], start[6]);
		else
			PushPose(m_data.Front());
		if (m_timelinePlayPending) {
			++m_timelinePlayWaitFrames;
			int tick = -1;
			const bool atStart = g_MirvTime.GetCurrentDemoTick(tick)
				&& std::abs(tick - PlayFirstTick()) <= 1;
			// Wait for the seek to actually land before playing. The "Demo Skipping" stall
			// can run for hundreds of ms (~20+ frames), so the blind fallback must be long
			// enough not to fire mid-skip -- doing so unpaused the demo for a single tick
			// and then the seek's own auto-pause refroze it. 240 frames is the safety net
			// for a seek that never reports the target tick.
			// The fallback counts only once the scrub controller has finished: a backward landing on a
			// long demo takes seconds, and starting then is the bug the wait exists to prevent.
			if (DemoScrub_Active()) m_timelinePlayWaitFrames = 0;
			else if ((atStart && m_timelinePlayWaitFrames >= 2) || m_timelinePlayWaitFrames >= 240) {
				StartPreviewPlay();
				mode = GetMode();
			}
		}
	} else if (mode == Mode::PreviewPlaying) {
		// Editor / timeline transport playback re-claims free-cam ownership every frame:
		// while the demo advances in Live timing the engine re-establishes the spectator
		// view each frame, which can override the pushed path pose so the dolly only
		// "appears" to update when the demo pauses. Gated to m_editorPlay so it never
		// fights the range-gated playpath mode (which intentionally toggles free cam as the
		// playhead enters/leaves the marker range).
		if (m_editorPlay) CameraBridge_SetFreeCamEnabled(true);
		// Keep the demo running in Live timing: the lingering demo_gototick auto-pause
		// (and any one-frame seek pause) would otherwise freeze the dolly right after it
		// starts. Re-resume while the guard is active and the demo is paused -- nothing the
		// USER does pauses during PreviewPlaying (Space is swallowed; the HUD pause button
		// leaves this mode), so a paused demo here is always the seek, never intentional.
		// The one exception is the cosmetics seek hold: a loop restart pauses on its landing until
		// the skins are redrawn, then resumes itself. The guard waits it out rather than undo it.
		if (m_liveResumeGuard > 0) {
			if (CosmeticsRef().SeekHoldActive()) {
				m_liveResumeGuard = 120;
			} else {
				if (m_timing == Timing::Live && DemoIsPaused()) DemoCmd("demo_resume");
				--m_liveResumeGuard;
			}
		}
		if (m_debug) {
			static unsigned s_playFrameLogThrottle = 0;
			if ((s_playFrameLogThrottle++ % 30) == 0) {
				int tick = -1;
				double time = 0.0;
				g_MirvTime.GetCurrentDemoTick(tick);
				g_MirvTime.GetCurrentDemoTime(time);
				advancedfx::Message(
					"[campath][frame] timing=%s demoTick=%d demoTime=%.2f paused=%d freecam=%d resumeGuard=%d\n",
					TimingName(), tick, time, DemoIsPaused() ? 1 : 0,
					CameraBridge_GetFreeCamEnabled() ? 1 : 0, m_liveResumeGuard);
			}
		}
		const bool playDone = m_play.TickPlay(m_data, m_eval, MakeContext());
		// AUTO lets the demo play on past the path; any other playback stops it at the last key.
		if (m_timing == Timing::Live && m_play.LiveEndSettling() && !playDone && !DemoIsPaused() && !m_autoPlaying)
			DemoCmd("demo_pause");
		if (playDone && m_autoPlaying) {
			EndAutoPath("the last key");
		} else if (playDone && PlaybackLoop_Enabled() && m_data.Count() >= 2 && m_eval.CanEval()) {
			// LOOP is on: play the path again instead of stopping on the last keyframe. Same
			// switch as the tick loop, because "loop" is one idea to the person pressing it --
			// what it loops is simply whatever is playing.
			RestartPathPlayback();
		} else if (playDone) {
			// Reached the LAST keyframe tick. The timeline only covers the marker range, so
			// HALT the demo here (Live) instead of letting it roll past the path -- the whole
			// point of the timeline is to bound playback to where the cam path ends. Freeze is
			// self-contained on wall-clock and needs no demo pause.
			const int lastTick = m_data.Empty() ? -1 : m_data.Back().tick;
			advancedfx::Message("[campath] play reached end of path (%d markers, last keyframe tick=%d) -- stopping at last keyframe.\n",
				m_data.Count(), lastTick);
			FinishPlaybackAtLastKey();
		}
	} else if (m_play.Scrubbing() && Render_IsJobActive()) {
		// A render job drives the path camera itself (RenderSessionDriver::DrivePathCamera); a held
		// scrub pose pushed here would override every captured frame.
		StopScrub();
	} else if (m_play.Scrubbing()) {
		m_play.TickScrub(m_data, m_eval); // deterministic tick-perfect preview (paused)
		// Release-after-settle: a slider release / marker select armed this. Keep holding the
		// path pose while the demo_gototick lands, then end the scrub so the user gets the free
		// cam back at that pose. PlaybackPending() means editor play owns the scrub -- stand by.
		if (m_scrubReleasePending && !PlaybackPending()) {
			++m_scrubReleaseWaitFrames;
			int tick = -1;
			const bool atTarget = g_MirvTime.GetCurrentDemoTick(tick)
				&& std::abs(tick - m_scrubReleaseTargetTick) <= 1;
			// Same reasoning as the editor-play handshake: never wait forever on an exact tick
			// (pause churn can make the settle unreachable) -- after the cap, release anyway. The
			// world lands through DemoScrub (a backward landing is a seek plus a short played lead).
			if ((atTarget && !DemoScrub_Active() && m_scrubReleaseWaitFrames >= 2) || m_scrubReleaseWaitFrames >= 300) {
				m_scrubReleasePending = false;
				m_play.EndScrub();
				TimelinePlayhead_EndScrub();
				advancedfx::Message(
					"[campath] scrub released after settle (target=%d atTarget=%d waited=%d) -- free cam handed back.\n",
					m_scrubReleaseTargetTick, atTarget ? 1 : 0, m_scrubReleaseWaitFrames);
				if (m_handBackOnRelease) {
					m_handBackOnRelease = false;
					HandBackAtLastKey();
				}
			}
		}
	} else if (m_editorPoseHoldFrames > 0 && m_data.ValidIndex(m_data.Selected())) {
		PushPose(m_data.At(m_data.Selected()));
		--m_editorPoseHoldFrames;
	}

	EnsureDrawState(); // per-frame: tracks mode so visuals hide while playing, show while editing
	SyncDrawerStyle();

	// Debounced persistence (300 ms): avoids synchronous project.mvm write+flush+rename on every
	// 60 Hz drag frame; Flush() still runs immediately on demo switch, explicit Save(), and exit.
	if (m_dirty && !m_curveEditActive && GetTickCount64() >= m_saveAt) {
		Save();
		m_dirty = false;
		m_saveAt = 0;
	}
}

// --- persistence (delegates the schema to CamMarkers) ---

std::string CameraPath::SerializedPath() const {
	return m_data.Serialize(MakeSettings(), m_data.Selected());
}

std::vector<int> CameraPath_SavedMarkerTicks(const std::wstring& demoPath) {
	std::vector<int> ticks;
	std::string payload;
	if (demoPath.empty()
		|| !DemoProjectStore_ReadSection(ProjectGame::Cs2, demoPath, ProjectSection::Campath, payload))
		return ticks;
	CamMarkers markers;
	PathSettings settings;
	int selected = -1;
	if (!markers.Parse(payload, settings, selected))
		return ticks;
	for (const CamMarker& m : markers.All()) ticks.push_back(m.tick);
	// The other cameras' keys are this demo's camera keys too.
	for (int t : CameraTracks_SavedOtherTicks(demoPath)) ticks.push_back(t);
	return ticks;
}

void CameraPath::Save() {
	if (m_demoPath.empty()) return; // unknown demo -> memory only
	DemoProjectStore_WriteSection(ProjectGame::Cs2, m_demoPath, ProjectSection::Campath, SerializedPath());
}

void CameraPath::Load() {
	std::string payload;
	if (m_demoPath.empty() || !DemoProjectStore_ReadSection(ProjectGame::Cs2, m_demoPath,
			ProjectSection::Campath, payload))
		return;
	if (AdoptSerialized(payload))
		advancedfx::Message("[campath] loaded %d markers from project.mvm.\n", Count());
}

bool CameraPath::AdoptSerialized(const std::string& payload) {
	PathSettings st = MakeSettings(); // seed with current defaults
	int sel = m_data.Selected();
	if (!m_data.Parse(payload, st, sel)) return false;
	m_curveUndo.clear(); m_curveRedo.clear();
	m_speedMode = (SpeedMode)st.speedMode;
	m_timing = (Timing)st.timing;
	m_interp = (Interp)st.interp;
	m_constSpeed = st.constSpeed;
	m_autoSnap = st.autoSnap;
	// The evaluated curve must follow the new markers: without this, `marker load` from the
	// console left g_CamPath on the previous path, and a Camera Path render evaluated the old
	// curve against the new marker ticks (a frozen pose from the wrong shot).
	RebuildCamPath();
	EnsureDrawState();
	return true;
}

} // namespace Filmmaker

// The in-world trajectory line (CampathDrawer.cpp) samples g_CamPath on the shape axis; while the
// path flies the graph's curves it takes the positions from here instead.
bool Filmmaker_CampathCurvePoint(double shapeT, double outPos[3]) {
	return Filmmaker::CameraPathRef().CurvePointAtShape(shapeT, outPos);
}
bool Filmmaker_CampathCurvePosAtSegment(int seg, double s0, double s1, double p, double outPos[3]) {
	return Filmmaker::CameraPathRef().CurvePointAtSegment(seg, s0, s1, p, outPos);
}
