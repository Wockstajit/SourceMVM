#define NOMINMAX
#include "ActorAnimations.h"
#include "ActorLegsMath.h"

#include "../Environment/MapCollisionGrid.h"
#include "../Movie/ModelPoseAccess.h"
#include "../Debug/MvmDebugLog.h"
#include "../Platform/AtomicFile.h"
#include "../Platform/JsonBuilder.h"
#include "../Platform/TextEncoding.h"
#include "../../ClientEntitySystem.h"
#include "../../MirvTime.h"
#include "../../SchemaSystem.h"
#include "../../hlaeFolder.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"
#include "../../../Shared/binutils.h"

#include <Windows.h>
#include "../../../Deps/release/Detours/src/detours.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

extern SOURCESDK::CS2::ISource2EngineToClient *g_pEngineToClient;

namespace Filmmaker::ActorAnim {
namespace {

using namespace ModelPoseAccess;

constexpr int kClientOnlyBase = 0x4000;
constexpr int kMaxHandleIndex = 0x8000;
constexpr ptrdiff_t kLocalPose = 0x18;
constexpr ptrdiff_t kLocalPoseCopy = 0x48;
constexpr ptrdiff_t kWorldPose = 0x80;
constexpr size_t kBoneStride = 32;
constexpr double kPreviewLoopHold = 0.45;
constexpr float kWeaponDrop = 4000.f;

struct SkeletonMap {
	const void *model = nullptr;
	int count = 0;
	int wpnBone = -1;
	int pelvis = -1;
	int ball[2] = {-1, -1};
	int parents[kMaxSkeletonBones] = {};
	int boneToCore[kMaxSkeletonBones] = {};
	bool weaponBone[kMaxSkeletonBones] = {};
	bool twistBone[kMaxSkeletonBones] = {};
	bool valid = false;
};

struct RestCache {
	uint64_t appliedGen = 0;
	uint32_t lastWeaponHandle = 0xffffffffu;
	double weaponSwitchUntil = -1.0; // game seconds
	double lastArmUpdate = -1.0;
	float nativeArmBlend = 0.f;
	WeaponHoldPose grip;
	const void *model = nullptr;
	Pose restLocal[kMaxSkeletonBones];
	Pose restWorld[kMaxSkeletonBones];
	bool ready = false;
};

struct ActiveTarget {
	CEntityInstance *ent = nullptr;
	uint64_t cacheKey = 0;
	SampledPose sample;
	bool applyRootXY = false;
	bool hideWeapon = false;
	float turn = 0.f;            // radians about the model's upright (the UI's preview)
	float legsWeight = 0.f;      // Alyx legs laid over the pose; 0 leaves it alone
	LegsState legs;
	double clock = 0.0;          // game seconds
	uint64_t evalGen = 0;
};

constexpr uint64_t kLocalKey = 0x10CA1ULL;

// One character's walking, kept from frame to frame.
struct WalkerEntry {
	LegsState legs;
	bool upperOnly = false;      // a clip that stays put is on the upper body while the legs walk
	uint64_t seenFrame = 0;
};

struct PerformerEntry {
	uint64_t steamId = 0;
	int controllerSlot = -1;
	int delayTicks = 0;
	bool placedActor = false;
	std::vector<Cue> cues;
};

struct MappedPackFile {
	HANDLE file = INVALID_HANDLE_VALUE;
	HANDLE mapping = nullptr;
	const uint8_t *view = nullptr;
	size_t size = 0;

	MappedPackFile() = default;
	MappedPackFile(const MappedPackFile &) = delete;
	MappedPackFile &operator=(const MappedPackFile &) = delete;
	MappedPackFile(MappedPackFile &&o) noexcept
	    : file(o.file), mapping(o.mapping), view(o.view), size(o.size) {
		o.file = INVALID_HANDLE_VALUE;
		o.mapping = nullptr;
		o.view = nullptr;
		o.size = 0;
	}
	MappedPackFile &operator=(MappedPackFile &&o) noexcept {
		if (this != &o) {
			Close();
			file = o.file;
			mapping = o.mapping;
			view = o.view;
			size = o.size;
			o.file = INVALID_HANDLE_VALUE;
			o.mapping = nullptr;
			o.view = nullptr;
			o.size = 0;
		}
		return *this;
	}
	~MappedPackFile() { Close(); }

	void Close() {
		if (view) { UnmapViewOfFile(view); view = nullptr; }
		if (mapping) { CloseHandle(mapping); mapping = nullptr; }
		if (file != INVALID_HANDLE_VALUE) { CloseHandle(file); file = INVALID_HANDLE_VALUE; }
		size = 0;
	}

	bool OpenReadOnly(const std::filesystem::path &path) {
		Close();
		HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
		                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile == INVALID_HANDLE_VALUE) return false;
		LARGE_INTEGER li{};
		if (!GetFileSizeEx(hFile, &li) || li.QuadPart <= 0 || li.QuadPart > (1LL << 31)) {
			CloseHandle(hFile);
			return false;
		}
		HANDLE hMap = CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
		if (!hMap) {
			CloseHandle(hFile);
			return false;
		}
		const void *p = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
		if (!p) {
			CloseHandle(hMap);
			CloseHandle(hFile);
			return false;
		}
		file = hFile;
		mapping = hMap;
		view = static_cast<const uint8_t *>(p);
		size = static_cast<size_t>(li.QuadPart);
		return true;
	}
};

struct LoadedPack {
	MappedPackFile map;
	Library lib;
	GaitLibrary gaits;
	bool gaitsBuilt = false;
};

struct RuntimeState {
	std::recursive_mutex mutex;
	std::mutex targetMutex;
	std::mutex poseMutex;
	bool loadAttempted = false;
	MappedPackFile packMap; // must outlive `lib` (zero-copy clip frame views point into `packMap.view`)
	Library lib;

	// Local player live playback / preview
	bool localActive = false;
	bool localHasMovedYet = false;
	Cue localCue;
	double localStart = 0.0;     // g.clock when it began
	bool haveLastLocalPose = false;
	SampledPose lastLocalPose;
	bool localXfadeActive = false;
	SampledPose localXfadeFrom;
	double localXfadeStart = 0.0;
	float localXfadeDur = 0.18f;
	// A stance clip (idle, crouch) on the player is a stance of the legs: CS2 keeps the gun on the aim.
	LegPose stance;
	float stanceWeight = 0.f;

	// Game seconds that only go forward, so that clips and steps follow slow motion, pause and a movie
	// render's own frame rate.
	double clock = 0.0;
	float lastCurtime = -1.f;
	float clockDt = 0.f;

	// Alyx walking
	bool legsOn = false;
	std::map<uint64_t, WalkerEntry> walkers;

	// Live multi-actor Bot Takes performers
	bool sceneRunning = false;
	double sceneElapsedSec = 0.0;
	std::map<uint64_t, PerformerEntry> performers;

	// 3D Animation Picker preview
	bool previewActive = false;
	std::string previewClip;
	float previewSpeed = 1.0f;
	bool previewLoop = true;
	float previewStartTime = 0.0f;
	float previewDuration = 0.0f;
	ULONGLONG previewStartMs = 0;
	float previewTurn = 0.0f;
	double previewHold = -1.0;

	// Demo companion playback
	bool companionLoaded = false;
	std::string companionDemo;
	CompanionSequence companion;
	std::string lastAutoDemo;

	// Active pose targets consumed by the CalcWorldSpaceBones detour (shared immutable snapshot)
	std::shared_ptr<const std::vector<ActiveTarget>> activeTargets;
	uint64_t evalGen = 0;
	bool ranLateThisFrame = false;
	int postReassertCount = 0;

	// Skeleton & rest pose caches (guarded by poseMutex)
	std::map<const void *, SkeletonMap> skeletons;
	std::map<uint64_t, RestCache> restByKey;

