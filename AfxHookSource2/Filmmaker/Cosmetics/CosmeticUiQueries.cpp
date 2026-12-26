#include "CosmeticUiQueries.h"

#include "../../ClientEntitySystem.h"
#include "../../SchemaSystem.h"
#include "CosmeticCatalog.h"  // single source of truth for item-definition -> slot
#include "../Debug/MvmDebugLog.h" // mvm_debug lines for flash suppression + pickup state

#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace Filmmaker {

namespace {

int64_t WearToCenti(double v) {
	if (!(v == v) || v > 1e15 || v < -1e15) return 0; // NaN/inf -> keep JSON valid
	return v < 0.0 ? -(int64_t)(-v * 100.0 + 0.5) : (int64_t)(v * 100.0 + 0.5);
}

double r2(double v) {
	const int64_t centi = WearToCenti(v);
	return centi == 0 ? 0.0 : (double)centi / 100.0;
}

void CopyCString(char* dst, size_t cap, const char* src) {
	if (!dst || cap == 0) return;
	if (!src) { dst[0] = '\0'; return; }
	size_t i = 0;
	for (; src[i] && i + 1 < cap; ++i) dst[i] = src[i];
	dst[i] = '\0';
}

void AppendEscaped(std::string& out, const char* value) {
	if (!value) return;
	for (const unsigned char* p = (const unsigned char*)value; *p; ++p) {
		switch (*p) {
		case '\\': out += "\\\\"; break;
		case '"': out += "\\\""; break;
		case '\b': out += "\\b"; break;
		case '\f': out += "\\f"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (*p >= 0x20) out.push_back((char)*p);
			break;
		}
	}
}

void AppendInt(std::string& out, int v) {
	char buf[24];
	const int n = std::snprintf(buf, sizeof(buf), "%d", v);
	if (n > 0) out.append(buf, (size_t)n);
}

void AppendUint64(std::string& out, uint64_t v) {
	char buf[32];
	const int n = std::snprintf(buf, sizeof(buf), "%llu", (unsigned long long)v);
	if (n > 0) out.append(buf, (size_t)n);
}

void AppendR2(std::string& out, double v) {
	char buf[32];
	const int n = std::snprintf(buf, sizeof(buf), "%.6g", r2(v));
	if (n > 0) out.append(buf, (size_t)n);
}

std::string JsonEscape(const char* value) {
	std::string out;
	if (!value) return out;
	out.reserve(std::strlen(value));
	AppendEscaped(out, value);
	return out;
}

CEntityInstance* EntityFromIndex(int index) {
	if (index < 0 || !g_pEntityList || !*g_pEntityList || !g_GetEntityFromIndex)
		return nullptr;
	return (CEntityInstance*)g_GetEntityFromIndex(*g_pEntityList, index);
}

int ActiveWeaponDefIndex(CEntityInstance* pawn) {
	if (!pawn || !pawn->IsPlayerPawn() || !g_cosmeticsOffsetsOk)
		return 0;
	SOURCESDK::CS2::CBaseHandle weaponHandle = pawn->GetActiveWeaponHandle();
	if (!weaponHandle.IsValid())
		return 0;
	CEntityInstance* weapon = EntityFromIndex(weaponHandle.GetEntryIndex());
	if (!weapon)
		return 0;
	const ClientDllOffsets_t& offsets = g_clientDllOffsets;
	unsigned char* w = (unsigned char*)weapon;
	unsigned char* itemView = w + offsets.C_EconEntity.m_AttributeManager + offsets.C_AttributeContainer.m_Item;
	return (int)*(uint16_t*)(itemView + offsets.C_EconItemView.m_iItemDefinitionIndex);
}

enum class CustomizeWeaponSlot {
	None,
	Primary,
	Secondary,
	Knife
};

uint64_t ReadWeaponOwnerXuid(int weaponEntityIndex);

constexpr int kPaintKitAttributeId = 6;
constexpr int kPaintWearAttributeId = 8;

bool LooksLikePointer(const void* value) {
	uintptr_t p = (uintptr_t)value;
	return p > 0x10000;
}

struct AttributeVectorView {
	unsigned char* data = nullptr;
	int count = 0;
	int stride = 0;
};

bool TryMakeAttributeVector(unsigned char* vectorField, AttributeVectorView& out) {
	out = AttributeVectorView{};
	const ClientDllOffsets_t& offsets = g_clientDllOffsets;
	int stride = (int)offsets.CEconItemAttribute.m_size;
	int minStride = (int)offsets.CEconItemAttribute.m_flValue + (int)sizeof(float);
	if (stride < minStride)
		stride = minStride;
	if (!vectorField || stride <= 0)
		return false;

	// C_UtlVectorEmbeddedNetworkVar<T> in networked fields is observed as count + pointer,
	// while standard SDK CUtlVector<T> stores pointer first and count at +0x10. Accept either
	// so cosmetic reads degrade cleanly across CS2 layout changes.
	int countA = *(int*)vectorField;
	unsigned char* dataA = *(unsigned char**)(vectorField + 8);
	if (countA > 0 && countA <= 128 && LooksLikePointer(dataA)) {
		out.data = dataA;
		out.count = countA;
		out.stride = stride;
		return true;
	}

	unsigned char* dataB = *(unsigned char**)vectorField;
	int countB = *(int*)(vectorField + 16);
	if (countB > 0 && countB <= 128 && LooksLikePointer(dataB)) {
		out.data = dataB;
		out.count = countB;
		out.stride = stride;
		return true;
	}

	return false;
}

// Searches ONE CAttributeList (embedded at itemView + listOff) for attributeId, writing its float
// value to `out`. Returns false when the list offset is unresolved, the vector is empty, or the
// attribute is absent. SEH-guarded: a bad pointer/offset faults here and is swallowed.
bool TryReadAttrFromList(unsigned char* itemView, ptrdiff_t listOff, int attributeId, float& out) {
	const ClientDllOffsets_t& offsets = g_clientDllOffsets;
	if (!itemView || listOff == 0
		|| offsets.C_AttributeList.m_Attributes == 0
		|| offsets.CEconItemAttribute.m_iAttributeDefinitionIndex == 0
		|| offsets.CEconItemAttribute.m_flValue == 0)
		return false;

	unsigned char* vectorField = itemView + listOff + offsets.C_AttributeList.m_Attributes;
	AttributeVectorView vec;
	if (!TryMakeAttributeVector(vectorField, vec))
		return false;

	const ptrdiff_t defOffset = offsets.CEconItemAttribute.m_iAttributeDefinitionIndex;
	const ptrdiff_t valueOffset = offsets.CEconItemAttribute.m_flValue;
	__try {
		for (int i = 0; i < vec.count; ++i) {
			unsigned char* attr = vec.data + (ptrdiff_t)i * vec.stride;
			int def = (int)*(uint16_t*)(attr + defOffset);
			if (def == attributeId) {
				out = *(float*)(attr + valueOffset);
				return true;
			}
		}
	} __except (1) {
		return false;
	}
	return false;
}

bool TryReadItemAttributeFloat(unsigned char* itemView, int attributeId, float& out) {
	const ClientDllOffsets_t& offsets = g_clientDllOffsets;
	// A networked/spectated player's econ attributes (paint kit/wear/seed) live in
	// m_NetworkedDynamicAttributes; the local "cooked" m_AttributeList is typically empty for them.
	// Try the networked list first, then the local list (which holds fully-initialized local items).
	if (TryReadAttrFromList(itemView, offsets.C_EconItemView.m_NetworkedDynamicAttributes, attributeId, out))
		return true;
	if (TryReadAttrFromList(itemView, offsets.C_EconItemView.m_AttributeList, attributeId, out))
		return true;
	return false;
}

int ReadItemAttributeInt(unsigned char* itemView, int attributeId, int fallback) {
	float value = 0.0f;
	if (!TryReadItemAttributeFloat(itemView, attributeId, value))
		return fallback;
	return (int)(value + (value >= 0.0f ? 0.5f : -0.5f));
}

float ReadItemAttributeFloat(unsigned char* itemView, int attributeId, float fallback) {
	float value = 0.0f;
	if (!TryReadItemAttributeFloat(itemView, attributeId, value))
		return fallback;
	return value;
}

// Deliberately delegates to CosmeticCatalog rather than repeating the def-index lists: this
// switch used to be a hand-maintained duplicate of the native apply loop's tables. Both now
// resolve through the generated CosmeticDefTables.inc, so the UI and the apply loop cannot
// disagree about what a def index is. See Docs/agent/cs2-update-recovery.md.
CustomizeWeaponSlot SlotForWeaponDef(int defIndex) {
	switch (CosmeticCatalog::SlotForDefIndex(defIndex)) {
	case CosmeticSlot::Secondary: return CustomizeWeaponSlot::Secondary;
	case CosmeticSlot::Primary:   return CustomizeWeaponSlot::Primary;
	case CosmeticSlot::Knife:     return CustomizeWeaponSlot::Knife;
	default:                      return CustomizeWeaponSlot::None;
	}
}

bool LooksLikeWeaponEntity(CEntityInstance* entity) {
	const char* className = entity ? entity->GetClassName() : nullptr;
	const char* clientClass = entity ? entity->GetClientClassName() : nullptr;
	return (className && std::strstr(className, "weapon_"))
		|| (className && std::strstr(className, "Weapon"))
		|| (clientClass && std::strstr(clientClass, "Weapon"));
}

bool ReadWeaponInfoFromEntity(CEntityInstance* weapon, int entityIndex, CosmeticWeaponSnapshot& out) {
	out = CosmeticWeaponSnapshot{};
	if (!weapon || !LooksLikeWeaponEntity(weapon) || !g_cosmeticsOffsetsOk)
		return false;

	const ClientDllOffsets_t& offsets = g_clientDllOffsets;
	unsigned char* w = (unsigned char*)weapon;
	int defIndex = 0;
	int fbPaint = 0;
	float fbWear = 0.0f;
	unsigned char* itemView = nullptr;
	__try {
		itemView = w + offsets.C_EconEntity.m_AttributeManager + offsets.C_AttributeContainer.m_Item;
		defIndex = (int)*(uint16_t*)(itemView + offsets.C_EconItemView.m_iItemDefinitionIndex);
		fbPaint = *(int32_t*)(w + offsets.C_EconEntity.m_nFallbackPaintKit);
		fbWear = *(float*)(w + offsets.C_EconEntity.m_flFallbackWear);
	} __except (1) {
		return false;
	}
	if (SlotForWeaponDef(defIndex) == CustomizeWeaponSlot::None)
		return false;

	out.entityIndex = entityIndex;
	out.defIndex = defIndex;
	out.paintKit = ReadItemAttributeInt(itemView, kPaintKitAttributeId, fbPaint);
	out.wear = ReadItemAttributeFloat(itemView, kPaintWearAttributeId, fbWear);
	out.wearCenti = WearToCenti(out.wear);
	out.ownerXuid = ReadWeaponOwnerXuid(entityIndex);
	return true;
}

void AssignLoadoutSlot(CosmeticLoadoutSnapshot& snap, const CosmeticWeaponSnapshot& info) {
	switch (SlotForWeaponDef(info.defIndex)) {
	case CustomizeWeaponSlot::Primary:
		snap.primary = info;
		break;
	case CustomizeWeaponSlot::Secondary:
		snap.secondary = info;
		break;
	case CustomizeWeaponSlot::Knife:
		snap.knife = info;
		break;
	default:
		break;
	}
}

struct PlayerNameSlot {
	uint64_t steamId = 0;
	char name[128] = "";
};

int CollectPlayerNameTable(PlayerNameSlot* out, int maxOut) {
	int count = 0;
	auto addController = [&](CEntityInstance* ctrl) {
		if (count >= maxOut || !ctrl || !ctrl->IsPlayerController())
			return;
		const uint64_t sid = ctrl->GetSteamId();
		if (sid == 0)
			return;
		const char* name = ctrl->GetSanitizedPlayerName();
		if (!name || !*name) name = ctrl->GetPlayerName();
		if (!name || !*name) return;
		out[count].steamId = sid;
		CopyCString(out[count].name, sizeof(out[count].name), name);
		++count;
	};
	if (AfxEntityRegistry_Ready()) {
		for (const AfxTrackedEntity& te : AfxEntityRegistry_PlayerControllers())
			addController(AfxResolveTrackedEntity(te));
	} else {
		const int highest = GetHighestEntityIndex();
		for (int i = 0; i <= highest && count < maxOut; ++i)
			addController(EntityFromIndex(i));
	}
	return count;
}

const char* LookupPlayerName(const PlayerNameSlot* table, int count, uint64_t steamId) {
	if (steamId == 0) return nullptr;
	for (int i = 0; i < count; ++i) {
		if (table[i].steamId == steamId)
			return table[i].name;
	}
	return nullptr;
}

// Reads the spectated player's equipped glove item view. Unlike weapons, gloves do not have
// C_EconEntity fallback fields on the pawn; their finish is stored as econ attributes on
// C_EconItemView.m_AttributeList (paint kit = 6, wear = 8).
bool ReadGloveInfo(CEntityInstance* pawn, CosmeticWeaponSnapshot& out) {
	out = CosmeticWeaponSnapshot{};
	if (!pawn || !g_cosmeticsOffsetsOk)
		return false;
	const ClientDllOffsets_t& offsets = g_clientDllOffsets;
	if (offsets.C_CSPlayerPawn.m_EconGloves == 0
		|| offsets.C_EconItemView.m_iItemDefinitionIndex == 0)
		return false;
	unsigned char* p = (unsigned char*)pawn;
	unsigned char* gloveView = p + offsets.C_CSPlayerPawn.m_EconGloves;
	int defIndex = 0;
	// Entity slots can briefly expose a pawn-shaped instance while a demo is seeking or shutting
	// down. IsPlayerPawn() is not enough to prove that the complete derived object is readable in
	// that transition. Keep the editor-state poll from taking CS2 down if the embedded item view
	// crosses an unmapped page; the next poll will retry after the entity settles.
	__try {
		defIndex = (int)*(uint16_t*)(gloveView + offsets.C_EconItemView.m_iItemDefinitionIndex);
	} __except (1) {
		MvmDebugLog_LinefAlways("customize.gloves",
			"READ_FAULT pawn=%p glovesOff=0x%llx defOff=0x%llx address=%p",
			(void*)pawn,
			(unsigned long long)offsets.C_CSPlayerPawn.m_EconGloves,
			(unsigned long long)offsets.C_EconItemView.m_iItemDefinitionIndex,
			(void*)(gloveView + offsets.C_EconItemView.m_iItemDefinitionIndex));
		return false;
	}
	if (defIndex <= 0 || defIndex == 5028 || defIndex == 5029)
		return false;
	int paintKit = ReadItemAttributeInt(gloveView, kPaintKitAttributeId, -1);
	if (paintKit <= 0)
		return false;
	out.entityIndex = -1;
	out.defIndex = defIndex;
	out.paintKit = paintKit;
	out.wear = ReadItemAttributeFloat(gloveView, kPaintWearAttributeId, 0.22f);
	out.wearCenti = WearToCenti(out.wear);
	return true;
}

// Emits one loadout slot's JSON body, including per-slot pickup ownership (only meaningful for
// primary/secondary -- knives/gloves can't be picked up from another player, so allowPickup=false
// keeps them permanently warning-free). pickup is derived from the WEAPON ENTITY's original-owner
// xuid vs the HOLDER's steam id, so it stays correct regardless of which weapon is actively held.
void AppendWeaponSlotBody(std::string& o, const CosmeticWeaponSnapshot& info, uint64_t holderSteamId, bool allowPickup) {
	if (info.defIndex <= 0) {
		o += "null";
		return;
	}
	const bool pickup = allowPickup && holderSteamId != 0 && info.ownerXuid != 0 && info.ownerXuid != holderSteamId;
	o += "{\"entityIndex\":";
	AppendInt(o, info.entityIndex);
	o += ",\"defIndex\":";
	AppendInt(o, info.defIndex);
	o += ",\"paintKit\":";
	AppendInt(o, info.paintKit);
	o += ",\"wear\":";
	AppendR2(o, info.wear);
	o += ",\"pickup\":";
	o += (pickup ? "true" : "false");
	o += ",\"ownerSteamId\":\"";
	if (pickup) AppendUint64(o, info.ownerXuid);
	o += "\",\"ownerName\":\"";
	if (pickup && info.ownerName[0]) AppendEscaped(o, info.ownerName);
	o += "\"}";
}

void AppendWeaponSlotJson(std::string& o, const char* name, const CosmeticWeaponSnapshot& info, uint64_t holderSteamId, bool allowPickup) {
	o += ",\"";
	o += name;
	o += "\":";
	AppendWeaponSlotBody(o, info, holderSteamId, allowPickup);
}

// Reads the player's agent/player-model path (read-only) via the model-state chain, for the modal's
// AGENT display. pawn + m_CBodyComponent(ptr deref) + m_skeletonInstance + m_modelState + m_ModelName.
// SEH-guarded: a bad pointer/offset faults here and is swallowed; returns false then.
bool ReadAgentModelPath(CEntityInstance* pawn, char* out, size_t outSize) {
	if (out && outSize) out[0] = '\0';
	if (!pawn || !pawn->IsPlayerPawn() || !out || outSize == 0)
		return false;
	const ClientDllOffsets_t& o = g_clientDllOffsets;
	if (o.ModelChain.m_CBodyComponent == 0 || o.ModelChain.m_skeletonInstance == 0
		|| o.ModelChain.m_modelState == 0 || o.ModelChain.m_ModelName == 0)
		return false;
	unsigned char* p = (unsigned char*)pawn;
	bool ok = false;
	__try {
		unsigned char* bodyComp = *(unsigned char**)(p + o.ModelChain.m_CBodyComponent);
		if ((uintptr_t)bodyComp > 0x10000) {
			unsigned char* modelState = bodyComp + o.ModelChain.m_skeletonInstance + o.ModelChain.m_modelState;
			const char* name = *(const char**)(modelState + o.ModelChain.m_ModelName);
			if ((uintptr_t)name > 0x10000) {
				size_t i = 0;
				for (; name[i] && i + 1 < outSize; ++i) out[i] = name[i];
				out[i] = '\0';
				ok = (i > 0);
			}
		}
	} __except (1) {
		ok = false;
	}
	return ok;
}

uint64_t ReadWeaponOwnerXuid(int weaponEntityIndex) {
	CEntityInstance* weapon = EntityFromIndex(weaponEntityIndex);
	if (!weapon || !g_cosmeticsOffsetsOk)
		return 0;
	const ClientDllOffsets_t& o = g_clientDllOffsets;
	if (o.C_EconEntity.m_OriginalOwnerXuidLow == 0 || o.C_EconEntity.m_OriginalOwnerXuidHigh == 0)
		return 0;
	unsigned char* w = (unsigned char*)weapon;
	__try {
		uint32_t xLow = *(uint32_t*)(w + o.C_EconEntity.m_OriginalOwnerXuidLow);
		uint32_t xHigh = *(uint32_t*)(w + o.C_EconEntity.m_OriginalOwnerXuidHigh);
		return ((uint64_t)xHigh << 32) | (uint64_t)xLow;
	} __except (1) {
		return 0;
	}
}

constexpr int kPaintSeedAttributeId = 7;

// POD-only so the caller can guard it: reads the finish attributes of one embedded item view.
void ReadFinishAttributes(unsigned char* itemView, int fallbackPaint, int fallbackSeed, float fallbackWear,
	EconFinish& out) {
	out.def = (int)*(uint16_t*)(itemView + g_clientDllOffsets.C_EconItemView.m_iItemDefinitionIndex);
	out.paintKit = ReadItemAttributeInt(itemView, kPaintKitAttributeId, fallbackPaint);
	out.seed = ReadItemAttributeInt(itemView, kPaintSeedAttributeId, fallbackSeed);
	out.wear = ReadItemAttributeFloat(itemView, kPaintWearAttributeId, fallbackWear);
}

// Feeds every attribute of one CAttributeList into `out`. POD-only so the caller can guard it.
void ReadExtraAttributes(unsigned char* itemView, ptrdiff_t listOff, EconExtras& out) {
	const ClientDllOffsets_t& offsets = g_clientDllOffsets;
	if (listOff == 0 || offsets.C_AttributeList.m_Attributes == 0
		|| offsets.CEconItemAttribute.m_iAttributeDefinitionIndex == 0
		|| offsets.CEconItemAttribute.m_flValue == 0)
		return;
	AttributeVectorView vec;
	if (!TryMakeAttributeVector(itemView + listOff + offsets.C_AttributeList.m_Attributes, vec))
		return;
	for (int i = 0; i < vec.count; ++i) {
		const unsigned char* attribute = vec.data + static_cast<ptrdiff_t>(i) * vec.stride;
		ApplyEconAttribute(out,
			*reinterpret_cast<const uint16_t*>(attribute + offsets.CEconItemAttribute.m_iAttributeDefinitionIndex),
			*reinterpret_cast<const float*>(attribute + offsets.CEconItemAttribute.m_flValue));
	}
}

} // namespace

