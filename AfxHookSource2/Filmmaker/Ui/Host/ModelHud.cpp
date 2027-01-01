// Fills Ui::HudModel (Model/HudModel.h): what the HUDs show, read on the main thread from the
// features' own accessors (CameraPath, MovieHud's switch, AimCrosshairHud, ParticleFx, Takes,
// the game-HUD view and its debug flag in Movie/GameHudView.h).

#include "UiModelFill.h"
#include "NativeUiHost.h"
#include "UiInput.h"

#include "../../Filmmaker.h"
#include "../../SceneEditor/SceneEditor.h"
#include "../../Cosmetics/CosmeticOverrideSystem.h"
#include "../../Debug/MvmDebugLog.h"
#include "../../Input/Keybinds.h"
#include "../../Movie/CameraBridge.h"
#include "../../Movie/CameraPath.h"
#include "../../Movie/GameHudView.h"
#include "../../Movie/MovieMode.h"
#include "../../Movie/ParticleFx.h"
#include "../../Panorama/AimCrosshairHud.h"
#include "../../Platform/JsonParser.h"
#include "../../Render/RenderSessionDriver.h"
#include "../../Render/WorkspacePreview.h"
#include "../../Takes/Takes.h"
#include "../../../MirvTime.h"
#include "../../../ViewportScaler.h"

