// ============================================================================
// RtRainDebris.hlsl — DXR Roof-Occluded Backlit Rain Streaks, Ground Splashes
// & Wind-Advected 3D Curved Leaves / Creased Fluttering Newspapers
//
// Compile target: dxc.exe -T cs_6_5 -O3 -E <Entry> (NO -enable-16bit-types)
// Entry points:
//   - RainSimAndCullCS    (0x67 roof-occluded rain + fog-independent direct sun/local/AirSH)
//   - RainTileBinCS       (16x16 screen-tile binning of streaks + splashes)
//   - RainCompositeCS     (Linear-HDR depth-tested capsule + splash composite, VBufferIntegrated.a only)
//   - DebrisSimAndEmitCS  (2K-8K 3D leaves & creased newspapers, 0x67 collision, RayVertex BLAS emit)
//   - DebrisTileBinCS     (16x16 screen-tile binning of projected 3D debris triangles)
//   - DebrisCompositeCS   (Depth-tested barycentric raster + procedural veins/print + exact IN_MV write)
// ============================================================================

#include "RtLightingAbi.h"

static const float kPi                 = 3.14159265359;
static const uint  kScreenTileSize     = 16u;
static const uint  kMaxRainPerTile     = 64u;
static const uint  kMaxDebrisPerTile   = 96u;
static const uint  kMaxRainSplashes    = 8192u;
static const uint  kMaxDebrisTris      = 24576u; // 4096 visible x 6 tris
static const uint  kSplashBitMask      = 0x80000000u;

// ----------------------------------------------------------------------------
// Constant Buffer & Structured Buffer Layouts (byte-exact match to RtVolumetrics.h)
// ----------------------------------------------------------------------------
struct RtAirAmbientVolumeDesc {
    float4 originAndInvCell;
    float4 extentAndValid;
    float4 envShL0;
    float4 envShL1R;
    float4 envShL1G;
    float4 envShL1B;
};

struct RtWorldLightGridDesc {
    float4 originAndInvCell;
    uint4  dimsAndMaxPerCell;
    uint4  flagsAndCount;
};

struct RtFluidGridDesc {
    float4 originCellAndValid;
    float4 heightAndStrength;
};

struct RtRainDropGpu {
    float3 pos;
    float  phase;
    float3 vel;
    uint   flags; // bit0=alive, bit1=roofOccluded, bits[8..31]=seed
};

struct RtRainVisibleGpu {
    float3 pos;
    float  depthCam;
    float3 tailPos;
    uint   packedColor; // RGBE8888 linear HDR
};

struct RtRainSplashGpu {
    float3 pos;
    float  age;     // [0..1], >=1 inactive
    float3 normal;
    uint   packedColor;
};

struct RtDebrisParticleGpu {
    float3 pos;
    float  scale;
    float3 prevPos;
    float  phase;
    float3 vel;
    uint   typeAndFlags; // bit0: 0=leaf, 1=newspaper; bit1: settled; bits[8..31]: seed
    float4 rotQuat;
    float4 prevRotQuat;
};

struct RtDebrisScreenTriGpu {
    float4 v0Curr;
    float4 v1Curr;
    float4 v2Curr;
    float2 v0PrevUv;
    float2 v1PrevUv;
    float2 v2PrevUv;
    float2 uv0;
    float2 uv1;
    float2 uv2;
    float4 prevLinZAndPad; // xyz = prev-frame linear cam depth (v0,v1,v2) for IN_MV dViewZ, w = 0
    uint   packedFrontColor;
    uint   packedBackColor;
    uint   typeAndSeed;
    float  facingSign;
};

cbuffer FrameParamsCb : register(b0, space0) {
    RtLightingFrameParams g_frame;
};

cbuffer HdriParamsCb : register(b1, space0) {
    HdriLightingParams g_hdri;
};

cbuffer RainDebrisParamsCb : register(b2, space0) {
    uint4                  g_countsAndFlags;       // x=rainCount, y=debrisCount, z=flags, w=maxVisibleRain
    float4                 g_rainBoxAndSpeed;      // x=boxHalfXY, y=boxMinZ, z=boxMaxZ, w=fallSpeed
    float4                 g_rainVisualAndPhase;   // x=streakLengthSec, y=streakWidthPx, z=gFwd, w=gBack
    float4                 g_rainColorAndIntensity;// rgb=tint, a=brightnessScale
    float4                 g_debrisBoxAndWind;     // x=boxHalfXY, y=boxHeight, z=gustTurbulence, w=leafToPaperRatio
    float4                 g_debrisSizeAndLift;    // x=leafSize, y=paperSize, z=liftWindThresh, w=settleDamping
    float4                 g_froxelDepthAndTiles;  // x=zNear, y=zFar, z=asfloat(tileW), w=asfloat(tileH)
    uint4                  g_froxelDimsAndDebris;  // x=froxelW, y=froxelH, z=froxelD, w=maxVisibleDebris
    RtAirAmbientVolumeDesc g_airAmbient;
    RtWorldLightGridDesc   g_lightGrid;
    RtFluidGridDesc        g_windFluidGrid;
};

// Flags in g_countsAndFlags.z
static const uint kRdFlagRainOn          = 1u << 0;
static const uint kRdFlagDebrisOn        = 1u << 1;
static const uint kRdFlagResetRain       = 1u << 2;
static const uint kRdFlagResetDebris     = 1u << 3;
static const uint kRdFlagParticleShadows = 1u << 4;
static const uint kRdFlagWindRefit       = 1u << 5;
static const uint kRdFlagWriteDebrisBlas = 1u << 6;
static const uint kRdFlagRaining         = 1u << 7;
static const uint kRdFlagFroxelValid     = 1u << 8;

// ----------------------------------------------------------------------------
// Space 0 SRVs, UAVs & Bindless SM 6.5 Tables
// ----------------------------------------------------------------------------
RaytracingAccelerationStructure     g_sceneTlas        : register(t0, space0);
StructuredBuffer<RayInstanceInfo>   g_instances        : register(t1, space0);
StructuredBuffer<RayMaterial>       g_materials        : register(t2, space0);
StructuredBuffer<UnifiedLight>      g_lights           : register(t3, space0);
StructuredBuffer<uint>              g_worldLightGrid    : register(t4, space0); // Flat stride-16: [count, id0..id14] (matches RtDirectLight)
Texture2D<uint>                     g_matMetaNg         : register(t5, space0); // Optional R32_UINT RT_MatMeta_Ng (reversed-Z viewmodel guard)
Texture3D<float4>                   g_airAmbientSh0    : register(t6, space0);
Texture3D<float4>                   g_airAmbientSh1    : register(t7, space0);
Texture3D<float4>                   g_airAmbientSh2    : register(t8, space0);
Texture2D<float4>                   g_windFluid        : register(t9, space0);
Texture2D<float>                    g_sceneDepth       : register(t10, space0);
Texture3D<float4>                   g_vbufIntegrated   : register(t11, space0);
StructuredBuffer<RtRainVisibleGpu>  g_rainVisibleIn    : register(t12, space0);
StructuredBuffer<RtRainSplashGpu>   g_rainSplashIn     : register(t13, space0);
StructuredBuffer<uint>              g_rainCounterIn    : register(t14, space0);
StructuredBuffer<uint>              g_rainTileCountIn  : register(t15, space0);
StructuredBuffer<uint>              g_rainTileListIn   : register(t16, space0);
StructuredBuffer<RtDebrisScreenTriGpu> g_debrisTriIn   : register(t17, space0);
StructuredBuffer<uint>              g_debrisCounterIn  : register(t18, space0);
StructuredBuffer<uint>              g_debrisTileCountIn: register(t19, space0);
StructuredBuffer<uint>              g_debrisTileListIn : register(t20, space0);

RWStructuredBuffer<RtRainDropGpu>       g_rwRainDrops      : register(u0, space0);
RWStructuredBuffer<RtRainVisibleGpu>    g_rwRainVisible    : register(u1, space0);
RWStructuredBuffer<RtRainSplashGpu>     g_rwRainSplashes   : register(u2, space0);
RWStructuredBuffer<uint>                g_rwCounters       : register(u3, space0); // Rain: [0]=visCount,[1]=splashCur | Debris: [0]=triCount,[1]=blasVertCount
RWStructuredBuffer<uint>                g_rwTileCounts     : register(u4, space0);
RWStructuredBuffer<uint>                g_rwTileLists      : register(u5, space0);
RWTexture2D<float4>                     g_ioCompositeHdr   : register(u6, space0);
RWTexture2D<float4>                     g_ioMotionVectors  : register(u7, space0); // R16G16_FLOAT (writes .xy) or RGBA16F (prevUv-currUv, dViewZ, 1.0)
RWStructuredBuffer<RtDebrisParticleGpu> g_rwDebrisParticles: register(u8, space0);
RWStructuredBuffer<RtDebrisScreenTriGpu>g_rwDebrisTris     : register(u9, space0);
RWStructuredBuffer<RayVertex>           g_rwDebrisBlasVerts: register(u10, space0);

Texture2D<float4>            g_bindlessTex[]     : register(t0, space1);
StructuredBuffer<RayVertex>  g_bindlessVerts[]   : register(t0, space2);
StructuredBuffer<uint>       g_bindlessIndices[] : register(t0, space3);
ByteAddressBuffer            g_bindlessTriMats[] : register(t0, space4);

SamplerState sLinearClamp : register(s0, space0);
SamplerState sLinearWrap  : register(s1, space0);
SamplerState sPointClamp  : register(s2, space0);

// ----------------------------------------------------------------------------
// Shared Math, RNG, RGBE Packing & Quaternion Helpers
// ----------------------------------------------------------------------------
uint WangHash(uint s) {
    s = (s ^ 61u) ^ (s >> 16u);
    s *= 9u;
    s = s ^ (s >> 4u);
    s *= 0x27d4eb2du;
    s = s ^ (s >> 15u);
    return s;
}

