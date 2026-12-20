#pragma once

// In-game Blender export controller (`mirv_filmmaker render blender ...`).
// Supports exporting:
//   0 = current map (standalone .blend)
//   1 = selected map area (cropped .blend around an in-game previewed 3D box, preserving sky/lighting)
//   2 = current demo sequence (captures scene data from the running game and builds an editable .blend)
// Also supports rendering the same area/range natively through CS2 and optionally generating matching
// native-vs-Blender comparison renders.

#include <sstream>
#include <string>

struct ImDrawList;

namespace advancedfx {
class ICommandArgs;
}

namespace Filmmaker {

struct RenderBlenderState {
	int mode = 2;                   // 0 Current map, 1 Selected map area, 2 Demo sequence
	int mapScope = 0;               // Demo: 0 shot, 1 selected area, 2 full map
	int engine = 0;                 // 0 Cycles, 1 EEVEE
	int resPreset = 0;              // 0 Game, 1 960x540, 2 640x360, 3 1280x720, 4 1920x1080
	int fps = 64;
	int lighting = 0;               // 0 Baked + Probes, 1 Authored lights, 2 Basic
	int quality = 1;                // 0 Preview (1024px), 1 Balanced (2048px), 2 Full (4096px)
	bool packTextures = true;
	bool matchComparison = false;   // Also render matching native & Blender comparison frames

	// Selected map area (Source world units for center, metres for half-extent radius).
	float areaCenter[3] = { 0.0f, 0.0f, 0.0f };
	bool areaCenterSet = false;
	float areaRadiusMetres = 24.0f;
	bool areaPreview = false;

	// Live job state & tool discovery
	bool running = false;
	int percent = 0;
	std::string phase;
	std::string lastError;
	std::string lastOutput;
	std::string mapName;
	std::string cacheDir;
	bool toolsReady = false;
	std::string toolsNote;
};

void RenderBlender_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);
void RenderBlender_AppendStateJson(std::ostringstream& ss);
void RenderBlender_DrawAreaOverlay(ImDrawList* drawList, float viewX, float viewY, float viewW, float viewH);
void RenderBlender_RunFrame();
void RenderBlender_Shutdown();

} // namespace Filmmaker
