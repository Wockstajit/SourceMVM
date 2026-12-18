#pragma once

#include <string>
#include <cstdint>

namespace Filmmaker {

bool RenderSceneCapture_Enabled();
void RenderSceneCapture_SetEnabled(bool enabled, uint64_t pov = 0);
uint64_t RenderSceneCapture_Pov();
uint64_t RenderSceneCapture_Viewer(int frameIndex);

// Open/append/close run alongside the camera frame map on the main thread.
bool RenderSceneCapture_Open(const std::wstring& takeDir);
void RenderSceneCapture_Collect(int frameIndex);
bool RenderSceneCapture_Append(int frameIndex, int demoTick);
bool RenderSceneCapture_Close();

// Published from the viewmodel calculation that supplies the game renderer.
void RenderSceneCapture_ViewmodelProjection(const float* offsets, const float* fov);
void RenderSceneCapture_ViewmodelHand(bool leftHanded);
bool RenderSceneCapture_WantsProjection();
void RenderSceneCapture_ViewProjection(int frameIndex, const float* projectionToWorld, const float* worldOffset);

bool RenderSceneCapture_WantsEvent(const char* name);
void RenderSceneCapture_GameEvent(const char* name, const char* eventData);
void RenderSceneCapture_Particle(const char* definition, int tick, bool firstPerson);

} // namespace Filmmaker