bool ReadEconEntityExtras(CEntityInstance* entity, EconItemExtras& out) {
	out = EconItemExtras{};
	const ClientDllOffsets_t& offsets = g_clientDllOffsets;
	if (!entity || !g_cosmeticsOffsetsOk || !LooksLikeWeaponEntity(entity))
		return false;
	unsigned char* w = reinterpret_cast<unsigned char*>(entity);
	__try {
		unsigned char* itemView = w + offsets.C_EconEntity.m_AttributeManager + offsets.C_AttributeContainer.m_Item;
		// The networked list holds a demo item's values, so it is read first.
		ReadExtraAttributes(itemView, offsets.C_EconItemView.m_NetworkedDynamicAttributes, out.extras);
		ReadExtraAttributes(itemView, offsets.C_EconItemView.m_AttributeList, out.extras);
		const int fallback = offsets.C_EconEntity.m_nFallbackStatTrak
			? *reinterpret_cast<const int32_t*>(w + offsets.C_EconEntity.m_nFallbackStatTrak) : -1;
		if (!out.extras.hasStatTrak && fallback >= 0) {
			out.extras.hasStatTrak = true;
			out.extras.statTrak = static_cast<uint32_t>(fallback);
		}
		if (offsets.C_EconItemView.m_szCustomName) {
			const char* name = reinterpret_cast<const char*>(itemView + offsets.C_EconItemView.m_szCustomName);
			for (size_t i = 0; i + 1 < sizeof(out.nameTag) && name[i]; ++i) out.nameTag[i] = name[i];
		}
	} __except (1) {
		out = EconItemExtras{};
		return false;
	}
	return !out.extras.Empty() || out.nameTag[0];
}

