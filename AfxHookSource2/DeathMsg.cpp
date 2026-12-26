#include "stdafx.h"

#include <iostream>
#include "WrpConsole.h"
#include "../Shared/MirvDeathMsgFilter.h"

#include <cstddef>
#include <Windows.h>
#include "../Shared/binutils.h"
#include "../Deps/release/Detours/src/detours.h"

#include "../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../Deps/release/prop/cs2/sdk_src/public/igameevents.h"
#include "../Deps/release/prop/cs2/sdk_src/public/tier1/utlmap.h"
#include "../Deps/release/prop/cs2/sdk_src/public/tier1/utlstring.h"

#include "DeathMsg.h"
#include "Globals.h"
#include "ClientEntitySystem.h"
#include "SchemaSystem.h"
#include "MirvColors.h" 

#include "addresses.h"

#include <set>
#include <algorithm>
#include <cstdio>
#include <vector>

// TODO: move panorama stuff out after addresses.cpp is done
// decompose/change myPanoramaWrapper too
// doing it messy way here for now because lazy

// credit https://github.com/danielkrupinski/Osiris

void* g_CStylePropertyOpacity_vtable = 0;

typedef void(__fastcall *g_CPanelStyleSetStyleProperty_t)(void* This, void* property, bool transition);
g_CPanelStyleSetStyleProperty_t g_CPanelStyleSetStyleProperty = nullptr;

struct CPanel2D {
	const char* getClassName() {
		// in case it breaks see nearby functions in vtable, it just returns DAT
		void * pClientClass = ((void * (__fastcall *)(void *)) (*(void***)this)[61]) (this);

		if(pClientClass) {
			return *(const char**)((unsigned char*)pClientClass + 0x8);
		}

		return nullptr;
	}
};

struct StylePropertySymbolMap {
    typedef uint8_t* (__fastcall *Resolve_t)(uint8_t* out, const char* stylePropertyName);

    uint8_t findSymbol(const char* stylePropertyName) {
        // Prefer Panorama's own lookup function: it does not depend on the private map layout,
        // which moves between CS2 builds. The map below stays as diagnostics + fallback.
        if (resolve) {
            uint8_t result = 0xFF;
            resolve(&result, stylePropertyName);
            return result;
        }

        if (!symbols) return 0xFF;

		for (int i = 0; i < symbols->numElements; ++i) {
            if (std::strcmp(symbols->memory[i].key.Get(), stylePropertyName) == 0)
                return symbols->memory[i].value;
        }

        return 0xFF;
    }

    Resolve_t resolve = nullptr;
    SOURCESDK::CS2::CUtlMap<SOURCESDK::CS2::CUtlString, uint8_t>* symbols = nullptr;
} g_PanoramaStylePropertySymbols;

CON_COMMAND(__mirv_panorama_dump_style_symbols, "") {
	auto symbols = g_PanoramaStylePropertySymbols.symbols;
	if (!symbols) {
		advancedfx::Warning("AFXWARNING: Panorama style-symbol dumping is unavailable for this CS2 build.\n");
		return;
	}

	for (int i = 0; i < symbols->numElements; ++i) {
		auto node = symbols->memory[i];
		advancedfx::Message("%i: %s\n", node.value, node.key.Get());
	}
}

struct StylePropertyOpacity {
	void* vtable;
	uint8_t id;
	bool disallowTransition = false;
	u_char pad[0x6];
	float value;

	StylePropertyOpacity() {} 

	StylePropertyOpacity(void* vt, uint8_t i, float v) 
		: vtable(vt), id(i), value(v) {}

};

bool makeOpacityProperty(StylePropertyOpacity* out, float value) {
	auto id = g_PanoramaStylePropertySymbols.findSymbol("opacity");
	if (g_CStylePropertyOpacity_vtable == nullptr || id == 0xFF) return false;

	*out = StylePropertyOpacity { g_CStylePropertyOpacity_vtable, id, value};

	return true;
}

struct CUIPanel {
	bool setOpacity(float value) {
		auto style = (u_char*)(this + CS2::PanoramaUIPanel::panelStyle);

		StylePropertyOpacity styleProp;
		if (!makeOpacityProperty(&styleProp, value)) return false;

		g_CPanelStyleSetStyleProperty(style, &styleProp, true);

		return true;
	}
};

currentGameCamera g_CurrentGameCamera;

namespace CS2 {
	namespace PanoramaUIPanel {
		ptrdiff_t getAttributeString = 0;
		ptrdiff_t setAttributeString = 0;
	}

	namespace PanoramaPanelStyle {
		ptrdiff_t setPanelStyleProperty = 0;
	}

	namespace PanoramaUIEngine {
		ptrdiff_t makeSymbol = 0;
	}
};

struct PlayerInfo {
	char* name;
	uint64_t xuid;
	int specKey;
	int userId;
	u_char* playerController;
};

PlayerInfo getSpectatedPlayer() 
{
	PlayerInfo result = {0,0,0,-1,0};
	auto cameraOrigin = g_CurrentGameCamera.origin;
	auto cameraAngles = g_CurrentGameCamera.angles;

	auto checkPawn = [&](CEntityInstance* ent) -> bool {
		if(!ent || !ent->IsPlayerPawn()) return false;

		float entityOrigin[3];
		ent->GetRenderEyeOrigin(entityOrigin);
		float entityAngles[3];
		ent->GetRenderEyeAngles(entityAngles);

		const double d0 = std::abs(std::abs(entityOrigin[0]) - std::abs(cameraOrigin[0]));
		const double d1 = std::abs(std::abs(entityOrigin[1]) - std::abs(cameraOrigin[1]));
		const double d2 = std::abs(std::abs(entityOrigin[2]) - std::abs(cameraOrigin[2]));
		const double d3 = std::abs(std::abs(entityAngles[0]) - std::abs(cameraAngles[0]));
		const double d4 = std::abs(std::abs(entityAngles[1]) - std::abs(cameraAngles[1]));
		const double d5 = std::abs(std::abs(entityAngles[2]) - std::abs(cameraAngles[2]));

		if (d0 > 0.2f || d1 > 0.2f || d2 > 0.2f || d3 > 0.2f || d4 > 0.2f || d5 > 0.2f)
			return false;

		auto controllerIndex = ent->GetPlayerControllerHandle().GetEntryIndex();
		if (-1 == controllerIndex) return false;

		auto playerController = (CEntityInstance*)g_GetEntityFromIndex(*g_pEntityList,controllerIndex);
		if (!playerController) return false;

		auto xuid = *(uint64_t*)((u_char*)(playerController) + g_clientDllOffsets.CBasePlayerController.m_steamID);
		auto name = (char*)((u_char*)(playerController) + g_clientDllOffsets.CBasePlayerController.m_iszPlayerName);

		if (0 == xuid) advancedfx::Warning("Error: could not find xuid for entity %i\n", controllerIndex);
		if (nullptr == name || 0 == strlen(name)) advancedfx::Warning("Error: could not find name for entity %i\n", controllerIndex);

		result.name = name;
		result.xuid = xuid;
		result.userId = controllerIndex - 1;
		result.playerController = (u_char*)(playerController);
		// speckey is not really needed here
		return true;
	};

	if (AfxEntityRegistry_Ready()) {
		for (const AfxTrackedEntity& te : AfxEntityRegistry_PlayerPawns()) {
			if (checkPawn(AfxResolveTrackedEntity(te)))
				break;
		}
	} else {
		int highestIndex = GetHighestEntityIndex();
		for(int i = 0; i < highestIndex + 1; i++)
		{
			if(auto ent = (CEntityInstance*)g_GetEntityFromIndex(*g_pEntityList,i))
			{
				if (checkPawn(ent))
					break;
			}
		}
	}

	if (-1 == result.userId) 
		advancedfx::Warning(
			"Could not find spectated player.\n"
			"Make sure you're in pov mode and camera fully switched.\n"		
		);

	return result;
};

namespace {

int CollectSortedControllers(CEntityInstance** outEnts, int* outIndices, int maxOut) {
	int count = 0;
	if (AfxEntityRegistry_Ready()) {
		for (const AfxTrackedEntity& te : AfxEntityRegistry_PlayerControllers()) {
			if (count >= maxOut) break;
			if (CEntityInstance* ent = AfxResolveTrackedEntity(te); ent && ent->IsPlayerController()) {
				int pos = count++;
				while (pos > 0 && outIndices[pos - 1] > te.index) {
					outIndices[pos] = outIndices[pos - 1];
					outEnts[pos] = outEnts[pos - 1];
					--pos;
				}
				outIndices[pos] = te.index;
				outEnts[pos] = ent;
			}
		}
	} else {
		int highestIndex = GetHighestEntityIndex();
		for (int i = 0; i <= highestIndex && count < maxOut; ++i) {
			if (auto ent = (CEntityInstance*)g_GetEntityFromIndex(*g_pEntityList, i)) {
				if (!ent->IsPlayerController()) continue;
				outIndices[count] = i;
				outEnts[count] = ent;
				++count;
			}
		}
	}
	return count;
}

uint64_t ReadControllerXuidDirect(int entindex) {
	if (entindex < 0 || entindex > GetHighestEntityIndex())
		return 0;
	auto ent = AfxGetEntityFromIndexSafe(entindex);
	if (!ent || !ent->IsPlayerController())
		return 0;
	auto teamNumber = *(int*)((u_char*)(ent) + g_clientDllOffsets.C_BaseEntity.m_iTeamNum);
	if (0 == teamNumber || 1 == teamNumber)
		return 0;
	return *(uint64_t*)((u_char*)(ent) + g_clientDllOffsets.CBasePlayerController.m_steamID);
}

bool FindControllerBySpecKey(int targetSpecKey, int* outControllerIndex, uint64_t* outXuid) {
	CEntityInstance* ents[64];
	int indices[64];
	const int count = CollectSortedControllers(ents, indices, 64);
	int slotCT = 0;
	int slotT = 0;
	for (int k = 0; k < count; ++k) {
		CEntityInstance* ent = ents[k];
		auto teamNumber = *(int*)((u_char*)(ent) + g_clientDllOffsets.C_BaseEntity.m_iTeamNum);
		if (0 == teamNumber || 1 == teamNumber) continue;
		int slot = 0;
		if (3 == teamNumber) {
			slot = 1 + slotCT;
			++slotCT;
		} else if (2 == teamNumber) {
			slot = 6 + slotT;
			++slotT;
		}
		slot = slot % 10;
		if (slot == targetSpecKey) {
			if (outControllerIndex) *outControllerIndex = indices[k];
			if (outXuid) *outXuid = *(uint64_t*)((u_char*)(ent) + g_clientDllOffsets.CBasePlayerController.m_steamID);
			return true;
		}
	}
	return false;
}

bool FindControllerByXuid(uint64_t targetXuid, int* outControllerIndex) {
	CEntityInstance* ents[64];
	int indices[64];
	const int count = CollectSortedControllers(ents, indices, 64);
	for (int k = 0; k < count; ++k) {
		CEntityInstance* ent = ents[k];
		auto teamNumber = *(int*)((u_char*)(ent) + g_clientDllOffsets.C_BaseEntity.m_iTeamNum);
		if (0 == teamNumber || 1 == teamNumber) continue;
		auto xuid = *(uint64_t*)((u_char*)(ent) + g_clientDllOffsets.CBasePlayerController.m_steamID);
		if (xuid == targetXuid) {
			if (outControllerIndex) *outControllerIndex = indices[k];
			return true;
		}
	}
	return false;
}

} // namespace

