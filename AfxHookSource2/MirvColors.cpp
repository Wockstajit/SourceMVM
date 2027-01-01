#include "MirvColors.h"
#include "ClientEntitySystem.h"
#include "SchemaSystem.h"
#include "MirvTime.h"
#include "MirvCommands.h"
#include "Filmmaker/Debug/MvmDebugLog.h"
#include "Filmmaker/Movie/ParticleFx.h"
#include "../Shared/StringTools.h"
#include <cstdio>


bool g_bHookedMirvColors = false;

std::vector<AfxBasicColor> afxBasicColors = {
	{ "red",		{ 255, 0, 0, 255 }		},
	{ "green",		{ 0, 255, 0, 255 }		},
	{ "blue",		{ 0, 0, 255, 255 }		},
	{ "yellow",		{ 255, 255, 0, 255 }	},
	{ "cyan",		{ 0, 255, 255, 255 }	},
	{ "magenta",	{ 255, 0, 255, 255 }	},
	{ "white",		{ 255, 255, 255, 255 }	},
	{ "black",		{ 0, 0, 0, 255 }		},
	{ "90black",	{ 0, 0, 0, 230 }		},
	{ "75black",	{ 0, 0, 0, 191 }		},
	{ "50black",	{ 0, 0, 0, 128 }		},
	{ "25black",	{ 0, 0, 0, 64 }			},
	{ "10black",	{ 0, 0, 0, 25 }			},
	{ "transparent",{ 0, 0, 0, 0 }			},
};

constexpr afxUtils::RGBA TdefaultColor = { 0xE0, 0xAF, 0x56, 0xFF };
constexpr afxUtils::RGBA CTdefaultColor = { 0x72, 0x9B, 0xDD, 0xFF };
const afxUtils::RGBA TdefaultWashColor = { 0xEA, 0xBE, 0x54, 0xFF };
const afxUtils::RGBA CTdefaultWashColor = { 0x96, 0xC8, 0xFA, 0xFF };

struct ParticleData {
	float a1;
	float a2;
	float a3;
};

bool MyColor::setColor(const char* arg) {
	if (nullptr == arg) return false;
	if (0 == _stricmp("default", arg))
	{
		use = false;
		value = defaultValue;
		return true;
	}

	for (int i = 0; i < 8; i++)
	{
		if (0 == _stricmp(afxBasicColors[i].name, arg))
		{
			use = true;
			userValue = arg;
			value = afxBasicColors[i].value;

			return true;
		}
	}
	return false;
}

bool MyColor::setColor(advancedfx::ICommandArgs* args) {
	auto argc = args->ArgC();

	if (4 == argc)
	{
		std::string str = "";
		str.append(args->ArgV(1));
		str.append(" ");
		str.append(args->ArgV(2));
		str.append(" ");
		str.append(args->ArgV(3));

		use = true;
		userValue = str.c_str();
		value = { 
			(uint8_t)atoi(args->ArgV(1)),
			(uint8_t)atoi(args->ArgV(2)),
			(uint8_t)atoi(args->ArgV(3)),
			255
		};
		return true;
	}

	if (5 == argc)
	{
		std::string str = "";
		str.append(args->ArgV(1));
		str.append(" ");
		str.append(args->ArgV(2));
		str.append(" ");
		str.append(args->ArgV(3));
		str.append(" ");
		str.append(args->ArgV(4));

		use = true;
		userValue = str.c_str();
		value = { 
			(uint8_t)atoi(args->ArgV(1)),
			(uint8_t)atoi(args->ArgV(2)),
			(uint8_t)atoi(args->ArgV(3)),
			(uint8_t)atoi(args->ArgV(4))
		};
		return true;
	}

	return false;
};

struct MirvColors {
	struct Glow {
		MyColor Tcolor = { TdefaultColor, TdefaultColor };
		MyColor CTcolor = { CTdefaultColor, CTdefaultColor };
	} glow;