bool ReadEconEntityFinish(CEntityInstance* entity, EconFinish& out) {
	out = EconFinish{};
	const ClientDllOffsets_t& offsets = g_clientDllOffsets;
	if (!entity || !g_cosmeticsOffsetsOk || !LooksLikeWeaponEntity(entity))
		return false;
	unsigned char* w = (unsigned char*)entity;
	// The class name is only a heuristic, so an entity that is not a C_EconEntity must fault here
	// and be skipped.
	__try {
		ReadFinishAttributes(w + offsets.C_EconEntity.m_AttributeManager + offsets.C_AttributeContainer.m_Item,
			*(int32_t*)(w + offsets.C_EconEntity.m_nFallbackPaintKit),
			*(int32_t*)(w + offsets.C_EconEntity.m_nFallbackSeed),
			*(float*)(w + offsets.C_EconEntity.m_flFallbackWear), out);
	} __except (1) {
		out = EconFinish{};
		return false;
	}
	return out.def > 0 && out.paintKit > 0;
}

bool ReadPawnGloveFinish(CEntityInstance* pawn, EconFinish& out) {
	out = EconFinish{};
	const ClientDllOffsets_t& offsets = g_clientDllOffsets;
	if (!pawn || !g_cosmeticsOffsetsOk || offsets.C_CSPlayerPawn.m_EconGloves == 0)
		return false;
	__try {
		ReadFinishAttributes((unsigned char*)pawn + offsets.C_CSPlayerPawn.m_EconGloves, 0, 0, 0.0f, out);
	} __except (1) {
		out = EconFinish{};
		return false;
	}
	return out.def > 0 && out.paintKit > 0;
}