	// Preview pawn cache (re-scanned every 30 frames like DeathAnimPreview)
	int previewPawns[16] = {};
	int previewPawnCount = 0;
	float localSpeed = 0.f;      // inches/s, from the server pawn
	uint8_t localEquippedWeapon = 0xFF; // WeaponClass from server pawn's active weapon
	double localSyncTime = 0.0;  // clip time that advances with the speed the player really moves at
	uint64_t frame = 0;
	uint64_t writes = 0;
} g;

// The directional clips, measured for blending. Filled where the pack is read, before anyone sees the pack.
GaitLibrary g_gaits;

// Lock-free fast-path atomics for hot engine hooks (CalcWorldSpaceBones, RunLateFrame, SetLegs, SetSceneElapsed).
std::atomic<uint64_t> g_activeEntMask{0};
std::atomic<bool> g_mightHaveWork{false};
std::atomic<bool> g_localActiveAtomic{false};
std::atomic<bool> g_legsAtomic{false};
std::atomic<bool> g_sceneRunningAtomic{false};

inline uint64_t EntHashBit(const void *p) {
	uintptr_t v = reinterpret_cast<uintptr_t>(p);
	v ^= v >> 17;
	v *= 0xbf58476d1ce4e5b9ULL;
	v ^= v >> 31;
	return (1ULL << (v & 63u)) | (1ULL << ((v >> 6) & 63u));
}

uint64_t ComputeEntMask(const std::vector<ActiveTarget> &targets) {
	uint64_t mask = 0;
	for (const ActiveTarget &t : targets) {
		if (t.ent && ((t.sample.active && t.sample.weight > 1e-4f) || t.legsWeight > 1e-4f))
			mask |= EntHashBit(t.ent);
	}
	return mask;
}

void RefreshMightHaveWork() {
	g_localActiveAtomic.store(g.localActive, std::memory_order_release);
	const bool any = g.previewActive || g.localActive || g.stanceWeight > 0.f ||
	                 (g.sceneRunning && !g.performers.empty()) ||
	                 (g.companionLoaded && !g.companion.actors.empty()) || g.legsOn;
	g_mightHaveWork.store(any, std::memory_order_release);
}

bool NameEquals(const char *a, const char *b) {
	for (; *a && *b; ++a, ++b) {
		char x = *a, y = *b;
		if (x >= 'A' && x <= 'Z') x = char(x - 'A' + 'a');
		if (y >= 'A' && y <= 'Z') y = char(y - 'A' + 'a');
		if (x != y) return false;
	}
	return *a == *b;
}

CEntityInstance *WideResolve(int index) {
	if (index < 0 || index >= kMaxHandleIndex || !g_pEntityList || !*g_pEntityList || !g_GetEntityFromIndex)
		return nullptr;
	__try { return (CEntityInstance *)g_GetEntityFromIndex(*g_pEntityList, index); }
	__except (1) { return nullptr; }
}

bool IsPreviewPawn(CEntityInstance *e) {
	if (!e) return false;
	__try {
		const char *cls = e->GetClassName();
		return cls && std::strstr(cls, "previewplayer") != nullptr;
	} __except (1) { return false; }
}

bool ReadSkeletonRaw(const void *model, SkeletonMap &sk) {
	const char *const *names = nullptr;
	const int16_t *parents = nullptr;
	if (!ReadTablePointers(model, names, parents)) return false;
	int n = 0;
	int coreFound = 0;
	sk.wpnBone = -1;
	for (; n < kMaxSkeletonBones; ++n) {
		char name[64];
		int parent = 0;
		if (!ReadBoneEntry(names, parents, n, name, sizeof(name), parent)) break;
		if (parent >= n || parent < -1) break;
		sk.parents[n] = parent;
		sk.boneToCore[n] = -1;
		if (NameEquals(name, "wpn")) sk.wpnBone = n;
		else if (sk.wpnBone < 0 && NameEquals(name, "weapon_hand_R")) sk.wpnBone = n;
		sk.weaponBone[n] = NameEquals(name, "wpn") || NameEquals(name, "wpnPivot") ||
		                   ((name[0] == 'w' || name[0] == 'W') && _strnicmp(name, "weapon", 6) == 0);
		sk.twistBone[n] = (std::strstr(name, "TWIST") != nullptr || std::strstr(name, "twist") != nullptr);
		if (NameEquals(name, "ball_L")) sk.ball[0] = n;
		else if (NameEquals(name, "ball_R")) sk.ball[1] = n;
		for (int c = 0; c < kCoreBones; ++c) {
			if (!g.lib.boneNames[c].empty() && NameEquals(name, g.lib.boneNames[c].c_str())) {
				if (c == 0) sk.pelvis = n;
				sk.boneToCore[n] = c;
				++coreFound;
				break;
			}
		}
	}
	sk.count = n;
	sk.valid = (n >= kCoreBones && coreFound >= 15);
	return sk.valid;
}

const SkeletonMap *SkeletonOf(const void *model) {
	if (g.lib.boneNames[0].empty()) return nullptr;
	auto it = g.skeletons.find(model);
	if (it != g.skeletons.end()) return it->second.valid ? &it->second : nullptr;
	SkeletonMap &sk = g.skeletons[model];
	sk.model = model;
	if (!ReadSkeletonRaw(model, sk)) { sk.valid = false; return nullptr; }
	return &sk;
}

bool ReadPoseBuffer(unsigned char *ms, ptrdiff_t off, int count, Pose *out) {
	__try {
		const unsigned char *arr = *(const unsigned char **)(ms + off);
		if ((uintptr_t)arr < 0x10000) return false;
		for (int b = 0; b < count; ++b) {
			const float *r = (const float *)(arr + b * kBoneStride);
			for (int k = 0; k < 3; ++k) out[b].p[k] = r[k];
			for (int k = 0; k < 4; ++k) out[b].q[k] = r[4 + k];
		}
		return true;
	} __except (1) { return false; }
}

// Test switches, set with `mirv_filmmaker takes anim dbg`: bit 1 skips the world-pose write, bit 2 the
// second local copy, bit 64 logs where the feet really are. g_dbgMod/g_dbgK pose only every Nth late-frame call.
int g_dbgMask = 0, g_dbgMod = 1, g_dbgK = 0;

bool WritePoseBuffers(unsigned char *ms, int count, const Pose *localIn, const Pose *worldIn) {
	__try {
		if (localIn) {
			for (ptrdiff_t off : {kLocalPose, kLocalPoseCopy}) {
				if (off == kLocalPoseCopy && (g_dbgMask & 2)) continue;
				unsigned char *arr = *(unsigned char **)(ms + off);
				if ((uintptr_t)arr < 0x10000) return false;
				for (int b = 0; b < count; ++b) {
					float *r = (float *)(arr + b * kBoneStride);
					for (int k = 0; k < 3; ++k) r[k] = localIn[b].p[k];
					r[3] = 1.0f;
					for (int k = 0; k < 4; ++k) r[4 + k] = localIn[b].q[k];
				}
			}
		}
		if (worldIn && !(g_dbgMask & 1)) {
			unsigned char *warr = *(unsigned char **)(ms + kWorldPose);
			if ((uintptr_t)warr < 0x10000) return false;
			for (int b = 0; b < count; ++b) {
				float *r = (float *)(warr + b * kBoneStride);
				for (int k = 0; k < 3; ++k) r[k] = worldIn[b].p[k];
				r[3] = 1.0f;
				for (int k = 0; k < 4; ++k) r[4 + k] = worldIn[b].q[k];
			}
		}
		return true;
	} __except (1) { return false; }
}

bool ExtractWorldTransform(CEntityInstance *ent, Pose &xform) {
	const auto &o = g_clientDllOffsets;
	if (!ent || !o.C_BaseEntity.m_pGameSceneNode || !o.CGameSceneNode.m_nodeToWorld) return false;
	__try {
		unsigned char *node = *(unsigned char **)((unsigned char *)ent + o.C_BaseEntity.m_pGameSceneNode);
		if ((uintptr_t)node < 0x10000) return false;
		const float *x = (const float *)(node + o.CGameSceneNode.m_nodeToWorld);
		const float qn2 = x[4] * x[4] + x[5] * x[5] + x[6] * x[6] + x[7] * x[7];
		if (!std::isfinite(x[0]) || !std::isfinite(x[1]) || !std::isfinite(x[2]) || qn2 <= 0.5f || qn2 >= 2.0f)
			return false;
		for (int k = 0; k < 3; ++k) xform.p[k] = x[k];
		for (int k = 0; k < 4; ++k) xform.q[k] = x[4 + k];
		QuatNorm(xform.q, xform.q);
		return true;
	} __except (1) { return false; }
}

static bool ReadEyeYawDeg(CEntityInstance *ent, float &outYawDeg) {
	const ptrdiff_t off = g_clientDllOffsets.C_CSPlayerPawn.m_angEyeAngles;
	if (!ent || !off) return false;
	__try {
		const float *ang = reinterpret_cast<const float *>(reinterpret_cast<const unsigned char *>(ent) + off);
		if (!std::isfinite(ang[1])) return false;
		outYawDeg = ang[1];
		return true;
	} __except (1) { return false; }
}

static uint8_t ClassifyClientWeaponName(const char *cls) {
	if (!cls || !cls[0]) return 0xFF;
	if (std::strcmp(cls, "weapon_glock") == 0 || std::strcmp(cls, "weapon_hkp2000") == 0 ||
	    std::strcmp(cls, "weapon_usp_silencer") == 0 || std::strcmp(cls, "weapon_p250") == 0 ||
	    std::strcmp(cls, "weapon_elite") == 0 || std::strcmp(cls, "weapon_fiveseven") == 0 ||
	    std::strcmp(cls, "weapon_tec9") == 0 || std::strcmp(cls, "weapon_cz75a") == 0 ||
	    std::strcmp(cls, "weapon_deagle") == 0 || std::strcmp(cls, "weapon_revolver") == 0)
		return uint8_t(WeaponClass::Pistol);
	if (std::strcmp(cls, "weapon_hegrenade") == 0 || std::strcmp(cls, "weapon_flashbang") == 0 ||
	    std::strcmp(cls, "weapon_smokegrenade") == 0 || std::strcmp(cls, "weapon_molotov") == 0 ||
	    std::strcmp(cls, "weapon_incgrenade") == 0 || std::strcmp(cls, "weapon_decoy") == 0 ||
	    std::strstr(cls, "knife") != nullptr || std::strcmp(cls, "weapon_bayonet") == 0 || // weapon_knife_t and the skinned ones too
	    std::strcmp(cls, "weapon_c4") == 0 || std::strcmp(cls, "weapon_taser") == 0)
		return uint8_t(WeaponClass::Grenade);
	if (std::strncmp(cls, "weapon_", 7) == 0) return uint8_t(WeaponClass::Rifle);
	return 0xFF;
}

static void ReadClientWeaponState(CEntityInstance *pawn, uint32_t &outHandle, uint8_t &outClass, bool &outInReload) {
	outHandle = 0xffffffffu;
	outClass = 0xFF;
	outInReload = false;
	const auto &o = g_clientDllOffsets;
	if (!pawn || !o.C_BasePlayerPawn.m_pWeaponServices || !o.CPlayer_WeaponServices.m_hActiveWeapon) return;
	__try {
		const unsigned char *ws =
		    *(const unsigned char *const *)((const unsigned char *)pawn + o.C_BasePlayerPawn.m_pWeaponServices);
		if ((uintptr_t)ws < 0x10000) return;
		const uint32_t h = *(const uint32_t *)(ws + o.CPlayer_WeaponServices.m_hActiveWeapon);
		outHandle = h;
		if (h == 0xffffffffu || h == 0) return;
		CEntityInstance *wpn = WideResolve(int(h & 0x7fffu));
		if (!wpn) return;
		outClass = ClassifyClientWeaponName(wpn->GetClassName());
		if (o.C_CSWeaponBase.m_bInReload) {
			outInReload = *(const uint8_t *)((const unsigned char *)wpn + o.C_CSWeaponBase.m_bInReload) != 0;
		}
	} __except (1) {}
}

bool ApplyPoseToSkeletonInstance(CEntityInstance *ent, const ActiveTarget &at, RestCache &rc, bool forceWriteLocal) {
	const SampledPose &sample = at.sample;
	const bool posed = sample.active && sample.weight > 1e-4f;
	if (!ent || (!posed && at.legsWeight <= 1e-4f) || !g.lib.hasBind) return false;
	unsigned char *ms = ModelStateOf(ent);
	const void *model = ModelOf(ms);
	if (!ms || !model) return false;
	const SkeletonMap *sk = SkeletonOf(model);
	if (!sk) return false;

	Pose liveLocal[kMaxSkeletonBones];
	if (!ReadPoseBuffer(ms, kLocalPose, sk->count, liveLocal)) return false;

	if (!rc.ready || rc.model != model) {
		rc.model = model;
		rc.grip = WeaponHoldPose{};
		rc.appliedGen = 0;
		for (int i = 0; i < sk->count; ++i) {
			rc.restLocal[i] = liveLocal[i];
			const int p = sk->parents[i];
			if (p >= 0 && p < i) ComposePose(rc.restWorld[p], rc.restLocal[i], rc.restWorld[i]);
			else rc.restWorld[i] = rc.restLocal[i];
		}
		rc.ready = true;
	}

	const double now = at.clock;
	const float dtArm = rc.lastArmUpdate >= 0.0 ? std::clamp(float(now - rc.lastArmUpdate), 0.f, 0.1f) : 0.016f;
	rc.lastArmUpdate = now;
	uint32_t curWpnH = 0xffffffffu;
	uint8_t curWpnCls = 0xFF;
	bool inReload = false;
	ReadClientWeaponState(ent, curWpnH, curWpnCls, inReload);
	if (rc.lastWeaponHandle != 0xffffffffu && curWpnH != rc.lastWeaponHandle) {
		rc.weaponSwitchUntil = now + 0.95;
		rc.grip.valid = false;
	}
	rc.lastWeaponHandle = curWpnH;
	const bool wantNativeArms = !at.hideWeapon && (inReload || now < rc.weaponSwitchUntil);
	const float armTarget = wantNativeArms ? 1.f : 0.f;
	const float armRate = wantNativeArms ? 12.f : 4.5f;
	if (rc.nativeArmBlend < armTarget) rc.nativeArmBlend = std::min(armTarget, rc.nativeArmBlend + armRate * dtArm);
	else if (rc.nativeArmBlend > armTarget) rc.nativeArmBlend = std::max(armTarget, rc.nativeArmBlend - armRate * dtArm);

	if (posed && !at.hideWeapon && sk->wpnBone >= 0) {
		Pose freshWorld[kMaxSkeletonBones];
		int handLIdx = -1, handRIdx = -1;
		for (int i = 0; i < sk->count; ++i) {
			const int p = sk->parents[i];
			if (p >= 0 && p < i) ComposePose(freshWorld[p], liveLocal[i], freshWorld[i]);
			else freshWorld[i] = liveLocal[i];
			if (sk->boneToCore[i] == kCoreHandL) handLIdx = i;
			else if (sk->boneToCore[i] == kCoreHandR) handRIdx = i;
		}
		if (handRIdx >= 0) {
			auto dist3 = [](const float a[3], const float b[3]) {
				const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
				return std::sqrt(dx * dx + dy * dy + dz * dz);
			};
			const float dRW = dist3(freshWorld[handRIdx].p, freshWorld[sk->wpnBone].p);
			if (dRW < 24.f) {
				WeaponHoldPose gpose;
				gpose.valid = true;
				gpose.twoHanded = false;
				gpose.isMoving = at.legs.Speed() > 8.f;
				gpose.nativeArmBlend = rc.nativeArmBlend;
				gpose.equippedWeaponClass = (curWpnCls != 0xFF) ? curWpnCls
				                                                : ((at.cacheKey == kLocalKey) ? g.localEquippedWeapon : 0xFF);
				gpose.wpnBone = sk->wpnBone;
				gpose.twistBones = sk->twistBone;
				LocalFromWorld(freshWorld[handRIdx], freshWorld[sk->wpnBone], gpose.handRToWpn);
				if (handLIdx >= 0) {
					LocalFromWorld(freshWorld[sk->wpnBone], freshWorld[handLIdx], gpose.wpnToHandL);
					const float dRL = dist3(freshWorld[handRIdx].p, freshWorld[handLIdx].p);
					const float dLW = dist3(freshWorld[handLIdx].p, freshWorld[sk->wpnBone].p);
					// Require wider hand spacing (>= 6.5") so a cupped two-hand pistol hold isn't mistreated as rifle foregrip.
					gpose.twoHanded = (dRL >= 6.5f && dRL <= 24.f && dLW <= 20.f);
				}
				for (int i = 0; i < sk->count; ++i) {
					const int core = sk->boneToCore[i];
					if (core >= kCoreFingerLStart && core <= kCoreFingerREnd) {
						const int fIdx = core - kCoreFingerLStart;
						gpose.fingerLocal[fIdx] = liveLocal[i];
						gpose.hasFingerLocal[fIdx] = true;
					}
				}
				rc.grip = gpose;
			}
		}
	}

	WeaponHoldPose activeHold = rc.grip;
	activeHold.isMoving = at.legs.Speed() > 8.f;
	activeHold.nativeArmBlend = rc.nativeArmBlend;
	activeHold.equippedWeaponClass = (curWpnCls != 0xFF) ? curWpnCls
	                                                     : ((at.cacheKey == kLocalKey) ? g.localEquippedWeapon : 0xFF);
	activeHold.wpnBone = sk->wpnBone;
	activeHold.twistBones = sk->twistBone;

	Pose workLocal[kMaxSkeletonBones];
	for (int i = 0; i < sk->count; ++i) workLocal[i] = liveLocal[i];
	Pose outWorld[kMaxSkeletonBones];
	// Without a clip on it the body is CS2's own, rebuilt from the parent-local pose the game just made:
	// the world pose may still hold what was written here for the last frame.
	if (posed) {
		ApplyPoseToSkeleton(sk->count, sk->parents, sk->boneToCore, g.lib.csBind, rc.restLocal,
		                    workLocal, outWorld, sample, at.applyRootXY,
		                    nullptr, nullptr,
		                    (!at.hideWeapon && sk->wpnBone >= 0) ? &activeHold : nullptr);
	} else {
		for (int i = 0; i < sk->count; ++i) {
			const int p = sk->parents[i];
			if (p >= 0 && p < i) ComposePose(outWorld[p], liveLocal[i], outWorld[i]);
			else outWorld[i] = liveLocal[i];
		}
	}
	if (at.legsWeight > 1e-4f) {
		LegsSkeleton ls;
		ls.count = sk->count;
		ls.parents = sk->parents;
		ls.boneToCore = sk->boneToCore;
		ls.weaponBone = sk->weaponBone;
		ls.ball[0] = sk->ball[0];
		ls.ball[1] = sk->ball[1];
		ls.restLocal = rc.restLocal;
		ls.bind = g.lib.csBind;
		ApplyLegsLayer(ls, outWorld, at.legs, at.legsWeight);
	}

	if (at.hideWeapon) {
		for (int i = 0; i < sk->count; ++i)
			if (sk->weaponBone[i]) { workLocal[i].p[2] -= kWeaponDrop; outWorld[i].p[2] -= kWeaponDrop; }
	}

	if (at.turn != 0.f) {
		const float q[4] = {0.f, 0.f, std::sin(at.turn * 0.5f), std::cos(at.turn * 0.5f)};
		const auto turned = [&](Pose &pose) {
			const Pose was = pose;
			QuatRotate(q, was.p, pose.p);
			QuatMul(q, was.q, pose.q);
		};
		for (int i = 0; i < sk->count; ++i) {
			turned(outWorld[i]);
			if (sk->parents[i] < 0) turned(workLocal[i]);
		}
	}

	for (int i = 0; i < sk->count; ++i) {
		const Pose &o = outWorld[i];
		float n2 = 0.f;
		bool ok = true;
		for (int k = 0; k < 3; ++k) ok = ok && std::isfinite(o.p[k]) && std::fabs(o.p[k]) < 1.0e5f;
		for (int k = 0; k < 4; ++k) { ok = ok && std::isfinite(o.q[k]); n2 += o.q[k] * o.q[k]; }
		if (!ok || n2 < 0.5f || n2 > 2.0f) return false;
	}

	Pose xform;
	bool haveXform = ExtractWorldTransform(ent, xform);
	Pose engineWorld[kMaxSkeletonBones];
	if (!haveXform && ReadPoseBuffer(ms, kWorldPose, sk->count, engineWorld)) {
		Pose liveModel[kMaxSkeletonBones];
		for (int i = 0; i < sk->count; ++i) {
			const int p = sk->parents[i];
			if (p >= 0 && p < i) ComposePose(liveModel[p], liveLocal[i], liveModel[i]);
			else liveModel[i] = liveLocal[i];
		}
		float inv[4];
		QuatConj(liveModel[0].q, inv);
		QuatMul(engineWorld[0].q, inv, xform.q);
		QuatNorm(xform.q, xform.q);
		float rp[3];
		QuatRotate(xform.q, liveModel[0].p, rp);
		for (int k = 0; k < 3; ++k) xform.p[k] = engineWorld[0].p[k] - rp[k];
		haveXform = true;
	}

	Pose outGlobal[kMaxSkeletonBones];
	if (haveXform) {
		// A full-body clip on the player faces where the player looks. CS2's body turns after the aim, and
		// Alyx legs already walk in the body's own frame.
		if (at.cacheKey == kLocalKey && posed && !sample.upperBodyOnly && at.legsWeight < 0.5f) {
			float eyeYawDeg = 0.f;
			if (ReadEyeYawDeg(ent, eyeYawDeg)) {
				const float qx = xform.q[0], qy = xform.q[1], qz = xform.q[2], qw = xform.q[3];
				const float xformYaw = std::atan2(2.f * (qw * qz + qx * qy), 1.f - 2.f * (qy * qy + qz * qz));
				const float targetYaw = eyeYawDeg * 0.017453292519943295f;
				float dYaw = std::fmod(targetYaw - xformYaw, 6.283185307179586f);
				if (dYaw > 3.141592653589793f) dYaw -= 6.283185307179586f;
				if (dYaw < -3.141592653589793f) dYaw += 6.283185307179586f;
				dYaw *= sample.weight * (1.f - 2.f * at.legsWeight);
				const float qYaw[4] = {0.f, 0.f, std::sin(dYaw * 0.5f), std::cos(dYaw * 0.5f)};
				float aligned[4];
				QuatMul(qYaw, xform.q, aligned);
				QuatNorm(aligned, xform.q);
			}
		}
		for (int i = 0; i < sk->count; ++i) {
			float rp[3];
			QuatRotate(xform.q, outWorld[i].p, rp);
			for (int k = 0; k < 3; ++k) outGlobal[i].p[k] = xform.p[k] + rp[k];
			QuatMul(xform.q, outWorld[i].q, outGlobal[i].q);
			QuatNorm(outGlobal[i].q, outGlobal[i].q);
		}
	}

	const Pose *localWrite = (forceWriteLocal || !haveXform) ? workLocal : nullptr;
	if (!WritePoseBuffers(ms, sk->count, localWrite, haveXform ? outGlobal : nullptr)) return false;
	if ((g_dbgMask & 64) && haveXform && rc.appliedGen != at.evalGen && at.legsWeight > 0.f && MvmDebugLog_Active()) {
		int an[2] = {-1, -1};
		for (int i = 0; i < sk->count; ++i) {
			if (sk->boneToCore[i] == kCoreAnkleL) an[0] = i;
			if (sk->boneToCore[i] == kCoreAnkleR) an[1] = i;
		}
		if (an[0] >= 0 && an[1] >= 0 && sk->ball[0] >= 0 && sk->ball[1] >= 0 && sk->pelvis >= 0) {
			const float *a = outGlobal[an[0]].p, *b = outGlobal[an[1]].p, *c = outGlobal[sk->ball[0]].p, *d = outGlobal[sk->ball[1]].p;
			MvmDebugLog_Linef("actoranim.feet", "%llx %.4f %.2f %.2f %.2f | %.2f | %.2f %.2f %.2f | %.2f %.2f %.2f | %.2f %.2f %.2f | %.2f %.2f %.2f | %d%d %.2f %.0f",
			                  (unsigned long long)at.cacheKey, at.clock, xform.p[0], xform.p[1], xform.p[2], outGlobal[sk->pelvis].p[2],
			                  a[0], a[1], a[2], b[0], b[1], b[2], c[0], c[1], c[2], d[0], d[1], d[2],
			                  at.legs.foot[0].held ? 1 : 0, at.legs.foot[1].held ? 1 : 0, at.legsWeight, at.legs.Speed());
		}
	}
	rc.appliedGen = at.evalGen;
	++g.writes;
	return true;
}

using CalcWorldSpaceBones_t = void(__fastcall *)(void *skel, uint32_t boneMask);
using InvalidateWorldBones_t = void(__fastcall *)(void *skel);

void **g_skelVtable = nullptr;
CalcWorldSpaceBones_t g_origCalcWorldSpaceBones = nullptr;
InvalidateWorldBones_t g_fnInvalidateWorldBones = nullptr;
ptrdiff_t g_worldMaskOff = 0x458;
bool g_boneHookAttempted = false;
bool g_boneHookOk = false;

uint32_t SafeReadU32(const void *base, ptrdiff_t off) {
	if (!base) return 0;
	__try { return *reinterpret_cast<const uint32_t *>(static_cast<const unsigned char *>(base) + off); }
	__except (1) { return 0; }
}

CEntityInstance *SafeReadOwner(const void *node) {
	const ptrdiff_t off = g_clientDllOffsets.CGameSceneNode.m_pOwner;
	if (!node || !off) return nullptr;
	__try { return *reinterpret_cast<CEntityInstance *const *>(static_cast<const unsigned char *>(node) + off); }
	__except (1) { return nullptr; }
}

void *SafeReadSkeletonNode(CEntityInstance *ent) {
	const auto &o = g_clientDllOffsets.ModelChain;
	if (!ent || !o.m_CBodyComponent || !o.m_skeletonInstance) return nullptr;
	__try {
		unsigned char *body = *reinterpret_cast<unsigned char *const *>(reinterpret_cast<const unsigned char *>(ent) + o.m_CBodyComponent);
		if ((uintptr_t)body < 0x10000) return nullptr;
		return body + o.m_skeletonInstance;
	} __except (1) { return nullptr; }
}

bool SafeVtableEquals(const void *obj, const void *const *vt) {
	if (!obj || !vt) return false;
	__try { return *reinterpret_cast<const void *const *const *>(obj) == vt; }
	__except (1) { return false; }
}

void SafeInvalidateSkel(void *node) {
	if (!node || !g_fnInvalidateWorldBones) return;
	__try { g_fnInvalidateWorldBones(node); }
	__except (1) {}
}

void InvalidateSkeletonAndWeaponChildren(CEntityInstance *pawn) {
	if (!g_boneHookOk || !g_fnInvalidateWorldBones || !pawn) return;
	if (void *skelNode = SafeReadSkeletonNode(pawn)) {
		if (SafeVtableEquals(skelNode, g_skelVtable)) SafeInvalidateSkel(skelNode);
	}
	const auto &o = g_clientDllOffsets;
	if (!o.C_BaseEntity.m_pGameSceneNode || !o.CGameSceneNode.m_pChild || !o.CGameSceneNode.m_pNextSibling || !o.CGameSceneNode.m_pOwner)
		return;
	__try {
		unsigned char *node = *(unsigned char **)((unsigned char *)pawn + o.C_BaseEntity.m_pGameSceneNode);
		if ((uintptr_t)node < 0x10000) return;
		unsigned char *child = *(unsigned char **)(node + o.CGameSceneNode.m_pChild);
		for (int guard = 0; (uintptr_t)child >= 0x10000 && guard < 32;
		     child = *(unsigned char **)(child + o.CGameSceneNode.m_pNextSibling), ++guard) {
			CEntityInstance *owner = *(CEntityInstance **)(child + o.CGameSceneNode.m_pOwner);
			if (!owner) continue;
			const char *cls = owner->GetClassName();
			if (cls && std::strncmp(cls, "weapon_", 7) == 0) {
				if (void *wSkel = SafeReadSkeletonNode(owner)) {
					if (SafeVtableEquals(wSkel, g_skelVtable)) SafeInvalidateSkel(wSkel);
				}
			}
		}
	} __except (1) {}
}

void __fastcall New_CalcWorldSpaceBones(void *skel, uint32_t boneMask) {
	const uint64_t mask = g_activeEntMask.load(std::memory_order_acquire);
	if (mask == 0) {
		g_origCalcWorldSpaceBones(skel, boneMask);
		return;
	}
	CEntityInstance *owner = SafeReadOwner(skel);
	if (!owner) {
		g_origCalcWorldSpaceBones(skel, boneMask);
		return;
	}
	const uint64_t bits = EntHashBit(owner);
	if ((mask & bits) != bits) {
		g_origCalcWorldSpaceBones(skel, boneMask);
		return;
	}

	const uint32_t beforeMask = SafeReadU32(skel, g_worldMaskOff);
	g_origCalcWorldSpaceBones(skel, boneMask);

	std::shared_ptr<const std::vector<ActiveTarget>> snap;
	{
		std::lock_guard<std::mutex> tlk(g.targetMutex);
		snap = g.activeTargets;
	}
	if (!snap) return;

	const ActiveTarget *target = nullptr;
	for (const ActiveTarget &t : *snap) {
		if (t.ent == owner) {
			target = &t;
			break;
		}
	}
	if (!target || ((!target->sample.active || target->sample.weight <= 1e-4f) && target->legsWeight <= 1e-4f)) return;

	const uint32_t req = boneMask & 0xfffffu;
	const bool rebuilt = (beforeMask & req) != req;

	std::lock_guard<std::mutex> plk(g.poseMutex);
	RestCache &rc = g.restByKey[target->cacheKey];
	if (!rebuilt && rc.appliedGen == target->evalGen) return;
	ApplyPoseToSkeletonInstance(owner, *target, rc, false);
}

bool ResolveBoneHookTargets(HMODULE clientDll, void **&outVtable, CalcWorldSpaceBones_t &outCalc,
                            InvalidateWorldBones_t &outInv, ptrdiff_t &outMaskOff) {
	outVtable = nullptr;
	outCalc = nullptr;
	outInv = nullptr;
	outMaskOff = 0x458;
	__try {
		void **vt = (void **)Afx::BinUtils::FindClassVtable(clientDll, ".?AVCSkeletonInstance@@", 0, 0x0);
		if (!vt) return false;
		const uint8_t *slot18 = reinterpret_cast<const uint8_t *>(vt[18]);
		const uint8_t *slot33 = reinterpret_cast<const uint8_t *>(vt[33]);
		if (!slot18 || !slot33) return false;

		for (int i = 0; i + 9 < 32; ++i) {
			if (slot18[i] == 0xC7 && slot18[i + 1] == 0x81) {
				uint32_t off = 0, val = 1;
				std::memcpy(&off, slot18 + i + 2, 4);
				std::memcpy(&val, slot18 + i + 6, 4);
				if (off >= 0x200 && off <= 0x800 && val == 0) {
					outMaskOff = ptrdiff_t(off);
					break;
				}
			}
		}

		uintptr_t calcAddr = 0;
		for (int i = 0; i + 8 < 0x180; ++i) {
			if (slot33[i] == 0xC1 && slot33[i + 1] == 0xE2 && slot33[i + 2] == 0x0A && slot33[i + 3] == 0xE8) {
				int32_t rel = 0;
				std::memcpy(&rel, slot33 + i + 4, 4);
				calcAddr = reinterpret_cast<uintptr_t>(slot33 + i + 8 + rel);
				break;
			}
		}
		if (!calcAddr) return false;
		outVtable = vt;
		outInv = reinterpret_cast<InvalidateWorldBones_t>(vt[18]);
		outCalc = reinterpret_cast<CalcWorldSpaceBones_t>(calcAddr);
		return true;
	} __except (1) { return false; }
}

bool EnsureBoneHook() {
	if (g_boneHookAttempted) return g_boneHookOk;
	g_boneHookAttempted = true;
	HMODULE clientDll = GetModuleHandleA("client.dll");
	if (!clientDll) return false;
	void **vt = nullptr;
	CalcWorldSpaceBones_t calcFn = nullptr;
	InvalidateWorldBones_t invFn = nullptr;
	ptrdiff_t maskOff = 0x458;
	if (!ResolveBoneHookTargets(clientDll, vt, calcFn, invFn, maskOff)) return false;

	g_skelVtable = vt;
	g_fnInvalidateWorldBones = invFn;
	g_worldMaskOff = maskOff;
	g_origCalcWorldSpaceBones = calcFn;
	DetourTransactionBegin();
	DetourUpdateThread(GetCurrentThread());
	DetourAttach(&(PVOID &)g_origCalcWorldSpaceBones, New_CalcWorldSpaceBones);
	if (NO_ERROR == DetourTransactionCommit()) {
		g_boneHookOk = true;
		if (MvmDebugLog_Active())
			MvmDebugLog_LinefAlways("actoranim", "CalcWorldSpaceBones hook installed (maskOff=0x%tx)", g_worldMaskOff);
	}
	return g_boneHookOk;
}

std::filesystem::path CompanionDir() {
	wchar_t appData[MAX_PATH] = {};
	if (GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH))
		return std::filesystem::path(appData) / L"HLAE" / L"source_mvm" / L"takes" / L"demo_companion";
	return std::filesystem::path(GetHlaeFolderW()) / L"takes" / L"demo_companion";
}

