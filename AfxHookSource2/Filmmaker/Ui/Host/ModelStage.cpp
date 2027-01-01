// The player model on the animation cards and rows: see ModelStage.h.

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "ModelStage.h"

#include "ModelStageJs.h"
#include "UiRenderDx11.h"
#include "../UiModelStage.h"
#include "../UiTheme.h"

#include "../../Debug/MvmDebugLog.h"
#include "../../Panorama/DeathAnimPreview.h"
#include "../../Panorama/PanoramaBridge.h"
#include "../../Panorama/PanoramaFindPanel.h"
#include "../../Takes/ActorAnimations.h"
#include "../../WorldReady.h"
#include "../../../DeathMsg.h" // AfxHookSource2_GetPanoramaHudPanel

#include <imgui.h>

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

// An agent every install has, for a clip that belongs to no player.
constexpr const char* kDefaultModel = "agents/models/ctm_sas/ctm_sas.vmdl";
constexpr ULONGLONG kSettleMs = 350;    // a new panel's first pictures are empty or a T-pose
constexpr ULONGLONG kNoPawnMs = 4000;   // a panel that still has no character is made again
constexpr int kMaxRetries = 2;
constexpr int kReadyFrames = 40;
constexpr int kRootFrames = 5;          // a new root has no size until Panorama has laid it out
constexpr int kSizeFrames = 8;          // a new size has to last this long (a window being resized)
constexpr int kPoseFrames = 4;          // from writing a pose to seeing it in the frame
constexpr size_t kMaxStills = 192;
constexpr double kStillAt = 0.4;        // where in its clip a row's still is taken
constexpr float kEdge = 2.0f;           // left off every side of a picture: the panel's edge blends with the game
// The part of the panel a row shows: the character stands in the middle of it.
constexpr float kRowTop = 0.10f, kRowBottom = 0.99f;

struct Want {
	ClipLibrary library = ClipLibrary::Actor;
	std::string clip, model;
	double duration = 0.0;
	bool SamePose(const Want& o) const { return library == o.library && clip == o.clip && model == o.model; }
	std::string Key() const { return (library == ClipLibrary::Death ? "d|" : "a|") + model + "|" + clip; }
};

struct Still {
	uint64_t texture = 0;
	uint64_t used = 0;
	bool ready = false;
};

struct State {
	PanoramaBridge bridge;
	void* context = nullptr;

	// Asked for by the UI this frame.
	bool stageAsked = false;
	bool retryAsked = false;
	Want stage, live;
	bool liveAsked = false;
	float turn = 0.0f;
	std::vector<Want> rows;
	Rect within;
	ImVec2 stageWant;
	ImVec2 rowSize;
	ImVec2 screen;

	// The panel that is up.
	bool rootUp = false, visible = false;
	int rootFrames = 0, readyLeft = 0, retries = 0, sizeFrames = 0;
	std::string model;
	Rect panel;                 // display px
	ImVec2 size, sizeSeen;      // the size it was made at, and the one asked for last
	ULONGLONG madeAt = 0;

	// The pose the model is in.
	bool posing = false, still = false;
	Want pose;
	int poseFrames = 0;

	// Pictures.
	std::unordered_map<std::string, Still> stills;
	uint64_t frame = 0, nextTexture = kTexFirstShot + 1, serial = 0;
	uint32_t epoch = 0;
	bool shotOut = false;       // asked of the renderer and not back yet
	uint64_t shotTexture = 0;
	Rect shotRect;
	std::string shotKey;
	std::string liveKey;        // what the moving picture shows; "" for nothing yet
	double liveSeconds = 0.0;
};
State g;

int Pawns() { return g.pose.library == ClipLibrary::Death ? DeathAnimPreview_Pawns() : ActorAnim::PreviewPawns(); }

Want WantOf(const StageClip& c) {
	Want w;
	w.library = c.library;
	w.clip = c.id;
	w.model = c.model && *c.model ? c.model : kDefaultModel;
	w.duration = c.duration;
	return w;
}

float Area(const Rect& r) { return r.Valid() ? r.W() * r.H() : 0.0f; }

void Ask(const StageRequest& q) {
	g.screen = ImGui::GetIO().DisplaySize;
	if (Area(q.within) > Area(g.within)) g.within = q.within;
}

// The part of the panel a row shows, in fractions of it.
void RowCrop(ImVec2& a, ImVec2& b) {
	const float h = kRowBottom - kRowTop;
	const float aspect = g.rowSize.y > 0.0f ? g.rowSize.x / g.rowSize.y : 0.8f;
	const float w = std::min(1.0f, g.size.x > 0.0f ? h * g.size.y * aspect / g.size.x : 1.0f);
	a = ImVec2(0.5f - w * 0.5f, kRowTop);
	b = ImVec2(0.5f + w * 0.5f, kRowBottom);
}