void BuildCustomizeLoadoutsBatch(const int* pawnIndices, int count, CosmeticLoadoutSnapshot* out) {
	if (!pawnIndices || !out || count <= 0)
		return;

	bool anyValid = false;
	for (int k = 0; k < count; ++k) {
		CosmeticLoadoutSnapshot& snap = out[k];
		snap = CosmeticLoadoutSnapshot{};
		const int pawnIndex = pawnIndices[k];
		CEntityInstance* pawn = EntityFromIndex(pawnIndex);
		if (!pawn || !pawn->IsPlayerPawn())
			continue;

		anyValid = true;
		snap.valid = true;
		snap.pawnIndex = pawnIndex;

		CEntityInstance* controller = nullptr;
		SOURCESDK::CS2::CBaseHandle controllerHandle = pawn->GetPlayerControllerHandle();
		if (controllerHandle.IsValid()) {
			snap.controllerIndex = controllerHandle.GetEntryIndex();
			controller = EntityFromIndex(snap.controllerIndex);
		}

		const char* name = nullptr;
		if (controller && controller->IsPlayerController()) {
			name = controller->GetSanitizedPlayerName();
			if (!name || !*name) name = controller->GetPlayerName();
			snap.steamId = controller->GetSteamId();
		}
		CopyCString(snap.name, sizeof(snap.name), (name && *name) ? name : "Player");
		snap.team = pawn->GetTeam();

		SOURCESDK::CS2::CBaseHandle activeWeaponHandle = pawn->GetActiveWeaponHandle();
		if (activeWeaponHandle.IsValid()) {
			snap.activeWeaponIndex = activeWeaponHandle.GetEntryIndex();
			snap.activeWeaponDefIndex = ActiveWeaponDefIndex(pawn);
			snap.activeWeaponOwnerXuid = ReadWeaponOwnerXuid(snap.activeWeaponIndex);
			CEntityInstance* activeWeapon = EntityFromIndex(snap.activeWeaponIndex);
			CosmeticWeaponSnapshot activeInfo;
			if (ReadWeaponInfoFromEntity(activeWeapon, snap.activeWeaponIndex, activeInfo))
				AssignLoadoutSlot(snap, activeInfo);
		}

		snap.hasGloves = ReadGloveInfo(pawn, snap.gloves);
		ReadAgentModelPath(pawn, snap.agentModel, sizeof(snap.agentModel));
	}

	if (!anyValid)
		return;

	// Single pass over all weapon entities, bucketing directly by m_hOwnerEntity pawn index.
	auto visitWeapon = [&](int idx, CEntityInstance* entity) {
		if (!entity || !LooksLikeWeaponEntity(entity))
			return;
		SOURCESDK::CS2::CBaseHandle owner = entity->GetOwnerEntityHandle();
		if (!owner.IsValid())
			return;
		const int ownerPawnIdx = owner.GetEntryIndex();
		int match = -1;
		for (int k = 0; k < count; ++k) {
			if (out[k].valid && pawnIndices[k] == ownerPawnIdx) {
				match = k;
				break;
			}
		}
		if (match < 0)
			return;
		CosmeticWeaponSnapshot info;
		if (ReadWeaponInfoFromEntity(entity, idx, info))
			AssignLoadoutSlot(out[match], info);
	};

	if (AfxEntityRegistry_Ready()) {
		for (const AfxTrackedEntity& te : AfxEntityRegistry_Weapons())
			visitWeapon(te.index, AfxResolveTrackedEntity(te));
	} else {
		const int highest = GetHighestEntityIndex();
		for (int i = 0; i <= highest; ++i)
			visitWeapon(i, EntityFromIndex(i));
	}

	// Only walk controllers once if at least one pickup needs an owner display name.
	bool needOwnerNames = false;
	for (int k = 0; k < count && !needOwnerNames; ++k) {
		const CosmeticLoadoutSnapshot& s = out[k];
		if (!s.valid || s.steamId == 0) continue;
		if ((s.activeWeaponOwnerXuid != 0 && s.activeWeaponOwnerXuid != s.steamId)
			|| (s.primary.defIndex > 0 && s.primary.ownerXuid != 0 && s.primary.ownerXuid != s.steamId)
			|| (s.secondary.defIndex > 0 && s.secondary.ownerXuid != 0 && s.secondary.ownerXuid != s.steamId))
			needOwnerNames = true;
	}
	if (!needOwnerNames)
		return;

	PlayerNameSlot names[64];
	const int nameCount = CollectPlayerNameTable(names, 64);
	for (int k = 0; k < count; ++k) {
		CosmeticLoadoutSnapshot& s = out[k];
		if (!s.valid || s.steamId == 0) continue;
		if (s.activeWeaponOwnerXuid != 0 && s.activeWeaponOwnerXuid != s.steamId) {
			if (const char* n = LookupPlayerName(names, nameCount, s.activeWeaponOwnerXuid))
				CopyCString(s.activeWeaponOwnerName, sizeof(s.activeWeaponOwnerName), n);
		}
		if (s.primary.defIndex > 0 && s.primary.ownerXuid != 0 && s.primary.ownerXuid != s.steamId) {
			if (const char* n = LookupPlayerName(names, nameCount, s.primary.ownerXuid))
				CopyCString(s.primary.ownerName, sizeof(s.primary.ownerName), n);
		}
		if (s.secondary.defIndex > 0 && s.secondary.ownerXuid != 0 && s.secondary.ownerXuid != s.steamId) {
			if (const char* n = LookupPlayerName(names, nameCount, s.secondary.ownerXuid))
				CopyCString(s.secondary.ownerName, sizeof(s.secondary.ownerName), n);
		}
	}
}