PlayerInfo getPlayerInfoFromControllerIndex(int entindex)
{
	PlayerInfo result = {0,0,0,0,0};

	// Left screen side keys: 1, 2, 3, 4, 5
	// Right screen side keys: 6, 7, 8, 9, 0
	int slotCT = 0;
	int slotT = 0;

	bool swapPlayerSide = false;
	CEntityInstance* ents[64];
	int indices[64];
	const int count = CollectSortedControllers(ents, indices, 64);

	for (int k = 0; k < count; ++k)
	{
		CEntityInstance* ent = ents[k];
		const int i = indices[k];

		auto teamNumber = *(int*)((u_char*)(ent) + g_clientDllOffsets.C_BaseEntity.m_iTeamNum);
		if (0 == teamNumber || 1 == teamNumber) continue;

		int slot = 0;
		if (3 == teamNumber) // CT
		{
			slot = 1 + slotCT;
			if (swapPlayerSide) slot += 5;
			++slotCT;
		} 
		else if (2 == teamNumber) // T
		{
			slot = 1 + slotT;
			if (!swapPlayerSide) slot += 5;
			++slotT;
		}
		slot = slot % 10;

		if(i != entindex) continue;

		auto xuid = *(uint64_t*)((u_char*)(ent) + g_clientDllOffsets.CBasePlayerController.m_steamID);
		auto name = (char*)((u_char*)(ent) + g_clientDllOffsets.CBasePlayerController.m_iszPlayerName);

		if (0 == xuid) advancedfx::Warning("Error: could not find xuid for entity %i\n", i);
		if (nullptr == name || 0 == strlen(name)) advancedfx::Warning("Error: could not find name for entity %i\n", i);

		result.name = name;
		result.xuid = xuid;
		result.playerController = (u_char*)(ent);
		result.userId = i - 1;
		result.specKey = slot;

		break;
	}

	return result;
}

void DeathMsgId::operator=(char const * consoleValue) {
	if (!consoleValue)
		return;

	if (StringBeginsWith(consoleValue, "k"))
	{
		this->Mode = Id_Key;
		this->Id.specKey = atoi(consoleValue +1);
	}
	else if (StringBeginsWith(consoleValue, "x"))
	{
		uintptr_t val;
		
		if (0 == _stricmp("xTrace", consoleValue))
		{
			auto player = getSpectatedPlayer();
			if (-1 != player.userId)
				val = player.xuid;
			else 
				val = 0;
		}
		else
			val = strtoull(consoleValue + 1, 0, 10);

		this->operator=(val);
	}
	else
	{
		int val;

		if (0 == _stricmp("trace", consoleValue))
		{
			auto player = getSpectatedPlayer();
			if (-1 != player.userId)
				val = player.userId;
			else 
				val = 0;
		}
		else
			val = atoi(consoleValue);

		this->operator=(val);
	}
};

bool DeathMsgId::EqualsUserId(int userId)
{
	if (Mode == Id_UserId) return userId == Id.userId;

	if (userId < 0)
		return false;

	switch(Mode)
	{
		case Id_Key:
			// in CS2 playercontroller entityindex is userId + 1
			return getPlayerInfoFromControllerIndex(userId + 1).specKey == Id.specKey;
			break;

		case Id_Xuid:
			return ReadControllerXuidDirect(userId + 1) == Id.xuid;
			break;
	}

	return false;
};

int DeathMsgId::ResolveToUserId()
{
	switch(Mode)
	{
	case Id_Key:
		{
			int ctrlIdx = -1;
			if (FindControllerBySpecKey(Id.specKey, &ctrlIdx, nullptr))
				return ctrlIdx - 1;
		}
		return 0;
	case Id_Xuid:
		{
			int ctrlIdx = -1;
			if (FindControllerByXuid(Id.xuid, &ctrlIdx))
				return ctrlIdx - 1;
		}
		return 0;
	}

	return Id.userId;
};

struct myPanoramaWrapper {
// credit https://github.com/danielkrupinski/Osiris 
// for engine and panel methods
	bool hooked = false;

	short lifeTimeSymbol = -1;
	short spawnTimeSymbol = -1;
	u_char** pUIEngine = nullptr;
	u_char** pHudPanel = nullptr;
	u_char** pMainMenuPanel = nullptr;

	struct ColorEntry {
		u_char* pointer;
		bool use;
		uint32_t value;
		uint32_t defaultValue;
		std::string userValue = "";

		bool convertColorFromStrToInt (const char* str, uint32_t* outColor) {
			if (nullptr == str || nullptr == outColor) return false;

			auto hexStr = afxUtils::rgbaToHex(str, " ");
			if (hexStr.length() != 8) return false;

			*outColor = afxUtils::hexStrToInt(hexStr);
			return true;
		}; 

		bool setColor(const char* arg) {
			if (nullptr == arg) return false;
			if (0 == _stricmp("default", arg))
			{
				use = false;
				value = defaultValue;
				return true;
			}

			for (auto it = afxBasicColors.begin(); it != afxBasicColors.end(); ++it)
			{
				if (0 == _stricmp(it->name, arg))
				{
					use = true;
					userValue = arg;
					value = afxUtils::rgbaToHex(it->value);

					return true;
				}
			}
			return false;
		}

		bool setColor(advancedfx::ICommandArgs* args) {
			auto argc = args->ArgC();

			if (argc == 5)
			{
				uint32_t color;
				std::string str = "";
				str.append(args->ArgV(1));
				str.append(" ");
				str.append(args->ArgV(2));
				str.append(" ");
				str.append(args->ArgV(3));
				str.append(" ");
				str.append(args->ArgV(4));

				if (convertColorFromStrToInt(str.c_str(), &color))
				{
					use = true;
					userValue = str.c_str();
					value = color;
					return true;
				}
			}

			return false;
		};
	};

	ColorEntry BorderColor = { nullptr, false, 0xFF0000E1, 0xFF0000E1 };
	ColorEntry BackgroundColor = { nullptr, false, 0xA0000000, 0xA0000000 };
	ColorEntry LocalBackgroundColor = { nullptr, false, 0xE7000000, 0xE7000000 };
	ColorEntry CTcolor = { nullptr, false, 0xFFE69C6F, 0xFFE69C6F };
	ColorEntry Tcolor = { nullptr, false, 0xFF54BEEA, 0xFF54BEEA };

	void initSymbols() {
		if (-1 != lifeTimeSymbol) return;

		if (nullptr == pUIEngine){
			advancedfx::Warning("pUIEngine is null\n");
			return;
		}

		typedef short(__fastcall *makeSymbol_t)(u_char* ptr, int type, const char* name);
		const auto makeSymbol = *(makeSymbol_t*)((*(u_char**)(*pUIEngine)) + CS2::PanoramaUIEngine::makeSymbol);

		lifeTimeSymbol = makeSymbol(*pUIEngine, 0, "Lifetime");
		spawnTimeSymbol = makeSymbol(*pUIEngine, 0, "SpawnTime");
	};

	u_char* getDeathnotices(){
		if (nullptr == pHudPanel){
			advancedfx::Warning("pHudPanel is null\n");
			return nullptr;
		}

		// *pHudPanel is null until the HUD exists and null again after teardown -- checking only
		// the slot above leaves this dereference to fault (see AfxHookSource2_GetPanoramaHudPanel).
		const auto hudRoot = ((u_char**)pHudPanel)[0];
		if (!hudRoot) return nullptr;
		const auto hudPanel = ((u_char**)hudRoot)[1];
		if (!hudPanel) return nullptr;
		const auto hudDeathNotice = findChildInLayoutFile(hudPanel, "HudDeathNotice");
		if (!hudDeathNotice) return nullptr;
		const auto visibleNotices = findChildInLayoutFile(hudDeathNotice, "VisibleNotices");
		if (!visibleNotices) return nullptr;

		auto deathnotices = visibleNotices + CS2::PanoramaUIPanel::children;

		return deathnotices;
	};

	bool clearDeathnotices(){
		initSymbols();

		const auto pDeathnotices = getDeathnotices(); // dunno how to invalidate it, so will get it each time
		if (nullptr == pDeathnotices) return false;

		if (*(int*)pDeathnotices == 0) return false;

		bool result = false;

		for (int i = 0; i < *(int*)pDeathnotices; i++) {
			const auto panel = ((u_char***)pDeathnotices)[1][i];

			typedef const char* (__fastcall *getAttributeString_t)(u_char* ptr, short attributeName, const char* defaultValue);
			const auto getAttributeString = *(getAttributeString_t*)(*(u_char**)panel + CS2::PanoramaUIPanel::getAttributeString);

			typedef void* (__fastcall *setAttributeString_t)(u_char* ptr, short attributeName, const char* defaultValue);
			const auto setAttributeString = *(setAttributeString_t*)(*(u_char**)panel + CS2::PanoramaUIPanel::setAttributeString);

			const auto lifetimeString = getAttributeString(panel, lifeTimeSymbol, "");
			if (!lifetimeString || strlen(lifetimeString) == 0) continue;

			const auto spawnTimeString = getAttributeString(panel, spawnTimeSymbol, "");
			if (!spawnTimeString || strlen(spawnTimeString) == 0) continue;

			setAttributeString(panel, lifeTimeSymbol, "0.001");
			char timeBuf[32];
			std::snprintf(timeBuf, sizeof(timeBuf), "%f", g_CurrentGameCamera.time - 1);
			setAttributeString(panel, spawnTimeSymbol, timeBuf);
			result = true;
		}

		return result;
	}

	void printChildren(const char* parentId) {
		// Had no guard at all: a console command that could take the process down if it ran
		// before the HUD existed or after it went away.
		if (!pHudPanel) return;
		auto hudRoot = ((u_char**)pHudPanel)[0];
		if (!hudRoot) return;
		auto parentPanel = ((u_char**)hudRoot)[1];
		if (!parentPanel) return;

		if (strlen(parentId) > 0) {
			auto r = findChildInLayoutFile(parentPanel, parentId);
			if (r) {
				parentPanel = r;
			} else {
				auto r2 = findChildrenInLayoutFileByClassName(parentPanel, parentId);
				if (!r2.empty()) parentPanel = r2[0]; // could be multiple there
			}
		} 

		auto parentPanelId = *(char**)(parentPanel + CS2::PanoramaUIPanel::panelId);
		auto parentPanel2D = *(CPanel2D**)(parentPanel + 0x8);

		advancedfx::Message("ClientClass / PanelId:\n");
		if (0 != parentPanel2D)
			advancedfx::Message("%s / %s\n", parentPanel2D->getClassName(), parentPanelId);
		else 
			advancedfx::Message("%s / %s\n", "null", parentPanelId);

		const auto children = parentPanel + CS2::PanoramaUIPanel::children;
		if (!children) {
			advancedfx::Warning("No children found.\n");
			return;
		};

		for (int i = 0; i < *(int*)children; ++i) {
			const auto panel = ((u_char***)children)[1][i];
			const auto panelId = *(char**)(panel + CS2::PanoramaUIPanel::panelId);
			auto panel2D = *(CPanel2D**)(panel + 0x8);

			if (!panelId && !panel2D) continue;

			if (0 != panel2D)
				advancedfx::Message("\t%s / %s\n", panel2D->getClassName(), panelId);
			else 
				advancedfx::Message("\t%s / %s\n", "null", panelId);
		}

	}

