#pragma once
#ifndef AFX_RT_LIGHTING_ABI_H
#define AFX_RT_LIGHTING_ABI_H

// ============================================================================
// Shared C++17 / HLSL SM 6.5 (-T cs_6_5 -O3, NO -enable-16bit-types) ABI
// for the SourceMVM Replacement Ray-Traced Lighting Renderer.
//
// Canonical source of truth locked across all Threads 1-4 architects:
//   - 8-bit TLAS InstanceMask (#48)
//   - 28 B RayVertex with FP32 UVs (CS2 world UVs reach +/-10,000)
//   - 64 B RayMaterial (strict 32-bit packing for SM 6.5 portability)
//   - 80 B RayInstanceInfo (16-byte aligned)
//   - 96 B BlendMaterialMeta (multi-layer csgo_environment_blend / 2way / 3layer)
//   - 64 B MaterialOverrideEntry + MaterialWeatherParams (#21/#34)
//   - 64 B UnifiedLight (#26/#51)
//   - 160 B HdriLightingParams (#30/#46)
//   - 560 B RtLightingFrameParams (Sync A & Sync B shared frame constants)
// ============================================================================

#ifdef __cplusplus
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace Filmmaker::RtLighting {

using uint = uint32_t;

struct RtFloat2 {
    float x = 0.0f;
    float y = 0.0f;
};
struct RtFloat3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};
struct RtFloat4 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
};
struct RtUint2 {
    uint32_t x = 0u;
    uint32_t y = 0u;
};
struct RtUint4 {
    uint32_t x = 0u;
    uint32_t y = 0u;
    uint32_t z = 0u;
    uint32_t w = 0u;
};
// Row-major 3x4 (matches D3D12_RAYTRACING_INSTANCE_DESC::Transform[3][4]).
struct RtFloat3x4 {
    float m[3][4] = {
        {1.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 1.0f, 0.0f},
    };
};
// Row-major 4x4 (matches Environment::Matrix).
struct RtFloat4x4 {
    float m[4][4] = {
        {1.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, 1.0f},
    };
};

#define RT_CONST static constexpr
#define RT_UINT uint32_t

#else // HLSL (SM 6.5, -T cs_6_5 -O3)

#define RtFloat2   float2
#define RtFloat3   float3
#define RtFloat4   float4
#define RtUint2    uint2
#define RtUint4    uint4
#define RtFloat3x4 row_major float3x4
#define RtFloat4x4 row_major float4x4
#define RT_CONST   static const
#define RT_UINT    uint

#endif

// ----------------------------------------------------------------------------
// Indirect queues can exceed D3D12's 65535 groups per axis at 4K.
// Keep short queues in one row. Tail groups in the last row exit before reading.
RT_CONST RT_UINT RT_QUEUE_ROW_GROUPS = 1024u;
inline RT_UINT RtQueueGroupsX(RT_UINT groups) {
    return groups <= 65535u ? groups : RT_QUEUE_ROW_GROUPS;
}
inline RT_UINT RtQueueGroupsY(RT_UINT groups) {
    return groups <= 65535u ? 1u : 1u + (groups - 1u) / RT_QUEUE_ROW_GROUPS;
}
inline RT_UINT RtQueueIndex(RT_UINT x, RT_UINT y, RT_UINT groupWidth) {
    return x + y * (RT_QUEUE_ROW_GROUPS * groupWidth);
}

// Independent per-pixel origins for the two coordinates of the R2 sequence.
// Fixed point keeps its low bits when a long session passes millions of samples.
inline RT_UINT RtDiskPhase(RT_UINT x, RT_UINT y, RT_UINT light, RT_UINT sampleIdx, RT_UINT axis) {
    RT_UINT v = (x | (y << 16u)) ^ (light * 0x9E3779B9u) ^ (axis * 0xD1B54A35u);
    v = v * 747796405u + 2891336453u;
    v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
    v ^= v >> 22u;
    return (v + sampleIdx * (axis == 0u ? 3242174889u : 2447445414u)) >> 8u;
}
#ifndef __cplusplus
float2 RtDiskSample02(uint2 px, uint lightId, uint sampleIdx) {
    return float2(RtDiskPhase(px.x, px.y, lightId, sampleIdx, 0u),
                  RtDiskPhase(px.x, px.y, lightId, sampleIdx, 1u)) * (1.0 / 16777216.0);
}
#endif

// Reversed float depth already retains precision at distance. The old
// quadratic forward-depth allowance could move a receiver through a wall
// (over 8 units at 8192 units away), detaching its contact shadow.
inline float RtShadowReceiverBias(float distanceHU, bool reversed, float scale) {
    float d = distanceHU * distanceHU * 1.2e-7f * scale;
    if (reversed && d > 0.25f) d = 0.25f;
    return d > 0.015f ? d : 0.015f;
}

// For real-time mirror lobes, taper the random microfacet slope to zero.
// The reflected direction still follows the material normal (including ripples).
// The ray cone retains the authored roughness for texture filtering.
inline float RtReflectionSlopeScale(float roughness, bool offline) {
    if (offline || roughness >= 0.12f) return 1.0f;
    if (roughness <= 0.045f) return 0.0f;
    float t = (roughness - 0.045f) / 0.075f;
    return t * t * (3.0f - 2.0f * t);
}

// Only a near-coplanar, outward-facing shell can be the rasterized receiver.
// A nearby second wall, shelf or floor must still block the reflection.
inline bool RtReflectionSelfShell(float alignment, float planeDistance, float rayDistance) {
    return alignment >= 0.985f && planeDistance <= 0.45f && rayDistance < 0.60f;
}

// A full-resolution, unreused cosine sample already contains the complete
// Monte Carlo estimate. Only shifted/reused samples need a geometry ratio.
inline float RtGiResolveGain(bool independent, float cosTheta, float weight) {
    if (independent) return 1.0f;
    float gain = cosTheta * weight * 0.31830988618f;
    return gain < 1.5f ? gain : 1.5f;
}

// Limit only extreme, unsupported single-ray events. The previous sample is
// unfiltered, so even a one-pixel light passes at full strength on frame two.
inline float RtIsolatedRayScale(float current, float prev, float neighbor, float floorLum) {
    float reference = prev > neighbor ? prev : neighbor;
    float knee = 6.0f * reference + floorLum;
    if (!(current > knee)) return 1.0f;
    float excess = current - knee;
    return (knee + knee * (excess / (excess + knee))) / current;
}