// UTF-8 in and out. A path built from the narrow string would read it in the system code page, which
// throws for a Chinese, Japanese or Korean name.
std::string NormalizeDemoStem(const std::string &name) {
	std::string stem = WideToUtf8(std::filesystem::path(Utf8ToWide(name)).stem().wstring());
	std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) { return char(std::tolower(c)); });
	return stem;
}

bool ReadSteamAndPawn(CEntityInstance *ctrl, uint64_t &steamId, CEntityInstance *&pawn) {
	steamId = 0;
	pawn = nullptr;
	const auto &o = g_clientDllOffsets;
	if (!ctrl || !o.CBasePlayerController.m_steamID) return false;
	__try {
		if (!ctrl->IsPlayerController()) return false;
		steamId = *(const uint64_t *)((const unsigned char *)ctrl + o.CBasePlayerController.m_steamID);
		uint32_t handle = 0xffffffffu;
		if (o.CCSPlayerController.m_hPlayerPawn)
			handle = *(const uint32_t *)((const unsigned char *)ctrl + o.CCSPlayerController.m_hPlayerPawn);
		if ((handle == 0xffffffffu || handle == 0) && o.CBasePlayerController.m_hPawn)
			handle = *(const uint32_t *)((const unsigned char *)ctrl + o.CBasePlayerController.m_hPawn);
		if (handle != 0xffffffffu && handle != 0)
			pawn = WideResolve(int(handle & 0x7fffu));
		return pawn != nullptr;
	} __except (1) { return false; }
}

