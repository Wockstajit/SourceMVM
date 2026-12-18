// Knife TYPE swap: the built-in knife def -> world-model fallback table and the
// ApplyKnifeModelSwap sequence (precache -> SetModel -> mesh mask -> subclass ->
// viewmodel mirror -> renderable refresh). The swap rebuilds the weapon's animation
// set, which is the crash class the CosmeticAnimFix detour exists for. See the
// step-breadcrumb comments below and Docs/cosmetics/cosmetics-cs2-methodology-notes.md.

#include "CosmeticEntityAccess.h"       // CosmeticEntFromIndex, CosmeticReadEntityModelPath
#include "CosmeticModelSwapInternal.h"

#include "../Debug/MvmDebugLog.h"           // MvmDebugLog_* + MvmCrashWatch_Arm
#include "../Movie/ModelPoseAccess.h"       // CModelState bone table + pose buffers for Bowie OG viewmodel
#include "CosmeticAnimFix.h"            // EnsureAnimCrashFixInstalled (knife-swap anim crash fix detour)
#include "../../SceneSystem.h"          // g_pCResourceSystem (precache breadcrumb)

#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>

namespace Filmmaker {
namespace modelswap {

namespace {

// ---- built-in knife def -> world model fallback (used if GetStaticData is unavailable / invalid) ----
// Stable Valve asset paths; mirror the CEconItemDefinition::m_pszModelName values (Andromeda live dump
// confirmed def 500 -> weapons/models/knife/knife_bayonet/weapon_knife_bayonet.vmdl).
struct KnifeModel { int def; const char* model; };
const KnifeModel kKnifeModels[] = {
	{ 42,  "weapons/models/knife/knife_default_ct/weapon_knife_default_ct.vmdl" },
	{ 59,  "weapons/models/knife/knife_default_t/weapon_knife_default_t.vmdl" },
	{ 500, "weapons/models/knife/knife_bayonet/weapon_knife_bayonet.vmdl" },
	{ 503, "weapons/models/knife/knife_css/weapon_knife_css.vmdl" },
	{ 505, "weapons/models/knife/knife_flip/weapon_knife_flip.vmdl" },
	{ 506, "weapons/models/knife/knife_gut/weapon_knife_gut.vmdl" },
	{ 507, "weapons/models/knife/knife_karambit/weapon_knife_karambit.vmdl" },
	{ 508, "weapons/models/knife/knife_m9/weapon_knife_m9.vmdl" },
	{ 509, "weapons/models/knife/knife_tactical/weapon_knife_tactical.vmdl" },
	{ 512, "weapons/models/knife/knife_falchion/weapon_knife_falchion.vmdl" },
	{ 514, "weapons/models/knife/knife_bowie/weapon_knife_bowie.vmdl" },
	{ 515, "weapons/models/knife/knife_butterfly/weapon_knife_butterfly.vmdl" },
	{ 516, "weapons/models/knife/knife_push/weapon_knife_push.vmdl" },
	{ 517, "weapons/models/knife/knife_cord/weapon_knife_cord.vmdl" },
	{ 518, "weapons/models/knife/knife_canis/weapon_knife_canis.vmdl" },
	{ 519, "weapons/models/knife/knife_ursus/weapon_knife_ursus.vmdl" },
	{ 520, "weapons/models/knife/knife_navaja/weapon_knife_navaja.vmdl" },
	{ 521, "weapons/models/knife/knife_outdoor/weapon_knife_outdoor.vmdl" },
	{ 522, "weapons/models/knife/knife_stiletto/weapon_knife_stiletto.vmdl" },
	{ 523, "weapons/models/knife/knife_talon/weapon_knife_talon.vmdl" },
	{ 525, "weapons/models/knife/knife_skeleton/weapon_knife_skeleton.vmdl" },
	{ 526, "weapons/models/knife/knife_kukri/weapon_knife_kukri.vmdl" },
};

const char* KnifeModelForDef(int def) {
	for (const KnifeModel& k : kKnifeModels)
		if (k.def == def)
			return k.model;
	return nullptr;
}

} // namespace

} // namespace modelswap

using namespace modelswap;

namespace {
std::deque<std::string> g_warmQueue;
std::unordered_set<std::string> g_warmSeen;
} // namespace

void WarmSwapModels_Add(const char* modelPath) {
	if (!modelPath || !*modelPath) return;
	if (!g_warmSeen.insert(modelPath).second) return;
	g_warmQueue.emplace_back(modelPath);
}

void WarmSwapModels_AddKnives() {
	for (const KnifeModel& k : kKnifeModels) WarmSwapModels_Add(k.model);
}

bool WarmSwapModels_Step() {
	if (g_warmQueue.empty()) return false;
	const std::string path = std::move(g_warmQueue.front());
	g_warmQueue.pop_front();
	const bool fired = SafePrecacheModel(path.c_str());
	if (MvmDebugLog_Active())
		MvmDebugLog_Linef("cosmetics.warm", "precache fired=%d left=%d model='%s'", fired ? 1 : 0, (int)g_warmQueue.size(), path.c_str());
	return true;
}

int WarmSwapModels_Pending() { return (int)g_warmQueue.size(); }

bool ResolveKnifeModelPath(int targetDef, unsigned char* itemView, char* out, size_t outSize) {
	if (!out || outSize == 0)
		return false;
	out[0] = '\0';
	if (targetDef <= 0)
		return false;
	ResolveModelSwapFns();
	// Same resolution order as ApplyKnifeModelSwap: live econ definition first, built-in table fallback.
	if (TryGetModelFromStaticData(itemView, out, outSize) && out[0])
		return true;
	const char* tbl = KnifeModelForDef(targetDef);
	if (!tbl)
		return false;
	std::snprintf(out, outSize, "%s", tbl);
	return out[0] != '\0';
}

bool ApplyKnifeModelSwap(unsigned char* weapon, unsigned char* itemView,
	unsigned char* pawnForViewmodel, int targetDef, uint64_t meshMask, int entityIndex) {
	ResolveModelSwapFns();
	// Approach #3 (the working fix): make sure the anim-builder detour is installed before we SetModel the
	// world weapon to a possibly-unloaded knife model, so the engine's later anim pass can't null-deref.
	EnsureAnimCrashFixInstalled();
	// Always-flushed step breadcrumbs (only when mvm_debug is running). The point: the knife type swap
	// rebuilds the weapon's animation set, and re-firing it onto an entity the engine recreated during a
	// quick weapon switch faults -- often inside one of these native calls, or in the engine's NEXT
	// animation frame. Each step is written + flushed BEFORE the call, so the LAST "knife.swap" line in
	// the log names exactly which call/state preceded the crash (an unmatched "...begin" = it faulted in
	// that call; a clean "END" followed by the crash = it faulted later in the engine's deploy/anim pass).
	const bool trace = MvmDebugLog_Active();
	if (!g_status.CoreOk() || !weapon || targetDef <= 0) {
		if (trace)
			MvmDebugLog_LinefAlways("knife.swap", "ABORT idx=%d coreOk=%d weapon=%d targetDef=%d (functions unresolved or bad args -> no swap)",
				entityIndex, g_status.CoreOk() ? 1 : 0, weapon ? 1 : 0, targetDef);
		return false;
	}

	// Resolve the target model: prefer the live econ definition (GetStaticData on the def-already-set
	// item view), fall back to the built-in knife table.
	char model[260];
	bool haveModel = TryGetModelFromStaticData(itemView, model, sizeof(model));
	if (!haveModel) {
		const char* tbl = KnifeModelForDef(targetDef);
		if (!tbl) {
			if (trace)
				MvmDebugLog_LinefAlways("knife.swap", "ABORT idx=%d targetDef=%d (no model from econ and no table entry -> no swap)",
					entityIndex, targetDef);
			return false;
		}
		std::snprintf(model, sizeof(model), "%s", tbl);
	}

	// Open the crash-watch window so the vectored handler records any access violation in the next few
	// seconds (the post-swap animation/render frames where these crashes land) with its module+offset.
	if (trace) {
		MvmCrashWatch_Arm(entityIndex, model);
		MvmDebugLog_LinefAlways("knife.swap", "BEGIN idx=%d weapon=%p hasViewmodelPawn=%d targetDef=%d meshMask=%llu haveModel=%d model='%s'",
			entityIndex, (void*)weapon, pawnForViewmodel ? 1 : 0, targetDef, (unsigned long long)meshMask, haveModel ? 1 : 0, model);
	}

	// Approach #2 (root-cause fix): blocking-load the target model + its anim data BEFORE SetModel, so the
	// engine's later async anim pass finds a non-null per-model table instead of crashing (see header / §11).
	if (trace) MvmDebugLog_LinefAlways("knife.swap", "step=precache.begin idx=%d on=%d resSys=%d model='%s'",
		entityIndex, g_precacheOn ? 1 : 0, g_pCResourceSystem ? 1 : 0, model);
	bool precached = SafePrecacheModel(model);
	if (trace) MvmDebugLog_LinefAlways("knife.swap", "step=precache.end idx=%d fired=%d totalCalls=%llu",
		entityIndex, precached ? 1 : 0, (unsigned long long)g_precacheCalls);

	if (trace) MvmDebugLog_LinefAlways("knife.swap", "step=setModel.begin idx=%d model='%s'", entityIndex, model);
	bool any = SafeSetModel(weapon, model);
	if (trace) MvmDebugLog_LinefAlways("knife.swap", "step=setModel.end idx=%d ok=%d", entityIndex, any ? 1 : 0);

	if (meshMask) {
		if (trace) MvmDebugLog_LinefAlways("knife.swap", "step=meshMask.begin idx=%d mask=%llu", entityIndex, (unsigned long long)meshMask);
		SafeSetMeshMask(weapon, meshMask);
		if (trace) MvmDebugLog_LinefAlways("knife.swap", "step=meshMask.end idx=%d", entityIndex);
	}

	if (trace) MvmDebugLog_LinefAlways("knife.swap", "step=subclass.begin idx=%d def=%d", entityIndex, targetDef);
	SafeUpdateSubclass(weapon, targetDef);
	if (trace) MvmDebugLog_LinefAlways("knife.swap", "step=subclass.end idx=%d", entityIndex);

	// Approach #1: reset the WORLD weapon's animgraph so the engine rebuilds it for the new model rather
	// than posing it with stale per-model data (the worker-thread null-deref this whole investigation chased).
	ResetAnimGraph(weapon, entityIndex, "world");

	if (pawnForViewmodel) {
		// PRIME crash suspect: this walks the pawn's HUD-arms children (every weapon's first-person
		// viewmodel) and writes the knife model onto the matching one. During a knife->AK switch the AK's
		// viewmodel is mid-deploy; see RefreshViewmodelWeapons for the per-child breadcrumbs.
		if (trace) MvmDebugLog_LinefAlways("knife.swap", "step=viewmodel.begin idx=%d (mirror onto first-person viewmodel)", entityIndex);
		RefreshViewmodelWeapons(pawnForViewmodel, model, meshMask, weapon, entityIndex);
		if (trace) MvmDebugLog_LinefAlways("knife.swap", "step=viewmodel.end idx=%d", entityIndex);
	}

	// Do not call CGameSceneNode::PostDataUpdate here. On the current client it queues
	// renderer work against the freshly rebuilt knife scene node and the client dies
	// before returning (the last crash log ended at postData.begin). The normal weapon
	// paint path uses direct model-state writes for the same reason. The live frame loop
	// will reassert the model/mesh state without invoking this invalidating callback.
	if (trace) MvmDebugLog_LinefAlways("knife.swap", "step=postData.skip idx=%d reason=current-client-unsafe", entityIndex);
	if (trace) MvmDebugLog_LinefAlways("knife.swap", "END idx=%d ok=%d", entityIndex, any ? 1 : 0);
	return any;
}

// ---- Bowie Knife "OG viewmodel" (hides the left arm on C_CS2HudModelArms) ----

namespace {

bool g_bowieOgEnabled = false;
bool g_bowieOgApplied = false;

struct LeftArmRig {
	int bones[96] = {};
	bool isChild[96] = {}; // true when this bone's parent is also in bones[]
	int count = 0;
};
std::map<const void*, LeftArmRig> g_leftArmRigs;

struct SavedLeftPose {
	float* bufs[3] = {};
	int count = 0;
	int bones[96] = {};
	float orig[3][96][4] = {}; // saved pos.xyz + scale per buffer for clean paused restore
};
std::map<CEntityInstance*, SavedLeftPose> g_savedLeft;

bool ContainsCaseInsensitive(const char* haystack, const char* needle) {
	if (!haystack || !needle || !*needle) return false;
	const size_t nlen = std::strlen(needle);
	for (const char* p = haystack; *p; ++p) {
		size_t i = 0;
		while (i < nlen && p[i] && std::tolower((unsigned char)p[i]) == std::tolower((unsigned char)needle[i])) ++i;
		if (i == nlen) return true;
	}
	return false;
}

bool IsLeftArmBoneName(const char* name) {
	if (!name || !*name) return false;
	const size_t len = std::strlen(name);
	// Never touch any right-side bone.
	if (len >= 2 && name[len - 2] == '_' && (name[len - 1] == 'R' || name[len - 1] == 'r')) return false;
	if (ContainsCaseInsensitive(name, "_r_") || ContainsCaseInsensitive(name, "right")) return false;
	// Match CS2 arms/hands left-side bones: clavicle_L, arm_upper_L, arm_lower_L, hand_L,
	// finger_*_L, weapon_hand_L, v_weapon_L, l_upperarm, left_arm, etc.
	if (len >= 2 && name[len - 2] == '_' && (name[len - 1] == 'L' || name[len - 1] == 'l')) return true;
	if (len >= 3 && (name[0] == 'l' || name[0] == 'L') && name[1] == '_') return true;
	if (ContainsCaseInsensitive(name, "_l_") || ContainsCaseInsensitive(name, "left")) return true;
	return false;
}

const LeftArmRig& LeftArmRigOf(const void* model) {
	auto it = g_leftArmRigs.find(model);
	if (it != g_leftArmRigs.end()) return it->second;
	LeftArmRig rig;
	const char* const* names = nullptr;
	const int16_t* parents = nullptr;
	std::string firstBone;
	int total = 0;
	if (ModelPoseAccess::ReadTablePointers(model, names, parents)) {
		bool isLeft[256] = {};
		for (int b = 0; b < 256; ++b) {
			char name[96];
			int parent = 0;
			if (!ModelPoseAccess::ReadBoneEntry(names, parents, b, name, sizeof(name), parent) || parent >= b || parent < -1) break;
			total = b + 1;
			const bool parentLeft = (parent >= 0 && isLeft[parent]);
			isLeft[b] = IsLeftArmBoneName(name) || parentLeft;
			if (isLeft[b] && rig.count < 96) {
				if (firstBone.empty()) firstBone = name;
				rig.bones[rig.count] = b;
				rig.isChild[rig.count] = parentLeft;
				++rig.count;
			}
		}
	}
	g_leftArmRigs[model] = rig;
	MvmDebugLog_LinefAlways("bowie.og", "model=%p totalBones=%d leftBones=%d first=%s",
		model, total, rig.count, firstBone.empty() ? "-" : firstBone.c_str());
	return g_leftArmRigs[model];
}

// Collapses every left-arm bone to a single zero-scale point across the local pose buffers (+0x18,
// +0x48) and zeros scale in +0x80. On bone-merged children (gloves), we only touch local buffers +
// scale (never overwriting world positions in +0x80, which can cause CS2 to cull the whole glove).
bool HideLeftArm(CEntityInstance* ent, bool isAttachment) {
	unsigned char* ms = ModelPoseAccess::ModelStateOf(ent);
	const void* model = ModelPoseAccess::ModelOf(ms);
	if (!ms || !model) return false;
	const LeftArmRig& rig = LeftArmRigOf(model);
	if (rig.count == 0) return false;
	constexpr ptrdiff_t kBufs[] = { 0x18, 0x48, 0x80 };
	SavedLeftPose& saved = g_savedLeft[ent];
	saved.count = rig.count;
	__try {
		for (int bi = 0; bi < 3; ++bi) {
			float* buf = *(float**)(ms + kBufs[bi]);
			if ((uintptr_t)buf < 0x10000) continue;
			// Snapshot original pos+scale only when this buffer hasn't already been zeroed by us.
			const bool alreadyHidden = buf[rig.bones[0] * 8 + 3] < 0.01f;
			if (!alreadyHidden || saved.bufs[bi] != buf) {
				saved.bufs[bi] = buf;
				for (int i = 0; i < rig.count; ++i) {
					saved.bones[i] = rig.bones[i];
					const float* src = buf + rig.bones[i] * 8;
					for (int k = 0; k < 4; ++k) saved.orig[bi][i][k] = src[k];
				}
			}
			const float rx = saved.orig[bi][0][0];
			const float ry = saved.orig[bi][0][1];
			const float rz = saved.orig[bi][0][2];
			const bool rootPosValid = std::isfinite(rx) && std::isfinite(ry) && std::isfinite(rz)
				&& (std::fabs(rx) + std::fabs(ry) + std::fabs(rz) > 1.0f);
			for (int i = 0; i < rig.count; ++i) {
				float* dst = buf + rig.bones[i] * 8;
				if (bi == 2) {
					// World buffer: collapse child left-arm bones to the left-arm root's real world
					// position (never to world origin 0,0,0, which breaks attachment frustum bounds).
					if (rootPosValid && (!isAttachment || i > 0)) {
						dst[0] = rx; dst[1] = ry; dst[2] = rz;
					}
				} else if (rig.isChild[i]) {
					// Local buffers: child bones collapse to (0,0,0) relative to their parent.
					dst[0] = 0.0f; dst[1] = 0.0f; dst[2] = 0.0f;
				}
				dst[3] = 0.0f;
			}
		}
		return true;
	} __except (1) {
		return false;
	}
}

void RestoreLeftArm(CEntityInstance* ent) {
	auto it = g_savedLeft.find(ent);
	if (it == g_savedLeft.end()) return;
	unsigned char* ms = ModelPoseAccess::ModelStateOf(ent);
	if (ms) {
		constexpr ptrdiff_t kBufs[] = { 0x18, 0x48, 0x80 };
		const SavedLeftPose& saved = it->second;
		__try {
			for (int bi = 0; bi < 3; ++bi) {
				float* buf = *(float**)(ms + kBufs[bi]);
				if ((uintptr_t)buf < 0x10000 || buf != saved.bufs[bi]) continue;
				for (int i = 0; i < saved.count; ++i) {
					float* dst = buf + saved.bones[i] * 8;
					if (dst[3] > 0.01f) continue; // animated frame already rebuilt this bone
					for (int k = 0; k < 4; ++k) dst[k] = saved.orig[bi][i][k];
				}
			}
		} __except (1) {}
	}
	g_savedLeft.erase(it);
}

bool HudArmsHoldingBowie(CEntityInstance* arms) {
	if (!arms) return false;
	// Only active when the owner pawn's CURRENTLY DEPLOYED weapon is a Bowie knife.
	// (HudModelArms carries hidden scene-node children for holstered weapons too, so never
	// scan all children or the left arm would vanish while holding a rifle or grenade.)
	__try {
		const SOURCESDK::CS2::CBaseHandle ownerH = arms->GetOwnerEntityHandle();
		if (ownerH.IsValid()) {
			CEntityInstance* pawn = CosmeticEntFromIndex(ownerH.GetEntryIndex());
			if (pawn && pawn->IsPlayerPawn()) {
				const SOURCESDK::CS2::CBaseHandle wepH = pawn->GetActiveWeaponHandle();
				if (wepH.IsValid()) {
					CEntityInstance* wep = CosmeticEntFromIndex(wepH.GetEntryIndex());
					if (wep) {
						char path[260] = {};
						CosmeticReadEntityModelPath(wep, path, sizeof(path));
						if (ContainsCaseInsensitive(path, "knife_bowie")) return true;
					}
				}
			}
		}
	} __except (1) {}
	return false;
}

// Applies/restores left-arm collapse on HudModelArms and any non-weapon bone-merged children (gloves/sleeves).
void ApplyToArmsAndAttachments(CEntityInstance* arms, bool hide) {
	if (hide) HideLeftArm(arms, false);
	else RestoreLeftArm(arms);
	const ClientDllOffsets_t& o = g_clientDllOffsets;
	if (!o.C_BaseEntity.m_pGameSceneNode || !o.CGameSceneNode.m_pChild
		|| !o.CGameSceneNode.m_pNextSibling || !o.CGameSceneNode.m_pOwner)
		return;
	__try {
		void* armsNode = *(void**)((unsigned char*)arms + o.C_BaseEntity.m_pGameSceneNode);
		if (!armsNode) return;
		void* child = *(void**)((unsigned char*)armsNode + o.CGameSceneNode.m_pChild);
		for (int guard = 0; child && guard < 64; ++guard) {
			CEntityInstance* owner = (CEntityInstance*)(*(void**)((unsigned char*)child + o.CGameSceneNode.m_pOwner));
			if (owner && owner != arms) {
				char path[260] = {};
				CosmeticReadEntityModelPath(owner, path, sizeof(path));
				// Skip the weapon itself; hit any bone-merged glove/sleeve/watch model.
				if (!ContainsCaseInsensitive(path, "weapons/models/")) {
					if (hide) HideLeftArm(owner, true);
					else RestoreLeftArm(owner);
				}
			}
			child = *(void**)((unsigned char*)child + o.CGameSceneNode.m_pNextSibling);
		}
	} __except (1) {}
}

bool TryClassifyEntity(CEntityInstance* ent, bool& isPawn, const char*& cls) {
	isPawn = false;
	cls = nullptr;
	__try {
		isPawn = ent->IsPlayerPawn();
		if (!isPawn) cls = ent->GetClassName();
		return true;
	} __except (1) {
		return false;
	}
}

} // namespace

bool BowieOgViewmodel_Enabled() { return g_bowieOgEnabled; }

void BowieOgViewmodel_SetEnabled(bool enabled) {
	if (g_bowieOgEnabled == enabled) return;
	g_bowieOgEnabled = enabled;
	MvmDebugLog_LinefAlways("bowie.og", "enabled=%d", enabled ? 1 : 0);
}

void BowieOgViewmodel_RunLateFrame() {
	if (!g_bowieOgEnabled && !g_bowieOgApplied) return;
	const int highest = GetHighestEntityIndex();
	bool appliedAny = false;
	auto processArms = [&](CEntityInstance* ent) {
		if (!ent) return;
		if (g_bowieOgEnabled && HudArmsHoldingBowie(ent)) {
			ApplyToArmsAndAttachments(ent, true);
			appliedAny = true;
		} else if (g_bowieOgApplied) {
			ApplyToArmsAndAttachments(ent, false);
		}
	};
	// C_CS2HudModelArms is client-only and commonly has a 0x4000+ entity index, so resolve it from
	// player pawns via m_hHudModelArms (HudArmsForPawn) as well as any low-index arms entities.
	std::unordered_set<void*> seen;
	for (int i = 1; i <= highest; ++i) {
		CEntityInstance* ent = CosmeticEntFromIndex(i);
		if (!ent) continue;
		bool isPawn = false;
		const char* cls = nullptr;
		if (!TryClassifyEntity(ent, isPawn, cls)) continue;
		if (isPawn) {
			if (unsigned char* arms = HudArmsForPawn((unsigned char*)ent)) {
				if (seen.insert(arms).second) processArms((CEntityInstance*)arms);
			}
		} else if (cls && (std::strstr(cls, "HudModelArms") != nullptr || std::strstr(cls, "hudmodel_arms") != nullptr)) {
			if (seen.insert(ent).second) processArms(ent);
		}
	}
	if (!appliedAny) g_savedLeft.clear();
	g_bowieOgApplied = appliedAny;
}

} // namespace Filmmaker