	struct Trails {
		MyColor Tcolor = { TdefaultColor, TdefaultColor };
		MyColor CTcolor = { CTdefaultColor, CTdefaultColor };
		float width = 1.0f;
	} trails;

	struct Smokes {
		MyColor Tcolor = { { 0xB4, 0x81, 0x32, 0 }, { 0xB4, 0x81, 0x32, 0 } };
		MyColor CTcolor = { { 0x4B, 0x7F, 0x9B, 0 }, { 0x4B, 0x7F, 0x9B, 0 } };
	} smokes;

	struct TeamIdOverhead {
		MyColor Tcolor = { TdefaultWashColor, TdefaultWashColor };
		MyColor CTcolor = { CTdefaultWashColor, CTdefaultWashColor };
	} teamIdOverhead;
} g_MirvColors;

// Read-only mirror for the Config panel's ATMOSPHERE tab. Declared in MirvColors.h -- the
// panel drives smoke colour through the existing `mirv_colors smokes` command and reads the
// result back through here, so there is exactly one source of truth.
void MirvColors_SetSmokeColor(bool ct,bool enabled,int r,int g,int b) {
    auto& color=ct?g_MirvColors.smokes.CTcolor:g_MirvColors.smokes.Tcolor;
    if(enabled) {
        color.value = { (uint8_t)r, (uint8_t)g, (uint8_t)b, 255 };
        char buf[32];
        _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%d %d %d", r, g, b);
        color.userValue = buf;
    }
    color.use=enabled;
}
const char* MirvColors_GetSmokeColorName(bool ct) {
	const MyColor& c = ct ? g_MirvColors.smokes.CTcolor : g_MirvColors.smokes.Tcolor;
	if (!c.use || c.userValue.empty()) return "default";
	return c.userValue.c_str();
}

void MirvColors_GetSmokeDefaultRgb(bool ct, unsigned char* outR, unsigned char* outG, unsigned char* outB) {
	const MyColor& c = ct ? g_MirvColors.smokes.CTcolor : g_MirvColors.smokes.Tcolor;
	if (outR) *outR = c.defaultValue.r;
	if (outG) *outG = c.defaultValue.g;
	if (outB) *outB = c.defaultValue.b;
}

bool MirvColors_GetSmokeColorRgb(bool ct, unsigned char* outR, unsigned char* outG, unsigned char* outB) {
	const MyColor& c = ct ? g_MirvColors.smokes.CTcolor : g_MirvColors.smokes.Tcolor;
	if (!c.use) return false;
	if (outR) *outR = c.value.r;
	if (outG) *outG = c.value.g;
	if (outB) *outB = c.value.b;
	return true;
}

void SetHudReticleWashColorT(uint32_t value);
void SetHudReticleWashColorCT(uint32_t value);

void applyTeamIdOverheadColors () {
	{
		auto value = afxUtils::rgbaToHex(
			g_MirvColors.teamIdOverhead.CTcolor.use 
				? g_MirvColors.teamIdOverhead.CTcolor.value 
				: g_MirvColors.teamIdOverhead.CTcolor.defaultValue
			);

		SetHudReticleWashColorCT(value);
	}

	{
		auto value = afxUtils::rgbaToHex(
			g_MirvColors.teamIdOverhead.Tcolor.use 
				? g_MirvColors.teamIdOverhead.Tcolor.value 
				: g_MirvColors.teamIdOverhead.Tcolor.defaultValue
			);

		SetHudReticleWashColorT(value);
	}
}

typedef void (__fastcall *g_Original_setGlowColor_t)(u_char* glowProperty, uint32_t color);
g_Original_setGlowColor_t g_Original_setGlowColor = nullptr;

static constexpr uint32_t PackMirvRgba(const afxUtils::RGBA& c) {
	return ((uint32_t)c.a << 24) | ((uint32_t)c.b << 16) | ((uint32_t)c.g << 8) | (uint32_t)c.r;
}

