#define NOMINMAX
#include "WorldWarp.h"
#include "WorldWarpConvars.h"
#include "WorldWarpRender.h"

#include "../WorldReady.h"
#include "../Movie/CameraBridge.h"
#include "../Movie/NativeDemoBar.h"
#include "../Environment/MapCollisionGrid.h"
#include "../../ClientEntitySystem.h"
#include "../../../Shared/AfxConsole.h"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace Filmmaker {
namespace {

std::mutex g_mutex;
WorldWarp::Settings g_settings;
std::atomic<int> g_activeMode{ 0 };
std::atomic<uint32_t> g_settingsGen{ 1 };
std::atomic<bool> g_onScreen{ false };        // a demo or map is shown, not the main menu or a loading screen
std::atomic<bool> g_placeAgain{ true };       // the next view places the bend anew
std::atomic<uint32_t> g_renderFlags{ WorldWarp::kDefaultFlags };

// Where the bend stands, worked out with the view (main thread) and handed to the renderer with the
// frame that shows it (engine thread).
struct Placement {
	WorldWarp::Vec3 anchor;
	bool onPlayer = false;
	bool valid = false;
};
std::mutex g_placementMutex;
Placement g_placement;

float FloorBelow(WorldWarp::Vec3 eye) {
	Environment::SurfaceHit hit;
	if (Environment::MapCollisionRaycast({ eye.x, eye.y, eye.z }, { 0.0f, 0.0f, -1.0f }, 8192.0f, hit)) return hit.position.z;
	return eye.z - WorldWarp::kEyeHeight;
}

} // namespace

WorldWarp::Settings WorldWarp_Get() {
	std::lock_guard<std::mutex> lock(g_mutex);
	return g_settings;
}

bool WorldWarp_Active() {
	return g_activeMode.load(std::memory_order_relaxed) != (int)WorldWarp::Mode::Off;
}

uint32_t WorldWarp_SettingsGeneration() {
	return g_settingsGen.load(std::memory_order_acquire);
}

void WorldWarp_SetMode(WorldWarp::Mode m, bool applyPresetDefaults) {
	std::lock_guard<std::mutex> lock(g_mutex);
	if (applyPresetDefaults || g_settings.mode != m) g_placeAgain.store(true, std::memory_order_release);
	if (applyPresetDefaults) {
		WorldWarp::Settings s = WorldWarp::PresetFor(m);
		if (m == WorldWarp::Mode::WorldFold) { // the street in view is the one that stands up
			double origin[3] = {}, angles[3] = {}, fov = 90.0;
			CameraBridge_GetCurrentCamera(origin, angles, fov);
			if (std::isfinite(angles[1])) s.foldAxisYaw = WorldWarp::FoldYawAhead((float)angles[1]);
		}
		s.useSceneOrigin = g_settings.useSceneOrigin;
		std::memcpy(s.origin, g_settings.origin, sizeof(s.origin));
		g_settings = s;
	} else {
		g_settings.mode = m;
	}
	g_activeMode.store((int)g_settings.mode, std::memory_order_release);
	g_settingsGen.fetch_add(1, std::memory_order_release);
	if (g_settings.mode != WorldWarp::Mode::Off) WorldWarp::EnsureWorker();
}

void WorldWarp_Reset() {
	std::lock_guard<std::mutex> lock(g_mutex);
	g_settings = WorldWarp::Settings{};
	g_activeMode.store((int)WorldWarp::Mode::Off, std::memory_order_release);
	g_settingsGen.fetch_add(1, std::memory_order_release);
}

bool WorldWarp_PlaceOriginAtCamera() {
	double origin[3] = {}, angles[3] = {}, fov = 90.0;
	CameraBridge_GetCurrentCamera(origin, angles, fov);
	std::lock_guard<std::mutex> lock(g_mutex);
	g_settings.useSceneOrigin = true;
	for (int i = 0; i < 3; ++i) g_settings.origin[i] = (float)origin[i];
	g_settingsGen.fetch_add(1, std::memory_order_release);
	return true;
}