CEntityInstance *FindLocalPlayerPawn() {
	return AfxGetLocalViewerPawn();
}

std::vector<std::filesystem::path> CandidatePackPaths() {
	std::vector<std::filesystem::path> out;
	const std::wstring hlae = GetHlaeFolderW();
	if (!hlae.empty())
		out.push_back(std::filesystem::path(hlae) / L"resources" / L"animations" / L"actor_animations.mvmanim");
	HMODULE selfMod = nullptr;
	if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                       (LPCWSTR)&CandidatePackPaths, &selfMod)) {
		wchar_t buf[MAX_PATH] = {};
		if (GetModuleFileNameW(selfMod, buf, MAX_PATH)) {
			const auto dir = std::filesystem::path(buf).parent_path();
			out.push_back(dir / L"resources" / L"animations" / L"actor_animations.mvmanim");
			out.push_back(dir.parent_path() / L"resources" / L"animations" / L"actor_animations.mvmanim");
		}
	}
	return out;
}

LoadedPack ReadPack(bool buildGaits) {
	LoadedPack out;
	const auto from = std::chrono::steady_clock::now();
	for (const auto &p : CandidatePackPaths()) {
		MappedPackFile mf;
		if (!mf.OpenReadOnly(p)) continue;
		if (LoadPackMapped(mf.view, mf.size, out.lib)) {
			out.map = std::move(mf);
			if (buildGaits) {
				out.gaitsBuilt = true;
				BuildGaits(out.lib, out.gaits);
			}
			if (MvmDebugLog_Active())
				MvmDebugLog_LinefAlways("actoranim", "mapped %zu clips from %s in %lld ms, walking %s", out.lib.clips.size(), WideToUtf8(p.wstring()).c_str(),
					(long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count(),
					(!buildGaits || out.gaits.ready) ? "ready" : "clips missing");
			return out;
		}
	}
	out.lib.status = "pack not found (run Python/fx/extract-alyx-anims.py)";
	return out;
}

// The pack being read on a worker thread. Never destroyed: the game may exit while the read runs.
std::future<LoadedPack> &Preloading() {
	static auto *const s_read = new std::future<LoadedPack>();
	return *s_read;
}

} // namespace