	void findChildrenInLayoutFileByClassNameInto(u_char* parentPanel, const char* classNameToFind, std::vector<u_char*>& res) {
		if (!parentPanel) return;

		const auto children = parentPanel + CS2::PanoramaUIPanel::children;
		if (!children) return;
		const int count = *(int*)children;
		auto** list = ((u_char***)children)[1];
		if (count <= 0 || !list) return;

		for (int i = 0; i < count; ++i) {
			const auto panel = list[i];
			if (!panel) continue;
			auto panel2D = *(CPanel2D**)(panel + 0x8);
			if (!panel2D) continue;

			auto panelClassName = panel2D->getClassName();

			if (panelClassName && strcmp(panelClassName, classNameToFind) == 0) {
				res.emplace_back(panel);
			};
		}

		for (int i = 0; i < count; ++i) {
			const auto panel = list[i];
			if (!panel) continue;
			const auto panelFlags = *(const u_char*)(panel + CS2::PanoramaUIPanel::panelFlags);
			if ((panelFlags & CS2::PanoramaUIPanel::k_EPanelFlag_HasOwnLayoutFile) == 0) {
				findChildrenInLayoutFileByClassNameInto(panel, classNameToFind, res);
			}
		}
	}

	std::vector<u_char*> findChildrenInLayoutFileByClassName(u_char* parentPanel, const char* classNameToFind) {
		std::vector<u_char*> res;
		findChildrenInLayoutFileByClassNameInto(parentPanel, classNameToFind, res);
		return res;
	}

	u_char* findChildInLayoutFile(u_char* parentPanel, const char* idToFind){
		if (!parentPanel) return nullptr;

		const auto children = parentPanel + CS2::PanoramaUIPanel::children;
		if (!children) return nullptr;
		const int count = *(int*)children;
		auto** list = ((u_char***)children)[1];
		if (count <= 0 || !list) return nullptr;

		for (int i = 0; i < count; ++i) {
			const auto panel = list[i];
			if (!panel) continue;
			const auto panelId = *(char**)(panel + CS2::PanoramaUIPanel::panelId);
			if (!panelId) continue;
			if (strcmp(panelId, idToFind) == 0) {
				return panel;
			};
		}

		for (int i = 0; i < count; ++i) {
			const auto panel = list[i];
			if (!panel) continue;
			const auto panelFlags = *(const u_char*)(panel + CS2::PanoramaUIPanel::panelFlags);
			if ((panelFlags & CS2::PanoramaUIPanel::k_EPanelFlag_HasOwnLayoutFile) == 0) {
				if (const auto found = findChildInLayoutFile(panel, idToFind)) {
					return found;
				}
			}
		}

		return nullptr;
	};

	void applyColors() {
		if (nullptr != BorderColor.pointer) {
			*(uint32_t*)(BorderColor.pointer + 0x38 + 4*0) = BorderColor.use ? BorderColor.value : BorderColor.defaultValue;
			*(uint32_t*)(BorderColor.pointer + 0x38 + 4*1) = BorderColor.use ? BorderColor.value : BorderColor.defaultValue;
			*(uint32_t*)(BorderColor.pointer + 0x38 + 4*2) = BorderColor.use ? BorderColor.value : BorderColor.defaultValue;
			*(uint32_t*)(BorderColor.pointer + 0x38 + 4*3) = BorderColor.use ? BorderColor.value : BorderColor.defaultValue;
		}
		if (nullptr != LocalBackgroundColor.pointer) {
			*(uint32_t*)(LocalBackgroundColor.pointer +0x20) = LocalBackgroundColor.use ? LocalBackgroundColor.value : LocalBackgroundColor.defaultValue;
		}	
		if (nullptr != BackgroundColor.pointer) {
			*(uint32_t*)(BackgroundColor.pointer +0x20) = BackgroundColor.use ? BackgroundColor.value : BackgroundColor.defaultValue;
		}	
		if (nullptr != CTcolor.pointer) {
			*(uint32_t*)(CTcolor.pointer + 0x20) = CTcolor.use ? CTcolor.value : CTcolor.defaultValue;
		}
		if (nullptr != Tcolor.pointer) {
			*(uint32_t*)(Tcolor.pointer + 0x20) = Tcolor.use ? Tcolor.value : Tcolor.defaultValue;
		}
	}

	/*
	void updateHudPanelStyles() {
		// currently not required.
		const auto hudPanel = ((u_char***)pHudPanel)[0][1];
		if (hudPanel) {
			// Function is called also in if after refrence to "CUIPanel::AddClassesInternal - apply old dirty styles":
			// and is also at vtable entry 71 of panorama panel class.
			void (__fastcall * applyStyleFn)(void *, signed short int) = (void (__fastcall *)(void *, signed short int))((*(void***)hudPanel)[71]);
			applyStyleFn(hudPanel, 0);
		}
	}
	*/

} g_myPanoramaWrapper;

unsigned char** AfxHookSource2_GetPanoramaUiEngine() {
	return g_myPanoramaWrapper.pUIEngine;
}

CON_COMMAND(__mirv_panorama_print_children, "") {
	const auto arg0 = args->ArgV(0);
	int argc = args->ArgC();

	if (2 <= argc)
	{
		const char * arg1 = args->ArgV(1);
		g_myPanoramaWrapper.printChildren(arg1);
	} else {
		g_myPanoramaWrapper.printChildren("");
	}
}

typedef unsigned int (__fastcall *g_Original_hashString_t)(const char* string, unsigned int length, unsigned int lengthXorSeed);
g_Original_hashString_t g_Original_hashString = nullptr;

namespace {

SOURCESDK::CS2::CKV3MemberName MakeDeathMsgKeySymbol(const char* string) {
	size_t len = strlen(string);
	unsigned int hash = g_Original_hashString(string, (unsigned int)len, (unsigned int)len ^ 0x31415926);
	return SOURCESDK::CS2::CKV3MemberName((int)hash, -1, string);
}

struct DeathMsgKeySymbols {
	SOURCESDK::CS2::CKV3MemberName attacker;
	SOURCESDK::CS2::CKV3MemberName userid;
	SOURCESDK::CS2::CKV3MemberName assister;
	SOURCESDK::CS2::CKV3MemberName weapon;
	SOURCESDK::CS2::CKV3MemberName assistedflash;
	SOURCESDK::CS2::CKV3MemberName headshot;
	SOURCESDK::CS2::CKV3MemberName penetrated;
	SOURCESDK::CS2::CKV3MemberName dominated;
	SOURCESDK::CS2::CKV3MemberName revenge;
	SOURCESDK::CS2::CKV3MemberName wipe;
	SOURCESDK::CS2::CKV3MemberName noscope;
	SOURCESDK::CS2::CKV3MemberName thrusmoke;
	SOURCESDK::CS2::CKV3MemberName attackerblind;
	SOURCESDK::CS2::CKV3MemberName attackerinair;

	DeathMsgKeySymbols()
		: attacker(MakeDeathMsgKeySymbol("attacker"))
		, userid(MakeDeathMsgKeySymbol("userid"))
		, assister(MakeDeathMsgKeySymbol("assister"))
		, weapon(MakeDeathMsgKeySymbol("weapon"))
		, assistedflash(MakeDeathMsgKeySymbol("assistedflash"))
		, headshot(MakeDeathMsgKeySymbol("headshot"))
		, penetrated(MakeDeathMsgKeySymbol("penetrated"))
		, dominated(MakeDeathMsgKeySymbol("dominated"))
		, revenge(MakeDeathMsgKeySymbol("revenge"))
		, wipe(MakeDeathMsgKeySymbol("wipe"))
		, noscope(MakeDeathMsgKeySymbol("noscope"))
		, thrusmoke(MakeDeathMsgKeySymbol("thrusmoke"))
		, attackerblind(MakeDeathMsgKeySymbol("attackerblind"))
		, attackerinair(MakeDeathMsgKeySymbol("attackerinair"))
	{}
};

const DeathMsgKeySymbols& GetDeathMsgKeySymbols() {
	static const DeathMsgKeySymbols s_keys;
	return s_keys;
}

} // namespace

class MyDeathMsgGameEventWrapper : public SOURCESDK::CS2::IGameEvent, public MyDeathMsgGameEventWrapperBase
{
public:
	MyDeathMsgGameEventWrapper(SOURCESDK::CS2::IGameEvent * event)
	: m_Event(event) { }