static uint32_t PackNonZeroGlowColor(const afxUtils::RGBA& c) {
	const afxUtils::RGBA clamped = {
		c.r == 0 ? (uint8_t)1 : c.r,
		c.g == 0 ? (uint8_t)1 : c.g,
		c.b == 0 ? (uint8_t)1 : c.b,
		c.a == 0 ? (uint8_t)1 : c.a
	};
	return PackMirvRgba(clamped);
}

void __fastcall new_setGlowColor(u_char* glowProperty, uint32_t color) {
	if (!g_MirvColors.glow.Tcolor.use && !g_MirvColors.glow.CTcolor.use) {
		g_Original_setGlowColor(glowProperty, color);
		return;
	}

	constexpr uint32_t kTDefaultRgb = PackMirvRgba(TdefaultColor) & 0x00FFFFFFu;
	constexpr uint32_t kCTDefaultRgb = PackMirvRgba(CTdefaultColor) & 0x00FFFFFFu;
	const uint32_t colorRgb = color & 0x00FFFFFFu;

	// alpha is dynamic there
	if (g_MirvColors.glow.Tcolor.use && kTDefaultRgb == colorRgb) {
		// there is some weird issue when its 0
		color = PackNonZeroGlowColor(g_MirvColors.glow.Tcolor.value);
	} else if (g_MirvColors.glow.CTcolor.use && kCTDefaultRgb == colorRgb) {
		color = PackNonZeroGlowColor(g_MirvColors.glow.CTcolor.value);
	}

	g_Original_setGlowColor(glowProperty, color);
}

typedef void (__fastcall *g_Original_setSmokeProps_t)(CEntityInstance* param_1);
g_Original_setSmokeProps_t g_Original_setSmokeProps = nullptr;

void __fastcall new_setSmokeProps(CEntityInstance* param_1) {
	if (!g_MirvColors.smokes.Tcolor.use && !g_MirvColors.smokes.CTcolor.use) {
		g_Original_setSmokeProps(param_1);
		return;
	}
	auto team = param_1->GetTeam();
	auto smokeColor = (ParticleData*)((u_char*)param_1 + g_clientDllOffsets.C_SmokeGrenadeProjectile.m_vSmokeColor);

	if (team == 2 && g_MirvColors.smokes.Tcolor.use)
	{
		smokeColor->a1 = (float)g_MirvColors.smokes.Tcolor.value.r;
		smokeColor->a2 = (float)g_MirvColors.smokes.Tcolor.value.g;
		smokeColor->a3 = (float)g_MirvColors.smokes.Tcolor.value.b;
	} 
	else if (team == 3 && g_MirvColors.smokes.CTcolor.use) 
	{
		smokeColor->a1 = (float)g_MirvColors.smokes.CTcolor.value.r;
		smokeColor->a2 = (float)g_MirvColors.smokes.CTcolor.value.g;
		smokeColor->a3 = (float)g_MirvColors.smokes.CTcolor.value.b;
	}

	g_Original_setSmokeProps(param_1);
}

typedef u_char* (__fastcall *g_Original_getParticleManager_t)(void);
g_Original_getParticleManager_t g_Original_getParticleManager = nullptr;

typedef int* (__fastcall *g_Original_createParticle_t)(u_char* CGameParticleManager, int* idx, const char* name, int param_4, int64_t param_5, int64_t param_6, int64_t param_7, int64_t param_8);
g_Original_createParticle_t g_Original_createParticle = nullptr;

typedef void (__fastcall *g_Original_updateParticle_t)(u_char* CGameParticleManager, int idx, int param_3, ParticleData* data, int param_5);
g_Original_updateParticle_t g_Original_updateParticle = nullptr;

// CGameParticleManager destroy: the body behind the "DestroyParticle(int index, bool
// bDestroyImmediately)" script binding (index -1 and unknown indices are no-ops; the last flag is
// what that binding passes). OPTIONAL -- null when the signature is missing; only native weather
// uses it.
typedef void (__fastcall *g_Original_destroyParticle_t)(u_char* CGameParticleManager, int idx, bool immediately, bool unknown);
g_Original_destroyParticle_t g_Original_destroyParticle = nullptr;