float Rand01(inout uint state) {
    state = WangHash(state);
    return float(state & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

uint PackHdrRgbe(float3 rgb) {
    rgb = all(isfinite(rgb)) ? max(rgb, 0.0) : float3(0.0, 0.0, 0.0);
    float peak = max(rgb.r, max(rgb.g, rgb.b));
    if (peak < 1e-12)
        return 0u;
    float expF = ceil(log2(peak));
    int   expI = clamp(int(expF) + 128, 1, 255);
    float scale = exp2(-float(expI - 128)) * 255.0;
    uint r = min(uint(rgb.r * scale + 0.5), 255u);
    uint g = min(uint(rgb.g * scale + 0.5), 255u);
    uint b = min(uint(rgb.b * scale + 0.5), 255u);
    return r | (g << 8u) | (b << 16u) | (uint(expI) << 24u);
}

float3 UnpackHdrRgbe(uint packed) {
    uint expI = (packed >> 24u) & 0xFFu;
    if (expI == 0u)
        return float3(0.0, 0.0, 0.0);
    float scale = exp2(float(int(expI) - 128)) * (1.0 / 255.0);
    return float3(float(packed & 0xFFu), float((packed >> 8u) & 0xFFu), float((packed >> 16u) & 0xFFu)) * scale;
}

float4 QuatMul(float4 a, float4 b) {
    return float4(
        a.w * b.xyz + b.w * a.xyz + cross(a.xyz, b.xyz),
        a.w * b.w - dot(a.xyz, b.xyz));
}

float3 QuatRotate(float4 q, float3 v) {
    float3 t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

float4 QuatFromAxisAngle(float3 axis, float angle) {
    float halfA = angle * 0.5;
    float s = sin(halfA);
    return float4(axis * s, cos(halfA));
}

float HenyeyGreenstein(float cosTheta, float g) {
    float g2 = g * g;
    float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4);
    return (1.0 - g2) / (4.0 * kPi * denom * sqrt(denom));
}

float RainMiePhase(float cosTheta) {
    float pFwd  = HenyeyGreenstein(cosTheta, clamp(g_rainVisualAndPhase.z, -0.95, 0.95));
    float pBack = HenyeyGreenstein(cosTheta, clamp(g_rainVisualAndPhase.w, -0.95, 0.95));
    return lerp(pBack, pFwd, 0.85);
}

float LinearDepthToFroxelW(float linearDepth) {
    float zNear = max(g_froxelDepthAndTiles.x, 1.0);
    float zFar  = max(g_froxelDepthAndTiles.y, zNear + 1.0);
    float d     = clamp(linearDepth, zNear, zFar);
    return log2(d / zNear) / max(log2(zFar / zNear), 1e-5);
}

float4 SampleFroxelIntegrated(float2 uv, float linearDepth) {
    // When Froxels were 0-ms skipped this frame (Fog OFF), return neutral zero scatter + 1.0 transmittance
    // instead of sampling dummyTex3D (0,0,0,0) which would zero out lit leaves/rain into black silhouettes!
    if ((g_countsAndFlags.z & kRdFlagFroxelValid) == 0u)
        return float4(0.0, 0.0, 0.0, 1.0);
    float w = LinearDepthToFroxelW(linearDepth);
    return g_vbufIntegrated.SampleLevel(sLinearClamp, float3(uv, w), 0.0);
}

bool IsSkyDepth(float rawDepth) {
    float minD = g_frame.depthParams.x;
    float span = g_frame.depthParams.y;
    bool rev   = g_frame.depthParams.z > 0.5;
    return rev ? (rawDepth <= minD + 1e-6) : (rawDepth >= minD + span - 1e-6);
}

float SceneLinearCamDepth(uint2 px, float2 uv) {
    // CS2 reversed-Z viewmodels live in [0, 0.1]; return 0.0 so rain/debris never draw over held weapons
    if ((g_matMetaNg.Load(int3(px, 0)) & RT_GBUF_FLAG_VIEWMODEL) != 0u)
        return 0.0;
    float rawD = g_sceneDepth.Load(int3(px, 0));
    float zFar = g_froxelDepthAndTiles.y;
    if (IsSkyDepth(rawD))
        return zFar;
    float minD  = g_frame.depthParams.x;
    float span  = max(g_frame.depthParams.y, 1e-6);
    float2 ndc  = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float normZ = (rawD - minD) / span;
    float4 h    = mul(g_frame.invViewProj, float4(ndc, normZ, 1.0));
    if (abs(h.w) <= 1e-8)
        return zFar;
    float3 wp = h.xyz / h.w;
    if (!all(isfinite(wp)))
        return zFar;
    return max(dot(wp - g_frame.cameraPosAndTime.xyz, g_frame.cameraForwardAndFov.xyz), 0.0);
}

// ----------------------------------------------------------------------------
// #50 Air Ambient L1 SH Consumer (Never touches surface-only SHaRC hash!)
// ----------------------------------------------------------------------------
float3 SampleAirAmbientL1SH(float3 worldPos, float3 dir) {
    float3 d = normalize(dir);
    float4 shBasis = float4(1.0, d.y, d.z, d.x);
    float3 fallback = max(float3(
        dot(float4(g_airAmbient.envShL0.r, g_airAmbient.envShL1R.xyz), shBasis),
        dot(float4(g_airAmbient.envShL0.g, g_airAmbient.envShL1G.xyz), shBasis),
        dot(float4(g_airAmbient.envShL0.b, g_airAmbient.envShL1B.xyz), shBasis)), 0.0);
    if (dot(g_airAmbient.envShL0.rgb, float3(1.0, 1.0, 1.0)) < 1e-5) {
        float expScale = max(g_hdri.skyTintAndExposure.a, 0.25);
        float3 skyTint = max(g_hdri.skyTintAndExposure.rgb, float3(0.15, 0.15, 0.15)) * expScale;
        fallback = float3(0.55, 0.62, 0.74) * skyTint * (kPi * 0.55);
    }

    if (g_airAmbient.extentAndValid.w < 0.5)
        return fallback;

    float3 uvw = (worldPos - g_airAmbient.originAndInvCell.xyz) / max(g_airAmbient.extentAndValid.xyz, float3(1.0, 1.0, 1.0));
    float3 edge = min(uvw, 1.0 - uvw);
    float blend = smoothstep(0.0, 0.08, min(edge.x, min(edge.y, edge.z)));
    if (blend <= 1e-4)
        return fallback;

    float3 cUvw = saturate(uvw);
    float4 shR = g_airAmbientSh0.SampleLevel(sLinearClamp, cUvw, 0.0);
    float4 shG = g_airAmbientSh1.SampleLevel(sLinearClamp, cUvw, 0.0);
    float4 shB = g_airAmbientSh2.SampleLevel(sLinearClamp, cUvw, 0.0);
    float4 shSoft = float4(1.0, d.y * 0.7, d.z * 0.7, d.x * 0.7);
    float3 volIr = max(float3(dot(shR, shSoft), dot(shG, shSoft), dot(shB, shSoft)), 0.0);
    return lerp(fallback, volIr, blend);
}

// ----------------------------------------------------------------------------
// SM 6.5 Bindless Cutout Alpha + DXR Roof/Collision/Shadow Queries (#48/#52)
// ----------------------------------------------------------------------------
float ApplyAddressMode(float u, uint mode) {
    if (mode == 1u) {
        float t = frac(u * 0.5) * 2.0;
        return t > 1.0 ? 2.0 - t : t;
    }
    if (mode == 2u) return saturate(u);
    return frac(u);
}

float SampleBindlessCutoutAlpha(RayInstanceInfo inst, uint primIdx, float2 bary, out RayMaterial outMat) {
    uint matId = inst.uniformMatId;
    if (inst.triMatSrvIdx != RT_INVALID_INDEX) {
        matId = RtLoadTriMaterialId(g_bindlessTriMats[NonUniformResourceIndex(inst.triMatSrvIdx)], primIdx);
    }
    matId = min(matId, max(g_frame.sceneCounts.y, 1u) - 1u);
    outMat = g_materials[matId];

    uint albedoIdx = RtUnpackLo16(outMat.albedo_normalTex);
    if (albedoIdx == RT_INVALID_TEX16 || inst.vbSrvIdx == RT_INVALID_INDEX)
        return 1.0;

    uint i0, i1, i2;
    if ((inst.flags & RT_INST_FLAG_INDEXED) != 0u && inst.ibSrvIdx != RT_INVALID_INDEX) {
        uint baseIdx = primIdx * 3u;
        i0 = g_bindlessIndices[NonUniformResourceIndex(inst.ibSrvIdx)][baseIdx + 0u] + inst.vertexOffset;
        i1 = g_bindlessIndices[NonUniformResourceIndex(inst.ibSrvIdx)][baseIdx + 1u] + inst.vertexOffset;
        i2 = g_bindlessIndices[NonUniformResourceIndex(inst.ibSrvIdx)][baseIdx + 2u] + inst.vertexOffset;
    } else {
        uint baseV = primIdx * 3u + inst.vertexOffset;
        i0 = baseV + 0u;
        i1 = baseV + 1u;
        i2 = baseV + 2u;
    }

    float2 uv0 = g_bindlessVerts[NonUniformResourceIndex(inst.vbSrvIdx)][i0].uv;
    float2 uv1 = g_bindlessVerts[NonUniformResourceIndex(inst.vbSrvIdx)][i1].uv;
    float2 uv2 = g_bindlessVerts[NonUniformResourceIndex(inst.vbSrvIdx)][i2].uv;
    float2 uv  = uv0 * (1.0 - bary.x - bary.y) + uv1 * bary.x + uv2 * bary.y;
    uv.x = ApplyAddressMode(uv.x, RtMatAddrU(outMat));
    uv.y = ApplyAddressMode(uv.y, RtMatAddrV(outMat));

    return g_bindlessTex[NonUniformResourceIndex(albedoIdx)].SampleLevel(sLinearClamp, uv, 0.0).a;
}

// Solid/roof/glass/door/canopy collision query using RT_TRACE_RAIN_ROOF (0x67):
// MASK_STATIC_OPAQUE | CUTOUT_FOLIAGE | DYNAMIC_ACTORS | STAINED_GLASS | CLEAR_GLASS_WATER.
bool TraceRoofOrCollisionRay(float3 origin, float3 dir, float tMin, float tMax, out float outHitT, out float3 outHitNormal) {
    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = tMin;
    ray.TMax      = tMax;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_sceneTlas, RAY_FLAG_NONE, RT_TRACE_RAIN_ROOF, ray);

    uint maxSteps = 16u;
    while (q.Proceed() && maxSteps > 0u) {
        --maxSteps;
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
            continue;
        uint instId = q.CandidateInstanceID();
        if (instId >= g_frame.sceneCounts.x) {
            q.CommitNonOpaqueTriangleHit();
            continue;
        }
        RayInstanceInfo inst = g_instances[instId];
        // Stained & clear glass roofs always block rain & debris!
        if ((inst.flags & (RT_INST_FLAG_STAINED_GLASS | RT_INST_FLAG_CLEAR_GLASS)) != 0u) {
            q.CommitNonOpaqueTriangleHit();
            continue;
        }
        // Alpha-test cutout foliage so rain filters naturally through sparse leaf gaps
        RayMaterial mat;
        float alpha = SampleBindlessCutoutAlpha(inst, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), mat);
        float cutoff = mat.albedoTint.w > 0.0 ? mat.albedoTint.w : 0.5;
        // Window panes let light through, not rain.
        if (cutoff >= RT_MAT_CUTOFF_LIGHT_PANE || alpha >= cutoff) {
            q.CommitNonOpaqueTriangleHit();
        }
    }

    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        outHitT = q.CommittedRayT();
        // Recover geometric normal from committed triangle if accessible, else face opposite the ray
        outHitNormal = normalize(-dir);
        uint instId = q.CommittedInstanceID();
        if (instId < g_frame.sceneCounts.x) {
            RayInstanceInfo inst = g_instances[instId];
            if (inst.vbSrvIdx != RT_INVALID_INDEX) {
                uint primIdx = q.CommittedPrimitiveIndex();
                uint i0, i1, i2;
                if ((inst.flags & RT_INST_FLAG_INDEXED) != 0u && inst.ibSrvIdx != RT_INVALID_INDEX) {
                    uint baseIdx = primIdx * 3u;
                    i0 = g_bindlessIndices[NonUniformResourceIndex(inst.ibSrvIdx)][baseIdx + 0u] + inst.vertexOffset;
                    i1 = g_bindlessIndices[NonUniformResourceIndex(inst.ibSrvIdx)][baseIdx + 1u] + inst.vertexOffset;
                    i2 = g_bindlessIndices[NonUniformResourceIndex(inst.ibSrvIdx)][baseIdx + 2u] + inst.vertexOffset;
                } else {
                    uint baseV = primIdx * 3u + inst.vertexOffset;
                    i0 = baseV; i1 = baseV + 1u; i2 = baseV + 2u;
                }
                float3 p0 = g_bindlessVerts[NonUniformResourceIndex(inst.vbSrvIdx)][i0].pos;
                float3 p1 = g_bindlessVerts[NonUniformResourceIndex(inst.vbSrvIdx)][i1].pos;
                float3 p2 = g_bindlessVerts[NonUniformResourceIndex(inst.vbSrvIdx)][i2].pos;
                float3 nObj = cross(p1 - p0, p2 - p0);
                // Transform object-space triangle normal to world space for dynamic doors/actors (0x04)
                float3 n = mul((float3x3)q.CommittedObjectToWorld3x4(), nObj);
                float lenSq = dot(n, n);
                if (lenSq > 1e-10) {
                    n *= rsqrt(lenSq);
                    if (dot(n, dir) > 0.0) n = -n;
                    outHitNormal = n;
                }
            }
        }
        return true;
    }

    outHitT = tMax;
    outHitNormal = float3(0.0, 0.0, 1.0);
    return false;
}

float3 TraceDirectShadowRay(float3 origin, float3 dir, float tMin, float tMax, uint traceMask, bool allowParticles) {
    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = tMin;
    ray.TMax      = tMax;

    float3 trans = float3(1.0, 1.0, 1.0);
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_sceneTlas, RAY_FLAG_NONE, traceMask, ray);

    uint maxSteps = 20u;
    while (q.Proceed() && maxSteps > 0u) {
        --maxSteps;
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
            continue;
        uint instId = q.CandidateInstanceID();
        if (instId >= g_frame.sceneCounts.x)
            continue;
        RayInstanceInfo inst = g_instances[instId];
        if ((inst.flags & RT_INST_FLAG_EMISSIVE_ONLY) != 0u)
            continue;
        if ((inst.flags & RT_INST_FLAG_PARTICLE_SMOKE) != 0u) {
            if (!allowParticles) continue;
            RayMaterial pMat;
            float a = SampleBindlessCutoutAlpha(inst, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), pMat);
            trans *= saturate(1.0 - a * 0.65);
            continue;
        }
        if ((inst.flags & RT_INST_FLAG_STAINED_GLASS) != 0u) {
            RayMaterial gMat;
            float a = SampleBindlessCutoutAlpha(inst, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), gMat);
            trans *= lerp(float3(1.0, 1.0, 1.0), gMat.albedoTint.rgb, saturate(a * max(gMat.translucency, 0.5)));
            continue;
        }
        RayMaterial cMat;
        float alpha = SampleBindlessCutoutAlpha(inst, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), cMat);
        float cutoff = cMat.albedoTint.w > 0.0 ? cMat.albedoTint.w : 0.5;
        if (alpha >= cutoff) {
            q.CommitNonOpaqueTriangleHit();
            return float3(0.0, 0.0, 0.0);
        }
    }
    return (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? float3(0.0, 0.0, 0.0) : trans;
}