	SOURCESDK::CS2::CKV3MemberName hashString(const char * string) {
		return MakeDeathMsgKeySymbol(string);
	}

private:
	static bool IsHashEqual(const SOURCESDK::CS2::CKV3MemberName & a, const SOURCESDK::CS2::CKV3MemberName & b) {
		return a.GetHashCode() == b.GetHashCode();
	}

public:
	virtual ~MyDeathMsgGameEventWrapper() {};
	virtual const char *GetName() const {
		return m_Event->GetName();
	}
	virtual int GetID() const {
		return m_Event->GetID();
	}
	virtual bool IsReliable() const {
		return m_Event->IsReliable();
	}
	virtual bool IsLocal() const {
		return m_Event->IsLocal();
	}
	virtual bool IsEmpty( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol ) {
		return m_Event->IsEmpty(keySymbol);
	}
	virtual bool GetBool( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol) {
		return m_Event->GetBool(keySymbol);
	}
	virtual int GetInt( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol) {
		const DeathMsgKeySymbols& k = GetDeathMsgKeySymbols();
		if (assistedflash.use && IsHashEqual(k.assistedflash, keySymbol)) return assistedflash.value;
		if (headshot.use && IsHashEqual(k.headshot, keySymbol)) return headshot.value;
		if (penetrated.use && IsHashEqual(k.penetrated, keySymbol)) return penetrated.value;
		if (dominated.use && IsHashEqual(k.dominated, keySymbol)) return dominated.value;
		if (revenge.use && IsHashEqual(k.revenge, keySymbol)) return revenge.value;
		if (wipe.use && IsHashEqual(k.wipe, keySymbol)) return wipe.value;
		if (noscope.use && IsHashEqual(k.noscope, keySymbol)) return noscope.value;
		if (thrusmoke.use && IsHashEqual(k.thrusmoke, keySymbol)) return thrusmoke.value;
		if (attackerblind.use && IsHashEqual(k.attackerblind, keySymbol)) return attackerblind.value;
		if (attackerinair.use && IsHashEqual(k.attackerinair, keySymbol)) return attackerinair.value;
		
		return m_Event->GetInt(keySymbol);
	}
	virtual uint64_t GetUint64( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol) {
		return m_Event->GetUint64(keySymbol);
	}
	virtual float GetFloat( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol) {
		return m_Event->GetFloat(keySymbol);
	}
	virtual const char *GetString( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol) {
		if (weapon.use && IsHashEqual(GetDeathMsgKeySymbols().weapon, keySymbol)) return weapon.value;
		return m_Event->GetString(keySymbol);
	}
	virtual void *GetPtr( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol ) {
		return m_Event->GetPtr(keySymbol);
	}
	virtual SOURCESDK::CS2::CEntityHandle GetEHandle( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol ) {
		return m_Event->GetEHandle(keySymbol);
	}
	virtual SOURCESDK::CS2::CEntityInstance *GetEntity( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol) {
		return m_Event->GetEntity(keySymbol);
	}
	virtual void* GetEntityIndex( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol ) {
		return m_Event->GetEntityIndex(keySymbol);
	}
	virtual SOURCESDK::CS2::CPlayerSlot GetPlayerSlot( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol ) {
		const DeathMsgKeySymbols& k = GetDeathMsgKeySymbols();
		if (attacker.newId.use && IsHashEqual(k.attacker, keySymbol)) return SOURCESDK::CS2::CPlayerSlot(attacker.newId.value.ResolveToUserId());
		if (victim.newId.use && IsHashEqual(k.userid, keySymbol)) return SOURCESDK::CS2::CPlayerSlot(victim.newId.value.ResolveToUserId());
		if (assister.newId.use && IsHashEqual(k.assister, keySymbol)) return SOURCESDK::CS2::CPlayerSlot(assister.newId.value.ResolveToUserId());

		return m_Event->GetPlayerSlot(keySymbol);
	}
	virtual SOURCESDK::CS2::CEntityInstance *GetPlayerController( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol ) {
		return m_Event->GetPlayerController(keySymbol);
	}
	virtual SOURCESDK::CS2::CEntityInstance *GetPlayerPawn( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol ) {
		return m_Event->GetPlayerPawn(keySymbol);
	}
	virtual SOURCESDK::CS2::CEntityHandle GetPawnEHandle( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol ) {
		return m_Event->GetPawnEHandle(keySymbol);
	}
	virtual void* GetPawnEntityIndex( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol ) {
		return m_Event->GetPawnEntityIndex(keySymbol);
	}
	virtual void SetBool( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol, bool value ) {
		m_Event->SetBool(keySymbol,value);
	}
	virtual void SetInt( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol, int value ) {
		m_Event->SetInt(keySymbol,value);
	}
	virtual void SetUint64( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol, uint64_t value ) {
		m_Event->SetUint64(keySymbol,value);
	}
	virtual void SetFloat( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol, float value ) {
		m_Event->SetFloat(keySymbol,value);
	}
	virtual void SetString( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol, const char *value ) {
		m_Event->SetString(keySymbol,value);
	}
	virtual void SetPtr( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol, void *value ) {
		m_Event->SetPtr(keySymbol,value);
	}
	virtual void SetEntity(const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol, SOURCESDK::CS2::CEntityInstance *value) {
		m_Event->SetEntity(keySymbol,value);
	}
	virtual void SetEntity( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol, void* value ) {
		m_Event->SetEntity(keySymbol,value);
	}
	virtual void SetPlayer( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol, SOURCESDK::CS2::CEntityInstance *pawn ) {
		m_Event->SetPlayer(keySymbol,pawn);
	}
	virtual void SetPlayer( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol, SOURCESDK::CS2::CPlayerSlot value ) {
		m_Event->SetPlayer(keySymbol,value);
	}
	virtual void SetPlayerRaw( const SOURCESDK::CS2::GameEventKeySymbol_t &controllerKeySymbol, const SOURCESDK::CS2::GameEventKeySymbol_t &pawnKeySymbol, SOURCESDK::CS2::CEntityInstance *pawn ) {
		m_Event->SetPlayerRaw(controllerKeySymbol,pawnKeySymbol,pawn);
	}
	virtual bool HasKey( const SOURCESDK::CS2::GameEventKeySymbol_t &keySymbol ) {
		return m_Event->HasKey(keySymbol);
	}
	virtual void CreateVMTable( void* &Table ) {
		m_Event->CreateVMTable(Table);
	}
	virtual struct SOURCESDK::CS2::KeyValues3* GetDataKeys() const {
		return m_Event->GetDataKeys();
	}

private:
	SOURCESDK::CS2::IGameEvent * m_Event;
};

struct CS2_MirvDeathMsgGlobals : MirvDeathMsgGlobals {
	bool hooked = false; 
	MyDeathMsgGameEventWrapper* activeWrapper = nullptr;
} g_MirvDeathMsgGlobals;

typedef uint64_t (__fastcall *g_Original_getLocalSteamId_t)(void* param_1);
g_Original_getLocalSteamId_t g_Original_getLocalSteamId = nullptr;

uint64_t __fastcall getLocalSteamId(void* param_1) {
	if (nullptr == g_MirvDeathMsgGlobals.activeWrapper && !g_MirvDeathMsgGlobals.useHighlightId)
		return g_Original_getLocalSteamId(param_1);

	uint64_t result = 0;
	MyDeathMsgPlayerEntry entry;
	bool use = false;

	if (nullptr != g_MirvDeathMsgGlobals.activeWrapper) { 
		if (g_MirvDeathMsgGlobals.activeWrapper->attacker.isLocal.use) {
			entry = g_MirvDeathMsgGlobals.activeWrapper->attacker;			
			use = true;
		}
		else if (g_MirvDeathMsgGlobals.activeWrapper->victim.isLocal.use) {
			entry = g_MirvDeathMsgGlobals.activeWrapper->victim;
			use = true;
		}
		else if (g_MirvDeathMsgGlobals.activeWrapper->assister.isLocal.use) {
			entry = g_MirvDeathMsgGlobals.activeWrapper->assister;
			use = true;
		}
	}

	if (g_MirvDeathMsgGlobals.useHighlightId)
	{
		entry.newId.value = g_MirvDeathMsgGlobals.highlightId;
		entry.isLocal.value = true;
		use = true;
	}

	if (use && !entry.isLocal.value) return 0;

	if (!use) return g_Original_getLocalSteamId(param_1);

	switch (entry.newId.value.Mode) {
		case DeathMsgId::Id_Key:
		{
			uint64_t xuid = 0;
			if (FindControllerBySpecKey(entry.newId.value.Id.specKey, nullptr, &xuid) && xuid != 0)
				result = xuid;
		}
		break;
		case DeathMsgId::Id_Xuid:
			result = entry.newId.value.Id.xuid != 0 ? entry.newId.value.Id.xuid : result;
		break;
		case DeathMsgId::Id_UserId:
		{
			const uint64_t xuid = ReadControllerXuidDirect(entry.newId.value.Id.userId + 1);
			result = xuid != 0 ? xuid : result;
		}
		break;
	};

	return result;
};

// param 1 CCSGO_HudDeathNotice : panorama::CPanel2D : panorama::IUIPanelClient : CCSGOHudElement : CGameEventListener : IGameEventListener2
// param 2 IGameEvent
typedef void (__fastcall *g_Original_handlePlayerDeath_t)(u_char* param_1, SOURCESDK::CS2::IGameEvent* param_2);
g_Original_handlePlayerDeath_t g_Original_handlePlayerDeath = nullptr;

void __fastcall handleDeathnotice(u_char* hudDeathNotice, SOURCESDK::CS2::IGameEvent* gameEvent) {
	if (g_MirvDeathMsgGlobals.Filter.empty()
		&& !g_MirvDeathMsgGlobals.useHighlightId
		&& !g_MirvDeathMsgGlobals.Lifetime.use
		&& !g_MirvDeathMsgGlobals.LifetimeMod.use
		&& !g_MirvDeathMsgGlobals.Settings.Debug) {
		return g_Original_handlePlayerDeath(hudDeathNotice, gameEvent);
	}

	if (!AFXADDR_GET(cs2_deathmsg_lifetime_offset) || !AFXADDR_GET(cs2_deathmsg_lifetimemod_offset)) {
		advancedfx::Warning("AFXERROR: deathmsg offsets not installed.\n");
		return g_Original_handlePlayerDeath(hudDeathNotice, gameEvent);
	}

	auto lifetimeOffset = (uint8_t)AFXADDR_GET(cs2_deathmsg_lifetime_offset);
	auto lifetimeModOffset = (uint8_t)AFXADDR_GET(cs2_deathmsg_lifetimemod_offset);

	float orgDeathNoticeLifetime, orgDeathNoticeLocalPlayerLifetimeMod;

	const DeathMsgKeySymbols& keys = GetDeathMsgKeySymbols();
	MyDeathMsgGameEventWrapper myWrapper(gameEvent);

	auto pDeathNoticeLifetime = (float*)(hudDeathNotice + lifetimeOffset);
	auto pDeathNoticeLocalPlayerLifetimeMod = (float*)(hudDeathNotice + lifetimeModOffset);

	auto uidAttacker = (int)(int16_t)gameEvent->GetInt(keys.attacker);
	auto uidVictim = (int)(int16_t)gameEvent->GetInt(keys.userid);
	auto uidAssister = (int)(int16_t)gameEvent->GetInt(keys.assister);

	myWrapper.attacker.newId.value.Id.userId = uidAttacker;
	myWrapper.victim.newId.value.Id.userId = uidVictim;
	myWrapper.assister.newId.value.Id.userId = uidAssister;

	auto attackerController = gameEvent->GetPlayerController(keys.attacker);
	auto victimController = gameEvent->GetPlayerController(keys.userid);
	auto assisterController = gameEvent->GetPlayerController(keys.assister);

	if (g_MirvDeathMsgGlobals.Settings.Debug)
	{

		std::vector<std::vector<std::string>> rows = {
			{
				"weapon",
				"attackerName",
				"attackerUserId",
				"victimName",
				"victimUserId",
				"assisterName",
				"assisterUserId",
			},
			{
				gameEvent->GetString(keys.weapon),

				nullptr != attackerController ? (char*)((u_char*)attackerController + g_clientDllOffsets.CBasePlayerController.m_iszPlayerName) : "null",
				std::to_string(uidAttacker),

				nullptr != victimController ? (char*)((u_char*)victimController + g_clientDllOffsets.CBasePlayerController.m_iszPlayerName) : "null",
				std::to_string(uidVictim),

				nullptr != assisterController ? (char*)((u_char*)assisterController + g_clientDllOffsets.CBasePlayerController.m_iszPlayerName) : "null",
				std::to_string(uidAssister),
			}
		};

		advancedfx::Message(
			"player_death\n"
			"%s", afxUtils::createTable(rows, " | ", "-").c_str()
		);

	}

	for(std::list<DeathMsgFilterEntry>::iterator it = g_MirvDeathMsgGlobals.Filter.begin(); it != g_MirvDeathMsgGlobals.Filter.end(); it++)
	{
		DeathMsgFilterEntry & e = *it;

		bool attackerBlocked;
		switch(e.attacker.mode)
		{
		case DMBM_ANY:
			attackerBlocked = true;
			break;
		case DMBM_EXCEPT:
			attackerBlocked = !e.attacker.id.EqualsUserId(uidAttacker);
			break;
		case DMBM_EQUAL:
		default:
			attackerBlocked = e.attacker.id.EqualsUserId(uidAttacker);
			break;
		}

		bool victimBlocked;
		switch(e.victim.mode)
		{
		case DMBM_ANY:
			victimBlocked = true;
			break;
		case DMBM_EXCEPT:
			victimBlocked = !e.victim.id.EqualsUserId(uidVictim);
			break;
		case DMBM_EQUAL:
		default:
			victimBlocked = e.victim.id.EqualsUserId(uidVictim);
			break;
		}

		bool assisterBlocked;
		switch(e.assister.mode)
		{
		case DMBM_ANY:
			assisterBlocked = true;
			break;
		case DMBM_EXCEPT:
			assisterBlocked = !e.assister.id.EqualsUserId(uidAssister);
			break;
		case DMBM_EQUAL:
		default:
			assisterBlocked = e.assister.id.EqualsUserId(uidAssister);
			break;
		}

		bool matched = attackerBlocked && victimBlocked && assisterBlocked;

		if(matched)
		{
			myWrapper.ApplyDeathMsgFilterEntry(e);

			uidAttacker = myWrapper.GetInt(keys.attacker);
			uidVictim = myWrapper.GetInt(keys.userid);
			uidAssister = myWrapper.GetInt(keys.assister);

			if (e.lastRule) break;
		}
	}

	if (myWrapper.block.use && myWrapper.block.value) {
		return;
	}

	if (g_MirvDeathMsgGlobals.useHighlightId)
	{
		myWrapper.attacker.isLocal.use = true;
		myWrapper.attacker.isLocal.value = g_MirvDeathMsgGlobals.highlightId.EqualsUserId(uidAttacker);

		myWrapper.victim.isLocal.use = true;
		myWrapper.victim.isLocal.value = g_MirvDeathMsgGlobals.highlightId.EqualsUserId(uidVictim);

		myWrapper.assister.isLocal.use = true;
		myWrapper.assister.isLocal.value = g_MirvDeathMsgGlobals.highlightId.EqualsUserId(uidAssister);
	}

	if (myWrapper.attacker.name.use && nullptr != attackerController) {
		((SOURCESDK::CS2::CUtlString *)((u_char*)attackerController + g_clientDllOffsets.CCSPlayerController.m_sSanitizedPlayerName))->Set(myWrapper.attacker.name.value);
	}

	if (myWrapper.victim.name.use && nullptr != victimController) {
		((SOURCESDK::CS2::CUtlString *)((u_char*)victimController + g_clientDllOffsets.CCSPlayerController.m_sSanitizedPlayerName))->Set(myWrapper.victim.name.value);
	}

	if (myWrapper.assister.name.use && nullptr != assisterController) {
		((SOURCESDK::CS2::CUtlString *)((u_char*)assisterController + g_clientDllOffsets.CCSPlayerController.m_sSanitizedPlayerName))->Set(myWrapper.assister.name.value);
	}

	if (g_MirvDeathMsgGlobals.Lifetime.use)
	{
		myWrapper.lifetime.use = true;
		myWrapper.lifetime.value = g_MirvDeathMsgGlobals.Lifetime.value;
	}

	if (g_MirvDeathMsgGlobals.LifetimeMod.use)
	{
		myWrapper.lifetimeMod.use = true;
		myWrapper.lifetimeMod.value = g_MirvDeathMsgGlobals.LifetimeMod.value;
	}

	if (myWrapper.lifetime.use)
	{
		orgDeathNoticeLifetime = *pDeathNoticeLifetime;
		*pDeathNoticeLifetime = myWrapper.lifetime.value;
	}

	if (myWrapper.lifetimeMod.use)
	{
		orgDeathNoticeLocalPlayerLifetimeMod = *pDeathNoticeLocalPlayerLifetimeMod;
		*pDeathNoticeLocalPlayerLifetimeMod = myWrapper.lifetimeMod.value;
	}

	g_MirvDeathMsgGlobals.activeWrapper = &myWrapper;

    g_Original_handlePlayerDeath(hudDeathNotice, &myWrapper);

	if (myWrapper.lifetimeMod.use) {
		*pDeathNoticeLocalPlayerLifetimeMod = orgDeathNoticeLocalPlayerLifetimeMod;
	}
	if (myWrapper.lifetime.use) {
		*pDeathNoticeLifetime = orgDeathNoticeLifetime;
	}

	g_MirvDeathMsgGlobals.activeWrapper = nullptr;
};