void Preload() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	if (!g.loadAttempted && !Preloading().valid()) {
		const bool needGaits = !g_gaits.ready;
		Preloading() = std::async(std::launch::async, ReadPack, needGaits);
	}
}

bool EnsureLoaded() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	if (g.loadAttempted) return !g.lib.clips.empty();
	g.loadAttempted = true;
	LoadedPack loaded = Preloading().valid() ? Preloading().get() : ReadPack(!g_gaits.ready);
	// Destroy old library views BEFORE closing/replacing packMap.
	g.lib = Library{};
	g.packMap = std::move(loaded.map);
	g.lib = std::move(loaded.lib);
	if (loaded.gaitsBuilt) g_gaits = std::move(loaded.gaits);
	return !g.lib.clips.empty();
}

const Library &GetLibrary() {
	EnsureLoaded();
	return g.lib;
}


std::string CatalogJson() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	EnsureLoaded();
	JsonBuilder j;
	j.BeginArray();
	for (const auto &c : g.lib.clips) {
		j.BeginArray();
		j.ValueString(c.id);
		j.ValueString(c.displayName);
		j.ValueInt(int(c.category));
		j.ValueDouble(c.Duration());
		j.ValueInt(c.loopable ? 1 : 0);
		j.ValueInt(c.hasRootMotion ? 1 : 0);
		j.ValueInt(int(c.weaponClass));
		j.ValueDouble(c.rootSpeed);
		j.EndArray();
	}
	j.EndArray();
	return j.Str();
}

bool PlayLocal(const Cue &cue) {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	if (!EnsureLoaded()) return false;
	const Clip *c = g.lib.Find(cue.clip);
	if (!c) return false;
	const bool wasActive = g.localActive && g.haveLastLocalPose;
	if (wasActive) {
		g.localXfadeFrom = g.lastLocalPose;
		g.localXfadeDur = 0.18f;
		g.localXfadeStart = g.clock;
		g.localXfadeActive = true;
	} else {
		g.localXfadeActive = false;
	}
	g.localCue = cue;
	g.localCue.startTick = 0;
	if (wasActive) {
		g.localCue.blendIn = 0.f;
	} else if (g.localCue.blendIn <= 0.f && !g.localCue.upperBodyOnly) {
		g.localCue.blendIn = std::min(0.14f, c->Duration() * 0.25f);
	}
	if (!g.localCue.loop && g.localCue.blendOut <= 0.f) {
		g.localCue.blendOut = std::min(0.22f, c->Duration() * 0.35f);
	}
	if (!g_mightHaveWork.load(std::memory_order_relaxed)) g.lastCurtime = g_MirvTime.curtime_get();
	g.localHasMovedYet = false;
	g.localStart = g.clock;
	g.localSyncTime = 0.0;
	g.localActive = true;
	RefreshMightHaveWork();
	return true;
}

void StopLocal() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	g.localActive = false;
	g.localHasMovedYet = false;
	g.localXfadeActive = false;
	g.haveLastLocalPose = false;
	RefreshMightHaveWork();
	{
		std::lock_guard<std::mutex> tlk(g.targetMutex);
		if (g.activeTargets && !g.activeTargets->empty()) {
			auto updated = std::make_shared<std::vector<ActiveTarget>>(*g.activeTargets);
			for (ActiveTarget &t : *updated) if (t.cacheKey == kLocalKey) t.sample.active = false;
			const uint64_t mask = ComputeEntMask(*updated);
			g.activeTargets = std::move(updated);
			g_activeEntMask.store(mask, std::memory_order_release);
		}
	}
	if (CEntityInstance *localPawn = FindLocalPlayerPawn())
		InvalidateSkeletonAndWeaponChildren(localPawn);
}

void LeaveMap() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	g.localActive = false;
	g.localXfadeActive = false;
	g.haveLastLocalPose = false;
	g.stanceWeight = 0.f;
	g.walkers.clear();
	RefreshMightHaveWork();
	{
		std::lock_guard<std::mutex> tlk(g.targetMutex);
		g.activeTargets.reset();
		g_activeEntMask.store(0, std::memory_order_release);
	}
	{
		std::lock_guard<std::mutex> plk(g.poseMutex);
		g.skeletons.clear();
		g.restByKey.clear();
	}
	if (g.loadAttempted && !g.previewActive && !g.companionLoaded && !Preloading().valid()) {
		g.lib = Library{};
		g.packMap.Close();
		g.loadAttempted = false;
	}
}

bool LocalActive() {
	return g_localActiveAtomic.load(std::memory_order_acquire);
}

std::string LocalClip() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	return g.localActive ? g.localCue.clip : std::string();
}

void SetLegs(bool on) {
	if (g_legsAtomic.load(std::memory_order_relaxed) == on) return;
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	if (on && !g_mightHaveWork.load(std::memory_order_relaxed)) g.lastCurtime = g_MirvTime.curtime_get();
	g.legsOn = on;
	g_legsAtomic.store(on, std::memory_order_release);
	RefreshMightHaveWork();
}

std::string LegsStatus() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	char line[240];
	std::snprintf(line, sizeof(line), "Alyx walking: %s, %s, ground %s\n", g.legsOn ? "on" : "off",
	              g_gaits.ready ? "clips ready" : "clips not loaded", Environment::MapCollisionGrid_Ready() ? "ready" : "flat");
	std::string out = line;
	for (const auto &w : g.walkers) {
		const LegsState &s = w.second.legs;
		if (g.frame - w.second.seenFrame > 2) continue;
		std::snprintf(line, sizeof(line),
		              "  %s%llx speed %.0f dir %.0f run %.2f crouch %.2f weight %.2f phase %.2f planted %d%d ground %.1f/%.1f\n",
		              w.first == kLocalKey ? "you " : "", (unsigned long long)w.first, s.Speed(), s.dir * 57.29578f, s.run,
		              s.duck, s.weight, s.phase, s.foot[0].held ? 1 : 0, s.foot[1].held ? 1 : 0, s.ground[0], s.ground[1]);
		out += line;
	}
	return out;
}

void ClearPerformers() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	g.performers.clear();
	g.sceneRunning = false;
	g_sceneRunningAtomic.store(false, std::memory_order_release);
	RefreshMightHaveWork();
}

void SetPerformer(uint64_t steamId, int delayTicks, bool placedActor, const std::vector<Cue> &cues, int controllerSlot) {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	if (cues.empty()) {
		g.performers.erase(steamId);
		RefreshMightHaveWork();
		return;
	}
	PerformerEntry e;
	e.steamId = steamId;
	e.controllerSlot = controllerSlot;
	e.delayTicks = delayTicks;
	e.placedActor = placedActor;
	e.cues = cues;
	g.performers[steamId] = std::move(e);
	RefreshMightHaveWork();
}

void SetSceneElapsed(double elapsedSec, bool running) {
	if (!running && !g_sceneRunningAtomic.load(std::memory_order_relaxed)) return;
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	g.sceneElapsedSec = elapsedSec;
	g.sceneRunning = running;
	g_sceneRunningAtomic.store(running, std::memory_order_release);
	RefreshMightHaveWork();
}

void SetPreview(const std::string &clipId, float speed, bool loop, float startTime, float duration) {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	EnsureLoaded();
	g.previewClip = clipId;
	g.previewSpeed = std::clamp(speed, 0.1f, 3.0f);
	g.previewLoop = loop;
	g.previewStartTime = std::max(0.f, startTime);
	g.previewDuration = std::max(0.f, duration);
	g.previewStartMs = GetTickCount64();
	g.previewActive = !clipId.empty() && g.lib.Find(clipId) != nullptr;
	RefreshMightHaveWork();
}

void StopPreview() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	g.previewActive = false;
	g.previewClip.clear();
	RefreshMightHaveWork();
}

void SetPreviewHold(double seconds) {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	g.previewHold = seconds;
}

void SetPreviewTurn(float radians) {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	g.previewTurn = radians;
}

double PreviewSeconds() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	const Clip *pc = g.previewActive ? g.lib.Find(g.previewClip) : nullptr;
	if (!pc) return 0.0;
	const double elapsed = double(GetTickCount64() - g.previewStartMs) * 0.001 * g.previewSpeed;
	const double dur = double(pc->Duration());
	if (dur <= 1e-4) return 0.0;
	return pc->loopable ? std::fmod(elapsed, dur) : std::min(std::fmod(elapsed, dur + kPreviewLoopHold), dur);
}

int PreviewPawns() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	return g.previewActive ? g.previewPawnCount : 0;
}

bool SaveCompanionForDemo(const std::string &demoName, const CompanionSequence &seq) {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	const std::string stem = NormalizeDemoStem(demoName);
	if (stem.empty()) return false;
	std::error_code ec;
	const auto dir = CompanionDir();
	std::filesystem::create_directories(dir, ec);
	const auto path = dir / Utf8ToWide(stem + ".mvmanimseq");
	const auto bytes = SerializeCompanion(seq);
	const std::string payload(reinterpret_cast<const char *>(bytes.data()), bytes.size());
	const bool saved = WriteFileAtomic(path.wstring(), payload) == ERROR_SUCCESS;
	if (saved && MvmDebugLog_Active())
		MvmDebugLog_LinefAlways("actoranim", "saved demo companion %s (%zu actors, startTick=%d)",
		                        WideToUtf8(path.wstring()).c_str(), seq.actors.size(), seq.demoStartTick);
	return saved;
}

bool LoadCompanionForDemo(const std::string &demoName) {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	const std::string stem = NormalizeDemoStem(demoName);
	if (stem.empty()) return false;
	const auto path = CompanionDir() / Utf8ToWide(stem + ".mvmanimseq");
	std::ifstream f(path, std::ios::binary);
	if (!f) return false;
	std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	CompanionSequence seq;
	if (!DeserializeCompanion(bytes.data(), bytes.size(), seq)) return false;
	g.companion = std::move(seq);
	g.companionDemo = stem;
	g.companionLoaded = true;
	RefreshMightHaveWork();
	if (MvmDebugLog_Active())
		MvmDebugLog_LinefAlways("actoranim", "loaded demo companion %s (%zu actors)", WideToUtf8(path.wstring()).c_str(),
		                        g.companion.actors.size());
	return true;
}