float3 EvalLocalLightsDirectRIS(float3 worldPos, float3 viewDir, bool useRainPhase, uint traceMask, bool allowParticles, inout uint rng) {
    uint totalLights = min(g_frame.modeAndFlags.w, 2048u);
    if (totalLights == 0u)
        return float3(0.0, 0.0, 0.0);

    uint cellBase   = 0u;
    uint cellCount  = 0u;
    bool useGrid = (g_lightGrid.flagsAndCount.x != 0u) && (g_lightGrid.originAndInvCell.w > 0.0);
    if (useGrid) {
        int3 cI   = int3(floor((worldPos - g_lightGrid.originAndInvCell.xyz) * g_lightGrid.originAndInvCell.w));
        int3 dims = int3(g_lightGrid.dimsAndMaxPerCell.xyz);
        if (any(cI < 0) || any(cI >= dims))
            return float3(0.0, 0.0, 0.0);
        uint flatIdx    = (uint(cI.z) * uint(dims.y) + uint(cI.y)) * uint(dims.x) + uint(cI.x);
        uint cellStride = max(g_lightGrid.dimsAndMaxPerCell.w, 16u);
        cellBase        = flatIdx * cellStride;
        cellCount       = min(g_worldLightGrid[cellBase], cellStride - 1u);
        if (cellCount == 0u)
            return float3(0.0, 0.0, 0.0);
    } else {
        cellCount = min(totalLights, 24u);
    }

    float wSum = 0.0, wChosen = 0.0;
    float3 radChosen = float3(0.0, 0.0, 0.0);
    float3 dirChosen = float3(0.0, 0.0, 1.0);
    float  distChosen = 0.0;
    bool   shadowChosen = false;

    for (uint i = 0u; i < cellCount; ++i) {
        uint idx = useGrid ? g_worldLightGrid[cellBase + 1u + i] : i;
        if (idx >= totalLights) continue;
        UnifiedLight L = g_lights[idx];
        uint typeFlags = asuint(L.posAndType.w);
        if ((typeFlags & RT_LIGHT_FLAG_INDIRECT_ONLY) != 0u) continue;
        uint lType = typeFlags & 0xFFu;
        float maxRange = max(L.colorAndRange.a, 1.0);

        float3 targetPos = L.posAndType.xyz;
        if (lType == RT_LIGHT_TYPE_RECT_AREA || lType == RT_LIGHT_TYPE_EMISSIVE_CARD) {
            float3 fwd   = normalize(L.dirAndConeOrW.xyz);
            float3 right = normalize(L.rightAndInnerOrH.xyz);
            float3 up    = normalize(cross(fwd, right));
            float3 rel   = worldPos - L.posAndType.xyz;
            targetPos = L.posAndType.xyz
                      + right * clamp(dot(rel, right), -L.dirAndConeOrW.w, L.dirAndConeOrW.w)
                      + up    * clamp(dot(rel, up), -L.rightAndInnerOrH.w, L.rightAndInnerOrH.w);
        }

        float3 delta = targetPos - worldPos;
        float distSq = dot(delta, delta);
        float dist   = sqrt(max(distSq, 1e-4));
        if (dist >= maxRange) continue;

        float3 toL = delta / dist;
        float ratio2 = (dist / maxRange); ratio2 *= ratio2;
        float win = saturate(1.0 - ratio2 * ratio2); win *= win;
        float atten;
        if (lType == RT_LIGHT_TYPE_RECT_AREA || lType == RT_LIGHT_TYPE_EMISSIVE_CARD) {
            float area = 4.0 * max(L.dirAndConeOrW.w, 1.0) * max(L.rightAndInnerOrH.w, 1.0);
            atten = win * min(area / max(distSq + area * 0.25 + 256.0, 64.0), 2.0 * kPi);
        } else {
            float rad = (lType == RT_LIGHT_TYPE_POINT || lType == RT_LIGHT_TYPE_SPHERE_AREA)
                      ? clamp(L.dirAndConeOrW.w, 1.0, 256.0) : 16.0;
            float rad2 = rad * rad;
            atten = win * (rad2 / max(distSq + rad2 + 256.0, 64.0));
        }

        if (lType == RT_LIGHT_TYPE_SPOT) {
            float cosA = dot(-toL, normalize(L.dirAndConeOrW.xyz));
            atten *= smoothstep(L.dirAndConeOrW.w, max(L.rightAndInnerOrH.w, L.dirAndConeOrW.w + 1e-4), cosA);
        } else if (lType == RT_LIGHT_TYPE_RECT_AREA || lType == RT_LIGHT_TYPE_EMISSIVE_CARD) {
            float f = dot(-toL, normalize(L.dirAndConeOrW.xyz));
            atten *= ((typeFlags & RT_LIGHT_FLAG_TWO_SIDED) != 0u) ? abs(f) : saturate(f);
        }

        float phase = useRainPhase ? (HenyeyGreenstein(dot(viewDir, toL), 0.74) * 2.8 + 0.16) : (1.0 / kPi);
        float3 contrib = L.colorAndRange.rgb * atten * phase;
        float w = dot(contrib, float3(0.2126, 0.7152, 0.0722));
        if (w <= 1e-6) continue;
        wSum += w;
        if (Rand01(rng) * wSum <= w) {
            wChosen = w;
            radChosen = contrib;
            dirChosen = toL;
            distChosen = dist;
            shadowChosen = (typeFlags & RT_LIGHT_FLAG_CASTS_SHADOW) != 0u;
        }
    }

    if (wChosen <= 1e-6)
        return float3(0.0, 0.0, 0.0);

    float3 vis = float3(1.0, 1.0, 1.0);
    if (shadowChosen && distChosen > 12.0) {
        vis = TraceDirectShadowRay(worldPos, dirChosen, 1.0, max(distChosen - 12.0, 1.0), traceMask, allowParticles);
    }
    return radChosen * vis * (wSum / wChosen);
}

float3 SampleWindVelocityAt(float3 worldPos) {
    float3 rawDir = g_frame.windAndStrength.xyz;
    float  rawStr = max(g_frame.windAndStrength.w, 0.0);
    float3 baseWind;
    if (dot(rawDir, rawDir) > 1e-4 && rawStr > 1e-3) {
        baseWind = normalize(rawDir) * (rawStr * 190.0);
    } else {
        // Prevailing cinematic storm crosswind with gust waves so rain & debris always slant
        // naturally (~15-24 deg diagonal) even on CS2 maps without a live wind entity!
        float t = g_frame.cameraPosAndTime.w;
        float gust = 0.85 + 0.35 * sin(t * 0.75 + dot(worldPos.xy, float2(0.0026, -0.0018)));
        float3 stormDir = normalize(float3(0.74, 0.67, 0.0));
        baseWind = stormDir * (195.0 * gust);
    }
    if (g_windFluidGrid.heightAndStrength.w > 0.5) {
        float2 wUv = (worldPos.xy - g_windFluidGrid.originCellAndValid.xy) * g_windFluidGrid.originCellAndValid.zw;
        if (all(wUv >= 0.0) && all(wUv <= 1.0)) {
            float4 wf = g_windFluid.SampleLevel(sLinearClamp, wUv, 0.0);
            baseWind.xy += wf.xy * 180.0;
            baseWind.z  += (wf.z - 0.5) * 40.0;
        }
    }
    return baseWind;
}

// ============================================================================
// ENTRY 1: RainSimAndCullCS
// Simulates toroidal camera-attached rain, roof-culls via RT_TRACE_RAIN_ROOF (0x67),
// spawns ground splashes, and evaluates FOG-DENSITY-INDEPENDENT direct lighting!
// ============================================================================
[numthreads(64, 1, 1)]
void RainSimAndCullCS(uint3 dtid : SV_DispatchThreadID) {
    uint idx = dtid.x;
    uint rainCount = g_countsAndFlags.x;
    float dt = clamp(g_frame.prevCameraPosAndDt.w, 0.0, 0.1);

    // Clear 16x16 screen tile counts in-place (zero extra PSO/pass!)
    uint tileTotal = asuint(g_froxelDepthAndTiles.z) * asuint(g_froxelDepthAndTiles.w);
    if (idx < tileTotal) {
        g_rwTileCounts[idx] = 0u;
    }

    // Advance ground splash ring ages on the first kMaxRainSplashes threads
    if (idx < kMaxRainSplashes) {
        RtRainSplashGpu sp = g_rwRainSplashes[idx];
        if ((g_countsAndFlags.z & kRdFlagResetRain) != 0u) {
            sp.age = 2.0;
            g_rwRainSplashes[idx] = sp;
        } else if (sp.age < 1.0) {
            sp.age += dt * 4.5;
            g_rwRainSplashes[idx] = sp;
        }
    }

    if (idx >= rainCount || (g_countsAndFlags.z & kRdFlagRainOn) == 0u)
        return;

    float3 camPos   = g_frame.cameraPosAndTime.xyz;
    float3 camFwdXY = normalize(float3(g_frame.cameraForwardAndFov.xy, 0.0) + float3(1e-4, 0.0, 0.0));
    float3 boxCenter = camPos + camFwdXY * 140.0;
    float  boxHalf  = max(g_rainBoxAndSpeed.x, 128.0);
    float  boxMinZ  = g_rainBoxAndSpeed.y;
    float  boxMaxZ  = max(g_rainBoxAndSpeed.z, boxMinZ + 128.0);
    float  boxSpanZ = boxMaxZ - boxMinZ;
    float  fallSpd  = max(g_rainBoxAndSpeed.w, 120.0);

    RtRainDropGpu drop = g_rwRainDrops[idx];
    uint seed = WangHash(idx * 1664525u + 1013904223u);

    if ((g_countsAndFlags.z & kRdFlagResetRain) != 0u || (drop.flags & 1u) == 0u) {
        float3 r = float3(Rand01(seed), Rand01(seed), Rand01(seed));
        drop.pos = boxCenter + float3((r.x * 2.0 - 1.0) * boxHalf, (r.y * 2.0 - 1.0) * boxHalf, boxMinZ + r.z * boxSpanZ);
        drop.phase = Rand01(seed);
        drop.vel = float3(0.0, 0.0, -fallSpd);
        drop.flags = 1u | ((seed & 0x00FFFFFFu) << 8u);
    }

    float3 prevPos = drop.pos;
    float3 windVel = SampleWindVelocityAt(drop.pos);
    float  speedVar = 0.84 + 0.34 * drop.phase;
    // Per-drop micro-turbulence breaks robotic parallel lines while keeping cohesive storm slant
    float3 microTurb = float3(sin(drop.phase * 19.3 + g_frame.cameraPosAndTime.w * 2.1),
                              cos(drop.phase * 23.7 - g_frame.cameraPosAndTime.w * 1.7), 0.0) * 26.0;
    float3 vel = float3(windVel.x + microTurb.x, windVel.y + microTurb.y, -fallSpd * speedVar + windVel.z * 0.25);
    drop.vel = vel;
    drop.pos += vel * dt;

    // Toroidal wrap around forward-biased camera volume
    float3 rel = drop.pos - boxCenter;
    float boxSpanXY = boxHalf * 2.0;
    bool wrapped = false;
    if (rel.x < -boxHalf || rel.x > boxHalf) { rel.x = frac((rel.x + boxHalf) / boxSpanXY) * boxSpanXY - boxHalf; wrapped = true; }
    if (rel.y < -boxHalf || rel.y > boxHalf) { rel.y = frac((rel.y + boxHalf) / boxSpanXY) * boxSpanXY - boxHalf; wrapped = true; }
    if (rel.z < boxMinZ  || rel.z > boxMaxZ) { rel.z = frac((rel.z - boxMinZ) / boxSpanZ) * boxSpanZ + boxMinZ; wrapped = true; }
    drop.pos = boxCenter + rel;
    g_rwRainDrops[idx] = drop;

    // Frustum cull before tracing DXR rays
    float4 clip = mul(g_frame.viewProj, float4(drop.pos, 1.0));
    if (clip.w <= 8.0)
        return;
    float2 ndc = clip.xy / clip.w;
    if (any(abs(ndc) > 1.12))
        return;

    float linDepth = dot(drop.pos - camPos, g_frame.cameraForwardAndFov.xyz);
    if (linDepth < 14.0 || linDepth > g_froxelDepthAndTiles.y)
        return;

    // 1. Upwind Roof-Occlusion RayQuery (RT_TRACE_RAIN_ROOF = 0x67):
    // Includes static world, cutout foliage, dynamic doors/props, stained & clear glass skylights!
    float3 upwindDir = normalize(-vel);
    float roofHitT;
    float3 roofHitN;
    if (TraceRoofOrCollisionRay(drop.pos, upwindDir, 1.0, 2048.0, roofHitT, roofHitN)) {
        drop.flags |= 2u;
        g_rwRainDrops[idx] = drop;
        return; // Strictly dry indoors / under overhangs / under glass skylights!
    }
    drop.flags &= ~2u;

    // 2. Fog-Density-Independent Direct Lighting (#52 fix: NEVER samples VBufferScatter!)
    // Water droplets combine sharp forward Mie backlighting + grazing refractive sun glint,
    // making drops passing through sun shafts & bright doorways gleam gold/white while shadow alley drops stay subtle.
    bool allowParticles = (g_countsAndFlags.z & kRdFlagParticleShadows) != 0u;
    uint shadowMask     = allowParticles ? RT_TRACE_WORLD_SHADOW : RT_TRACE_WORLD_SHADOW_NO_FX;
    float3 viewDir      = normalize(drop.pos - camPos);
    float3 sunDir       = normalize(g_hdri.sunDirAndRadius.xyz);

    float3 sunVis    = TraceDirectShadowRay(drop.pos, sunDir, 0.5, 14000.0, shadowMask, allowParticles);
    float  sunGlint  = RainMiePhase(dot(viewDir, sunDir)) * 2.0 + 0.18;
    float3 sunLight  = g_hdri.sunColorAndSolidAngle.rgb * sunVis * sunGlint;

    uint rng = WangHash(idx + g_frame.renderDims.z * 747796405u);
    float3 localLight = EvalLocalLightsDirectRIS(drop.pos, viewDir, true, shadowMask, allowParticles, rng) * 2.2;
    float3 airLight   = SampleAirAmbientL1SH(drop.pos, -viewDir) * (0.34 / kPi);

    float3 dropHdr = (sunLight + localLight + airLight) * g_rainColorAndIntensity.rgb * g_rainColorAndIntensity.a;

    // 3. Optional Ground Splash Spawning on near-camera uncovered drops
    if (!wrapped && dt > 1e-5 && linDepth < 900.0) {
        float3 stepVec = drop.pos - prevPos;
        float stepLen = length(stepVec);
        if (stepLen > 0.5 && stepLen < 96.0) {
            float hitT;
            float3 hitN;
            if (TraceRoofOrCollisionRay(prevPos, stepVec / stepLen, 0.1, stepLen, hitT, hitN) && hitN.z > 0.45) {
                uint spSlot;
                InterlockedAdd(g_rwCounters[1], 1u, spSlot);
                spSlot %= kMaxRainSplashes;
                RtRainSplashGpu sp;
                sp.pos         = prevPos + (stepVec / stepLen) * hitT + hitN * 0.4;
                sp.age         = 0.0;
                sp.normal      = hitN;
                sp.packedColor = PackHdrRgbe(dropHdr * 1.15);
                g_rwRainSplashes[spSlot] = sp;
            }
        }
    }

    // Compact into visible backlit raindrop buffer
    uint outIdx;
    InterlockedAdd(g_rwCounters[0], 1u, outIdx);
    if (outIdx >= g_countsAndFlags.w)
        return;

    RtRainVisibleGpu vis;
    vis.pos         = drop.pos;
    vis.depthCam    = linDepth;
    vis.tailPos     = drop.pos - vel * g_rainVisualAndPhase.x;
    vis.packedColor = PackHdrRgbe(dropHdr);
    g_rwRainVisible[outIdx] = vis;
}