// Same-pixel stabilization after reconstruction. Inputs are absolute deltas.
// Keep an effective history of only a few frames. At a quarter pixel of
// motion or a significant lighting change the current frame wins outright.
inline float RtStillHistoryWeight(float speedPx, float dz, float viewZ, float contrast) {
    if (!(speedPx < 0.25f && dz <= 0.0015f * viewZ && contrast < 0.25f)) return 0.0f;
    float motion = speedPx <= 0.025f ? 1.0f : (0.25f - speedPx) / 0.225f;
    float color = contrast <= 0.05f ? 1.0f : (0.25f - contrast) / 0.20f;
    return 0.78f * motion * color;
}

// Sentinel & Capacity Constants
// ----------------------------------------------------------------------------
RT_CONST RT_UINT RT_INVALID_INDEX             = 0xFFFFFFFFu;
RT_CONST RT_UINT RT_INVALID_TEX16             = 0xFFFFu;
RT_CONST RT_UINT RT_MAX_TLAS_INSTANCES        = 512u;
RT_CONST RT_UINT RT_MAX_MATERIAL_OVERRIDES    = 256u;
RT_CONST RT_UINT RT_MAX_SMOKES                = 8u;
RT_CONST RT_UINT RT_FRAME_RING_SLOTS          = 3u;

// Default mip caps for DX12 bindless VPK material texture pool
RT_CONST RT_UINT RT_VPK_OPAQUE_TEX_MAX_DIM    = 256u;
RT_CONST RT_UINT RT_VPK_CUTOUT_TEX_MAX_DIM    = 512u;
RT_CONST RT_UINT RT_VPK_NORMAL_TEX_MAX_DIM    = 128u;

// A cut-out threshold no texel reaches, given to window panes: rays that test alpha pass through,
// so daylight reaches the room behind, while reflections, glass and material lookups (which test
// only RT_MAT_FLAG_ALPHA_TEST surfaces) still hit them.
RT_CONST float RT_MAT_CUTOFF_LIGHT_PANE        = 2.0f;

// ----------------------------------------------------------------------------
// Canonical 8-Bit TLAS InstanceMask (#48)
// ----------------------------------------------------------------------------
RT_CONST RT_UINT RT_MASK_STATIC_OPAQUE        = 0x01u; // Static world + static props + scaled distant 3D skybox (OPAQUE)
RT_CONST RT_UINT RT_MASK_CUTOUT_FOLIAGE       = 0x02u; // Static fences/grates + wind-refitted animFoliageBlas (NON-OPAQUE)
RT_CONST RT_UINT RT_MASK_DYNAMIC_ACTORS       = 0x04u; // Tier 1 actors/ragdolls/weapons/doors + Tier 2 SO + OBJ/GLB + debrisBlas
RT_CONST RT_UINT RT_MASK_FP_BODY              = 0x08u; // Local FP player full body+head (fallback headBlas)
RT_CONST RT_UINT RT_MASK_VIEWMODEL            = 0x10u; // First-person gun+hands (camera-anchored; VM self-shadow only)
RT_CONST RT_UINT RT_MASK_STAINED_GLASS        = 0x20u; // Stained glass (NON-OPAQUE: RGB shadow tint + reflections + rain cover)
RT_CONST RT_UINT RT_MASK_CLEAR_GLASS_WATER    = 0x40u; // Clear/tinted architectural glass & water (reflections + rain skylights)
RT_CONST RT_UINT RT_MASK_EMISSIVE_AND_FX      = 0x80u; // Non-shadow-casting emissive panels + optional ParticleShadowStream (NON-OPAQUE)

// Standard RayQuery InstanceInclusionMask presets
RT_CONST RT_UINT RT_TRACE_WORLD_SHADOW        = 0xAFu; // 0x01|0x02|0x04|0x08|0x20|0x80 (skip INST_EMISSIVE_ONLY in Proceed)
RT_CONST RT_UINT RT_TRACE_WORLD_SHADOW_NO_FX  = 0x2Fu; // 0x01|0x02|0x04|0x08|0x20 (when particle shadows off)
RT_CONST RT_UINT RT_TRACE_VM_SELF_SHADOW      = 0x10u; // Viewmodel self-shadow only
RT_CONST RT_UINT RT_TRACE_VM_WALL_GUARD       = 0x01u; // camera -> P_vm static-world wall-clip guard
RT_CONST RT_UINT RT_TRACE_VM_WORLD_SHADOW     = 0xA7u; // 0x01|0x02|0x04|0x20|0x80 (excludes FP body 0x08 & VM 0x10)
RT_CONST RT_UINT RT_TRACE_VM_WORLD_SHADOW_NO_FX = 0x27u;
RT_CONST RT_UINT RT_TRACE_RTGI_BOUNCE         = 0xAFu; // Commits INST_EMISSIVE_ONLY, skips INST_PARTICLE_SMOKE
RT_CONST RT_UINT RT_TRACE_RTGI_VM_BOUNCE      = 0xA7u; // Viewmodel GI bounce after wall-clip guard
RT_CONST RT_UINT RT_TRACE_REFLECTION_OPAQUE   = 0xEFu; // Everything except foreshortened viewmodel 0x10
RT_CONST RT_UINT RT_TRACE_REFLECTION_GLASS0   = 0xAFu; // Bounce-0 from clear glass surface (skips 0x40 self-hit)
RT_CONST RT_UINT RT_TRACE_RAIN_ROOF           = 0x67u; // 0x01|0x02|0x04|0x20|0x40 (world + foliage + doors + stained/clear glass roofs)
RT_CONST RT_UINT RT_TRACE_STATIC_MAT_SNAP     = 0x03u; // 0x01|0x02 (authoritative MVMCAST8 MaterialId lookup)

