// Fills the read model, one surface after another. The host calls FillModel once a frame; a new
// surface adds its Fill* call here and nowhere else, with the section keys that show it.
//
// While `mvm_debug` runs, this times every surface and logs the average and the worst frame per surface
// every 5 seconds ("nativeui.fill"), so the cost of the read model shows in the log. A single read of
// over 20 ms, which the user sees as a hitch, gets a line of its own ("nativeui.slow").

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "UiModelFill.h"

#include "../UiSection.h"
#include "../../Debug/MvmDebugLog.h"
#include "../../Cosmetics/CosmeticModelSwap.h"   // WarmSwapModels_Add: the catalog's agents
#include "../../Environment/EnvironmentScene.h"
#include "../../Props/Props.h"

#include <cstdio>
#include <sstream>
#include <string>

namespace Filmmaker {
namespace Ui {

namespace {

unsigned g_fillFrame = 0;

// ---- the timing probe
constexpr int kSurfaces = 17;
const char* const kSurfaceNames[kSurfaces] = { "shell", "demo", "path", "timeline", "follow", "scenekeys", "customize",
	"configcamera", "look", "sceneobjects", "effects", "nodes", "ragdolls", "bots", "render", "hud", "sceneeditor" };

struct Probe {
	bool on = false;
	LARGE_INTEGER freq{}, frameStart{}, last{};
	double sum[kSurfaces] = {}, worst[kSurfaces] = {};
	double frameSum = 0.0, frameWorst = 0.0;
	int frames = 0;
	double since = 0.0; // seconds since the last line

	void Begin() {
		on = MvmDebugLog_Active();
		if (!on) return;
		if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
		QueryPerformanceCounter(&frameStart);
		last = frameStart;
	}
	double Us(const LARGE_INTEGER& a, const LARGE_INTEGER& b) const {
		return (double)(b.QuadPart - a.QuadPart) * 1e6 / (double)freq.QuadPart;
	}
	void Lap(int i) {
		if (!on) return;
		LARGE_INTEGER now;
		QueryPerformanceCounter(&now);
		const double us = Us(last, now);
		sum[i] += us;
		if (us > worst[i]) worst[i] = us;
		if (us > 20000.0) MvmDebugLog_LinefAlways("nativeui.slow", "reading %s took %.0f ms", kSurfaceNames[i], us * 1e-3);
		last = now;
	}
	void End() {
		if (!on) return;
		const double us = Us(frameStart, last);
		frameSum += us;
		if (us > frameWorst) frameWorst = us;
		++frames;
		static LARGE_INTEGER prev{};
		since += prev.QuadPart ? Us(prev, last) * 1e-6 : 0.0;
		prev = last;
		if (since < 5.0 || frames <= 0) return;
		std::string line;
		char buf[96];
		for (int i = 0; i < kSurfaces; ++i) {
			snprintf(buf, sizeof(buf), " %s=%.0f/%.0f", kSurfaceNames[i], sum[i] / frames, worst[i]);
			line += buf;
		}
		MvmDebugLog_LinefAlways("nativeui.fill", "%d frames, avg/worst us: total=%.0f/%.0f%s", frames, frameSum / frames,
			frameWorst, line.c_str());
		*this = Probe();
		on = true;
	}
};

} // namespace

const std::string& SceneStateJson() {
	static std::string s_text;
	static unsigned s_frame = ~0u;
	if (s_frame != g_fillFrame) {
		s_frame = g_fillFrame;
		std::ostringstream o;
		Environment::AppendStateJson(o);
		Props_AppendStateJson(o);
		s_text = o.str();
	}
	return s_text;
}

void FillModel(Model& m, const char* shown) {
	++g_fillFrame;
	static Probe probe;
	probe.Begin();

	// Every frame: the shell, the timeline (demo, camera path, scene keys) and the HUDs read these.
	FillShellModel(m.shell); probe.Lap(0);
	FillDemoModel(m.demo); probe.Lap(1);
	FillPathModel(m.path); probe.Lap(2);
	FillTimelineModel(m.timeline); probe.Lap(3);
	FillSceneKeysModel(m.sceneKeys); probe.Lap(5);
	FillHudModel(m.hud); probe.Lap(15);

	// A section's own surfaces every frame while it shows. The others take turns, one a frame, while the
	// editor is up (a section may read another's model: Bots reads Follow, the timeline the render
	// range), so each stays a few frames fresh at the cost of one; none while the editor is closed. A key
	// the shell has not resolved yet fills everything.
	constexpr int kTurns = 11;
	const std::string key = shown ? shown : "";
	const bool all = shown && !FindSection(key.c_str());
	static int s_turn = 0;
	const int turn = shown ? s_turn++ % kTurns : -1;
	auto shows = [&](int i, const char* a, const char* b = nullptr) { return all || i == turn || key == a || (b && key == b); };

	if (shows(0, "camera.follow", "config.bots")) FillFollowModel(m.follow);
	probe.Lap(4);
	if (shows(1, "camera.customize", "config.customize")) {
		FillCustomizeModel(m.customize);
		// Queue the catalog's agent models for warming (Filmmaker.cpp loads one a frame while Customize is up).
		static unsigned s_warmedRevision = 0;
		if (m.customize.catalogRevision != s_warmedRevision && !m.customize.catalog[CustomizeModel::Agent].empty()) {
			s_warmedRevision = m.customize.catalogRevision;
			for (const CustomizeModel::Item& it : m.customize.catalog[CustomizeModel::Agent]) WarmSwapModels_Add(it.model.c_str());
		}
	}
	probe.Lap(6);
	if (shows(2, "config.camera")) FillConfigCameraModel(m.configCamera);
	probe.Lap(7);
	if (shows(3, "config.look")) FillLookModel(m.look);
	probe.Lap(8);
	if (shows(4, "config.look", "config.scene")) FillSceneObjectsModel(m.sceneObjects);
	probe.Lap(9);
	if (shows(5, "config.effects")) FillEffectsModel(m.effects);
	probe.Lap(10);
	if (shows(6, "config.nodes")) FillNodesModel(m.nodes);
	probe.Lap(11);
	if (shows(7, "config.ragdolls")) FillRagdollsModel(m.ragdolls);
	probe.Lap(12);
	if (shows(8, "config.bots")) FillBotsModel(m.bots);
	probe.Lap(13);
	if (shows(9, "render")) FillRenderModel(m.render);
	probe.Lap(14);
	if (shows(10, "config.scene")) FillSceneEditorModel(m.sceneEditor);
	probe.Lap(16);
	probe.End();
}

} // namespace Ui
} // namespace Filmmaker