// ============================================================================
// ENTRY 2: RainTileBinCS
// Bins visible rain streaks and active ground splashes into 16x16 screen tiles
// ============================================================================
[numthreads(64, 1, 1)]
void RainTileBinCS(uint3 dtid : SV_DispatchThreadID) {
    uint visCount   = min(g_rainCounterIn[0], g_countsAndFlags.w);
    uint totalItems = visCount + kMaxRainSplashes;
    uint idx        = dtid.x;
    if (idx >= totalItems)
        return;

    uint2 renderDims = g_frame.renderDims.xy;
    uint  tileW      = asuint(g_froxelDepthAndTiles.z);
    uint  tileH      = asuint(g_froxelDepthAndTiles.w);

    float2 pxMin, pxMax;
    uint   payload;

    if (idx < visCount) {
        RtRainVisibleGpu r = g_rainVisibleIn[idx];
        float4 c0 = mul(g_frame.viewProj, float4(r.pos, 1.0));
        float4 c1 = mul(g_frame.viewProj, float4(r.tailPos, 1.0));
        if (c0.w <= 1.0 || c1.w <= 1.0)
            return;
        float2 p0 = (float2(c0.x / c0.w * 0.5 + 0.5, 0.5 - c0.y / c0.w * 0.5)) * float2(renderDims);
        float2 p1 = (float2(c1.x / c1.w * 0.5 + 0.5, 0.5 - c1.y / c1.w * 0.5)) * float2(renderDims);
        float pad = max(g_rainVisualAndPhase.y * 1.5, 2.0);
        pxMin = min(p0, p1) - pad;
        pxMax = max(p0, p1) + pad;
        payload = idx;
    } else {
        uint spIdx = idx - visCount;
        RtRainSplashGpu sp = g_rainSplashIn[spIdx];
        if (sp.age >= 1.0)
            return;
        float4 c = mul(g_frame.viewProj, float4(sp.pos, 1.0));
        if (c.w <= 4.0)
            return;
        float2 p = float2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5) * float2(renderDims);
        float radPx = clamp(240.0 / c.w * (0.4 + 0.6 * sp.age), 2.0, 20.0);
        pxMin = p - radPx;
        pxMax = p + radPx;
        payload = spIdx | kSplashBitMask;
    }

    if (pxMax.x < 0.0 || pxMax.y < 0.0 || pxMin.x >= float(renderDims.x) || pxMin.y >= float(renderDims.y))
        return;

    int2 tMin = clamp(int2(floor(pxMin / float(kScreenTileSize))), int2(0, 0), int2(int(tileW) - 1, int(tileH) - 1));
    int2 tMax = clamp(int2(floor(pxMax / float(kScreenTileSize))), int2(0, 0), int2(int(tileW) - 1, int(tileH) - 1));

    // Guard pathological huge near-lens streaks from flooding >8x8 tiles
    tMax = min(tMax, tMin + int2(7, 7));

    for (int ty = tMin.y; ty <= tMax.y; ++ty) {
        for (int tx = tMin.x; tx <= tMax.x; ++tx) {
            uint tileIdx = uint(ty) * tileW + uint(tx);
            uint slot;
            InterlockedAdd(g_rwTileCounts[tileIdx], 1u, slot);
            if (slot < kMaxRainPerTile) {
                g_rwTileLists[tileIdx * kMaxRainPerTile + slot] = payload;
            }
        }
    }
}

// ============================================================================
// ENTRY 3: RainCompositeCS
// Depth-tested Linear-HDR backlit rain streaks + ground splashes,
// reading VBufferIntegrated.a STRICTLY for aerial transmittance attenuation!
// ============================================================================
[numthreads(8, 8, 1)]
void RainCompositeCS(uint3 dtid : SV_DispatchThreadID) {
    uint2 renderDims = g_frame.renderDims.xy;
    if (any(dtid.xy >= renderDims))
        return;

    uint  tileW   = asuint(g_froxelDepthAndTiles.z);
    uint2 tileXY  = dtid.xy / kScreenTileSize;
    uint  tileIdx = tileXY.y * tileW + tileXY.x;
    uint  count   = min(g_rainTileCountIn[tileIdx], kMaxRainPerTile);
    if (count == 0u)
        return;

    float2 pxF = float2(dtid.xy) + 0.5;
    float2 uv  = pxF / float2(renderDims);
    float  sceneLinZ = SceneLinearCamDepth(dtid.xy, uv);
    float  halfW = max(g_rainVisualAndPhase.y * 0.5, 0.55);

    float3 accumRain = float3(0.0, 0.0, 0.0);

    for (uint i = 0u; i < count; ++i) {
        uint payload = g_rainTileListIn[tileIdx * kMaxRainPerTile + i];
        if ((payload & kSplashBitMask) == 0u) {
            RtRainVisibleGpu r = g_rainVisibleIn[payload];
            if (r.depthCam >= sceneLinZ)
                continue;

            float4 c0 = mul(g_frame.viewProj, float4(r.pos, 1.0));
            float4 c1 = mul(g_frame.viewProj, float4(r.tailPos, 1.0));
            if (c0.w <= 1.0 || c1.w <= 1.0)
                continue;

            float2 p0 = float2(c0.x / c0.w * 0.5 + 0.5, 0.5 - c0.y / c0.w * 0.5) * float2(renderDims);
            float2 p1 = float2(c1.x / c1.w * 0.5 + 0.5, 0.5 - c1.y / c1.w * 0.5) * float2(renderDims);

            float2 seg = p1 - p0;
            float segLenSq = max(dot(seg, seg), 1e-4);
            float tSeg = saturate(dot(pxF - p0, seg) / segLenSq);
            float distPx = length(pxF - (p0 + seg * tSeg));

            // Crisp refractive core + soft anti-aliased edge tapering toward the tail
            float distScale = lerp(1.25, 0.65, saturate(r.depthCam / 520.0));
            float wDrop = halfW * distScale;
            float edge = smoothstep(wDrop + 0.90, wDrop * 0.12, distPx);
            if (edge <= 1e-4)
                continue;
            float core = edge * (0.55 + 0.75 * edge);
            float headTap = (1.0 - tSeg * 0.72) * smoothstep(0.0, 0.12, tSeg + 0.05);
            float distFade = saturate(1.0 - r.depthCam / max(g_rainBoxAndSpeed.x * 1.45, 256.0));
            float trans = SampleFroxelIntegrated(uv, r.depthCam).a; // Attenuation ONLY!
            accumRain += UnpackHdrRgbe(r.packedColor) * (core * headTap * distFade * trans * 0.24);
        } else {
            uint spIdx = payload & ~kSplashBitMask;
            RtRainSplashGpu sp = g_rainSplashIn[spIdx];
            if (sp.age >= 1.0)
                continue;
            float linZ = dot(sp.pos - g_frame.cameraPosAndTime.xyz, g_frame.cameraForwardAndFov.xyz);
            if (linZ <= 4.0 || linZ >= sceneLinZ + 4.0)
                continue;
            float4 c = mul(g_frame.viewProj, float4(sp.pos, 1.0));
            if (c.w <= 4.0) continue;
            float2 p = float2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5) * float2(renderDims);
            float radPx = clamp(240.0 / c.w * (0.35 + 0.65 * sp.age), 2.0, 18.0);
            // Perspective-foreshortened ground ring
            float2 d = pxF - p;
            d.y *= 1.85;
            float rDist = length(d);
            float ring = exp(-pow((rDist - radPx * 0.75) / max(radPx * 0.18, 0.7), 2.0));
            float fade = (1.0 - sp.age) * (1.0 - sp.age);
            float trans = SampleFroxelIntegrated(uv, linZ).a;
            accumRain += UnpackHdrRgbe(sp.packedColor) * (ring * fade * trans * 0.28);
        }
    }

    if (any(accumRain > 0.0)) {
        float4 dst = g_ioCompositeHdr[dtid.xy];
        g_ioCompositeHdr[dtid.xy] = float4(min(dst.rgb + min(accumRain, float3(2.8, 2.8, 2.8)), float3(65000.0, 65000.0, 65000.0)), dst.a);
    }
}

// ============================================================================
// ENTRY 4: DebrisSimAndEmitCS
// Simulates 2K-8K wind-advected 3D curved leaves (4 tris) & creased folded
// newspapers (6 tris), collides via 0x67, lights fog-independently, emits
// RayVertex (28 B) into debrisBlasVerts AND projected screen tris for raster+IN_MV!
// ============================================================================
void WriteInactiveDebrisBlasRange(uint particleSlot, uint firstTri, uint triCount) {
    if (particleSlot >= g_froxelDimsAndDebris.w)
        return;
    float nanPos = asfloat(0x7FC00000u); // DXR inactive primitive sentinel (no zero-origin AABB bloat)
    RayVertex inactiveV;
    inactiveV.pos        = float3(nanPos, nanPos, nanPos);
    inactiveV.uv         = float2(0.0, 0.0);
    inactiveV.octNormal  = 0u;
    inactiveV.colorBlend = 0u;
    uint baseVert = particleSlot * 18u + firstTri * 3u;
    for (uint t = 0u; t < triCount; ++t) {
        uint v = baseVert + t * 3u;
        if (v + 2u < kMaxDebrisTris * 3u) {
            g_rwDebrisBlasVerts[v + 0u] = inactiveV;
            g_rwDebrisBlasVerts[v + 1u] = inactiveV;
            g_rwDebrisBlasVerts[v + 2u] = inactiveV;
        }
    }
}