// Native world-particle dispatcher used by C_MolotovProjectile. Disassembly of the
// current client shows the real incendiary branch calling it as:
//   Dispatch(".../weapon_incend_thrown.vpcf", 5, entity,
//            "incgrenade_particle", false, -1, nullptr, false)
// It resolves the entity's particle property / attachment and owns the resulting
// CNewParticleEffect. This is not the spectator_utility_trail path.
typedef void (__fastcall *g_Original_dispatchGrenadeParticle_t)(
	const char* particleName, int attachmentType, CEntityInstance* entity,
	const char* attachmentName, bool unknown5, int unknown6, void* unknown7, bool unknown8);
g_Original_dispatchGrenadeParticle_t g_Original_dispatchGrenadeParticle = nullptr;

void MirvColors_PumpSmokeGrenadeTrails() {
	if (!g_Original_dispatchGrenadeParticle || !Filmmaker::ParticleFx_NadeTrailsEnabled())
		return;
	if (!g_pEntityList || !*g_pEntityList || !g_GetEntityFromIndex)
		return;

	// Final smoke visual: keep the exact native entity-owned dispatcher used by
	// incendiaries, but feed it the smoke-only rope system. The system is a
	// C_OP_RenderRopes wrapper around ins_smoke_beam, so the in-flight ribbon
	// behavior stays identical without adding fire visuals or touching the
	// smoke detonation effect.
	static constexpr const char* kSmokeFlightParticle =
		"particles/filmmaker/insurgency/weapon_fx_ins/mvm_nade_trail.vpcf";
	// The fire model's native anchor is incgrenade_particle, but Valve's smoke model does
	// not define it (verified from weapon_smokegrenade.vmdl and at runtime: index 0). Its
	// weapon_holster_center attachment is at weapon_offset/origin, making it the model-authored
	// equivalent anchor while preserving the exact native dispatcher and POINT_FOLLOW type.
	static constexpr const char* kSmokeFlightAttachment = "weapon_holster_center";

	const int highest = GetHighestEntityIndex();
	for (int i = 0; i <= highest; ++i) {
		auto* entity = (CEntityInstance*)g_GetEntityFromIndex(*g_pEntityList, i);
		if (!entity) continue;
		const char* className = entity->GetClassName();
		if (!className || (className[0] != 's' && className[0] != 'S')
			|| 0 != _stricmp(className, "smokegrenade_projectile"))
			continue;
		if (-1 != Filmmaker::ParticleFx_SmokeTrailLookup(entity))
			continue;

		g_Original_dispatchGrenadeParticle(kSmokeFlightParticle, 5, entity,
			kSmokeFlightAttachment, false, -1, nullptr, false);
		// Dispatch is void and internally owns the effect. A non-negative sentinel prevents
		// duplicate dispatches; OnRemoveEntity forgets it before the entity memory is reused.
		Filmmaker::ParticleFx_SmokeTrailTrack(entity, 1);
		if (Filmmaker::MvmDebugLog_Active()) {
			const uint8_t smokeAttachment = entity->LookupAttachment(kSmokeFlightAttachment);
			const uint8_t incAttachment = entity->LookupAttachment("incgrenade_particle");
			const uint8_t molotovAttachment = entity->LookupAttachment("molotov_particle");
			Filmmaker::MvmDebugLog_Linef("fx.smoke_native",
				"dispatch ent=%p index=%d class=%s enabled=1 particle=%s attach=%s attachIndex=%u nativeIncAttachIndex=%u nativeMolotovAttachIndex=%u path=native_entity_particle",
				entity, i, className, kSmokeFlightParticle, kSmokeFlightAttachment,
				static_cast<unsigned>(smokeAttachment), static_cast<unsigned>(incAttachment),
				static_cast<unsigned>(molotovAttachment));
		}
	}
}

typedef void (__fastcall *g_Original_drawStuff_t)(CEntityInstance* param_1, char param_2);
g_Original_drawStuff_t g_Original_drawStuff = nullptr;

