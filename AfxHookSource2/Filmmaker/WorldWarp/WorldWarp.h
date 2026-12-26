#pragma once

// World Effects (WorldWarp): Little Planet, Inception, Rolling Horizon, World Wave, World Fold.
// Settings, presets, where the bend stands in the map, console commands and the engine settings a bend
// needs. The drawing is in WorldWarpRender.h. The camera is only read, never changed.

#include "WorldWarpMath.h"

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker {

namespace WorldWarp { struct FrameInput; }

WorldWarp::Settings WorldWarp_Get();
// A mode is chosen. It is drawn once a demo or map is on screen: World Effects never touch the main menu
// or a loading screen.
bool WorldWarp_Active();
uint32_t WorldWarp_SettingsGeneration();
void WorldWarp_SetMode(WorldWarp::Mode m, bool applyPresetDefaults = false);
void WorldWarp_Reset();
bool WorldWarp_PlaceOriginAtCamera();

// Main thread, once a frame: engine settings on and off.
void WorldWarp_RunMainThreadFrame();

// Main thread, with the finished camera (after Smooth View). `gameCamera`: the view is the game's own
// (first person, chase or roaming), not a camera path or free camera of this tool.
void WorldWarp_NoteView(bool gameCamera, const float origin[3]);

// Engine thread, once a frame after the camera is set. False when nothing has to reach the renderer.
// worldToClip: row-major, the matrix the frame is drawn with. skyboxScale: the map's 3D skybox scale, 0
// when it is not known.
bool WorldWarp_PrepareFrame(const float worldToClip[16], double demoTime, float skyboxScale, WorldWarp::FrameInput& out);

void WorldWarp_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);

} // namespace Filmmaker