void EmitDebrisTriangle(
    uint   particleSlot, uint triLocalIdx,
    float3 w0Curr, float3 w1Curr, float3 w2Curr,
    float3 w0Prev, float3 w1Prev, float3 w2Prev,
    float2 uv0, float2 uv1, float2 uv2,
    uint   packedFront, uint packedBack,
    uint   typeAndSeed,
    uint   colorBlendBlas,
    bool   writeBlas,
    uint2  renderDims)
{
    // 1. Optional world-space RayVertex (28 B, RtLightingAbi.h) emit for debrisBlas (0x04)
    // Fixed per-particle slot [particleSlot*18 .. +17] avoids atomic contention & stale ghosts.
    if (writeBlas && particleSlot < g_froxelDimsAndDebris.w) {
        uint vBase = particleSlot * 18u + triLocalIdx * 3u;
        if (vBase + 2u < kMaxDebrisTris * 3u) {
            float3 n = normalize(cross(w1Curr - w0Curr, w2Curr - w0Curr) + float3(0, 0, 1e-6));
            uint octN = RtPackOctNormal(n);
            RayVertex rv0; rv0.pos = w0Curr; rv0.uv = uv0; rv0.octNormal = octN; rv0.colorBlend = colorBlendBlas;
            RayVertex rv1; rv1.pos = w1Curr; rv1.uv = uv1; rv1.octNormal = octN; rv1.colorBlend = colorBlendBlas;
            RayVertex rv2; rv2.pos = w2Curr; rv2.uv = uv2; rv2.octNormal = octN; rv2.colorBlend = colorBlendBlas;
            g_rwDebrisBlasVerts[vBase + 0u] = rv0;
            g_rwDebrisBlasVerts[vBase + 1u] = rv1;
            g_rwDebrisBlasVerts[vBase + 2u] = rv2;
        }
    }

    // 2. Project current & previous frame vertices for screen raster + exact IN_MV
    float4 c0 = mul(g_frame.viewProj, float4(w0Curr, 1.0));
    float4 c1 = mul(g_frame.viewProj, float4(w1Curr, 1.0));
    float4 c2 = mul(g_frame.viewProj, float4(w2Curr, 1.0));
    if (c0.w <= 4.0 || c1.w <= 4.0 || c2.w <= 4.0)
        return;

    float2 p0 = float2(c0.x / c0.w * 0.5 + 0.5, 0.5 - c0.y / c0.w * 0.5) * float2(renderDims);
    float2 p1 = float2(c1.x / c1.w * 0.5 + 0.5, 0.5 - c1.y / c1.w * 0.5) * float2(renderDims);
    float2 p2 = float2(c2.x / c2.w * 0.5 + 0.5, 0.5 - c2.y / c2.w * 0.5) * float2(renderDims);

    float2 bMin = min(p0, min(p1, p2));
    float2 bMax = max(p0, max(p1, p2));
    if (bMax.x < 0.0 || bMax.y < 0.0 || bMin.x >= float(renderDims.x) || bMin.y >= float(renderDims.y))
        return;

    float area2 = (p1.x - p0.x) * (p2.y - p0.y) - (p1.y - p0.y) * (p2.x - p0.x);
    if (abs(area2) < 0.15)
        return;

    float4 pc0 = mul(g_frame.prevViewProj, float4(w0Prev, 1.0));
    float4 pc1 = mul(g_frame.prevViewProj, float4(w1Prev, 1.0));
    float4 pc2 = mul(g_frame.prevViewProj, float4(w2Prev, 1.0));
    float2 pv0 = (pc0.w > 1e-4) ? float2(pc0.x / pc0.w * 0.5 + 0.5, 0.5 - pc0.y / pc0.w * 0.5) : (p0 / float2(renderDims));
    float2 pv1 = (pc1.w > 1e-4) ? float2(pc1.x / pc1.w * 0.5 + 0.5, 0.5 - pc1.y / pc1.w * 0.5) : (p1 / float2(renderDims));
    float2 pv2 = (pc2.w > 1e-4) ? float2(pc2.x / pc2.w * 0.5 + 0.5, 0.5 - pc2.y / pc2.w * 0.5) : (p2 / float2(renderDims));

    float3 camPos = g_frame.cameraPosAndTime.xyz;
    float3 camFwd = g_frame.cameraForwardAndFov.xyz;
    float d0 = dot(w0Curr - camPos, camFwd);
    float d1 = dot(w1Curr - camPos, camFwd);
    float d2 = dot(w2Curr - camPos, camFwd);

    float3 prevCamPos = g_frame.prevCameraPosAndDt.xyz;
    float4 prevFarH = mul(g_frame.prevInvViewProj, float4(0.0, 0.0, g_frame.depthParams.z > 0.5 ? 0.01 : 0.99, 1.0));
    float3 prevCamFwd = (abs(prevFarH.w) > 1e-6) ? normalize(prevFarH.xyz / prevFarH.w - prevCamPos) : camFwd;
    float pd0 = dot(w0Prev - prevCamPos, prevCamFwd);
    float pd1 = dot(w1Prev - prevCamPos, prevCamFwd);
    float pd2 = dot(w2Prev - prevCamPos, prevCamFwd);

    uint triSlot;
    InterlockedAdd(g_rwCounters[0], 1u, triSlot);
    if (triSlot >= kMaxDebrisTris)
        return;

    RtDebrisScreenTriGpu tri;
    tri.v0Curr = float4(p0, d0, 1.0 / c0.w);
    tri.v1Curr = float4(p1, d1, 1.0 / c1.w);
    tri.v2Curr = float4(p2, d2, 1.0 / c2.w);
    tri.v0PrevUv = pv0;
    tri.v1PrevUv = pv1;
    tri.v2PrevUv = pv2;
    tri.uv0 = uv0;
    tri.uv1 = uv1;
    tri.uv2 = uv2;
    tri.prevLinZAndPad = float4(pd0, pd1, pd2, 0.0);
    tri.packedFrontColor = packedFront;
    tri.packedBackColor  = packedBack;
    tri.typeAndSeed      = typeAndSeed;
    // Exact world-space front-facing test (>0 when camera sees +faceN front side; immune to Y-down screen sign!)
    tri.facingSign       = dot(cross(w1Curr - w0Curr, w2Curr - w0Curr), camPos - w0Curr);
    g_rwDebrisTris[triSlot] = tri;
}

// Ground-hugging floor anchor (adapted from SourceMVM EnvironmentTumbleweedMath.h):
// Probes downward from player head height first (ignores archways/overhangs above street),
// falling back to an uphill probe if terrain rises above the camera.
bool FindDebrisFloor(float2 xy, float camZ, out float outFloorZ, out float3 outFloorN) {
    float hitT;
    float3 hitN;
    if (TraceRoofOrCollisionRay(float3(xy, camZ + 48.0), float3(0.0, 0.0, -1.0), 0.5, 360.0, hitT, hitN) && hitN.z > 0.55) {
        outFloorZ = (camZ + 48.0) - hitT;
        outFloorN = hitN;
        return true;
    }
    if (TraceRoofOrCollisionRay(float3(xy, camZ + 180.0), float3(0.0, 0.0, -1.0), 0.5, 160.0, hitT, hitN) && hitN.z > 0.55) {
        outFloorZ = (camZ + 180.0) - hitT;
        outFloorN = hitN;
        return true;
    }
    outFloorZ = camZ - 64.0;
    outFloorN = float3(0.0, 0.0, 1.0);
    return false;
}

// Street-channeled airflow around walls & alleys (GPU DXR port of TumbleweedChannelWind):
// Bends local airflow smoothly around walls/corners or calms into a corner eddy in alcoves.
float3 ChannelDebrisWind(float3 pos, float3 rawWind, float radius, uint seed, out bool outNearWall) {
    outNearWall = false;
    float speed = length(rawWind.xy);
    if (speed < 1e-3) return rawWind;
    float3 wDir  = float3(rawWind.xy / speed, 0.0);
    float3 wSide = float3(-wDir.y, wDir.x, 0.0);
    float  lookDist = max(radius * 7.5, 72.0);
    float3 probeOrigin = pos + float3(0.0, 0.0, 2.5);

    float fwdT;
    float3 fwdN;
    float fwdClear = lookDist;
    if (TraceRoofOrCollisionRay(probeOrigin, wDir, 0.5, lookDist, fwdT, fwdN) && fwdN.z < 0.55) {
        fwdClear = fwdT;
    }
    if (fwdClear < radius * 3.5 + 16.0) outNearWall = true;
    if (fwdClear >= lookDist * 0.92) return rawWind;

    // Feel +-55 deg corridors to bend smoothly along open streets without dithering
    float3 dL = normalize(wDir * 0.574 + wSide * 0.819);
    float3 dR = normalize(wDir * 0.574 - wSide * 0.819);
    float tL, tR;
    float3 nL, nR;
    float cL = (TraceRoofOrCollisionRay(probeOrigin, dL, 0.5, lookDist, tL, nL) && nL.z < 0.55) ? tL : lookDist;
    float cR = (TraceRoofOrCollisionRay(probeOrigin, dR, 0.5, lookDist, tR, nR) && nR.z < 0.55) ? tR : lookDist;
    float tieBias = ((seed & 1u) != 0u) ? 4.0 : -4.0;
    bool  goLeft = (cL + tieBias >= cR);
    float3 steer = goLeft ? dL : dR;
    float  bestClear = max(cL, cR);

    // Dead-end corner / gutter alcove: calm eddy so leaves & papers pool gently instead of vibrating into masonry
    if (bestClear < radius * 2.5 + 14.0) {
        outNearWall = true;
        return float3(steer.xy * (speed * 0.22), rawWind.z * 0.25);
    }

    float block = 1.0 - saturate((fwdClear - (radius * 1.5 + 4.0)) / max(lookDist - (radius * 1.5 + 4.0), 1.0));
    float3 blended = normalize(lerp(wDir, steer, block));
    return float3(blended.xy * (speed * (1.0 - 0.26 * block)), rawWind.z);
}

// Floor-hugging orientation (flat along floor normal with slight organic yaw + curled edge tilt)
float4 QuatAlignFloor(float3 floorN, float yaw, float tiltRad, float tiltDir) {
    float3 up = float3(0.0, 0.0, 1.0);
    float3 axis = cross(up, floorN);
    float  axisLen = length(axis);
    float4 qSlope = (axisLen > 1e-4)
                  ? QuatFromAxisAngle(axis / axisLen, acos(clamp(dot(up, floorN), -1.0, 1.0)))
                  : float4(0.0, 0.0, 0.0, 1.0);
    float4 qYaw  = QuatFromAxisAngle(floorN, yaw);
    float3 tAxis = float3(cos(tiltDir), sin(tiltDir), 0.0);
    float4 qTilt = QuatFromAxisAngle(tAxis, tiltRad);
    return normalize(QuatMul(qYaw, QuatMul(qSlope, qTilt)));
}

// Ground-anchored placement helper used on spawn and camera-box toroidal wrap:
// Keeps ~82% of trash hugging the street (1.5..51 HU) and ~18% in gust-lifted arcs (51..110 HU),
// strictly outdoors (0x67 roof-culled) and pushed clear of immediate walls.
bool PlaceDebrisOnGround(
    float2 candXY, float camZ, bool isPaper, float scale, uint pSeed,
    inout uint rng, out float3 outPos, out float3 outVel, out float4 outRot, out bool outSettled)
{
    outPos = float3(candXY, camZ - 64.0);
    outVel = float3(0.0, 0.0, 0.0);
    outRot = float4(0.0, 0.0, 0.0, 1.0);
    outSettled = false;

    float floorZ;
    float3 floorN;
    if (!FindDebrisFloor(candXY, camZ, floorZ, floorN))
        return false;

    // Indoor cellar guard: never spawn outdoor street trash under an enclosed roof!
    float roofT;
    float3 roofN;
    if (TraceRoofOrCollisionRay(float3(candXY, floorZ + 8.0), float3(0.0, 0.0, 1.0), 1.0, 1500.0, roofT, roofN))
        return false;

    float radius    = max(scale * 0.65, 3.0);
    float restClear = isPaper ? max(scale * 0.22, 3.2) : max(scale * 0.18, 1.8);

    // Realistic ground-hugging height profile (35% floor/gutter skim, 47% low tumble, 18% gust arc)
    float tier = Rand01(rng);
    float heightAbove;
    bool  nearFloor = false;
    if (tier < 0.35) {
        heightAbove = restClear + Rand01(rng) * 5.0; // 2..8 HU skimming/resting on cobbles
        nearFloor   = true;
    } else if (tier < 0.82) {
        heightAbove = 8.0 + pow(Rand01(rng), 1.30) * 44.0; // 8..52 HU low ankle-to-waist tumble
    } else {
        heightAbove = 52.0 + Rand01(rng) * 58.0; // 52..110 HU occasional gust lift arc
    }

    float3 pos = float3(candXY, floorZ + heightAbove);

    // 4 cardinal wall-clearance feelers (matching EnvironmentTumbleweedMath.h) so no corner ever spawns inside a wall
    float3 rawWind = SampleWindVelocityAt(pos);
    float3 cardDirs[4] = { float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0) };
    float  spawnClear = radius + 4.0;
    [unroll] for (uint c = 0u; c < 4u; ++c) {
        float wT;
        float3 wN;
        if (TraceRoofOrCollisionRay(pos, cardDirs[c], 0.2, spawnClear, wT, wN) && wN.z < 0.55) {
            float3 pushN = normalize(float3(wN.x, wN.y, 0.0) + float3(1e-4, 0.0, 0.0));
            float perpD = wT * max(-dot(cardDirs[c], pushN), 0.15);
            if (perpD < spawnClear) {
                pos += pushN * (spawnClear - perpD);
            }
        }
    }

    bool nearWall;
    float3 chanWind = ChannelDebrisWind(pos, rawWind, radius, pSeed, nearWall);
    outPos = pos;

    if (nearFloor) {
        outSettled = (Rand01(rng) < 0.38) || nearWall;
        outVel = outSettled ? float3(0.0, 0.0, 0.0) : (chanWind * 0.42);
        outRot = QuatAlignFloor(floorN, Rand01(rng) * 6.2831853, 0.08 + Rand01(rng) * 0.24, Rand01(rng) * 6.2831853);
    } else {
        outSettled = false;
        // High gust-lifted pieces already carry gentle downward velocity so they arc back toward cobbles
        float vz = (tier >= 0.82) ? (-18.0 - 28.0 * Rand01(rng)) : (12.0 - 30.0 * Rand01(rng));
        outVel = float3(chanWind.xy * (isPaper ? 0.72 : 0.82), vz);
        float3 ax = normalize(float3(Rand01(rng) - 0.5, Rand01(rng) - 0.5, Rand01(rng) - 0.5) + 1e-4);
        outRot = QuatFromAxisAngle(ax, Rand01(rng) * 6.2831853);
    }
    return true;
}