void ClearCompanion() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	g.companionLoaded = false;
	g.companionDemo.clear();
	g.companion = CompanionSequence{};
	RefreshMightHaveWork();
}

bool CompanionLoaded() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	return g.companionLoaded;
}

std::string CompanionStatus() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	if (!g.companionLoaded) return "none";
	return g.companionDemo + " (" + std::to_string(g.companion.actors.size()) + " actors)";
}

namespace {

bool InDemo() {
	if (g_pEngineToClient)
		if (auto *demo = g_pEngineToClient->GetDemoFile()) return demo->IsPlayingDemo() || demo->IsDemoPaused();
	return false;
}

void AdvanceClock() {
	const float now = g_MirvTime.curtime_get();
	const float dt = g.lastCurtime >= 0.f ? now - g.lastCurtime : 0.f;
	g.lastCurtime = now;
	g.clockDt = std::isfinite(dt) && dt > 0.f && dt < 0.25f ? dt : 0.f; // a jump on the timeline is no time at all
	g.clock += g.clockDt;
	if (dt < -0.01f || dt >= 0.25f) g.walkers.clear(); // and everyone starts over from where the jump put them
}

// Whether the character walks on its feet right now, and how far it crouches (0..1).
bool ReadMoveState(CEntityInstance *pawn, float &duck) {
	const auto &o = g_clientDllOffsets;
	duck = 0.f;
	if (!pawn || !o.C_BaseEntity.m_fFlags) return false;
	__try {
		const unsigned char *e = (const unsigned char *)pawn;
		const uint32_t flags = *(const uint32_t *)(e + o.C_BaseEntity.m_fFlags);
		duck = (flags & 2u) ? 1.f : 0.f; // FL_DUCKING
		if (o.C_BasePlayerPawn.m_pMovementServices && o.CCSPlayer_MovementServices.m_flDuckAmount) {
			const unsigned char *ms = *(const unsigned char *const *)(e + o.C_BasePlayerPawn.m_pMovementServices);
			if ((uintptr_t)ms >= 0x10000) {
				const float amount = *(const float *)(ms + o.CCSPlayer_MovementServices.m_flDuckAmount);
				if (amount > 0.01f && amount <= 1.f) duck = amount;
			}
		}
		constexpr uint8_t kWalk = 2; // MOVETYPE_WALK
		const bool walks = !o.C_BaseEntity.m_MoveType || e[o.C_BaseEntity.m_MoveType] == kWalk;
		const bool alive = !o.C_BaseEntity.m_iHealth || *(const int32_t *)(e + o.C_BaseEntity.m_iHealth) > 0;
		return walks && alive && (flags & 1u) != 0; // FL_ONGROUND
	} __except (1) { return false; }
}

// CS2's own pelvis, model space.
bool ReadLivePelvis(CEntityInstance *pawn, Pose &out) {
	unsigned char *ms = ModelStateOf(pawn);
	const void *model = ModelOf(ms);
	if (!ms || !model) return false;
	std::lock_guard<std::mutex> plk(g.poseMutex);
	const SkeletonMap *sk = SkeletonOf(model);
	if (!sk || sk->pelvis < 0) return false;
	Pose local[kMaxSkeletonBones];
	if (!ReadPoseBuffer(ms, kLocalPose, sk->pelvis + 1, local)) return false;
	out = local[sk->pelvis];
	for (int p = sk->parents[sk->pelvis]; p >= 0; p = sk->parents[p]) {
		const Pose child = out;
		ComposePose(local[p], child, out);
	}
	return true;
}

bool GroundUnder(void *, const float xy[2], float floorZ, float *height, float normal[3]) {
	Environment::SurfaceHit hit;
	const Environment::Vec3 from{xy[0], xy[1], floorZ + 22.f}, down{0.f, 0.f, -1.f};
	if (!Environment::MapCollisionRaycast(from, down, 44.f, hit)) return false;
	*height = hit.position.z - floorZ;
	const float up = hit.normal.z < 0.f ? -1.f : 1.f; // the map's triangles face either way
	normal[0] = hit.normal.x * up;
	normal[1] = hit.normal.y * up;
	normal[2] = hit.normal.z * up;
	return true;
}

// Moves one character's walk on by a frame. `allow` is off while a clip has the legs.
WalkerEntry &Walk(CEntityInstance *pawn, uint64_t key, LegStyle style, bool allow, bool *onFeet = nullptr) {
	WalkerEntry &w = g.walkers[key];
	w.seenFrame = g.frame;
	LegsInput in;
	in.time = g.clock;
	in.style = style;
	const bool feet = ReadMoveState(pawn, in.duck);
	if (onFeet) *onFeet = feet;
	in.allow = allow && feet && g_boneHookOk;
	Pose x, pelvis;
	const bool dead = g_clientDllOffsets.C_BaseEntity.m_iHealth && int(pawn->GetHealth()) <= 0;
	if (dead || !ExtractWorldTransform(pawn, x)) { // a body falls the way CS2 or the death clip wants, at once
		w.legs = LegsState{};
		return w;
	}
	for (int k = 0; k < 3; ++k) in.origin[k] = x.p[k];
	in.yaw = YawOf(x.q);
	if (ReadLivePelvis(pawn, pelvis)) {
		in.pelvisXY[0] = pelvis.p[0];
		in.pelvisXY[1] = pelvis.p[1];
	}
	UpdateLegs(g_gaits, w.legs, in, Environment::MapCollisionGrid_Ready() ? GroundUnder : nullptr);
	return w;
}

// A clip whose own travel moves the character: its legs belong to it.
bool OwnsLegs(const Clip &c) { return c.hasRootMotion && c.rootSpeed >= 12.f; }

// Clips that stay put go on the upper body once the character walks or jumps, and take the whole body back
// when it stands again. With Alyx legs this changes over while they cover the hips and legs.
bool UpperOnly(WalkerEntry &w, bool walking, bool onFeet) {
	const float weight = w.legs.weight;
	if (!onFeet) w.upperOnly = true;
	else if (walking) w.upperOnly = weight > (w.upperOnly ? 0.4f : 0.9f);
	else w.upperOnly = w.legs.Speed() > (w.upperOnly ? 6.f : 14.f);
	return w.upperOnly;
}

void PoseLocal(CEntityInstance *pawn, std::vector<ActiveTarget> &out) {
	const Clip *clip = g.localActive ? g.lib.Find(g.localCue.clip) : nullptr;
	// A walk, run or crouch-walk cycle on the player sets the style of the walk: CS2 keeps the upper body, so
	// the gun stays on the aim. An idle or a crouch is a stance of the legs, for the same reason.
	const bool gait = clip && IsDirectionalClip(clip->id);
	const bool own = clip && !gait && !g.localCue.upperBodyOnly && OwnsLegs(*clip);
	const bool stance = clip && !gait && !own && !g.localCue.upperBodyOnly &&
	                    (clip->category == uint8_t(Category::Idle) || clip->category == uint8_t(Category::Crouch));
	const bool walking = g.legsOn || gait;
	bool onFeet = false;
	WalkerEntry &w = Walk(pawn, kLocalKey, gait ? LegStyleOfClip(clip->id) : LegStyle::Soldier, walking && !own, &onFeet);

	ActiveTarget at;
	at.ent = pawn;
	at.cacheKey = kLocalKey;
	at.clock = g.clock;
	float stanceTarget = 0.f;
	if (clip && !gait) {
		if (g.localSpeed >= 8.f) g.localHasMovedYet = true;
		Cue cue = g.localCue;
		if (!own && !stance && !cue.upperBodyOnly) {
			const bool was = w.upperOnly;
			cue.upperBodyOnly = UpperOnly(w, walking, onFeet);
			if (was != cue.upperBodyOnly && g.haveLastLocalPose) {
				g.localXfadeFrom = g.lastLocalPose;
				g.localXfadeDur = 0.16f;
				g.localXfadeStart = g.clock;
				g.localXfadeActive = true;
			}
		}
		double elapsed = g.clock - g.localStart;
		if (clip->category == uint8_t(Category::Locomotion)) {
			// A full-body walk with its own pace: it runs at the speed the player really has.
			double rate = 1.0;
			if (g.localSpeed < 8.f) rate = g.localHasMovedYet ? 0.0 : 1.0;
			else if (clip->rootSpeed > 10.f) rate = std::clamp(double(g.localSpeed) / double(clip->rootSpeed), 0.45, 1.35);
			g.localSyncTime += double(g.clockDt) * rate * double(std::clamp(cue.speed, 0.1f, 3.0f));
			elapsed = g.localSyncTime;
			cue.speed = 1.0f;
		}
		SampledPose sp = EvaluateCues(g.lib, {cue}, elapsed);
		if (!sp.active) {
			g.localActive = false;
			g.localXfadeActive = false;
			g.haveLastLocalPose = false;
		} else if (stance) {
			float t = std::max(0.f, cue.startTime) + float(elapsed) * std::clamp(cue.speed, 0.1f, 3.0f);
			if (!cue.loop) t = std::min(t, clip->Duration() * 0.999f);
			LegPose wanted;
			ClipLegs(g.lib, *clip, t, wanted);
			if (g.stanceWeight < 0.01f) g.stance = wanted;
			else BlendLegPose(g.stance, wanted, Ease(g.clockDt, 0.08f), g.stance);
			stanceTarget = onFeet && g_boneHookOk ? sp.weight : 0.f;
			g.haveLastLocalPose = false;
		} else {
			if (g.localXfadeActive) {
				const float alpha = SmoothStep01(float((g.clock - g.localXfadeStart) / std::max(0.05f, g.localXfadeDur)));
				if (alpha >= 1.f - 1e-4f) g.localXfadeActive = false;
				else sp = BlendSampledPoses(g.localXfadeFrom, sp, alpha);
			}
			g.lastLocalPose = sp;
			g.haveLastLocalPose = sp.active;
			at.sample = sp;
			at.applyRootXY = !clip->hasRootMotion && clip->category != uint8_t(Category::Locomotion) &&
			                 !sp.upperBodyOnly && g.localSpeed < 8.f;
		}
	}
	g.stanceWeight += (stanceTarget - g.stanceWeight) * Ease(g.clockDt, 0.08f);
	if (stanceTarget <= 0.f && g.stanceWeight < 0.01f) g.stanceWeight = 0.f;

	at.legs = w.legs;
	at.legsWeight = w.legs.weight;
	if (g.stanceWeight > 0.f) {
		// The walk goes over the stance, and what neither covers stays CS2's.
		at.legsWeight = 1.f - (1.f - w.legs.weight) * (1.f - g.stanceWeight);
		const float walk = w.legs.weight / at.legsWeight;
		LegPose stand = g.stance;
		for (auto &a : stand.ankle) for (int k = 0; k < 2; ++k) a[k] += w.legs.pelvisXY[k];
		BlendLegPose(stand, w.legs.pose, walk, at.legs.pose);
		for (float &t : at.legs.turn) t *= walk;
	}
	if (at.sample.active || at.legsWeight > 1e-4f) out.push_back(std::move(at));
}

// The cue that plays now: the last one started, while it lasts (EvaluateCues' own rule).
const Cue *PlayingCue(const std::vector<Cue> &cues, double elapsed) {
	const Cue *best = nullptr;
	for (const Cue &c : cues)
		if (double(c.startTick) / 64.0 <= elapsed && (!best || c.startTick >= best->startTick)) best = &c;
	if (!best) return nullptr;
	const Clip *clip = g.lib.Find(best->clip);
	return clip && elapsed - double(best->startTick) / 64.0 <= double(CueEffectiveDuration(*best, *clip)) ? best : nullptr;
}

void PoseActor(CEntityInstance *pawn, uint64_t key, const std::vector<Cue> *cues, double elapsed, bool placed,
               std::vector<ActiveTarget> &out) {
	const Cue *cue = cues && elapsed >= 0.0 ? PlayingCue(*cues, elapsed) : nullptr;
	const Clip *clip = cue ? g.lib.Find(cue->clip) : nullptr;
	// A placed actor never goes anywhere: a walk cycle plays on it as it is.
	const bool gait = clip && !placed && IsDirectionalClip(clip->id);
	const bool own = clip && !gait && !cue->upperBodyOnly && (OwnsLegs(*clip) || IsDirectionalClip(clip->id));
	const bool walking = g.legsOn || gait;
	bool onFeet = false;
	WalkerEntry &w = Walk(pawn, key, gait ? LegStyleOfClip(clip->id) : LegStyle::Soldier, walking && !own, &onFeet);
	ActiveTarget at;
	at.ent = pawn;
	at.cacheKey = key;
	at.clock = g.clock;
	at.legs = w.legs;
	at.legsWeight = w.legs.weight;
	if (clip && !gait) {
		at.sample = EvaluateCues(g.lib, *cues, elapsed);
		if (!placed && !own && !cue->upperBodyOnly && UpperOnly(w, walking, onFeet)) at.sample.upperBodyOnly = true;
		at.applyRootXY = !clip->hasRootMotion && clip->category != uint8_t(Category::Locomotion) && !at.sample.upperBodyOnly;
	}
	if (at.sample.active || at.legsWeight > 1e-4f) out.push_back(std::move(at));
}

} // namespace