// ----------------------------------------------------------------------------
// Semantic Material Classes (4-bit: 0..15, shared across G-Buffer & MVMCAST8)
// ----------------------------------------------------------------------------
RT_CONST RT_UINT RT_MAT_CLASS_DEFAULT         = 0u;
RT_CONST RT_UINT RT_MAT_CLASS_CONCRETE        = 1u;
RT_CONST RT_UINT RT_MAT_CLASS_STONE_COBBLE    = 2u;
RT_CONST RT_UINT RT_MAT_CLASS_ASPHALT         = 3u;
RT_CONST RT_UINT RT_MAT_CLASS_WOOD            = 4u;
RT_CONST RT_UINT RT_MAT_CLASS_DIRT_SAND       = 5u;
RT_CONST RT_UINT RT_MAT_CLASS_GRASS_MUD       = 6u;
RT_CONST RT_UINT RT_MAT_CLASS_METAL           = 7u;
RT_CONST RT_UINT RT_MAT_CLASS_WEAPON_METAL    = 8u;
RT_CONST RT_UINT RT_MAT_CLASS_GLASS           = 9u;
RT_CONST RT_UINT RT_MAT_CLASS_WATER           = 10u;
RT_CONST RT_UINT RT_MAT_CLASS_FOLIAGE_LEAF    = 11u;
RT_CONST RT_UINT RT_MAT_CLASS_CLOTH_FABRIC    = 12u;
RT_CONST RT_UINT RT_MAT_CLASS_SKIN            = 13u;
RT_CONST RT_UINT RT_MAT_CLASS_PLASTIC_TILE    = 14u;
RT_CONST RT_UINT RT_MAT_CLASS_EMISSIVE        = 15u;

// ----------------------------------------------------------------------------
// RayMaterial Flags (bits [0..23] of RayMaterial::flagsAndClass)
// ----------------------------------------------------------------------------
RT_CONST RT_UINT RT_MAT_FLAG_OPAQUE           = 1u << 0;
RT_CONST RT_UINT RT_MAT_FLAG_ALPHA_TEST       = 1u << 1;
RT_CONST RT_UINT RT_MAT_FLAG_FOLIAGE_ANIM     = 1u << 2;
RT_CONST RT_UINT RT_MAT_FLAG_GLASS_CLEAR      = 1u << 3;
RT_CONST RT_UINT RT_MAT_FLAG_GLASS_STAINED    = 1u << 4;
RT_CONST RT_UINT RT_MAT_FLAG_WATER            = 1u << 5;
RT_CONST RT_UINT RT_MAT_FLAG_TRANSMISSIVE     = 1u << 6;  // F_TRANSMISSIVE_BACKFACE_NDOTL (tarps/cloth/foliage)
RT_CONST RT_UINT RT_MAT_FLAG_TWO_WAY_BLEND    = 1u << 7;
RT_CONST RT_UINT RT_MAT_FLAG_THREE_WAY_BLEND  = 1u << 8;
RT_CONST RT_UINT RT_MAT_FLAG_EMISSIVE         = 1u << 9;  // F_SELF_ILLUM
RT_CONST RT_UINT RT_MAT_FLAG_DOUBLE_SIDED     = 1u << 10;
RT_CONST RT_UINT RT_MAT_FLAG_NO_SHADOW        = 1u << 11; // F_DO_NOT_CAST_SHADOWS
RT_CONST RT_UINT RT_MAT_FLAG_BLOCKLIGHT            = 1u << 12; // toolsblocklight
RT_CONST RT_UINT RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA = 1u << 13; // Source 2 csgo_environment* packs roughness in normalTex.a

// ----------------------------------------------------------------------------
// RayInstanceInfo Flags (RayInstanceInfo::flags)
// ----------------------------------------------------------------------------
RT_CONST RT_UINT RT_INST_FLAG_INDEXED         = 1u << 0;
RT_CONST RT_UINT RT_INST_FLAG_SKINNED         = 1u << 1;
RT_CONST RT_UINT RT_INST_FLAG_NON_OPAQUE      = 1u << 2;
RT_CONST RT_UINT RT_INST_FLAG_FOLIAGE         = 1u << 3;
RT_CONST RT_UINT RT_INST_FLAG_STAINED_GLASS   = 1u << 4;
RT_CONST RT_UINT RT_INST_FLAG_CLEAR_GLASS     = 1u << 5;
RT_CONST RT_UINT RT_INST_FLAG_EMISSIVE_ONLY   = 1u << 6;
RT_CONST RT_UINT RT_INST_FLAG_PARTICLE_SMOKE  = 1u << 7;
RT_CONST RT_UINT RT_INST_FLAG_VIEWMODEL       = 1u << 8;
RT_CONST RT_UINT RT_INST_FLAG_STALE_REANCHOR  = 1u << 9;  // Tier 1 off-frustum re-anchored rigid delta
RT_CONST RT_UINT RT_INST_FLAG_DYNAMIC_ACTOR   = 1u << 10;
RT_CONST RT_UINT RT_INST_FLAG_FP_BODY         = 1u << 11;

// ----------------------------------------------------------------------------
// G-Buffer o4 (RT_MatMeta_Ng, R32_UINT) Layout (#44)
//   bits [3:0]   = RT_MAT_CLASS_* (0..15)
//   bits [15:4]  = RT_GBUF_FLAG_*
//   bits [31:16] = 16-bit snorm8x2 octahedral geometric normal N_g
// ----------------------------------------------------------------------------
RT_CONST RT_UINT RT_GBUF_CLASS_MASK           = 0x0Fu;
RT_CONST RT_UINT RT_GBUF_FLAG_DYNAMIC_ACTOR   = 1u << 4;
RT_CONST RT_UINT RT_GBUF_FLAG_VIEWMODEL       = 1u << 5;
RT_CONST RT_UINT RT_GBUF_FLAG_FOLIAGE         = 1u << 6;
RT_CONST RT_UINT RT_GBUF_FLAG_CLOTH           = 1u << 7;
RT_CONST RT_UINT RT_GBUF_FLAG_GLASS_PROXY     = 1u << 8;
RT_CONST RT_UINT RT_GBUF_FLAG_WATER           = 1u << 9;
RT_CONST RT_UINT RT_GBUF_FLAG_HAS_EMISSIVE    = 1u << 10;
RT_CONST RT_UINT RT_GBUF_FLAG_NO_MATERIAL_AO  = 1u << 11;
RT_CONST RT_UINT RT_GBUF_FLAG_WEAPON_F0_02    = 1u << 12;
RT_CONST RT_UINT RT_GBUF_FLAG_FALLBACK_HEUR   = 1u << 13;
RT_CONST RT_UINT RT_GBUF_FLAG_DISOCCLUDED     = 1u << 14;
RT_CONST RT_UINT RT_GBUF_FLAG_SKINNED         = 1u << 15;

