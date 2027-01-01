#include "MirvCommands.h"
#include "ClientEntitySystem.h"

#include "../Shared/StringTools.h"

#include "SceneSystem.h"
#include "SchemaSystem.h"

#include <algorithm>
#include <cmath>

bool g_bHookedMirvCommands = false;

float g_fNoFlashAmount = 0.0f;

bool g_bEndOfMatchEnabled = true;

MirvGlow g_MirvGlow;
extern void deathMsgPlayers_PrintHelp_Console();

typedef void (__fastcall *g_Original_EOM_t)(u_char* param_1, uint64_t param_2);
g_Original_EOM_t g_Original_EOM = nullptr;

void __fastcall new_EOM(u_char* param_1, uint64_t param_2) {
	if (g_bEndOfMatchEnabled) return g_Original_EOM(param_1, param_2);
}

void mirvEndOfMatch_Console(advancedfx::ICommandArgs* args) {
	const auto arg0 = args->ArgV(0);
	int argc = args->ArgC();

	if (2 == argc)
	{
		g_bEndOfMatchEnabled = 0 != atoi(args->ArgV(1));
		return;
	}

	advancedfx::Message(
		"%s <0|1> - Enable (1) / disable (0) end of match scene.\n"
		"Current value: %d\n"
		, arg0, g_bEndOfMatchEnabled
	);
}

CON_COMMAND(mirv_endofmatch, "Disables end of match scene.")
{
	mirvEndOfMatch_Console(args);
}

typedef void (__fastcall *g_Original_OnFlashMaxAlphaChanged_t)(u_char* param_1, u_char* param_2, float* param_3);
g_Original_OnFlashMaxAlphaChanged_t g_Original_OnFlashMaxAlphaChanged = nullptr;

void __fastcall new_OnFlashMaxAlphaChanged(u_char* param_1, u_char* param_2, float* param_3) {	
	if (g_fNoFlashAmount == 0.0f) return g_Original_OnFlashMaxAlphaChanged(param_1, param_2, param_3);

	auto newMaxAlpha = *param_3 * (1.0f - g_fNoFlashAmount);
	*param_3 = newMaxAlpha;

	return g_Original_OnFlashMaxAlphaChanged(param_1, param_2, param_3);
}

void mirvNoFlash_Console(advancedfx::ICommandArgs* args) {
	const auto arg0 = args->ArgV(0);
	int argc = args->ArgC();

	if (2 == argc)
	{
		g_fNoFlashAmount = std::clamp((float)atof(args->ArgV(1)), 0.0f, 1.0f);
		return;
	}

	advancedfx::Message(
		"%s <f> - Set the amount of noflash effect in 0.0 - 1.0 range.\n"
		"Where 0 means no reduction = default game behaviour.\n"
		"0.25 = reduce flash by 25%% percent.\n"
		"1 = remove flash completely.\n"
		"Current value: %f\n"
		, arg0, g_fNoFlashAmount 
	);

}

CON_COMMAND(mirv_noflash, "Disables flash overlay.")
{
	mirvNoFlash_Console(args);
}

///////////////////////////////////////////////////////////////////////////////

bool g_bMirvFovEnabled = false;
float g_fMirvFovValue = 90.0;
bool g_bMirvFovHandleZoom = true;
float g_fMirvFovMinUnzoomedFov = 90.0;

extern float GetLastCameraFov();

bool MirvFovOverride(float &fov) {
	if(g_bMirvFovEnabled) {
		if(!g_bMirvFovHandleZoom || g_fMirvFovMinUnzoomedFov <= fov) {
			fov = g_fMirvFovValue;
			return true;
		}
	}
	return false;
}

namespace Filmmaker {
bool MirvFov_Enabled() { return g_bMirvFovEnabled; }
float MirvFov_Value() { return g_fMirvFovValue; }
bool MirvFov_IsZoomedFov(float gameFov) { return g_bMirvFovHandleZoom && gameFov < g_fMirvFovMinUnzoomedFov; }
void MirvFov_Set(bool enabled, float value) {
	g_bMirvFovEnabled = enabled;
	if (std::isfinite(value))
		g_fMirvFovValue = (float)std::lround(value);
}
} // namespace Filmmaker

