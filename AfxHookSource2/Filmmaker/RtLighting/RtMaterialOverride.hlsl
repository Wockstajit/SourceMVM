// ============================================================================
// RtMaterialOverride.hlsl — SM 6.5 DXR 1.1 Pre-Lighting PBR Material Override
// & Physically Grounded Weather Surface Modifier (`-T cs_6_5 -O3`).
//
// Entry points:
//   - MaterialOverrideCS  (8x8x1): Authoritative MVMCAST8 static MaterialId snap,
//       3-layer BlendMaterialMeta interpolation, lighting-independent 5x5 LDS
//       unlit micro-cavity fallback, porosity-only diffuse darkening (zero metal
//       darkening!), dual-lobe wet clearcoat (F0=0.0204, puddle roughness
//       0.03..0.12, rain ripples + wall runs), strict [0, 0.1] viewmodel
//       isolation, architectural glass overrides, and backlit foliage SSS.
//   - VmExposureProbeCS   (1x1x1): 1-ray DXR sky-exposure probe at the camera
//       viewmodel anchor (RT_TRACE_RAIN_ROOF 0x67) with ~0.35s temporal smoothing.
// ============================================================================

#include "RtLightingAbi.h"

static const uint RT_MAT_OVR_FLAG_ACTIVE            = 1u << 0;
static const uint RT_MAT_OVR_FLAG_DISABLE_WETNESS   = 1u << 1;
static const uint RT_MAT_OVR_FLAG_FORCE_GLASS       = 1u << 2;
static const uint RT_MAT_OVR_FLAG_FORCE_FOLIAGE     = 1u << 3;
static const uint RT_MAT_OVR_FLAG_CUSTOM_ANISOTROPY = 1u << 4;
static const uint RT_MAT_OVR_FLAG_CUSTOM_GLASS      = 1u << 5;
static const uint RT_MAT_OVR_FLAG_CUSTOM_FOLIAGE    = 1u << 6;

static const uint RT_MAT_AUX_HAS_TLAS          = 1u << 0;
static const uint RT_MAT_AUX_HAS_WEATHER_COVER = 1u << 1;
static const uint RT_MAT_AUX_HAS_SHELTER_MAP   = 1u << 2;
static const uint RT_MAT_AUX_HAS_RAIN_MAPS     = 1u << 3;
static const uint RT_MAT_AUX_HAS_DROPLETS      = 1u << 4;
static const uint RT_MAT_AUX_HAS_WIND_FLUID    = 1u << 5;
static const uint RT_MAT_AUX_HAS_VM_PROBE_BUF  = 1u << 6;
static const uint RT_MAT_AUX_DXR_SKY_RAY       = 1u << 7;
static const uint RT_MAT_AUX_IS_RAINING           = 1u << 8;
static const uint RT_MAT_AUX_HAS_MAT_SLOT_LUT     = 1u << 9;
static const uint RT_MAT_AUX_HAS_ACTIVE_OVERRIDES = 1u << 10;

static const float RT_WATER_F0       = 0.0204;
static const float RT_RAIN_CELLS     = 16.0;
static const float RT_RAIN_MAP_SIZE  = 512.0;
static const uint  RT_MAX_FOOT_STEPS = 32u;

// ----------------------------------------------------------------------------
// Constant Buffers
// ----------------------------------------------------------------------------
ConstantBuffer<RtLightingFrameParams> g_frame   : register(b0);
ConstantBuffer<MaterialWeatherParams> g_weather : register(b1);

cbuffer MaterialOverrideAuxCB : register(b2) {
    row_major float4x4 g_shelterMatrix;
    float4 g_shelterInfo;       // x=ready, y=resolution, z=worldLift, w=worldUnitsPerTexel
    float4 g_coverLow;          // xyz=min corner, w=ready
    float4 g_coverScale;        // xyz=voxels per world unit, w=gustAmount
    float4 g_coverSize;         // xyz=voxel counts, w=rainIntensity
    float4 g_windFluidWindow;   // xy=min corner, zw=1/size
    uint4  g_auxFlagsAndCounts; // x=RT_MAT_AUX_*, y=footStepCount, z=matLutCount, w=reserved
    float4 g_footSteps[RT_MAX_FOOT_STEPS];
    float4 g_footImpact[RT_MAX_FOOT_STEPS / 4u];
};

// ----------------------------------------------------------------------------
// SRVs & UAVs
// ----------------------------------------------------------------------------
RaytracingAccelerationStructure g_tlas : register(t0, space0);

Texture2D<float4> g_inDiffuseAO    : register(t1, space0);
Texture2D<float4> g_inNormalRough  : register(t2, space0);
Texture2D<float4> g_inSpecF0Metal  : register(t3, space0);
Texture2D<uint>   g_inMatMetaNg    : register(t4, space0);
Texture2D<float>  g_inDepth        : register(t5, space0);

StructuredBuffer<RayInstanceInfo>       g_instances         : register(t6,  space0);
StructuredBuffer<RayMaterial>           g_materials         : register(t7,  space0);
StructuredBuffer<BlendMaterialMeta>     g_blendMetas        : register(t8,  space0);
StructuredBuffer<MaterialOverrideEntry> g_overrides         : register(t9,  space0);
Texture3D<float4>                       g_weatherCover      : register(t10, space0);
Texture2D<float>                        g_shelterMap        : register(t11, space0);
Texture2D<float4>                       g_rainGround        : register(t12, space0);
Texture2D<float4>                       g_rainRuns          : register(t13, space0);
Texture2D<float4>                       g_gameDroplets      : register(t14, space0);
Texture2D<float4>                       g_windFluid         : register(t15, space0);
StructuredBuffer<float4>                g_vmExposureIn      : register(t16, space0);
StructuredBuffer<uint>                  g_matIdToOverride   : register(t17, space0);

// Bindless VPK material textures & geometry buffers (canonical 4-space ABI matching RtRayScene)
Texture2D<float4>           g_bindlessTex[]    : register(t0, space1);
StructuredBuffer<RayVertex> g_bindlessVb[]     : register(t0, space2);
StructuredBuffer<uint>      g_bindlessIb[]     : register(t0, space3);
ByteAddressBuffer           g_bindlessTriMat[] : register(t0, space4);

RWTexture2D<float4> g_outDiffuseAO        : register(u0, space0);
RWTexture2D<float4> g_outNormalRough      : register(u1, space0);
RWTexture2D<float4> g_outSpecF0Metal      : register(u2, space0);
RWTexture2D<float4> g_outCoatNormalWeight : register(u3, space0);
RWTexture2D<float4> g_outCoatRoughF0Aniso : register(u4, space0);
RWTexture2D<float4> g_outSssTrans         : register(u5, space0);
RWTexture2D<uint>   g_outResolvedMat      : register(u6, space0);
RWStructuredBuffer<float4> g_vmExposureOut : register(u7, space0);

SamplerState           g_linearWrap  : register(s0);
SamplerState           g_linearClamp : register(s1);
SamplerComparisonState g_shelterCmp  : register(s2);

// ----------------------------------------------------------------------------
// Pure Math & Noise Helpers
// ----------------------------------------------------------------------------
float Luma(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 SafeNormalize(float3 v, float3 fallback) {
    float n2 = dot(v, v);
    if (n2 < 1e-12 || !all(isfinite(v))) return fallback;
    return v * rsqrt(n2);
}

float Hash31(float3 p) {
    p = frac(p * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return frac((p.x + p.y) * p.z);
}

float Noise3(float3 p) {
    float3 a = floor(p);
    float3 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float n000 = Hash31(a + float3(0, 0, 0));
    float n100 = Hash31(a + float3(1, 0, 0));
    float n010 = Hash31(a + float3(0, 1, 0));
    float n110 = Hash31(a + float3(1, 1, 0));
    float n001 = Hash31(a + float3(0, 0, 1));
    float n101 = Hash31(a + float3(1, 0, 1));
    float n011 = Hash31(a + float3(0, 1, 1));
    float n111 = Hash31(a + float3(1, 1, 1));
    float nx00 = lerp(n000, n100, f.x);
    float nx10 = lerp(n010, n110, f.x);
    float nx01 = lerp(n001, n101, f.x);
    float nx11 = lerp(n011, n111, f.x);
    return lerp(lerp(nx00, nx10, f.y), lerp(nx01, nx11, f.y), f.z);
}

float Fbm3(float3 p) {
    return Noise3(p) * 0.57
         + Noise3(p * 2.03 + 17.0) * 0.29
         + Noise3(p * 4.11 - 9.0) * 0.14;
}

float CoatingDetailFade(float footprint, float frequency) {
    return 1.0 - smoothstep(0.25, 1.0, footprint * frequency);
}

float LevelGround(float normalZ) {
    // Allow flat streets & natural CS2 cobblestone ramps (<= ~13 deg, z >= 0.975) to puddle,
    // while strictly rejecting pitched terracotta roofs (>= ~21 deg, z <= 0.935) and walls!
    return smoothstep(0.935, 0.975, normalZ);
}

// Unpack snorm8x2 octahedral geometric normal N_g from o4[31:16] (#44).
float3 UnpackOctNormal8x2(uint gbufO4) {
    int ix = (int(gbufO4 << 8u)) >> 24;
    int iy = (int(gbufO4)) >> 24;
    float2 o = max(float2(-1.0, -1.0), float2(ix, iy) * (1.0 / 127.0));
    float3 n = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    return SafeNormalize(n, float3(0.0, 0.0, 1.0));
}

float ClassBasePorosity(uint matClass) {
    switch (matClass & 0x0Fu) {
        case RT_MAT_CLASS_CONCRETE:     return 0.80;
        case RT_MAT_CLASS_STONE_COBBLE: return 0.75;
        case RT_MAT_CLASS_ASPHALT:      return 0.85;
        case RT_MAT_CLASS_WOOD:         return 0.70;
        case RT_MAT_CLASS_DIRT_SAND:    return 0.90;
        case RT_MAT_CLASS_GRASS_MUD:    return 0.88;
        case RT_MAT_CLASS_METAL:        return 0.00;
        case RT_MAT_CLASS_WEAPON_METAL: return 0.00;
        case RT_MAT_CLASS_GLASS:        return 0.00;
        case RT_MAT_CLASS_WATER:        return 0.00;
        case RT_MAT_CLASS_FOLIAGE_LEAF: return 0.20;
        case RT_MAT_CLASS_CLOTH_FABRIC: return 0.95;
        case RT_MAT_CLASS_SKIN:         return 0.00;
        case RT_MAT_CLASS_PLASTIC_TILE: return 0.12;
        case RT_MAT_CLASS_EMISSIVE:     return 0.00;
        default:                        return 0.50;
    }
}

float ClassBaseAnisotropy(uint matClass) {
    switch (matClass & 0x0Fu) {
        case RT_MAT_CLASS_WOOD:         return 0.45;
        case RT_MAT_CLASS_WEAPON_METAL: return 0.28;
        case RT_MAT_CLASS_METAL:        return 0.18;
        default:                        return 0.00;
    }
}

float ClassCoatScale(uint matClass) {
    switch (matClass & 0x0Fu) {
        case RT_MAT_CLASS_CLOTH_FABRIC: return 0.14;
        case RT_MAT_CLASS_DIRT_SAND:    return 0.24;
        case RT_MAT_CLASS_GRASS_MUD:    return 0.20;
        case RT_MAT_CLASS_FOLIAGE_LEAF: return 0.60;
        case RT_MAT_CLASS_SKIN:         return 0.45;
        case RT_MAT_CLASS_EMISSIVE:     return 0.25;
        default:                        return 1.00;
    }
}

float ClassSoilFactor(uint matClass) {
    uint c = matClass & 0x0Fu;
    return (c == RT_MAT_CLASS_DIRT_SAND || c == RT_MAT_CLASS_GRASS_MUD) ? 1.0 : 0.0;
}

bool IsSkyDepth(float rawDepth, bool isViewmodel) {
    if (isViewmodel) {
        // CS2 hardware viewmodel viewport is [0, vmMaxDepth] (e.g. [0, 0.1]); never apply world depthParams.xy!
        return (g_frame.depthParams.z > 0.5) ? (rawDepth < 1e-7) : (rawDepth > 0.999999);
    }
    float span = max(g_frame.depthParams.y, 1e-12);
    float normD = (rawDepth - g_frame.depthParams.x) / span;
    if (g_frame.depthParams.z > 0.5) {
        return rawDepth < 1e-7 || normD < 1e-7;
    }
    return rawDepth > 0.999999 || normD > 0.999999;
}

// Reconstruct world position strictly respecting CS2 world vs [0, 0.1] viewmodel projection.
float3 ReconstructWorldPos(int2 px, float rawDepth, bool isViewmodel) {
    float2 dims = max(float2(g_frame.renderDims.xy), float2(1.0, 1.0));
    float2 ndc = (float2(px) + 0.5) / dims * float2(2.0, -2.0) + float2(-1.0, 1.0);
    if (isViewmodel) {
        // Viewmodel [0, 0.1] separate-FOV projection anchored at cameraPos (EnvironmentShaders.h:505).
        float vmMax = max(g_frame.depthParams.w, 1e-4);
        float4 h = mul(g_frame.vmInvViewProj, float4(ndc, saturate(rawDepth / vmMax), 1.0));
        float4 eye = mul(g_frame.vmInvViewProj, float4(0.0, 0.0, 1.0, 0.0));
        if (abs(h.w) > 1e-8 && abs(eye.w) > 1e-8) {
            return g_frame.cameraPosAndTime.xyz + (h.xyz / h.w) - (eye.xyz / eye.w);
        }
        return g_frame.cameraPosAndTime.xyz + g_frame.cameraForwardAndFov.xyz * 16.0;
    }
    float span = max(g_frame.depthParams.y, 1e-12);
    float normD = saturate((rawDepth - g_frame.depthParams.x) / span);
    float4 h = mul(g_frame.invViewProj, float4(ndc, normD, 1.0));
    if (abs(h.w) > 1e-8) {
        return h.xyz / h.w;
    }
    return g_frame.cameraPosAndTime.xyz;
}

// Safe analysis BaseColor recovery for LDS cavity / blend sharpening:
// NEVER adds (specF0 - 0.04) on dielectrics so CS2 cloth sheen / colored F0 cannot wash dark navy fabric into pale grey!
float3 SafeAnalysisBaseColor(float3 diffuseColor, float3 specF0, float metallic) {
    float m = saturate(metallic);
    float3 fromDiff = saturate(diffuseColor / max(1.0 - m, 0.08));
    return lerp(fromDiff, saturate(specF0), smoothstep(0.35, 0.75, m));
}

// ----------------------------------------------------------------------------
// MVMCAST8 Bindless Vertex & Material Helpers
// ----------------------------------------------------------------------------
RayVertex LoadRayVertex(uint vbSrvIdx, uint vIdx) {
    return g_bindlessVb[NonUniformResourceIndex(vbSrvIdx)][vIdx];
}

uint3 LoadTriIndices(RayInstanceInfo inst, uint primIdx) {
    if ((inst.flags & RT_INST_FLAG_INDEXED) != 0u && inst.ibSrvIdx != RT_INVALID_INDEX) {
        uint baseIdx = primIdx * 3u;
        return uint3(
            g_bindlessIb[NonUniformResourceIndex(inst.ibSrvIdx)][baseIdx + 0u],
            g_bindlessIb[NonUniformResourceIndex(inst.ibSrvIdx)][baseIdx + 1u],
            g_bindlessIb[NonUniformResourceIndex(inst.ibSrvIdx)][baseIdx + 2u]
        ) + inst.vertexOffset;
    }
    uint b = inst.vertexOffset + primIdx * 3u;
    return uint3(b, b + 1u, b + 2u);
}

float ApplyTexAddress(float c, uint mode) {
    if (mode == 2u) return saturate(c);
    if (mode == 1u) {
        float f = frac(c * 0.5) * 2.0;
        return f > 1.0 ? (2.0 - f) : f;
    }
    if (mode == 4u) return saturate(abs(c));
    return frac(c);
}

float4 SampleBindlessTex2D(uint texIdx, float2 uv, uint addrU, uint addrV) {
    if (addrU == 0u && addrV == 0u) {
        return g_bindlessTex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearWrap, uv, 0.0);
    }
    float2 addrUv = float2(ApplyTexAddress(uv.x, addrU), ApplyTexAddress(uv.y, addrV));
    return g_bindlessTex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearClamp, addrUv, 0.0);
}