void __fastcall new_drawStuff(CEntityInstance* param_1, char param_2) {
	SOURCESDK::CS2::Cvar_s * handle_show_xray = nullptr;
	if (SOURCESDK::CS2::g_pCVar) {
		static SOURCESDK::CS2::ConVarHandle s_xrayHandle;
		if (!s_xrayHandle.IsValid()) {
			s_xrayHandle = SOURCESDK::CS2::g_pCVar->FindConVar("spec_show_xray", false);
		}
		if (s_xrayHandle.IsValid()) {
			handle_show_xray = SOURCESDK::CS2::g_pCVar->GetCvar(s_xrayHandle.Get());
		}
	}
	bool& canCreateGrenadeTrail = *(bool*)((u_char*)param_1
		+ g_clientDllOffsets.C_BaseCSGrenadeProjectile.m_bCanCreateGrenadeTrail);
	const char* name = param_1->GetClassName();

	if (handle_show_xray == nullptr || handle_show_xray->m_Value.m_bValue == false || canCreateGrenadeTrail == false) {
		g_Original_drawStuff(param_1, param_2);
		return;
	}

	if (!name || !StringEndsWith(name, "_projectile")) {
		g_Original_drawStuff(param_1, param_2);
		return;
	}

	auto team = param_1->GetTeam();
	if (!shouldGlowProjectile(name, team)) return;

	bool useColor = false;
	ParticleData color = {};
	ParticleData data = { 
		4.0f, // seems to be lifetime, but there is weird issue when changing it
		g_MirvColors.trails.width,
		1.0f // alpha
	};

	if (team == 2 && g_MirvColors.trails.Tcolor.use) {
		useColor = true;
		color.a1 = (float)g_MirvColors.trails.Tcolor.value.r;
		color.a2 = (float)g_MirvColors.trails.Tcolor.value.g;
		color.a3 = (float)g_MirvColors.trails.Tcolor.value.b;
		data.a3 = g_MirvColors.trails.Tcolor.value.a / 255.0f;
	} else if (team == 3 && g_MirvColors.trails.CTcolor.use) {
		useColor = true;
		color.a1 = (float)g_MirvColors.trails.CTcolor.value.r;
		color.a2 = (float)g_MirvColors.trails.CTcolor.value.g;
		color.a3 = (float)g_MirvColors.trails.CTcolor.value.b;
		data.a3 = g_MirvColors.trails.CTcolor.value.a / 255.0f;
	}

	const bool customWidth = g_MirvColors.trails.width != 1.0f;
	if (!useColor && !customWidth) {
		g_Original_drawStuff(param_1, param_2);
		return;
	}

	auto CGameParticleManager = g_Original_getParticleManager();
	int& effectIdx = *(int*)((u_char*)param_1 + g_clientDllOffsets.C_BaseCSGrenadeProjectile.m_nSnapshotTrajectoryEffectIndex);

	if (useColor && effectIdx == -1) {
		*(float*)((u_char*)param_1 + g_clientDllOffsets.C_BaseCSGrenadeProjectile.m_flTrajectoryTrailEffectCreationTime) = g_MirvTime.curtime_get();

		int idx = 0;
		g_Original_createParticle(CGameParticleManager, &idx, "particles/entity/spectator_utility_trail.vpcf", 8, 0, 0, 0, 0);
		effectIdx = idx;

		g_Original_updateParticle(CGameParticleManager, idx, 0x10, &color, 0);
		g_Original_drawStuff(param_1, param_2);
	} else {
		g_Original_drawStuff(param_1, param_2);
		if (effectIdx != -1) {
			g_Original_updateParticle(CGameParticleManager, effectIdx, 0x3, &data, 0);
		}
	}
}