// G-Buffer v5 runtime uniform keep-mask (cb{metaCbSlot}[0].z, 0 = Full RT zero-lit)
RT_CONST RT_UINT RT_GBUF_KEEP_NONE                = 0u;
RT_CONST RT_UINT RT_GBUF_KEEP_NATIVE_DIRECT_SUN   = 1u << 0; // sunRadianceInsts, t1 baked direct, probeOcclusionSlot (+ t3 with GI)
RT_CONST RT_UINT RT_GBUF_KEEP_NATIVE_LOCAL_LIGHTS = 1u << 1; // clustered lampLoopHeads
RT_CONST RT_UINT RT_GBUF_KEEP_NATIVE_GI           = 1u << 2; // t2 irradiance, probeSlot, cb3[18] ambient fill (+ t3 with sun)
RT_CONST RT_UINT RT_GBUF_KEEP_NATIVE_SPEC         = 1u << 3; // cubeSlots / cubeArraySlots
RT_CONST RT_UINT RT_GBUF_KEEP_NATIVE_FOG          = 1u << 4; // fogGuardInstIdx
RT_CONST RT_UINT RT_GBUF_KEEP_ALL_NATIVE          = 0x1Fu;

// Validation mask bits for specular / denoiser isolation (#33/#49/#324)
RT_CONST RT_UINT RT_SPEC_MASK_VIEWMODEL       = 1u << 0;
RT_CONST RT_UINT RT_SPEC_MASK_COAT_LOBE       = 1u << 1;
RT_CONST RT_UINT RT_SPEC_MASK_GLASS           = 1u << 2;
RT_CONST RT_UINT RT_SPEC_MASK_DYNAMIC_HIT     = 1u << 3;
RT_CONST RT_UINT RT_SPEC_MASK_DUAL            = 1u << 5; // both coat and substrate use the traced radiance
RT_CONST RT_UINT RT_SPEC_MASK_UNTRACED        = 1u << 4; // PERF checkerboard skipped pixel -> 4-neighbor reconstruct in SVGF

// ----------------------------------------------------------------------------
// Engine Modes ("Eevee vs Cycles"), Modular Feature Bitmask & Quality Presets
// ----------------------------------------------------------------------------
RT_CONST RT_UINT RT_ENGINE_OFF                = 0u; // Native CS2 (0 ms)
RT_CONST RT_UINT RT_ENGINE_RASTER_GI          = 1u; // Raster + GI ("Eevee / Fast", ~5.5-8.5 ms)
RT_CONST RT_UINT RT_ENGINE_HYBRID             = 2u; // Hybrid RT (granular per-feature bitmask)
RT_CONST RT_UINT RT_ENGINE_FULL               = 3u; // Full RT (complete DXR 1.1 replacement)
RT_CONST RT_UINT RT_ENGINE_OFFLINE            = 4u; // Offline Path Traced ("Cycles", 8-64 SPP + EXR)

RT_CONST RT_UINT RT_FEAT_NONE                 = 0u;
RT_CONST RT_UINT RT_FEAT_DIRECT_SUN           = 1u << 0; // DXR soft sun shadows (0 = keep CS2 native sun/CSM/t1/probeOcclusion)
RT_CONST RT_UINT RT_FEAT_LOCAL_LIGHTS         = 1u << 1; // DXR ReSTIR DI local lamps (0 = keep CS2 clustered lamps)
RT_CONST RT_UINT RT_FEAT_RTGI                 = 1u << 2; // SHaRC + ReSTIR GI bounce + RT AO (0 = keep CS2 t2/probes/SSAO)
RT_CONST RT_UINT RT_FEAT_REFLECTIONS          = 1u << 3; // Hi-Z SSR + DXR opaque/wet reflections (0 = keep CS2 cubemaps/water)
RT_CONST RT_UINT RT_FEAT_GLASS                = 1u << 4; // Sparse GlassGBuffer + Sync B glass RT (0 = keep CS2 native glass)
RT_CONST RT_UINT RT_FEAT_VOLUMETRICS          = 1u << 5; // Froxel volumetrics + SmokeDirectAtlas (0 = keep CS2 fog; 0 ms if Fog=0)
RT_CONST RT_UINT RT_FEAT_SKY_REPLACEMENT      = 1u << 6; // HDRI / Hillaire sky backdrop + clouds (0 = keep CS2 native skybox)
RT_CONST RT_UINT RT_FEAT_RT_POSTPROCESS       = 1u << 7; // Filmic AgX/ACES/Bloom/CAS post (0 = native CS2 post_process.vfx_ps)

RT_CONST RT_UINT RT_FEAT_DIRECT_SHADOWS       = RT_FEAT_DIRECT_SUN | RT_FEAT_LOCAL_LIGHTS;
RT_CONST RT_UINT RT_FEAT_EEVEE_DEFAULT        = RT_FEAT_RTGI;
// The sun and lamps have to be traced wherever bounced light is: the game keeps its lamps in the same lightmap as
// its bounced light, and its sun does not follow our sky.
RT_CONST RT_UINT RT_FEAT_HYBRID_DEFAULT       = RT_FEAT_DIRECT_SHADOWS | RT_FEAT_RTGI | RT_FEAT_REFLECTIONS | RT_FEAT_SKY_REPLACEMENT | RT_FEAT_RT_POSTPROCESS;
RT_CONST RT_UINT RT_FEAT_PERF_DEFAULT         = RT_FEAT_DIRECT_SHADOWS | RT_FEAT_RTGI | RT_FEAT_SKY_REPLACEMENT | RT_FEAT_RT_POSTPROCESS;
RT_CONST RT_UINT RT_FEAT_FULL_MASK            = RT_FEAT_DIRECT_SHADOWS | RT_FEAT_RTGI | RT_FEAT_REFLECTIONS | RT_FEAT_GLASS | RT_FEAT_VOLUMETRICS | RT_FEAT_SKY_REPLACEMENT | RT_FEAT_RT_POSTPROCESS;

// ----------------------------------------------------------------------------
// Quality Presets, Debug View Modes, Dirty Flags & UnifiedLight Types
// ----------------------------------------------------------------------------
RT_CONST RT_UINT RT_QUALITY_PERF              = 0u; // 0.5 spp, SVGF, 128x72x64 froxels
RT_CONST RT_UINT RT_QUALITY_BALANCED          = 1u; // 1 spp, NRD, 160x90x64..128 froxels
RT_CONST RT_UINT RT_QUALITY_HIGH              = 2u; // 1 spp full-res DI/GI, NRD, 160x90x128
RT_CONST RT_UINT RT_QUALITY_OFFLINE           = 3u; // Unbiased multi-spp path tracer, denoiser off
#ifdef __cplusplus
inline uint32_t RtEffectiveFramePreset(uint32_t requested, bool capturing) noexcept {
    return (requested == RT_QUALITY_OFFLINE && !capturing) ? RT_QUALITY_BALANCED : requested;
}
// Below 64 samples a raw Cycles frame is grainy, and its spike limits make dark rooms darker. Only the shutter blur,
// which averages several frames, and 64 or more samples are worth it over the denoised path-traced view.
inline bool RtRenderJobWantsRawSamples(uint32_t samples, uint32_t shutterSubFrames) noexcept {
    return shutterSubFrames > 1u || samples >= 64u;
}
#endif

