#define NOMINMAX
#include "RtActorSkin.h"

#include "../../ClientEntitySystem.h"
#include "../../SchemaSystem.h"
#include "../Movie/ModelPoseAccess.h"
#include "../Debug/MvmDebugLog.h"
#include "RtActorModelLoader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace Filmmaker::RtLighting {
using Microsoft::WRL::ComPtr;

namespace {

enum FallbackJoint : uint32_t {
    FJ_Pelvis = 0u,
    FJ_Spine1,
    FJ_Chest,
    FJ_Head,
    FJ_ArmL,
    FJ_ElbowL,
    FJ_HandL,
    FJ_ArmR,
    FJ_ElbowR,
    FJ_HandR,
    FJ_LegL,
    FJ_KneeL,
    FJ_AnkleL,
    FJ_LegR,
    FJ_KneeR,
    FJ_AnkleR,
    kFallbackJointCount = 16u
};

constexpr uint32_t kFallbackBoneCount = kFallbackJointCount;
constexpr const char* kFallbackModelKey = "__mvm_procedural_humanoid__";
constexpr const char* kFallbackBoneNames[kFallbackBoneCount] = {
    "pelvis", "spine_1", "spine_3", "head_0",
    "arm_upper_l", "arm_lower_l", "hand_l",
    "arm_upper_r", "arm_lower_r", "hand_r",
    "leg_upper_l", "leg_lower_l", "ankle_l",
    "leg_upper_r", "leg_lower_r", "ankle_r"
};

struct FallbackSegment {
    FallbackJoint from;
    FallbackJoint to;
    float radius;
    float refLen;
};

// 16 anatomical joint-to-joint capsule segments matching CS2's proven body rig
// (EnvironmentFootprintMath.h::kBodyParts), including both legs/shins & arms/forearms.
constexpr uint32_t kFallbackSegCount = 16u;
constexpr FallbackSegment kFallbackSegments[kFallbackSegCount] = {
    {FJ_Pelvis, FJ_Spine1, 6.5f,  8.0f},  //  0: lower torso
    {FJ_Spine1, FJ_Chest,  7.2f, 10.0f},  //  1: upper torso / ribcage
    {FJ_Chest,  FJ_Head,   4.8f,  9.0f},  //  2: neck / upper shoulders
    {FJ_Head,   FJ_Head,   5.0f,  5.0f},  //  3: head / helmet (oriented along chest->head)
    {FJ_Chest,  FJ_ArmL,   4.6f,  7.5f},  //  4: left shoulder
    {FJ_ArmL,   FJ_ElbowL, 3.3f, 11.0f},  //  5: left upper arm
    {FJ_ElbowL, FJ_HandL,  2.8f, 10.0f},  //  6: left forearm
    {FJ_Chest,  FJ_ArmR,   4.6f,  7.5f},  //  7: right shoulder
    {FJ_ArmR,   FJ_ElbowR, 3.3f, 11.0f},  //  8: right upper arm
    {FJ_ElbowR, FJ_HandR,  2.8f, 10.0f},  //  9: right forearm
    {FJ_Pelvis, FJ_LegL,   5.2f,  5.5f},  // 10: left hip
    {FJ_LegL,   FJ_KneeL,  4.4f, 16.0f},  // 11: left thigh
    {FJ_KneeL,  FJ_AnkleL, 3.4f, 16.0f},  // 12: left shin
    {FJ_Pelvis, FJ_LegR,   5.2f,  5.5f},  // 13: right hip
    {FJ_LegR,   FJ_KneeR,  4.4f, 16.0f},  // 14: right thigh
    {FJ_KneeR,  FJ_AnkleR, 3.4f, 16.0f},  // 15: right shin
};

// Matches a CS2 Source 2 / ValveBiped runtime bone name to a canonical humanoid joint
// (returns -1 if unrelated). Also tracks alias priority (0 = primary, 1+ = fallback alias).
int MatchFallbackJointName(const char* name, int& outPriority) {
    outPriority = 0;
    if (!name || !name[0]) return -1;
    if (_stricmp(name, "pelvis") == 0)                    { outPriority = 0; return int(FJ_Pelvis); }
    if (_stricmp(name, "valvebiped.bip01_pelvis") == 0)   { outPriority = 1; return int(FJ_Pelvis); }
    if (_stricmp(name, "spine_1") == 0)                   { outPriority = 0; return int(FJ_Spine1); }
    if (_stricmp(name, "spine_0") == 0)                   { outPriority = 1; return int(FJ_Spine1); }
    if (_stricmp(name, "valvebiped.bip01_spine1") == 0)   { outPriority = 2; return int(FJ_Spine1); }
    if (_stricmp(name, "spine_3") == 0)                   { outPriority = 0; return int(FJ_Chest); }
    if (_stricmp(name, "spine_2") == 0)                   { outPriority = 1; return int(FJ_Chest); }
    if (_stricmp(name, "valvebiped.bip01_spine4") == 0)   { outPriority = 2; return int(FJ_Chest); }
    if (_stricmp(name, "valvebiped.bip01_spine2") == 0)   { outPriority = 3; return int(FJ_Chest); }
    if (_stricmp(name, "head_0") == 0)                    { outPriority = 0; return int(FJ_Head); }
    if (_stricmp(name, "valvebiped.bip01_head1") == 0)    { outPriority = 1; return int(FJ_Head); }
    if (_stricmp(name, "neck_0") == 0)                    { outPriority = 2; return int(FJ_Head); }
    if (_stricmp(name, "arm_upper_l") == 0)               { outPriority = 0; return int(FJ_ArmL); }
    if (_stricmp(name, "valvebiped.bip01_l_upperarm") == 0) { outPriority = 1; return int(FJ_ArmL); }
    if (_stricmp(name, "arm_lower_l") == 0)               { outPriority = 0; return int(FJ_ElbowL); }
    if (_stricmp(name, "valvebiped.bip01_l_forearm") == 0){ outPriority = 1; return int(FJ_ElbowL); }
    if (_stricmp(name, "hand_l") == 0)                    { outPriority = 0; return int(FJ_HandL); }
    if (_stricmp(name, "valvebiped.bip01_l_hand") == 0)   { outPriority = 1; return int(FJ_HandL); }
    if (_stricmp(name, "arm_upper_r") == 0)               { outPriority = 0; return int(FJ_ArmR); }
    if (_stricmp(name, "valvebiped.bip01_r_upperarm") == 0) { outPriority = 1; return int(FJ_ArmR); }
    if (_stricmp(name, "arm_lower_r") == 0)               { outPriority = 0; return int(FJ_ElbowR); }
    if (_stricmp(name, "valvebiped.bip01_r_forearm") == 0){ outPriority = 1; return int(FJ_ElbowR); }
    if (_stricmp(name, "hand_r") == 0)                    { outPriority = 0; return int(FJ_HandR); }
    if (_stricmp(name, "valvebiped.bip01_r_hand") == 0)   { outPriority = 1; return int(FJ_HandR); }
    if (_stricmp(name, "leg_upper_l") == 0)               { outPriority = 0; return int(FJ_LegL); }
    if (_stricmp(name, "valvebiped.bip01_l_thigh") == 0)  { outPriority = 1; return int(FJ_LegL); }
    if (_stricmp(name, "leg_lower_l") == 0)               { outPriority = 0; return int(FJ_KneeL); }
    if (_stricmp(name, "valvebiped.bip01_l_calf") == 0)   { outPriority = 1; return int(FJ_KneeL); }
    if (_stricmp(name, "ankle_l") == 0)                   { outPriority = 0; return int(FJ_AnkleL); }
    if (_stricmp(name, "foot_l") == 0)                    { outPriority = 1; return int(FJ_AnkleL); }
    if (_stricmp(name, "valvebiped.bip01_l_foot") == 0)   { outPriority = 2; return int(FJ_AnkleL); }
    if (_stricmp(name, "leg_upper_r") == 0)               { outPriority = 0; return int(FJ_LegR); }
    if (_stricmp(name, "valvebiped.bip01_r_thigh") == 0)  { outPriority = 1; return int(FJ_LegR); }
    if (_stricmp(name, "leg_lower_r") == 0)               { outPriority = 0; return int(FJ_KneeR); }
    if (_stricmp(name, "valvebiped.bip01_r_calf") == 0)   { outPriority = 1; return int(FJ_KneeR); }
    if (_stricmp(name, "ankle_r") == 0)                   { outPriority = 0; return int(FJ_AnkleR); }
    if (_stricmp(name, "foot_r") == 0)                    { outPriority = 1; return int(FJ_AnkleR); }
    if (_stricmp(name, "valvebiped.bip01_r_foot") == 0)   { outPriority = 2; return int(FJ_AnkleR); }
    return -1;
}

bool IsUsableWorldPoint(const RtFloat3& p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
           (std::fabs(p.x) + std::fabs(p.y) + std::fabs(p.z) > 1.0f);
}

void SynthesizeStandingFallbackJoints(const RtFloat3& origin, RtFloat3 outJoints[kFallbackJointCount]) {
    const float x = origin.x, y = origin.y, z = origin.z;
    outJoints[FJ_Pelvis] = {x, y,        z + 36.0f};
    outJoints[FJ_Spine1] = {x, y,        z + 44.0f};
    outJoints[FJ_Chest]  = {x, y,        z + 54.0f};
    outJoints[FJ_Head]   = {x, y,        z + 64.0f};
    outJoints[FJ_ArmL]   = {x, y + 7.5f, z + 53.0f};
    outJoints[FJ_ElbowL] = {x, y + 9.0f, z + 42.0f};
    outJoints[FJ_HandL]  = {x, y + 8.5f, z + 32.0f};
    outJoints[FJ_ArmR]   = {x, y - 7.5f, z + 53.0f};
    outJoints[FJ_ElbowR] = {x, y - 9.0f, z + 42.0f};
    outJoints[FJ_HandR]  = {x, y - 8.5f, z + 32.0f};
    outJoints[FJ_LegL]   = {x, y + 4.5f, z + 34.0f};
    outJoints[FJ_KneeL]  = {x, y + 5.0f, z + 18.0f};
    outJoints[FJ_AnkleL] = {x, y + 5.0f, z +  3.0f};
    outJoints[FJ_LegR]   = {x, y - 4.5f, z + 34.0f};
    outJoints[FJ_KneeR]  = {x, y - 5.0f, z + 18.0f};
    outJoints[FJ_AnkleR] = {x, y - 5.0f, z +  3.0f};
}

// Resolves the 16 canonical humanoid joint world positions from a live CS2 skeleton.
// Returns true if pelvis + >=5 additional body joints are valid & anatomically consistent.
bool ResolveFallbackJointPositions(const std::vector<RtFloat3x4>& worldBones,
                                   const std::vector<std::string>& boneNames,
                                   const RtFloat3& entityOrigin,
                                   bool isRagdoll,
                                   RtFloat3 outJoints[kFallbackJointCount]) {
    int boneIdx[kFallbackJointCount];
    int bestPrio[kFallbackJointCount];
    for (uint32_t j = 0; j < kFallbackJointCount; ++j) {
        boneIdx[j] = -1;
        bestPrio[j] = 999;
    }

    const size_t n = (std::min)(worldBones.size(), boneNames.size());
    for (size_t b = 0; b < n; ++b) {
        int prio = 999;
        const int j = MatchFallbackJointName(boneNames[b].c_str(), prio);
        if (j >= 0 && prio < bestPrio[j]) {
            boneIdx[j] = int(b);
            bestPrio[j] = prio;
        }
    }

    if (boneIdx[FJ_Pelvis] < 0) return false;
    const RtFloat3x4& pm = worldBones[size_t(boneIdx[FJ_Pelvis])];
    const RtFloat3 pelvis = {pm.m[0][3], pm.m[1][3], pm.m[2][3]};
    if (!IsUsableWorldPoint(pelvis)) return false;
    if (!isRagdoll) {
        if (std::fabs(pelvis.x - entityOrigin.x) > 40.0f ||
            std::fabs(pelvis.y - entityOrigin.y) > 40.0f ||
            pelvis.z < entityOrigin.z - 8.0f ||
            pelvis.z > entityOrigin.z + 64.0f)
            return false;
    }

    const float maxSpreadSq = isRagdoll ? (96.0f * 96.0f) : (80.0f * 80.0f);
    bool has[kFallbackJointCount] = {};
    int validCount = 0;
    for (uint32_t j = 0; j < kFallbackJointCount; ++j) {
        if (boneIdx[j] < 0) continue;
        const RtFloat3x4& bm = worldBones[size_t(boneIdx[j])];
        const RtFloat3 p = {bm.m[0][3], bm.m[1][3], bm.m[2][3]};
        if (!IsUsableWorldPoint(p)) continue;
        const float dx = p.x - pelvis.x;
        const float dy = p.y - pelvis.y;
        const float dz = p.z - pelvis.z;
        if (dx * dx + dy * dy + dz * dz > maxSpreadSq) continue;
        outJoints[j] = p;
        has[j] = true;
        ++validCount;
    }
    if (!has[FJ_Pelvis] || validCount < 6) return false;

    // Synthesize any individually missing optional joint from its anatomical parent (never from origin).
    auto addOff = [](const RtFloat3& a, float dx, float dy, float dz) -> RtFloat3 {
        return {a.x + dx, a.y + dy, a.z + dz};
    };
    if (!has[FJ_Chest])  outJoints[FJ_Chest]  = has[FJ_Spine1] ? addOff(outJoints[FJ_Spine1], 0.0f, 0.0f, 10.0f) : addOff(pelvis, 0.0f, 0.0f, 18.0f);
    if (!has[FJ_Spine1]) outJoints[FJ_Spine1] = {0.5f * (pelvis.x + outJoints[FJ_Chest].x),
                                                 0.5f * (pelvis.y + outJoints[FJ_Chest].y),
                                                 0.5f * (pelvis.z + outJoints[FJ_Chest].z)};
    if (!has[FJ_Head])   outJoints[FJ_Head]   = addOff(outJoints[FJ_Chest], 0.0f, 0.0f, 10.0f);
    if (!has[FJ_ArmL])   outJoints[FJ_ArmL]   = addOff(outJoints[FJ_Chest], 0.0f,  7.5f, -1.0f);
    if (!has[FJ_ElbowL]) outJoints[FJ_ElbowL] = addOff(outJoints[FJ_ArmL],  0.0f,  1.5f, -11.0f);
    if (!has[FJ_HandL])  outJoints[FJ_HandL]  = addOff(outJoints[FJ_ElbowL],0.0f, -0.5f, -10.0f);
    if (!has[FJ_ArmR])   outJoints[FJ_ArmR]   = addOff(outJoints[FJ_Chest], 0.0f, -7.5f, -1.0f);
    if (!has[FJ_ElbowR]) outJoints[FJ_ElbowR] = addOff(outJoints[FJ_ArmR],  0.0f, -1.5f, -11.0f);
    if (!has[FJ_HandR])  outJoints[FJ_HandR]  = addOff(outJoints[FJ_ElbowR],0.0f,  0.5f, -10.0f);
    if (!has[FJ_LegL])   outJoints[FJ_LegL]   = addOff(pelvis, 0.0f,  4.5f, -2.0f);
    if (!has[FJ_KneeL])  outJoints[FJ_KneeL]  = addOff(outJoints[FJ_LegL],  0.0f,  0.5f, -16.0f);
    if (!has[FJ_AnkleL]) outJoints[FJ_AnkleL] = addOff(outJoints[FJ_KneeL], 0.0f,  0.0f, -15.0f);
    if (!has[FJ_LegR])   outJoints[FJ_LegR]   = addOff(pelvis, 0.0f, -4.5f, -2.0f);
    if (!has[FJ_KneeR])  outJoints[FJ_KneeR]  = addOff(outJoints[FJ_LegR],  0.0f, -0.5f, -16.0f);
    if (!has[FJ_AnkleR]) outJoints[FJ_AnkleR] = addOff(outJoints[FJ_KneeR], 0.0f,  0.0f, -15.0f);
    return true;
}

// Builds a right-handed 3x4 skinning matrix mapping rest segment (0,0,0)->(0,0,refLen)
// exactly onto world segment A->B with preserved radial cross-section & outward normals.
RtFloat3x4 BuildSegmentTransform(const RtFloat3& a, const RtFloat3& b, float refLen) {
    RtFloat3 d = {b.x - a.x, b.y - a.y, b.z - a.z};
    float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    RtFloat3 axis = {0.0f, 0.0f, 1.0f};
    if (len > 1e-3f && std::isfinite(len)) {
        axis = {d.x / len, d.y / len, d.z / len};
    } else {
        len = (std::max)(refLen, 1.0f);
    }
    const float clampedLen = std::clamp(len, 0.5f, 40.0f);
    const float scaleZ = clampedLen / (std::max)(refLen, 0.5f);

    const RtFloat3 ref = (std::fabs(axis.x) < 0.9f) ? RtFloat3{1.0f, 0.0f, 0.0f} : RtFloat3{0.0f, 1.0f, 0.0f};
    RtFloat3 u = {
        axis.y * ref.z - axis.z * ref.y,
        axis.z * ref.x - axis.x * ref.z,
        axis.x * ref.y - axis.y * ref.x
    };
    const float uLen = std::sqrt(u.x * u.x + u.y * u.y + u.z * u.z);
    if (uLen > 1e-5f) { u.x /= uLen; u.y /= uLen; u.z /= uLen; }
    const RtFloat3 v = {
        axis.y * u.z - axis.z * u.y,
        axis.z * u.x - axis.x * u.z,
        axis.x * u.y - axis.y * u.x
    };

    RtFloat3x4 out{};
    out.m[0][0] = u.x; out.m[0][1] = v.x; out.m[0][2] = axis.x * scaleZ; out.m[0][3] = a.x;
    out.m[1][0] = u.y; out.m[1][1] = v.y; out.m[1][2] = axis.y * scaleZ; out.m[1][3] = a.y;
    out.m[2][0] = u.z; out.m[2][1] = v.z; out.m[2][2] = axis.z * scaleZ; out.m[2][3] = a.z;
    return out;
}

RtFloat3x4 BuildFallbackSegmentMatrix(uint32_t segIdx, const RtFloat3 joints[kFallbackJointCount]) {
    const FallbackSegment& seg = kFallbackSegments[segIdx];
    if (seg.from != seg.to) {
        return BuildSegmentTransform(joints[seg.from], joints[seg.to], seg.refLen);
    }
    // Head/helmet segment: orient along chest->head axis so standing, crouching & ragdoll heads track accurately.
    const RtFloat3& head = joints[FJ_Head];
    const RtFloat3& chest = joints[FJ_Chest];
    RtFloat3 up = {head.x - chest.x, head.y - chest.y, head.z - chest.z};
    const float upLen = std::sqrt(up.x * up.x + up.y * up.y + up.z * up.z);
    if (upLen > 1e-3f && std::isfinite(upLen)) {
        up.x /= upLen; up.y /= upLen; up.z /= upLen;
    } else {
        up = {0.0f, 0.0f, 1.0f};
    }
    const RtFloat3 p0 = {head.x - up.x * 0.5f, head.y - up.y * 0.5f, head.z - up.z * 0.5f};
    const RtFloat3 p1 = {head.x + up.x * 4.5f, head.y + up.y * 4.5f, head.z + up.z * 4.5f};
    return BuildSegmentTransform(p0, p1, seg.refLen);
}

bool IsFinite3(const RtFloat3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool IsFinite3x4(const RtFloat3x4& m) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            if (!std::isfinite(m.m[r][c])) return false;
    return true;
}

RtFloat3x4 Identity3x4() {
    RtFloat3x4 out{};
    out.m[0][0] = 1.0f; out.m[1][1] = 1.0f; out.m[2][2] = 1.0f;
    return out;
}

RtFloat3x4 Translation3x4(float dx, float dy, float dz) {
    RtFloat3x4 out = Identity3x4();
    out.m[0][3] = dx;
    out.m[1][3] = dy;
    out.m[2][3] = dz;
    return out;
}

D3D12_RESOURCE_BARRIER TransitionBarrier(ID3D12Resource* res,
                                         D3D12_RESOURCE_STATES before,
                                         D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
}

D3D12_RESOURCE_BARRIER UavBarrier(ID3D12Resource* res) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = res;
    return b;
}