bool getAddresses(HMODULE clientDll) {
	// called with offset to m_Glow of C_BaseModelEntity as first argument
	// Since 2026-09-23 the color is compared as one dword (cmp [rcx], edx) instead of 4 byte compares.
	size_t g_Original_setGlowColor_addr = getAddress(clientDll, "40 53 48 83 EC 20 48 8B D9 48 83 C1 40 39 11 74 02 89 11 E8 ?? ?? ?? ?? 48 8B 4B 18 48 85 C9");
	if(g_Original_setGlowColor_addr == 0) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));
		return false;
	}

	// can be found with offsets to m_vSmokeColor and m_vSmokeDetonationPos
	size_t g_Original_applySmokeProps_addr = getAddress(clientDll, "40 53 48 83 EC ?? 8B 91 ?? ?? ?? ?? 48 8B D9 85 D2 75");
	if(g_Original_applySmokeProps_addr == 0) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));
		return false;
	}

	// can be found close to functions below before calling them
	size_t g_Original_getParticleManager_addr = getAddress(clientDll, "48 8B 05 ?? ?? ?? ?? C3 CC CC CC CC CC CC CC CC 48 89 5C 24 10 57");
	if(g_Original_getParticleManager_addr == 0) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));
		return false;
	}

	// next three functions can be found with "particles/entity/spectator_utility_trail.vpcf" or with offsets to m_nSnapshotTrajectoryEffectIndex, etc.
	size_t g_Original_drawStuff_addr = getAddress(clientDll, "40 55 53 48 8D 6C 24 ?? 48 81 EC ?? ?? ?? ?? 80 B9");
	if(g_Original_drawStuff_addr == 0) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));
		return false;
	}

	size_t g_Original_createParticle_addr = getAddress(clientDll, "4C 8B DC 53 48 81 EC ?? ?? ?? ?? F2 0F 10 05");
	if(g_Original_createParticle_addr == 0) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));
		return false;
	}

	size_t g_Original_updateParticle_addr = getAddress(clientDll, "48 89 5C 24 ?? 48 89 74 24 ?? 57 48 83 EC ?? F3 0F 10 1D ?? ?? ?? ?? 41 8B F8 8B DA 4C 8D 05");
	if(g_Original_updateParticle_addr == 0) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));
		return false;
	}

	// C_MolotovProjectile's world-particle dispatch helper. The signature is anchored to
	// its 0x300-byte frame and entity/attachment argument preservation, not to the nearby
	// spectator utility-trail routines.
	size_t g_Original_dispatchGrenadeParticle_addr = getAddress(clientDll,
		"48 89 5C 24 08 48 89 6C 24 10 56 57 41 56 48 81 EC 00 03 00 00 32 DB 49 8B E9 49 8B F0 44 8B F2 48 8B F9");
	if (g_Original_dispatchGrenadeParticle_addr == 0) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));
		return false;
	}

	g_Original_setGlowColor = (g_Original_setGlowColor_t)(g_Original_setGlowColor_addr);
	g_Original_setSmokeProps = (g_Original_setSmokeProps_t)(g_Original_applySmokeProps_addr);
	g_Original_getParticleManager = (g_Original_getParticleManager_t)(g_Original_getParticleManager_addr);
	g_Original_drawStuff = (g_Original_drawStuff_t)(g_Original_drawStuff_addr);
	g_Original_createParticle = (g_Original_createParticle_t)(g_Original_createParticle_addr);
	g_Original_updateParticle = (g_Original_updateParticle_t)(g_Original_updateParticle_addr);
	g_Original_dispatchGrenadeParticle = (g_Original_dispatchGrenadeParticle_t)(g_Original_dispatchGrenadeParticle_addr);

	// Optional (no ErrorBox): found via the "DestroyParticle" script binding's descriptor.
	size_t g_Original_destroyParticle_addr = getAddress(clientDll,
		"83 FA FF 0F 84 ?? ?? ?? ?? 41 54 41 56 41 57 48 83 EC 40 48 89 5C 24 60 45 0F B6 E1");
	g_Original_destroyParticle = g_Original_destroyParticle_addr ? (g_Original_destroyParticle_t)g_Original_destroyParticle_addr : nullptr;

	return true;
}