bool StageStalled() {
	return g.posing && g.liveKey.empty() && Pawns() == 0 && g.retries >= kMaxRetries
		&& g.madeAt != 0 && (GetTickCount64() - g.madeAt > kNoPawnMs);
}

StageReply Stage(const StageRequest& q) {
	Ask(q);
	g.stageAsked = true;
	g.stage = WantOf(*q.clip);
	g.stageWant = ImVec2(q.rect.W(), q.rect.H());
	g.turn = q.turn * 0.017453292f;
	if (q.retry) g.retryAsked = true;
	StageReply r;
	if (g.liveKey.empty()) {
		r.stalled = !q.retry && StageStalled();
		return r;
	}
	r.texture = kTexFirstShot;
	r.uv0 = ImVec2(0.0f, 0.0f);
	r.uv1 = ImVec2(1.0f, 1.0f);
	r.size = ImVec2(g.size.x - kEdge * 2.0f, g.size.y - kEdge * 2.0f);
	r.seconds = (g.liveKey == g.stage.Key()) ? g.liveSeconds : 0.0;
	return r;
}

StageReply Row(const StageRequest& q) {
	Ask(q);
	const Want w = WantOf(*q.clip);
	g.rowSize = ImVec2(q.rect.W(), q.rect.H());
	g.rows.push_back(w);
	if (q.live && !g.liveAsked) { g.liveAsked = true; g.live = w; }
	StageReply r;
	r.uv1 = ImVec2(1.0f, 1.0f);
	const std::string key = w.Key();
	if (q.live && g.liveKey == key) {
		r.texture = kTexFirstShot;
		RowCrop(r.uv0, r.uv1);
		return r;
	}
	auto it = g.stills.find(key);
	if (it == g.stills.end()) return r;
	it->second.used = g.frame;
	if (it->second.ready) r.texture = it->second.texture;
	return r;
}

void StopPose() {
	if (!g.posing) return;
	if (g.pose.library == ClipLibrary::Death) { DeathAnimPreview_Set(nullptr); DeathAnimPreview_SetHold(-1.0); }
	else { ActorAnim::StopPreview(); ActorAnim::SetPreviewHold(-1.0); }
	g.posing = false;
	g.shotOut = false;
}

void Forget() {
	StopPose();
	g.model.clear();
	g.liveKey.clear();
	g.visible = g.rootUp = false;
	g.madeAt = 0;
	g.retries = 0;
}

// The script's root on the HUD, built on first use and again whenever the HUD is a new one.
bool EnsureRoot() {
	g.bridge.Init();
	void* hud = AfxHookSource2_GetPanoramaHudPanel();
	if (!hud) { Forget(); g.context = nullptr; return false; }
	if (hud != g.context) { Forget(); g.context = hud; }
	g.bridge.SetContextPanel(hud);
	if (!g.bridge.CanRunScript() || !g.bridge.ContextPanel()) return false;
	if (g.rootUp && !FindChildById(hud, "MvmStageRoot")) Forget();
	if (!g.rootUp) { g.rootUp = g.bridge.RunScript(kModelStageJs); g.rootFrames = 0; }
	return g.rootUp;
}

// The model's path goes into a script: anything but a plain path is refused.
bool PlainPath(const std::string& s) {
	for (char c : s)
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '/' || c == '.' || c == '-')) return false;
	return !s.empty();
}

bool Near(float a, float b, float d) { return std::fabs(a - b) <= d; }