void AppendCustomizeLoadoutJson(std::string& o, const CosmeticLoadoutSnapshot& snap) {
	if (!snap.valid) {
		o += "null";
		return;
	}
	const bool activeWeaponPickup = (snap.steamId != 0 && snap.activeWeaponOwnerXuid != 0
		&& snap.activeWeaponOwnerXuid != snap.steamId);
	o += "{\"pawnIndex\":";
	AppendInt(o, snap.pawnIndex);
	o += ",\"controllerIndex\":";
	AppendInt(o, snap.controllerIndex);
	o += ",\"key\":\"";
	if (snap.steamId) {
		o += "steam:";
		AppendUint64(o, snap.steamId);
	} else {
		o += "pawn:";
		AppendInt(o, snap.pawnIndex);
	}
	o += "\",\"steamId\":\"";
	if (snap.steamId) AppendUint64(o, snap.steamId);
	o += "\",\"name\":\"";
	AppendEscaped(o, snap.name);
	o += "\",\"team\":";
	AppendInt(o, snap.team);
	o += ",\"activeWeaponIndex\":";
	AppendInt(o, snap.activeWeaponIndex);
	o += ",\"activeWeaponDefIndex\":";
	AppendInt(o, snap.activeWeaponDefIndex);
	o += ",\"activeWeaponOwnerSteamId\":\"";
	if (snap.activeWeaponOwnerXuid) AppendUint64(o, snap.activeWeaponOwnerXuid);
	o += "\",\"activeWeaponOwnerName\":\"";
	if (activeWeaponPickup && snap.activeWeaponOwnerName[0]) AppendEscaped(o, snap.activeWeaponOwnerName);
	o += "\",\"activeWeaponPickup\":";
	o += (activeWeaponPickup ? "true" : "false");
	o += ",\"weapons\":{\"primary\":";
	AppendWeaponSlotBody(o, snap.primary, snap.steamId, true);
	AppendWeaponSlotJson(o, "secondary", snap.secondary, snap.steamId, true);
	AppendWeaponSlotJson(o, "knife", snap.knife, snap.steamId, false);
	o += ",\"gloves\":";
	if (snap.hasGloves) {
		o += "{\"defIndex\":";
		AppendInt(o, snap.gloves.defIndex);
		o += ",\"paintKit\":";
		AppendInt(o, snap.gloves.paintKit);
		o += ",\"wear\":";
		AppendR2(o, snap.gloves.wear);
		o += '}';
	} else {
		o += "null";
	}
	o += "},\"agentModel\":\"";
	AppendEscaped(o, snap.agentModel);
	o += "\"}";
}