RT_CONST RT_UINT RT_DEBUG_NONE                = 0u;
RT_CONST RT_UINT RT_DEBUG_VPK_ALBEDO          = 1u;
RT_CONST RT_UINT RT_DEBUG_WORLD_NORMAL        = 2u;
RT_CONST RT_UINT RT_DEBUG_HIT_DISTANCE        = 3u;
RT_CONST RT_UINT RT_DEBUG_MATERIAL_CLASS      = 4u;
RT_CONST RT_UINT RT_DEBUG_CUTOUT_ALPHA        = 5u;
RT_CONST RT_UINT RT_DEBUG_INSTANCE_MASK       = 6u;
RT_CONST RT_UINT RT_DEBUG_GBUFFER_ALBEDO      = 7u;
RT_CONST RT_UINT RT_DEBUG_GBUFFER_ROUGH_METAL = 8u;
RT_CONST RT_UINT RT_DEBUG_DIRECT_SHADOW       = 9u;
RT_CONST RT_UINT RT_DEBUG_RTGI_DIFFUSE        = 10u;
RT_CONST RT_UINT RT_DEBUG_RT_REFLECTIONS      = 11u;
RT_CONST RT_UINT RT_DEBUG_MOTION_VECTORS      = 12u;
RT_CONST RT_UINT RT_DEBUG_FROXEL_VOLUMETRICS  = 13u;

RT_CONST RT_UINT RT_DIRTY_MAT_OVERRIDE        = 1u << 0;
RT_CONST RT_UINT RT_DIRTY_REFLECTION_RESET    = 1u << 1;
RT_CONST RT_UINT RT_DIRTY_GI_ALBEDO           = 1u << 2;
RT_CONST RT_UINT RT_DIRTY_SKY_TRANSFORM       = 1u << 3;
RT_CONST RT_UINT RT_DIRTY_SKY_CONTENT         = 1u << 4;
RT_CONST RT_UINT RT_DIRTY_SUN                 = 1u << 5;
RT_CONST RT_UINT RT_DIRTY_CAMERA_CUT          = 1u << 6;
RT_CONST RT_UINT RT_DIRTY_LIGHTS              = 1u << 7;

RT_CONST RT_UINT RT_LIGHT_TYPE_POINT          = 0u;
RT_CONST RT_UINT RT_LIGHT_TYPE_SPOT           = 1u;
RT_CONST RT_UINT RT_LIGHT_TYPE_RECT_AREA      = 2u;
RT_CONST RT_UINT RT_LIGHT_TYPE_SPHERE_AREA    = 3u;
RT_CONST RT_UINT RT_LIGHT_TYPE_EMISSIVE_CARD  = 4u;

RT_CONST RT_UINT RT_LIGHT_FLAG_CASTS_SHADOW   = 1u << 8;
RT_CONST RT_UINT RT_LIGHT_FLAG_TRANSIENT_VFX  = 1u << 9;
RT_CONST RT_UINT RT_LIGHT_FLAG_DOORWAY_PORTAL = 1u << 10;
RT_CONST RT_UINT RT_LIGHT_FLAG_TWO_SIDED      = 1u << 11;
RT_CONST RT_UINT RT_LIGHT_FLAG_INDIRECT_ONLY  = 1u << 12; // CS2 directlight=0 GI fill portals (skip direct DI, feed SHaRC/RTGI)
// The same word also holds two of the lamp's authored settings. Bit 23 stays 0, so the word is never a NaN.
//   bits [22:16] = skirt / 127: the last part of the range it fades out over (127 = all of it)
//   bits [30:24] = bounce scale * 16: how much stronger its bounced light is
RT_CONST RT_UINT RT_LIGHT_SKIRT_SHIFT         = 16u;
RT_CONST RT_UINT RT_LIGHT_BOUNCE_SHIFT        = 24u;
RT_CONST RT_UINT RT_LIGHT_SHAPE_DEFAULT       = (127u << 16) | (16u << 24);
#ifdef __cplusplus
// A lamp's authored skirt (0..1) and bounce scale, packed for RtLightWindow and RtLightBounceScale.
inline uint32_t RtPackLightShape(float skirt, float bounceScale) noexcept {
    const float s = skirt > 0.0f ? (skirt < 1.0f ? skirt : 1.0f) : 0.0f;
    const float b = bounceScale > 0.0f ? (bounceScale < 127.0f / 16.0f ? bounceScale : 127.0f / 16.0f) : 0.0f;
    return (static_cast<uint32_t>(s * 127.0f + 0.5f) << RT_LIGHT_SKIRT_SHIFT) |
           (static_cast<uint32_t>(b * 16.0f + 0.5f) << RT_LIGHT_BOUNCE_SHIFT);
}
#endif

RT_CONST RT_UINT RT_TONEMAP_AGX_BASE          = 0u;
RT_CONST RT_UINT RT_TONEMAP_AGX_PUNCHY        = 1u;
RT_CONST RT_UINT RT_TONEMAP_ACES              = 2u;
RT_CONST RT_UINT RT_TONEMAP_PBR_NEUTRAL       = 3u;

RT_CONST RT_UINT RT_SKY_FLAG_HDRI_LOADED      = 1u << 0;
RT_CONST RT_UINT RT_SKY_FLAG_PROCEDURAL       = 1u << 1;
RT_CONST RT_UINT RT_SKY_FLAG_SUN_EXTRACTED    = 1u << 2;
RT_CONST RT_UINT RT_SKY_FLAG_PRESERVE_GRADING = 1u << 3;

// ============================================================================
// Core GPU Structs (Strict 32-Bit SM 6.5 Layout)
// ============================================================================

// 28 B static & dynamic ray-tracing vertex (BLAS VertexBuffer stride = 28).
// Uses full FP32 UV0 because CS2 world UVs span +/-10,000 (FP16 causes severe jitter).
struct RayVertex {
    RtFloat3 pos;        //  0..11: world-space position (Source units)
    RtFloat2 uv;         // 12..19: FP32 UV0
    RT_UINT  octNormal;  // 20..23: 16x16 snorm octahedral smooth normal
    RT_UINT  colorBlend; // 24..27: R8G8B8 vertex tint / foliage sway weights, A8 2-way blend weight
};