CON_COMMAND(mirv_fov,"allows overriding FOV (Field Of View) of the camera")
{
	int argc = args->ArgC();

	if(2 <= argc)
	{
		char const * arg1 = args->ArgV(1);

		if(!_stricmp(arg1,"default"))
		{
			g_bMirvFovEnabled = false;
			return;
		}
		else
		if(!_stricmp(arg1,"handleZoom"))
		{
			if(3 <= argc)
			{
				const char * arg2 = args->ArgV(2);

				if(!_stricmp(arg2, "enabled"))
				{
					if(4 <= argc)
					{
						const char * arg3 = args->ArgV(3);

						g_bMirvFovHandleZoom = 0 != atoi(arg3);
						return;
					}

					advancedfx::Message(
						"Usage:\n"
						"mirv_fov handleZoom enabled 0|1 - Enable (1), disable (0).\n"
						"Current value: %s\n",
						g_bMirvFovHandleZoom ? "1" : "0"
					);
					return;
				}
				else
				if(!_stricmp(arg2, "minUnzoomedFov"))
				{
					if(4 <= argc)
					{
						const char * arg3 = args->ArgV(3);

						if(!_stricmp(arg3, "current"))
						{
							g_fMirvFovMinUnzoomedFov = GetLastCameraFov();
							return;
						}
						else if(StringIsEmpty(arg3) || !StringIsAlphas(arg3))
						{
							g_fMirvFovMinUnzoomedFov = atof(arg3);
							return;
						}
					}

					advancedfx::Message(
						"Usage:\n"
						"mirv_fov handleZoom minUnzoomedFov current - Set current fov as threshold.\n"
						"mirv_fov handleZoom minUnzoomedFov <f> - Set floating point value <f> as threshold.\n"
						"Current value: %f\n",
						g_fMirvFovMinUnzoomedFov
					);
					return;
				}
			}

			advancedfx::Message(
				"Usage:\n"
				"mirv_fov handleZoom enabled [...] - Whether to enable zoom handling (if enabled mirv_fov is only active if it's not below minUnzoomedFov (not zoomed)).\n"
				"mirv_fov handleZoom minUnzoomedFov [...] - Zoom detection threshold.\n"
			);
			return;
		}
		if(StringIsEmpty(arg1) || !StringIsAlphas(arg1))
		{
			Filmmaker::MirvFov_Set(true, (float)atof(arg1));
			return;
		}
	}

	advancedfx::Message(
		"Usage:\n"
		"mirv_fov <f> - Override fov with given floating point value <f>.\n"
		"mirv_fov default - Revert to the game's default behaviour.\n"
		"mirv_fov handleZoom [...] - Handle zooming (e.g. AWP in CS:GO).\n"
	);
	{
		advancedfx::Message("Current value: ");

		if(!g_bMirvFovEnabled)
			advancedfx::Message("default (currently: %f)\n", GetLastCameraFov());
		else
			advancedfx::Message("%f\n", g_fMirvFovValue);
	}
}

static SOURCESDK::CS2::Cvar_s* GetShowXrayCvar() {
	if (!SOURCESDK::CS2::g_pCVar) return nullptr;
	static SOURCESDK::CS2::ConVarHandle s_handle;
	if (!s_handle.IsValid()) {
		s_handle = SOURCESDK::CS2::g_pCVar->FindConVar("spec_show_xray", false);
		if (!s_handle.IsValid()) return nullptr;
	}
	return SOURCESDK::CS2::g_pCVar->GetCvar(s_handle.Get());
}

bool shouldGlowProjectile(const char* className, int team) {
	if (!g_MirvGlow.anyNadeDisabled.load(std::memory_order_relaxed)) return true;
	if (!className || (team != 2 && team != 3)) return true;

	const int teamIdx = (team == 2) ? 0 : 1;

	if (!_stricmp(className, "smokegrenade_projectile")) {
		return g_MirvGlow.nades[MirvGlow::Nade_Smokes][teamIdx];
	} else if (!_stricmp(className, "hegrenade_projectile")) {
		return g_MirvGlow.nades[MirvGlow::Nade_Grenades][teamIdx];
	} else if (!_stricmp(className, "flashbang_projectile")) {
		return g_MirvGlow.nades[MirvGlow::Nade_Flashbangs][teamIdx];
	} else if (!_stricmp(className, "molotov_projectile")) {
		return g_MirvGlow.nades[MirvGlow::Nade_Molotovs][teamIdx];
	} else if (!_stricmp(className, "decoy_projectile")) {
		return g_MirvGlow.nades[MirvGlow::Nade_Decoys][teamIdx];
	}

	return true;
}