void RunLateFrame(bool panelOpen) {
	g.ranLateThisFrame = true;
	g.postReassertCount = 0;
	if (!g_mightHaveWork.load(std::memory_order_acquire) &&
	    g_activeEntMask.load(std::memory_order_relaxed) == 0)
		return;

	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	++g.frame;
	AdvanceClock();

	const bool needPreview = panelOpen && g.previewActive;
	const bool needLocal = g.localActive || g.stanceWeight > 0.f;
	const bool needLivePerformers = g.sceneRunning && !g.performers.empty();
	const bool needDemoCompanion = g.companionLoaded;
	const bool needClips = needPreview || needLocal || needLivePerformers || (needDemoCompanion && !g.companion.actors.empty());

	if (!needClips && !g.legsOn) {
		if (g_activeEntMask.load(std::memory_order_relaxed) != 0) {
			std::lock_guard<std::mutex> tlk(g.targetMutex);
			g.activeTargets.reset();
			g_activeEntMask.store(0, std::memory_order_release);
		}
		return;
	}
	// Walking alone never waits for the pack: it starts when the worker has read it.
	if (!needClips && !g.loadAttempted) {
		Preload();
		if (Preloading().wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
	}

	if (!EnsureLoaded()) return;
	EnsureBoneHook();

	if (g_dbgMod > 1 && int(g.frame % uint64_t(g_dbgMod)) != g_dbgK) return;

	auto nextTargets = std::make_shared<std::vector<ActiveTarget>>();

	// 1. 3D Animation Picker Preview (MapPlayerPreviewPanel)
	if (needPreview) {
		if (g.previewPawnCount == 0 || (g.frame % 30) == 0) {
			g.previewPawnCount = 0;
			for (int idx = kClientOnlyBase; idx < kMaxHandleIndex && g.previewPawnCount < 16; ++idx) {
				CEntityInstance *e = WideResolve(idx);
				if (IsPreviewPawn(e)) g.previewPawns[g.previewPawnCount++] = idx;
			}
		}
		if (const Clip *pc = g.lib.Find(g.previewClip)) {
			Cue pcue;
			pcue.clip = g.previewClip;
			pcue.speed = g.previewSpeed;
			pcue.loop = g.previewLoop;
			pcue.startTime = g.previewStartTime;
			pcue.duration = g.previewDuration;

			double pElapsed = double(GetTickCount64() - g.previewStartMs) * 0.001;
			if (g.previewHold >= 0.0) {
				pElapsed = g.previewHold;
			} else if (pcue.loop && !pc->loopable) {
				const double effDur = double(CueEffectiveDuration(pcue, *pc));
				if (effDur > 1e-4) {
					const double cycle = effDur + kPreviewLoopHold;
					pElapsed = std::min(std::fmod(pElapsed, cycle), effDur);
				}
			}
			const SampledPose psp = EvaluateCues(g.lib, {pcue}, pElapsed);
			if (psp.active) {
				for (int i = 0; i < g.previewPawnCount; ++i) {
					const int idx = g.previewPawns[i];
					CEntityInstance *e = WideResolve(idx);
					if (!IsPreviewPawn(e)) continue;
					ActiveTarget at;
					at.ent = e;
					at.cacheKey = 0x5072657600000000ULL | uint64_t(idx);
					at.sample = psp;
					at.applyRootXY = (!pc->hasRootMotion && pc->category != uint8_t(Category::Locomotion) && !psp.upperBodyOnly);
					at.hideWeapon = false;
					at.turn = g.previewTurn;
					nextTargets->push_back(std::move(at));
				}
			}
		}
	}

	// 2. You, then everyone else: the clip each one wears, and Alyx legs for those who walk.
	const bool demo = InDemo();
	CEntityInstance *const localPawn = demo && !needLocal ? nullptr : FindLocalPlayerPawn();
	if (localPawn && (needLocal || g.legsOn)) PoseLocal(localPawn, *nextTargets);
	if (needLivePerformers || needDemoCompanion || g.legsOn) {
		// The scene's start is a tick of the server that recorded it. A demo counts its own ticks from where
		// the recording began, but its clock is still the server's.
		const double serverTick = double(g_MirvTime.curtime_get()) * 64.0;
		for (int slot = 1; slot <= 64; ++slot) {
			CEntityInstance *ctrl = WideResolve(slot);
			uint64_t sid = 0;
			CEntityInstance *pawn = nullptr;
			if (!ReadSteamAndPawn(ctrl, sid, pawn) || !pawn || pawn == localPawn) continue;
			const uint64_t key = (sid != 0) ? sid : (0xB070000000000000ULL | uint64_t(slot));
			const std::vector<Cue> *cues = nullptr;
			double elapsed = 0.0;
			bool placed = false;

			if (needLivePerformers) {
				auto it = (sid != 0) ? g.performers.find(sid) : g.performers.end();
				if (it == g.performers.end()) {
					for (auto pIt = g.performers.begin(); pIt != g.performers.end(); ++pIt) {
						if (pIt->second.controllerSlot == slot) { it = pIt; break; }
					}
				}
				if (it != g.performers.end()) {
					cues = &it->second.cues;
					elapsed = g.sceneElapsedSec - double(it->second.delayTicks) / 64.0;
					placed = it->second.placedActor;
				}
			} else if (sid != 0 && needDemoCompanion) {
				for (const auto &a : g.companion.actors) {
					if (a.steamId != sid) continue;
					cues = &a.cues;
					elapsed = (serverTick - double(g.companion.demoStartTick + a.delayTicks)) / 64.0;
					placed = a.placedActor;
					break;
				}
			}
			if (cues || g.legsOn) PoseActor(pawn, key, cues, elapsed, placed, *nextTargets);
		}
	}
	RefreshMightHaveWork();
	if ((g.frame % 600) == 0) {
		for (auto it = g.walkers.begin(); it != g.walkers.end();)
			it = g.frame - it->second.seenFrame > 600 ? g.walkers.erase(it) : std::next(it);
	}
	if (g.legsOn && MvmDebugLog_Active() && (g.frame % 60) == 0) MvmDebugLog_Linef("actoranim.legs", "%s", LegsStatus().c_str());

	const uint64_t mask = ComputeEntMask(*nextTargets);
	{
		std::lock_guard<std::mutex> tlk(g.targetMutex);
		++g.evalGen;
		for (ActiveTarget &at : *nextTargets) at.evalGen = g.evalGen;
		g.activeTargets = nextTargets;
		g_activeEntMask.store(mask, std::memory_order_release);
	}

	for (const ActiveTarget &at : *nextTargets) {
		InvalidateSkeletonAndWeaponChildren(at.ent);
		if (!g_boneHookOk || at.hideWeapon) {
			std::lock_guard<std::mutex> plk(g.poseMutex);
			RestCache &rc = g.restByKey[at.cacheKey];
			ApplyPoseToSkeletonInstance(at.ent, at, rc, /*forceWriteLocal=*/true);
		}
	}
}

void RunPostFrame(bool panelOpen) {
	if (!g.ranLateThisFrame) {
		RunLateFrame(panelOpen);
		return;
	}
	++g.postReassertCount;
	if (g_activeEntMask.load(std::memory_order_acquire) == 0) return;
	// Call #1 fires at the tail of FRAME_RENDER_PASS immediately after RunLateFrame; only call #2+
	// (SetupViewDone, after entity interpolation) needs re-assertion when the bone hook is installed.
	if (g.postReassertCount == 1 && g_boneHookOk) return;

	std::shared_ptr<const std::vector<ActiveTarget>> snap;
	{
		std::lock_guard<std::mutex> tlk(g.targetMutex);
		snap = g.activeTargets;
	}
	if (!snap || snap->empty()) return;
	for (const ActiveTarget &at : *snap) {
		InvalidateSkeletonAndWeaponChildren(at.ent);
		if (!g_boneHookOk || at.hideWeapon) {
			std::lock_guard<std::mutex> plk(g.poseMutex);
			RestCache &rc = g.restByKey[at.cacheKey];
			ApplyPoseToSkeletonInstance(at.ent, at, rc, /*forceWriteLocal=*/true);
		}
	}
}

// SEH-guarded walk of the pawn's scene-node children, one line per child. No objects with destructors
// here, so __try is allowed.
static void WalkPawnChildren(CEntityInstance *pawn, const Pose *engineWorld, bool haveWorld, int boneCount,
                             const char *const *names, const int16_t *parents, char *out, size_t outSize) {
	const auto &o = g_clientDllOffsets;
	size_t used = 0;
	out[0] = 0;
	unsigned char *node = nullptr;
	__try {
		if (o.C_BaseEntity.m_pGameSceneNode) node = *(unsigned char **)((unsigned char *)pawn + o.C_BaseEntity.m_pGameSceneNode);
	} __except (1) { node = nullptr; }
	if (!node || !o.CGameSceneNode.m_pChild || !o.CGameSceneNode.m_pNextSibling || !o.CGameSceneNode.m_nodeToWorld) {
		std::snprintf(out, outSize, "no scene node\n");
		return;
	}
	int shown = 0;
	__try {
		unsigned char *child = *(unsigned char **)(node + o.CGameSceneNode.m_pChild);
		for (; child && shown < 24; child = *(unsigned char **)(child + o.CGameSceneNode.m_pNextSibling), ++shown) {
			const float *x = (const float *)(child + o.CGameSceneNode.m_nodeToWorld);
			CEntityInstance *owner = o.CGameSceneNode.m_pOwner ? *(CEntityInstance **)(child + o.CGameSceneNode.m_pOwner) : nullptr;
			const char *cls = "?";
			__try { if (owner) cls = owner->GetClassName(); } __except (1) {}
			int hier = -1, attach = -1;
			if (o.DeathWeaponPhysics.m_nHierarchyType) hier = *(unsigned char *)(child + o.DeathWeaponPhysics.m_nHierarchyType);
			if (o.DeathWeaponPhysics.m_nParentAttachmentOrBone) attach = *(unsigned short *)(child + o.DeathWeaponPhysics.m_nParentAttachmentOrBone);
			int nearest = -1;
			float nd = 1e9f;
			if (haveWorld) for (int i = 0; i < boneCount; ++i) {
				const float dx = engineWorld[i].p[0] - x[0], dy = engineWorld[i].p[1] - x[1], dz = engineWorld[i].p[2] - x[2];
				const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
				if (d < nd) { nd = d; nearest = i; }
			}
			char bn[64] = {};
			int bp = 0;
			if (nearest >= 0) ReadBoneEntry(names, parents, nearest, bn, sizeof(bn), bp);
			// The weapon's own skeleton: its bone names and where its bones sit in the world, to see whether it
			// is bone-merged onto the player's bones.
			char wb[420] = {};
			if (owner) {
				unsigned char *wms = ModelStateOf(owner);
				const void *wmodel = wms ? ModelOf(wms) : nullptr;
				const char *const *wn = nullptr;
				const int16_t *wp = nullptr;
				if (wmodel && ReadTablePointers(wmodel, wn, wp)) {
					Pose ww[48];
					int wcount = 0;
					for (; wcount < 48; ++wcount) {
						char nm[64]; int par = 0;
						if (!ReadBoneEntry(wn, wp, wcount, nm, sizeof(nm), par)) break;
					}
					const bool haveW = wcount > 0 && ReadPoseBuffer(wms, kWorldPose, wcount, ww);
					size_t wu = 0;
					wu += size_t(std::snprintf(wb + wu, sizeof(wb) - wu, "    weapon skeleton %d bones:", wcount));
					// Which pawn bones sit closest to the weapon's root bone (names and distances).
					if (haveW && haveWorld) {
						int best[3] = {-1, -1, -1};
						float bd[3] = {1e9f, 1e9f, 1e9f};
						for (int i = 0; i < boneCount; ++i) {
							const float dx = engineWorld[i].p[0] - ww[0].p[0], dy = engineWorld[i].p[1] - ww[0].p[1], dz = engineWorld[i].p[2] - ww[0].p[2];
							const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
							for (int k = 0; k < 3; ++k) if (d < bd[k]) {
								for (int m = 2; m > k; --m) { bd[m] = bd[m - 1]; best[m] = best[m - 1]; }
								bd[k] = d; best[k] = i; break;
							}
						}
						wu += size_t(std::snprintf(wb + wu, sizeof(wb) - wu, " [root nearest:"));
						for (int k = 0; k < 3 && best[k] >= 0; ++k) {
							char nm[64] = {}; int par = 0;
							ReadBoneEntry(names, parents, best[k], nm, sizeof(nm), par);
							wu += size_t(std::snprintf(wb + wu, sizeof(wb) - wu, " %s=%.1f", nm, bd[k]));
						}
						wu += size_t(std::snprintf(wb + wu, sizeof(wb) - wu, "]"));
					}
					for (int i = 0; i < wcount && i < 8 && wu + 60 < sizeof(wb); ++i) {
						char nm[64]; int par = 0;
						ReadBoneEntry(wn, wp, i, nm, sizeof(nm), par);
						if (haveW) wu += size_t(std::snprintf(wb + wu, sizeof(wb) - wu, " %s(%.0f %.0f %.0f)", nm, ww[i].p[0], ww[i].p[1], ww[i].p[2]));
						else wu += size_t(std::snprintf(wb + wu, sizeof(wb) - wu, " %s", nm));
					}
				}
			}
			if (used + 700 >= outSize) break;
			used += size_t(std::snprintf(out + used, outSize - used,
			    "child %d: class=%s hier=%d attach=%d world=(%.1f %.1f %.1f) nearest bone %d=%s dist=%.1f\n",
			    shown, cls ? cls : "?", hier, attach, x[0], x[1], x[2], nearest, bn, nd));
			if (wb[0]) used += size_t(std::snprintf(out + used, outSize - used, "%s\n", wb));
		}
	} __except (1) {
		std::snprintf(out + used, outSize - used, "(scene walk faulted)\n");
	}
}

std::string DumpAttachments() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	if (!EnsureLoaded()) return "pack not loaded";
	CEntityInstance *pawn = FindLocalPlayerPawn();
	if (!pawn) return "no local pawn";
	unsigned char *ms = ModelStateOf(pawn);
	const void *model = ModelOf(ms);
	SkeletonMap skCopy;
	const SkeletonMap *sk = nullptr;
	if (ms && model) {
		std::lock_guard<std::mutex> plk(g.poseMutex);
		if (const SkeletonMap *s = SkeletonOf(model)) { skCopy = *s; sk = &skCopy; }
	}
	if (!ms || !sk) return "no skeleton";
	const char *const *names = nullptr;
	const int16_t *parents = nullptr;
	ReadTablePointers(model, names, parents);
	Pose engineWorld[kMaxSkeletonBones];
	const bool haveWorld = ReadPoseBuffer(ms, kWorldPose, sk->count, engineWorld);
	std::string out = "bones (non-core):";
	char line[400];
	for (int i = 0; i < sk->count; ++i) {
		if (sk->boneToCore[i] >= 0) continue;
		char name[64] = {};
		int parent = 0;
		if (!ReadBoneEntry(names, parents, i, name, sizeof(name), parent)) continue;
		if (std::strstr(name, "finger") || std::strstr(name, "TWIST") || std::strstr(name, "eye") || std::strstr(name, "jiggle")) continue;
		std::snprintf(line, sizeof(line), " %d=%s", i, name);
		out += line;
	}
	out += "\n";
	Pose xform;
	if (haveWorld && ExtractWorldTransform(pawn, xform)) {
		float azL = 0.f, azR = 0.f, bzL = 0.f, bzR = 0.f;
		bool hAL = false, hAR = false, hBL = false, hBR = false;
		for (int i = 0; i < sk->count; ++i) {
			if (sk->boneToCore[i] == kCoreAnkleL) { azL = engineWorld[i].p[2] - xform.p[2]; hAL = true; }
			else if (sk->boneToCore[i] == kCoreAnkleR) { azR = engineWorld[i].p[2] - xform.p[2]; hAR = true; }
			else {
				char nm[64] = {};
				int par = 0;
				if (ReadBoneEntry(names, parents, i, nm, sizeof(nm), par)) {
					if (NameEquals(nm, "ball_L")) { bzL = engineWorld[i].p[2] - xform.p[2]; hBL = true; }
					else if (NameEquals(nm, "ball_R")) { bzR = engineWorld[i].p[2] - xform.p[2]; hBR = true; }
				}
			}
		}
		if (hAL || hAR) {
			std::snprintf(line, sizeof(line),
			              "feet_z(originZ=%.2f): ankleL=%.2f ankleR=%.2f ballL=%.2f ballR=%.2f\n",
			              xform.p[2], hAL ? azL : -99.f, hAR ? azR : -99.f, hBL ? bzL : -99.f, hBR ? bzR : -99.f);
			out += line;
		}
	}
	static char children[6000];
	WalkPawnChildren(pawn, engineWorld, haveWorld, sk->count, names, parents, children, sizeof(children));
	out += children;
	return out;
}