// 64 B material descriptor (bindless Texture2D indices packed in uint32 pairs).
struct RayMaterial {
    RT_UINT  albedo_normalTex;       //  0: low16 = albedoTexIdx,     high16 = normalTexIdx (0xFFFF = none)
    RT_UINT  roughMetal_emissiveTex; //  4: low16 = roughMetalTexIdx, high16 = emissiveTexIdx (or stained-glass RGB / smoke sheet)
    RT_UINT  albedo2_overrideIdx;    //  8: low16 = albedo2TexIdx,    high16 = overrideIdx (0..255 in MaterialOverrideTable, 0xFFFF = none)
    RT_UINT  flagsAndClass;          // 12: bits[0..23]=RT_MAT_FLAG_*, bits[24..27]=RT_MAT_CLASS_* (0..15)
    RtFloat4 albedoTint;             // 16..31: linear RGB tint (.xyz), alphaCutoff (.w)
    RtFloat3 emissiveHdr;            // 32..43: linear HDR emissive radiance (F_SELF_ILLUM * brightness)
    float    roughnessScale;         // 44..47: scalar roughness multiplier
    float    metallicScale;          // 48..51: scalar metallic multiplier
    float    translucency;           // 52..55: backface transmission (foliage/tarps) or stained-glass transmittance
    RT_UINT  addressModes;           // 56..59: bits[0..3]=addressU (0..4), bits[4..7]=addressV (0..4), bits[8..31]=reserved
    RT_UINT  blendMetaIdx;           // 60..63: index into BlendMaterialMeta[], or RT_INVALID_INDEX
};

// 80 B per-TLAS-instance record indexed by RayQuery::CommittedInstanceID() (16-byte aligned).
struct RayInstanceInfo {
    RT_UINT    vbSrvIdx;     //  0: bindless RayVertex[] SRV index
    RT_UINT    ibSrvIdx;     //  4: uint32[] IB SRV index, or RT_INVALID_INDEX if non-indexed (Tier 2 SO)
    RT_UINT    triMatSrvIdx; //  8: ByteAddressBuffer of packed uint16 matIds (2 per word), or RT_INVALID_INDEX
    RT_UINT    prevVbSrvIdx; // 12: prev-frame RayVertex[] SRV index (Tier 1 skinned MVs), or RT_INVALID_INDEX
    RT_UINT    uniformMatId; // 16: fallback matId / Tier 2 draw-meta base
    RT_UINT    flags;        // 20: RT_INST_FLAG_*
    RT_UINT    vertexOffset; // 24: base vertex offset if sub-allocated
    RT_UINT    entitySlot;   // 28: dynamic actor/prop slot (RT_INVALID_INDEX if static)
    RtFloat3x4 currToPrev;   // 32..79: 3x4 rigid world-space delta transform
};

// 96 B multi-layer blend material metadata (csgo_environment_blend, 2way_blend, 3layer_parallax, #34).
struct BlendMaterialMeta {
    RtUint4  layerClasses;    //  0..15: x=class0, y=class1, z=class2, w=layerCount (1..3)
    RtFloat4 layerPorosity;   // 16..31: xyz=porosity[0..2], w=blendSharpness
    RtFloat4 layerAnisotropy; // 32..47: xyz=anisotropy[0..2], w=reserved
    RtFloat4 layerAvgAlbedo0; // 48..63: rgb=linear avg albedo layer 0, a=base roughness 0
    RtFloat4 layerAvgAlbedo1; // 64..79: rgb=linear avg albedo layer 1, a=base roughness 1
    RtFloat4 layerAvgAlbedo2; // 80..95: rgb=linear avg albedo layer 2, a=base roughness 2
};

// 64 B per-class / per-material live override entry (#21/#34, max 256 = 16 KiB).
struct MaterialOverrideEntry {
    RtFloat4 albedoTintGain;     //  0..15: rgb=tint, a=albedoGain
    RtFloat4 roughMetalPorosity; // 16..31: x=roughnessScale, y=roughnessBias, z=metallicBias, w=porosityOverride (<0=auto)
    RtFloat4 coatAnisoWet;       // 32..47: x=anisotropy, y=coatBoost, z=wetnessMult, w=emissiveScale
    RtFloat4 glassFoliage;       // 48..63: x=glassTransmittance, y=glassRoughness, z=foliageTranslucency, w=asfloat(overrideFlags)
};

// 80 B global runtime weather / PBR surface override constants (#21/#34).
struct MaterialWeatherParams {
    RtFloat4 wetnessPuddle;     //  0..15: x=wetness, y=puddleCoverage, z=puddleScale, w=puddleCavityBias
    RtFloat4 porosityRain;      // 16..31: x=porosityStrength, y=wetRoughnessFloor, z=rainRippleStrength, w=wallStreakStrength
    RtFloat4 shelterFoliage;    // 32..47: x=underRoofDryness, y=windSlantWetness, z=foliageWarmth, w=foliageScatterPower
    RtFloat4 glassViewmodel;    // 48..63: x=glassF0, y=glassWave, z=glassRainDrops, w=vmRainExposure
    RtFloat4 windAndDirty;      // 64..79: xyz=windDir, w=asfloat(dirtyFlags)
    RtFloat4 groundCover;       // 80..95: rgb=colour of lying snow or sand, w=amount (0 = none)
};

// 64 B unified direct light record (map lights + RelightLightEditor + Studio area lights + transient VFX, #26/#51).
struct UnifiedLight {
    RtFloat4 posAndType;        //  0..15: xyz=world pos, w=asfloat((type & 0xFF) | RT_LIGHT_FLAG_*)
    RtFloat4 colorAndRange;     // 16..31: rgb=linear flux/radiance, a=maxRange
    RtFloat4 dirAndConeOrW;     // 32..47: xyz=unit forward dir, w=cos(outerHalfAngle) [spot] or halfWidth [rect] or radius [point/sphere]
    RtFloat4 rightAndInnerOrH;  // 48..63: xyz=unit right tangent [rect/area], w=cos(innerHalfAngle) [spot] or halfHeight [rect]
};