typedef void (__fastcall *g_Original_setGlowProps_t)(u_char* glowProperty, int param_2, float param_3);
g_Original_setGlowProps_t g_Original_setGlowProps = nullptr;

void new_setGlowProps (u_char* glowProperty, int param_2, float param_3) {
	if (!g_MirvGlow.hasAnyOverride.load(std::memory_order_relaxed))
		return g_Original_setGlowProps(glowProperty, param_2, param_3);

	SOURCESDK::CS2::Cvar_s * handle_show_xray = GetShowXrayCvar();

	if (handle_show_xray != nullptr && handle_show_xray->m_Value.m_bValue == true) {
		bool shouldGlow = true;
		bool matchedEntity = false;

		auto ent = (CEntityInstance*)(glowProperty - g_clientDllOffsets.C_BaseModelEntity.m_Glow);

		if (!g_MirvGlow.entities.empty()) {
			auto handle = ent->GetHandle();
			if (handle.IsValid()) {
				auto it = g_MirvGlow.entities.find(handle.ToInt());
				if (it != g_MirvGlow.entities.end()) {
					shouldGlow = it->second;
					matchedEntity = true;
				}
			}
		}

		if (!matchedEntity) {
			const bool hasPlayers = !g_MirvGlow.players.empty();
			const bool hasNades = g_MirvGlow.anyNadeDisabled.load(std::memory_order_relaxed);
			if (hasPlayers || hasNades) {
				auto name = ent->GetClassName();
				auto team = ent->GetTeam();
				if (StringEndsWith(name, "_projectile") && (team == 2 || team == 3)) {
					if (hasNades)
						shouldGlow = shouldGlowProjectile(name, team);
				} else if (hasPlayers) {
					CEntityInstance* resolvedPlayerPawn = 0;
					if (ent->IsPlayerPawn()) {
						resolvedPlayerPawn = ent;
					} else {
						auto ownerHandle = SOURCESDK::CS2::CEntityHandle::CEntityHandle(*(uint32_t*)((u_char*)ent + g_clientDllOffsets.C_BaseEntity.m_hOwnerEntity));
						if (ownerHandle.IsValid()) {
							auto ownerEnt = (CEntityInstance*)g_GetEntityFromIndex(*g_pEntityList, ownerHandle.GetEntryIndex());
							if (0 != ownerEnt && ownerEnt->IsPlayerPawn()) {
								resolvedPlayerPawn = ownerEnt;
							}
						} else {
							auto sceneNode = *(u_char**)(ent + g_clientDllOffsets.C_BaseEntity.m_pGameSceneNode);
							if (0 != sceneNode) {
								auto parentNode = *(u_char**)(sceneNode + g_clientDllOffsets.CGameSceneNode.m_pParent);
								if (0 != parentNode) {
									auto parentEnt = *(CEntityInstance**)(parentNode + g_clientDllOffsets.CGameSceneNode.m_pOwner);
									if (0 != parentEnt && parentEnt->IsPlayerPawn()) {
										resolvedPlayerPawn = parentEnt;
									}
								}
							}
						}
					}

					if (0 != resolvedPlayerPawn) {
						auto controllerHandle = resolvedPlayerPawn->GetPlayerControllerHandle();
						if (controllerHandle.IsValid()) {
							if (auto controller = (CEntityInstance*)g_GetEntityFromIndex(*g_pEntityList, controllerHandle.GetEntryIndex())) {
								auto steamId = controller->GetSteamId();
								auto it = g_MirvGlow.players.find(steamId);
								if (it != g_MirvGlow.players.end()) shouldGlow = it->second;
							}
						}
					}
				}
			}
		}

		if (!shouldGlow) return g_Original_setGlowProps(glowProperty, 0, param_3);
	}

	return g_Original_setGlowProps(glowProperty, param_2, param_3);
}

typedef bool (__fastcall * org_shouldGlow_t)(u_char* glowProperty);
org_shouldGlow_t org_shouldGlow = nullptr;

