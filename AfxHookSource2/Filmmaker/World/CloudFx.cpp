#include "WorldTransient.h"
#include "CloudFx.h"

#include "../Debug/MvmDebugLog.h" // MvmDebugLog_Linef
#include "../../SceneSystem.h"
#include "../../../Shared/AfxConsole.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace Filmmaker {

namespace {

// Parameters this module drives, and how many floats each occupies.
//
// The g_v* ones are vectors. Only the first two components are written: these are UV scales and
// pan speeds, so components 2 and 3 are padding, and multiplying padding is how you turn a
// working material into a corrupt one.
struct CloudParam {
	const char* name;
	int floats;        // how many components to scale
};

const CloudParam kDensityParams[]    = { { "g_flOpacityScale", 1 } };
const CloudParam kBrightnessParams[] = { { "g_flColorBoost",   1 } };
const CloudParam kSizeParams[]       = {
	{ "g_vMask1Scale", 2 }, { "g_vMask2Scale", 2 }, { "g_vMask3Scale", 2 }
};
const CloudParam kDriftParams[]      = {
	{ "g_vMask1PanSpeed", 2 }, { "g_vMask2PanSpeed", 2 }, { "g_vMask3PanSpeed", 2 }
};

float g_density    = kCloudDefault;
float g_brightness = kCloudDefault;
float g_size       = kCloudDefault;
float g_drift      = kCloudDefault;
int   g_materialCount = 0;
bool  g_cloudDirty = false;
// The Environment's sky is up (CloudFx_SetEnvironmentHidden). `g_hiddenApplied`: the zero has been
// written to this level's materials; `g_hiddenRetry` counts the frames to the next look for them.
bool  g_environmentHidden = false, g_hiddenApplied = false;
int   g_hiddenRetry = 0, g_hiddenTries = 0;
// How many materials the level had loaded at the last walk: once the hide is written, a walk runs
// again only when that number has changed, so a cloud material registered later is caught too.
uint64_t g_hiddenTotal = 0;

struct CachedCloudMat {
	CMaterial2* mat = nullptr;
	std::string name;
};
uint64_t g_cachedMatCount = 0;
std::vector<CachedCloudMat> g_cachedClouds;
// A slot can finish loading, or swap materials, without the count moving, so a list this old is read again.
constexpr unsigned long long kMaterialCacheMs = 1000;
unsigned long long g_cachedMatMs = 0;

static bool GetMaterialsSeh(GetMaterialsArrayResult* out) {
	__try {
		g_pCResourceSystem->GetMaterials(out);
		return true;
	} __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static bool ReadCloudSlotSeh(CMaterial2*** slots, uint64_t index, CMaterial2** out) {
	__try {
		CMaterial2** slot = slots ? slots[index] : nullptr;
		if (!slot || (uintptr_t)slot == (uintptr_t)-1) { *out = nullptr; return true; }
		CMaterial2* mat = *slot;
		if (!mat || (uintptr_t)mat == (uintptr_t)-1) { *out = nullptr; return true; }
		*out = mat;
		return true;
	} __except (EXCEPTION_EXECUTE_HANDLER) { *out = nullptr; return false; }
}

static bool ReadCloudNameSeh(CMaterial2* mat, char* buf, size_t cap) {
	__try {
		return SceneSystem_MaterialName(mat, buf, cap) && buf[0] != '\0';
	} __except (EXCEPTION_EXECUTE_HANDLER) { buf[0] = '\0'; return false; }
}

uint64_t LoadedMaterialCount() {
	GetMaterialsArrayResult materials = { 0 };
	if (!g_pCResourceSystem || !GetMaterialsSeh(&materials)) return 0;
	return materials.count;
}

// Authored values, keyed by material name then parameter name. Captured the first time a
// parameter is touched, so a restore always writes back what the MAP shipped -- not whatever a
// previous override left behind.
std::map<std::pair<CMaterial2*, std::string>, std::map<std::string, std::vector<float>>> g_snapshots;

bool AnyOverride() {
	return g_density != kCloudDefault || g_brightness != kCloudDefault
		|| g_size != kCloudDefault || g_drift != kCloudDefault;
}

float Clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Writes one parameter group on one material. `restore` ignores the multiplier and puts the
// snapshot back.
void ApplyGroup(CMaterial2* mat, const std::string& matName,
                const CloudParam* params, int count, float mul, bool restore) {
	for (int i = 0; i < count; ++i) {
		float* p = SceneSystem_FindMaterialParam(mat, params[i].name);
		if (!p) continue; // not every cloud material carries every parameter

		const auto key=std::make_pair(mat,matName);
        if (restore && g_snapshots.find(key)==g_snapshots.end()) continue;
        std::map<std::string, std::vector<float>>& perMat = g_snapshots[key];
		std::map<std::string, std::vector<float>>::iterator it = perMat.find(params[i].name);
		if (it == perMat.end()) {
            if (restore) continue;
			std::vector<float> snap;
			for (int c = 0; c < params[i].floats; ++c) snap.push_back(p[c]);
			it = perMat.insert(std::make_pair(std::string(params[i].name), snap)).first;
		}

		for (int c = 0; c < params[i].floats; ++c) {
			p[c] = restore ? it->second[c] : it->second[c] * mul;
		}
	}
}

void RebuildCloudCache(const GetMaterialsArrayResult& materials) {
	g_cachedClouds.clear();
	for (uint64_t i = 0; i < materials.count; ++i) {
		CMaterial2* mat = nullptr;
		if (!ReadCloudSlotSeh(materials.pArrMaterials, i, &mat) || !mat) continue;
		char nameBuf[512];
		if (!ReadCloudNameSeh(mat, nameBuf, sizeof(nameBuf))) continue;
		if (!std::strstr(nameBuf, "clouds")) continue;
		g_cachedClouds.push_back(CachedCloudMat{ mat, std::string(nameBuf) });
	}
	g_cachedMatCount = materials.count;
	g_cachedMatMs = GetTickCount64();
}

void ForEachCloudMaterial(bool restore) {
	GetMaterialsArrayResult materials = { 0 };
	if (!g_pCResourceSystem || !GetMaterialsSeh(&materials)) return;

	if (materials.count != g_cachedMatCount || GetTickCount64() - g_cachedMatMs >= kMaterialCacheMs || (g_cachedClouds.empty() && materials.count > 0)) {
		RebuildCloudCache(materials);
	} else {
		// Verify cached pointers still resolve to their expected material names.
		bool valid = true;
		for (const auto& entry : g_cachedClouds) {
			char nameBuf[512];
			if (!ReadCloudNameSeh(entry.mat, nameBuf, sizeof(nameBuf)) || entry.name != nameBuf) {
				valid = false;
				break;
			}
		}
		if (!valid) RebuildCloudCache(materials);
	}

	const float effDensity    = g_environmentHidden ? 0.f : float(WorldTransient::Number("cloudDensity", g_density));
	const float effBrightness = float(WorldTransient::Number("cloudBrightness", g_brightness));
	const float effSize       = float(WorldTransient::Number("cloudSize", g_size));
	const float effDrift      = float(WorldTransient::Number("cloudDrift", g_drift));

	int touched = 0;
	for (const auto& entry : g_cachedClouds) {
		ApplyGroup(entry.mat, entry.name, kDensityParams,    1, effDensity,    restore);
		ApplyGroup(entry.mat, entry.name, kBrightnessParams, 1, effBrightness, restore);
		ApplyGroup(entry.mat, entry.name, kSizeParams,       3, effSize,       restore);
		ApplyGroup(entry.mat, entry.name, kDriftParams,      3, effDrift,      restore);

		SceneSystem_UpdateMaterial(entry.mat);
		++touched;
	}
	g_materialCount = touched;

	MvmDebugLog_Linef("world.clouds", "%s %d material(s) density=%.2f bright=%.2f size=%.2f drift=%.2f",
		restore ? "restored" : "applied", touched, g_density, g_brightness, g_size, g_drift);
}

} // namespace

void CloudFx_OnLevelInit() {
    if (!g_snapshots.empty()) ForEachCloudMaterial(true);
    g_snapshots.clear();g_materialCount=0;g_cloudDirty=false;
    g_cachedClouds.clear();g_cachedMatCount=0;
    // A new level's materials come back as authored: the Environment's hide has to be written again.
    g_hiddenApplied=false;g_hiddenRetry=0;g_hiddenTries=0;g_hiddenTotal=0;
    MvmDebugLog_Linef("environment.baseline","cloud materials restored and generation released");
}
void CloudFx_Apply() { g_cloudDirty = false; ForEachCloudMaterial(false); }
void CloudFx_RunFrame() {
	if (g_cloudDirty) {
		g_cloudDirty = false;
		ForEachCloudMaterial(false);
	}
}

void CloudFx_SetEnvironmentHidden(bool hidden) {
	if (hidden != g_environmentHidden) {
		g_environmentHidden = hidden;
		g_hiddenApplied = false; g_hiddenRetry = 0; g_hiddenTries = 0; g_hiddenTotal = 0;
		// Letting go: back to the user's multipliers (authored x 1 when there are none).
		if (!hidden) { if (!g_snapshots.empty()) ForEachCloudMaterial(false); return; }
	}
	if (!hidden) return;
	// The walk over every loaded material is not free, so it runs at most every two seconds. While
	// the map's cloud materials have not turned up yet (still loading, or a map with none) it is
	// tried ten times. After that, and once the hide is written, it runs again only when the level
	// has loaded more materials: a level can register its cloud materials one by one, and a hide
	// written on the first stayed off the later ones.
	if (g_hiddenRetry > 0) { --g_hiddenRetry; return; }
	g_hiddenRetry = 120;
	const uint64_t total = LoadedMaterialCount();
	if (g_hiddenApplied && total == g_hiddenTotal) return;
	g_hiddenTotal = total;
	ForEachCloudMaterial(false);
	g_hiddenApplied = g_materialCount > 0 || ++g_hiddenTries >= 10;
	MvmDebugLog_LinefAlways("world.clouds", "environment sky hides the map's clouds: %d material(s)%s",
		g_materialCount, g_hiddenApplied ? "" : ", looking again");
}

bool CloudFx_HasOverride() {
	return g_density != kCloudDefault || g_brightness != kCloudDefault
		|| g_size != kCloudDefault || g_drift != kCloudDefault;
}

void CloudFx_ResetAll() {
	g_cloudDirty = false;
	if (!g_snapshots.empty()) {
		// Restore with the CURRENT multipliers still in place -- ForEachCloudMaterial ignores them
		// in restore mode -- then clear, so a later Apply() re-snapshots from clean values.
		ForEachCloudMaterial(true);
		g_snapshots.clear();
	}
	g_density = g_brightness = g_size = g_drift = kCloudDefault;
}

void CloudFx_SetDensity(float mul)    { const float v = Clamp(mul, 0.0f, 3.0f); if (v != g_density || !g_snapshots.empty()) { g_density = v; g_cloudDirty = true; } }
void CloudFx_SetBrightness(float mul) { const float v = Clamp(mul, 0.0f, 3.0f); if (v != g_brightness || !g_snapshots.empty()) { g_brightness = v; g_cloudDirty = true; } }
void CloudFx_SetSize(float mul)       { const float v = Clamp(mul, 0.1f, 4.0f); if (v != g_size || !g_snapshots.empty()) { g_size = v; g_cloudDirty = true; } }
void CloudFx_SetDrift(float mul)      { const float v = Clamp(mul, 0.0f, 8.0f); if (v != g_drift || !g_snapshots.empty()) { g_drift = v; g_cloudDirty = true; } }

float CloudFx_Density()    { return g_density; }
float CloudFx_Brightness() { return g_brightness; }
float CloudFx_Size()       { return g_size; }
float CloudFx_Drift()      { return g_drift; }
int   CloudFx_MaterialCount() { return g_materialCount; }

void CloudFx_AppendStateJson(std::ostringstream& o) {
	o << ",\"cloudDensity\":" << g_density;
	o << ",\"cloudBright\":" << g_brightness;
	o << ",\"cloudSize\":" << g_size;
	o << ",\"cloudDrift\":" << g_drift;
	o << ",\"cloudMats\":" << g_materialCount;
}

void CloudFx_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	// argv: mirv_filmmaker world clouds <op> <value>
	const char* op = (argc >= 4) ? args->ArgV(3) : "";