typedef int (__fastcall * Panorama_CLayoutFile_LoadFromFile_t)(void * This, const char * pFilePath, unsigned char _unk02);
typedef unsigned char (__fastcall * Panorama_CStyleProperty_Parse_t)(void * This, void* _unk01, const char * pValueStr);
typedef void (__fastcall * Panorama_CStyleProperty_Clone_t)(void * This, void * pTarget);

bool g_b_In_Panorama_CLayoutFile_LoadFromFile = false;
bool g_b_In_Panorama_CLayoutFile_LoadFromFile_HudReticle = false;

Panorama_CLayoutFile_LoadFromFile_t g_Org_Panorama_CLayoutFile_LoadFromFile = nullptr;
Panorama_CStyleProperty_Parse_t g_Org_Panorama_CStylePropertyForegroundColor_Parse = nullptr;
Panorama_CStyleProperty_Parse_t g_Org_Panorama_CStylePropertyBackgroundColor_Parse = nullptr;
Panorama_CStyleProperty_Parse_t g_Org_Panorama_CStylePropertyBorder_Parse = nullptr;

Panorama_CStyleProperty_Parse_t g_Org_Panorama_CStylePropertyWashColor_Parse = nullptr;
Panorama_CStyleProperty_Clone_t g_Org_Panorama_CStylePropertyWashColor_Clone = nullptr;

std::set<u_char*> g_pHudReticle_WashColor_T;
std::set<u_char*> g_pHudReticle_WashColor_CT;

void SetHudReticleWashColorT(uint32_t value) {
	for(auto it= g_pHudReticle_WashColor_T.begin(); it != g_pHudReticle_WashColor_T.end(); it++) {
		*(uint32_t*)(*it + 0x10) = value;
	}
}

void SetHudReticleWashColorCT(uint32_t value) {
	for(auto it= g_pHudReticle_WashColor_CT.begin(); it != g_pHudReticle_WashColor_CT.end(); it++) {
		*(uint32_t*)(*it + 0x10) = value;
	}
}

int __fastcall My_Panorama_CLayoutFile_LoadFromFile(void * This, const char * pFilePath, unsigned char _unk02) {
	if(0 == strcmp("panorama\\layout\\hud\\huddeathnotice.xml",pFilePath)) {		
		g_b_In_Panorama_CLayoutFile_LoadFromFile = true;
		int result = g_Org_Panorama_CLayoutFile_LoadFromFile(This,pFilePath,_unk02);
		g_b_In_Panorama_CLayoutFile_LoadFromFile = false;
		return result;
	}

	if(0 == strcmp("panorama\\layout\\hud\\hudreticle.xml",pFilePath)) {
		g_pHudReticle_WashColor_T.clear();
		g_pHudReticle_WashColor_CT.clear();
		g_b_In_Panorama_CLayoutFile_LoadFromFile_HudReticle = true;
		int result = g_Org_Panorama_CLayoutFile_LoadFromFile(This,pFilePath,_unk02);
		g_b_In_Panorama_CLayoutFile_LoadFromFile_HudReticle = false;
		return result;
	}

	return g_Org_Panorama_CLayoutFile_LoadFromFile(This,pFilePath,_unk02);
}

unsigned char __fastcall My_Panorama_CStylePropertyForegroundColor_Parse(void * This, void* _unk01, const char * pValueStr) {
	unsigned char result = g_Org_Panorama_CStylePropertyForegroundColor_Parse(This,_unk01,pValueStr);
	if(g_b_In_Panorama_CLayoutFile_LoadFromFile) {
		if(0 == strcmp(pValueStr,"#6f9ce6")) {
			g_myPanoramaWrapper.CTcolor.pointer = (u_char*)This;
		}
		else if(0 == strcmp(pValueStr,"#eabe54")) {
			g_myPanoramaWrapper.Tcolor.pointer = (u_char*)This;
		}		
	}
	return result;
}

unsigned char __fastcall My_Panorama_CStylePropertyBackgroundColor_Parse(void * This, void* _unk01, const char * pValueStr) {
	unsigned char result = g_Org_Panorama_CStylePropertyBackgroundColor_Parse(This,_unk01,pValueStr);
	if(g_b_In_Panorama_CLayoutFile_LoadFromFile) {
		if(0 == strcmp(pValueStr,"#000000a0")) {
			g_myPanoramaWrapper.BackgroundColor.pointer = (u_char*)This;
		}
		else if(0 == strcmp(pValueStr,"#000000e7")) {
			g_myPanoramaWrapper.LocalBackgroundColor.pointer = (u_char*)This;
		}		
	}
	return result;
}

unsigned char __fastcall My_Panorama_CStylePropertyBorder_Parse(void * This, void* _unk01, const char * pValueStr) {
	unsigned char result = g_Org_Panorama_CStylePropertyBorder_Parse(This,_unk01,pValueStr);
	if(g_b_In_Panorama_CLayoutFile_LoadFromFile) {
		if(0 == strcmp(pValueStr,"2px solid #e10000")) {
			g_myPanoramaWrapper.BorderColor.pointer = (u_char*)This;
		}
	}
	return result;
}


unsigned char __fastcall My_Panorama_CStylePropertyWashColor_Parse(void * This, void* _unk01, const char * pValueStr) {
	unsigned char result = g_Org_Panorama_CStylePropertyWashColor_Parse(This,_unk01,pValueStr);
	if(g_b_In_Panorama_CLayoutFile_LoadFromFile_HudReticle) {
		if(0 == strcmp(pValueStr,"rgb(150, 200, 250)")) {
			g_pHudReticle_WashColor_CT.emplace((u_char*)This);
		}
		else if(0 == strcmp(pValueStr,"#eabe54")) {
			g_pHudReticle_WashColor_T.emplace((u_char*)This);
		}		
	}
	return result;
}

void __fastcall My_Panorama_CStylePropertyWashColor_Clone(void * This, void * pTarget) {
	g_Org_Panorama_CStylePropertyWashColor_Clone(This, pTarget);
	if(g_b_In_Panorama_CLayoutFile_LoadFromFile_HudReticle) {
		auto itCT = g_pHudReticle_WashColor_CT.find((u_char*)This);
		if(itCT != g_pHudReticle_WashColor_CT.end()) {
			g_pHudReticle_WashColor_CT.emplace((u_char*)pTarget);
		}
		auto itT = g_pHudReticle_WashColor_T.find((u_char*)This);
		if(itT != g_pHudReticle_WashColor_T.end()) {
			g_pHudReticle_WashColor_T.emplace((u_char*)pTarget);
		}
	}
}