float SampleBindlessCutoutAlpha(RayMaterial mat, float2 uv) {
    uint albedoTex = RtUnpackLo16(mat.albedo_normalTex);
    if (albedoTex == RT_INVALID_TEX16) return 1.0;
    return SampleBindlessTex2D(albedoTex, uv, RtMatAddrU(mat), RtMatAddrV(mat)).a;
}

// Interpolate 3-layer BlendMaterialMeta using barycentric vertex weights sharpened by unlit G-Buffer proximity.
void EvalBlendMaterial(BlendMaterialMeta meta, float3 vWeights, float3 unlitAlbedo, float rawRoughness,
                       out uint outClass, out float outPorosity, out float outAnisotropy,
                       out float outSoilFactor, out float outCoatScale) {
    uint layerCount = clamp(meta.layerClasses.w, 1u, 3u);
    uint classes[3] = { meta.layerClasses.x & 0x0Fu, meta.layerClasses.y & 0x0Fu, meta.layerClasses.z & 0x0Fu };
    float poros[3] = { meta.layerPorosity.x, meta.layerPorosity.y, meta.layerPorosity.z };
    float anisos[3] = { meta.layerAnisotropy.x, meta.layerAnisotropy.y, meta.layerAnisotropy.z };
    float4 avg[3] = { meta.layerAvgAlbedo0, meta.layerAvgAlbedo1, meta.layerAvgAlbedo2 };
    float sharpness = clamp(meta.layerPorosity.w, 0.0, 16.0);

    float w[3] = {
        max(0.0, vWeights.x),
        layerCount > 1u ? max(0.0, vWeights.y) : 0.0,
        layerCount > 2u ? max(0.0, vWeights.z) : 0.0
    };
    float wSum = w[0] + w[1] + w[2];
    if (wSum <= 1e-5) {
        w[0] = 1.0; w[1] = 0.0; w[2] = 0.0;
    } else {
        float inv = 1.0 / wSum;
        w[0] *= inv; w[1] *= inv; w[2] *= inv;
    }

    if (layerCount > 1u && sharpness > 0.01) {
        float refined[3] = { 0.0, 0.0, 0.0 };
        float rSum = 0.0;
        [unroll] for (uint i = 0u; i < 3u; ++i) {
            if (i >= layerCount || w[i] <= 1e-4) continue;
            float3 dCol = unlitAlbedo - avg[i].rgb;
            float dRough = rawRoughness - avg[i].a;
            float dist2 = dot(dCol, dCol) + 0.35 * dRough * dRough;
            refined[i] = w[i] * exp(-dist2 * sharpness);
            rSum += refined[i];
        }
        if (rSum > 1e-6) {
            float invR = 1.0 / rSum;
            w[0] = refined[0] * invR;
            w[1] = refined[1] * invR;
            w[2] = refined[2] * invR;
        }
    }

    uint best = 0u;
    if (layerCount > 1u && w[1] > w[best]) best = 1u;
    if (layerCount > 2u && w[2] > w[best]) best = 2u;

    outClass = classes[best];
    outPorosity = saturate(poros[0] * w[0] + poros[1] * w[1] + poros[2] * w[2]);
    outAnisotropy = clamp(anisos[0] * w[0] + anisos[1] * w[1] + anisos[2] * w[2], -0.9, 0.9);
    float rawSoil = saturate(ClassSoilFactor(classes[0]) * w[0]
                           + ClassSoilFactor(classes[1]) * w[1]
                           + ClassSoilFactor(classes[2]) * w[2]);
    float blendCoat = saturate(ClassCoatScale(classes[0]) * w[0]
                             + ClassCoatScale(classes[1]) * w[1]
                             + ClassCoatScale(classes[2]) * w[2]);
    // Smoothly engage permeable soil/grass breakup once soil genuinely dominates (>25% -> 78%)
    // so wet cobblestones with trace dust keep crisp sheen while cobble->dirt borders stay seamless!
    outSoilFactor = smoothstep(0.25, 0.78, rawSoil);
    outCoatScale  = lerp(ClassCoatScale(classes[best]), blendCoat, outSoilFactor);
}

// ----------------------------------------------------------------------------
// WeatherCover + ShelterMap + Rain Maps + Footstep Ripples
// ----------------------------------------------------------------------------
void SampleWeatherCover2Slab(float3 world, out float4 slab0, out float4 slab1) {
    slab0 = float4(1.0, 0.0, 0.0, 0.0);
    slab1 = float4(1.0, 1.0, 1.0, 1.0);
    if ((g_auxFlagsAndCounts.x & RT_MAT_AUX_HAS_WEATHER_COVER) == 0u || g_coverLow.w < 0.5) return;

    float3 g = (world - g_coverLow.xyz) * g_coverScale.xyz - 0.5;
    float3 top = g_coverSize.xyz - 1.0;
    if (any(g.xy < -1.0) || any(g.xy > top.xy + 1.0) || g.z < -1.0) return;

    float3 uvw = (world - g_coverLow.xyz) * g_coverScale.xyz / max(g_coverSize.xyz, 1.0);
    float hx = 0.5 / max(g_coverSize.x, 1.0);
    float uc = clamp(uvw.x, hx, 1.0 - hx);
    float2 yz = saturate(uvw.yz);

    float4 s0 = g_weatherCover.SampleLevel(g_linearClamp, float3(uc * 0.5, yz), 0.0);
    float4 s1 = g_weatherCover.SampleLevel(g_linearClamp, float3(0.5 + uc * 0.5, yz), 0.0);
    // Decode 8th-root stored exposure & traffic (EnvironmentWeatherCoverMath.h:616)
    s0.xy *= s0.xy; s0.xy *= s0.xy; s0.xy *= s0.xy;
    bool above = g.z > top.z + 1.0;
    slab0 = above ? float4(1.0, 0.0, 0.0, 0.0) : s0;
    slab1 = above ? float4(1.0, 1.0, 1.0, 1.0) : s1;
}

float SampleShelterOpen(float3 world) {
    if ((g_auxFlagsAndCounts.x & RT_MAT_AUX_HAS_SHELTER_MAP) == 0u || g_shelterInfo.x < 0.5) return 1.0;
    float4 clip = mul(g_shelterMatrix, float4(world + float3(0.0, 0.0, g_shelterInfo.z), 1.0));
    if (abs(clip.w) <= 1e-6) return 1.0;
    float3 ndc = clip.xyz / clip.w;
    float2 uv = ndc.xy * float2(0.5, -0.5) + 0.5;
    if (any(uv < 0.0) || any(uv > 1.0) || ndc.z < 0.0) return 1.0;
    return g_shelterMap.SampleCmpLevelZero(g_shelterCmp, uv, ndc.z - 1e-6);
}