	if (0 == _stricmp(op, "reset")) {
		CloudFx_ResetAll();
		advancedfx::Message("Clouds restored to the map's own values.\n");
		return;
	}
	if (0 == _stricmp(op, "apply")) {
		CloudFx_Apply();
		advancedfx::Message("Clouds re-applied to %d material(s).\n", g_materialCount);
		return;
	}

	struct Knob { const char* name; void (*set)(float); float (*get)(); };
	const Knob knobs[] = {
		{ "density",    &CloudFx_SetDensity,    &CloudFx_Density },
		{ "brightness", &CloudFx_SetBrightness, &CloudFx_Brightness },
		{ "size",       &CloudFx_SetSize,       &CloudFx_Size },
		{ "drift",      &CloudFx_SetDrift,      &CloudFx_Drift },
	};

	for (const Knob& k : knobs) {
		if (0 != _stricmp(op, k.name)) continue;
		if (argc >= 5) {
			k.set((float)atof(args->ArgV(4)));
			// `quiet` keeps a slider drag from flooding the console, same convention as the
			// other slider-backed commands.
			const bool quiet = (argc >= 6) && (0 == _stricmp(args->ArgV(5), "quiet"));
			if (!quiet) {
				CloudFx_Apply();
				advancedfx::Message("Cloud %s x%.2f on %d material(s).\n",
					k.name, k.get(), g_materialCount);
			}
			return;
		}
		advancedfx::Message("Cloud %s is x%.2f (1.00 = the map's own value).\n", k.name, k.get());
		return;
	}

	advancedfx::Message(
		"mirv_filmmaker world clouds - cloud look. Every value MULTIPLIES the map's own, so 1.0\n"
		"is untouched and the same number means the same thing on every map.\n"
		"Usage:\n"
		"  %s world clouds density <x>     - 0 = clear sky, 1 = as authored, >1 = thicker\n"
		"  %s world clouds brightness <x>  - dim or lift the clouds\n"
		"  %s world clouds size <x>        - >1 = smaller and busier, <1 = bigger and sparser\n"
		"  %s world clouds drift <x>       - how fast they scroll; 0 freezes them\n"
		"  %s world clouds apply           - re-assert after a map change\n"
		"  %s world clouds reset           - back to the map's own values\n"
		"Colour is a separate backend: mirv_sky clouds color <r> <g> <b>\n"
		"Currently %d cloud material(s) on this map.\n",
		cmd, cmd, cmd, cmd, cmd, cmd, g_materialCount);
}

} // namespace Filmmaker