// 80 B weather layer of the procedural sky: cumulus, cirrus wisps, contrails, moon and stars
// (RtSkyClouds.hlsli).
struct RtCloudParams {
    RtFloat4 shape;    //  0..15: x=amount 0..1, y=density, z=cumulus base km, w=storm darkness 0..1
    RtFloat4 wind;     // 16..31: xy=drift km since time 0, z=wisps 0..1, w=contrails 0..1
    RtFloat4 moon;     // 32..47: xyz=unit dir toward the moon (in the sky's frame), w=phase (0.5 = full)
    RtFloat4 night;    // 48..63: x=stars 0..1, y=night weight, z=moon angular radius (0 = hidden), w=1 when the moon lights the scene
    RtFloat4 windDir;  // 64..79: xy=unit wind direction, z=moon brightness, w=sky time (s)
};

// 160 B HDRI / Physical Sky / Tone Mapping shared GPU parameters (#30/#46).
struct HdriLightingParams {
    RtFloat4x4 hdriWorldToLocal;      //   0..63: HDRI yaw/pitch/mirror rotation
    RtFloat4   sunDirAndRadius;       //  64..79: xyz=unit dir toward sun, w=tan(sunAngularHalfAngle)
    RtFloat4   sunColorAndSolidAngle; //  80..95: rgb=linear sun illuminance, a=solidAngleSr
    RtFloat4   skyTintAndExposure;    //  96..111: rgb=sky tint, a=hdriExposureScale
    RtFloat4   horizonAndGround;      // 112..127: rgb=ground bounce albedo/color, a=horizonHeight
    RtFloat4   tonemapParams;         // 128..143: x=asfloat(RT_TONEMAP_*), y=exposureEv, z=bloomMix, w=halationStrength
    RtUint4    skyFlagsAndDims;       // 144..159: x=RT_SKY_FLAG_*, y=backdropW, z=backdropH, w=contentGen
};

// 48 B animated foliage batch deformation parameters (for RtDeformFoliage.hlsl).
struct FoliageAnimBatchParams {
    RtFloat4 sway;       //  0..15: amount, speed, noiseScale, falloff
    RtFloat4 flutter;    // 16..31: amount, speed, noiseScale, falloff
    RtUint4  vertRange;  // 32..47: x=firstVertex, y=vertexCount, z=materialId, w=flags
};

// 560 B per-frame shared constants bound across Sync A & Sync B DX12 passes.
struct RtLightingFrameParams {
    RtFloat4x4 viewProj;              //   0..63
    RtFloat4x4 invViewProj;           //  64..127
    RtFloat4x4 prevViewProj;          // 128..191
    RtFloat4x4 prevInvViewProj;       // 192..255
    RtFloat4x4 vmInvViewProj;         // 256..319: viewmodel [0,0.1] separate-FOV clipToWorld
    RtFloat4x4 prevVmViewProj;        // 320..383: previous-frame viewmodel worldToClip
    RtFloat4   cameraPosAndTime;      // 384..399: xyz=camera world pos, w=gameTime
    RtFloat4   prevCameraPosAndDt;    // 400..415: xyz=prev camera world pos, w=dt
    RtFloat4   cameraForwardAndFov;   // 416..431: xyz=forward, w=tanHalfFovY
    RtFloat4   cameraRightAndAspect;  // 432..447: xyz=right, w=aspect
    RtFloat4   cameraUpAndNear;       // 448..463: xyz=up, w=nearPlane
    RtFloat4   depthParams;           // 464..479: x=minDepth, y=span, z=reversedDepth(1/0), w=vmMaxDepth(0.1)
    RtFloat4   jitterAndShutter;      // 480..495: xy=currJitterPx, zw=prevJitterPx
    RtFloat4   windAndStrength;       // 496..511: xyz=g_vWindDirection, w=g_vWindStrengthFreqMulHighStrength.x
    RtUint4    renderDims;            // 512..527: x=width, y=height, z=frameIndex, w=subFrameIndex
    RtUint4    modeAndFlags;          // 528..543: x=RT_QUALITY_*, y=RT_DEBUG_*, z=RT_DIRTY_*, w=lightCount
    RtUint4    sceneCounts;           // 544..559: x=tlasInstances, y=materialCount, z=smokeCount, w=offlineTotalSpp
};

// ============================================================================
// C++ Static Layout Verification & Dual C++/HLSL Packing Helpers
// ============================================================================

#ifdef __cplusplus

static_assert(sizeof(RayVertex) == 28, "RayVertex ABI must be 28 bytes");
static_assert(offsetof(RayVertex, pos) == 0, "RayVertex::pos offset");
static_assert(offsetof(RayVertex, uv) == 12, "RayVertex::uv offset");
static_assert(offsetof(RayVertex, octNormal) == 20, "RayVertex::octNormal offset");
static_assert(offsetof(RayVertex, colorBlend) == 24, "RayVertex::colorBlend offset");

static_assert(sizeof(RayMaterial) == 64, "RayMaterial ABI must be 64 bytes");
static_assert(offsetof(RayMaterial, albedoTint) == 16, "RayMaterial::albedoTint offset");
static_assert(offsetof(RayMaterial, emissiveHdr) == 32, "RayMaterial::emissiveHdr offset");
static_assert(offsetof(RayMaterial, blendMetaIdx) == 60, "RayMaterial::blendMetaIdx offset");

static_assert(sizeof(RayInstanceInfo) == 80, "RayInstanceInfo ABI must be 80 bytes");
static_assert(offsetof(RayInstanceInfo, currToPrev) == 32, "RayInstanceInfo::currToPrev offset");

static_assert(sizeof(BlendMaterialMeta) == 96, "BlendMaterialMeta ABI must be 96 bytes");
static_assert(sizeof(MaterialOverrideEntry) == 64, "MaterialOverrideEntry ABI must be 64 bytes");
static_assert(sizeof(MaterialWeatherParams) == 96, "MaterialWeatherParams ABI must be 96 bytes");
static_assert(sizeof(UnifiedLight) == 64, "UnifiedLight ABI must be 64 bytes");
static_assert(sizeof(HdriLightingParams) == 160, "HdriLightingParams ABI must be 160 bytes");
static_assert(sizeof(FoliageAnimBatchParams) == 48, "FoliageAnimBatchParams ABI must be 48 bytes");
static_assert(sizeof(RtLightingFrameParams) == 560, "RtLightingFrameParams ABI must be 560 bytes");