void WorldWarp_NoteView(bool gameCamera, const float origin[3]) {
	static WorldWarp::BendAnchor s_bend;
	Placement now;
	if (WorldWarp_Active() && g_onScreen.load(std::memory_order_relaxed)) {
		WorldWarp::Vec3 eye{ origin[0], origin[1], origin[2] };
		if (gameCamera) {
			constexpr int kFixed = 1, kChase = 3, kRoaming = 4;
			// The demo HUD knows both for sure; without one (offline play) the engine is asked.
			int mode = NativeDemoBar_ObserverMode(), pawn = NativeDemoBar_SpectatedPawn();
			if (mode < 0 || pawn < 0) {
				mode = AfxGetLocalObserverState(nullptr);
				pawn = AfxGetSpectatedPawnIndex();
			}
			now.onPlayer = pawn >= 0 && mode != kFixed && mode != kRoaming;
			// A chase camera circles its player: the bend stays under the player, not under the camera.
			if (now.onPlayer && mode == kChase)
				if (auto* player = (CEntityInstance*)g_GetEntityFromIndex(*g_pEntityList, pawn)) {
					float at[3] = {};
					player->GetRenderEyeOrigin(at);
					eye = { at[0], at[1], at[2] };
				}
		}
		if (g_placeAgain.exchange(false, std::memory_order_acq_rel)) s_bend = {};
		now.anchor = s_bend.Update(WorldWarp_Get(), eye, now.onPlayer, FloorBelow);
		now.valid = true;
	}
	std::lock_guard<std::mutex> lock(g_placementMutex);
	g_placement = now;
}

bool WorldWarp_PrepareFrame(const float worldToClip[16], double demoTime, float skyboxScale, WorldWarp::FrameInput& out) {
	static bool s_sent = false;
	double camera[3] = {};
	if (!WorldWarp_Active() && !s_sent) return false;
	out = {};
	const WorldWarp::Settings s = WorldWarp_Get();
	out.flags = g_renderFlags.load(std::memory_order_relaxed);
	Placement placement;
	{
		std::lock_guard<std::mutex> lock(g_placementMutex);
		placement = g_placement;
	}
	if (WorldWarp_Active() && placement.valid && WorldWarp::CameraFromWorldToClip(worldToClip, camera)) {
		out.bend = true;
		std::memcpy(out.worldToClip, worldToClip, sizeof(out.worldToClip));
		const WorldWarp::Vec3 eye{ (float)camera[0], (float)camera[1], (float)camera[2] };
		out.world = WorldWarp::BuildWarp(s, eye, placement.anchor, demoTime, placement.onPlayer);
		if ((out.flags & WorldWarp::kFlagSkybox) && WorldWarp::SkyboxFollows(s)) {
			out.skyFollows = true;
			out.sky = out.world;
			out.sky.skyScale = skyboxScale > 0.0f ? skyboxScale : 16.0f; // 16 is what CS2's maps use
		}
	}
	const bool send = out.bend || s_sent; // once more after the last one, so the renderer lets go
	s_sent = out.bend;
	return send;
}

void WorldWarp_RunMainThreadFrame() {
	const bool onScreen = WorldReady();
	if (onScreen != g_onScreen.exchange(onScreen, std::memory_order_relaxed)) g_placeAgain.store(true, std::memory_order_release);
	WorldWarp::Convars_Run(onScreen && WorldWarp_Active());
}

static bool SetDebug(const char* name, bool on) {
	static const struct { const char* name; uint32_t flag; } kFlags[] = {
		{ "tess", WorldWarp::kFlagTessellate }, { "prepass", WorldWarp::kFlagPrepass }, { "exactdepth", WorldWarp::kFlagExactDepth },
		{ "skybox", WorldWarp::kFlagSkybox }, { "backfaces", WorldWarp::kFlagBackfaces },
		{ "picture", WorldWarp::kFlagPicture }, { "straight", WorldWarp::kFlagStraight },
	};
	for (const auto& f : kFlags) {
		if (0 != _stricmp(name, f.name)) continue;
		if (on) g_renderFlags.fetch_or(f.flag, std::memory_order_relaxed);
		else g_renderFlags.fetch_and(~f.flag, std::memory_order_relaxed);
		return true;
	}
	return WorldWarp::Convars_SetGroup(name, on);
}