[numthreads(64, 1, 1)]
void DebrisSimAndEmitCS(uint3 dtid : SV_DispatchThreadID) {
    uint idx = dtid.x;
    uint debrisCount = g_countsAndFlags.y;
    bool writeBlas   = (g_countsAndFlags.z & kRdFlagWriteDebrisBlas) != 0u;

    // Clear 16x16 screen tile counts in-place before DebrisTileBinCS (zero extra PSO!)
    uint tileTotal = asuint(g_froxelDepthAndTiles.z) * asuint(g_froxelDepthAndTiles.w);
    if (idx < tileTotal) {
        g_rwTileCounts[idx] = 0u;
    }

    if (idx >= debrisCount || (g_countsAndFlags.z & kRdFlagDebrisOn) == 0u) {
        if (writeBlas && idx < g_froxelDimsAndDebris.w) {
            WriteInactiveDebrisBlasRange(idx, 0u, 6u);
        }
        return;
    }

    float3 camPos    = g_frame.cameraPosAndTime.xyz;
    float3 camFwdXY  = normalize(float3(g_frame.cameraForwardAndFov.xy, 0.0) + float3(1e-4, 0.0, 0.0));
    float3 boxCenter = camPos + camFwdXY * 200.0;
    float  dt        = clamp(g_frame.prevCameraPosAndDt.w, 0.0, 0.1);
    float  gameTime  = g_frame.cameraPosAndTime.w;
    float  boxHalf   = max(g_debrisBoxAndWind.x, 192.0);
    float  maxArcH   = max(g_debrisBoxAndWind.y, 96.0);

    RtDebrisParticleGpu p = g_rwDebrisParticles[idx];
    uint seed = WangHash(idx * 2246822519u + 3266489917u);
    uint frameRng = WangHash(idx + g_frame.renderDims.z * 747796405u + 17u);

    // Flags in p.typeAndFlags: bit0 = isPaper, bit1 = settled, bit2 = inactive/culled, bits[8..31] = particle seed
    bool needsInit = ((g_countsAndFlags.z & kRdFlagResetDebris) != 0u) || (p.scale <= 0.0);
    if (needsInit) {
        bool isPaper = (Rand01(seed) > saturate(g_debrisBoxAndWind.w));
        float scale  = (isPaper ? g_debrisSizeAndLift.y : g_debrisSizeAndLift.x) * (0.82 + 0.48 * Rand01(seed));
        float2 candXY = boxCenter.xy + float2((Rand01(seed) * 2.0 - 1.0) * boxHalf, (Rand01(seed) * 2.0 - 1.0) * boxHalf);
        uint pSeed = seed & 0x00FFFFFFu;

        p.scale = scale;
        p.phase = Rand01(seed) * 6.2831853;
        float3 initPos, initVel;
        float4 initRot;
        bool   initSettled;
        bool   validGround = PlaceDebrisOnGround(candXY, camPos.z, isPaper, scale, pSeed, seed, initPos, initVel, initRot, initSettled);
        p.pos          = initPos;
        p.vel          = initVel;
        p.prevPos      = initPos - initVel * 0.016;
        p.rotQuat      = initRot;
        p.prevRotQuat  = initRot;
        p.typeAndFlags = (isPaper ? 1u : 0u) | (initSettled ? 2u : 0u) | (validGround ? 0u : 4u) | (pSeed << 8u);
    }

    bool isPaper  = (p.typeAndFlags & 1u) != 0u;
    bool settled  = (p.typeAndFlags & 2u) != 0u;
    bool inactive = (p.typeAndFlags & 4u) != 0u;
    uint pSeed    = (p.typeAndFlags >> 8u);
    float radius    = max(p.scale * 0.65, 3.0);
    float restClear = isPaper ? max(p.scale * 0.22, 3.2) : max(p.scale * 0.18, 1.8);

    // Periodically retry placing previously culled/roofed slots as camera moves outdoors
    if (inactive) {
        if (dt > 1e-6 && ((idx + g_frame.renderDims.z) & 7u) == 0u) {
            float2 candXY = boxCenter.xy + float2((Rand01(frameRng) * 2.0 - 1.0) * boxHalf, (Rand01(frameRng) * 2.0 - 1.0) * boxHalf);
            float3 nPos, nVel; float4 nRot; bool nSet;
            if (PlaceDebrisOnGround(candXY, camPos.z, isPaper, p.scale, pSeed, frameRng, nPos, nVel, nRot, nSet)) {
                p.pos = nPos; p.vel = nVel; p.prevPos = nPos - nVel * 0.016;
                p.rotQuat = nRot; p.prevRotQuat = nRot;
                settled = nSet; inactive = false;
                p.typeAndFlags = (p.typeAndFlags & ~6u) | (settled ? 2u : 0u);
                g_rwDebrisParticles[idx] = p;
            }
        }
        if (inactive) {
            g_rwDebrisParticles[idx] = p;
            if (writeBlas) WriteInactiveDebrisBlasRange(idx, 0u, 6u);
            return;
        }
    }

    if (dt > 1e-6) {
        p.prevPos     = p.pos;
        p.prevRotQuat = p.rotQuat;
    }

    float3 rawWind = SampleWindVelocityAt(p.pos);
    bool   nearWall = false;
    float3 windVel  = (dt > 1e-6) ? ChannelDebrisWind(p.pos, rawWind, radius, pSeed, nearWall) : rawWind;
    float  windSpd  = length(windVel.xy);
    float3 windDir  = (windSpd > 1e-3) ? float3(windVel.xy / windSpd, 0.0) : float3(1.0, 0.0, 0.0);
    float  turb     = g_debrisBoxAndWind.z;
    float  ph       = p.phase + gameTime * (isPaper ? 2.6 : 4.0);

    // Traveling gust wave (matches EnvironmentTumbleweedMath.h surge/lull gusts)
    float alongC  = dot(p.pos.xy, windDir.xy);
    float acrossC = dot(p.pos.xy, float2(-windDir.y, windDir.x));
    float gustWave = 0.5 + 0.5 * sin(alongC * 0.0055 - gameTime * 1.9 + p.phase)
                         * cos(acrossC * 0.0042 + gameTime * 0.85 + p.phase * 1.7);
    float gustPulse = saturate(gustWave * (0.65 + 0.50 * turb));

    if (dt > 1e-6) {
        // 1. Settled pieces rest in gutters/cobbles until a traveling gust kicks them loose,
        // or recycle slowly upwind when wall-pinned so gutters never carpet-pile!
        if (settled) {
            float liftThresh = max(g_debrisSizeAndLift.z * 260.0, 65.0);
            if (nearWall && Rand01(frameRng) < dt * 0.22) {
                float2 respawnXY = boxCenter.xy + float2((Rand01(frameRng) * 2.0 - 1.0) * boxHalf,
                                                         (Rand01(frameRng) * 2.0 - 1.0) * boxHalf);
                float3 rPos, rVel; float4 rRot; bool rSet;
                if (PlaceDebrisOnGround(respawnXY, camPos.z, isPaper, p.scale, pSeed, frameRng, rPos, rVel, rRot, rSet)) {
                    p.pos = rPos; p.vel = rVel; p.prevPos = rPos - rVel * 0.016;
                    p.rotQuat = rRot; p.prevRotQuat = rRot;
                    settled = rSet;
                }
            } else if (!nearWall && windSpd > liftThresh && gustPulse > 0.66 && Rand01(frameRng) < dt * 1.8) {
                settled = false;
                float kickZ = (isPaper ? 44.0 : 58.0) + 48.0 * Rand01(frameRng);
                p.vel = float3(windVel.xy * 0.55, kickZ);
            } else {
                p.vel *= exp(-dt * 10.0);
            }
        }

        if (!settled) {
            // 2. Aerodynamic forces: real gravity + height-damped eddy curl so trash hugs the ground!
            float approxFloorZ = camPos.z - 64.0;
            float estHeight = max(p.pos.z - approxFloorZ, 0.0);
            float liftDamp  = saturate(1.0 - estHeight / maxArcH);

            float3 curl = float3(
                sin(p.pos.y * 0.018 + ph) + 0.45 * cos(p.pos.z * 0.024 - ph * 0.7),
                cos(p.pos.x * 0.018 - ph) + 0.45 * sin(p.pos.z * 0.022 + ph * 0.8),
                (sin((p.pos.x + p.pos.y) * 0.014 + ph * 1.3) * 0.65 + 0.15) * liftDamp) * (42.0 * turb);

            float horizDrag = isPaper ? 2.4 : 3.0;
            float3 targetH  = float3(windVel.xy * (isPaper ? 0.78 : 0.88) + curl.xy, 0.0);
            p.vel.xy += (targetH.xy - p.vel.xy) * saturate(horizDrag * dt);

            // Real gravity + vertical flutter drag (prevents endless sky floating)
            float gravity = isPaper ? -195.0 : -245.0;
            float vertDrag = isPaper ? 2.4 : 2.0;
            p.vel.z += (gravity + curl.z * 1.35) * dt;
            p.vel.z *= exp(-vertDrag * dt);
            p.vel.z  = clamp(p.vel.z, isPaper ? -75.0 : -95.0, 125.0);

            // Cap extreme horizontal speed to prevent thin-wall tunneling
            float hSpd = length(p.vel.xy);
            if (hSpd > 290.0) p.vel.xy *= (290.0 / hSpd);

            // 3. Horizontal velocity-swept 3-feeler 0x67 wall/curb/crate collision (matching EnvironmentTumbleweedMath.h!)
            // Forward + +-40 deg side feelers catch both head-on impacts AND grazing wall slides with ZERO tunneling!
            float2 horizStep = p.vel.xy * dt;
            float  horizDist = length(horizStep);
            bool   hitWallThisStep = false;
            if (horizDist > 1e-4) {
                float3 hDir  = float3(horizStep / horizDist, 0.0);
                float3 hSide = float3(-hDir.y, hDir.x, 0.0);
                float3 feelers[3] = {
                    hDir,
                    normalize(hDir * 0.766 + hSide * 0.643),
                    normalize(hDir * 0.766 - hSide * 0.643)
                };
                float  probeLen = horizDist + radius * 1.45 + 3.5;
                bool   foundWall = false;
                bool   foundRamp = false;
                float  bestPerp  = 1e9;
                float3 bestWallN = float3(0.0, 0.0, 0.0);
                float3 rampN     = float3(0.0, 0.0, 1.0);

                [unroll] for (uint f = 0u; f < 3u; ++f) {
                    float  fT;
                    float3 fN;
                    if (TraceRoofOrCollisionRay(p.pos, feelers[f], 0.05, probeLen, fT, fN)) {
                        if (fN.z < 0.55) {
                            float3 wn = normalize(float3(fN.x, fN.y, 0.0) + float3(1e-4, 0.0, 0.0));
                            float perpD = fT * max(-dot(feelers[f], wn), 0.15);
                            if (perpD < bestPerp) {
                                bestPerp  = perpD;
                                bestWallN = wn;
                                foundWall = true;
                            }
                        } else if (f == 0u) {
                            foundRamp = true;
                            rampN     = fN;
                        }
                    }
                }

                if (foundWall) {
                    float minClear = radius + 1.5;
                    float afterPerp = bestPerp + dot(horizStep, bestWallN.xy);
                    if (afterPerp < minClear) {
                        hitWallThisStep = true;
                        float3 wallN   = bestWallN;
                        float3 wallTan = float3(-wallN.y, wallN.x, 0.0);
                        // Advance tangentially and clamp strictly outside the wall plane by minClear
                        p.pos.xy += horizStep + wallN.xy * (minClear - afterPerp);

                        float vn = dot(p.vel.xy, wallN.xy);
                        if (vn < 0.0) {
                            float restitution = isPaper ? 0.12 : 0.20;
                            float pushOff = min(22.0, -vn * restitution);
                            float vt = dot(p.vel.xy, wallTan.xy);
                            float wt = dot(windVel.xy, wallTan.xy);
                            float slideSign = (abs(wt) > 6.0) ? (wt > 0.0 ? 1.0 : -1.0)
                                            : ((abs(vt) > 6.0) ? (vt > 0.0 ? 1.0 : -1.0)
                                                               : (((pSeed & 1u) != 0u) ? 1.0 : -1.0));
                            // Corner pin/pool when wind blows head-on into masonry; otherwise smooth tangential wall slide
                            bool headOnWall = (dot(windDir.xy, wallN.xy) < -0.68) && (abs(vt) < 16.0);
                            float slideV = headOnWall ? (vt * 0.35) : (vt * 0.80 + slideSign * min(26.0, abs(vn) * 0.22));
                            p.vel.xy = wallTan.xy * slideV + wallN.xy * pushOff;
                            // Impact flutter spin around wall tangent
                            float3 impAxis = normalize(cross(wallN, float3(hDir.xy, 0.35)) + float3(0.0, 0.0, 1e-4));
                            p.rotQuat = normalize(QuatMul(QuatFromAxisAngle(impAxis, min(abs(vn) * 0.012, 1.1)), p.rotQuat));
                        }
                    } else {
                        p.pos.xy += horizStep;
                    }
                } else if (foundRamp) {
                    p.pos.xy += horizStep;
                    float vn = dot(p.vel, rampN);
                    if (vn < 0.0) p.vel -= rampN * vn;
                } else {
                    p.pos.xy += horizStep;
                }
            }

            // 4. Vertical ceiling guard + downward floor contact/skimming/settling (0x67)
            if (p.vel.z > 0.0) {
                float ceilT;
                float3 ceilN;
                float upProbe = radius + p.vel.z * dt + 2.0;
                if (TraceRoofOrCollisionRay(p.pos, float3(0.0, 0.0, 1.0), 0.1, upProbe, ceilT, ceilN)) {
                    p.pos.z += max(ceilT - (radius + 1.0), 0.0);
                    p.vel.z = -p.vel.z * 0.15;
                } else {
                    p.pos.z += p.vel.z * dt;
                }
            } else {
                p.pos.z += p.vel.z * dt;
            }

            // Floor contact & cobblestone skimming
            float startLift = max(radius, 8.0);
            float downProbe = startLift + max(radius * 2.5, 22.0) + max(-p.vel.z * dt, 0.0);
            float floorT;
            float3 floorN;
            bool grounded = false;
            if (TraceRoofOrCollisionRay(p.pos + float3(0.0, 0.0, startLift), float3(0.0, 0.0, -1.0), 0.1, downProbe, floorT, floorN) &&
                floorN.z > 0.55) {
                float floorZ = (p.pos.z + startLift) - floorT;
                if (p.pos.z <= floorZ + restClear + 1.5) {
                    p.pos.z = floorZ + restClear;
                    grounded = true;
                    // Project velocity along floor slope
                    float vn = dot(p.vel, floorN);
                    if (vn < 0.0) p.vel -= floorN * vn;
                    // Cobblestone / gutter ground friction
                    float groundDrag = exp(-(isPaper ? 3.2 : 4.0) * dt);
                    p.vel.xy *= groundDrag;
                    p.vel.z = max(p.vel.z, 0.0);

                    // Gently flatten rotation toward floor plane while skimming across cobblestones
                    float4 flatQ = QuatAlignFloor(floorN, p.phase + gameTime * 0.6, 0.14, ph);
                    if (dot(p.rotQuat, flatQ) < 0.0) flatQ = -flatQ;
                    p.rotQuat = normalize(lerp(p.rotQuat, flatQ, saturate(dt * 6.5)));

                    // Occasional gust lift-off in open streets (never ramming into walls)
                    if (!hitWallThisStep && !nearWall && gustPulse > 0.62 && windSpd > 85.0 && Rand01(frameRng) < dt * 2.2) {
                        p.vel.z = (isPaper ? 68.0 : 84.0) + 56.0 * Rand01(frameRng);
                        grounded = false;
                    } else if (length(p.vel.xy) < 12.0) {
                        settled = true;
                        p.vel = float3(0.0, 0.0, 0.0);
                    }
                }
            }

            // Free aerodynamic tumble & flutter while airborne
            if (!grounded && !settled) {
                float3 spinAxis = normalize(cross(float3(0.0, 0.0, 1.0), p.vel + float3(0.1, 0.2, 0.0)) + float3(sin(ph), cos(ph), 0.35));
                float spinRate = (isPaper ? 2.8 : 4.8) * (0.35 + saturate(length(p.vel) * 0.007));
                p.rotQuat = normalize(QuatMul(QuatFromAxisAngle(spinAxis, spinRate * dt), p.rotQuat));
            }
        }
    }

    // Toroidal XY wrap around camera-forward-biased debris box -> re-anchor cleanly to new street floor!
    float2 relXY = p.pos.xy - boxCenter.xy;
    float  spanXY = boxHalf * 2.0;
    bool   wrapped = false;
    if (relXY.x < -boxHalf || relXY.x > boxHalf) { relXY.x = frac((relXY.x + boxHalf) / spanXY) * spanXY - boxHalf; wrapped = true; }
    if (relXY.y < -boxHalf || relXY.y > boxHalf) { relXY.y = frac((relXY.y + boxHalf) / spanXY) * spanXY - boxHalf; wrapped = true; }
    if (p.pos.z < camPos.z - 360.0 || p.pos.z > camPos.z + 240.0) { wrapped = true; }
    if (wrapped) {
        float2 wrapXY = boxCenter.xy + relXY;
        float3 nPos, nVel; float4 nRot; bool nSet;
        if (PlaceDebrisOnGround(wrapXY, camPos.z, isPaper, p.scale, pSeed, frameRng, nPos, nVel, nRot, nSet)) {
            p.pos = nPos; p.vel = nVel; p.prevPos = nPos - nVel * 0.016;
            p.rotQuat = nRot; p.prevRotQuat = nRot;
            settled = nSet; inactive = false;
        } else {
            inactive = true;
        }
    }

    p.typeAndFlags = (p.typeAndFlags & ~6u) | (settled ? 2u : 0u) | (inactive ? 4u : 0u);
    g_rwDebrisParticles[idx] = p;

    if (inactive) {
        if (writeBlas) WriteInactiveDebrisBlasRange(idx, 0u, 6u);
        return;
    }

    // Frustum cull before lighting & 3D triangle emission (72 HU for papers / 48 HU for leaves eliminates lens-stretched shards)
    float4 clip = mul(g_frame.viewProj, float4(p.pos, 1.0));
    float linZ  = dot(p.pos - camPos, g_frame.cameraForwardAndFov.xyz);
    float minNearZ = isPaper ? 72.0 : 48.0;
    if (clip.w <= minNearZ || linZ <= minNearZ || any(abs(clip.xy / clip.w) > 1.12) || linZ > g_froxelDepthAndTiles.y) {
        if (writeBlas) WriteInactiveDebrisBlasRange(idx, 0u, 6u);
        return;
    }

    // Indoor cellar guard (0x67): cull outdoor leaves/newspapers when solidly underneath an enclosed roof!
    {
        float roofHitT;
        float3 roofHitN;
        if (TraceRoofOrCollisionRay(p.pos, float3(0.0, 0.0, 1.0), 1.0, 1500.0, roofHitT, roofHitN)) {
            if (writeBlas) WriteInactiveDebrisBlasRange(idx, 0u, 6u);
            return;
        }
    }

    // Fog-density-independent direct sun + translucent backlighting + local RIS + grounded Air SH
    bool allowParticles = (g_countsAndFlags.z & kRdFlagParticleShadows) != 0u;
    bool isRaining      = (g_countsAndFlags.z & kRdFlagRaining) != 0u;
    uint shadowMask     = allowParticles ? RT_TRACE_WORLD_SHADOW : RT_TRACE_WORLD_SHADOW_NO_FX;
    float3 viewDir      = normalize(p.pos - camPos);
    float3 sunDir       = normalize(g_hdri.sunDirAndRadius.xyz);
    float3 faceN        = QuatRotate(p.rotQuat, float3(0.0, 0.0, 1.0));
    float  ndotl        = dot(faceN, sunDir);

    float3 sunVis     = TraceDirectShadowRay(p.pos + float3(0.0, 0.0, 4.0), sunDir, 0.5, 14000.0, shadowMask, allowParticles);
    uint   rng        = WangHash(idx + g_frame.renderDims.z * 2654435761u);
    float3 localIrr   = EvalLocalLightsDirectRIS(p.pos, viewDir, false, shadowMask, allowParticles, rng) * 1.3;

    // Ground-contact AO + realistic wet-street darkening + subtle wet-film sky Fresnel sheen:
    // Balanced so wet leaves & newspapers read as rich damp autumn russet/ochre & weathered newsprint
    // in shadows (never pitch-black charcoal specks AND never unshadowed glowing stickers!)
    float  groundProx = saturate((p.pos.z - (camPos.z - 64.0)) / 42.0);
    float  groundAo   = lerp(0.72, 0.96, groundProx);
    float  wetDarken  = isRaining ? lerp(0.68, 0.86, groundProx) : 0.92;
    float3 airProbe   = p.pos + float3(0.0, 0.0, 8.0); // Lift above cobbles to avoid below-floor dark air-voxel bleed
    float3 airFront   = SampleAirAmbientL1SH(airProbe,  faceN) * ((0.58 / kPi) * groundAo);
    float3 airBack    = SampleAirAmbientL1SH(airProbe, -faceN) * ((0.58 / kPi) * groundAo);

    // Subtle rain-film Fresnel specular sky sheen on wet leaves & damp newsprint
    float3 reflDirF   = reflect(viewDir,  faceN);
    float3 reflDirB   = reflect(viewDir, -faceN);
    float  fresnelWet = isRaining ? (0.04 + 0.22 * pow(1.0 - abs(dot(faceN, viewDir)), 4.0)) : 0.0;
    float3 sheenFront = SampleAirAmbientL1SH(airProbe, reflDirF) * ((0.30 / kPi) * fresnelWet * groundAo);
    float3 sheenBack  = SampleAirAmbientL1SH(airProbe, reflDirB) * ((0.30 / kPi) * fresnelWet * groundAo);

    float backlit = (pow(saturate(dot(viewDir, sunDir)), 2.4) * 0.65 + 0.12) * (isPaper ? 0.24 : 0.80);
    // Warm Mediterranean autumn leaf tones (olive, golden-ochre, russet) & weathered damp newsprint
    float leafTone = frac(p.phase * 1.73);
    float3 leafAlbedo = (leafTone < 0.5)
                      ? lerp(float3(0.26, 0.30, 0.11), float3(0.48, 0.33, 0.13), leafTone * 2.0)
                      : lerp(float3(0.48, 0.33, 0.13), float3(0.52, 0.21, 0.09), (leafTone - 0.5) * 2.0);
    float3 albedo = (isPaper ? float3(0.58, 0.54, 0.46) : leafAlbedo) * wetDarken;

    float3 litFront = albedo * (g_hdri.sunColorAndSolidAngle.rgb * sunVis * (max(ndotl, 0.0) / kPi + backlit * 0.42) + localIrr + airFront) + sheenFront;
    float3 litBack  = albedo * (g_hdri.sunColorAndSolidAngle.rgb * sunVis * (max(-ndotl, 0.0) / kPi + backlit) + localIrr + airBack) + sheenBack;

    uint packedFront = PackHdrRgbe(litFront);
    uint packedBack  = PackHdrRgbe(litBack);
    uint colorBlendBlas = uint(saturate(albedo.r) * 255.0)
                        | (uint(saturate(albedo.g) * 255.0) << 8u)
                        | (uint(saturate(albedo.b) * 255.0) << 16u)
                        | (255u << 24u);

    uint2 renderDims = g_frame.renderDims.xy;
    float s = p.scale;

    if (!isPaper) {
        // 4-triangle full [0,1]x[0,1] UV 3D cupped/arched leaf patch so ShadeDebrisProcedural carves
        // a true smooth organic ovate/lobed leaf silhouette with stem & veins (ZERO angular diamond edges!)
        float halfW = 0.42 * s;
        float halfL = 0.54 * s;
        float cup   = (0.16 + 0.05 * sin(ph * 1.8)) * s;
        float arch  = (0.10 + 0.04 * cos(ph * 1.4)) * s;
        float3 lv[6];
        lv[0] = float3(-halfW, -halfL, cup * 0.65);         // stem-left
        lv[1] = float3( 0.0,   -halfL, 0.0);                // stem-center
        lv[2] = float3( halfW, -halfL, cup * 0.65);         // stem-right
        lv[3] = float3(-halfW,  halfL, cup - arch * 0.4);   // tip-left
        lv[4] = float3( 0.0,    halfL, arch);               // tip-center
        lv[5] = float3( halfW,  halfL, cup - arch * 0.4);   // tip-right

        float2 luv[6];
        luv[0] = float2(0.0, 0.0); luv[1] = float2(0.5, 0.0); luv[2] = float2(1.0, 0.0);
        luv[3] = float2(0.0, 1.0); luv[4] = float2(0.5, 1.0); luv[5] = float2(1.0, 1.0);

        float3 wc[6], wp[6];
        [unroll] for (uint k = 0u; k < 6u; ++k) {
            wc[k] = p.pos     + QuatRotate(p.rotQuat,     lv[k]);
            wp[k] = p.prevPos + QuatRotate(p.prevRotQuat, lv[k]);
        }

        // Left curved lobe (2 tris) + Right curved lobe (2 tris) = 4 tris covering 100% of [0,1]^2
        EmitDebrisTriangle(idx, 0u, wc[0], wc[1], wc[4], wp[0], wp[1], wp[4], luv[0], luv[1], luv[4], packedFront, packedBack, p.typeAndFlags, colorBlendBlas, writeBlas, renderDims);
        EmitDebrisTriangle(idx, 1u, wc[0], wc[4], wc[3], wp[0], wp[4], wp[3], luv[0], luv[4], luv[3], packedFront, packedBack, p.typeAndFlags, colorBlendBlas, writeBlas, renderDims);
        EmitDebrisTriangle(idx, 2u, wc[1], wc[2], wc[5], wp[1], wp[2], wp[5], luv[1], luv[2], luv[5], packedFront, packedBack, p.typeAndFlags, colorBlendBlas, writeBlas, renderDims);
        EmitDebrisTriangle(idx, 3u, wc[1], wc[5], wc[4], wp[1], wp[5], wp[4], luv[1], luv[5], luv[4], packedFront, packedBack, p.typeAndFlags, colorBlendBlas, writeBlas, renderDims);
        if (writeBlas) WriteInactiveDebrisBlasRange(idx, 4u, 2u);
    } else {
        // 6-triangle 3D gently folded & crumpled damp newspaper broadsheet (sleek low-profile crease, not a tall tent)
        float halfW = 0.54 * s;
        float halfH = 0.40 * s;
        float foldA = 0.22 + 0.16 * sin(ph * 1.3);
        float curlB = 0.13 * s * cos(ph * 2.0);
        float innerX = halfW * 0.45 * cos(foldA * 0.6);
        float innerZ = halfW * 0.45 * sin(foldA * 0.6);
        float outerX = innerX + halfW * 0.55 * cos(foldA * 1.25);
        float outerZ = innerZ + halfW * 0.55 * sin(foldA * 1.25);

        float3 nv[8];
        nv[0] = float3(-outerX, -halfH, outerZ + curlB); // far-left bottom
        nv[1] = float3(-innerX, -halfH, innerZ);         // inner-left bottom
        nv[2] = float3( innerX, -halfH, innerZ);         // inner-right bottom
        nv[3] = float3( outerX, -halfH, outerZ - curlB); // far-right bottom
        nv[4] = float3(-outerX,  halfH, outerZ - curlB); // far-left top
        nv[5] = float3(-innerX,  halfH, innerZ);         // inner-left top
        nv[6] = float3( innerX,  halfH, innerZ);         // inner-right top
        nv[7] = float3( outerX,  halfH, outerZ + curlB); // far-right top

        float2 nuv[8];
        nuv[0] = float2(0.0, 0.0); nuv[1] = float2(0.32, 0.0); nuv[2] = float2(0.68, 0.0); nuv[3] = float2(1.0, 0.0);
        nuv[4] = float2(0.0, 1.0); nuv[5] = float2(0.32, 1.0); nuv[6] = float2(0.68, 1.0); nuv[7] = float2(1.0, 1.0);

        float3 wc[8], wp[8];
        [unroll] for (uint k = 0u; k < 8u; ++k) {
            wc[k] = p.pos     + QuatRotate(p.rotQuat,     nv[k]);
            wp[k] = p.prevPos + QuatRotate(p.prevRotQuat, nv[k]);
        }

        // Left flap (2 tris) + Center spine panel (2 tris) + Right flap (2 tris) = 6 tris
        EmitDebrisTriangle(idx, 0u, wc[0], wc[1], wc[5], wp[0], wp[1], wp[5], nuv[0], nuv[1], nuv[5], packedFront, packedBack, p.typeAndFlags, colorBlendBlas, writeBlas, renderDims);
        EmitDebrisTriangle(idx, 1u, wc[0], wc[5], wc[4], wp[0], wp[5], wp[4], nuv[0], nuv[5], nuv[4], packedFront, packedBack, p.typeAndFlags, colorBlendBlas, writeBlas, renderDims);
        EmitDebrisTriangle(idx, 2u, wc[1], wc[2], wc[6], wp[1], wp[2], wp[6], nuv[1], nuv[2], nuv[6], packedFront, packedBack, p.typeAndFlags, colorBlendBlas, writeBlas, renderDims);
        EmitDebrisTriangle(idx, 3u, wc[1], wc[6], wc[5], wp[1], wp[6], wp[5], nuv[1], nuv[6], nuv[5], packedFront, packedBack, p.typeAndFlags, colorBlendBlas, writeBlas, renderDims);
        EmitDebrisTriangle(idx, 4u, wc[2], wc[3], wc[7], wp[2], wp[3], wp[7], nuv[2], nuv[3], nuv[7], packedFront, packedBack, p.typeAndFlags, colorBlendBlas, writeBlas, renderDims);
        EmitDebrisTriangle(idx, 5u, wc[2], wc[7], wc[6], wp[2], wp[7], wp[6], nuv[2], nuv[7], nuv[6], packedFront, packedBack, p.typeAndFlags, colorBlendBlas, writeBlas, renderDims);
    }
}

