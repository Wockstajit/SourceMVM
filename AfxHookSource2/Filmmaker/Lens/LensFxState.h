#pragma once

// Shared lens controls, presets, masks and renderer snapshots. No graphics API or game engine.
// D3D11 and D3D9 use the same parameter table and command surface.
#include "LensFxMath.h"
#include <sstream>
#include <string>
#include <vector>

namespace advancedfx { class ICommandArgs; }
namespace Filmmaker {

Lens::Values LensFx_Get();
// The values with the game's keyed ones over them (CS2: Scene Keys' `lens.<key>`): what the render
// uses this frame. CONFIG, presets and `lens` reads keep the authored values.
Lens::Values LensFx_GetKeyed();
// True when lens rain is on (CS2's Lens/LensRain.cpp draws it; the depth of field and flare do not need it).
bool LensFx_RainOn();

// Sets one parameter by key ("dof.focus"), clamped to its range. False for an unknown key.
bool LensFx_Set(const char* key, double value);
void LensFx_ResetGroup(Lens::Group group);
bool LensFx_Preset(Lens::Group group, const char* name);

// True when either effect is switched on -- the only test the render hook needs before doing work.
bool LensFx_Active();
// Which one part of the lens the picture shows on its own (the dof and flare debug views, the rain
// preview), or the whole picture.
enum class LensPreview { Picture, Dof, Flare, Rain };
LensPreview LensFx_GetPreview();
// True when depth of field is on: the render hook then keeps CS2's smoke absorbance and the smoke
// spheres for the frame.
bool LensFx_DofOn();
// True when the lens flare is on: the main thread then keeps the sky's sun direction fresh
// so the sun can flare.
bool LensFx_FlareOn();
// True when the flare is on and the sun flares (flare.sun above 0): CS2's render thread then looks
// for the sun disc the game draws (LensSunLocator.h).
bool LensFx_SunFlares();

// Which built-in custom iris is loaded ("" when the custom slot holds a file or nothing).
bool LensFx_SetBuiltInIris(const char* name);
bool LensFx_LoadIrisFile(const char* path, std::string* error);

// Appends `,"lens":{...}` for the Config panel's state blob.
// liveCounters adds the frame counter (`lens state`); the Config panel leaves it out, because a value
// that changes every frame made the panel re-render every frame.
void LensFx_AppendStateJson(std::ostringstream& out, bool liveCounters = false);

void LensFx_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);

// What each game's lens adds to the shared state (CS2: Lens/LensFx.cpp, CS:S: SourceLens.cpp).
// Lays the game's keyed values over v (CS2: Scene Keys); called under the lens lock.
void LensHost_ApplyKeys(Lens::Values& v);
// Wipes the drops off the lens. False when the game has no lens rain.
bool LensHost_ClearRain();

struct LensMaskImage {
	unsigned width = 0, height = 0;
	std::vector<unsigned char> pixels; // one byte per texel, 255 = light passes
	unsigned serial = 0;
	std::string label;
};

struct LensRenderState {
    Lens::Values values;
    LensMaskImage iris, dirt;
    bool irisChanged = false, dirtChanged = false;
};
// Copies masks only when their serial differs from the renderer's uploaded serial. The values are
// the keyed ones (LensFx_GetKeyed).
LensRenderState LensFx_ReadRenderState(unsigned irisSerial,unsigned dirtSerial);
void LensFx_SetRenderStatus(const char* status);
void LensFx_NoteRenderedFrame();
// The last frame's horizontal view and the focal length the depth of field used with it (render
// thread writes, the panel reads): with dof.followFov on, this is the only place the panel learns
// the lens it gets.
void LensFx_NoteLiveLens(float hFovDeg, float focalMm);
// Picture changes only: tuning and mask edits invalidate cached frames; status/counters do not.
uint64_t LensFx_PictureRevision();

} // namespace Filmmaker