void HookMirvColors(HMODULE clientDll) {
	if (g_bHookedMirvColors) return;

	if (!getAddresses(clientDll)) return;

	DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());

	DetourAttach(&(PVOID&)g_Original_setGlowColor, new_setGlowColor);
	DetourAttach(&(PVOID&)g_Original_setSmokeProps, new_setSmokeProps);
	DetourAttach(&(PVOID&)g_Original_drawStuff, new_drawStuff);

	if(NO_ERROR != DetourTransactionCommit()) {
		ErrorBox("Failed to detour MirvColors functions.");
		return;
	}

	g_bHookedMirvColors  = true;
};

void mirvColors_Console(advancedfx::ICommandArgs* args) {
	const auto arg0 = args->ArgV(0);
	int argc = args->ArgC();

	if (2 <= argc)
	{
		const char * arg1 = args->ArgV(1);

		if (0 == _stricmp("glow", arg1) || 0 == _stricmp("trails", arg1) || 0 == _stricmp("smokes", arg1) || 0 == _stricmp("teamid", arg1))
		{
			if (3 <= argc)
			{
				const char * arg2 = args->ArgV(2);

				if (0 == _stricmp("t", arg2))
				{
					std::string value;

					if (0 == _stricmp("glow", arg1))
					{
						value = g_MirvColors.glow.Tcolor.use
							? g_MirvColors.glow.Tcolor.userValue
							: "default";

						if (4 == argc)
						{
							g_MirvColors.glow.Tcolor.setColor(args->ArgV(3));
							return;
						}

						if (7 == argc)
						{
							advancedfx::CSubCommandArgs subArgs(args, 3);
							g_MirvColors.glow.Tcolor.setColor(&subArgs);
							return;
						}
					} 
					else if (0 == _stricmp("trails", arg1))
					{
						value = g_MirvColors.trails.Tcolor.use
							? g_MirvColors.trails.Tcolor.userValue
							: "default";

						if (4 == argc)
						{
							g_MirvColors.trails.Tcolor.setColor(args->ArgV(3));
							return;
						}

						if (7 == argc)
						{
							advancedfx::CSubCommandArgs subArgs(args, 3);
							g_MirvColors.trails.Tcolor.setColor(&subArgs);
							return;
						}
					} 
					else if (0 == _stricmp("smokes", arg1))
					{
						value = g_MirvColors.smokes.Tcolor.use
							? g_MirvColors.smokes.Tcolor.userValue
							: "default";

						if (4 == argc)
						{
							g_MirvColors.smokes.Tcolor.setColor(args->ArgV(3));
							return;
						}

						if (6 == argc)
						{
							advancedfx::CSubCommandArgs subArgs(args, 3);
							g_MirvColors.smokes.Tcolor.setColor(&subArgs);
							return;
						}
					}
					else if (0 == _stricmp("teamid", arg1))
					{
						value = g_MirvColors.teamIdOverhead.Tcolor.use
							? g_MirvColors.teamIdOverhead.Tcolor.userValue
							: "default";

						if (4 == argc)
						{
							g_MirvColors.teamIdOverhead.Tcolor.setColor(args->ArgV(3));
							applyTeamIdOverheadColors();
							return;
						}

						if (7 == argc)
						{
							advancedfx::CSubCommandArgs subArgs(args, 3);
							g_MirvColors.teamIdOverhead.Tcolor.setColor(&subArgs);
							applyTeamIdOverheadColors();
							return;
						}
					}

					advancedfx::Message(
						"%s %s t <option> - Control T color.\n"
						"Current value: %s\n"
						, arg0, arg1
						, value.c_str()
					);

					return;
				}

				if (0 == _stricmp("ct", arg2))
				{
					std::string value;
					if (0 == _stricmp("glow", arg1))
					{
						value = g_MirvColors.glow.CTcolor.use
							? g_MirvColors.glow.CTcolor.userValue
							: "default";

						if (4 == argc)
						{
							g_MirvColors.glow.CTcolor.setColor(args->ArgV(3));
							return;
						}

						if (7 == argc)
						{
							advancedfx::CSubCommandArgs subArgs(args, 3);
							g_MirvColors.glow.CTcolor.setColor(&subArgs);
							return;
						}
					} 
					else if (0 == _stricmp("trails", arg1))
					{
						value = g_MirvColors.trails.CTcolor.use
							? g_MirvColors.trails.CTcolor.userValue
							: "default";

						if (4 == argc)
						{
							g_MirvColors.trails.CTcolor.setColor(args->ArgV(3));
							return;
						}

						if (7 == argc)
						{
							advancedfx::CSubCommandArgs subArgs(args, 3);
							g_MirvColors.trails.CTcolor.setColor(&subArgs);
							return;
						}
					} 
					else if (0 == _stricmp("smokes", arg1))
					{
						value = g_MirvColors.smokes.CTcolor.use
							? g_MirvColors.smokes.CTcolor.userValue
							: "default";

						if (4 == argc)
						{
							g_MirvColors.smokes.CTcolor.setColor(args->ArgV(3));
							return;
						}

						if (6 == argc)
						{
							advancedfx::CSubCommandArgs subArgs(args, 3);
							g_MirvColors.smokes.CTcolor.setColor(&subArgs);
							return;
						}
					}
					else if (0 == _stricmp("teamid", arg1))
					{
						value = g_MirvColors.teamIdOverhead.CTcolor.use
							? g_MirvColors.teamIdOverhead.CTcolor.userValue
							: "default";

						if (4 == argc)
						{
							g_MirvColors.teamIdOverhead.CTcolor.setColor(args->ArgV(3));
							applyTeamIdOverheadColors();
							return;
						}

						if (7 == argc)
						{
							advancedfx::CSubCommandArgs subArgs(args, 3);
							g_MirvColors.teamIdOverhead.CTcolor.setColor(&subArgs);
							applyTeamIdOverheadColors();
							return;
						}
					}

					advancedfx::Message(
						"%s %s ct <option> - Control CT color.\n"
						"Current value: %s\n"
						, arg0, arg1
						, value.c_str()
					);
					return;
				}

				if (0 == _stricmp("width", arg2) && 0 == _stricmp("trails", arg1))
				{
					
					if (4 == argc)
					{
						g_MirvColors.trails.width = atof(args->ArgV(3));
						return;
					}

					advancedfx::Message(
						"%s %s width <f> - Set width of trails (Default: 1.0).\n"
						"Current value: %.1f\n"
						, arg0, arg1
						, g_MirvColors.trails.width
					);
					return;
				}
			}

			std::string colors = "";

			for (int i = 0; i < 8; i++)
			{
				auto color = afxBasicColors[i];
				colors.append(color.name);
				if (i < 7) colors.append(", ");
			}

			std::string options = 
				"Where <option> is one of:\n"
				"default - use default game color\n"
				"<color> - one of the default colors e.g. red\n";

			0 == _stricmp("smokes", arg1)
				? options.append("<0-255> <0-255> <0-255> - color in RGB format e.g. 255 0 0 \n")
				: options.append("<0-255> <0-255> <0-255> <0-255> - color in RGBA format e.g. 255 0 0 255\n");

			advancedfx::Message(
				"%s %s t <option> - Control T color.\n"
				"%s %s ct <option> - Control CT color.\n"
				, arg0, arg1
				, arg0, arg1
			);
			if (0 == _stricmp("trails", arg1)) advancedfx::Message(
				"%s %s width <f> - Set width of trails (Default: 1.0).\n"
				, arg0, arg1
			);

			advancedfx::Message(
				"%s\n"
				"Available colors:\n"
				"%s\n"
				, options.c_str(), colors.c_str()
			);
			return;
		}

	}

	advancedfx::Message(
		"%s glow [...] - Control glow colors.\n"
		"%s trails [...] - Control trails colors.\n"
		"%s smokes [...] - Control smokes colors.\n"
		"%s teamid [...] - Control team id overhead colors.\n"
		, arg0
		, arg0
		, arg0
		, arg0
	);
};

CON_COMMAND(mirv_colors, "Control some ingame colors.")
{
	mirvColors_Console(args);
};