void AppendCustomizeJsonEscaped(std::string& out, const char* value) {
	AppendEscaped(out, value);
}

std::string BuildCustomizeTargetJson(int pawnIndex) {
	CosmeticLoadoutSnapshot snap;
	BuildCustomizeLoadoutsBatch(&pawnIndex, 1, &snap);
	if (!snap.valid)
		return "null";
	std::string out;
	out.reserve(768);
	AppendCustomizeLoadoutJson(out, snap);
	return out;
}

// Zeroes the flashbang whiteout fields (m_flFlashMaxAlpha / m_flFlashDuration) on every player
// pawn. Called once per main-thread frame by CameraEditorHud while the Customize modal is open, so
// the flash post-effect never washes out the customizer UI or the 3D preview. Demo playback
// re-networks these fields, so normal flash behavior resumes once the modal closes and playback
// continues. Offsets are optional: unresolved fields (0) silently disable the suppression.
void CustomizeSuppressFlashTick() {
	const ClientDllOffsets_t& o = g_clientDllOffsets;
	if (o.C_CSPlayerPawn.m_flFlashMaxAlpha == 0 && o.C_CSPlayerPawn.m_flFlashDuration == 0)
		return;
	auto clearPawn = [&o](int i, CEntityInstance* pawn) {
		if (!pawn || !pawn->IsPlayerPawn())
			return;
		unsigned char* p = (unsigned char*)pawn;
		__try {
			bool zeroed = false;
			if (o.C_CSPlayerPawn.m_flFlashMaxAlpha != 0) {
				float* v = (float*)(p + o.C_CSPlayerPawn.m_flFlashMaxAlpha);
				if (*v != 0.0f) { *v = 0.0f; zeroed = true; }
			}
			if (o.C_CSPlayerPawn.m_flFlashDuration != 0) {
				float* v = (float*)(p + o.C_CSPlayerPawn.m_flFlashDuration);
				if (*v != 0.0f) { *v = 0.0f; zeroed = true; }
			}
			if (zeroed)
				MvmDebugLog_Linef("customize.flash", "suppressed flash on pawn %d", i);
		} __except (1) {}
	};
	if (AfxEntityRegistry_Ready()) {
		for (const AfxTrackedEntity& te : AfxEntityRegistry_PlayerPawns())
			clearPawn(te.index, AfxResolveTrackedEntity(te));
	} else {
		const int highest = GetHighestEntityIndex();
		for (int i = 0; i <= highest; ++i)
			clearPawn(i, EntityFromIndex(i));
	}
}

std::string CustomizeJsonEscape(const char* value) { return JsonEscape(value); }

} // namespace Filmmaker