uint32_t AlignUp(uint32_t value, uint32_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

uint64_t AlignUp64(uint64_t value, uint64_t alignment) {
    return (value + alignment - 1ull) & ~(alignment - 1ull);
}

// Pure-POD SEH helpers (zero C++ destructors inside __try to stay MSVC /MDd C2712-clean).
bool ReadModelNameSafe(unsigned char* modelState, char* outBuf, size_t outCap) {
    if (!modelState || !outBuf || outCap < 2) return false;
    outBuf[0] = '\0';
    const ptrdiff_t nameOff = g_clientDllOffsets.ModelChain.m_ModelName;
    if (!nameOff) return false;
    __try {
        const char* s = *reinterpret_cast<const char* const*>(modelState + nameOff);
        if (reinterpret_cast<uintptr_t>(s) < 0x10000) return false;
        size_t i = 0;
        for (; i + 1 < outCap && s[i] != '\0'; ++i) {
            if (static_cast<unsigned char>(s[i]) < 0x20 || static_cast<unsigned char>(s[i]) > 0x7e)
                return false;
            outBuf[i] = s[i];
        }
        outBuf[i] = '\0';
        return i > 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outBuf[0] = '\0';
        return false;
    }
}

bool ReadEntityOriginSafe(CEntityInstance* ent, float outOrigin[3]) {
    if (!ent) return false;
    __try {
        float x = 0.0f, y = 0.0f, z = 0.0f;
        ent->GetOrigin(x, y, z);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
        if (std::fabs(x) > 1e6f || std::fabs(y) > 1e6f || std::fabs(z) > 1e6f) return false;
        outOrigin[0] = x; outOrigin[1] = y; outOrigin[2] = z;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// SEH-guarded partial bone reader: never rejects the entire skeleton because one
// tail/cloth/jiggle/helper bone is NaN or lies past CModelState's active pose array.
int ReadBoneRawArrayPartialSafe(unsigned char* modelState, int count,
                                float* outPos3, float* outQuat4, uint8_t* outValid) {
    if (!modelState || count <= 0 || !outPos3 || !outQuat4 || !outValid) return 0;
    int scanned = 0;
    __try {
        const unsigned char* arr = *reinterpret_cast<const unsigned char* const*>(
            modelState + ModelPoseAccess::kModelWorldPose);
        if (reinterpret_cast<uintptr_t>(arr) < 0x10000) return 0;
        for (int b = 0; b < count; ++b) {
            const float* r = reinterpret_cast<const float*>(arr + size_t(b) * ModelPoseAccess::kModelBoneStride);
            const float px = r[0], py = r[1], pz = r[2];
            const float qx = r[4], qy = r[5], qz = r[6], qw = r[7];
            scanned = b + 1;
            if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz)) {
                outPos3[b * 3 + 0] = 0.0f;
                outPos3[b * 3 + 1] = 0.0f;
                outPos3[b * 3 + 2] = 0.0f;
                outQuat4[b * 4 + 0] = 0.0f;
                outQuat4[b * 4 + 1] = 0.0f;
                outQuat4[b * 4 + 2] = 0.0f;
                outQuat4[b * 4 + 3] = 1.0f;
                outValid[b] = 0u;
                continue;
            }
            outPos3[b * 3 + 0] = px;
            outPos3[b * 3 + 1] = py;
            outPos3[b * 3 + 2] = pz;
            if (std::isfinite(qx) && std::isfinite(qy) && std::isfinite(qz) && std::isfinite(qw)) {
                outQuat4[b * 4 + 0] = qx;
                outQuat4[b * 4 + 1] = qy;
                outQuat4[b * 4 + 2] = qz;
                outQuat4[b * 4 + 3] = qw;
            } else {
                outQuat4[b * 4 + 0] = 0.0f;
                outQuat4[b * 4 + 1] = 0.0f;
                outQuat4[b * 4 + 2] = 0.0f;
                outQuat4[b * 4 + 3] = 1.0f;
            }
            outValid[b] = 1u;
        }
        return scanned;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return scanned;
    }
}

int CollectChildWearableEntitiesSafe(CEntityInstance* parent, CEntityInstance** outChildren, int maxOut) {
    if (!parent || !outChildren || maxOut <= 0) return 0;
    const auto& be = g_clientDllOffsets.C_BaseEntity;
    const auto& sn = g_clientDllOffsets.CGameSceneNode;
    if (!be.m_pGameSceneNode || !sn.m_pChild || !sn.m_pNextSibling || !sn.m_pOwner) return 0;
    int count = 0;
    __try {
        unsigned char* rootNode = *reinterpret_cast<unsigned char**>(
            reinterpret_cast<unsigned char*>(parent) + be.m_pGameSceneNode);
        if (reinterpret_cast<uintptr_t>(rootNode) < 0x10000) return 0;
        unsigned char* child = *reinterpret_cast<unsigned char**>(rootNode + sn.m_pChild);
        int guard = 0;
        while (reinterpret_cast<uintptr_t>(child) >= 0x10000 && count < maxOut && guard++ < 32) {
            CEntityInstance* owner = *reinterpret_cast<CEntityInstance**>(child + sn.m_pOwner);
            if (reinterpret_cast<uintptr_t>(owner) >= 0x10000 && owner != parent) {
                outChildren[count++] = owner;
            }
            child = *reinterpret_cast<unsigned char**>(child + sn.m_pNextSibling);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return count;
    }
    return count;
}

uint32_t ReadEntityHandleSafe(CEntityInstance* ent) {
    if (!ent) return 0u;
    __try {
        return uint32_t(ent->GetHandle().ToInt());
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0u;
    }
}

uint32_t ReadActiveWeaponHandleSafe(CEntityInstance* pawn) {
    if (!pawn) return 0u;
    __try {
        const auto h = pawn->GetActiveWeaponHandle();
        return h.IsValid() ? uint32_t(h.ToInt()) : 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0u;
    }
}

// A player who joined mid-round has full health and no spawned body: the game hides the pawn, so it must cast nothing.
// Holstered guns the game hides are the same.
bool IsHiddenByGameSafe(CEntityInstance* ent, uint32_t& effects, uint32_t& lifeState) {
    effects = lifeState = 0u;
    __try {
        const auto& be = g_clientDllOffsets.C_BaseEntity;
        const auto* p = reinterpret_cast<const unsigned char*>(ent);
        if (be.m_fEffects) effects = *reinterpret_cast<const uint32_t*>(p + be.m_fEffects);
        if (be.m_lifeState) lifeState = p[be.m_lifeState];
        return (effects & 0x20u) != 0u; // EF_NODRAW
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uint32_t ReadOwnerHandleSafe(CEntityInstance* ent) {
    const auto offset = g_clientDllOffsets.C_BaseEntity.m_hOwnerEntity;
    if (!ent || !offset) return 0u;
    __try {
        return *reinterpret_cast<const uint32_t*>(reinterpret_cast<const unsigned char*>(ent) + offset);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0u;
    }
}

bool IsPawnAliveSafe(CEntityInstance* pawn) {
    if (!pawn) return false;
    __try {
        return pawn->IsPlayerPawn() && pawn->GetHealth() > 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Checks whether a live player skeleton pose is consistent with entity origin
// (matches EnvironmentScene.cpp:1305 — checks ONLY matched core anatomical body bones,
// never arbitrary raw bones [0..63] which include unposed (0,0,0) IK/root/helper slots!).
bool ValidateSkeletonFreshness(const std::vector<RtFloat3x4>& bones,
                               const std::vector<std::string>& boneNames,
                               const std::vector<uint8_t>& boneValid,
                               int pelvisIdx,
                               const RtFloat3& entityOrigin,
                               bool isRagdoll) {
    if (bones.empty()) return false;

    int coreIdx[kFallbackJointCount];
    int corePrio[kFallbackJointCount];
    for (uint32_t j = 0; j < kFallbackJointCount; ++j) {
        coreIdx[j] = -1;
        corePrio[j] = 999;
    }
    const size_t n = (std::min)(bones.size(), boneNames.size());
    for (size_t b = 0; b < n; ++b) {
        int prio = 999;
        const int j = MatchFallbackJointName(boneNames[b].c_str(), prio);
        if (j >= 0 && prio < corePrio[j]) {
            coreIdx[j] = int(b);
            corePrio[j] = prio;
        }
    }

    int coreMatchedCount = 0;
    for (uint32_t j = 0; j < kFallbackJointCount; ++j) {
        if (coreIdx[j] >= 0) ++coreMatchedCount;
    }

    const int rootIdx = (coreIdx[FJ_Pelvis] >= 0) ? coreIdx[FJ_Pelvis]
                      : ((pelvisIdx >= 0 && pelvisIdx < int(bones.size())) ? pelvisIdx : 0);
    if (rootIdx < 0 || size_t(rootIdx) >= bones.size()) return false;
    if (size_t(rootIdx) < boneValid.size() && boneValid[size_t(rootIdx)] == 0u) return false;

    const RtFloat3 pelvis = {bones[size_t(rootIdx)].m[0][3],
                             bones[size_t(rootIdx)].m[1][3],
                             bones[size_t(rootIdx)].m[2][3]};
    if (!IsUsableWorldPoint(pelvis)) return false;

    if (!isRagdoll) {
        if (std::fabs(pelvis.x - entityOrigin.x) > 40.0f ||
            std::fabs(pelvis.y - entityOrigin.y) > 40.0f ||
            pelvis.z < entityOrigin.z - 8.0f ||
            pelvis.z > entityOrigin.z + 64.0f)
            return false;
    }

    // Humanoid rig: validate only the matched core body bones (same contract as EnvironmentScene::ReadLiveBody).
    if (coreMatchedCount >= 6) {
        const float maxSpreadSq = isRagdoll ? (96.0f * 96.0f) : (80.0f * 80.0f);
        int validUsableCore = 0;
        for (uint32_t j = 0; j < kFallbackJointCount; ++j) {
            const int b = coreIdx[j];
            if (b < 0 || size_t(b) >= bones.size()) continue;
            if (size_t(b) < boneValid.size() && boneValid[size_t(b)] == 0u) continue;
            const RtFloat3 p = {bones[size_t(b)].m[0][3], bones[size_t(b)].m[1][3], bones[size_t(b)].m[2][3]};
            if (!IsUsableWorldPoint(p)) continue;
            const float dx = p.x - pelvis.x;
            const float dy = p.y - pelvis.y;
            const float dz = p.z - pelvis.z;
            if (dx * dx + dy * dy + dz * dz > maxSpreadSq)
                return false;
            ++validUsableCore;
        }
        return validUsableCore >= 6;
    }

    // Non-humanoid rig (weapon / prop): root bone within 64 HU of entity origin is sufficient.
    const float dx = pelvis.x - entityOrigin.x;
    const float dy = pelvis.y - entityOrigin.y;
    const float dz = pelvis.z - entityOrigin.z;
    return (dx * dx + dy * dy + dz * dz) <= (64.0f * 64.0f);
}

bool CaptureSingleEntityPose(CEntityInstance* ent,
                             uint32_t entityHandle,
                             uint32_t parentHandle,
                             uint32_t mask,
                             uint32_t flags,
                             bool isFpBody,
                             bool isRagdoll,
                             bool isWeapon,
                             RtActorPoseSnapshot& out) {
    float originArr[3] = {0.0f, 0.0f, 0.0f};
    if (!ReadEntityOriginSafe(ent, originArr)) return false;

    unsigned char* ms = ModelPoseAccess::ModelStateOf(ent);
    if (!ms) return false;
    const void* model = ModelPoseAccess::ModelOf(ms);

    char modelNameBuf[256] = {};
    ReadModelNameSafe(ms, modelNameBuf, sizeof(modelNameBuf));

    int boneCount = 0;
    int pelvisIdx = -1;
    std::vector<std::string> boneNames;

    const char* const* names = nullptr;
    const int16_t* parents = nullptr;
    if (model && ModelPoseAccess::ReadTablePointers(model, names, parents)) {
        boneNames.reserve(160);
        for (int b = 0; b < 512; ++b) {
            char bname[128] = {};
            int parent = -1;
            if (!ModelPoseAccess::ReadBoneEntry(names, parents, b, bname, sizeof(bname), parent) ||
                parent >= b || parent < -1)
                break;
            if (pelvisIdx < 0 && (_stricmp(bname, "pelvis") == 0 || _stricmp(bname, "valvebiped.bip01_pelvis") == 0))
                pelvisIdx = b;
            boneNames.emplace_back(bname);
            ++boneCount;
        }
    }
    if (boneCount <= 0) {
        // Unrigged prop/weapon keeps a single root bone at entity origin.
        // Primary pawns / ragdolls with boneCount==0 do NOT yet have a loaded skeleton:
        // mark poseFresh=false so we never poison lastValidWorldBones or boneRemap with a 1-bone stub!
        const bool isPrimaryBody = (parentHandle == 0u && !isWeapon);
        out.entityHandle = entityHandle;
        out.parentHandle = parentHandle;
        out.modelKey = modelNameBuf[0] ? std::string(modelNameBuf) : std::string(kFallbackModelKey);
        out.origin = {originArr[0], originArr[1], originArr[2]};
        out.worldBones = isPrimaryBody ? std::vector<RtFloat3x4>{} : std::vector<RtFloat3x4>{Translation3x4(originArr[0], originArr[1], originArr[2])};
        out.boneNames = isPrimaryBody ? std::vector<std::string>{} : std::vector<std::string>{"root"};
        out.instanceMask = mask;
        out.instanceFlags = flags;
        out.poseFresh = !isPrimaryBody;
        out.isFirstPersonBody = isFpBody;
        out.isRagdoll = isRagdoll;
        out.isWeapon = isWeapon;
        return true;
    }

    std::vector<float> posBuf(size_t(boneCount) * 3u, 0.0f);
    std::vector<float> quatBuf(size_t(boneCount) * 4u, 0.0f);
    std::vector<uint8_t> validBuf(size_t(boneCount), 0u);
    const int scannedBones = ReadBoneRawArrayPartialSafe(
        ms, boneCount, posBuf.data(), quatBuf.data(), validBuf.data());

    out.entityHandle = entityHandle;
    out.parentHandle = parentHandle;
    out.modelKey = modelNameBuf[0] ? std::string(modelNameBuf) : std::string(kFallbackModelKey);
    out.origin = {originArr[0], originArr[1], originArr[2]};
    out.instanceMask = mask;
    out.instanceFlags = flags;
    out.isFirstPersonBody = isFpBody;
    out.isRagdoll = isRagdoll;
    out.isWeapon = isWeapon;
    if (scannedBones < boneCount) {
        boneNames.resize(size_t((std::max)(scannedBones, 0)));
    }
    out.boneNames = std::move(boneNames);

    if (scannedBones > 0) {
        out.worldBones.resize(size_t(scannedBones));
        for (int b = 0; b < scannedBones; ++b) {
            out.worldBones[size_t(b)] = RtQuatPosToMatrix3x4(&posBuf[size_t(b) * 3u], &quatBuf[size_t(b) * 4u]);
        }
        out.poseFresh = ValidateSkeletonFreshness(
            out.worldBones, out.boneNames, validBuf, pelvisIdx, out.origin, isRagdoll);

        // Sanitize any invalid or unposed (0,0,0) helper bones to pelvis/origin so registered
        // .vmdl_c models never stretch stray vertices toward the map origin.
        const RtFloat3x4 safeAnchor =
            (pelvisIdx >= 0 && pelvisIdx < scannedBones && validBuf[size_t(pelvisIdx)] != 0u)
                ? out.worldBones[size_t(pelvisIdx)]
                : Translation3x4(originArr[0], originArr[1], originArr[2]);
        const bool originFarFromZero =
            (std::fabs(originArr[0]) + std::fabs(originArr[1]) + std::fabs(originArr[2]) > 64.0f);
        for (int b = 0; b < scannedBones; ++b) {
            const RtFloat3 bp = {out.worldBones[size_t(b)].m[0][3],
                                 out.worldBones[size_t(b)].m[1][3],
                                 out.worldBones[size_t(b)].m[2][3]};
            if (validBuf[size_t(b)] == 0u || (originFarFromZero && !IsUsableWorldPoint(bp))) {
                out.worldBones[size_t(b)] = safeAnchor;
            }
        }
    } else {
        out.worldBones.clear();
        out.poseFresh = false;
    }
    return true;
}

void AppendCapsuleMesh(std::vector<RestSkinVertex>& verts,
                       std::vector<uint32_t>& indices,
                       RtFloat3 p0, RtFloat3 p1, float radius,
                       uint8_t boneIdx) {
    constexpr int kSegs = 8;
    constexpr float kPi = 3.14159265358979323846f;
    const uint32_t base = uint32_t(verts.size());

    RtFloat3 axis = {p1.x - p0.x, p1.y - p0.y, p1.z - p0.z};
    float len = std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
    if (len < 1e-4f) axis = {0.0f, 0.0f, 1.0f};
    else { axis.x /= len; axis.y /= len; axis.z /= len; }

    RtFloat3 ref = std::fabs(axis.x) < 0.9f ? RtFloat3{1, 0, 0} : RtFloat3{0, 1, 0};
    RtFloat3 u = {
        axis.y * ref.z - axis.z * ref.y,
        axis.z * ref.x - axis.x * ref.z,
        axis.x * ref.y - axis.y * ref.x
    };
    float uLen = std::sqrt(u.x * u.x + u.y * u.y + u.z * u.z);
    if (uLen > 1e-5f) { u.x /= uLen; u.y /= uLen; u.z /= uLen; }
    RtFloat3 v = {
        axis.y * u.z - axis.z * u.y,
        axis.z * u.x - axis.x * u.z,
        axis.x * u.y - axis.y * u.x
    };

    const uint32_t packedIdx = uint32_t(boneIdx);
    const uint32_t packedW   = 0x000000FFu;

    for (int ring = 0; ring < 2; ++ring) {
        const RtFloat3 c = (ring == 0) ? p0 : p1;
        for (int s = 0; s < kSegs; ++s) {
            const float a = (2.0f * kPi * float(s)) / float(kSegs);
            const float ca = std::cos(a), sa = std::sin(a);
            const RtFloat3 n = {
                u.x * ca + v.x * sa,
                u.y * ca + v.y * sa,
                u.z * ca + v.z * sa
            };
            RestSkinVertex rv{};
            rv.pos = {c.x + n.x * radius, c.y + n.y * radius, c.z + n.z * radius};
            rv.uv  = {float(s) / float(kSegs), float(ring)};
            rv.octNormal = RtPackOctNormal(n.x, n.y, n.z);
            rv.colorBlend = 0xFFFFFFFFu;
            rv.packedBoneIndices = packedIdx;
            rv.packedBoneWeights = packedW;
            verts.push_back(rv);
        }
    }

    // End caps centers
    const uint32_t cap0 = uint32_t(verts.size());
    verts.push_back({{p0.x - axis.x * radius * 0.5f, p0.y - axis.y * radius * 0.5f, p0.z - axis.z * radius * 0.5f},
                     {0.5f, 0.0f}, RtPackOctNormal(-axis.x, -axis.y, -axis.z), 0xFFFFFFFFu, packedIdx, packedW});
    const uint32_t cap1 = uint32_t(verts.size());
    verts.push_back({{p1.x + axis.x * radius * 0.5f, p1.y + axis.y * radius * 0.5f, p1.z + axis.z * radius * 0.5f},
                     {0.5f, 1.0f}, RtPackOctNormal(axis.x, axis.y, axis.z), 0xFFFFFFFFu, packedIdx, packedW});

    for (int s = 0; s < kSegs; ++s) {
        const uint32_t sNext = uint32_t((s + 1) % kSegs);
        const uint32_t b0 = base + uint32_t(s);
        const uint32_t b1 = base + sNext;
        const uint32_t t0 = base + uint32_t(kSegs) + uint32_t(s);
        const uint32_t t1 = base + uint32_t(kSegs) + sNext;
        indices.push_back(b0); indices.push_back(b1); indices.push_back(t1);
        indices.push_back(b0); indices.push_back(t1); indices.push_back(t0);
        indices.push_back(cap0); indices.push_back(b1); indices.push_back(b0);
        indices.push_back(cap1); indices.push_back(t0); indices.push_back(t1);
    }
}

} // namespace

RtFloat3x4 RtQuatPosToMatrix3x4(const float pos[3], const float q[4]) {
    float x = q[0], y = q[1], z = q[2], w = q[3];
    const float lenSq = x * x + y * y + z * z + w * w;
    if (lenSq > 1e-10f && std::isfinite(lenSq)) {
        const float inv = 1.0f / std::sqrt(lenSq);
        x *= inv; y *= inv; z *= inv; w *= inv;
    } else {
        x = y = z = 0.0f; w = 1.0f;
    }
    const float xx = x * x, yy = y * y, zz = z * z;
    const float xy = x * y, xz = x * z, yz = y * z;
    const float wx = w * x, wy = w * y, wz = w * z;

    RtFloat3x4 out{};
    out.m[0][0] = 1.0f - 2.0f * (yy + zz);
    out.m[0][1] = 2.0f * (xy - wz);
    out.m[0][2] = 2.0f * (xz + wy);
    out.m[0][3] = pos[0];

    out.m[1][0] = 2.0f * (xy + wz);
    out.m[1][1] = 1.0f - 2.0f * (xx + zz);
    out.m[1][2] = 2.0f * (yz - wx);
    out.m[1][3] = pos[1];

    out.m[2][0] = 2.0f * (xz - wy);
    out.m[2][1] = 2.0f * (yz + wx);
    out.m[2][2] = 1.0f - 2.0f * (xx + yy);
    out.m[2][3] = pos[2];
    return out;
}

RtFloat3x4 RtMultiply3x4(const RtFloat3x4& a, const RtFloat3x4& b) {
    RtFloat3x4 r{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
        }
        r.m[i][3] = a.m[i][0] * b.m[0][3] + a.m[i][1] * b.m[1][3] + a.m[i][2] * b.m[2][3] + a.m[i][3];
    }
    return r;
}

RtFloat3x4 RtInvertRigid3x4(const RtFloat3x4& m) {
    RtFloat3x4 inv{};
    // Transpose 3x3 rotation block
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            inv.m[i][j] = m.m[j][i];
    // -R^T * t
    for (int i = 0; i < 3; ++i) {
        inv.m[i][3] = -(inv.m[i][0] * m.m[0][3] + inv.m[i][1] * m.m[1][3] + inv.m[i][2] * m.m[2][3]);
    }
    return inv;
}

RtActorRestModelDesc BuildProceduralHumanoidFallbackModel(uint32_t defaultMatId) {
    RtActorRestModelDesc desc;
    desc.modelKey = kFallbackModelKey;
    desc.defaultMatId = defaultMatId;
    desc.boneNames.assign(kFallbackBoneNames, kFallbackBoneNames + kFallbackBoneCount);
    desc.invBindPoses.resize(kFallbackSegCount, Identity3x4());

    // 16 canonical joint-to-joint capsules along +Z [0 .. refLen]; RecordSkinAndBlasUpdate
    // orients each segment directly from live world joint A -> B (immune to CS2 bone axis quirks).
    for (uint32_t seg = 0u; seg < kFallbackSegCount; ++seg) {
        const FallbackSegment& s = kFallbackSegments[seg];
        AppendCapsuleMesh(desc.vertices, desc.indices,
                          {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, s.refLen},
                          s.radius, uint8_t(seg));
    }

    desc.triMaterialIds.assign(desc.indices.size() / 3u, uint16_t(defaultMatId & 0xFFFFu));
    return desc;
}

void CollectActorSnapshots_MainThread(float dt, RtActorFrameSnapshot& outSnapshot) {
    outSnapshot.actors.clear();
    outSnapshot.dt = (std::isfinite(dt) && dt > 1e-5f) ? dt : (1.0f / 64.0f);
    if (!AfxEntityRegistry_Ready()) return;

    int observerTarget = -1;
    const uint8_t obsMode = AfxGetLocalObserverState(&observerTarget);
    const int spectatedIdx = AfxGetSpectatedPawnIndex();
    CEntityInstance* localViewer = AfxGetLocalViewerPawn();
    const uint32_t localViewerHandle = ReadEntityHandleSafe(localViewer);

    // obsMode: 0 = OBS_MODE_NONE (local live play), 2 = OBS_MODE_IN_EYE (first-person spectate),
    // 3 = OBS_MODE_CHASE (third-person), 4 = OBS_MODE_ROAMING (free camera).
    const bool inFirstPerson = (obsMode == 0u) || (obsMode == 2u) ||
                               (spectatedIdx >= 0 && obsMode != 3u && obsMode != 4u);

    std::unordered_map<uint32_t, bool> seenHandles;
    seenHandles.reserve(RtActorSkinSystem::kMaxActiveActors);

    static uint32_t logFrame = 0u;
    const bool logActors = MvmDebugLog_Active() && (logFrame++ % 32u) == 0u;

    auto tryAddEntity = [&](CEntityInstance* ent, uint32_t parentHandle,
                            uint32_t mask, uint32_t flags,
                            bool isFpBody, bool isRagdoll, bool isWeapon) {
        if (!ent || outSnapshot.actors.size() >= RtActorSkinSystem::kMaxActiveActors) return;
        const uint32_t h = ReadEntityHandleSafe(ent);
        if (h == 0u || seenHandles.count(h)) return;
        uint32_t effects = 0u, lifeState = 0u;
        if (!isFpBody && IsHiddenByGameSafe(ent, effects, lifeState)) return;
        RtActorPoseSnapshot snap;
        if (CaptureSingleEntityPose(ent, h, parentHandle, mask, flags, isFpBody, isRagdoll, isWeapon, snap)) {
            seenHandles.emplace(h, true);
            outSnapshot.actors.push_back(std::move(snap));
        }
    };

    // 1. Living player pawns.
    bool hasFpOrigin = false;
    float fpOrigin[3] = {0.0f, 0.0f, 0.0f};
    if (inFirstPerson && localViewer) {
        hasFpOrigin = ReadEntityOriginSafe(localViewer, fpOrigin);
    }

    // The scene has a fixed number of places and a player fills several (gloves, holstered guns, knife). Every body goes
    // in before any of that, or in a full match most players get no place and cast no shadow.
    struct LivePawn { CEntityInstance* pawn; uint32_t handle, mask, flags; bool isFp; };
    std::vector<LivePawn> livePawns;
    std::vector<uint32_t> hiddenPawns; // their guns are hidden with them

    for (const auto& entry : AfxEntityRegistry_PlayerPawns()) {
        CEntityInstance* pawn = AfxResolveTrackedEntity(entry);
        if (!pawn || !IsPawnAliveSafe(pawn)) continue;

        const uint32_t pawnHandle = ReadEntityHandleSafe(pawn);
        const bool isFp = inFirstPerson && ((spectatedIdx >= 0 && entry.index == spectatedIdx) ||
                                            (spectatedIdx < 0 && pawnHandle == localViewerHandle));
        uint32_t effects = 0u, lifeState = 0u;
        const bool hidden = IsHiddenByGameSafe(pawn, effects, lifeState);
        if (logActors)
            MvmDebugLog_Linef("rt.actors", "player handle=%08x effects=%x life=%u firstperson=%d",
                              pawnHandle, effects, lifeState, int(isFp));
        if (!isFp && (hidden || lifeState != 0u)) {
            hiddenPawns.push_back(pawnHandle);
            continue;
        }
        if (isFp) {
            hasFpOrigin = ReadEntityOriginSafe(pawn, fpOrigin) || hasFpOrigin;
        }
        const uint32_t mask  = isFp ? RT_MASK_FP_BODY : RT_MASK_DYNAMIC_ACTORS;
        const uint32_t flags = RT_INST_FLAG_SKINNED | RT_INST_FLAG_DYNAMIC_ACTOR |
                               (isFp ? RT_INST_FLAG_FP_BODY : 0u);

        tryAddEntity(pawn, 0u, mask, flags, isFp, false, false);
        livePawns.push_back({pawn, pawnHandle, mask, flags, isFp});
    }

    // 2. Client-side ragdolls / corpses.
    for (const auto& entry : AfxEntityRegistry_Ragdolls()) {
        CEntityInstance* rag = AfxResolveTrackedEntity(entry);
        if (!rag) continue;
        tryAddEntity(rag, 0u, RT_MASK_DYNAMIC_ACTORS,
                     RT_INST_FLAG_SKINNED | RT_INST_FLAG_DYNAMIC_ACTOR,
                     false, true, false);
    }

    // 3. Held third-person weapons, then gloves, holstered guns and other attachments.
    for (const LivePawn& p : livePawns) {
        const uint32_t weapHandle = ReadActiveWeaponHandleSafe(p.pawn);
        if (weapHandle == 0u) continue;
        if (CEntityInstance* weap = AfxGetEntityFromIndexSafe(int(weapHandle & 0x7FFFu)))
            tryAddEntity(weap, p.handle, p.mask, p.flags, p.isFp, false, true);
    }
    for (const LivePawn& p : livePawns) {
        CEntityInstance* children[16] = {};
        const int childCount = CollectChildWearableEntitiesSafe(p.pawn, children, 16);
        for (int c = 0; c < childCount; ++c)
            tryAddEntity(children[c], p.handle, p.mask, p.flags, p.isFp, false, false);
    }

    // 4. Dropped / world weapons (skip local FP player's holstered weapons within 24 HU of FP origin).
    for (const auto& entry : AfxEntityRegistry_Weapons()) {
        CEntityInstance* weap = AfxResolveTrackedEntity(entry);
        if (!weap) continue;
        const uint32_t owner = ReadOwnerHandleSafe(weap);
        if (std::find(hiddenPawns.begin(), hiddenPawns.end(), owner) != hiddenPawns.end()) continue;
        if (inFirstPerson && hasFpOrigin) {
            float wOrg[3] = {0.0f, 0.0f, 0.0f};
            if (ReadEntityOriginSafe(weap, wOrg)) {
                const float dx = wOrg[0] - fpOrigin[0];
                const float dy = wOrg[1] - fpOrigin[1];
                const float dz = wOrg[2] - fpOrigin[2];
                if (dx * dx + dy * dy + dz * dz < 24.0f * 24.0f) continue;
            }
        }
        tryAddEntity(weap, 0u, RT_MASK_DYNAMIC_ACTORS,
                     RT_INST_FLAG_SKINNED | RT_INST_FLAG_DYNAMIC_ACTOR,
                     false, false, true);
    }
}

// ============================================================================
// RtActorSkinSystem::Impl
// ============================================================================
struct RtActorSkinSystem::Impl {
    struct RegisteredModelGpu {
        std::string              modelKey;
        uint32_t                 vertexCount = 0u;
        uint32_t                 indexCount = 0u;
        uint32_t                 defaultMatId = 0u;
        std::vector<std::string> boneNames;
        std::vector<RtFloat3x4>  invBindPoses;
        ComPtr<ID3D12Resource>   restVerts;
        ComPtr<ID3D12Resource>   indices;
        ComPtr<ID3D12Resource>   triMatIds;
        ComPtr<ID3D12Resource>   uploadKeepAlive[3]; // kept alive until upload fence retires
    };

    struct ActorGpuSlot {
        uint32_t                entityHandle = 0u;
        std::string             modelKey;
        const RegisteredModelGpu* model = nullptr;

        ComPtr<ID3D12Resource>  verts[2]; // ping-pong RayVertex[vertexCount]
        ComPtr<ID3D12Resource>  blas;     // ALLOW_UPDATE | PREFER_FAST_BUILD
        uint64_t                blasBytes = 0;
        uint64_t                blasScratchBytes = 0;
        bool                    blasBuilt = false;

        // History & off-frustum re-anchor state
        std::vector<RtFloat3x4>  lastValidWorldBones;
        std::vector<std::string> lastValidBoneNames;
        std::vector<int>         boneRemap; // modelBoneIdx -> runtimeBoneIdx (-1 if unmatched)
        std::string              boneRemapSourceKey;
        size_t                   boneRemapSourceCount = 0u;
        int                      boneRemapFallbackIdx = 0;
        bool                     hasFreshSkeleton = false;
        RtFloat3                 lastValidOrigin = {0, 0, 0};
        RtFloat3                 prevOrigin = {0, 0, 0};
        RtFloat3x4               currToPrev = Identity3x4();
        RtFloat3x4               reanchorDelta = Identity3x4();

        uint32_t                bonePaletteOffset = 0u;
        uint32_t                boneCount = 1u;
        uint32_t                instanceMask = RT_MASK_DYNAMIC_ACTORS;
        uint32_t                instanceFlags = 0u;
        uint32_t                overrideMatId = RT_INVALID_INDEX;
        uint32_t                currBufIdx = 0u;
        uint32_t                prevBufIdx = 1u;
        uint32_t                idleFrames = 0u;
        bool                    activeThisFrame = false;
        bool                    hasPrevPose = false;
        bool                    disoccludedThisFrame = false;
        bool                    staleReanchored = false;
    };

    struct FrameUploadSlot {
        ComPtr<ID3D12Resource> boneUpload;
        RtFloat3x4*            boneMapped = nullptr;
        ComPtr<ID3D12Resource> velCbUpload;
        uint8_t*               velCbMapped = nullptr;
    };

    ComPtr<ID3D12Device5>       device;
    ComPtr<ID3D12RootSignature> skinRootSig;
    ComPtr<ID3D12RootSignature> velRootSig;
    ComPtr<ID3D12PipelineState> skinPso;
    ComPtr<ID3D12PipelineState> copyPrevPso;
    ComPtr<ID3D12PipelineState> unpackVmPso;
    ComPtr<ID3D12PipelineState> velRevZPso;
    ComPtr<ID3D12PipelineState> velFwdZPso;
    ComPtr<ID3D12PipelineState> velNoDsvPso;

    // Shader-visible CBV/SRV/UAV descriptor slice (inside RtDxrContext::BindlessHeap()
    // when externalDescSlice is supplied, else private fallback heap).
    static constexpr uint32_t kSkinTableStride = 6u;
    static constexpr uint32_t kVelTableStride  = 5u;

    ComPtr<ID3D12DescriptorHeap> privateDescHeap;
    ID3D12DescriptorHeap*        activeDescHeap = nullptr;
    uint32_t                     descBaseIndex = 0u;
    uint32_t                     maxActorsInHeap = kMaxActiveActors;
    uint32_t                     descPerFrame = (kMaxActiveActors + 2u) * (kSkinTableStride + kVelTableStride);
    uint32_t                     descInc = 0u;
    bool                         usingExternalHeap = false;

    // 1-element dummy fallback resources so unbound SRV/UAV slots are always valid.
    ComPtr<ID3D12Resource>       dummyBuf;
    ComPtr<ID3D12Resource>       dummyUavBuf;
    ComPtr<ID3D12Resource>       dummyTexFloat;
    ComPtr<ID3D12Resource>       dummyTexUint;
    ComPtr<ID3D12Resource>       dummyTexUavUint;

    FrameUploadSlot              frameSlots[RT_FRAME_RING_SLOTS];
    ComPtr<ID3D12Resource>       sharedBlasScratch;
    uint64_t                     sharedBlasScratchBytes = 0;

    // Viewmodel ping-pong vertex buffers + PREFER_FAST_BUILD BLAS
    ComPtr<ID3D12Resource>       vmVerts[2];
    ComPtr<ID3D12Resource>       vmBlas;
    ComPtr<ID3D12Resource>       vmBlasScratch;
    uint32_t                     vmVertCount = 0u;
    uint32_t                     vmPrevVertCount = 0u;
    uint32_t                     vmCurrIdx = 0u;
    uint32_t                     vmPrevIdx = 1u;
    uint32_t                     vmUniformMatId = 0u;
    bool                         vmHasPrev = false;
    bool                         vmDisoccludedThisFrame = true;
    bool                         vmActiveThisFrame = false;

    std::unordered_map<std::string, std::unique_ptr<RegisteredModelGpu>> models;
    std::unordered_map<uint32_t, std::unique_ptr<ActorGpuSlot>>          actorSlots;

    // Real player and weapon models, read from the game's packages off the render thread.
    RtActorModelLoader modelLoader;
    // Buffers of a slot that moved to another model, held until no frame in flight reads them.
    std::vector<std::pair<uint32_t, ComPtr<ID3D12Resource>>> retired;

    std::mutex                   snapshotMutex;
    RtActorFrameSnapshot         pendingSnapshot;
    bool                         hasPendingSnapshot = false;
    RtActorFrameSnapshot         activeSnapshot;

    RtActorSkinStats             stats{};
    uint32_t                     pingPongParity = 0u;
    bool                         initialized = false;

    ComPtr<ID3D12Resource> CreateBuffer(uint64_t bytes,
                                        D3D12_HEAP_TYPE heap,
                                        D3D12_RESOURCE_STATES initialState,
                                        D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE,
                                        const void* initData = nullptr) {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = heap;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = (std::max)(bytes, uint64_t(16));
        rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        rd.Flags = flags;

        ComPtr<ID3D12Resource> res;
        if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                                   initialState, nullptr, IID_PPV_ARGS(&res))))
            return nullptr;
        if (initData && bytes > 0 && heap == D3D12_HEAP_TYPE_UPLOAD) {
            void* mapped = nullptr;
            D3D12_RANGE empty{};
            if (SUCCEEDED(res->Map(0, &empty, &mapped)) && mapped) {
                std::memcpy(mapped, initData, size_t(bytes));
                res->Unmap(0, nullptr);
            }
        }
        return res;
    }

    bool EnsureSharedScratch(uint64_t requiredBytes) {
        if (sharedBlasScratch && sharedBlasScratchBytes >= requiredBytes) return true;
        const uint64_t allocBytes = AlignUp64((std::max)(requiredBytes, uint64_t(4u << 20)), 256u);
        auto buf = CreateBuffer(allocBytes, D3D12_HEAP_TYPE_DEFAULT,
                                D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (!buf) return false;
        sharedBlasScratch = std::move(buf);
        sharedBlasScratchBytes = allocBytes;
        return true;
    }

    bool EnsureActorSlotResources(ActorGpuSlot& slot, const RegisteredModelGpu& model) {
        if (slot.model == &model && slot.verts[0] && slot.verts[1] && slot.blas)
            return true;
        const auto retire = [this](ComPtr<ID3D12Resource>& r) {
            if (r) retired.emplace_back(RT_FRAME_RING_SLOTS + 1u, std::move(r));
        };
        retire(slot.verts[0]);
        retire(slot.verts[1]);
        retire(slot.blas);
        slot.model = &model;
        slot.blasBuilt = false;
        slot.hasPrevPose = false;
        slot.boneRemap.clear();
        slot.boneRemapSourceKey.clear();
        slot.boneRemapSourceCount = 0u;

        const uint64_t vbBytes = uint64_t(model.vertexCount) * sizeof(RayVertex);
        for (int k = 0; k < 2; ++k) {
            slot.verts[k] = CreateBuffer(vbBytes, D3D12_HEAP_TYPE_DEFAULT,
                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            if (!slot.verts[k]) return false;
        }

        D3D12_RAYTRACING_GEOMETRY_DESC geom{};
        geom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geom.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        geom.Triangles.VertexBuffer.StartAddress = slot.verts[0]->GetGPUVirtualAddress();
        geom.Triangles.VertexBuffer.StrideInBytes = sizeof(RayVertex);
        geom.Triangles.VertexCount = model.vertexCount;
        geom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        geom.Triangles.IndexBuffer = model.indices->GetGPUVirtualAddress();
        geom.Triangles.IndexCount = model.indexCount;
        geom.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
        inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE |
                       D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
        inputs.NumDescs = 1;
        inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        inputs.pGeometryDescs = &geom;

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
        device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
        if (info.ResultDataMaxSizeInBytes == 0) return false;

        slot.blas = CreateBuffer(info.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                 D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                                 D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (!slot.blas) return false;

        slot.blasBytes = info.ResultDataMaxSizeInBytes;
        slot.blasScratchBytes = (std::max)(info.ScratchDataSizeInBytes, info.UpdateScratchDataSizeInBytes);
        return EnsureSharedScratch(slot.blasScratchBytes);
    }

    void BuildBoneRemap(ActorGpuSlot& slot, const RegisteredModelGpu& model,
                        const std::vector<std::string>& runtimeBoneNames,
                        const std::string& sourceKey) {
        slot.boneRemap.assign(model.boneNames.size(), -1);
        slot.boneRemapSourceKey = sourceKey;
        slot.boneRemapSourceCount = runtimeBoneNames.size();
        slot.boneRemapFallbackIdx = 0;

        // Prefer pelvis over CS2 bone 0 (root_motion at the feet) when an individual bone misses match.
        for (size_t rb = 0; rb < runtimeBoneNames.size(); ++rb) {
            if (_stricmp(runtimeBoneNames[rb].c_str(), "pelvis") == 0 ||
                _stricmp(runtimeBoneNames[rb].c_str(), "valvebiped.bip01_pelvis") == 0) {
                slot.boneRemapFallbackIdx = int(rb);
                break;
            }
        }

        for (size_t mb = 0; mb < model.boneNames.size(); ++mb) {
            int match = -1;
            for (size_t rb = 0; rb < runtimeBoneNames.size(); ++rb) {
                if (_stricmp(model.boneNames[mb].c_str(), runtimeBoneNames[rb].c_str()) == 0) {
                    match = int(rb);
                    break;
                }
            }
            slot.boneRemap[mb] = match;
        }
    }

    D3D12_CPU_DESCRIPTOR_HANDLE CpuHandle(uint32_t localIdx) const {
        D3D12_CPU_DESCRIPTOR_HANDLE h = activeDescHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(descBaseIndex + localIdx) * descInc;
        return h;
    }

    D3D12_GPU_DESCRIPTOR_HANDLE GpuHandle(uint32_t localIdx) const {
        D3D12_GPU_DESCRIPTOR_HANDLE h = activeDescHeap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += UINT64(descBaseIndex + localIdx) * descInc;
        return h;
    }

    void PopulateDummyDescriptors() {
        if (!activeDescHeap || !device || !dummyBuf || !dummyUavBuf ||
            !dummyTexFloat || !dummyTexUint || !dummyTexUavUint)
            return;

        D3D12_SHADER_RESOURCE_VIEW_DESC texFloatSrv{};
        texFloatSrv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        texFloatSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        texFloatSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        texFloatSrv.Texture2D.MipLevels = 1;

        D3D12_SHADER_RESOURCE_VIEW_DESC texUintSrv = texFloatSrv;
        texUintSrv.Format = DXGI_FORMAT_R32G32B32A32_UINT;

        D3D12_UNORDERED_ACCESS_VIEW_DESC texUav{};
        texUav.Format = DXGI_FORMAT_R32_UINT;
        texUav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;

        const uint32_t totalSlots = maxActorsInHeap + 2u;
        for (uint32_t f = 0; f < RT_FRAME_RING_SLOTS; ++f) {
            const uint32_t fBase = f * descPerFrame;
            for (uint32_t a = 0; a < totalSlots; ++a) {
                const uint32_t sb = fBase + a * kSkinTableStride;
                WriteStructuredSrv(sb + 0u, dummyBuf.Get(), 1u, sizeof(RestSkinVertex));
                WriteStructuredSrv(sb + 1u, dummyBuf.Get(), 1u, sizeof(RtFloat3x4));
                device->CreateShaderResourceView(dummyTexFloat.Get(), &texFloatSrv, CpuHandle(sb + 2u));
                device->CreateShaderResourceView(dummyTexUint.Get(),  &texUintSrv,  CpuHandle(sb + 3u));
                WriteStructuredUav(sb + 4u, dummyUavBuf.Get(), 1u, sizeof(RayVertex));
                WriteStructuredUav(sb + 5u, dummyUavBuf.Get(), 1u, sizeof(RayVertex));

                const uint32_t vb = fBase + totalSlots * kSkinTableStride + a * kVelTableStride;
                WriteStructuredSrv(vb + 0u, dummyBuf.Get(), 1u, sizeof(RayVertex));
                WriteStructuredSrv(vb + 1u, dummyBuf.Get(), 1u, sizeof(RayVertex));
                WriteStructuredSrv(vb + 2u, dummyBuf.Get(), 1u, sizeof(uint32_t));
                device->CreateShaderResourceView(dummyTexFloat.Get(), &texFloatSrv, CpuHandle(vb + 3u));
                device->CreateUnorderedAccessView(dummyTexUavUint.Get(), nullptr, &texUav, CpuHandle(vb + 4u));
            }
        }
    }

    void WriteStructuredSrv(uint32_t descIdx, ID3D12Resource* res, uint32_t count, uint32_t stride) const {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_UNKNOWN;
        d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Buffer.NumElements = (std::max)(count, 1u);
        d.Buffer.StructureByteStride = stride;
        device->CreateShaderResourceView(res, &d, CpuHandle(descIdx));
    }

    void WriteStructuredUav(uint32_t descIdx, ID3D12Resource* res, uint32_t count, uint32_t stride) const {
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_UNKNOWN;
        d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        d.Buffer.NumElements = (std::max)(count, 1u);
        d.Buffer.StructureByteStride = stride;
        device->CreateUnorderedAccessView(res, nullptr, &d, CpuHandle(descIdx));
    }
};

RtActorSkinSystem::RtActorSkinSystem() : m_impl(std::make_unique<Impl>()) {}
RtActorSkinSystem::~RtActorSkinSystem() { Shutdown(); }

bool RtActorSkinSystem::Initialize(ID3D12Device5* device,
                                   const RtActorSkinShaders& shaders,
                                   std::string& outError,
                                   const RtActorDescriptorSlice* externalDescSlice) {
    Shutdown();
    outError.clear();
    if (!device) {
        outError = "RtActorSkinSystem::Initialize: null ID3D12Device5";
        return false;
    }
    if (!shaders.skinActorsCs.data || !shaders.copyPrevVertsCs.data || !shaders.unpackViewmodelCs.data ||
        !shaders.velocityVs.data || !shaders.velocityPs.data) {
        outError = "RtActorSkinSystem::Initialize: missing required shader bytecode";
        return false;
    }

    auto& s = *m_impl;
    s.device = device;

    // 1. Compute Root Signature (SkinActorsCS / CopyPrevVertsCS / UnpackViewmodelCS):
    //    [0] 32-bit constants b0 (20 DWORDs = SkinDispatchCB)
    //    [1] Root CBV b1 (RtLightingFrameParams)
    //    [2] SRV Table t0..t3
    //    [3] UAV Table u0..u1
    {
        D3D12_DESCRIPTOR_RANGE srvRange{};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 4;
        srvRange.BaseShaderRegister = 0;

        D3D12_DESCRIPTOR_RANGE uavRange{};
        uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uavRange.NumDescriptors = 2;
        uavRange.BaseShaderRegister = 0;

        D3D12_ROOT_PARAMETER params[4]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.ShaderRegister = 0;
        params[0].Constants.Num32BitValues = sizeof(SkinDispatchCB) / 4u;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[1].Descriptor.ShaderRegister = 1;

        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable.NumDescriptorRanges = 1;
        params[2].DescriptorTable.pDescriptorRanges = &srvRange;

        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[3].DescriptorTable.NumDescriptorRanges = 1;
        params[3].DescriptorTable.pDescriptorRanges = &uavRange;

        D3D12_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.NumParameters = 4;
        rsDesc.pParameters = params;

        ComPtr<ID3DBlob> sig, err;
        if (FAILED(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)) ||
            FAILED(device->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(),
                                               IID_PPV_ARGS(&s.skinRootSig)))) {
            outError = "RtActorSkinSystem: failed to create skinning compute root signature";
            Shutdown();
            return false;
        }
    }

    // 2. Graphics Root Signature (Tier1ActorVelocityVS / Tier1ActorVelocityPS):
    //    [0] Root CBV b1 (RtLightingFrameParams)
    //    [1] Root CBV b2 (VelocityDrawCB)
    //    [2] SRV Table t4..t7 (currVerts, prevVerts, indices, sceneViewZ)
    //    [3] UAV Table u2 (matMetaFlagsUav)
    {
        D3D12_DESCRIPTOR_RANGE srvRange{};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 4;
        srvRange.BaseShaderRegister = 4;

        D3D12_DESCRIPTOR_RANGE uavRange{};
        uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uavRange.NumDescriptors = 1;
        uavRange.BaseShaderRegister = 2;

        D3D12_ROOT_PARAMETER params[4]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor.ShaderRegister = 1;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[1].Descriptor.ShaderRegister = 2;

        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable.NumDescriptorRanges = 1;
        params[2].DescriptorTable.pDescriptorRanges = &srvRange;

        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[3].DescriptorTable.NumDescriptorRanges = 1;
        params[3].DescriptorTable.pDescriptorRanges = &uavRange;
        params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.NumParameters = 4;
        rsDesc.pParameters = params;

        ComPtr<ID3DBlob> sig, err;
        if (FAILED(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)) ||
            FAILED(device->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(),
                                               IID_PPV_ARGS(&s.velRootSig)))) {
            outError = "RtActorSkinSystem: failed to create velocity graphics root signature";
            Shutdown();
            return false;
        }
    }

    // 3. Compute PSOs
    auto makeCsPso = [&](const RtShaderBytecodeSpan& span, ComPtr<ID3D12PipelineState>& out) -> bool {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = s.skinRootSig.Get();
        pd.CS = {span.data, span.size};
        return SUCCEEDED(device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&out)));
    };
    if (!makeCsPso(shaders.skinActorsCs, s.skinPso) ||
        !makeCsPso(shaders.copyPrevVertsCs, s.copyPrevPso) ||
        !makeCsPso(shaders.unpackViewmodelCs, s.unpackVmPso)) {
        outError = "RtActorSkinSystem: failed to create compute PSOs";
        Shutdown();
        return false;
    }

    // 4. Velocity Graphics PSOs (Reverse-Z, Forward-Z, and No-DSV linear-viewZ-guarded PSO)
    auto makeVelPso = [&](bool enableDepth, bool reversedZ, ComPtr<ID3D12PipelineState>& out) -> bool {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC gd{};
        gd.pRootSignature = s.velRootSig.Get();
        gd.VS = {shaders.velocityVs.data, shaders.velocityVs.size};
        gd.PS = {shaders.velocityPs.data, shaders.velocityPs.size};
        gd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        gd.SampleMask = UINT_MAX;
        gd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        gd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        gd.RasterizerState.DepthClipEnable = TRUE;
        if (enableDepth) {
            gd.RasterizerState.DepthBias = reversedZ ? 2 : -2;
            gd.RasterizerState.SlopeScaledDepthBias = reversedZ ? 1.0f : -1.0f;
            gd.DepthStencilState.DepthEnable = TRUE;
            gd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
            gd.DepthStencilState.DepthFunc = reversedZ ? D3D12_COMPARISON_FUNC_GREATER_EQUAL
                                                       : D3D12_COMPARISON_FUNC_LESS_EQUAL;
            gd.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        } else {
            gd.DepthStencilState.DepthEnable = FALSE;
            gd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
            gd.DSVFormat = DXGI_FORMAT_UNKNOWN;
        }
        gd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        gd.NumRenderTargets = 1;
        gd.RTVFormats[0] = DXGI_FORMAT_R16G16_FLOAT; // Same format as dynMvTarget and the shared G-buffer.
        gd.SampleDesc.Count = 1;
        return SUCCEEDED(device->CreateGraphicsPipelineState(&gd, IID_PPV_ARGS(&out)));
    };
    if (!makeVelPso(true, true, s.velRevZPso) ||
        !makeVelPso(true, false, s.velFwdZPso) ||
        !makeVelPso(false, true, s.velNoDsvPso)) {
        outError = "RtActorSkinSystem: failed to create velocity graphics PSOs";
        Shutdown();
        return false;
    }

    // 5. Shader-visible descriptor slice (shared unified heap preferred; private heap fallback)
    if (externalDescSlice && externalDescSlice->heap) {
        const uint32_t perActorDescs = Impl::kSkinTableStride + Impl::kVelTableStride;
        const uint32_t totalSlotsPerFrame = externalDescSlice->capacity / (RT_FRAME_RING_SLOTS * perActorDescs);
        if (totalSlotsPerFrame < 3u) {
            outError = "RtActorSkinSystem: externalDescSlice capacity too small (need >= 1 actor + viewmodel)";
            Shutdown();
            return false;
        }
        s.activeDescHeap    = externalDescSlice->heap;
        s.descBaseIndex     = externalDescSlice->baseIndex;
        s.maxActorsInHeap   = (std::min)(totalSlotsPerFrame - 2u, kMaxActiveActors);
        s.descPerFrame      = (s.maxActorsInHeap + 2u) * perActorDescs;
        s.descInc           = externalDescSlice->descriptorSize
            ? externalDescSlice->descriptorSize
            : device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        s.usingExternalHeap = true;
    } else {
        s.maxActorsInHeap   = kMaxActiveActors;
        s.descPerFrame      = (s.maxActorsInHeap + 2u) * (Impl::kSkinTableStride + Impl::kVelTableStride);
        s.descBaseIndex     = 0u;
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = RT_FRAME_RING_SLOTS * s.descPerFrame;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&s.privateDescHeap)))) {
            outError = "RtActorSkinSystem: failed to create descriptor heap";
            Shutdown();
            return false;
        }
        s.activeDescHeap    = s.privateDescHeap.Get();
        s.descInc           = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        s.usingExternalHeap = false;
    }

    // 5b. Create tiny dummy fallback resources and pre-populate all descriptor slots
    // so unbound optional registers (t2/t3 during actor skinning, t0/t1 during VM unpack)
    // always point to valid typed descriptors under the D3D12 debug layer.
    {
        s.dummyBuf    = s.CreateBuffer(64, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        s.dummyUavBuf = s.CreateBuffer(64, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                       D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        auto make1x1 = [&](DXGI_FORMAT fmt, D3D12_RESOURCE_STATES st, D3D12_RESOURCE_FLAGS flg) {
            D3D12_HEAP_PROPERTIES hp{};
            hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            rd.Width = rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
            rd.Format = fmt;
            rd.SampleDesc.Count = 1;
            rd.Flags = flg;
            ComPtr<ID3D12Resource> res;
            if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, IID_PPV_ARGS(&res))))
                return ComPtr<ID3D12Resource>();
            return res;
        };
        s.dummyTexFloat   = make1x1(DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_FLAG_NONE);
        s.dummyTexUint    = make1x1(DXGI_FORMAT_R32G32B32A32_UINT,  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_FLAG_NONE);
        s.dummyTexUavUint = make1x1(DXGI_FORMAT_R32_UINT,           D3D12_RESOURCE_STATE_UNORDERED_ACCESS,          D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (!s.dummyBuf || !s.dummyUavBuf || !s.dummyTexFloat || !s.dummyTexUint || !s.dummyTexUavUint) {
            outError = "RtActorSkinSystem: failed to create dummy fallback resources";
            Shutdown();
            return false;
        }
        s.PopulateDummyDescriptors();
    }

    // 6. Per-frame upload rings (bones + velocity draw CBs)
    const uint64_t boneBytes = uint64_t(kMaxBonesPerFrame) * sizeof(RtFloat3x4);
    const uint64_t velCbStride = AlignUp(sizeof(VelocityDrawCB), 256u);
    const uint64_t velCbTotal  = uint64_t(kMaxActiveActors + 2u) * velCbStride;
    for (uint32_t f = 0; f < RT_FRAME_RING_SLOTS; ++f) {
        auto& slot = s.frameSlots[f];
        slot.boneUpload = s.CreateBuffer(boneBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        slot.velCbUpload = s.CreateBuffer(velCbTotal, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        if (!slot.boneUpload || !slot.velCbUpload) {
            outError = "RtActorSkinSystem: failed to create frame upload buffers";
            Shutdown();
            return false;
        }
        D3D12_RANGE empty{};
        if (FAILED(slot.boneUpload->Map(0, &empty, reinterpret_cast<void**>(&slot.boneMapped))) ||
            FAILED(slot.velCbUpload->Map(0, &empty, reinterpret_cast<void**>(&slot.velCbMapped)))) {
            outError = "RtActorSkinSystem: failed to persistently map upload buffers";
            Shutdown();
            return false;
        }
    }

    // 7. Preallocate Viewmodel ping-pong vertex buffers + PREFER_FAST_BUILD BLAS
    const uint64_t vmVbBytes = uint64_t(kMaxViewmodelVerts) * sizeof(RayVertex);
    for (int k = 0; k < 2; ++k) {
        s.vmVerts[k] = s.CreateBuffer(vmVbBytes, D3D12_HEAP_TYPE_DEFAULT,
                                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (!s.vmVerts[k]) {
            outError = "RtActorSkinSystem: failed to allocate viewmodel vertex buffers";
            Shutdown();
            return false;
        }
    }
    {
        D3D12_RAYTRACING_GEOMETRY_DESC g{};
        g.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        g.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        g.Triangles.VertexBuffer.StartAddress = s.vmVerts[0]->GetGPUVirtualAddress();
        g.Triangles.VertexBuffer.StrideInBytes = sizeof(RayVertex);
        g.Triangles.VertexCount = kMaxViewmodelVerts;
        g.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in{};
        in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        in.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
        in.NumDescs = 1;
        in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        in.pGeometryDescs = &g;

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
        device->GetRaytracingAccelerationStructurePrebuildInfo(&in, &info);
        s.vmBlas = s.CreateBuffer(info.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                  D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        s.vmBlasScratch = s.CreateBuffer(info.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                         D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (!s.vmBlas || !s.vmBlasScratch) {
            outError = "RtActorSkinSystem: failed to allocate viewmodel BLAS";
            Shutdown();
            return false;
        }
    }

    s.initialized = true;
    return true;
}

void RtActorSkinSystem::Shutdown() {
    auto& s = *m_impl;
    for (uint32_t f = 0; f < RT_FRAME_RING_SLOTS; ++f) {
        if (s.frameSlots[f].boneUpload && s.frameSlots[f].boneMapped) {
            s.frameSlots[f].boneUpload->Unmap(0, nullptr);
            s.frameSlots[f].boneMapped = nullptr;
        }
        if (s.frameSlots[f].velCbUpload && s.frameSlots[f].velCbMapped) {
            s.frameSlots[f].velCbUpload->Unmap(0, nullptr);
            s.frameSlots[f].velCbMapped = nullptr;
        }
        s.frameSlots[f].boneUpload.Reset();
        s.frameSlots[f].velCbUpload.Reset();
    }
    s.activeDescHeap = nullptr;
    s.usingExternalHeap = false;
    s.modelLoader.Stop();
    s.retired.clear();
    s.actorSlots.clear();
    s.models.clear();
    s.vmVerts[0].Reset();
    s.vmVerts[1].Reset();
    s.vmBlas.Reset();
    s.vmBlasScratch.Reset();
    s.sharedBlasScratch.Reset();
    s.sharedBlasScratchBytes = 0;
    s.dummyTexUavUint.Reset();
    s.dummyTexUint.Reset();
    s.dummyTexFloat.Reset();
    s.dummyUavBuf.Reset();
    s.dummyBuf.Reset();
    s.privateDescHeap.Reset();
    s.velNoDsvPso.Reset();
    s.velRevZPso.Reset();
    s.velFwdZPso.Reset();
    s.unpackVmPso.Reset();
    s.copyPrevPso.Reset();
    s.skinPso.Reset();
    s.velRootSig.Reset();
    s.skinRootSig.Reset();
    s.device.Reset();
    s.initialized = false;
    s.stats = {};
}

void RtActorSkinSystem::OnMapUnloaded() {
    auto& s = *m_impl;
    s.actorSlots.clear();
    s.vmVertCount = 0u;
    s.vmPrevVertCount = 0u;
    s.vmHasPrev = false;
    s.vmDisoccludedThisFrame = true;
    s.vmActiveThisFrame = false;
    s.PopulateDummyDescriptors();
    {
        std::lock_guard<std::mutex> lk(s.snapshotMutex);
        s.pendingSnapshot.actors.clear();
        s.hasPendingSnapshot = false;
    }
    s.activeSnapshot.actors.clear();
    s.stats = {};
    s.stats.registeredModels = uint32_t(s.models.size());
}

void RtActorSkinSystem::PublishSnapshot(RtActorFrameSnapshot&& snapshot) {
    auto& s = *m_impl;
    std::lock_guard<std::mutex> lk(s.snapshotMutex);
    s.pendingSnapshot = std::move(snapshot);
    s.hasPendingSnapshot = true;
}

bool RtActorSkinSystem::RegisterModel(ID3D12GraphicsCommandList4* uploadCmdList,
                                      const RtActorRestModelDesc& desc,
                                      std::string& outError) {
    outError.clear();
    auto& s = *m_impl;
    if (!s.initialized || !uploadCmdList) {
        outError = "RtActorSkinSystem::RegisterModel: not initialized or null command list";
        return false;
    }
    if (desc.modelKey.empty() || desc.vertices.empty() || desc.indices.size() < 3 || (desc.indices.size() % 3) != 0) {
        outError = "RtActorSkinSystem::RegisterModel: invalid geometry";
        return false;
    }

    auto mdl = std::make_unique<Impl::RegisteredModelGpu>();
    mdl->modelKey = desc.modelKey;
    mdl->vertexCount = uint32_t(desc.vertices.size());
    mdl->indexCount = uint32_t(desc.indices.size());
    mdl->defaultMatId = desc.defaultMatId;
    mdl->boneNames = desc.boneNames;
    mdl->invBindPoses = desc.invBindPoses;
    if (mdl->invBindPoses.size() < mdl->boneNames.size())
        mdl->invBindPoses.resize(mdl->boneNames.size(), Identity3x4());
    if (mdl->boneNames.empty()) {
        mdl->boneNames.push_back("root");
        mdl->invBindPoses.push_back(Identity3x4());
    }

    const uint64_t vbBytes = uint64_t(desc.vertices.size()) * sizeof(RestSkinVertex);
    const uint64_t ibBytes = uint64_t(desc.indices.size()) * sizeof(uint32_t);

    // Pack uint16 triangle material IDs into 32-bit aligned ByteAddressBuffer.
    const size_t triCount = desc.indices.size() / 3u;
    std::vector<uint16_t> paddedMats(triCount, uint16_t(desc.defaultMatId & 0xFFFFu));
    if (desc.triMaterialIds.size() >= triCount)
        std::memcpy(paddedMats.data(), desc.triMaterialIds.data(), triCount * sizeof(uint16_t));
    if ((paddedMats.size() & 1u) != 0u) paddedMats.push_back(0u);
    const uint64_t matBytes = (std::max)(uint64_t(paddedMats.size() * sizeof(uint16_t)), uint64_t(4));

    mdl->uploadKeepAlive[0] = s.CreateBuffer(vbBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                             D3D12_RESOURCE_FLAG_NONE, desc.vertices.data());
    mdl->uploadKeepAlive[1] = s.CreateBuffer(ibBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                             D3D12_RESOURCE_FLAG_NONE, desc.indices.data());
    mdl->uploadKeepAlive[2] = s.CreateBuffer(matBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                             D3D12_RESOURCE_FLAG_NONE, paddedMats.data());

    mdl->restVerts = s.CreateBuffer(vbBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    mdl->indices   = s.CreateBuffer(ibBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    mdl->triMatIds = s.CreateBuffer(matBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);

    if (!mdl->uploadKeepAlive[0] || !mdl->uploadKeepAlive[1] || !mdl->uploadKeepAlive[2] ||
        !mdl->restVerts || !mdl->indices || !mdl->triMatIds) {
        outError = "RtActorSkinSystem::RegisterModel: buffer creation failed";
        return false;
    }

    uploadCmdList->CopyBufferRegion(mdl->restVerts.Get(), 0, mdl->uploadKeepAlive[0].Get(), 0, vbBytes);
    uploadCmdList->CopyBufferRegion(mdl->indices.Get(), 0, mdl->uploadKeepAlive[1].Get(), 0, ibBytes);
    uploadCmdList->CopyBufferRegion(mdl->triMatIds.Get(), 0, mdl->uploadKeepAlive[2].Get(), 0, matBytes);

    D3D12_RESOURCE_BARRIER ready[3] = {
        TransitionBarrier(mdl->restVerts.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        TransitionBarrier(mdl->indices.Get(),   D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        TransitionBarrier(mdl->triMatIds.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
    };
    uploadCmdList->ResourceBarrier(3, ready);

    s.models[desc.modelKey] = std::move(mdl);
    s.stats.registeredModels = uint32_t(s.models.size());
    return true;
}

bool RtActorSkinSystem::HasModel(const std::string& modelKey) const {
    return m_impl->models.count(modelKey) > 0;
}

bool RtActorSkinSystem::RecordSkinAndBlasUpdate(ID3D12GraphicsCommandList4* cmdList,
                                                uint32_t frameSlot,
                                                const RtLightingFrameParams& frameParams,
                                                D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbGpuVa,
                                                const RtViewmodelStreamDesc& viewmodel,
                                                bool advanceHistory) {
    auto& s = *m_impl;
    if (!s.initialized || !cmdList) return false;

    const uint32_t ringIdx = frameSlot % RT_FRAME_RING_SLOTS;
    auto& upload = s.frameSlots[ringIdx];

    // Pull latest main-thread pose snapshot without blocking.
    {
        std::lock_guard<std::mutex> lk(s.snapshotMutex);
        if (s.hasPendingSnapshot) {
            s.activeSnapshot = std::move(s.pendingSnapshot);
            s.hasPendingSnapshot = false;
        }
    }

    if (advanceHistory) {
        s.pingPongParity ^= 1u;
    }

    // Mark all slots inactive before updating this frame's live entities.
    for (auto& kv : s.actorSlots) {
        kv.second->activeThisFrame = false;
        kv.second->disoccludedThisFrame = false;
        kv.second->staleReanchored = false;
    }

    for (auto it = s.retired.begin(); it != s.retired.end();) {
        if (--it->first == 0u) it = s.retired.erase(it);
        else ++it;
    }

    // Upload models the loader has finished. Until then pawns wear the capsule stand-in.
    for (RtActorRestModelDesc ready; s.modelLoader.TakeReady(ready);) {
        std::string error;
        if (!RegisterModel(cmdList, ready, error) && MvmDebugLog_Active())
            MvmDebugLog_Linef("rt.actormodel", "cannot upload %s: %s", ready.modelKey.c_str(), error.c_str());
    }
    for (const auto& a : s.activeSnapshot.actors)
        if (a.modelKey != kFallbackModelKey && s.models.find(a.modelKey) == s.models.end())
            s.modelLoader.Request(a.modelKey);

    // Ensure procedural humanoid fallback model exists if any uncached primary pawn/ragdoll appears.
    if (s.models.find(kFallbackModelKey) == s.models.end()) {
        bool needHumanoidFallback = false;
        for (const auto& a : s.activeSnapshot.actors) {
            if (a.parentHandle == 0u && !a.isWeapon) { needHumanoidFallback = true; break; }
        }
        if (needHumanoidFallback) {
            std::string ignoreErr;
            RegisterModel(cmdList, BuildProceduralHumanoidFallbackModel(0u), ignoreErr);
        }
    }

    // Build parent bone lookup for bone-merged wearables & attached weapons.
    std::unordered_map<uint32_t, const RtActorPoseSnapshot*> parentLookup;
    parentLookup.reserve(s.activeSnapshot.actors.size());
    for (const auto& a : s.activeSnapshot.actors) {
        if (a.parentHandle == 0u && !a.worldBones.empty())
            parentLookup.emplace(a.entityHandle, &a);
    }

    uint32_t boneCursor = 0u;
    uint32_t activeCount = 0u;
    uint32_t staleCount = 0u;
    uint32_t disoccCount = 0u;
    uint32_t totalVerts = 0u;

    const float dt = (std::max)(s.activeSnapshot.dt, 1e-4f);
    const float maxDisp = (std::max)(64.0f, 512.0f * dt);
    const float maxDispSq = maxDisp * maxDisp;

    std::vector<Impl::ActorGpuSlot*> activeList;
    activeList.reserve((std::min)(s.activeSnapshot.actors.size(), size_t(s.maxActorsInHeap)));

    for (const auto& snap : s.activeSnapshot.actors) {
        if (activeList.size() >= s.maxActorsInHeap) break;

        // Resolve registered model. Only primary player pawns / ragdolls (parentHandle == 0 && !isWeapon)
        // may fall back to the 72-HU procedural humanoid capsule — weapons and child wearables must only
        // render with real registered .vmdl_c geometry!
        const Impl::RegisteredModelGpu* model = nullptr;
        auto mit = s.models.find(snap.modelKey);
        if (mit != s.models.end()) {
            model = mit->second.get();
        } else if (snap.parentHandle == 0u && !snap.isWeapon) {
            auto fit = s.models.find(kFallbackModelKey);
            if (fit != s.models.end()) model = fit->second.get();
        }
        if (!model || model->vertexCount == 0u) continue;

        auto& slotPtr = s.actorSlots[snap.entityHandle];
        if (!slotPtr) {
            slotPtr = std::make_unique<Impl::ActorGpuSlot>();
            slotPtr->entityHandle = snap.entityHandle;
        }
        Impl::ActorGpuSlot& slot = *slotPtr;
        if (!s.EnsureActorSlotResources(slot, *model)) continue;

        const uint32_t neededBones = uint32_t((std::max)(model->boneNames.size(), size_t(1)));
        if (boneCursor + neededBones > kMaxBonesPerFrame) break;

        // Source bone pose: prefer own fresh pose; for bone-merged wearables inherit parent bones if empty.
        const RtActorPoseSnapshot* poseSrc = &snap;
        if (snap.parentHandle != 0u && (!snap.poseFresh || snap.worldBones.empty())) {
            auto pit = parentLookup.find(snap.parentHandle);
            if (pit != parentLookup.end() && pit->second->poseFresh)
                poseSrc = pit->second;
        }

        const bool isFallbackHumanoid = (model->modelKey == kFallbackModelKey);

        slot.reanchorDelta = Identity3x4();
        slot.staleReanchored = false;
        slot.instanceMask = snap.instanceMask;
        slot.instanceFlags = snap.instanceFlags | RT_INST_FLAG_INDEXED;
        slot.overrideMatId = (snap.overrideMatId != RT_INVALID_INDEX) ? snap.overrideMatId : model->defaultMatId;

        if (poseSrc->poseFresh && !poseSrc->worldBones.empty()) {
            // Fresh pose: cache valid world bones, names & origin for off-frustum re-anchor fallback.
            slot.lastValidWorldBones = poseSrc->worldBones;
            slot.lastValidBoneNames = poseSrc->boneNames;
            slot.lastValidOrigin = snap.origin;
            slot.hasFreshSkeleton = true;
        } else if (slot.hasFreshSkeleton && !slot.lastValidWorldBones.empty()) {
            // INST_STALE_REANCHOR off-frustum guard (#38 §4b / #51 §2):
            // Keep last valid skeleton pose and apply rigid translation delta to live entity origin.
            slot.reanchorDelta = Translation3x4(
                snap.origin.x - slot.lastValidOrigin.x,
                snap.origin.y - slot.lastValidOrigin.y,
                snap.origin.z - slot.lastValidOrigin.z);
            slot.instanceFlags |= RT_INST_FLAG_STALE_REANCHOR;
            slot.staleReanchored = true;
            ++staleCount;
        } else if (snap.isRagdoll) {
            // Never seen a fresh skeleton yet: skip unposed ragdolls. Living pawns stand in the
            // stand-in's pose or the model's bind pose below.
            continue;
        }

        // Write skinning matrices into per-frame upload ring.
        if (isFallbackHumanoid) {
            RtFloat3 joints[kFallbackJointCount];
            const bool resolvedLive = slot.hasFreshSkeleton &&
                ResolveFallbackJointPositions(slot.lastValidWorldBones, slot.lastValidBoneNames,
                                              slot.lastValidOrigin, snap.isRagdoll, joints);
            if (!resolvedLive) {
                // Standing anatomical fallback anchored directly at live snap.origin (clear any stale delta).
                SynthesizeStandingFallbackJoints(snap.origin, joints);
                slot.reanchorDelta = Identity3x4();
                slot.instanceFlags &= ~RT_INST_FLAG_STALE_REANCHOR;
                slot.staleReanchored = false;
            }
            for (uint32_t seg = 0u; seg < neededBones && seg < kFallbackSegCount; ++seg) {
                RtFloat3x4 skinM = BuildFallbackSegmentMatrix(seg, joints);
                if (!IsFinite3x4(skinM)) skinM = Identity3x4();
                upload.boneMapped[boneCursor + seg] = skinM;
            }
        } else if (!slot.hasFreshSkeleton || slot.lastValidWorldBones.empty()) {
            // The bind pose at the entity origin: every bone moves the model as one piece.
            const RtFloat3x4 atOrigin = Translation3x4(snap.origin.x, snap.origin.y, snap.origin.z);
            for (uint32_t mb = 0; mb < neededBones; ++mb) upload.boneMapped[boneCursor + mb] = atOrigin;
        } else {
            // Rebuild bone remap whenever the runtime skeleton table or model key changes
            // (never stay stuck on a frame-0 {"root"} all-zero remap).
            if (!slot.lastValidBoneNames.empty() &&
                (slot.boneRemap.size() != model->boneNames.size() ||
                 slot.boneRemapSourceCount != slot.lastValidBoneNames.size() ||
                 slot.boneRemapSourceKey != poseSrc->modelKey)) {
                s.BuildBoneRemap(slot, *model, slot.lastValidBoneNames, poseSrc->modelKey);
            }
            const auto& srcBones = slot.lastValidWorldBones;
            const int fallbackRb = (slot.boneRemapFallbackIdx >= 0 &&
                                    slot.boneRemapFallbackIdx < int(srcBones.size()))
                ? slot.boneRemapFallbackIdx : 0;
            for (uint32_t mb = 0; mb < neededBones; ++mb) {
                int rb = (mb < slot.boneRemap.size()) ? slot.boneRemap[mb] : int(mb);
                if (rb < 0 || rb >= int(srcBones.size())) rb = fallbackRb;
                RtFloat3x4 skinM = RtMultiply3x4(srcBones[size_t(rb)], model->invBindPoses[mb]);
                if (!IsFinite3x4(skinM)) skinM = Identity3x4();
                upload.boneMapped[boneCursor + mb] = skinM;
            }
        }

        // Discontinuity / spawn / teleport detection for clean 1-frame MV reset.
        const bool wasValid = slot.hasPrevPose;
        const float dx = snap.origin.x - slot.prevOrigin.x;
        const float dy = snap.origin.y - slot.prevOrigin.y;
        const float dz = snap.origin.z - slot.prevOrigin.z;
        const bool teleported = wasValid && (dx * dx + dy * dy + dz * dz > maxDispSq);
        const bool cameraCut  = (frameParams.modeAndFlags.z & RT_DIRTY_CAMERA_CUT) != 0u;

        slot.disoccludedThisFrame = (!wasValid || teleported || cameraCut);
        if (slot.disoccludedThisFrame) ++disoccCount;

        slot.currToPrev = wasValid && !slot.disoccludedThisFrame
            ? Translation3x4(-dx, -dy, -dz)
            : Identity3x4();

        if (advanceHistory) {
            slot.prevOrigin = snap.origin;
        }

        slot.bonePaletteOffset = boneCursor;
        slot.boneCount = neededBones;
        slot.currBufIdx = s.pingPongParity;
        slot.prevBufIdx = s.pingPongParity ^ 1u;
        slot.idleFrames = 0u;
        slot.activeThisFrame = true;

        boneCursor += neededBones;
        totalVerts += model->vertexCount;
        activeList.push_back(&slot);
        ++activeCount;
    }

    // Evict stale inactive slots after 120 idle frames (Zero Idle Cost hygiene).
    for (auto it = s.actorSlots.begin(); it != s.actorSlots.end();) {
        if (!it->second->activeThisFrame) {
            if (++it->second->idleFrames >= kIdleEvictFrames) {
                it = s.actorSlots.erase(it);
                continue;
            }
        }
        ++it;
    }

    // Set compute pipeline & shared descriptor heap.
    ID3D12DescriptorHeap* heaps[] = {s.activeDescHeap};
    cmdList->SetDescriptorHeaps(1, heaps);
    cmdList->SetComputeRootSignature(s.skinRootSig.Get());
    cmdList->SetComputeRootConstantBufferView(1, frameParamsCbGpuVa);

    const uint32_t frameDescBase = ringIdx * s.descPerFrame;

    // 1. Transition active actor currVerts (and prevVerts on first spawn) -> UNORDERED_ACCESS.
    std::vector<D3D12_RESOURCE_BARRIER> preBarriers;
    preBarriers.reserve(activeList.size() * 2u + 2u);
    for (auto* slot : activeList) {
        preBarriers.push_back(TransitionBarrier(
            slot->verts[slot->currBufIdx].Get(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
        if (!slot->hasPrevPose) {
            preBarriers.push_back(TransitionBarrier(
                slot->verts[slot->prevBufIdx].Get(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
        }
    }

    const uint32_t vmCountClamped = (viewmodel.active && viewmodel.packedSharedTex && viewmodel.vertexCount >= 3u)
        ? (std::min)(viewmodel.vertexCount - (viewmodel.vertexCount % 3u), kMaxViewmodelVerts)
        : 0u;
    const bool vmCameraCut = (frameParams.modeAndFlags.z & RT_DIRTY_CAMERA_CUT) != 0u;
    s.vmActiveThisFrame = (vmCountClamped >= 3u);
    s.vmVertCount = vmCountClamped;
    s.vmUniformMatId = viewmodel.uniformMatId;
    if (s.vmActiveThisFrame) {
        s.vmDisoccludedThisFrame = !s.vmHasPrev || vmCameraCut || (s.vmVertCount != s.vmPrevVertCount);
        s.vmCurrIdx = s.pingPongParity;
        s.vmPrevIdx = s.pingPongParity ^ 1u;
        preBarriers.push_back(TransitionBarrier(
            viewmodel.packedSharedTex,
            D3D12_RESOURCE_STATE_COMMON,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
        preBarriers.push_back(TransitionBarrier(
            s.vmVerts[s.vmCurrIdx].Get(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
    } else {
        s.vmDisoccludedThisFrame = true;
        if (advanceHistory) {
            s.vmHasPrev = false;
            s.vmPrevVertCount = 0u;
        }
    }
    if (!preBarriers.empty()) {
        cmdList->ResourceBarrier(UINT(preBarriers.size()), preBarriers.data());
    }

    // 2. Dispatch SkinActorsCS for all Tier 1 actors.
    if (!activeList.empty()) {
        cmdList->SetPipelineState(s.skinPso.Get());
        for (uint32_t i = 0; i < uint32_t(activeList.size()); ++i) {
            auto* slot = activeList[i];
            const auto& mdl = *slot->model;
            const uint32_t tableBase = frameDescBase + i * Impl::kSkinTableStride;

            s.WriteStructuredSrv(tableBase + 0u, mdl.restVerts.Get(), mdl.vertexCount, sizeof(RestSkinVertex));
            s.WriteStructuredSrv(tableBase + 1u, upload.boneUpload.Get(), kMaxBonesPerFrame, sizeof(RtFloat3x4));
            s.WriteStructuredUav(tableBase + 4u, slot->verts[slot->currBufIdx].Get(), mdl.vertexCount, sizeof(RayVertex));
            s.WriteStructuredUav(tableBase + 5u, slot->verts[slot->prevBufIdx].Get(), mdl.vertexCount, sizeof(RayVertex));

            SkinDispatchCB cb{};
            cb.restVertOffset = 0u;
            cb.dstVertOffset  = 0u;
            cb.vertCount      = mdl.vertexCount;
            cb.boneOffset     = slot->bonePaletteOffset;
            cb.boneCount      = slot->boneCount;
            cb.actorFlags     = slot->instanceFlags;
            cb.reanchorDelta  = slot->reanchorDelta;

            cmdList->SetComputeRoot32BitConstants(0, sizeof(SkinDispatchCB) / 4u, &cb, 0);
            cmdList->SetComputeRootDescriptorTable(2, s.GpuHandle(tableBase));
            cmdList->SetComputeRootDescriptorTable(3, s.GpuHandle(tableBase + 4u));
            cmdList->Dispatch((mdl.vertexCount + 63u) / 64u, 1, 1);
        }

        // Seed prevVerts on first spawn frames via CopyPrevVertsCS.
        bool anyFirstSpawn = false;
        for (auto* slot : activeList) if (!slot->hasPrevPose) { anyFirstSpawn = true; break; }
        if (anyFirstSpawn) {
            std::vector<D3D12_RESOURCE_BARRIER> uavs;
            for (auto* slot : activeList)
                if (!slot->hasPrevPose) uavs.push_back(UavBarrier(slot->verts[slot->currBufIdx].Get()));
            cmdList->ResourceBarrier(UINT(uavs.size()), uavs.data());

            cmdList->SetPipelineState(s.copyPrevPso.Get());
            for (uint32_t i = 0; i < uint32_t(activeList.size()); ++i) {
                auto* slot = activeList[i];
                if (slot->hasPrevPose) continue;
                const uint32_t tableBase = frameDescBase + i * Impl::kSkinTableStride;
                SkinDispatchCB cb{};
                cb.vertCount = slot->model->vertexCount;
                cmdList->SetComputeRoot32BitConstants(0, sizeof(SkinDispatchCB) / 4u, &cb, 0);
                cmdList->SetComputeRootDescriptorTable(3, s.GpuHandle(tableBase + 4u));
                cmdList->Dispatch((cb.vertCount + 63u) / 64u, 1, 1);
            }
        }
    }

    // 3. Dispatch UnpackViewmodelCS if viewmodel stream is active.
    if (s.vmActiveThisFrame) {
        const uint32_t vmTableBase = frameDescBase + s.maxActorsInHeap * Impl::kSkinTableStride;
        D3D12_SHADER_RESOURCE_VIEW_DESC texSrv{};
        texSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        texSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        texSrv.Texture2D.MipLevels = 1;
        texSrv.Format = (viewmodel.unpackMode == 0u) ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R32G32B32A32_UINT;
        s.device->CreateShaderResourceView(viewmodel.packedSharedTex, &texSrv,
                                           s.CpuHandle(vmTableBase + (viewmodel.unpackMode == 0u ? 2u : 3u)));
        s.WriteStructuredUav(vmTableBase + 4u, s.vmVerts[s.vmCurrIdx].Get(), kMaxViewmodelVerts, sizeof(RayVertex));

        SkinDispatchCB vmCb{};
        vmCb.vertCount    = s.vmVertCount;
        vmCb.unpackMode   = viewmodel.unpackMode;
        vmCb.uniformMatId = viewmodel.uniformMatId;
        vmCb.actorFlags   = RT_INST_FLAG_VIEWMODEL;

        cmdList->SetPipelineState(s.unpackVmPso.Get());
        cmdList->SetComputeRoot32BitConstants(0, sizeof(SkinDispatchCB) / 4u, &vmCb, 0);
        cmdList->SetComputeRootDescriptorTable(2, s.GpuHandle(vmTableBase));
        cmdList->SetComputeRootDescriptorTable(3, s.GpuHandle(vmTableBase + 4u));
        const uint32_t vmTris = s.vmVertCount / 3u;
        cmdList->Dispatch((vmTris + 63u) / 64u, 1, 1);
    }

    // 4. Transition skinned vertex buffers -> NON_PIXEL_SHADER_RESOURCE for BLAS refit/rebuild & MV pass.
    std::vector<D3D12_RESOURCE_BARRIER> postSkin;
    postSkin.reserve(activeList.size() * 2u + 2u);
    for (auto* slot : activeList) {
        postSkin.push_back(TransitionBarrier(
            slot->verts[slot->currBufIdx].Get(),
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
        if (!slot->hasPrevPose) {
            postSkin.push_back(TransitionBarrier(
                slot->verts[slot->prevBufIdx].Get(),
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
        }
    }
    if (s.vmActiveThisFrame) {
        postSkin.push_back(TransitionBarrier(
            s.vmVerts[s.vmCurrIdx].Get(),
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
        postSkin.push_back(TransitionBarrier(
            viewmodel.packedSharedTex,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_COMMON));
    }
    if (!postSkin.empty()) {
        cmdList->ResourceBarrier(UINT(postSkin.size()), postSkin.data());
    }

    // 5. Per-entity Tier 1 ALLOW_UPDATE BLAS refits (initial build on frame 0, refit thereafter).
    uint32_t refitCount = 0u;
    uint32_t rebuildCount = 0u;
    for (auto* slot : activeList) {
        const auto& mdl = *slot->model;
        D3D12_RAYTRACING_GEOMETRY_DESC geom{};
        geom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geom.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        geom.Triangles.VertexBuffer.StartAddress = slot->verts[slot->currBufIdx]->GetGPUVirtualAddress();
        geom.Triangles.VertexBuffer.StrideInBytes = sizeof(RayVertex);
        geom.Triangles.VertexCount = mdl.vertexCount;
        geom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        geom.Triangles.IndexBuffer = mdl.indices->GetGPUVirtualAddress();
        geom.Triangles.IndexCount = mdl.indexCount;
        geom.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC buildDesc{};
        buildDesc.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        buildDesc.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE |
                                 D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
        buildDesc.Inputs.NumDescs = 1;
        buildDesc.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        buildDesc.Inputs.pGeometryDescs = &geom;
        buildDesc.DestAccelerationStructureData = slot->blas->GetGPUVirtualAddress();
        buildDesc.ScratchAccelerationStructureData = s.sharedBlasScratch->GetGPUVirtualAddress();

        if (slot->blasBuilt) {
            buildDesc.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
            buildDesc.SourceAccelerationStructureData = slot->blas->GetGPUVirtualAddress();
            ++refitCount;
        } else {
            slot->blasBuilt = true;
            ++rebuildCount;
        }

        cmdList->BuildRaytracingAccelerationStructure(&buildDesc, 0, nullptr);
        // Sequential scratch reuse requires a UAV barrier on scratch between builds.
        D3D12_RESOURCE_BARRIER b[2] = {
            UavBarrier(slot->blas.Get()),
            UavBarrier(s.sharedBlasScratch.Get()),
        };
        cmdList->ResourceBarrier(2, b);

        if (advanceHistory) {
            slot->hasPrevPose = true;
        }
    }

    // 6. Viewmodel BLAS rebuild (PREFER_FAST_BUILD — never refit since SO vertex count varies).
    if (s.vmActiveThisFrame) {
        D3D12_RAYTRACING_GEOMETRY_DESC g{};
        g.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        g.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        g.Triangles.VertexBuffer.StartAddress = s.vmVerts[s.vmCurrIdx]->GetGPUVirtualAddress();
        g.Triangles.VertexBuffer.StrideInBytes = sizeof(RayVertex);
        g.Triangles.VertexCount = s.vmVertCount;
        g.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC buildDesc{};
        buildDesc.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        buildDesc.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
        buildDesc.Inputs.NumDescs = 1;
        buildDesc.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        buildDesc.Inputs.pGeometryDescs = &g;
        buildDesc.DestAccelerationStructureData = s.vmBlas->GetGPUVirtualAddress();
        buildDesc.ScratchAccelerationStructureData = s.vmBlasScratch->GetGPUVirtualAddress();
        cmdList->BuildRaytracingAccelerationStructure(&buildDesc, 0, nullptr);
        D3D12_RESOURCE_BARRIER uav = UavBarrier(s.vmBlas.Get());
        cmdList->ResourceBarrier(1, &uav);
        ++rebuildCount;
        if (advanceHistory) {
            s.vmHasPrev = true;
            s.vmPrevVertCount = s.vmVertCount;
        }
    }

    s.stats.registeredModels     = uint32_t(s.models.size());
    s.stats.activeTier1Actors    = activeCount;
    s.stats.refittedBlasCount    = refitCount;
    s.stats.rebuiltBlasCount     = rebuildCount;
    s.stats.staleReanchoredCount = staleCount;
    s.stats.disoccludedActors    = disoccCount;
    s.stats.totalSkinnedVerts    = totalVerts;
    s.stats.viewmodelTris        = s.vmVertCount / 3u;
    return true;
}

void RtActorSkinSystem::RecordTier1VelocityPass(ID3D12GraphicsCommandList4* cmdList,
                                                uint32_t frameSlot,
                                                const RtLightingFrameParams& frameParams,
                                                D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbGpuVa,
                                                D3D12_CPU_DESCRIPTOR_HANDLE mvRtv,
                                                D3D12_CPU_DESCRIPTOR_HANDLE depthDsv,
                                                ID3D12Resource* sceneViewZRes,
                                                ID3D12Resource* matMetaFlagsRes,
                                                const RtViewmodelStreamDesc& viewmodel) {
    auto& s = *m_impl;
    if (!s.initialized || !cmdList || !sceneViewZRes || !matMetaFlagsRes) return;

    const uint32_t width  = frameParams.renderDims.x;
    const uint32_t height = frameParams.renderDims.y;
    if (width == 0u || height == 0u) return;

    const uint32_t ringIdx = frameSlot % RT_FRAME_RING_SLOTS;
    auto& upload = s.frameSlots[ringIdx];
    const uint32_t velCbStride = AlignUp(sizeof(VelocityDrawCB), 256u);

    const bool hasDsv = (depthDsv.ptr != 0);
    const bool reversedZ = frameParams.depthParams.z > 0.5f;
    ID3D12PipelineState* velPso = !hasDsv
        ? s.velNoDsvPso.Get()
        : (reversedZ ? s.velRevZPso.Get() : s.velFwdZPso.Get());
    cmdList->SetPipelineState(velPso);
    cmdList->SetGraphicsRootSignature(s.velRootSig.Get());
    ID3D12DescriptorHeap* heaps[] = {s.activeDescHeap};
    cmdList->SetDescriptorHeaps(1, heaps);
    cmdList->SetGraphicsRootConstantBufferView(0, frameParamsCbGpuVa);
    cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmdList->OMSetRenderTargets(1, &mvRtv, FALSE, hasDsv ? &depthDsv : nullptr);

    D3D12_RECT scissor{0, 0, LONG(width), LONG(height)};
    cmdList->RSSetScissorRects(1, &scissor);

    const uint32_t velDescBase = ringIdx * s.descPerFrame +
                                 (s.maxActorsInHeap + 2u) * Impl::kSkinTableStride;

    D3D12_SHADER_RESOURCE_VIEW_DESC viewZSrv{};
    viewZSrv.Format = DXGI_FORMAT_R32_FLOAT;
    viewZSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    viewZSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    viewZSrv.Texture2D.MipLevels = 1;

    D3D12_UNORDERED_ACCESS_VIEW_DESC metaUav{};
    metaUav.Format = DXGI_FORMAT_R32_UINT;
    metaUav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;

    // 1. World-space Tier 1 actors (viewport depth [0.05, 1.0] or [0.0, 0.95] matching CS2 world range).
    const float worldMinZ = std::clamp(frameParams.depthParams.x, 0.0f, 1.0f);
    const float worldMaxZ = (frameParams.depthParams.y > 1e-4f)
        ? std::clamp(frameParams.depthParams.x + frameParams.depthParams.y, worldMinZ, 1.0f)
        : 1.0f;
    D3D12_VIEWPORT worldVp{0.0f, 0.0f, float(width), float(height), worldMinZ, worldMaxZ};
    cmdList->RSSetViewports(1, &worldVp);

    uint32_t drawIdx = 0u;
    for (const auto& kv : s.actorSlots) {
        const Impl::ActorGpuSlot& slot = *kv.second;
        if (!slot.activeThisFrame || !slot.model || slot.model->indexCount == 0u) continue;
        // Never stamp the local FP player's procedural fallback head/torso into camera motion vectors
        // (CS2 does not draw the local FP head in the primary depth buffer).
        if ((slot.instanceFlags & RT_INST_FLAG_FP_BODY) != 0u &&
            slot.model->modelKey == kFallbackModelKey)
            continue;
        if (drawIdx >= s.maxActorsInHeap) break;

        const uint32_t tBase = velDescBase + drawIdx * Impl::kVelTableStride;
        s.WriteStructuredSrv(tBase + 0u, slot.verts[slot.currBufIdx].Get(), slot.model->vertexCount, sizeof(RayVertex));
        s.WriteStructuredSrv(tBase + 1u, slot.verts[slot.prevBufIdx].Get(), slot.model->vertexCount, sizeof(RayVertex));
        s.WriteStructuredSrv(tBase + 2u, slot.model->indices.Get(), slot.model->indexCount, sizeof(uint32_t));
        s.device->CreateShaderResourceView(sceneViewZRes, &viewZSrv, s.CpuHandle(tBase + 3u));
        s.device->CreateUnorderedAccessView(matMetaFlagsRes, nullptr, &metaUav, s.CpuHandle(tBase + 4u));

        VelocityDrawCB vcb{};
        vcb.drawFlags = 1u /*indexed*/
                      | (slot.hasPrevPose && !slot.disoccludedThisFrame ? 2u : 0u)
                      | (slot.disoccludedThisFrame ? 8u : 0u);
        vcb.currViewProj = frameParams.viewProj;
        vcb.prevViewProj = frameParams.prevViewProj;
        vcb.currToPrev   = slot.currToPrev;
        vcb.depthEps     = {1.5f, 0.004f, frameParams.depthParams.w, 0.0f};

        const uint64_t cbOff = uint64_t(drawIdx) * velCbStride;
        std::memcpy(upload.velCbMapped + cbOff, &vcb, sizeof(vcb));

        cmdList->SetGraphicsRootConstantBufferView(1, upload.velCbUpload->GetGPUVirtualAddress() + cbOff);
        cmdList->SetGraphicsRootDescriptorTable(2, s.GpuHandle(tBase));
        cmdList->SetGraphicsRootDescriptorTable(3, s.GpuHandle(tBase + 4u));
        cmdList->DrawInstanced(slot.model->indexCount, 1, 0, 0);
        ++drawIdx;
    }

    // 2. First-person viewmodel velocity pass under CS2's [0.0, 0.1] depth range & separate FOV.
    if (s.vmActiveThisFrame && s.vmVertCount >= 3u) {
        D3D12_VIEWPORT vmVp{0.0f, 0.0f, float(width), float(height),
                            0.0f, frameParams.depthParams.w > 1e-4f ? frameParams.depthParams.w : 0.1f};
        cmdList->RSSetViewports(1, &vmVp);

        const uint32_t vmDrawIdx = s.maxActorsInHeap;
        const uint32_t tBase = velDescBase + vmDrawIdx * Impl::kVelTableStride;
        s.WriteStructuredSrv(tBase + 0u, s.vmVerts[s.vmCurrIdx].Get(), kMaxViewmodelVerts, sizeof(RayVertex));
        s.WriteStructuredSrv(tBase + 1u, s.vmVerts[s.vmPrevIdx].Get(), kMaxViewmodelVerts, sizeof(RayVertex));
        s.WriteStructuredSrv(tBase + 2u, s.dummyBuf.Get(), 1u, sizeof(uint32_t)); // unused (non-indexed)
        s.device->CreateShaderResourceView(sceneViewZRes, &viewZSrv, s.CpuHandle(tBase + 3u));
        s.device->CreateUnorderedAccessView(matMetaFlagsRes, nullptr, &metaUav, s.CpuHandle(tBase + 4u));

        const bool vmValidPrev = !s.vmDisoccludedThisFrame;
        VelocityDrawCB vcb{};
        vcb.drawFlags = 4u /*isViewmodel*/
                      | (vmValidPrev ? 2u : 0u)
                      | (vmValidPrev ? 0u : 8u);
        vcb.currViewProj = viewmodel.currVmViewProj;
        vcb.prevViewProj = viewmodel.prevVmViewProj;
        vcb.currToPrev   = Identity3x4();
        vcb.depthEps     = {0.75f, 0.01f, vmVp.MaxDepth, 0.0f};

        const uint64_t cbOff = uint64_t(vmDrawIdx) * velCbStride;
        std::memcpy(upload.velCbMapped + cbOff, &vcb, sizeof(vcb));

        cmdList->SetGraphicsRootConstantBufferView(1, upload.velCbUpload->GetGPUVirtualAddress() + cbOff);
        cmdList->SetGraphicsRootDescriptorTable(2, s.GpuHandle(tBase));
        cmdList->SetGraphicsRootDescriptorTable(3, s.GpuHandle(tBase + 4u));
        cmdList->DrawInstanced(s.vmVertCount, 1, 0, 0);
    }

    // Ensure atomic InterlockedOr stamps into RT_MatMeta_Ng are visible to subsequent Sync A passes.
    D3D12_RESOURCE_BARRIER metaUavEnd = UavBarrier(matMetaFlagsRes);
    cmdList->ResourceBarrier(1, &metaUavEnd);
}

void RtActorSkinSystem::AppendTlasInstances(std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& outDescs,
                                            std::vector<RayInstanceInfo>& outInfos,
                                            uint32_t& inOutGeoLocalSlot,
                                            ID3D12DescriptorHeap* bindlessHeap,
                                            uint32_t descriptorIncrement,
                                            uint32_t bindlessGeoHeapBase,
                                            uint32_t bindlessGeoCapacity) const {
    const auto& s = *m_impl;
    if (!s.initialized) return;

    auto writeBindlessSrv = [&](ID3D12Resource* res, uint32_t count, uint32_t stride, bool rawByteAddr) -> uint32_t {
        if (!res || inOutGeoLocalSlot >= bindlessGeoCapacity) return RT_INVALID_INDEX;
        const uint32_t localIdx = inOutGeoLocalSlot++;
        if (bindlessHeap && descriptorIncrement > 0u) {
            D3D12_CPU_DESCRIPTOR_HANDLE h = bindlessHeap->GetCPUDescriptorHandleForHeapStart();
            h.ptr += SIZE_T(bindlessGeoHeapBase + localIdx) * descriptorIncrement;
            D3D12_SHADER_RESOURCE_VIEW_DESC d{};
            d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            if (rawByteAddr) {
                d.Format = DXGI_FORMAT_R32_TYPELESS;
                d.Buffer.NumElements = (std::max)(count, 1u);
                d.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            } else {
                d.Format = DXGI_FORMAT_UNKNOWN;
                d.Buffer.NumElements = (std::max)(count, 1u);
                d.Buffer.StructureByteStride = stride;
            }
            s.device->CreateShaderResourceView(res, &d, h);
        }
        return localIdx;
    };

    uint32_t entitySlotCounter = 0u;
    for (const auto& kv : s.actorSlots) {
        const Impl::ActorGpuSlot& slot = *kv.second;
        if (!slot.activeThisFrame || !slot.blasBuilt || !slot.blas || !slot.model) continue;
        if (outDescs.size() >= RT_MAX_TLAS_INSTANCES || inOutGeoLocalSlot + 4u > bindlessGeoCapacity) break;

        const uint32_t instId = uint32_t(outInfos.size());

        D3D12_RAYTRACING_INSTANCE_DESC desc{};
        desc.Transform[0][0] = 1.0f;
        desc.Transform[1][1] = 1.0f;
        desc.Transform[2][2] = 1.0f;
        desc.InstanceID = instId;
        desc.InstanceMask = UINT(slot.instanceMask & 0xFFu);
        desc.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
        desc.AccelerationStructure = slot.blas->GetGPUVirtualAddress();
        outDescs.push_back(desc);

        RayInstanceInfo info{};
        info.vbSrvIdx     = writeBindlessSrv(slot.verts[slot.currBufIdx].Get(), slot.model->vertexCount, sizeof(RayVertex), false);
        info.ibSrvIdx     = writeBindlessSrv(slot.model->indices.Get(), slot.model->indexCount, sizeof(uint32_t), false);
        info.triMatSrvIdx = writeBindlessSrv(slot.model->triMatIds.Get(),
                                             (slot.model->indexCount / 3u + 1u) / 2u, 4u, true);
        info.prevVbSrvIdx = writeBindlessSrv(slot.verts[slot.prevBufIdx].Get(), slot.model->vertexCount, sizeof(RayVertex), false);
        info.uniformMatId = slot.overrideMatId;
        info.flags        = slot.instanceFlags;
        info.vertexOffset = 0u;
        info.entitySlot   = entitySlotCounter++;
        info.currToPrev   = slot.currToPrev;
        outInfos.push_back(info);
    }

    // Viewmodel BLAS (RT_MASK_VIEWMODEL = 0x10; self-shadow only, excluded from reflections/GI).
    if (s.vmActiveThisFrame && s.vmVertCount >= 3u && s.vmBlas &&
        outDescs.size() < RT_MAX_TLAS_INSTANCES && inOutGeoLocalSlot + 2u <= bindlessGeoCapacity) {
        const uint32_t instId = uint32_t(outInfos.size());
        D3D12_RAYTRACING_INSTANCE_DESC desc{};
        desc.Transform[0][0] = 1.0f;
        desc.Transform[1][1] = 1.0f;
        desc.Transform[2][2] = 1.0f;
        desc.InstanceID = instId;
        desc.InstanceMask = RT_MASK_VIEWMODEL;
        desc.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
        desc.AccelerationStructure = s.vmBlas->GetGPUVirtualAddress();
        outDescs.push_back(desc);

        RayInstanceInfo info{};
        info.vbSrvIdx     = writeBindlessSrv(s.vmVerts[s.vmCurrIdx].Get(), s.vmVertCount, sizeof(RayVertex), false);
        info.ibSrvIdx     = RT_INVALID_INDEX; // non-indexed triangle list
        info.triMatSrvIdx = RT_INVALID_INDEX;
        info.prevVbSrvIdx = writeBindlessSrv(s.vmVerts[s.vmPrevIdx].Get(), s.vmVertCount, sizeof(RayVertex), false);
        info.uniformMatId = s.vmUniformMatId;
        info.flags        = RT_INST_FLAG_VIEWMODEL;
        info.vertexOffset = 0u;
        info.entitySlot   = RT_INVALID_INDEX;
        info.currToPrev   = Identity3x4();
        outInfos.push_back(info);
    }
}

RtActorSkinStats RtActorSkinSystem::GetStats() const {
    return m_impl->stats;
}

} // namespace Filmmaker::RtLighting