#include "../../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <cstdio>
#include <string>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {
namespace Ui {

namespace {

bool PlayingDemo(bool* paused = nullptr) {
	if (paused) *paused = false;
	if (!g_pEngineToClient) return false;
	auto demo = g_pEngineToClient->GetDemoFile();
	if (!demo) return false;
	const bool p = demo->IsDemoPaused();
	if (paused) *paused = p;
	return demo->IsPlayingDemo() || p;
}

std::string Str(const JsonValue& v, const char* key, const char* def) {
	const JsonValue* f = v.Find(key);
	return f ? f->AsString(def) : std::string(def);
}

// ------------------------------------------------------------------------------------------- marker

void FillMarker(HudModel::Marker& k) {
	using MK = HudModel::Marker;
	CameraPath& cp = CameraPathRef();
	switch (cp.GetMode()) {
	case CameraPath::Mode::Reposition: k.mode = MK::Mode::Reposition; break;
	case CameraPath::Mode::PreviewArmed: k.mode = MK::Mode::PreviewArmed; break;
	case CameraPath::Mode::PreviewPlaying: k.mode = MK::Mode::PreviewPlaying; break;
	default: k.mode = MK::Mode::Editing; break;
	}
	k.menuOpen = cp.MenuOpen();
	k.count = cp.Count();
	k.selected = cp.Selected();
	k.isLast = cp.SelectedIsLast();
	switch (cp.GetSpeedMode()) {
	case CameraPath::SpeedMode::Constant: k.speed = MK::Speed::Constant; break;
	case CameraPath::SpeedMode::PerSegment: k.speed = MK::Speed::PerSegment; break;
	default: k.speed = MK::Speed::Manual; break;
	}
	k.smooth = cp.GetInterp() == CameraPath::Interp::Bezier;
	k.freeze = cp.GetTiming() == CameraPath::Timing::Freeze;
	k.speedMul = cp.SelectedSpeedMul();
	k.constSpeed = cp.ConstSpeed();
	k.autoSnap = cp.AutoSnap();
	const char* notice = cp.Notice();
	if (!notice) notice = "";
	if (k.notice != notice) k.notice = notice;
}

// ------------------------------------------------------------------------------------------- movie

void FillMovie(HudModel::Movie& m, HudModel::Toast& t) {
	using MV = HudModel::Movie;
	MovieMode& mode = MovieModeRef();
	bool paused = false;
	m.playing = PlayingDemo(&paused);
	m.paused = paused;
	// F8's choice (which already steps back while the native UI is open) and a path preview that hides
	// the HUD; a render and the blackout are the shell's to hide.
	m.shown = MovieHud_Visible() && !CameraPath_PreviewHudHidden();
	switch (mode.GetMode()) {
	case MovieMode::Mode::FreeCam: m.mode = MV::Mode::FreeCam; break;
	case MovieMode::Mode::ThirdPerson: m.mode = MV::Mode::Chase; break;
	default: m.mode = MV::Mode::FirstPerson; break;
	}
	// Fly speed of whichever free cam is up: ours, or CS2's own (sv_noclipspeed, Shift+wheel).
	m.ownFreeCam = CameraBridge_GetFreeCamEnabled();
	const double nativeSpeed = !m.ownFreeCam && mode.GetMode() == MovieMode::Mode::FreeCam ? mode.NativeFreeCamSpeed() : 0.0;
	const double flySpeed = nativeSpeed > 0.0 ? nativeSpeed : CameraBridge_GetFreeCamSpeed();
	m.speed = (float)flySpeed;
	int tick = 0;
	m.haveTick = g_MirvTime.GetCurrentDemoTick(tick);
	m.tick = tick;
	double time = 0.0;
	m.haveTime = g_MirvTime.GetCurrentDemoTime(time);
	m.time = (float)time;

	// The mesh readout reads entities, so only while mvm_debug runs.
	m.meshDebug = MvmDebugLog_Active() && m.shown;
	if (m.meshDebug) {
		CosmeticMeshHudInfo mesh;
		m.mesh.ok = Cosmetics_GetSpectatedWeaponMeshHud(&mesh);
		const char* weapon = m.mesh.ok ? mesh.weaponLabel : "";
		const char* reason = m.mesh.ok ? "" : mesh.reason;
		if (m.mesh.weapon != weapon) m.mesh.weapon = weapon;
		if (m.mesh.reason != reason) m.mesh.reason = reason;
		m.mesh.world = mesh.worldMask;
		m.mesh.vm = mesh.vmMask;
		m.mesh.vmFound = mesh.vmFound;
	}

	// The speed / FOV toast: the last wheel step.
	CameraBridge_LastFreeCamAdjust(t.seq, t.kind, t.dir);
	t.speed = (float)flySpeed;
}

// --------------------------------------------------------------------------------------- crosshair

void FillCrosshair(HudModel::Crosshair& x) {
	AimCrosshairHud& h = AimCrosshairHudRef();
	x.active = h.Active();
	// The game HUD is hidden by the user's view while the UI is up, or by a render's HUD mode.
	x.gameHudHidden = GameHudView_Get() == GameHudView::HideAll
		&& (NativeUi_Up() || RenderSessionDriver_IsActive());
	x.size = (float)h.Size();
	x.gap = (float)h.Gap();
	x.thick = (float)h.Thickness();
	x.dot = h.Dot();
	x.centre = h.ShowCentre();
	x.debugBg = h.DebugBg();
	h.GetColor(x.r, x.g, x.b, x.a);
	const AimCrosshairHud::Aim aim = h.GetAim();
	x.valid = x.active && aim.valid;
	x.front = aim.front;
	x.sx = (float)aim.sx;
	x.sy = (float)aim.sy;
}

// --------------------------------------------------------------------------------------------- fx

// Per-shot blink: lit on odd swap counts, dark once firing has stopped for 1.5 s.
bool LitMs(unsigned long long fireMs, unsigned long long nowMs, unsigned long long count) {
	return fireMs != 0 && (nowMs - fireMs) < 1500 && (count & 1) != 0;
}

void FillFx(HudModel::Fx& f) {
	f.enabled = ParticleFx_DebugHudEnabled();
	if (!f.enabled) { for (bool& l : f.lit) l = false; return; }
	FxDebugHudState st;
	ParticleFx_GetDebugHudState(st);
	f.lit[0] = LitMs(st.muzzleMs, st.nowMs, st.muzzleN);
	f.lit[1] = LitMs(st.tracerMs, st.nowMs, st.tracerN);
	f.lit[2] = LitMs(st.onSmokeMs, st.nowMs, st.onSmokeN);
	f.lit[3] = LitMs(st.modSmokeMs, st.nowMs, st.modSmokeN);
}

// ------------------------------------------------------------------------------------------ takes

std::string Clock(int s) {
	char buf[16];
	std::snprintf(buf, sizeof(buf), "%d:%02d", s / 60, s % 60);
	return buf;
}

void FillTakes(HudModel::Takes& t, const std::string& recordKey, const std::string& playKey) {
	using TK = HudModel::Takes;
	using K = Filmmaker::Takes::HudStatus::Kind;
	const Filmmaker::Takes::HudStatus st = Filmmaker::Takes::GetHudStatus();
	if (t.recordKey != recordKey) t.recordKey = recordKey;
	if (t.playKey != playKey) t.playKey = playKey;
	switch (st.kind) {
	case K::Recording: t.kind = TK::Kind::Recording; break;
	case K::Playing: t.kind = TK::Kind::Playing; break;
	case K::DemoRecording: t.kind = TK::Kind::DemoRecording; break;
	case K::AddingBots: t.kind = TK::Kind::AddingBots; break;
	case K::GettingReady: t.kind = TK::Kind::GettingReady; break;
	case K::Dead: t.kind = TK::Kind::Dead; break;
	case K::DeadPlays: t.kind = TK::Kind::DeadPlays; break;
	default: t.kind = TK::Kind::None; break;
	}
	if (t.kind == TK::Kind::None) {
		if (!t.a.empty()) t.a.clear();
		if (!t.b.empty()) t.b.clear();
		t.elapsedSec = -1;
		t.lengthSec = -1;
		return;
	}
	if (t.elapsedSec != st.elapsedSec || t.a.empty()) {
		t.elapsedSec = st.elapsedSec;
		t.a = Clock(st.elapsedSec);
	}
	if (st.lengthSec < 0) {
		if (!t.b.empty()) t.b.clear();
		t.lengthSec = -1;
	} else if (t.lengthSec != st.lengthSec || t.b.empty()) {
		t.lengthSec = st.lengthSec;
		t.b = Clock(st.lengthSec); // a follower's scene has no end
	}
}

// Any private match on this PC, whether or not the menu was ever opened in it (Insert sets it up).
void FillMatchHint(HudModel::MatchHint& h, const HudModel::Takes& takes, const std::string& key) {
	h.shown = Filmmaker::Takes::JoinedMatch() && !NativeUi_Up() && takes.kind == HudModel::Takes::Kind::None
		&& MovieHud_Visible() && !SceneEditor::Enabled();
	if (h.key != key) h.key = key;
}

// ---------------------------------------------------------------------------------------- viewport

void FillViewport(HudModel::Viewport& v) {
	v.on = GameHudView_DebugOverlay();
	if (!v.on) return;
	float x0 = 0, y0 = 0, x1 = 1, y1 = 1;
	v.requested = WorkspacePreviewRef().Active(x0, y0, x1, y1);
	v.rx0 = x0; v.ry0 = y0; v.rx1 = x1; v.ry1 = y1;
	int bbW = 0, bbH = 0;
	float vx = 0, vy = 0, vw = 0, vh = 0;
	v.blitRan = AfxViewportScaler::GetLastBlit(bbW, bbH, vx, vy, vw, vh);
	v.bbW = bbW; v.bbH = bbH;
	v.vx = vx; v.vy = vy; v.vw = vw; v.vh = vh;
}

// Cached HUD keybind display names parsed once per Keybinds_Revision() bump.
struct CachedHudKeys {
	std::string keyHide = "F8", keyBack = "\xE2\x86\x90", keyForward = "\xE2\x86\x92", keyXray = "X";
	std::string keyPlace = "K", keyPlay = "J", keyDelete = "L", keyEdit = "F", keyEase = "F9";
	int easeKey = 0;
	std::vector<int> directorKeys;
	std::string takesRecord = "F6", takesPlay = "F7", testMenu = "Insert";
};

} // namespace

void FillHudModel(HudModel& out) {
	FillMarker(out.marker);
	FillMovie(out.movie, out.toast);
	FillCrosshair(out.crosshair);
	FillFx(out.fx);

	// Parse Keybinds_NamesJson() once per binding revision for MovieHud, TakesLineHud and MatchHint.
	static uint64_t s_rev = ~0ull;
	static CachedHudKeys s_keys;
	const bool keysChanged = (Keybinds_Revision() != s_rev);
	if (keysChanged) {
		s_rev = Keybinds_Revision();
		JsonValue names;
		if (JsonParse(Keybinds_NamesJson(), names)) {
			s_keys.keyHide = Str(names, "hud.hide", "F8");
			s_keys.keyBack = Str(names, "demo.back", "\xE2\x86\x90");
			s_keys.keyForward = Str(names, "demo.forward", "\xE2\x86\x92");
			s_keys.keyXray = Str(names, "xray", "X");
			s_keys.keyPlace = Str(names, "marker.place", "K");
			s_keys.keyPlay = Str(names, "path.play", "J");
			s_keys.keyDelete = Str(names, "marker.delete", "L");
			s_keys.keyEdit = Str(names, "marker.edit", "F");
			s_keys.keyEase = Str(names, "key.ease", "F9");
			s_keys.easeKey = InputKeyOf(Keybinds_Key("key.ease"));
			s_keys.takesRecord = Str(names, "takes.record", "F6");
			s_keys.takesPlay = Str(names, "takes.play", "F7");
			s_keys.testMenu = Str(names, "test.menu", "INS");
			if (s_keys.testMenu == "INS") s_keys.testMenu = "Insert"; // spelled out, for someone who has never pressed it
		}
		s_keys.directorKeys.clear();
		for (int vk = 1; vk < 255; ++vk)
			if (Keybinds_Uses(vk)) s_keys.directorKeys.push_back(InputKeyOf(vk));
	}
	if (keysChanged || out.movie.keyHide.empty()) {
		out.movie.keyHide = s_keys.keyHide;
		out.movie.keyBack = s_keys.keyBack;
		out.movie.keyForward = s_keys.keyForward;
		out.movie.keyXray = s_keys.keyXray;
		out.movie.keyPlace = s_keys.keyPlace;
		out.movie.keyPlay = s_keys.keyPlay;
		out.movie.keyDelete = s_keys.keyDelete;
		out.movie.keyEdit = s_keys.keyEdit;
		out.movie.keyEase = s_keys.keyEase;
		out.movie.easeKey = s_keys.easeKey;
		out.movie.directorKeys = s_keys.directorKeys;
	}

	FillTakes(out.takes, s_keys.takesRecord, s_keys.takesPlay);
	FillMatchHint(out.matchHint, out.takes, s_keys.testMenu);
	FillViewport(out.viewport);
}

} // namespace Ui
} // namespace Filmmaker