// Puts the panel behind the UI panel that asked, made anew for another model or another size. True once
// it is up with its character.
bool PlacePanel(const std::string& model) {
	const ULONGLONG now = GetTickCount64();
	const Rect in = g.within.Inset(1.0f);
	const float maxW = (g.stageAsked && g.stageWant.x >= 32.0f) ? std::min(S(330.0f), g.stageWant.x) : S(330.0f);
	const float maxH = (g.stageAsked && g.stageWant.y >= 32.0f) ? std::min(S(230.0f), g.stageWant.y) : S(230.0f);
	const ImVec2 size(std::floor(std::min(in.W(), maxW)), std::floor(std::min(in.H(), maxH)));
	if (size.x < 32.0f || size.y < 32.0f) return false;
	const bool same = Near(size.x, g.sizeSeen.x, 0.5f) && Near(size.y, g.sizeSeen.y, 0.5f);
	g.sizeFrames = same ? g.sizeFrames + 1 : 0;
	g.sizeSeen = size;
	if (++g.rootFrames < kRootFrames || g.sizeFrames < kSizeFrames) return false;

	const bool newSize = !Near(size.x, g.size.x, 0.5f) || !Near(size.y, g.size.y, 0.5f);
	const bool retryMake = g.retryAsked;
	if (Pawns() > 0 || g.model != model || retryMake) g.retries = 0;
	const bool noPawn = !retryMake && g.posing && g.model == model && Pawns() == 0 && now - g.madeAt > kNoPawnMs && g.retries < kMaxRetries;
	if (noPawn) ++g.retries;
	const Rect at = Rect::XYWH(std::floor(in.min.x), std::floor(in.min.y), size.x, size.y);
	const bool make = g.model != model || newSize || noPawn || retryMake;
	const bool moved = !g.visible || g.readyLeft > 0 || !Near(at.min.x, g.panel.min.x, 0.25f) || !Near(at.min.y, g.panel.min.y, 0.25f);
	if (make || moved) {
		char js[512];
		const float x = at.min.x / g.screen.x, y = at.min.y / g.screen.y, w = size.x / g.screen.x, h = size.y / g.screen.y;
		const int n = make
			? std::snprintf(js, sizeof(js), "$.MvmStage.make('%s',%.6f,%.6f,%.6f,%.6f);", model.c_str(), x, y, w, h)
			: std::snprintf(js, sizeof(js), "$.MvmStage.place(%.6f,%.6f,%.6f,%.6f);", x, y, w, h);
		if (n <= 0 || n >= (int)sizeof(js) || !g.bridge.RunScript(js)) return false;
		if (!Near(at.min.x, g.panel.min.x, 0.25f) || !Near(at.min.y, g.panel.min.y, 0.25f)) { g.poseFrames = 0; g.shotOut = false; }
		g.panel = at;
		g.visible = true;
	}
	if (make) {
		MvmDebugLog_LinefAlways("ui.modelstage", "panel made for %s, %.0fx%.0f%s", model.c_str(), size.x, size.y,
			noPawn ? " (the last one got no character)" : retryMake ? " (user refresh)" : "");
		StopPose();
		DeathAnimPreview_ForgetPawns();
		if (newSize) {
			if (!g.stills.empty()) {
				g.stills.clear();
				RendererRef().ReleaseAllShots();
			}
			g.nextTexture = kTexFirstShot + 1;
		}
		g.model = model;
		g.size = size;
		g.liveKey.clear();
		g.madeAt = now;
		g.readyLeft = kReadyFrames;
	}
	if (g.readyLeft > 0) {
		--g.readyLeft;
		g.bridge.RunScriptCached("$.MvmStage && $.MvmStage.ready();", "mvm/modelstage.ready");
	}
	return true;
}

void Pose(const Want& w, bool still) {
	if (g.posing && g.still == still && g.pose.SamePose(w)) { ++g.poseFrames; return; }
	StopPose();
	g.pose = w;
	g.still = still;
	g.posing = true;
	g.poseFrames = 0;
	const double hold = still ? w.duration * kStillAt : -1.0;
	if (w.library == ClipLibrary::Death) {
		DeathAnimPreview_Set(w.clip.c_str());
		DeathAnimPreview_SetHold(hold);
	} else {
		ActorAnim::SetPreview(w.clip, 1.0f, true, 0.0f, 0.0f);
		ActorAnim::SetPreviewHold(hold);
	}
}

// The first row without a picture, or null.
const Want* MissingStill() {
	for (const Want& w : g.rows) {
		if (w.model != g.model) continue;
		auto it = g.stills.find(w.Key());
		if (it == g.stills.end() || !it->second.ready) return &w;
	}
	return nullptr;
}

// The picture a row's clip is kept as; the one unused the longest gives its place.
Still& StillFor(const std::string& key) {
	auto it = g.stills.find(key);
	if (it != g.stills.end()) return it->second;
	uint64_t texture = 0;
	if (g.stills.size() >= kMaxStills) {
		auto old = g.stills.begin();
		for (auto i = g.stills.begin(); i != g.stills.end(); ++i)
			if (i->second.used < old->second.used) old = i;
		texture = old->second.texture;
		g.stills.erase(old);
	}
	Still s;
	s.texture = texture ? texture : (g.nextTexture - kTexFirstShot > 4096 ? (g.nextTexture = kTexFirstShot + 1) : g.nextTexture)++;
	s.used = g.frame;
	return g.stills[key] = s;
}