// Traces one sky-exposure ray against RT_TRACE_RAIN_ROOF (0x67) including glass skylights & dappled cutout foliage.
float TraceSingleRainRay(float3 rayOrigin, float3 dir) {
    RayDesc ray;
    ray.Origin = rayOrigin;
    ray.Direction = dir;
    ray.TMin = 0.25;
    ray.TMax = 8192.0;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_tlas, RAY_FLAG_NONE, RT_TRACE_RAIN_ROOF, ray);
    float transmit = 1.0;
    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            uint instId = q.CandidateInstanceID();
            if (instId < g_frame.sceneCounts.x) {
                RayInstanceInfo inst = g_instances[instId];
                uint matId = inst.uniformMatId;
                if (inst.triMatSrvIdx != RT_INVALID_INDEX) {
                    matId = RtLoadTriMaterialId(g_bindlessTriMat[NonUniformResourceIndex(inst.triMatSrvIdx)],
                                                q.CandidatePrimitiveIndex());
                }
                if (matId < g_frame.sceneCounts.y) {
                    RayMaterial mat = g_materials[matId];
                    uint mFlags = RtMatFlags(mat);
                    if ((mFlags & (RT_MAT_FLAG_GLASS_CLEAR | RT_MAT_FLAG_GLASS_STAINED)) != 0u) {
                        q.CommitNonOpaqueTriangleHit();
                    } else if ((mFlags & RT_MAT_FLAG_ALPHA_TEST) != 0u) {
                        float a = 1.0;
                        if (inst.vbSrvIdx != RT_INVALID_INDEX) {
                            uint3 idx = LoadTriIndices(inst, q.CandidatePrimitiveIndex());
                            float2 b = q.CandidateTriangleBarycentrics();
                            float2 uv0 = LoadRayVertex(inst.vbSrvIdx, idx.x).uv;
                            float2 uv1 = LoadRayVertex(inst.vbSrvIdx, idx.y).uv;
                            float2 uv2 = LoadRayVertex(inst.vbSrvIdx, idx.z).uv;
                            float2 uv = uv0 * (1.0 - b.x - b.y) + uv1 * b.x + uv2 * b.y;
                            a = SampleBindlessCutoutAlpha(mat, uv);
                        }
                        if (a >= mat.albedoTint.w) {
                            if ((mFlags & RT_MAT_FLAG_FOLIAGE_ANIM) != 0u || RtMatClass(mat) == RT_MAT_CLASS_FOLIAGE_LEAF) {
                                transmit *= 0.45;
                                if (transmit < 0.15) q.CommitNonOpaqueTriangleHit();
                            } else {
                                q.CommitNonOpaqueTriangleHit();
                            }
                        }
                    } else {
                        q.CommitNonOpaqueTriangleHit();
                    }
                }
            }
        }
    }
    return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.0 : transmit;
}

// Traces a quality-tiered wind-slanted rain cone (~20 deg spread, world-FBM rotated) from baseOrigin so roof eaves
// feather naturally with zero wall-piercing leak indoors (#321 #5):
//   - RT_QUALITY_PERF (0):     1 ray  (fast wind-slanted roof occlusion)
//   - RT_QUALITY_BALANCED (1): 3 rays (center + 2 opposite 20-deg swirled cone rays + penumbra splash)
//   - RT_QUALITY_HIGH/OFFLINE: 5 rays (center + 4-quadrant 20-deg swirled cone rays + penumbra splash)
float TraceDxrRainExposure(float3 origin, float3 normal, float3 windDir, float windSlantWeight, float viewDist) {
    if ((g_auxFlagsAndCounts.x & RT_MAT_AUX_HAS_TLAS) == 0u) {
        return 1.0;
    }
    float3 baseDir = SafeNormalize(float3(-windDir.x * windSlantWeight * 0.42,
                                          -windDir.y * windSlantWeight * 0.42, 1.0),
                                   float3(0.0, 0.0, 1.0));
    float3 baseOrigin = origin + normal * max(0.75, viewDist * 0.0012) + float3(0.0, 0.0, 0.5);

    uint quality = g_frame.modeAndFlags.x;
    if (quality == RT_QUALITY_PERF) {
        return TraceSingleRainRay(baseOrigin, baseDir);
    }

    float3 refAxis = abs(baseDir.x) < 0.9 ? float3(1.0, 0.0, 0.0) : float3(0.0, 1.0, 0.0);
    float3 tX = SafeNormalize(cross(baseDir, refAxis), float3(1.0, 0.0, 0.0));
    float3 tY = cross(baseDir, tX);

    // Smooth world-space swirl rotation inside 20-deg cone (tan(20 deg) = 0.364)
    float rot = Fbm3(origin * 0.022) * 6.2831853;
    float sum;
    if (quality == RT_QUALITY_BALANCED) {
        sum = TraceSingleRainRay(baseOrigin, baseDir) * 0.36;
        float c = cos(rot);
        float s = sin(rot);
        float3 coneOff = (tX * c + tY * s) * 0.364;
        sum += TraceSingleRainRay(baseOrigin, SafeNormalize(baseDir + coneOff, baseDir)) * 0.32;
        sum += TraceSingleRainRay(baseOrigin, SafeNormalize(baseDir - coneOff, baseDir)) * 0.32;
    } else {
        sum = TraceSingleRainRay(baseOrigin, baseDir) * 0.24;
        [unroll] for (uint k = 0u; k < 4u; ++k) {
            float ang = rot + float(k) * 1.5707963;
            float c = cos(ang);
            float s = sin(ang);
            float3 coneDir = SafeNormalize(baseDir + (tX * c + tY * s) * 0.364, baseDir);
            sum += TraceSingleRainRay(baseOrigin, coneDir) * 0.19;
        }
    }

    // Organic wind-splash & cobblestone capillary feathering ONLY along the eave penumbra (strictly 0 indoors!)
    float splashNoise = (Fbm3(origin * 0.055 + 13.7) - 0.5) * 0.42;
    float edgeMask = smoothstep(0.0, 0.18, sum) * (1.0 - smoothstep(0.82, 1.0, sum));
    return saturate(sum + splashNoise * edgeMask);
}

float3 SampleProceduralRainRipple(float2 worldXY, float footprint) {
    float fade = CoatingDetailFade(footprint, 0.14);
    if (fade <= 1e-3) return float3(0.0, 0.0, 0.0);
    float t = g_frame.cameraPosAndTime.w;
    float2 slope = float2(0.0, 0.0);
    float peak = 0.0;
    [unroll] for (uint layer = 0u; layer < 2u; ++layer) {
        float scale = (layer == 0u) ? 0.085 : 0.145;
        float2 p = worldXY * scale + float2(float(layer) * 19.7, float(layer) * -11.3);
        float2 cell = floor(p);
        float2 f = frac(p);
        float h0 = Hash31(float3(cell, float(layer) * 7.1 + 1.3));
        float h1 = Hash31(float3(cell, float(layer) * 13.7 + 4.9));
        float h2 = Hash31(float3(cell, float(layer) * 23.3 + 9.2));
        float phase = frac(t * (0.95 + 0.45 * h2) + h0);
        float2 center = float2(0.2 + 0.6 * h0, 0.2 + 0.6 * h1);
        float2 d = f - center;
        float dist = length(d);
        float radius = phase * 0.48;
        float ring = dist - radius;
        float env = (1.0 - phase) * (1.0 - phase) * exp(-ring * ring * 95.0) * smoothstep(0.0, 0.06, phase);
        float wave = sin(ring * 36.0) * env;
        slope += (d / max(dist, 0.02)) * wave * (layer == 0u ? 0.32 : 0.22);
        peak = max(peak, env);
    }
    return float3(slope * fade, peak * fade);
}

float3 SampleRainRipple(float2 worldXY, float footprint) {
    if ((g_auxFlagsAndCounts.x & RT_MAT_AUX_HAS_RAIN_MAPS) == 0u) {
        return SampleProceduralRainRipple(worldXY, footprint);
    }
    float2 uv = worldXY * 0.065;
    float lod = max(0.0, log2(max(footprint * 0.065 * RT_RAIN_MAP_SIZE / RT_RAIN_CELLS, 1.0)));
    float3 a = g_rainGround.SampleLevel(g_linearWrap, uv / RT_RAIN_CELLS, lod).xyz;
    float2 turned = float2(uv.x * 0.8 - uv.y * 0.6, uv.x * 0.6 + uv.y * 0.8) * 0.73 + 5.3;
    float3 b = g_rainGround.SampleLevel(g_linearWrap, turned / RT_RAIN_CELLS, lod).xyz;
    b.xy = float2(b.x * 0.8 + b.y * 0.6, -b.x * 0.6 + b.y * 0.8);
    return float3(a.xy + b.xy * 0.6, max(a.z, b.z));
}

float4 SampleRainWallRuns(float3 worldPos, float3 normal, float wet, float distCam, float footprint) {
    float distFade = 1.0 - smoothstep(1200.0, 1900.0, distCam);
    float wetGate = smoothstep(0.05, 0.25, wet) * distFade;
    if (wetGate <= 1e-4) return float4(0.0, 0.0, 0.0, 0.0);

    float horiz = abs(normal.x) > abs(normal.y) ? worldPos.y : worldPos.x;
    if ((g_auxFlagsAndCounts.x & RT_MAT_AUX_HAS_RAIN_MAPS) == 0u) {
        // Procedural vertical rain streaks & glistening wet runs down concrete/stone walls
        float detailFade = CoatingDetailFade(footprint, 0.10);
        float t = g_frame.cameraPosAndTime.w;
        float streakField = Fbm3(float3(horiz * 0.14, worldPos.z * 0.012, 3.7));
        float fineCol = Noise3(float3(horiz * 0.42, worldPos.z * 0.025 + t * 0.15, 9.1));
        float wetTrail = smoothstep(0.42, 0.76, streakField) * lerp(0.55, 1.0, fineCol);
        float trickle = smoothstep(0.58, 0.86, Noise3(float3(horiz * 0.36, worldPos.z * 0.08 + t * 1.15, 17.3))) * wetTrail;
        float slopeX = (Noise3(float3(horiz * 0.42 + 0.25, worldPos.z * 0.025, 9.1)) - fineCol) * 1.6 * detailFade;
        float slopeZ = -trickle * 0.45 * detailFade;
        return float4(slopeX, slopeZ, saturate(trickle * detailFade), saturate(wetTrail)) * wetGate;
    }

    float2 at = float2(horiz, worldPos.z) / float2(128.0, 256.0);
    float lod = max(0.0, log2(max(footprint * 3.0, 1.0)));
    float4 runs = g_rainRuns.SampleLevel(g_linearWrap, at, lod)
                + g_rainRuns.SampleLevel(g_linearWrap, at * float2(1.7, 1.4) + float2(0.31, 0.57), lod + 0.6) * 0.6;
    return float4(runs.xy, saturate(runs.zw)) * wetGate;
}

float2 SampleFootstepRipples(float3 worldPos) {
    uint count = min(g_auxFlagsAndCounts.y, RT_MAX_FOOT_STEPS);
    if (count == 0u) return float2(0.0, 0.0);
    float tNow = g_frame.cameraPosAndTime.w;
    float2 push = float2(0.0, 0.0);
    [loop] for (uint s = 0u; s < count; ++s) {
        float age = tNow - g_footSteps[s].w;
        if (age < 0.0 || age > 1.6 || abs(worldPos.z - g_footSteps[s].z) > 24.0) continue;
        float2 d = worldPos.xy - g_footSteps[s].xy;
        float r = length(d);
        if (r > 64.0) continue;
        float ring = r - (3.0 + age * 30.0) + sin(d.x * 0.31 + float(s) * 1.7) * sin(d.y * 0.27 + float(s));
        float impact = g_footImpact[s >> 2u][s & 3u];
        float env = pow(1.0 - age / 1.6, 3.0) * 0.30 * (impact > 0.0 ? (0.45 + 0.55 * impact) : 1.0);
        push += (d / max(r, 0.05)) * sin(ring * 0.5) * exp(-ring * ring * 0.012) * env;
    }
    return push;
}