bool new_shouldGlow(u_char* glowProperty) {
	auto result = org_shouldGlow(glowProperty);
	if (g_MirvGlow.entities.empty()) return result;
	// see where this function is called, in the block where result of this fn is true
	// if (*(longlong **)(param_1 + 0x18) != (longlong *)0x0) {
    //   lVar7 = (**(code **)(**(longlong **)(param_1 + 0x18) + 0x1a8))();
    // }
	if (0 == *(u_char**)(glowProperty + 0x18)) return result;

	auto ent = (CEntityInstance*)(glowProperty - g_clientDllOffsets.C_BaseModelEntity.m_Glow);
	auto handle = ent->GetHandle();

	if (handle.IsValid()) {
		auto it = g_MirvGlow.entities.find(handle.ToInt());
		if (it != g_MirvGlow.entities.end()) {
			result = it->second;
		}
	}

	return result;
}

CON_COMMAND(mirv_glow, "Manage glow drawing.")
{
    int argC = args->ArgC();
    const char * arg0 = args->ArgV(0);

    if (2 <= argC) {
        const char * arg1 = args->ArgV(1);
        if (!_stricmp("projectiles", arg1)) {
            static constexpr const char* kNadeNames[MirvGlow::Nade_Count] = {
                "smokes", "grenades", "flashbangs", "molotovs", "decoys"
            };
            if (3 <= argC) {
                const char* arg2 = args->ArgV(2);
                int nadeIdx = -1;
                for (int i = 0; i < MirvGlow::Nade_Count; ++i) {
                    if (!_stricmp(arg2, kNadeNames[i])) {
                        nadeIdx = i;
                        break;
                    }
                }

				if (nadeIdx >= 0) {
					if (4 <= argC) {
						const char* arg3 = args->ArgV(3);
						int teamIdx = -1;
						if (!_stricmp(arg3, "t")) teamIdx = 0;
						else if (!_stricmp(arg3, "ct")) teamIdx = 1;
						if (teamIdx >= 0) {
							if (5 <= argC) {
								g_MirvGlow.nades[nadeIdx][teamIdx] = 0 != atoi(args->ArgV(4));
								g_MirvGlow.RefreshFlags();
								return;
							}
							advancedfx::Message(
								"%s %s %s %s 0|1\n"
								"Current Value: %s\n"
								, arg0, arg1, kNadeNames[nadeIdx], teamIdx == 0 ? "t" : "ct",
								g_MirvGlow.nades[nadeIdx][teamIdx] ? "1" : "0"
							);
							return;
						}
					}

					advancedfx::Message(
						"%s %s %s T  0|1 - Enable (1) / disable (0) glow for T %s.\n"
						"%s %s %s CT 0|1 - Enable (1) / disable (0) glow for CT %s.\n"
						, arg0, arg1, kNadeNames[nadeIdx], arg1
						, arg0, arg1, kNadeNames[nadeIdx], arg1
					);
					return;
				}
            }

			advancedfx::Message(
				"%s %s smokes     T  0|1 - Enable (1) / disable (0) glow for T smokes.\n"
				"%s %s smokes     CT 0|1 - Enable (1) / disable (0) glow for CT smokes.\n"
				"%s %s grenades   T  0|1 - Enable (1) / disable (0) glow for T grenades.\n"
				"%s %s grenades   CT 0|1 - Enable (1) / disable (0) glow for CT grenades.\n"
				"%s %s flashbangs T  0|1 - Enable (1) / disable (0) glow for T flashbangs.\n"
				"%s %s flashbangs CT 0|1 - Enable (1) / disable (0) glow for CT flashbangs.\n"
				"%s %s molotovs   T  0|1 - Enable (1) / disable (0) glow for T molotovs.\n"
				"%s %s molotovs   CT 0|1 - Enable (1) / disable (0) glow for CT molotovs.\n"
				"%s %s decoys     T  0|1 - Enable (1) / disable (0) glow for T decoys.\n"
				"%s %s decoys     CT 0|1 - Enable (1) / disable (0) glow for CT decoys.\n"
				, arg0, arg1
				, arg0, arg1
				, arg0, arg1
				, arg0, arg1
				, arg0, arg1
				, arg0, arg1
				, arg0, arg1
				, arg0, arg1
				, arg0, arg1
				, arg0, arg1
			);
			return;
        } else if (!_stricmp("players", arg1)) {
            if (3 <= argC) {
                const char * arg2 = args->ArgV(2);
                if (!_stricmp("set", arg2) && 5 <= argC) {
                    const char * arg3 = args->ArgV(3);
                    if(StringIBeginsWith(arg3,"x")) arg3++;
                    g_MirvGlow.players[strtoull(arg3,nullptr,10)] = 0 != atoi(args->ArgV(4));
                    g_MirvGlow.RefreshFlags();
                    return;
                }
                else if (!_stricmp("remove", arg2) && 4 <= argC) {
                    const char * arg3 = args->ArgV(3);
                    if(StringIBeginsWith(arg3,"x")) arg3++;                    
                    g_MirvGlow.players.erase(strtoull(arg3,nullptr,10));
                    g_MirvGlow.RefreshFlags();
                    return;
                }
                else if (!_stricmp("print", arg2)) {
                    for(auto it = g_MirvGlow.players.begin(); it != g_MirvGlow.players.end(); it++) {
                        advancedfx::Message("x%llu: %i\n",it->first,it->second ? 1 : 0);
                    }
                    return;
                }                
                else if (!_stricmp("help", arg2)) {
                    deathMsgPlayers_PrintHelp_Console();
					return;
				}
            }
			advancedfx::Message(
				"%s %s set x<ullXuid> 0|1 - Enable (1) / disable (0) glow for given player.\n"
				"%s %s remove x<ullXuid> - Remove entry from list.\n"
				"%s %s print - Print entries.\n"
				"%s %s help - Print players info.\n"
				, arg0, arg1
				, arg0, arg1
				, arg0, arg1
				, arg0, arg1
			);
            return;
        } else if (!_stricmp("entities", arg1)) {
            if (3 <= argC) {
                const char * arg2 = args->ArgV(2);
                if (!_stricmp("set", arg2) && 5 <= argC) {
                    auto arg3 = atoi(args->ArgV(3));
                    g_MirvGlow.entities[arg3] = 0 != atoi(args->ArgV(4));
                    g_MirvGlow.RefreshFlags();
                    return;
                }
                else if (!_stricmp("remove", arg2) && 4 <= argC) {
                    auto arg3 = atoi(args->ArgV(3));
                    g_MirvGlow.entities.erase(arg3);
                    g_MirvGlow.RefreshFlags();
                    return;
                }
                else if (!_stricmp("print", arg2)) {
                    for(auto it = g_MirvGlow.entities.begin(); it != g_MirvGlow.entities.end(); it++) {
                        advancedfx::Message("%i: %i\n",it->first,it->second ? 1 : 0);
                    }
                    return;
                }                
            }
			advancedfx::Message(
				"%s %s set <iHandle> 0|1 - Enable (1) / disable (0) glow for given entity.\n"
				"%s %s remove <iHandle> - Remove entry from list.\n"
				"%s %s print - Print entries.\n"
				"Tip: use mirv_listentities to get handles.\n"
				, arg0, arg1
				, arg0, arg1
				, arg0, arg1
			);
            return;
        }
    }

    advancedfx::Message(
        "%s projectiles [...] - Control glow per projectiles.\n"
		"%s players [...] - Control glow per player.\n"
		"%s entities [...] - Control glow per entity.\n"
        , arg0
        , arg0
        , arg0
    );
}