// Takes in the picture the renderer finished and asks for the next.
void Pictures() {
	Renderer& renderer = RendererRef();
	if (renderer.ShotEpoch() != g.epoch) { // the pictures went with their device
		g.epoch = renderer.ShotEpoch();
		g.stills.clear();
		g.nextTexture = kTexFirstShot + 1;
		g.liveKey.clear();
		g.shotOut = false;
	}
	if (g.shotOut) {
		if (renderer.ShotDone() < g.serial) return;
		g.shotOut = false;
		if (g.shotTexture == kTexFirstShot) g.liveKey = g.shotKey;
		else {
			auto it = g.stills.find(g.shotKey);
			if (it != g.stills.end()) it->second.ready = true;
		}
		if (g.still) return; // the next row's pose comes first
	}
	if (!g.posing || Pawns() == 0 || g.poseFrames < kPoseFrames || GetTickCount64() - g.madeAt < kSettleMs) return;
	g.shotKey = g.pose.Key();
	g.shotRect = g.panel.Inset(kEdge);
	if (g.still) {
		g.shotTexture = StillFor(g.shotKey).texture;
		ImVec2 a, b;
		RowCrop(a, b);
		g.shotRect = Rect(g.panel.min.x + g.size.x * a.x, g.panel.min.y + g.size.y * a.y, g.panel.min.x + g.size.x * b.x,
			g.panel.min.y + g.size.y * b.y);
	} else {
		g.shotTexture = kTexFirstShot;
		g.liveSeconds = g.pose.library == ClipLibrary::Death ? DeathAnimPreview_Seconds() : ActorAnim::PreviewSeconds();
	}
	++g.serial;
	g.shotOut = true;
}

} // namespace

void ModelStage_Install() {
	StageHost host;
	host.stage = &Stage;
	host.thumb = &Row;
	SetStageHost(host);
}

bool ModelStage_Active() { return g.posing; }

void ModelStage_FillShot(DrawSnapshot& s) {
	// Snapshot() runs right after Shell::Frame and before ModelStage_MainThreadFrame: if no card or
	// clip row asked for the stage this frame, skip the backdrop hole and shot to avoid a 1-frame stale
	// hole and an extra full-backbuffer copy on section leave.
	if (!g.stageAsked && !g.liveAsked && g.rows.empty()) return;
	if (g.visible) {
		s.hole[0] = g.panel.min.x; s.hole[1] = g.panel.min.y;
		s.hole[2] = g.panel.max.x; s.hole[3] = g.panel.max.y;
	}
	if (!g.shotOut) return;
	s.backdrop = true; // the pictures come out of the backdrop's copy of the frame
	s.shot.serial = g.serial;
	s.shot.texture = g.shotTexture;
	s.shot.rect[0] = g.shotRect.min.x; s.shot.rect[1] = g.shotRect.min.y;
	s.shot.rect[2] = g.shotRect.max.x; s.shot.rect[3] = g.shotRect.max.y;
	s.shot.w = (int)std::lround(g.shotRect.W());
	s.shot.h = (int)std::lround(g.shotRect.H());
}

void ModelStage_MainThreadFrame() {
	++g.frame;
	struct Asked { // the next frame asks again
		~Asked() { g.stageAsked = g.liveAsked = g.retryAsked = false; g.rows.clear(); g.within = Rect(); g.stageWant = ImVec2(); }
	} asked;

	// The preview's character lives in the loaded map: it does not outlast it.
	if (!WorldReady()) {
		if (g.rootUp && AfxHookSource2_GetPanoramaHudPanel() == g.context && g.bridge.CanRunScript() && g.bridge.ContextPanel()
			&& FindChildById(g.context, "MvmStageRoot"))
			g.bridge.RunScript("$.MvmStage && $.MvmStage.drop();");
		if (g.rootUp) Forget();
		if (!g.stills.empty()) {
			g.stills.clear();
			g.nextTexture = kTexFirstShot + 1;
			RendererRef().ReleaseAllShots();
		}
		return;
	}
	const Want* main = g.stageAsked ? &g.stage : (g.liveAsked ? &g.live : (g.rows.empty() ? nullptr : &g.rows[0]));
	if (!main || !PlainPath(main->model) || g.screen.x < 1.0f || g.screen.y < 1.0f) {
		StopPose();
		g.retries = 0;
		if (g.visible && EnsureRoot()) g.bridge.RunScript("$.MvmStage && $.MvmStage.hide();");
		g.visible = false;
		return;
	}
	if (!EnsureRoot() || !PlacePanel(main->model)) return;

	Pictures();
	if (g.shotOut && g.still) return; // the pose holds until its picture is in
	const Want* row = g.liveKey.empty() && g.stageAsked ? nullptr : MissingStill(); // the card is filled first
	Pose(row ? *row : *main, row != nullptr);
	const float turn = g.still ? 0.0f : g.turn;
	if (g.pose.library == ClipLibrary::Death) DeathAnimPreview_SetTurn(turn);
	else ActorAnim::SetPreviewTurn(turn);
}

} // namespace Ui
} // namespace Filmmaker