void getDeathMsgAddrs(HMODULE clientDll) {
	// can be found with strings like "attacker" and "userid", etc. it basically takes all info from player_death event, called by rbanch in a function that references "player_death", "realtime_passthrough"
	if (auto addr = getAddress(clientDll, "48 89 4C 24 ?? 55 53 41 54 41 57 48 8D AC 24 ?? ?? ?? ?? 48 81 EC ?? ?? ?? ?? 48 8B 02")) {
		g_Original_handlePlayerDeath = (g_Original_handlePlayerDeath_t)(addr);
	} else ErrorBox(MkErrStr(__FILE__, __LINE__));

	// called in multiple places with strings like "userid", "attacker", etc. as first argument, length as second argument and length XOR 0x31415926
	// e.g. in function above too
	if (auto addr = getAddress(clientDll, "48 83 EC 28 45 8B D0 4C 8B C9 48 83 FA 04 0F 82 ?? ?? ?? ?? 0F B6 09 48 89 5C 24 20 8D 41 BF 3C 19 77 03 80 C1 20")) {
		g_Original_hashString = (g_Original_hashString_t)(addr);
	} else ErrorBox(MkErrStr(__FILE__, __LINE__));

	// snippet from function handlePlayerDeath above	
	//   if (*(char *)(lVar17 + 0xb8) == '\0') {
	//     uVar18 = FUN_1808a1a00();
	//
	//     iVar10 = FUN_1808af610(uVar18); // the one we need called here, it returns local steamid, function has 2 xrefs
	//									   // later there is check if attackersteamid is equal to local one
	//
	//     if (((iVar10 != 0) && (plVar14 != (longlong *)0x0)) &&
	//        (piVar13 = (int *)FUN_18056a170(plVar14,&uStackX_20), *piVar13 == iVar10)) {
	//       bVar4 = true;
	//     }
	//   }
	size_t g_Original_getLocalSteamId_addr = getAddress(clientDll,"40 53 48 83 EC ?? 8B 51 ?? 48 8B D9 83 FA FF 0F 84 ?? ?? ?? ?? 4C 8B 0D ?? ?? ?? ??");
	if (0 == g_Original_getLocalSteamId_addr) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));	
	};

	g_Original_getLocalSteamId = (g_Original_getLocalSteamId_t)(g_Original_getLocalSteamId_addr);
};

bool getPanoramaAddrsFromClient(HMODULE clientDll) {
	// credit https://github.com/danielkrupinski/Osiris
	
/* In the middle of big function with MULTIPLE (3+) references to "Attempted to cast panel '%s' to type '%s'" and multiple to "file://{images}/%s.png":
        }
LAB_1809a7daf:
        if (DAT_181fc46d8 != (longlong *)0x0) {
          local_230 = FUN_1809bf960; <-- next 2 sigs in this one!!!
          local_238 = lVar12;
          (**(code **)(*DAT_181fc46d8 + 0x120))(DAT_181fc46d8,DAT_181c51f4c,plVar11,&local_238);
        }
      }
LAB_1809a7de1
*/
/*
                             LAB_1809bf9e6                                   XREF[1]:     1809bf9d9(j)  
       1809bf9e6 48 8b 4f 08     MOV        RCX,qword ptr [RDI + 0x8]
       1809bf9ea 4c 8d 05        LEA        R8,[DAT_1814ed000]
                 0f d6 b2 00
       1809bf9f1 0f b7 12        MOVZX      EDX=>DAT_181e808b8,word ptr [RDX]
       1809bf9f4 48 8b 01        MOV        RAX,qword ptr [RCX]
       1809bf9f7 ff 90 d0        CALL       qword ptr [RAX + 0x8d0]
                 08 00 00
       1809bf9fd 48 8b f0        MOV        RSI,RAX
       1809bfa00 48 85 c0        TEST       RAX,RAX
*/
	if (auto addr = getAddress(clientDll,"48 8b 4f 08 4c 8d 05 ?? ?? ?? ?? 0f b7 12 48 8b 01 ff 90 ?? ?? ?? ?? 48 8b f0 48 85 c0"); addr != 0) {
		CS2::PanoramaUIPanel::getAttributeString = *(int32_t*)((unsigned char*)addr + 19);
	} else {
		ErrorBox(MkErrStr(__FILE__, __LINE__));
		return false;
	}

/*
                             LAB_1809bfa6a                                   XREF[1]:     1809bfa5d(j)  
       1809bfa6a 48 8b 4f 08     MOV        RCX,qword ptr [RDI + 0x8]
       1809bfa6e 4c 8d 05        LEA        R8,[DAT_1814ed000]
                 8b d5 b2 00
       1809bfa75 0f b7 13        MOVZX      EDX,word ptr [RBX]=>DAT_181e808b8
       1809bfa78 48 8b 01        MOV        RAX,qword ptr [RCX]
       1809bfa7b ff 90 00        CALL       qword ptr [RAX + 0x900]
                 09 00 00
       1809bfa81 b0 01           MOV        AL,0x1
       1809bfa83 e9 1a ff        JMP        LAB_1809bf9a2
                 ff ff
*/
	if (auto addr = getAddress(clientDll,"48 8b 4f 08 4c 8d 05 ?? ?? ?? ?? 0f b7 13 48 8b 01 ff 90 ?? ?? ?? ?? b0 01 e9 ?? ?? ?? ??"); addr != 0) {
		CS2::PanoramaUIPanel::setAttributeString = *(int32_t*)((unsigned char*)addr + 19);
	} else {
		ErrorBox(MkErrStr(__FILE__, __LINE__));
		return false;
	}

	// "Can\'t call Panorama Symbol constructor outside panorama.dll until UIEngine is i nitialized! Symbol: %s"
	if (auto addr = getAddress(clientDll,"48 8B 01 4C 8B C3 BA ?? ?? ?? ?? FF 90 ?? ?? ?? ?? 48 8B 5C 24 ?? 66 89 07"); addr != 0) {
		CS2::PanoramaUIEngine::makeSymbol = *(int32_t*)((unsigned char*)addr + 13);
	} else {
		ErrorBox(MkErrStr(__FILE__, __LINE__));
		return false;
	}

	// function has "file://{resources}/layout/hud/hud.xml" string and also references CCSGO_Hud vftable
	// hudpanel is DAT that param_1 assigned to     
	size_t g_HudPanel_addr = getAddress(clientDll, "48 89 86 ?? ?? ?? ?? 48 89 35 ?? ?? ?? ??");
	if (g_HudPanel_addr == 0) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));
		return false;
	} else {
		g_HudPanel_addr += 10;
	};

	// function has CreatePanelWithCurrentContext string
	// engine is DAT that param_1 assigned to
	size_t g_CUIEngine_addr = getAddress(clientDll, "48 89 78 ?? 48 89 0D ?? ?? ?? ??");
	if (g_CUIEngine_addr == 0) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));	
		return false;
	} else {
		g_CUIEngine_addr += 7;
	};

	uint32_t g_HudPanel_offset;
	std::memcpy(&g_HudPanel_offset, (void*)(g_HudPanel_addr), sizeof(g_HudPanel_offset));
	g_myPanoramaWrapper.pHudPanel = (u_char**)(g_HudPanel_addr + g_HudPanel_offset + 4);

	// Main-menu root panel global (CPanel2D**). Unlike the HUD panel this stays
	// valid on the home screen, so the top-navbar "Demos" button can attach there
	// (the HUD lives in a separate Panorama window with no main-menu navbar).
	// Osiris MainMenuPanelPointer (Windows): "EC ? 48 8B 05 ? ? ? ? 48 8D 15 ? ? ? ? 48", +5 then rip-relative.
	// Non-fatal: if this build's pattern differs we just lose the navbar button
	// (bridge falls back to the HUD panel + the mirv_filmmaker ui console command)
	// rather than breaking the rest of the Panorama integration.
	if (size_t g_MainMenuPanel_addr = getAddress(clientDll, "EC ?? 48 8B 05 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? 48"); g_MainMenuPanel_addr != 0) {
		g_MainMenuPanel_addr += 5;
		uint32_t g_MainMenuPanel_offset;
		std::memcpy(&g_MainMenuPanel_offset, (void*)(g_MainMenuPanel_addr), sizeof(g_MainMenuPanel_offset));
		g_myPanoramaWrapper.pMainMenuPanel = (u_char**)(g_MainMenuPanel_addr + g_MainMenuPanel_offset + 4);
	} else {
		advancedfx::Warning("AfxHookSource2: filmmaker main-menu panel pattern not found; navbar button disabled (use 'mirv_filmmaker ui').\n");
	}

	uint32_t g_CUIEngine_offset;
	std::memcpy(&g_CUIEngine_offset, (void*)(g_CUIEngine_addr), sizeof(g_CUIEngine_offset));
	g_myPanoramaWrapper.pUIEngine = (u_char**)(g_CUIEngine_addr + g_CUIEngine_offset + 4);

	return true;
};

// CUIEngine::RunScript(uiEngine, contextPanel, source, originFile, line).
// Resolved directly from its prologue in panorama.dll.
typedef void(__fastcall* Panorama_RunScript_t)(void* uiEngine, void* contextPanel, const char* source, const char* originFile, uint64_t line);
Panorama_RunScript_t g_Panorama_RunScript = nullptr;

void* AfxHookSource2_GetPanoramaRunScript() {
	return (void*)g_Panorama_RunScript;
}

unsigned char* AfxHookSource2_GetPanoramaHudPanel() {
	auto p = g_myPanoramaWrapper.pHudPanel;
	if (!p) return nullptr;
	// The SLOT is non-null long before the panel is: *p is null until the HUD exists, and null
	// again once it is torn down (leaving a demo, a map change, shutdown). This used to chain
	// both dereferences behind the single check above, so every one of those transitions was an
	// access violation inside this function -- reached constantly, because the demo-bar patching
	// and the timeline HUD ask for this panel every frame.
	//
	// AfxHookSource2_GetPanoramaMainMenuPanel below always had this guard; the HUD twin did not.
	auto clientPanel = ((unsigned char**)p)[0]; // *p -> CPanel2D*
	if (!clientPanel) return nullptr;
	return ((unsigned char**)clientPanel)[1]; // CPanel2D->uiPanel at +0x8 -> CUIPanel*
}

unsigned char* AfxHookSource2_GetPanoramaMainMenuPanel() {
	auto p = g_myPanoramaWrapper.pMainMenuPanel;
	if (!p) return nullptr;
	auto clientPanel = ((unsigned char**)p)[0]; // *p -> CPanel2D* (null until the menu exists)
	if (!clientPanel) return nullptr;
	return ((unsigned char**)clientPanel)[1]; // CPanel2D->uiPanel at +0x8 -> CUIPanel*
}