void SetLocalSpeed(float speed) {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	g.localSpeed = speed;
}

void SetLocalSpeedScale(float speed) {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	const float s = std::clamp(speed, 0.1f, 3.0f);
	g.localCue.speed = s;
	g.previewSpeed = s;
}

float LocalSpeedScale() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	return g.localCue.speed;
}

void SetLocalEquippedWeaponClass(uint8_t weaponClass) {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	g.localEquippedWeapon = weaponClass;
}

bool SampleLocalRootVelocity(float outLocalVelXY[2]) {
	outLocalVelXY[0] = outLocalVelXY[1] = 0.f;
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	if (!g.localActive || g.localCue.upperBodyOnly) return false;
	const Clip *lc = g.lib.Find(g.localCue.clip);
	if (!lc || !lc->hasRootMotion || lc->rootSpeed < 5.f || lc->category == uint8_t(Category::Locomotion))
		return false;
	const double elapsed = g.clock - g.localStart;
	const float effDur = CueEffectiveDuration(g.localCue, *lc);
	if (elapsed < 0.0 || elapsed > double(effDur)) return false;
	const double t = double(std::max(0.f, g.localCue.startTime)) + elapsed;
	SampleClipRootVelocity(*lc, t, g.localCue.speed, g.localCue.loop, outLocalVelXY);
	return (outLocalVelXY[0] * outLocalVelXY[0] + outLocalVelXY[1] * outLocalVelXY[1]) > 4.f;
}

float DesiredLocalMaxSpeed() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	if (!g.localActive) return -1.f;
	const Clip *lc = g.lib.Find(g.localCue.clip);
	return lc ? RecommendedMaxSpeedForClip(*lc, g.localCue.upperBodyOnly, g.localCue.speed) : -1.f;
}

void SetDebug(int mask, int mod, int k) {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	g_dbgMask = mask;
	g_dbgMod = std::max(1, mod);
	g_dbgK = std::max(0, k);
}

std::string StatusLine() {
	std::lock_guard<std::recursive_mutex> lk(g.mutex);
	EnsureLoaded();
	char buf[280];
	std::snprintf(buf, sizeof(buf),
	              "actoranim: %s | local=%s | walking=%s | performers=%zu | companion=%s | hook=%s | writes=%llu",
	              g.lib.status.c_str(), g.localActive ? g.localCue.clip.c_str() : "off",
	              g.legsOn ? "on" : "off", g.performers.size(), CompanionStatus().c_str(), g_boneHookOk ? "ok" : "off",
	              (unsigned long long)g.writes);
	return buf;
}

} // namespace Filmmaker::ActorAnim