// ============================================================================
// ENTRY 5: DebrisTileBinCS
// Bins emitted 3D leaf & newspaper triangles into 16x16 screen tiles
// ============================================================================
[numthreads(64, 1, 1)]
void DebrisTileBinCS(uint3 dtid : SV_DispatchThreadID) {
    uint triCount = min(g_debrisCounterIn[0], kMaxDebrisTris);
    uint idx = dtid.x;
    if (idx >= triCount)
        return;

    RtDebrisScreenTriGpu tri = g_debrisTriIn[idx];
    uint2 renderDims = g_frame.renderDims.xy;
    uint  tileW      = asuint(g_froxelDepthAndTiles.z);
    uint  tileH      = asuint(g_froxelDepthAndTiles.w);

    float2 bMin = min(tri.v0Curr.xy, min(tri.v1Curr.xy, tri.v2Curr.xy));
    float2 bMax = max(tri.v0Curr.xy, max(tri.v1Curr.xy, tri.v2Curr.xy));

    int2 tMin = clamp(int2(floor(bMin / float(kScreenTileSize))), int2(0, 0), int2(int(tileW) - 1, int(tileH) - 1));
    int2 tMax = clamp(int2(floor(bMax / float(kScreenTileSize))), int2(0, 0), int2(int(tileW) - 1, int(tileH) - 1));
    tMax = min(tMax, tMin + int2(7, 7));

    for (int ty = tMin.y; ty <= tMax.y; ++ty) {
        for (int tx = tMin.x; tx <= tMax.x; ++tx) {
            uint tileIdx = uint(ty) * tileW + uint(tx);
            uint slot;
            InterlockedAdd(g_rwTileCounts[tileIdx], 1u, slot);
            if (slot < kMaxDebrisPerTile) {
                g_rwTileLists[tileIdx * kMaxDebrisPerTile + slot] = idx;
            }
        }
    }
}