// we probably need addresses.cpp at this point
typedef void* (__fastcall * ForceUpdateSkybox_t)(void* This);
extern ForceUpdateSkybox_t org_ForceUpdateSkybox;

extern uint32_t g_Skybox_UnkPtr_Offset;

bool getAddressesFromClient(HMODULE clientDll) {
	bool res = true;

	// near "OnFlashMaxAlphaChanged"
	// checks for m_flFlashMaxAlpha in param_2 and sets it to param_3 if it's not the same
	g_Original_OnFlashMaxAlphaChanged = (g_Original_OnFlashMaxAlphaChanged_t)getAddress(clientDll, "F3 41 0F 10 08 F3 0F 10 82 ?? ?? ?? ?? 0F 2E C1 7A ?? 74 ??");
	if(g_Original_OnFlashMaxAlphaChanged == 0) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));
		res = false;
	}

	// called in func with "cs_win_panel_match", "cs_game_disconnected", "cs_match_end_restart","nextlevel_changed","hltv_replay" in the end inside if statement
	// has strings "team_intro_end", "hide_deathpanel" (upstream da7252d0, CS2 2000915)
	size_t g_Original_EOM_addr = getAddress(clientDll, "48 8B C4 88 50 ?? 55 41 56 48 8B EC 48 83 EC ?? 80 79 ?? 00 4C 8B F1");
	if(g_Original_EOM_addr == 0) {
		advancedfx::Warning("AFXWARNING: mirv_endofmatch is unavailable for this CS2 build.\n");
	}

	// See where spec_show_xray is checked, has offsets to glowProperty
	// Also called first in 242 vtable function for C_BaseModelEntity and other 100+ entities with m_Glow (CGlowProperty)
	size_t g_Original_setGlowProps_addr = getAddress(clientDll, "48 89 5C 24 ?? 57 48 83 EC ?? 48 8B 05 ?? ?? ?? ?? 48 8B D9 F3 0F 10 41");
	if (g_Original_setGlowProps_addr == 0) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));
		res = false;
	}

	g_Original_EOM = (g_Original_EOM_t)(g_Original_EOM_addr);
	g_Original_setGlowProps = (g_Original_setGlowProps_t)(g_Original_setGlowProps_addr);

	// C_BaseModelEntity vtable 242 it should have 2 function calls with m_Glow (CGlowProperty)
	// go to second function call, there go to first function call
	// that function should return m_bGlowing of CGlowProperty

	if (auto addr = getAddress(clientDll, "E8 ?? ?? ?? ?? 45 33 F6 84 C0 0F 84")) {
		org_shouldGlow = (org_shouldGlow_t)(addr + 5 + *(int32_t*)(addr + 1));
	} else ErrorBox(MkErrStr(__FILE__, __LINE__)); 

   // Has offset to material of skybox (other members too), pCSceneSystem and it's function to update skybox.
   //
   // Could be found if you see callstack for function of vtable for CSceneSystem (currently 39th)
   // To trigger update just skip demo backwards or load level.
   //
   // Also it's referenced in 10th vtable function of C_EnvSky (we are getting it from there)
   //
   // 1801c02cb 48  8b  0d       MOV        RCX, qword ptr [DAT_182025518] // CSceneSystem
   //           46  52  e6  01
   // 1801c02d2 48  8d  55  30   LEA        RDX => local_res8, [RBP + 0x30]
   // 1801c02d6 48  8b  01       MOV        RAX, qword ptr [RCX]
   // 1801c02d9 4c  8b  88       MOV        R9, qword ptr [RAX + 0x138] // 39th function of CSceneSystem
   //           38  01  00  00
   // 1801c02e0 48  8b  87       MOV        RAX, qword ptr [RDI + 0xec0] // offset to m_hSkyMaterial of C_EnvSky
   //           c0  0e  00  00
   // 1801c02e7 48  89  45  30   MOV        qword ptr [RBP + local_res8], RAX
   // 1801c02eb 41  ff  d1       CALL       R9

	if (auto addr = getAddress(clientDll, "33 DB 48 8D 05 ?? ?? ?? ?? 48 8B CF 48 89 44 24 ??")) {
		auto offset = *(int32_t*)(addr + 5);
		org_ForceUpdateSkybox = (ForceUpdateSkybox_t)(addr + 2 + 7 + offset);
	} else ErrorBox(MkErrStr(__FILE__, __LINE__));

	// Must hit the lea inside ForceUpdateSkybox (C_EnvSky pointer field, 0x10E8 in 2026-09-23 build).
	// The shorter "48 8D B3 ?? ?? ?? ?? 48 8B 0E" first matches an unrelated function there (offset 0x118).
	if (auto addr = getAddress(clientDll, "48 8D B3 ?? ?? ?? ?? 48 8B 0E 48 85 C9")) {
		g_Skybox_UnkPtr_Offset =  *(uint32_t*)(addr + 3);
	} else ErrorBox(MkErrStr(__FILE__, __LINE__));

	return res;
}

void HookMirvCommands(HMODULE clientDll) {
	if (g_bHookedMirvCommands) return;

	if (!getAddressesFromClient(clientDll)) return;

	DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());

	DetourAttach(&(PVOID&)g_Original_OnFlashMaxAlphaChanged, new_OnFlashMaxAlphaChanged);
	if (g_Original_EOM) DetourAttach(&(PVOID&)g_Original_EOM, new_EOM);
	DetourAttach(&(PVOID&)g_Original_setGlowProps, new_setGlowProps);
	DetourAttach(&(PVOID&)org_shouldGlow, new_shouldGlow);
	DetourAttach(&(PVOID&)org_ForceUpdateSkybox, new_ForceUpdateSkybox);

	if(NO_ERROR != DetourTransactionCommit()) {
		ErrorBox("Failed to detour MirvCommands functions.");
		return;
	}

	g_bHookedMirvCommands = true;
};