// ----------------------------------------------------------------------------
// 5x5 LDS Tile for Lighting-Independent Unlit Micro-Cavity (8x8 + 2px halo = 12x12)
// ----------------------------------------------------------------------------
groupshared float4 s_tileAlbedoRough[12][12]; // rgb = unlit BaseColor, a = rawRoughness
groupshared float4 s_tileNormalDelta[12][12]; // xyz = (N_s - N_g*(N_s.N_g)), w = rawDepth
groupshared float4 s_tilePosValid[12][12];    // xyz = worldPos, w = valid(1)/sky(0) + viewmodel*2
groupshared uint   s_tileMeta[12][12];        // raw o4 packed class + flags + N_g

float ComputeLdsUnlitCavity(uint2 gtid, float3 centerPos, float3 centerNg, float3 centerNs,
                            float centerLuma, float centerRough, uint centerMeta, float footprint) {
    uint cx = gtid.x + 2u;
    uint cy = gtid.y + 2u;
    bool centerVm = (centerMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;
    uint centerClass = centerMeta & RT_GBUF_CLASS_MASK;

    // Build orthonormal tangent basis on geometric plane N_g
    float3 refUp = abs(centerNg.z) < 0.9 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 tX = SafeNormalize(cross(refUp, centerNg), float3(1.0, 0.0, 0.0));
    float3 tY = cross(centerNg, tX);

    float lumaSum = 0.0;
    float roughSum = 0.0;
    float wSum = 0.0;

    // 5x5 bilateral unlit neighborhood mean (strictly rejects depth discontinuities, VM/world & class jumps)
    float planeLimit = max(0.75, footprint * 2.5);
    [unroll] for (int dy = -2; dy <= 2; ++dy) {
        [unroll] for (int dx = -2; dx <= 2; ++dx) {
            uint sx = uint(int(cx) + dx);
            uint sy = uint(int(cy) + dy);
            float4 pv = s_tilePosValid[sy][sx];
            if (pv.w < 0.5) continue;
            uint qMeta = s_tileMeta[sy][sx];
            if (((qMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u) != centerVm) continue;
            if ((qMeta & RT_GBUF_CLASS_MASK) != centerClass) continue;

            float3 qNg = UnpackOctNormal8x2(qMeta);
            // Flip ddx/ddy geo normal into centerNg's hemisphere (CS2 EmitGeoNormalAndMetaO4 emits -Z on floors!).
            if (dot(qNg, centerNg) < 0.0) qNg = -qNg;
            float normalAgree = smoothstep(0.80, 0.95, dot(centerNg, qNg));
            float3 delta = pv.xyz - centerPos;
            float planeErr = abs(dot(delta, centerNg));
            float samePlane = saturate(1.0 - planeErr / (planeLimit + length(delta) * 0.25));
            float spatialW = exp(-float(dx * dx + dy * dy) * 0.25);
            float w = normalAgree * samePlane * spatialW;
            if (w <= 1e-4) continue;

            float4 ar = s_tileAlbedoRough[sy][sx];
            lumaSum += Luma(ar.rgb) * w;
            roughSum += ar.a * w;
            wSum += w;
        }
    }

    float meanLuma = wSum > 1e-4 ? (lumaSum / wSum) : centerLuma;
    float meanRough = wSum > 1e-4 ? (roughSum / wSum) : centerRough;

    // 1. Normal-map inward concavity (4 cardinal neighbors on same geometric plane)
    float3 dL = s_tileNormalDelta[cy][cx - 1u].xyz;
    float3 dR = s_tileNormalDelta[cy][cx + 1u].xyz;
    float3 dU = s_tileNormalDelta[cy - 1u][cx].xyz;
    float3 dD = s_tileNormalDelta[cy + 1u][cx].xyz;

    float3 pL = s_tilePosValid[cy][cx - 1u].xyz - centerPos;
    float3 pR = s_tilePosValid[cy][cx + 1u].xyz - centerPos;
    float3 pU = s_tilePosValid[cy - 1u][cx].xyz - centerPos;
    float3 pD = s_tilePosValid[cy + 1u][cx].xyz - centerPos;

    float wL = s_tilePosValid[cy][cx - 1u].w >= 0.5 ? saturate(1.0 - abs(dot(pL, centerNg)) / planeLimit) : 0.0;
    float wR = s_tilePosValid[cy][cx + 1u].w >= 0.5 ? saturate(1.0 - abs(dot(pR, centerNg)) / planeLimit) : 0.0;
    float wU = s_tilePosValid[cy - 1u][cx].w >= 0.5 ? saturate(1.0 - abs(dot(pU, centerNg)) / planeLimit) : 0.0;
    float wD = s_tilePosValid[cy + 1u][cx].w >= 0.5 ? saturate(1.0 - abs(dot(pD, centerNg)) / planeLimit) : 0.0;

    // Project neighbor normal tilts onto local screen-to-world tangent directions
    float3 dirLR = SafeNormalize(pR - pL, tX);
    float3 dirUD = SafeNormalize(pD - pU, tY);
    float convX = (wL * dot(dL, dirLR) - wR * dot(dR, dirLR)) * 0.5;
    float convY = (wU * dot(dU, dirUD) - wD * dot(dD, dirUD)) * 0.5;
    float tiltMag = 1.0 - saturate(dot(centerNs, centerNg));
    float kN = saturate(2.2 * (convX + convY) + 0.6 * tiltMag);

    // 2. Unlit albedo local high-pass (dark mortar between brighter cobbles, lighting-independent)
    float kA = saturate(1.0 - centerLuma / max(meanLuma, 0.04)) * smoothstep(0.05, 0.25, meanLuma);

    // 3. Micro-roughness contrast (rough grout vs smoother stone crowns)
    float kR = saturate((centerRough - meanRough) / 0.18);

    float fade = CoatingDetailFade(footprint, 0.18);
    return saturate(0.55 * kN + 0.30 * kA + 0.15 * kR) * fade;
}

// ----------------------------------------------------------------------------
// Entry Point 1: VmExposureProbeCS (1-ray DXR sky probe at camera VM anchor)
// ----------------------------------------------------------------------------
[numthreads(1, 1, 1)]
void VmExposureProbeCS(uint3 tid : SV_DispatchThreadID) {
    float3 anchor = g_frame.cameraPosAndTime.xyz + g_frame.cameraForwardAndFov.xyz * 16.0;
    float3 windDir = SafeNormalize(g_weather.windAndDirty.xyz, float3(1.0, 0.0, 0.0));
    float slant = saturate(g_weather.shelterFoliage.y);

    float4 cov0, cov1;
    SampleWeatherCover2Slab(anchor, cov0, cov1);
    float shelterOpen = SampleShelterOpen(anchor);
    bool useDxrSky = ((g_auxFlagsAndCounts.x & RT_MAT_AUX_HAS_TLAS) != 0u) &&
                     (((g_auxFlagsAndCounts.x & RT_MAT_AUX_DXR_SKY_RAY) != 0u) ||
                      ((g_auxFlagsAndCounts.x & (RT_MAT_AUX_HAS_WEATHER_COVER | RT_MAT_AUX_HAS_SHELTER_MAP)) == 0u));
    float rayOpen = useDxrSky ? TraceDxrRainExposure(anchor, float3(0.0, 0.0, 1.0), windDir, slant, 16.0) : 1.0;

    float openSky = useDxrSky ? rayOpen : min(cov0.x, shelterOpen);
    float underRoofReach = smoothstep(0.04, 0.35, cov0.y) * (1.0 - saturate(g_weather.shelterFoliage.x) * 0.65);
    float targetExp = saturate(max(openSky, underRoofReach));

    float prevExp = g_vmExposureOut[0].x;
    float dt = g_frame.prevCameraPosAndDt.w;
    bool hardReset = (g_frame.modeAndFlags.z & RT_DIRTY_CAMERA_CUT) != 0u || !(dt > 0.0 && dt < 2.0);
    float alpha = hardReset ? 1.0 : (1.0 - exp(-dt / 0.35));
    float smoothed = lerp(prevExp, targetExp, alpha);
    g_vmExposureOut[0] = float4(smoothed, targetExp, openSky, 1.0);
}

// ----------------------------------------------------------------------------
// Entry Point 2: MaterialOverrideCS (Full-Res Pre-Lighting Material Modifier)
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void MaterialOverrideCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID) {
    int2 size = int2(g_frame.renderDims.xy);
    int2 tileOrigin = int2(gid.xy * 8u);
    uint linearIdx = gtid.y * 8u + gtid.x;

    // Wavefront-uniform dry fast-path (#395 #4 / #396): when wetness & puddles are both 0, skip the
    // 12x12 LDS halo load (144 texels x 5 SRVs + ReconstructWorldPos), GroupMemoryBarrierWithGroupSync,
    // and 25-tap ComputeLdsUnlitCavity completely -> drops dry MaterialOverrideCS from ~1.3 ms to ~0.18 ms!
    bool anyWetOrPuddle = (g_weather.wetnessPuddle.x > 0.002) || (g_weather.wetnessPuddle.y > 0.002);

    // Step 1: Collaboratively load 12x12 unlit G-Buffer halo into LDS for 5x5 wet/puddle micro-cavity
    if (anyWetOrPuddle) {
        for (uint i = linearIdx; i < 144u; i += 64u) {
            uint ly = i / 12u;
            uint lx = i - ly * 12u;
            int2 coord = clamp(tileOrigin - 2 + int2(int(lx), int(ly)), int2(0, 0), size - 1);

            float rawD = g_inDepth.Load(int3(coord, 0));
            uint meta = g_inMatMetaNg.Load(int3(coord, 0));
            bool isVm = (meta & RT_GBUF_FLAG_VIEWMODEL) != 0u;
            s_tileMeta[ly][lx] = meta;

            if (IsSkyDepth(rawD, isVm)) {
                s_tileAlbedoRough[ly][lx] = float4(0.0, 0.0, 0.0, 1.0);
                s_tileNormalDelta[ly][lx] = float4(0.0, 0.0, 0.0, rawD);
                s_tilePosValid[ly][lx] = float4(0.0, 0.0, 0.0, 0.0);
            } else {
                float4 diffAo = g_inDiffuseAO.Load(int3(coord, 0));
                float4 normR = g_inNormalRough.Load(int3(coord, 0));
                float4 specM = g_inSpecF0Metal.Load(int3(coord, 0));
                float3 baseCol = SafeAnalysisBaseColor(diffAo.rgb, specM.rgb, specM.a);
                float3 ns = SafeNormalize(normR.xyz, float3(0.0, 0.0, 1.0));
                float3 ng = UnpackOctNormal8x2(meta);
                float3 wp = ReconstructWorldPos(coord, rawD, isVm);
                // CS2 EmitGeoNormalAndMetaO4 uses cross(ddx_fine(P), ddy_fine(P)), which points AWAY from camera (-Z on floors)!
                // Always orient ng into the camera/shading hemisphere before computing normal detail or ground slope.
                float3 toCam = g_frame.cameraPosAndTime.xyz - wp;
                if (dot(ng, toCam) < 0.0) ng = -ng;
                if (dot(ng, ns) < 0.0) ng = -ng;
                float3 detailN = ns - ng * dot(ns, ng);

                s_tileAlbedoRough[ly][lx] = float4(baseCol, saturate(normR.w));
                s_tileNormalDelta[ly][lx] = float4(detailN, rawD);
                s_tilePosValid[ly][lx] = float4(wp, isVm ? 2.0 : 1.0);
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (tid.x >= g_frame.renderDims.x || tid.y >= g_frame.renderDims.y) return;

    int2 px = int2(tid.xy);
    uint cx = gtid.x + 2u;
    uint cy = gtid.y + 2u;

    float4 diffAo = g_inDiffuseAO.Load(int3(px, 0));
    float4 normR  = g_inNormalRough.Load(int3(px, 0));
    float4 specM  = g_inSpecF0Metal.Load(int3(px, 0));
    uint   meta;
    float4 posVal;
    if (anyWetOrPuddle) {
        meta   = s_tileMeta[cy][cx];
        posVal = s_tilePosValid[cy][cx];
    } else {
        float rawD = g_inDepth.Load(int3(px, 0));
        meta = g_inMatMetaNg.Load(int3(px, 0));
        bool isVm = (meta & RT_GBUF_FLAG_VIEWMODEL) != 0u;
        if (IsSkyDepth(rawD, isVm)) {
            posVal = float4(0.0, 0.0, 0.0, 0.0);
        } else {
            posVal = float4(ReconstructWorldPos(px, rawD, isVm), isVm ? 2.0 : 1.0);
        }
    }

    // Sky early-out: pass through untouched with clean zero coat/SSS
    if (posVal.w < 0.5) {
        g_outDiffuseAO[px]        = diffAo;
        g_outNormalRough[px]      = normR;
        g_outSpecF0Metal[px]      = specM;
        g_outCoatNormalWeight[px] = float4(0.0, 0.0, 1.0, 0.0);
        g_outCoatRoughF0Aniso[px] = float4(1.0, RT_WATER_F0, 0.0, 0.0);
        g_outSssTrans[px]         = float4(0.0, 0.0, 0.0, 0.0);
        g_outResolvedMat[px]      = 0x0000FFFFu;
        return;
    }

    float3 worldPos   = posVal.xyz;
    float3 worldNs    = SafeNormalize(normR.xyz, float3(0.0, 0.0, 1.0));
    float  rawRough   = clamp(normR.w, 0.02, 1.0);
    float  rawMetal   = saturate(specM.a);
    float  rawAo      = saturate(diffAo.a);
    float3 rawDiffuse = saturate(diffAo.rgb);
    float3 rawSpecF0  = saturate(specM.rgb);
    float3 baseColor  = SafeAnalysisBaseColor(rawDiffuse, rawSpecF0, rawMetal);
    uint   matClass   = meta & RT_GBUF_CLASS_MASK;
    uint   gbufFlags  = meta & 0x0000FFF0u;

    bool isViewmodel    = (gbufFlags & RT_GBUF_FLAG_VIEWMODEL) != 0u;
    bool isDynamicActor = (gbufFlags & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u;
    bool isFallbackHeur = (gbufFlags & RT_GBUF_FLAG_FALLBACK_HEUR) != 0u;
    bool replacedByVpkFallback = false;

    float3 camPos = g_frame.cameraPosAndTime.xyz;
    float3 toCamVec = camPos - worldPos;
    float  viewDist = max(length(toCamVec), 0.1);
    float3 viewDir  = toCamVec / viewDist;
    float  footprint = 2.0 * viewDist * max(g_frame.cameraForwardAndFov.w, 0.1) / max(float(g_frame.renderDims.y), 1.0);

    // CRITICAL: CS2 EmitGeoNormalAndMetaO4 computes cross(ddx_fine(P), ddy_fine(P)) in D3D screen space (+Y down),
    // which yields (0,0,-1) on horizontal streets! Orient worldNg toward camera viewDir (matching RtReflections/RtDirectSun)
    // and sanitize grazing silhouettes toward worldNs so LevelGround(worldNg.z), puddles, ripples & roof rays work!
    float3 worldNg = UnpackOctNormal8x2(meta);
    if (dot(worldNg, viewDir) < 0.0) worldNg = -worldNg;
    float ngAgree = dot(worldNg, worldNs);
    if (ngAgree < 0.25) {
        worldNg = SafeNormalize(lerp(worldNs, worldNg, saturate(ngAgree * 4.0)), worldNs);
    }
    if (dot(worldNg, viewDir) < 0.0) worldNg = -worldNg;

    uint  resolvedTriMatId = 0xFFFFu;
    float basePorosity     = ClassBasePorosity(matClass);
    float baseAnisotropy   = ClassBaseAnisotropy(matClass);
    float baseSoilFactor   = ClassSoilFactor(matClass);
    float baseCoatScale    = ClassCoatScale(matClass);
    float baseTranslucency = (matClass == RT_MAT_CLASS_FOLIAGE_LEAF || (gbufFlags & RT_GBUF_FLAG_FOLIAGE) != 0u) ? 0.85 : 0.0;
    uint  vpkMatFlags      = 0u;

    // ------------------------------------------------------------------------
    // Step 2: Authoritative Static-World MVMCAST8 Snapped RayQuery (includes glass & cutout foliage)
    // Bypassed strictly for dynamic actors, [0,0.1] viewmodels, AND dry frames with no active artist
    // overrides and valid native G-Buffer (#321 #5: saves ~2.0M cutout rays / 1.2-2.0 ms on dry maps!).
    // ------------------------------------------------------------------------
    bool hasActiveOverrides = (g_auxFlagsAndCounts.x & RT_MAT_AUX_HAS_ACTIVE_OVERRIDES) != 0u;
    bool needStaticSnap     = anyWetOrPuddle || hasActiveOverrides || isFallbackHeur;
    if (!isViewmodel && !isDynamicActor && needStaticSnap && (g_auxFlagsAndCounts.x & RT_MAT_AUX_HAS_TLAS) != 0u) {
        RayDesc snapRay;
        float pullBack = max(0.35, viewDist * 0.0015);
        float snapTol  = max(2.5, viewDist * 0.004);
        snapRay.Origin    = worldPos + viewDir * pullBack;
        snapRay.Direction = -viewDir;
        snapRay.TMin      = 0.0;
        snapRay.TMax      = snapTol + pullBack;

        // Include stained/clear architectural glass (0x20 | 0x40) so opaque-backed dark windows snap to RT_MAT_CLASS_GLASS!
        uint snapMask = RT_TRACE_STATIC_MAT_SNAP | RT_MASK_STAINED_GLASS | RT_MASK_CLEAR_GLASS_WATER;
        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(g_tlas, RAY_FLAG_NONE, snapMask, snapRay);
        while (q.Proceed()) {
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
                uint cInstId = q.CandidateInstanceID();
                if (cInstId < g_frame.sceneCounts.x) {
                    RayInstanceInfo cInst = g_instances[cInstId];
                    uint cMatId = cInst.uniformMatId;
                    if (cInst.triMatSrvIdx != RT_INVALID_INDEX) {
                        cMatId = RtLoadTriMaterialId(g_bindlessTriMat[NonUniformResourceIndex(cInst.triMatSrvIdx)],
                                                     q.CandidatePrimitiveIndex());
                    }
                    if (cMatId < g_frame.sceneCounts.y) {
                        RayMaterial cMat = g_materials[cMatId];
                        if ((RtMatFlags(cMat) & RT_MAT_FLAG_ALPHA_TEST) != 0u) {
                            float a = 1.0;
                            if (cInst.vbSrvIdx != RT_INVALID_INDEX) {
                                uint3 cIdx = LoadTriIndices(cInst, q.CandidatePrimitiveIndex());
                                float2 cb = q.CandidateTriangleBarycentrics();
                                float2 uv = LoadRayVertex(cInst.vbSrvIdx, cIdx.x).uv * (1.0 - cb.x - cb.y)
                                          + LoadRayVertex(cInst.vbSrvIdx, cIdx.y).uv * cb.x
                                          + LoadRayVertex(cInst.vbSrvIdx, cIdx.z).uv * cb.y;
                                a = SampleBindlessCutoutAlpha(cMat, uv);
                            }
                            if (a >= cMat.albedoTint.w) {
                                q.CommitNonOpaqueTriangleHit();
                            }
                        } else {
                            q.CommitNonOpaqueTriangleHit();
                        }
                    }
                }
            }
        }

        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT && abs(q.CommittedRayT() - pullBack) <= snapTol) {
            uint instId = q.CommittedInstanceID();
            if (instId < g_frame.sceneCounts.x) {
                RayInstanceInfo inst = g_instances[instId];
                uint primIdx = q.CommittedPrimitiveIndex();
                uint matId = inst.uniformMatId;
                if (inst.triMatSrvIdx != RT_INVALID_INDEX) {
                    matId = RtLoadTriMaterialId(g_bindlessTriMat[NonUniformResourceIndex(inst.triMatSrvIdx)], primIdx);
                }
                if (matId < g_frame.sceneCounts.y) {
                    RayMaterial mat = g_materials[matId];
                    uint snappedClass = RtMatClass(mat);
                    uint snappedFlags = RtMatFlags(mat);
                    // Guard: never let an opaque wall behind a wind-swayed foliage card erase RT_GBUF_FLAG_FOLIAGE.
                    bool keepGbufFoliage = ((gbufFlags & RT_GBUF_FLAG_FOLIAGE) != 0u) &&
                                           (snappedClass != RT_MAT_CLASS_FOLIAGE_LEAF) &&
                                           ((snappedFlags & RT_MAT_FLAG_FOLIAGE_ANIM) == 0u);
                    if (!keepGbufFoliage) {
                        resolvedTriMatId = matId & 0xFFFFu;
                        matClass = snappedClass;
                        vpkMatFlags = snappedFlags;
                        basePorosity = ClassBasePorosity(matClass);
                        baseAnisotropy = ClassBaseAnisotropy(matClass);
                        baseSoilFactor = ClassSoilFactor(matClass);
                        baseCoatScale = ClassCoatScale(matClass);
                        if ((vpkMatFlags & RT_MAT_FLAG_TRANSMISSIVE) != 0u || matClass == RT_MAT_CLASS_FOLIAGE_LEAF) {
                            baseTranslucency = max(mat.translucency, 0.85);
                        }
                        if ((vpkMatFlags & (RT_MAT_FLAG_GLASS_CLEAR | RT_MAT_FLAG_GLASS_STAINED)) != 0u) {
                            gbufFlags |= RT_GBUF_FLAG_GLASS_PROXY;
                        }
                        if (matClass == RT_MAT_CLASS_FOLIAGE_LEAF) {
                            gbufFlags |= RT_GBUF_FLAG_FOLIAGE;
                        }

                        // Fetch triangle vertices if needed for BlendMaterialMeta or cold-compile fallback recovery
                        bool needVerts = (mat.blendMetaIdx != RT_INVALID_INDEX) || isFallbackHeur;
                        if (needVerts && inst.vbSrvIdx != RT_INVALID_INDEX) {
                            uint3 idx = LoadTriIndices(inst, primIdx);
                            RayVertex v0 = LoadRayVertex(inst.vbSrvIdx, idx.x);
                            RayVertex v1 = LoadRayVertex(inst.vbSrvIdx, idx.y);
                            RayVertex v2 = LoadRayVertex(inst.vbSrvIdx, idx.z);
                            float2 b = q.CommittedTriangleBarycentrics();
                            float b0 = 1.0 - b.x - b.y;

                            // Cold-compile fallback (#44): pull full VPK PBR albedo/normal/roughness/metallic
                            if (isFallbackHeur) {
                                float2 uv = v0.uv * b0 + v1.uv * b.x + v2.uv * b.y;
                                uint addrU = RtMatAddrU(mat);
                                uint addrV = RtMatAddrV(mat);
                                uint albedoTex = RtUnpackLo16(mat.albedo_normalTex);
                                if (albedoTex != RT_INVALID_TEX16) {
                                    float3 texCol = SampleBindlessTex2D(albedoTex, uv, addrU, addrV).rgb;
                                    baseColor = saturate(texCol * mat.albedoTint.rgb);
                                } else {
                                    baseColor = saturate(mat.albedoTint.rgb);
                                }
                                uint rmTex = RtUnpackLo16(mat.roughMetal_emissiveTex);
                                if (rmTex != RT_INVALID_TEX16) {
                                    float4 rm = SampleBindlessTex2D(rmTex, uv, addrU, addrV);
                                    float rScale = mat.roughnessScale > 0.0 ? mat.roughnessScale : 1.0;
                                    rawRough = clamp(rm.r * rScale, 0.04, 1.0);
                                    rawMetal = saturate(mat.metallicScale);
                                } else if ((vpkMatFlags & RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA) != 0u) {
                                    // Source 2 csgo_environment* packs roughness in g_tNormal.a (#335)
                                    uint normTex = RtUnpackHi16(mat.albedo_normalTex);
                                    if (normTex != RT_INVALID_TEX16) {
                                        float normA = SampleBindlessTex2D(normTex, uv, addrU, addrV).a;
                                        float rScale = mat.roughnessScale > 0.0 ? mat.roughnessScale : 1.0;
                                        rawRough = clamp(normA * rScale, 0.04, 1.0);
                                    } else {
                                        rawRough = clamp(mat.roughnessScale > 0.0 ? mat.roughnessScale : 0.65, 0.04, 1.0);
                                    }
                                    rawMetal = saturate(mat.metallicScale);
                                } else {
                                    rawRough = clamp(mat.roughnessScale > 0.0 ? mat.roughnessScale : 0.65, 0.04, 1.0);
                                    rawMetal = saturate(mat.metallicScale);
                                }
                                float3 n0 = RtUnpackOctNormal(v0.octNormal);
                                float3 n1 = RtUnpackOctNormal(v1.octNormal);
                                float3 n2 = RtUnpackOctNormal(v2.octNormal);
                                worldNs = SafeNormalize(n0 * b0 + n1 * b.x + n2 * b.y, worldNg);
                                replacedByVpkFallback = true;
                            }

                            // Multi-layer csgo_environment_blend / 2way / 3layer interpolation
                            if (mat.blendMetaIdx != RT_INVALID_INDEX) {
                                uint blendCount = 0u, blendStride = 0u;
                                g_blendMetas.GetDimensions(blendCount, blendStride);
                                if (mat.blendMetaIdx < blendCount) {
                                    float4 c0 = RtUnpackRgba8(v0.colorBlend);
                                    float4 c1 = RtUnpackRgba8(v1.colorBlend);
                                    float4 c2 = RtUnpackRgba8(v2.colorBlend);
                                    float4 cInterp = c0 * b0 + c1 * b.x + c2 * b.y;
                                    // A channel stores 2-way blend weight; R/G store 3-way secondary weights
                                    float w1 = cInterp.a;
                                    float w2 = ((vpkMatFlags & RT_MAT_FLAG_THREE_WAY_BLEND) != 0u) ? cInterp.r : 0.0;
                                    float w0 = saturate(1.0 - w1 - w2);
                                    BlendMaterialMeta bMeta = g_blendMetas[mat.blendMetaIdx];
                                    EvalBlendMaterial(bMeta, float3(w0, w1, w2), baseColor, rawRough,
                                                      matClass, basePorosity, baseAnisotropy,
                                                      baseSoilFactor, baseCoatScale);
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // ------------------------------------------------------------------------
    // Step 3: Resolve Live Artist Override Entry (per-material pick [16..255] -> class [0..15])
    // ------------------------------------------------------------------------
    uint overrideSlot = matClass & 0x0Fu;
    if (resolvedTriMatId != 0xFFFFu &&
        (g_auxFlagsAndCounts.x & RT_MAT_AUX_HAS_MAT_SLOT_LUT) != 0u &&
        resolvedTriMatId < g_auxFlagsAndCounts.z) {
        uint mapped = g_matIdToOverride[resolvedTriMatId];
        if (mapped < RT_MAX_MATERIAL_OVERRIDES) {
            overrideSlot = mapped;
        }
    }
    MaterialOverrideEntry ovr = g_overrides[overrideSlot];
    uint ovrFlags = asuint(ovr.glassFoliage.w);

    if ((ovrFlags & RT_MAT_OVR_FLAG_FORCE_GLASS) != 0u) {
        matClass = RT_MAT_CLASS_GLASS;
        gbufFlags |= RT_GBUF_FLAG_GLASS_PROXY;
        basePorosity = 0.0;
        baseSoilFactor = 0.0;
        baseCoatScale = 1.0;
    } else if ((ovrFlags & RT_MAT_OVR_FLAG_FORCE_FOLIAGE) != 0u) {
        matClass = RT_MAT_CLASS_FOLIAGE_LEAF;
        gbufFlags |= RT_GBUF_FLAG_FOLIAGE;
        basePorosity = 0.20;
        baseSoilFactor = 0.0;
        baseCoatScale = ClassCoatScale(RT_MAT_CLASS_FOLIAGE_LEAF);
        baseTranslucency = 0.85;
    }

    // Apply artist albedo / roughness / metallic / anisotropy overrides cleanly WITHOUT leaking dielectric
    // SpecularF0 (e.g. CS2 csgo_character cloth sheen!) into DiffuseColor!
    float f0Diel = (gbufFlags & RT_GBUF_FLAG_WEAPON_F0_02) != 0u ? 0.02 : 0.04;
    float3 tintScale = ovr.albedoTintGain.rgb * max(0.0, ovr.albedoTintGain.a);
    float modRough = clamp(rawRough * ovr.roughMetalPorosity.x + ovr.roughMetalPorosity.y, 0.02, 1.0);
    float modMetal = saturate(rawMetal + ovr.roughMetalPorosity.z);
    float modAniso = ((ovrFlags & RT_MAT_OVR_FLAG_CUSTOM_ANISOTROPY) != 0u)
                   ? clamp(ovr.coatAnisoWet.x, -0.9, 0.9)
                   : clamp(baseAnisotropy, -0.9, 0.9);

    float3 outDiffuse;
    float3 outSpecF0;
    if (replacedByVpkFallback || abs(ovr.roughMetalPorosity.z) > 1e-4) {
        float3 tintedBase = saturate(baseColor * tintScale);
        outDiffuse = tintedBase * (1.0 - modMetal);
        outSpecF0  = lerp(float3(f0Diel, f0Diel, f0Diel), tintedBase, modMetal);
    } else {
        // Strict identity preservation for native G-Buffer DiffuseColor & SpecularF0!
        outDiffuse = saturate(rawDiffuse * tintScale);
        outSpecF0  = saturate(lerp(rawSpecF0, rawSpecF0 * tintScale, modMetal));
    }

    // Smoothly protect dynamic actor & first-person viewmodel fabric (e.g. SAS CT navy jumpsuit & sleeves)
    // from unphysical CS2 cloth-sheen / false-metallic washout with ZERO hard per-pixel boolean cliffs (#257/#258):
    //  - clothFix continuously suppresses false SolveMetallicExact metallic on colored character cloth
    //    (shiny dark metal armor/buckles with modRough < 0.24 or diffMax < 0.008 stay untouched!)
    //  - Dielectric F0 is smoothly clamped so woven cloth never washes into chalky grey or plastic.
    if ((isDynamicActor || isViewmodel) && matClass != RT_MAT_CLASS_METAL && matClass != RT_MAT_CLASS_WEAPON_METAL &&
        abs(ovr.roughMetalPorosity.z) <= 1e-4) {
        float diffMax = max(rawDiffuse.r, max(rawDiffuse.g, rawDiffuse.b));
        float specMin = min(rawSpecF0.r, min(rawSpecF0.g, rawSpecF0.b));
        float roughLo = (matClass == RT_MAT_CLASS_CLOTH_FABRIC) ? 0.22 : 0.30;
        float roughHi = (matClass == RT_MAT_CLASS_CLOTH_FABRIC) ? 0.48 : 0.56;
        float diffLo  = (matClass == RT_MAT_CLASS_CLOTH_FABRIC) ? 0.002 : 0.008;
        float diffHi  = (matClass == RT_MAT_CLASS_CLOTH_FABRIC) ? 0.012 : 0.024;
        float clothFix = smoothstep(roughLo, roughHi, modRough)
                       * smoothstep(diffLo, diffHi, diffMax)
                       * smoothstep(diffMax * 1.05 + 0.02, diffMax * 1.55 + 0.06, specMin);
        modMetal *= (1.0 - clothFix);
        // Lifted CLOTH_FABRIC F0 cap (0.022 -> 0.036, #335/#337) restores natural shadowed CT gear rim separation
        float dielCap = (matClass == RT_MAT_CLASS_CLOTH_FABRIC) ? 0.036 : 0.055;
        float maxDielF0 = lerp(dielCap, 1.0, smoothstep(0.08, 0.30, modMetal));
        outSpecF0 = min(outSpecF0, float3(maxDielF0, maxDielF0, maxDielF0));
    }

    float porosityBase = (ovr.roughMetalPorosity.w >= 0.0) ? saturate(ovr.roughMetalPorosity.w) : basePorosity;
    float effPorosity = porosityBase * (1.0 - smoothstep(0.15, 0.55, modMetal)) * smoothstep(0.12, 0.72, modRough);

    // ------------------------------------------------------------------------
    // Step 4: Lighting-Independent 5x5 LDS Unlit Micro-Cavity (wet/puddle only — #395 #4)
    // ------------------------------------------------------------------------
    bool hasMaterialAo = ((gbufFlags & RT_GBUF_FLAG_NO_MATERIAL_AO) == 0u) && (rawAo < 0.995);
    float microCavity = 0.0;
    if (anyWetOrPuddle) {
        float derivedCavity = ComputeLdsUnlitCavity(gtid.xy, worldPos, worldNg, worldNs,
                                                    Luma(outDiffuse + outSpecF0 * modMetal), modRough, meta, footprint);
        microCavity = hasMaterialAo ? max(saturate(1.0 - rawAo), 0.50 * derivedCavity) : derivedCavity;
    }

    // Outputs initialized to dry substrate
    float3 outNormal    = worldNs;
    float  outSubRough  = modRough;
    float3 coatNormal   = worldNs;
    float  coatWeight   = saturate(max(0.0, ovr.coatAnisoWet.y));
    float  coatRough    = 0.12;
    float  coatF0       = RT_WATER_F0;
    float  puddleMask   = 0.0;
    float4 sssTrans     = float4(0.0, 0.0, 0.0, 0.0);

    // Architectural semi-gloss metal shutters / brass hardware: gently tighten ONLY already semi-glossy metal!
    // NEVER halve roughness on matte/rusted industrial steel or grates (modMetal < 0.35 && outSubRough > 0.48, #324/#337).
    if (!isViewmodel && !isDynamicActor && matClass == RT_MAT_CLASS_METAL) {
        if (modMetal < 0.35) {
            float enamelW = 1.0 - smoothstep(0.36, 0.50, outSubRough);
            if (enamelW > 1e-3) {
                outSubRough = lerp(outSubRough, clamp(outSubRough * 0.68, 0.14, 0.38), enamelW);
                outSpecF0 = max(outSpecF0, lerp(float3(0.0, 0.0, 0.0), float3(0.055, 0.055, 0.055), enamelW));
            }
        } else {
            float polishW = 1.0 - smoothstep(0.45, 0.68, outSubRough);
            outSubRough = lerp(outSubRough, clamp(outSubRough * 0.80, 0.12, 0.44), polishW);
        }
    }

    float globalWet    = saturate(g_weather.wetnessPuddle.x) * max(0.0, ovr.coatAnisoWet.z);
    float globalPuddle = saturate(g_weather.wetnessPuddle.y) * max(0.0, ovr.coatAnisoWet.z);
    bool  allowWet     = ((ovrFlags & RT_MAT_OVR_FLAG_DISABLE_WETNESS) == 0u) && (matClass != RT_MAT_CLASS_WATER);

    // ------------------------------------------------------------------------
    // Step 5: STRICT [0, 0.1] VIEWMODEL ISOLATION BRANCH
    // Never samples world XY puddles, world rainGround ripples, wall runs, or footsteps.
    // ------------------------------------------------------------------------
    if (isViewmodel) {
        float vmExp = ((g_auxFlagsAndCounts.x & RT_MAT_AUX_HAS_VM_PROBE_BUF) != 0u)
                    ? saturate(g_vmExposureIn[0].x)
                    : saturate(g_weather.glassViewmodel.w);
        float vmWet = allowWet ? saturate(globalWet * vmExp) : 0.0;
        // CRITICAL (#257/#258): NEVER promote RT_MAT_CLASS_CLOTH_FABRIC or SKIN into isVmWeapon via modMetal!
        // csgo_weapon already stamps RT_MAT_CLASS_WEAPON_METAL; only untagged metal parts check modMetal.
        bool isVmWeapon = (matClass == RT_MAT_CLASS_WEAPON_METAL) ||
                          ((matClass != RT_MAT_CLASS_CLOTH_FABRIC && matClass != RT_MAT_CLASS_SKIN) && modMetal > 0.5);
        float vmClothW = 0.0;
        if (!isVmWeapon && matClass != RT_MAT_CLASS_SKIN) {
            if (matClass == RT_MAT_CLASS_CLOTH_FABRIC) {
                vmClothW = smoothstep(0.24, 0.50, modRough) * (1.0 - smoothstep(0.20, 0.52, modMetal));
            } else {
                vmClothW = smoothstep(0.38, 0.58, modRough) * (1.0 - smoothstep(0.10, 0.28, modMetal));
            }
        }
        bool artistRoughOverride = abs(ovr.roughMetalPorosity.x - 1.0) > 1e-4 || abs(ovr.roughMetalPorosity.y) > 1e-4;

        // Smoothly keep first-person woven sleeves & cloth gloves matte cotton/denim (zero wet-PVC & zero binary cliff!)
        if (vmClothW > 1e-3 && !artistRoughOverride) {
            outSubRough = lerp(outSubRough, max(outSubRough, 0.74), vmClothW);
            float clothF0Cap = lerp(1.0, 0.036, vmClothW);
            outSpecF0   = min(outSpecF0, float3(clothF0Cap, clothF0Cap, clothF0Cap));
        }

        if (vmWet > 0.002) {
            float upMask = saturate(worldNs.z * 0.5 + 0.5);
            // Porous sleeves/gloves darken; WeaponMetal (effPorosity == 0) & Skin never darken!
            // Bounded fabric darkening curve prevents 54x pow(0.02, 1.90) black-ink crush on dark navy sleeves!
            float phi = saturate(effPorosity * g_weather.porosityRain.x);
            if (phi > 1e-4) {
                float clothCurveW = (matClass == RT_MAT_CLASS_CLOTH_FABRIC) ? 1.0 : vmClothW;
                float expP  = lerp(1.0 + 0.95 * phi, 1.0 + 0.18 * phi, clothCurveW);
                float gainP = lerp(1.0 - 0.40 * phi, 1.0 - 0.24 * phi, clothCurveW);
                float3 soaked = pow(max(outDiffuse, 0.0), expP) * gainP;
                outDiffuse = lerp(outDiffuse, soaked, vmWet);
            }
            float pFloor = clamp(g_weather.porosityRain.y, 0.015, 0.12);
            if (isVmWeapon) {
                // Crisp water beads on weapon steel using viewmodel-local triplanar coords
                if ((g_auxFlagsAndCounts.x & RT_MAT_AUX_HAS_DROPLETS) != 0u) {
                    float3 vmLocal = worldPos - camPos;
                    float2 triUv = abs(worldNs.z) > 0.6 ? vmLocal.xy : float2(vmLocal.x + vmLocal.y, vmLocal.z);
                    float4 bead = g_gameDroplets.SampleLevel(g_linearWrap, triUv * 0.18, 0.0);
                    float2 lean = (bead.rg * 2.0 - 1.0) * saturate(bead.a * 3.0) * vmWet * 0.25;
                    coatNormal = SafeNormalize(worldNs + float3(lean, 0.0), worldNs);
                }
                coatWeight = saturate(max(coatWeight, vmWet * (0.50 + 0.38 * upMask)));
                coatRough  = clamp(max(pFloor, 0.035), 0.02, 0.10);
                coatF0     = RT_WATER_F0;
                outSubRough = lerp(modRough, min(modRough, 0.14), vmWet * 0.55);
            } else if (matClass == RT_MAT_CLASS_SKIN) {
                coatWeight = saturate(max(coatWeight, vmWet * 0.35 * (0.4 + 0.6 * upMask)));
                coatRough  = 0.18;
                coatF0     = RT_WATER_F0;
            } else {
                // Smoothly blend tactical leather/rubber glove pads (vmClothW=0: subtle damp satin) into
                // woven cotton/denim sleeves (vmClothW=1: zero glossy plastic clearcoat) with ZERO binary step!
                float leatherCoatW = vmWet * 0.18 * (0.4 + 0.6 * upMask);
                coatWeight = saturate(max(coatWeight, lerp(leatherCoatW, 0.0, vmClothW)));
                coatRough  = lerp(0.42, 0.65, vmClothW);
                coatF0     = RT_WATER_F0;
                if (!artistRoughOverride) {
                    outSubRough = max(outSubRough, lerp(0.42, 0.74, vmClothW));
                }
            }
        }
    } else if ((gbufFlags & RT_GBUF_FLAG_GLASS_PROXY) != 0u ||
               (vpkMatFlags & (RT_MAT_FLAG_GLASS_CLEAR | RT_MAT_FLAG_GLASS_STAINED)) != 0u ||
               (ovrFlags & RT_MAT_OVR_FLAG_FORCE_GLASS) != 0u) {
        // --------------------------------------------------------------------
        // Step 6A: Genuine Translucent Architectural Glass Override (#324/#335/#337)
        // Guarded strictly to genuine translucent glass (GLASS_CLEAR|GLASS_STAINED|GLASS_PROXY|FORCE_GLASS)
        // so opaque StaticOpaque parallax windows (ch2_sheet_glass_02, fallen display case) and chainlink
        // window gates NEVER get 0.16x black-crushed or forced to 0.022 mirror static!
        // --------------------------------------------------------------------
        float autoGlassRough = lerp(0.022, 0.24, smoothstep(0.14, 0.75, modRough));
        float glassRough = clamp(((ovrFlags & RT_MAT_OVR_FLAG_CUSTOM_GLASS) != 0u) ? ovr.glassFoliage.y : autoGlassRough, 0.01, 0.24);
        float glassTrans = clamp(((ovrFlags & RT_MAT_OVR_FLAG_CUSTOM_GLASS) != 0u) ? ovr.glassFoliage.x : 0.28, 0.02, 0.98);
        float glassF0    = clamp(g_weather.glassViewmodel.x, 0.04, 0.18);

        // Subtle architectural wave imperfection
        float waveAmt = saturate(g_weather.glassViewmodel.y) * 0.015;
        if (waveAmt > 1e-4) {
            float3 gAxis = abs(worldNg.z) > 0.7 ? float3(1, 0, 0) : SafeNormalize(cross(float3(0, 0, 1), worldNg), float3(1, 0, 0));
            float3 gBitan = cross(worldNg, gAxis);
            float w1 = Noise3(worldPos * 0.035) - 0.5;
            float w2 = Noise3(worldPos * 0.035 + 11.3) - 0.5;
            outNormal = SafeNormalize(worldNs + (gAxis * w1 + gBitan * w2) * waveAmt, worldNs);
        }

        // Exterior rain streaks & droplets on glass panes
        float rainDrops = saturate(g_weather.glassViewmodel.z) * globalWet;
        if (allowWet && rainDrops > 0.01 && abs(worldNg.z) < 0.7) {
            float4 runs = SampleRainWallRuns(worldPos, worldNg, rainDrops, viewDist, footprint);
            float3 wallSide = abs(worldNg.x) > abs(worldNg.y) ? float3(0, 1, 0) : float3(1, 0, 0);
            outNormal = SafeNormalize(outNormal + (wallSide * runs.x + float3(0, 0, runs.y)) * (0.30 * rainDrops), outNormal);
            glassRough = lerp(glassRough, 0.015, saturate(runs.z + runs.w * 0.5));
        }

        // Deep-tint translucent glass interior backing and flatten paneNormal strongly toward worldNg (0.08 blend)
        // so dirty glass normal-map micro-grain never scatters coherent reflections or shatters A-Trous weights!
        float3 paneNormal = SafeNormalize(lerp(worldNg, outNormal, 0.08), worldNg);
        outDiffuse  *= 0.16;
        outSubRough  = 0.62;
        outSpecF0    = float3(glassF0, glassF0, glassF0);
        coatNormal   = paneNormal;
        coatWeight   = 1.0;
        coatRough    = glassRough;
        coatF0       = glassF0;
        sssTrans     = float4(outDiffuse, glassTrans); // rgb = glass tint, a = transmittance
    } else {
        // --------------------------------------------------------------------
        // Step 6B: World & Dynamic Actor Weather Surface Model
        // --------------------------------------------------------------------
        if (allowWet && (globalWet > 0.002 || globalPuddle > 0.002)) {
            float3 windDir = SafeNormalize(g_weather.windAndDirty.xyz, float3(1.0, 0.0, 0.0));
            float slantWeight = saturate(g_weather.shelterFoliage.y);
            float underRoofDry = saturate(g_weather.shelterFoliage.x);

            // World-up rain occlusion: WeatherCover 3D voxels + ShelterMap, automatically falling back to
            // 1-ray DXR sky probe (RT_TRACE_RAIN_ROOF 0x67) whenever TLAS is present and legacy maps are unbound!
            float4 cov0, cov1;
            SampleWeatherCover2Slab(worldPos + worldNg * 4.0 + float3(0.0, 0.0, 4.0), cov0, cov1);
            float shelterOpen = SampleShelterOpen(worldPos);
            float skyOpen = min(cov0.x, shelterOpen);

            bool useDxrSky = ((g_auxFlagsAndCounts.x & RT_MAT_AUX_HAS_TLAS) != 0u) &&
                             (((g_auxFlagsAndCounts.x & RT_MAT_AUX_DXR_SKY_RAY) != 0u) ||
                              ((g_auxFlagsAndCounts.x & (RT_MAT_AUX_HAS_WEATHER_COVER | RT_MAT_AUX_HAS_SHELTER_MAP)) == 0u));
            if (useDxrSky) {
                skyOpen = TraceDxrRainExposure(worldPos, worldNg, windDir, slantWeight, viewDist);
            }

            float windSlantCov = (max(windDir.y, 0.0) * cov1.x + max(windDir.x, 0.0) * cov1.y +
                                  max(-windDir.y, 0.0) * cov1.z + max(-windDir.x, 0.0) * cov1.w)
                               / max(abs(windDir.x) + abs(windDir.y), 1e-4);
            float openAirReach = smoothstep(0.03, 0.32, cov0.y) * lerp(1.0, saturate(windSlantCov), slantWeight * 0.5);
            float doorwayTraffic = smoothstep(0.06, 0.50, cov0.z) * 0.55;
            float roofExposure = lerp(1.0, saturate(max(skyOpen, max(openAirReach * 0.85, doorwayTraffic))), underRoofDry);

            float localWet = saturate(globalWet * roofExposure);
            // Crevices retain moisture longer even at moderate wetness
            float creviceBoost = microCavity * 0.30 * smoothstep(0.04, 0.35, localWet);
            localWet = saturate(localWet + creviceBoost);

            // Standing puddles on level/sloped static world streets (NEVER on dynamic actors or foliage leaves)
            float upFactor = LevelGround(worldNg.z);
            bool canPuddle = !isDynamicActor && (matClass != RT_MAT_CLASS_FOLIAGE_LEAF) && (globalPuddle > 0.002) && (upFactor > 0.01);
            if (canPuddle) {
                float maskScale = max(g_weather.wetnessPuddle.z, 0.002);
                // Two-scale architectural puddle field: wide courtyard basins + cobble-joint relief,
                // smoothly broken up on permeable dirt/grass (baseSoilFactor) so soil forms organic
                // mud-rimmed pools rather than one continuous flooded mirror sheet!
                float macroFbm = Fbm3(worldPos * (maskScale * 0.52));
                float macroBasin = smoothstep(0.24, 0.74, macroFbm);
                float medRelief  = Fbm3(worldPos * (maskScale * 2.1) + 31.7);
                float microTuft  = Noise3(worldPos * (maskScale * 6.5) - 13.7);
                float hardBasin  = lerp(macroBasin, medRelief, 0.25) + g_weather.wetnessPuddle.w * microCavity;
                float soilBasin  = lerp(macroBasin, medRelief, 0.42) + (microTuft - 0.5) * 0.24
                                 + g_weather.wetnessPuddle.w * microCavity * 0.80;
                float basinField = lerp(hardBasin, soilBasin, baseSoilFactor);
                float threshold  = (0.75 - 0.59 * globalPuddle) + 0.19 * baseSoilFactor;
                float basin = basinField - threshold;
                puddleMask = smoothstep(-0.02, 0.12, basin) * upFactor * smoothstep(0.08, 0.45, roofExposure);
                // Rich soaked meniscus halo bordering each puddle
                float meniscus = saturate(smoothstep(-0.18, 0.01, basin) - puddleMask) * upFactor;
                localWet = max(localWet, saturate(puddleMask + meniscus * 0.90));
            }

            // Vertical concrete/stone/wood wall wet streaks & rain runs
            float4 wallRuns = float4(0.0, 0.0, 0.0, 0.0);
            float wallStreakStr = saturate(g_weather.porosityRain.w);
            if (!isDynamicActor && wallStreakStr > 0.01 && abs(worldNg.z) < 0.65 && localWet > 0.02) {
                float windFacing = saturate(dot(worldNg.xy, -windDir.xy) * 0.5 + 0.5);
                float blot = Fbm3(worldPos * float3(0.03, 0.03, 0.011) + 71.3) * 0.65
                           + Noise3(worldPos * float3(0.11, 0.11, 0.035) + 8.1) * 0.35;
                float wallExp = localWet * lerp(0.45, 1.0, windFacing * slantWeight) * lerp(0.35, 1.0, smoothstep(0.38, 0.64, blot));
                wallRuns = SampleRainWallRuns(worldPos, worldNg, wallExp * wallStreakStr, viewDist, footprint);
                localWet = max(localWet, wallRuns.w * 0.90);
            }

            // 1. Porosity-only linear DIFFUSE albedo darkening (NEVER touches outSpecF0 / metals!)
            float soakWeight = saturate(max(localWet, puddleMask));
            float phi = saturate(effPorosity * g_weather.porosityRain.x);
            if (phi > 1e-4 && soakWeight > 1e-4) {
                // Bounded wet-fabric curve on dynamic character cloth prevents dark navy folds from crushing to black
                bool isActorCloth = isDynamicActor && (matClass == RT_MAT_CLASS_CLOTH_FABRIC);
                float expP  = isActorCloth ? (1.0 + 0.24 * phi) : (1.0 + 0.95 * phi);
                float gainP = isActorCloth ? (1.0 - 0.28 * phi) : (1.0 - 0.40 * phi);
                float3 soaked = pow(max(outDiffuse, 0.0), expP) * gainP;
                // Puddle beds darken more deeply so mirror sky/wall reflections pop against surrounding wet stone
                float depthDarken = 1.0 - 0.35 * puddleMask * phi - 0.20 * wallRuns.w * phi;
                outDiffuse = lerp(outDiffuse, soaked * depthDarken, soakWeight);
            }

            // 2. Dual-lobe roughness & water clearcoat:
            // CRITICAL (#213): Keep porous dielectric substrate rough (>= 0.56) under a wet coat so RtReflections
            // takes the 100% pure CoatLobe mirror branch (selectedCoat=true, domainId=2, N_coat=(0,0,1) in puddles!)
            // instead of splitting 65% of puddle rays onto bumpy stone N_base in isDualGlossy!
            float gustRough = saturate(g_coverScale.w);
            if ((g_auxFlagsAndCounts.x & RT_MAT_AUX_HAS_WIND_FLUID) != 0u && g_windFluidWindow.z > 0.0) {
                float2 wUv = (worldPos.xy - g_windFluidWindow.xy) * g_windFluidWindow.zw;
                if (all(wUv >= 0.0) && all(wUv <= 1.0)) {
                    float4 air = g_windFluid.SampleLevel(g_linearClamp, wUv, 0.0);
                    gustRough = max(gustRough, saturate(air.z) * (1.0 - saturate(air.w * 2.0)) * 0.6);
                }
            }

            float pFloor = clamp(g_weather.porosityRain.y, 0.015, 0.12);
            float coatScale = baseCoatScale;
            float actorClothW = 0.0;
            // Keep rough matte cloth on dynamic characters sculpted & non-plastic in rain (matching VM sleeve!)
            // while leather straps, helmet, visor & armor buckles retain realistic wet sheen.
            if (isDynamicActor && matClass != RT_MAT_CLASS_METAL && matClass != RT_MAT_CLASS_WEAPON_METAL) {
                if (matClass == RT_MAT_CLASS_CLOTH_FABRIC) {
                    actorClothW = smoothstep(0.24, 0.50, modRough) * (1.0 - smoothstep(0.20, 0.52, modMetal));
                    coatScale *= (1.0 - actorClothW);
                } else {
                    coatScale *= lerp(1.0, 0.22, smoothstep(0.45, 0.85, modRough));
                }
            }
            float filmCoat = localWet * (1.0 - 0.12 * effPorosity) * coatScale;
            float wallCoat = max(wallRuns.w * 0.72, wallRuns.z * 0.95) * coatScale;
            float cW = saturate(max(max(filmCoat, puddleMask), wallCoat) + max(0.0, ovr.coatAnisoWet.y));

            bool keepPorousSubRough = (modMetal < 0.25) && ((effPorosity > 0.08) || (outSubRough >= 0.48)) && (cW > 0.15);
            float minSub = keepPorousSubRough ? 0.56 : pFloor;
            float wetSubTarget = min(outSubRough, max(minSub, 0.16 + 0.45 * effPorosity));
            float subR = lerp(outSubRough, wetSubTarget, saturate(max(localWet, puddleMask)));
            if (keepPorousSubRough) {
                subR = max(subR, 0.56);
            }
            if (actorClothW > 1e-3 && abs(ovr.roughMetalPorosity.x - 1.0) <= 1e-4 && abs(ovr.roughMetalPorosity.y) <= 1e-4) {
                subR = max(subR, lerp(subR, 0.74, actorClothW));
            }

            float hardThinRough = clamp(0.035 + 0.085 * effPorosity * (1.0 - 0.55 * localWet), pFloor, 0.18);
            float soilThinRough = clamp(0.30 + 0.16 * (1.0 - localWet), 0.28, 0.48);
            float thinRough = lerp(hardThinRough, soilThinRough, baseSoilFactor);
            thinRough = lerp(thinRough, 0.55, actorClothW);
            float puddleRough = clamp(pFloor, 0.015, 0.045);
            float wallRough = lerp(0.09, 0.022, saturate(wallRuns.z));
            float cR = lerp(thinRough, puddleRough, puddleMask);
            if (wallCoat > filmCoat && puddleMask < 0.05) {
                cR = min(cR, wallRough);
            }
            cR = clamp(cR + gustRough * 0.18, 0.015, 0.60);

            outSubRough = subR;
            coatWeight  = max(coatWeight, cW);
            coatRough   = cR;
            // Physical water F0 = 0.0204 on thin wet film; gently lift to 0.055 inside deep standing puddles
            // so mirror reflections of walls & golden clouds remain vivid even at 35-55 deg foreground angles.
            coatF0      = lerp(RT_WATER_F0, 0.055, smoothstep(0.20, 0.90, puddleMask));

            // 3. Preserve true G-Buffer micro-normals on wet cobbles/wood; flatten ONLY inside standing puddles!
            float3 baseCoatN = SafeNormalize(lerp(worldNs, float3(0.0, 0.0, 1.0), puddleMask), worldNs);

            // Animated raindrop normal ripples + footstep rings on horizontal wet film / puddles
            float rippleStr = saturate(g_weather.porosityRain.z);
            bool raining = (g_auxFlagsAndCounts.x & RT_MAT_AUX_IS_RAINING) != 0u;
            if (!isDynamicActor && upFactor > 0.05 && rippleStr > 0.01 && (raining || puddleMask > 0.05)) {
                float2 rippleSlope = float2(0.0, 0.0);
                if (raining) {
                    float3 hit = SampleRainRipple(worldPos.xy, footprint);
                    rippleSlope += hit.xy * (roofExposure * rippleStr * lerp(0.45, 1.0, puddleMask));
                }
                rippleSlope += SampleFootstepRipples(worldPos) * (0.25 + 1.8 * puddleMask);
                baseCoatN = SafeNormalize(baseCoatN + float3(rippleSlope * upFactor, 0.0), baseCoatN);
            }

            // Wall rain-run normal perturbation
            if (wallRuns.z + wallRuns.w > 0.01) {
                float3 wallSide = abs(worldNg.x) > abs(worldNg.y) ? float3(0, 1, 0) : float3(1, 0, 0);
                baseCoatN = SafeNormalize(baseCoatN + (wallSide * wallRuns.x + float3(0, 0, wallRuns.y)) * 0.40, baseCoatN);
            }

            coatNormal = baseCoatN;
        }

        // --------------------------------------------------------------------
        // Step 6C: Backlit Translucent Foliage & Transmissive Cloth Chlorophyll SSS
        // --------------------------------------------------------------------
        bool isFoliage = (matClass == RT_MAT_CLASS_FOLIAGE_LEAF) || ((gbufFlags & RT_GBUF_FLAG_FOLIAGE) != 0u);
        bool isTransmissive = isFoliage || ((vpkMatFlags & RT_MAT_FLAG_TRANSMISSIVE) != 0u) ||
                              ((ovrFlags & RT_MAT_OVR_FLAG_CUSTOM_FOLIAGE) != 0u);
        if (isTransmissive) {
            float warmth = saturate(g_weather.shelterFoliage.z);
            // Light through a leaf comes out yellow-green (chlorophyll eats red and blue), so green stays
            // the strongest channel: more red than green turns plants to straw.
            float3 tintMul = isFoliage
                           ? lerp(float3(1.15, 1.15, 0.90), float3(1.50, 1.80, 0.40), warmth)
                           : float3(1.0, 1.0, 1.0);
            float transW = ((ovrFlags & RT_MAT_OVR_FLAG_CUSTOM_FOLIAGE) != 0u)
                         ? saturate(ovr.glassFoliage.z)
                         : saturate(baseTranslucency);
            sssTrans = float4(max(outDiffuse * tintMul, 0.0), transW);
        }
    }

    // ------------------------------------------------------------------------
    // Step 7: Write energy-conserving G-Buffer & coat/SSS UAVs
    // ------------------------------------------------------------------------
    // Store effective occlusion (preserving authored AO or encoding derived unlit cavity gently)
    float outAo = hasMaterialAo ? rawAo : saturate(1.0 - microCavity * 0.35);

    g_outDiffuseAO[px]        = float4(outDiffuse, outAo);
    g_outNormalRough[px]      = float4(outNormal, outSubRough);
    g_outSpecF0Metal[px]      = float4(outSpecF0, modMetal);
    g_outCoatNormalWeight[px] = float4(coatNormal, coatWeight);
    g_outCoatRoughF0Aniso[px] = float4(coatRough, coatF0, modAniso, puddleMask);
    g_outSssTrans[px]         = sssTrans;

    uint packedResolved = (resolvedTriMatId & 0xFFFFu)
                        | ((matClass & 0x0Fu) << 16u)
                        | ((gbufFlags & 0x0000FFF0u) << 16u);
    g_outResolvedMat[px] = packedResolved;
}