bool getPanoramaAddrs(HMODULE panoramaDll) {

	// Refernces "CLayoutFile::LoadFromFile" string.
	g_Org_Panorama_CLayoutFile_LoadFromFile = (Panorama_CLayoutFile_LoadFromFile_t)getAddress(panoramaDll,"48 89 5C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 8B EC 48 83 EC 60 48 8D 05 ?? ?? ?? ?? 48 C7 45 D0 ?? ?? 00 00 48"); // 48 C7 45 D0 xx xx = source line number
	if(nullptr == g_Org_Panorama_CLayoutFile_LoadFromFile) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));	
		return false;
	}

	{
		void **vtable = (void**)Afx::BinUtils::FindClassVtable(panoramaDll,".?AVCStylePropertyForegroundColor@panorama@@",0,0);
		if(nullptr == vtable) {
			ErrorBox(MkErrStr(__FILE__, __LINE__));	
			return false;
		}
		g_Org_Panorama_CStylePropertyForegroundColor_Parse = (Panorama_CStyleProperty_Parse_t)vtable[6];
	}

	{
		void **vtable = (void**)Afx::BinUtils::FindClassVtable(panoramaDll,".?AVCStylePropertyBackgroundColor@panorama@@",0,0);
		if(nullptr == vtable) {
			ErrorBox(MkErrStr(__FILE__, __LINE__));	
			return false;
		}
		g_Org_Panorama_CStylePropertyBackgroundColor_Parse = (Panorama_CStyleProperty_Parse_t)vtable[6];
	}

	{
		void **vtable = (void**)Afx::BinUtils::FindClassVtable(panoramaDll,".?AVCStylePropertyBorder@panorama@@",0,0);
		if(nullptr == vtable) {
			ErrorBox(MkErrStr(__FILE__, __LINE__));	
			return false;
		}
		g_Org_Panorama_CStylePropertyBorder_Parse = (Panorama_CStyleProperty_Parse_t)vtable[6];
	}

	{
		void **vtable = (void**)Afx::BinUtils::FindClassVtable(panoramaDll,".?AVCStylePropertyWashColor@panorama@@",0,0);
		if(nullptr == vtable) {
			ErrorBox(MkErrStr(__FILE__, __LINE__));	
			return false;
		}
		g_Org_Panorama_CStylePropertyWashColor_Clone = (Panorama_CStyleProperty_Clone_t)vtable[1];
		g_Org_Panorama_CStylePropertyWashColor_Parse = (Panorama_CStyleProperty_Parse_t)vtable[6];
	}		

	{
		g_CStylePropertyOpacity_vtable = (void**)Afx::BinUtils::FindClassVtable(panoramaDll,".?AVCStylePropertyOpacity@panorama@@",0,0);
		if(nullptr == g_CStylePropertyOpacity_vtable) {
			ErrorBox(MkErrStr(__FILE__, __LINE__));	
			return false;
		}
	}		

	{
		// Resolve style properties through Panorama's own lookup function. This avoids depending
		// on the private map layout for normal operation while retaining the map below for
		// diagnostics and as a fallback.
		//
		// fn references string "panorama::CStyleSymbol::CStyleSymbol" 4 times
		auto addr = getAddress(panoramaDll, "40 55 56 57 41 54 48 8D 6C 24 ?? 48 81 EC ?? ?? ?? ?? 44 8B 05 ?? ?? ?? ?? 48 8B F9 65 48 8B 04 25 58 00 00 00 45 33 E4 C6 01 FF 48 8B F2");
		if (addr) {
			g_PanoramaStylePropertySymbols.resolve = (StylePropertySymbolMap::Resolve_t)addr;
		}
	}

	{
		// (in the function g_PanoramaStylePropertySymbols.resolve points at)
		// before it jumps to the error branch for "Need to increase size of static
		// g_StylePropertyRegistrations (MAX_PANORAMA_STYLE_SYMBOLS) before registering more
		// styles, failed on %s"
		auto addr = getAddress(panoramaDll, "0f 10 45 f7 48 8d 0d ?? ?? ?? ?? 41 f7 c0 ff ff ff 7f");
		if (0 == addr) {
			if (!g_PanoramaStylePropertySymbols.resolve) {
				ErrorBox(MkErrStr(__FILE__, __LINE__));
				return false;
			}
			advancedfx::Warning("AFXWARNING: Panorama style-symbol map is unavailable; style lookup will use the resolver.\n");
		}
		else {
			auto out = addr + 11 + *(int32_t*)(addr + 7);
			g_PanoramaStylePropertySymbols.symbols = (SOURCESDK::CS2::CUtlMap<SOURCESDK::CS2::CUtlString, uint8_t>*)(out);
		}
	}

	{
		// Can be found in constructor for any CStyleProperty
		// e.g. see 44th fn in vtable for CPanelStyle
		auto addr = getAddress(panoramaDll, "E8 ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 48 89 45 ?? EB");
		if (addr) {
			g_CPanelStyleSetStyleProperty = (g_CPanelStyleSetStyleProperty_t)(addr + 5 + *(int32_t*)(addr + 1));
		} else
			ErrorBox(MkErrStr(__FILE__, __LINE__));
	}

	{
		// CUIEngine::RunScript (compile+run) prologue. The match address IS the function.
		//
		// Re-derived for CS2 build 2000897 (2026-08-27); previously re-derived for 14172. How to
		// find it again if it breaks: panorama.dll contains the profiling scope string
		// "CUIEngine::RunScript (compile+run)"; the only function that RIP-relative references
		// it is this one (cross-check the containing function via the .pdata RUNTIME_FUNCTION
		// table). Note there is a SECOND, similar "(pre-compiled)" overload -- do not grab that
		// one; it takes different arguments.
		//
		// What changed in 2000897: register allocation, not structure. The prologue now spills
		// r9/r8/rdx and PUSHES rbx, where it used to spill rbx/r9/r8 and push r13:
		//   was  48 89 5C 24 ?? (rbx) 4C 89 4C 24 ?? (r9) 4C 89 44 24 ?? (r8)
		//        push rbp,rsi,rdi,r12,r13,r14,r15   -> 55 56 57 41 54 41 55 41 56 41 57
		//   now  4C 89 4C 24 ?? (r9)  4C 89 44 24 ?? (r8) 48 89 54 24 ?? (rdx)
		//        push rbp,rbx,rsi,rdi,r12,r14,r15   -> 55 53 56 57 41 54 41 56 41 57
		//
		// Verified on 2000897: the new pattern is UNIQUE in panorama.dll and lands on the
		// function start (rva 0xb6b50), with 0 hits in client.dll and engine2.dll. Note the OLD
		// pattern still matched CLIENT.dll by coincidence (rva 0x1280970), which is how
		// verify-cs2-signatures.py reported this break as a green OK -- see the module-inference
		// fix that went in alongside this.
		g_Panorama_RunScript = (Panorama_RunScript_t)getAddress(panoramaDll,
			"4C 89 4C 24 ?? 4C 89 44 24 ?? 48 89 54 24 ?? 55 53 56 57 41 54 41 56 41 57 48 8D 6C 24 ?? 48 81 EC ?? ?? ?? ??");
		if (nullptr == g_Panorama_RunScript)
			ErrorBox(MkErrStr(__FILE__, __LINE__));
	}

	return true;
};

void HookPanorama(HMODULE panoramaDll)
{
	if (g_myPanoramaWrapper.hooked) return;

	if (!getPanoramaAddrs(panoramaDll)) return;

	DetourTransactionBegin();
	DetourUpdateThread(GetCurrentThread());

	DetourAttach(&(PVOID&)g_Org_Panorama_CLayoutFile_LoadFromFile, My_Panorama_CLayoutFile_LoadFromFile);
	DetourAttach(&(PVOID&)g_Org_Panorama_CStylePropertyForegroundColor_Parse, My_Panorama_CStylePropertyForegroundColor_Parse);
	DetourAttach(&(PVOID&)g_Org_Panorama_CStylePropertyBackgroundColor_Parse, My_Panorama_CStylePropertyBackgroundColor_Parse);
	DetourAttach(&(PVOID&)g_Org_Panorama_CStylePropertyBorder_Parse, My_Panorama_CStylePropertyBorder_Parse);
	DetourAttach(&(PVOID&)g_Org_Panorama_CStylePropertyWashColor_Clone, My_Panorama_CStylePropertyWashColor_Clone);
	DetourAttach(&(PVOID&)g_Org_Panorama_CStylePropertyWashColor_Parse, My_Panorama_CStylePropertyWashColor_Parse);

	if(NO_ERROR != DetourTransactionCommit()) {
		ErrorBox("Failed to detour panorama functions.");
		return;
	}

	g_myPanoramaWrapper.hooked = true;
};

void HookDeathMsg(HMODULE clientDll) {
	if (g_MirvDeathMsgGlobals.hooked) return;

    getDeathMsgAddrs(clientDll);
	if (!getPanoramaAddrsFromClient(clientDll)) return;

	DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());

    DetourAttach(&(PVOID&)g_Original_handlePlayerDeath, handleDeathnotice);
    DetourAttach(&(PVOID&)g_Original_getLocalSteamId, getLocalSteamId);

	if(NO_ERROR != DetourTransactionCommit()) {
		ErrorBox("Failed to detour DeathMsg functions.");
		return;
	}

	g_MirvDeathMsgGlobals.hooked = true;
};

void deathMsgId_PrintHelp_Console(const char * cmd)
{
	advancedfx::Message(
		"%s accepts the following as <id...>:\n"
		"<iNumber> - UserID. Example: 9\n"
		"x<iNumber> - XUID. Example: x76561198106931330\n"
		"k<iNumber> - Spectator key number.\n"
		"trace - UserID from a screen trace (e.g. current POV).\n"
		"xTrace - XUID from a screen trace (e.g. current POV).\n"
		"We recommend getting the numbers from the output of \"mirv_deathmsg help players\".\n"
		, cmd
	);
};

void deathMsgPlayers_PrintHelp_Console()
{
	std::vector<std::vector<std::string>> rows = {
		{"name", "userid", "xuid", "speckey"}, {}
	};

	CEntityInstance* ents[64];
	int indices[64];
	const int count = CollectSortedControllers(ents, indices, 64);
	int slotCT = 0;
	int slotT = 0;

	for (int k = 0; k < count; ++k) {
		CEntityInstance* ent = ents[k];
		const int i = indices[k];

		auto teamNumber = *(int*)((u_char*)(ent) + g_clientDllOffsets.C_BaseEntity.m_iTeamNum);
		if (0 == teamNumber || 1 == teamNumber) continue;

		int slot = 0;
		if (3 == teamNumber) {
			slot = 1 + slotCT;
			++slotCT;
		} else if (2 == teamNumber) {
			slot = 6 + slotT;
			++slotT;
		}
		slot = slot % 10;

		auto xuid = *(uint64_t*)((u_char*)(ent) + g_clientDllOffsets.CBasePlayerController.m_steamID);
		auto name = (char*)((u_char*)(ent) + g_clientDllOffsets.CBasePlayerController.m_iszPlayerName);
		if (0 == xuid) advancedfx::Warning("Error: could not find xuid for entity %i\n", i);
		if (nullptr == name || 0 == strlen(name)) advancedfx::Warning("Error: could not find name for entity %i\n", i);

		rows.push_back({
			name ? name : "",
			std::to_string(i - 1), // apparently in CS2 userid is playercontroller entityindex - 1
			std::string("x").append(std::to_string(xuid)),
			std::string("k").append(std::to_string(slot))
		});
	}

	if (rows.size() == 2) return;

	advancedfx::Message(
		"%s", afxUtils::createTable(rows, " | ", "-").c_str()
	);
};