inline uint32_t RtPackU16Pair(uint32_t lo, uint32_t hi) {
    return (lo & 0xFFFFu) | ((hi & 0xFFFFu) << 16u);
}
inline uint32_t RtUnpackLo16(uint32_t packed) { return packed & 0xFFFFu; }
inline uint32_t RtUnpackHi16(uint32_t packed) { return (packed >> 16u) & 0xFFFFu; }

inline uint32_t RtPackMatFlagsAndClass(uint32_t matFlags, uint32_t matClass) {
    return (matFlags & 0x00FFFFFFu) | ((matClass & 0x0Fu) << 24u);
}
inline uint32_t RtPackRgba8(float r, float g, float b, float a) {
    auto q = [](float v) -> uint32_t {
        if (!std::isfinite(v)) return 0u;
        return uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)) & 0xFFu;
    };
    return q(r) | (q(g) << 8u) | (q(b) << 16u) | (q(a) << 24u);
}

// 16x16 snorm octahedral unit-normal encoding (exact match to HLSL RtUnpackOctNormal).
inline uint32_t RtPackOctNormal(float nx, float ny, float nz) {
    float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (!std::isfinite(len) || len < 1e-8f) {
        nx = 0.0f; ny = 0.0f; nz = 1.0f;
    } else {
        nx /= len; ny /= len; nz /= len;
    }
    const float invL1 = 1.0f / (std::fabs(nx) + std::fabs(ny) + std::fabs(nz));
    float ox = nx * invL1;
    float oy = ny * invL1;
    if (nz < 0.0f) {
        const float tx = (1.0f - std::fabs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
        const float ty = (1.0f - std::fabs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
        ox = tx;
        oy = ty;
    }
    const int32_t qx = std::clamp(int32_t(std::lround(ox * 32767.0f)), -32767, 32767);
    const int32_t qy = std::clamp(int32_t(std::lround(oy * 32767.0f)), -32767, 32767);
    return (uint32_t(uint16_t(int16_t(qx)))) | (uint32_t(uint16_t(int16_t(qy))) << 16u);
}

inline RtFloat3 RtUnpackOctNormal(uint32_t packed) {
    const int16_t ix = int16_t(packed & 0xFFFFu);
    const int16_t iy = int16_t((packed >> 16u) & 0xFFFFu);
    float ox = (std::max)(-1.0f, float(ix) * (1.0f / 32767.0f));
    float oy = (std::max)(-1.0f, float(iy) * (1.0f / 32767.0f));
    float oz = 1.0f - std::fabs(ox) - std::fabs(oy);
    if (oz < 0.0f) {
        const float tx = (1.0f - std::fabs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
        const float ty = (1.0f - std::fabs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
        ox = tx;
        oy = ty;
    }
    const float invLen = 1.0f / std::sqrt(ox * ox + oy * oy + oz * oz);
    return {ox * invLen, oy * invLen, oz * invLen};
}

} // namespace Filmmaker::RtLighting

#else // HLSL helpers (SM 6.5, pure 32-bit ops)

uint RtUnpackLo16(uint packed) { return packed & 0xFFFFu; }
uint RtUnpackHi16(uint packed) { return (packed >> 16u) & 0xFFFFu; }
uint RtMatFlags(RayMaterial m) { return m.flagsAndClass & 0x00FFFFFFu; }
uint RtMatClass(RayMaterial m) { return (m.flagsAndClass >> 24u) & 0x0Fu; }
uint RtMatAddrU(RayMaterial m) { return m.addressModes & 0x0Fu; }
uint RtMatAddrV(RayMaterial m) { return (m.addressModes >> 4u) & 0x0Fu; }

// The local player's own legs and torso, which CS2 draws inside their invisible ray-scene body:
// rays leaving them must skip RT_MASK_FP_BODY or every one of them is blocked and they turn black.
bool RtIsOwnBodyPixel(uint matMeta, float3 worldPos, float3 eyePos) {
    if ((matMeta & (RT_GBUF_FLAG_DYNAMIC_ACTOR | RT_GBUF_FLAG_SKINNED)) == 0u) return false;
    if ((matMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u) return false;
    float3 d = worldPos - eyePos;
    return dot(d.xy, d.xy) < 48.0 * 48.0 && d.z < -8.0 && d.z > -80.0;
}

float4 RtUnpackRgba8(uint packed) {
    return float4(
        float(packed & 0xFFu),
        float((packed >> 8u) & 0xFFu),
        float((packed >> 16u) & 0xFFu),
        float((packed >> 24u) & 0xFFu)) * (1.0 / 255.0);
}

uint RtPackOctNormal(float3 n) {
    n = normalize(n);
    float invL1 = 1.0 / (abs(n.x) + abs(n.y) + abs(n.z));
    float2 o = n.xy * invL1;
    if (n.z < 0.0) {
        o = (1.0 - abs(o.yx)) * float2(o.x >= 0.0 ? 1.0 : -1.0, o.y >= 0.0 ? 1.0 : -1.0);
    }
    int2 q = clamp(int2(round(o * 32767.0)), -32767, 32767);
    return (uint(q.x) & 0xFFFFu) | ((uint(q.y) & 0xFFFFu) << 16u);
}

float3 RtUnpackOctNormal(uint packed) {
    int ix = int(packed << 16u) >> 16;
    int iy = int(packed) >> 16;
    float2 o = max(float2(-1.0, -1.0), float2(ix, iy) * (1.0 / 32767.0));
    float3 n = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    return normalize(n);
}

// Unpack 16-bit triangle material ID from ByteAddressBuffer (2 matIds per 32-bit word).
uint RtLoadTriMaterialId(ByteAddressBuffer triMatBuf, uint primIdx) {
    uint word = triMatBuf.Load((primIdx >> 1u) << 2u);
    return (word >> ((primIdx & 1u) * 16u)) & 0xFFFFu;
}

// A lamp keeps its full inverse-square light until its authored skirt, then fades to nothing at its range.
float RtLightWindow(uint typeAndFlags, float dist, float range) {
    float skirt = float((typeAndFlags >> RT_LIGHT_SKIRT_SHIFT) & 127u) * (1.0 / 127.0);
    float left = 1.0 - dist / max(range, 1.0);
    float t = saturate(left / max(skirt, 0.5 / 127.0));
    return t * t * (3.0 - 2.0 * t);
}
float RtLightBounceScale(uint typeAndFlags) {
    return float((typeAndFlags >> RT_LIGHT_BOUNCE_SHIFT) & 127u) * (1.0 / 16.0);
}

#endif

#undef RT_CONST
#undef RT_UINT

#endif // AFX_RT_LIGHTING_ABI_H