void WorldWarp_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	if (argc < 3) {
		advancedfx::Message(
			"%s worldwarp mode <off|littleplanet|inception|horizon|wave|fold> [preset]\n"
			"%s worldwarp set <key> <value>\n"
			"%s worldwarp origin camera|clear|<x> <y> <z>\n"
			"%s worldwarp reset | status\n"
			"%s worldwarp debug <tess|prepass|exactdepth|skybox|backfaces|picture|straight|cull|gpu|occlusion|size|light|hud> <0|1>\n"
			"%s worldwarp probe\n",
			cmd, cmd, cmd, cmd, cmd, cmd);
		return;
	}
	const char* sub = args->ArgV(2);
	if (0 == _stricmp(sub, "off")) {
		WorldWarp_SetMode(WorldWarp::Mode::Off, false);
		return;
	}
	if (0 == _stricmp(sub, "reset")) {
		WorldWarp_Reset();
		return;
	}
	if (0 == _stricmp(sub, "mode") || 0 == _stricmp(sub, "preset")) {
		if (argc < 4) return;
		WorldWarp::Mode m = WorldWarp::Mode::Off;
		if (!WorldWarp::ModeFromToken(args->ArgV(3), m)) {
			advancedfx::Warning("%s worldwarp: unknown mode '%s'.\n", cmd, args->ArgV(3));
			return;
		}
		const bool preset = (0 == _stricmp(sub, "preset")) || (argc >= 5 && 0 == _stricmp(args->ArgV(4), "preset"));
		WorldWarp_SetMode(m, preset);
		return;
	}
	if (0 == _stricmp(sub, "origin")) {
		if (argc < 4) return;
		const char* a = args->ArgV(3);
		if (0 == _stricmp(a, "camera") || 0 == _stricmp(a, "here")) {
			WorldWarp_PlaceOriginAtCamera();
			return;
		}
		if (0 == _stricmp(a, "clear") || 0 == _stricmp(a, "off")) {
			std::lock_guard<std::mutex> lock(g_mutex);
			g_settings.useSceneOrigin = false;
			g_placeAgain.store(true, std::memory_order_release);
			g_settingsGen.fetch_add(1, std::memory_order_release);
			return;
		}
		if (argc >= 6) {
			std::lock_guard<std::mutex> lock(g_mutex);
			g_settings.useSceneOrigin = true;
			g_settings.origin[0] = (float)std::atof(args->ArgV(3));
			g_settings.origin[1] = (float)std::atof(args->ArgV(4));
			g_settings.origin[2] = (float)std::atof(args->ArgV(5));
			g_settingsGen.fetch_add(1, std::memory_order_release);
			return;
		}
		return;
	}
	if (0 == _stricmp(sub, "set") && argc >= 5) {
		const char* k = args->ArgV(3);
		const float v = (float)std::atof(args->ArgV(4));
		if (!std::isfinite(v)) return;
		using WorldWarp::Clamp;
		std::lock_guard<std::mutex> lock(g_mutex);
		if (0 == _stricmp(k, "planetRadius")) g_settings.planetRadius = Clamp(v, 300.0f, 4000.0f);
		else if (0 == _stricmp(k, "planetFlatRadius")) g_settings.planetFlatRadius = Clamp(v, 0.0f, 1500.0f);
		else if (0 == _stricmp(k, "horizonBend")) g_settings.horizonBend = Clamp(v, -2.5f, 2.5f);
		else if (0 == _stricmp(k, "horizonFlatRadius")) g_settings.horizonFlatRadius = Clamp(v, 0.0f, 2500.0f);
		else if (0 == _stricmp(k, "horizonCurve")) g_settings.horizonCurve = Clamp(v, 1.1f, 3.5f);
		else if (0 == _stricmp(k, "waveHeight")) g_settings.waveHeight = Clamp(v, 0.0f, 600.0f);
		else if (0 == _stricmp(k, "waveLength")) g_settings.waveLength = Clamp(v, 64.0f, 4000.0f);
		else if (0 == _stricmp(k, "waveSpeed")) g_settings.waveSpeed = Clamp(v, -20.0f, 20.0f);
		else if (0 == _stricmp(k, "waveDirection")) g_settings.waveDirection = Clamp(v, 0.0f, 360.0f);
		else if (0 == _stricmp(k, "waveRadial")) g_settings.waveRadial = v > 0.5f;
		else if (0 == _stricmp(k, "waveFlatRadius")) g_settings.waveFlatRadius = Clamp(v, 0.0f, 1500.0f);
		else if (0 == _stricmp(k, "foldAngle")) g_settings.foldAngle = Clamp(v, -180.0f, 180.0f);
		else if (0 == _stricmp(k, "foldAxisYaw")) g_settings.foldAxisYaw = Clamp(v, 0.0f, 360.0f);
		else if (0 == _stricmp(k, "foldOffset")) g_settings.foldOffset = Clamp(v, -2500.0f, 2500.0f);
		else if (0 == _stricmp(k, "foldSoftness")) g_settings.foldSoftness = Clamp(v, 0.0f, 2000.0f);
		else if (0 == _stricmp(k, "foldFlipSide")) g_settings.foldFlipSide = v > 0.5f;
		else if (0 == _stricmp(k, "useSceneOrigin")) g_settings.useSceneOrigin = v > 0.5f;
		else advancedfx::Warning("%s worldwarp: unknown key '%s'.\n", cmd, k);
		g_settingsGen.fetch_add(1, std::memory_order_release);
		return;
	}
	if (0 == _stricmp(sub, "debug") && argc >= 5) {
		const bool on = std::atoi(args->ArgV(4)) != 0;
		if (!SetDebug(args->ArgV(3), on)) {
			advancedfx::Warning("%s worldwarp: unknown debug switch '%s'.\n", cmd, args->ArgV(3));
			return;
		}
		g_settingsGen.fetch_add(1, std::memory_order_release);
		advancedfx::Message("worldwarp: %s %s\n", args->ArgV(3), on ? "on" : "off");
		return;
	}
	if (0 == _stricmp(sub, "probe")) {
		WorldWarp::RequestProbe();
		advancedfx::Message("worldwarp: the next bent frame is read back, see worldwarp.probe in the mvm_debug log\n");
		return;
	}
	if (0 == _stricmp(sub, "status")) {
		const WorldWarp::Settings s = WorldWarp_Get();
		const uint32_t flags = g_renderFlags.load(std::memory_order_relaxed);
		Placement at;
		{
			std::lock_guard<std::mutex> lock(g_placementMutex);
			at = g_placement;
		}
		advancedfx::Message("worldwarp: mode=%s onScreen=%d pinned=%d stands at (%.0f %.0f %.0f) onPlayer=%d\n",
			WorldWarp::ModeToken(s.mode), g_onScreen.load() ? 1 : 0, s.useSceneOrigin ? 1 : 0,
			at.anchor.x, at.anchor.y, at.anchor.z, at.onPlayer ? 1 : 0);
		advancedfx::Message("worldwarp: tess=%d prepass=%d exactdepth=%d skybox=%d backfaces=%d\n",
			flags & WorldWarp::kFlagTessellate ? 1 : 0, flags & WorldWarp::kFlagPrepass ? 1 : 0, flags & WorldWarp::kFlagExactDepth ? 1 : 0,
			flags & WorldWarp::kFlagSkybox ? 1 : 0, flags & WorldWarp::kFlagBackfaces ? 1 : 0);
		advancedfx::Message("worldwarp: %s\n", WorldWarp::DescribeRenderer().c_str());
		advancedfx::Message("worldwarp: %s\n", WorldWarp::Convars_Describe().c_str());
		return;
	}
	// Shorthand: `mirv_filmmaker worldwarp littleplanet`
	WorldWarp::Mode m = WorldWarp::Mode::Off;
	if (WorldWarp::ModeFromToken(sub, m)) {
		WorldWarp_SetMode(m, true);
		return;
	}
	advancedfx::Warning("%s worldwarp: unknown subcommand '%s'.\n", cmd, sub);
}

} // namespace Filmmaker