// ============================================================================
// ENTRY 6: DebrisCompositeCS
// Exact depth-tested barycentric rasterizer for 3D curved leaves & creased
// newspapers, with procedural leaf veins / print columns, volumetric fog
// attenuation (VBufferIntegrated), and exact per-pixel IN_MV motion vector write!
// ============================================================================
float EdgeFn(float2 a, float2 b, float2 c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

bool ShadeDebrisProcedural(float2 localUv, bool isPaper, uint seedBits, out float3 outColorMod) {
    float varSeed = float(seedBits & 255u) * (1.0 / 255.0);
    if (!isPaper) {
        // True smooth organic ovate/serrated leaf silhouette carved inside full [0,1]^2 UV patch
        float u = (localUv.x - 0.5) * 2.0; // [-1, 1]
        float v = localUv.y;               // [0, 1] stem -> tip
        // Short woody petiole stem at base (v < 0.14)
        bool onStem = (v < 0.14) && (abs(u) < lerp(0.09, 0.05, v / 0.14));
        float bladeV = saturate((v - 0.10) / 0.88);
        // Asymmetric ovate curve with gentle organic edge serration
        float serrate = 0.90 + 0.10 * sin(bladeV * 11.0 * kPi + varSeed * 6.283);
        float maxW = pow(max(sin(bladeV * kPi), 0.0), 0.78) * lerp(1.06, 0.76, bladeV) * serrate;
        if (!onStem && (v < 0.10 || abs(u) > maxW)) {
            outColorMod = float3(0.0, 0.0, 0.0);
            return false;
        }
        // 3D cup shading across left/right lobes + dark midrib + branching lateral veins + dried edge curl
        float cupShade = lerp(0.76, 1.08, saturate(0.5 + u * 0.45));
        float midrib   = exp(-abs(u) * 20.0);
        float veins    = exp(-abs(sin((bladeV * 7.5 - abs(u) * 3.8) * kPi)) * 7.0) * 0.24;
        float edgeDry  = smoothstep(0.55, 1.0, abs(u) / max(maxW, 0.05));
        float3 dryTint = lerp(float3(1.0, 1.0, 1.0), float3(0.68, 0.48, 0.30), edgeDry * 0.65);
        float  lumMod  = onStem ? 0.45 : saturate((0.88 - 0.22 * midrib - veins) * cupShade);
        outColorMod = dryTint * lumMod;
        return true;
    } else {
        // Weathered folded damp broadsheet newspaper: crisp editorial masthead, hairline rules,
        // clean 3-column print typography & subtle paper fiber/damp edge grime (zero blurry dark photo blotch!)
        float2 uv = localUv;
        // Subtle torn/dog-eared corner variation
        float cornerCut = (uv.x + uv.y) - (1.82 + 0.12 * varSeed);
        if (cornerCut > 0.0) {
            outColorMod = float3(0.0, 0.0, 0.0);
            return false;
        }
        // Subtle 3-panel fold shading across left flap (<0.32), center spine (0.32..0.68), right flap (>0.68)
        float panelShade = (uv.x < 0.32) ? 0.80 : ((uv.x > 0.68) ? 0.88 : 1.03);
        float creaseL    = 1.0 - 0.22 * exp(-abs(uv.x - 0.32) * 48.0);
        float creaseR    = 1.0 - 0.22 * exp(-abs(uv.x - 0.68) * 48.0);
        float spineFold  = 1.0 - 0.28 * exp(-abs(uv.x - 0.50) * 56.0);

        float inMargin = step(0.06, uv.x) * step(uv.x, 0.94) * step(0.06, uv.y) * step(uv.y, 0.94);
        float ink = 1.0;
        if (inMargin > 0.5) {
            // Crisp masthead title bar + thin divider rule + sub-headline
            if (uv.y > 0.84 && uv.y < 0.90) {
                ink = 0.36 + 0.24 * step(0.55, frac(uv.x * 22.0 + varSeed * 3.0));
            } else if (abs(uv.y - 0.815) < 0.010) {
                ink = 0.34; // crisp editorial hairline rule
            } else if (uv.y > 0.74 && uv.y < 0.785 && uv.x < 0.76) {
                ink = 0.44 + 0.20 * step(0.45, frac(uv.x * 18.0)); // bold sub-headline
            } else if (uv.y <= 0.72) {
                // Crisp 3-column print typography lines (varied per sheet, zero blurry black square!)
                float colGaps = step(0.028, abs(uv.x - 0.35)) * step(0.028, abs(uv.x - 0.66));
                float lineBar = step(0.42, frac(uv.y * 34.0));
                float wordVar = step(0.14, frac(uv.x * 14.0 + floor(uv.y * 34.0) * 0.37 + varSeed * 2.0));
                ink = lerp(1.0, lerp(0.52, 0.94, max(lineBar, 1.0 - wordVar)), colGaps * 0.82);
            }
        }
        // Organic damp street staining along outer margins
        float edgeDist  = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
        float dampGrime = lerp(0.68, 1.0, smoothstep(0.0, 0.18, edgeDist));
        float3 paperTint = lerp(float3(0.80, 0.72, 0.58), float3(0.98, 0.95, 0.89), dampGrime);
        outColorMod = paperTint * saturate(ink * panelShade * creaseL * creaseR * spineFold * dampGrime);
        return true;
    }
}

[numthreads(8, 8, 1)]
void DebrisCompositeCS(uint3 dtid : SV_DispatchThreadID) {
    uint2 renderDims = g_frame.renderDims.xy;
    if (any(dtid.xy >= renderDims))
        return;

    uint  tileW   = asuint(g_froxelDepthAndTiles.z);
    uint2 tileXY  = dtid.xy / kScreenTileSize;
    uint  tileIdx = tileXY.y * tileW + tileXY.x;
    uint  count   = min(g_debrisTileCountIn[tileIdx], kMaxDebrisPerTile);
    if (count == 0u)
        return;

    float2 pxF = float2(dtid.xy) + 0.5;
    float2 uv  = pxF / float2(renderDims);
    float  bestZ = SceneLinearCamDepth(dtid.xy, uv);

    bool   hitAny   = false;
    float3 bestHdr  = float3(0.0, 0.0, 0.0);
    float2 bestMv   = float2(0.0, 0.0);
    float  bestDz   = 0.0;

    for (uint i = 0u; i < count; ++i) {
        uint triIdx = g_debrisTileListIn[tileIdx * kMaxDebrisPerTile + i];
        RtDebrisScreenTriGpu tri = g_debrisTriIn[triIdx];

        float2 p0 = tri.v0Curr.xy;
        float2 p1 = tri.v1Curr.xy;
        float2 p2 = tri.v2Curr.xy;
        float area = EdgeFn(p0, p1, p2);
        if (abs(area) < 1e-4)
            continue;

        float w0 = EdgeFn(p1, p2, pxF) / area;
        float w1 = EdgeFn(p2, p0, pxF) / area;
        float w2 = 1.0 - w0 - w1;
        if (w0 < 0.0 || w1 < 0.0 || w2 < 0.0)
            continue;

        // Perspective-correct interpolation
        float pw0 = w0 * tri.v0Curr.w;
        float pw1 = w1 * tri.v1Curr.w;
        float pw2 = w2 * tri.v2Curr.w;
        float invSum = 1.0 / max(pw0 + pw1 + pw2, 1e-8);
        pw0 *= invSum; pw1 *= invSum; pw2 *= invSum;

        float zTri = pw0 * tri.v0Curr.z + pw1 * tri.v1Curr.z + pw2 * tri.v2Curr.z;
        if (zTri <= 4.0 || zTri >= bestZ)
            continue;

        float2 localUv = pw0 * tri.uv0 + pw1 * tri.uv1 + pw2 * tri.uv2;
        bool isPaper = (tri.typeAndSeed & 1u) != 0u;
        float3 colorMod;
        if (!ShadeDebrisProcedural(localUv, isPaper, tri.typeAndSeed >> 8u, colorMod))
            continue;

        float3 baseHdr = (tri.facingSign > 0.0)
                       ? UnpackHdrRgbe(tri.packedFrontColor)
                       : UnpackHdrRgbe(tri.packedBackColor);
        float4 fog = SampleFroxelIntegrated(uv, zTri);
        bestHdr = baseHdr * colorMod * fog.a + fog.rgb;

        // Exact per-pixel screen-space motion vector (prevUv - currUv, prevZ - currZ, conf=1.0)
        // matching NRD / RtGBuffer (R16G16F) / RtActorSkin & RtSvgf (RGBA16F) IN_MV
        float2 prevUv = pw0 * tri.v0PrevUv + pw1 * tri.v1PrevUv + pw2 * tri.v2PrevUv;
        float  prevZ  = pw0 * tri.prevLinZAndPad.x + pw1 * tri.prevLinZAndPad.y + pw2 * tri.prevLinZAndPad.z;
        bestMv = prevUv - uv;
        bestDz = prevZ - zTri;
        bestZ  = zTri;
        hitAny = true;
    }

    if (hitAny) {
        g_ioCompositeHdr[dtid.xy]  = float4(min(bestHdr, float3(65000.0, 65000.0, 65000.0)), 1.0);
        g_ioMotionVectors[dtid.xy] = float4(bestMv, bestDz, 1.0);
    }
}