struct CS2_MirvDeathMsg : MirvDeathMsg {
	bool colors (IWrpCommandArgs * args) 
	{
		int argc = args->ArgC();
		const char * arg0 = args->ArgV(0);

		std::string colors = "";

		for (int i = 0; i < afxBasicColors.size(); i++)
		{
			auto color = afxBasicColors[i];
			colors.append(color.name);
			if (i < afxBasicColors.size() - 1) colors.append(", ");
		}

		const char* options = 
			"Where <option> is one of:\n"
			"default - use default game color\n"
			"<0-255> <0-255> <0-255> <0-255> - color in RGBA format e.g. 255 0 0 255\n"
			"<color> - one of the default colors e.g. red\n";

		if (3 > argc)
		{
			advancedfx::Message(
				"%s colors ct <option> - Control CT color.\n"
				"%s colors t <option> - Control T color.\n"
				"%s colors border <option> - Control border color of local player.\n"
				"%s colors background <option> - Control background color.\n"
				"%s colors backgroundLocal <option> - Control background color of local player.\n"
				"\n"
				"%s"
				"\n"
				"Available colors:\n"
				"%s\n"
				, arg0, arg0, arg0, arg0, arg0, options, colors.c_str()
			);
			return true;	
		}

		const char* arg2 = args->ArgV(2);
		
		if (0 == _stricmp("ct", arg2))
		{
			if (3 == argc)
			{
				advancedfx::Message(
					"%s colors %s <option> - Control CT color in death messages.\n"
					"Current value: %s\n"
					, arg0, arg2
					, g_myPanoramaWrapper.CTcolor.use ? g_myPanoramaWrapper.CTcolor.userValue.c_str() : "default"
				);
				return true;
			}

			if (4 == argc)
			{
				g_myPanoramaWrapper.CTcolor.setColor(args->ArgV(3));
				g_myPanoramaWrapper.applyColors();
				return true;
			}

			if (7 == argc)
			{
				advancedfx::CSubCommandArgs subArgs(args, 3);
				g_myPanoramaWrapper.CTcolor.setColor(&subArgs);
				g_myPanoramaWrapper.applyColors();
				return true;
			}
		}

		if (0 == _stricmp("t", arg2))
		{
			if (3 == argc)
			{
				advancedfx::Message(
					"%s colors %s <option> - Control T color in death messages.\n"
					"Current value: %s\n"
					, arg0, arg2
					, g_myPanoramaWrapper.Tcolor.use ? g_myPanoramaWrapper.Tcolor.userValue.c_str() : "default"
				);
				return true;
			}

			if (4 == argc)
			{
				g_myPanoramaWrapper.Tcolor.setColor(args->ArgV(3));
				g_myPanoramaWrapper.applyColors();
				return true;
			}

			if (7 == argc)
			{
				advancedfx::CSubCommandArgs subArgs(args, 3);
				g_myPanoramaWrapper.Tcolor.setColor(&subArgs);
				g_myPanoramaWrapper.applyColors();
				return true;
			}
		}

		if (0 == _stricmp("border", arg2))
		{
			if (3 == argc)
			{
				advancedfx::Message(
					"%s colors %s <option> - Control border color of local player in death messages.\n"
					"Current value: %s\n"
					, arg0, arg2
					, g_myPanoramaWrapper.BorderColor.use ? g_myPanoramaWrapper.BorderColor.userValue.c_str() : "default"
				);
				return true;
			}

			if (4 == argc)
			{
				g_myPanoramaWrapper.BorderColor.setColor(args->ArgV(3));
				g_myPanoramaWrapper.applyColors();
				return true;
			}

			if (7 == argc)
			{
				advancedfx::CSubCommandArgs subArgs(args, 3);
				g_myPanoramaWrapper.BorderColor.setColor(&subArgs);
				g_myPanoramaWrapper.applyColors();
				return true;
			}
		}

		if (0 == _stricmp("background", arg2))
		{
			if (3 == argc)
			{
				advancedfx::Message(
					"%s colors %s <option> - Control background color of death messages.\n"
					"Current value: %s\n"
					, arg0, arg2
					, g_myPanoramaWrapper.BackgroundColor.use ? g_myPanoramaWrapper.BackgroundColor.userValue.c_str() : "default"
				);

				return true;
			}

			if (4 == argc)
			{
				g_myPanoramaWrapper.BackgroundColor.setColor(args->ArgV(3));
				g_myPanoramaWrapper.applyColors();
				return true;
			}

			if (7 == argc)
			{
				advancedfx::CSubCommandArgs subArgs(args, 3);
				g_myPanoramaWrapper.BackgroundColor.setColor(&subArgs);
				g_myPanoramaWrapper.applyColors();
				return true;
			}
		}

		if (0 == _stricmp("backgroundLocal", arg2))
		{
			if (3 == argc)
			{
				advancedfx::Message(
					"%s colors %s <option> - Control background color of local player.\n"
					"Current value: %s\n"
					, arg0, arg2
					, g_myPanoramaWrapper.LocalBackgroundColor.use ? g_myPanoramaWrapper.LocalBackgroundColor.userValue.c_str() : "default"
				);

				return true;
			}

			if (4 == argc)
			{
				g_myPanoramaWrapper.LocalBackgroundColor.setColor(args->ArgV(3));
				g_myPanoramaWrapper.applyColors();
				return true;
			}

			if (7 == argc)
			{
				advancedfx::CSubCommandArgs subArgs(args, 3);
				g_myPanoramaWrapper.LocalBackgroundColor.setColor(&subArgs);
				g_myPanoramaWrapper.applyColors();
				return true;
			}
		}

		advancedfx::Message(
			"%s colors ct <option> - Control CT color.\n"
			"%s colors t <option> - Control T color.\n"
			"%s colors border <option> - Control border color of local player.\n"
			"%s colors background <option> - Control background color.\n"
			"%s colors backgroundLocal <option> - Control background color of local player.\n"
			"\n"
			"%s"
			"\n"
			"Available colors:\n"
			"%s\n"
			, arg0, arg0, arg0, arg0, arg0, options, colors.c_str()
		);
		return true;
	};
} g_MirvDeathMsg;

bool mirvDeathMsg_Console(advancedfx::ICommandArgs* args)
{
	const auto arg0 = args->ArgV(0);
	int argc = args->ArgC();

	if (2 <= argc)
	{
		const char * arg1 = args->ArgV(1);
		if (0 == _stricmp("clear", arg1))
		{
			auto result = g_myPanoramaWrapper.clearDeathnotices();
			return true;
		} else
		if (0 == _stricmp("filter", arg1))
		{
			return g_MirvDeathMsg.filter(args, g_MirvDeathMsgGlobals);
		} else
		if (0 == _stricmp("lifetime", arg1)) {
			return g_MirvDeathMsg.lifetime(args, g_MirvDeathMsgGlobals);
		} else
		if (0 == _stricmp("lifetimeMod", arg1)) {
			return g_MirvDeathMsg.lifetimeMod(args, g_MirvDeathMsgGlobals);
		} else
		if (0 == _stricmp("localPlayer", arg1)) {
			return g_MirvDeathMsg.localPlayer(args, g_MirvDeathMsgGlobals);
		} else
		if (0 == _stricmp("debug", arg1))
		{
			return g_MirvDeathMsg.debug(args, g_MirvDeathMsgGlobals);
		} else
		if (0 == _stricmp("colors", arg1)) {
			return g_MirvDeathMsg.colors(args);
		}
		if (0 == _stricmp("help", arg1))
		{
			if (3 <= argc)
			{
				const char * arg2 = args->ArgV(2);

				if (0 == _stricmp("id", arg2))
				{
					deathMsgId_PrintHelp_Console(arg0);
					return true;
				}

				if (0 == _stricmp("players", arg2))
				{
					deathMsgPlayers_PrintHelp_Console();
					return true;
				}

			}
			advancedfx::Message(
				"%s help id - Print help on <id...> usage.\n"
				"%s help players - Print available player ids.\n"
				, arg0, arg0, arg0
			);
			return true;
		}
	}

	advancedfx::Message(
		"%s clear - Clears all deathnotices.\n"
		"%s filter [...] - Filter death messages.\n"
		"%s lifetime [...] - Controls lifetime of death messages.\n"
		"%s lifetimeMod [...] - Controls lifetime modifier of death messages for the \"local\" player.\n"
		"%s localPlayer [...] - Controls what is considered \"local\" player (and thus highlighted in death notices).\n"
		"%s debug [...] - Enable / Disable debug spew upon death messages.\n"
		"%s colors [...] - Controls colors of death messages.\n"
		"%s help [...] - Print help.\n"
		, arg0
		, arg0
		, arg0
		, arg0
		, arg0
		, arg0
		, arg0
		, arg0
	);
	return true;
};

CON_COMMAND(mirv_deathmsg, "controls death notification options")
{
	mirvDeathMsg_Console(args);
};

enum panelMatchType {
	ID = 0,
	CLASS_NAME
};

void applyStyleProperty_Console(IWrpCommandArgs * args) {
	int argc = args->ArgC();
	const char * arg0 = args->ArgV(0);

	panelMatchType matchType = panelMatchType::ID;
	std::string panelId = "";
	// TODO: match by property type, when add new ones
	bool didMatchProperty = false;
	float opacity = 0;

	for (int i = 1; i < argc; ++i)
	{
		const char * argI = args->ArgV(i);
		if (StringIBeginsWith(argI, "panelId="))
		{
			panelId = argI + strlen("panelId=");
			matchType = panelMatchType::ID;
		}
		else if (StringIBeginsWith(argI, "panelClassName="))
		{
			panelId = argI + strlen("panelClassName=");
			matchType = panelMatchType::CLASS_NAME;
		}
		else if (StringIBeginsWith(argI, "opacity="))
		{
			opacity = float(atof(argI + strlen("opacity=")));
			didMatchProperty = true;
		}
	}

	if (panelId.empty()) {
		advancedfx::Warning("PanelId cannot be empty.\n");
		return;
	}

	if (!didMatchProperty) {
		advancedfx::Warning("Did not match any style property.\n");
		return;
	}

	auto hudSlot = g_myPanoramaWrapper.pHudPanel;
	auto hudRoot = hudSlot ? ((u_char**)hudSlot)[0] : nullptr;
	auto parentPanel = hudRoot ? ((u_char**)hudRoot)[1] : nullptr;
	if (!parentPanel) {
		advancedfx::Warning("Root panel is 0\n");
		return;
	}


	if (matchType == panelMatchType::ID) {
		u_char* targetPanel = g_myPanoramaWrapper.findChildInLayoutFile(parentPanel, panelId.c_str());

		if (0 == targetPanel) {
			advancedfx::Warning("Could not find panel %s\n", panelId.c_str());
			return;
		}

		auto res = ((CUIPanel*)targetPanel)->setOpacity(std::clamp(opacity, 0.0f, 1.0f));
		if (!res) {
			advancedfx::Warning("Could not set opacity property for %s\n", panelId.c_str());
		}
	} else if (matchType == panelMatchType::CLASS_NAME) {
		auto foundPanels = g_myPanoramaWrapper.findChildrenInLayoutFileByClassName(parentPanel, panelId.c_str());
		if (foundPanels.empty()) {
			advancedfx::Warning("Could not find panels with className %s\n", panelId.c_str());
		} else {
			for (auto panel : foundPanels) {
				((CUIPanel*)panel)->setOpacity(std::clamp(opacity, 0.0f, 1.0f));
			}
		}
	}
}

CON_COMMAND(mirv_panorama, "")
{
	const auto arg0 = args->ArgV(0);
	int argc = args->ArgC();

	if (2 <= argc)
	{
		const char * arg1 = args->ArgV(1);

		if (0 == _stricmp("panelStyle", arg1)) {
			if (3 <= argc) {
				CSubWrpCommandArgs subArgs(args, 2);
				applyStyleProperty_Console(&subArgs);
			} else {
				advancedfx::Message(
					"%s %s panelStyle <option> <option>\n"
					"Where <option> at least 2 arguments are required: panelId or class and property to set.\n"
					"%s %s:\n"
					"\tpanelId=<str>\n"
					"\tpanelClassName=<str>\n"
					"\topacity=<fValue>\n"
					"Example:\n"
					"%s %s panelId=trueview_row opacity=0\n"
					"%s %s panelClassName=HudPerfStatsBasics opacity=0\n"
					"Warning: if matching by className the style would be applied to all instances.\n"
					, arg0, arg1
					, arg0, arg1
					, arg0, arg1
					, arg0, arg1
				);
			}
			return;
		}
	}

	advancedfx::Message(
		"%s panelStyle [...] - Set style for specific panorama panel.\n"
		, arg0
	);
}

