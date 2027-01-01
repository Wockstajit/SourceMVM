// ============================================================================
// RtFroxels.hlsl — Unified Froxel Volumetric Lighting, Smoke Direct Atlas &
// Linear-HDR MBOIT Smoke + Architectural Glass Depth-Split Composite
//
// Compile target: dxc.exe -T cs_6_5 -O3 -E <Entry> (NO -enable-16bit-types)
// Entry points:
//   - SmokeVolumeLightCS  (Sync A: 16^3 x N_smokes -> 256x128 RGBA16F Texture2D)
//   - BuildFroxelHiZCS    (Sync B: 160x90 / 128x72 max linear depth Hi-Z)
//   - FroxelDensityCS     (Sync B: height + 3D noise + local fog + 2D fluids)
//   - FroxelLightInjectCS (Sync B: 1-of-4 checkerboard DXR sun/foliage/local + Air SH)
//   - FroxelIntegrateCS   (Sync B: Hillaire analytical front-to-back integration)
//   - FroxelCompositeCS   (Sync B: exact MBOIT smoke + glass depth-split HDR composite)
// ============================================================================

#include "RtLightingAbi.h"

static const float kPi = 3.14159265359;
static const uint  kMaxLocalFogVolumes = 16u;
static const uint  kSmokeGridDim       = 16u;

// ----------------------------------------------------------------------------
// Constant Buffer Structures (byte-exact match to RtVolumetrics.h)
// ----------------------------------------------------------------------------
struct RtSmokeVolumeGpu {
    float4 centerAndRadius;
    float4 colorAndDensity;
};

struct RtLocalFogVolumeGpu {
    float4 centerAndRadius;
    float4 extentAndFalloff;
    float4 albedoAndDensity;
};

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

cbuffer FrameParamsCb : register(b0, space0) {
    RtLightingFrameParams g_frame;
};

cbuffer HdriParamsCb : register(b1, space0) {
    HdriLightingParams g_hdri;
};

cbuffer FroxelParamsCb : register(b2, space0) {
    uint4                  g_froxelDimsAndFlags;    // x=W, y=H, z=D, w=flags
    float4                 g_depthRangeAndTemporal; // x=zNear, y=zFar, z=alpha, w=offlineSpp
    float4                 g_fogHeightAndDensity;   // x=baseDensity, y=baseHeight, z=heightFalloff, w=extinctionScale
    float4                 g_fogAlbedoAndDistFade;  // rgb=albedo, a=startFadeDist
    float4                 g_phaseAndDoorway;       // x=gFwd, y=gBack, z=fwdWeight, w=doorwayBoost
    float4                 g_noiseScaleAndScroll;   // x=worldScale, y=strength, z=scrollSpeed, w=gLocal
    uint4                  g_countsAndTile;         // x=localFogCount, y=smokeCount, z=tileW, w=tileH
    RtAirAmbientVolumeDesc g_airAmbient;
    RtWorldLightGridDesc   g_lightGrid;
    RtFluidGridDesc        g_groundFogGrid;
    RtFluidGridDesc        g_windFluidGrid;
    RtSmokeVolumeGpu       g_smokes[RT_MAX_SMOKES];
    RtLocalFogVolumeGpu    g_localFogs[kMaxLocalFogVolumes];
};

// Flags in g_froxelDimsAndFlags.w
static const uint kFroxelFlagParticleShadows = 1u << 0;
static const uint kFroxelFlagWindRefitActive = 1u << 1;
static const uint kFroxelFlagHasGlass        = 1u << 2;
static const uint kFroxelFlagHasStageD       = 1u << 3;
static const uint kFroxelFlagHistoryValid    = 1u << 4;
static const uint kFroxelFlagLightShafts     = 1u << 5;
static const uint kFroxelFlagAlyxStyle       = 1u << 6;

// ----------------------------------------------------------------------------
// Space 0 SRVs, UAVs & Static Samplers
// ----------------------------------------------------------------------------
RaytracingAccelerationStructure g_sceneTlas           : register(t0, space0);
StructuredBuffer<RayInstanceInfo> g_instances         : register(t1, space0);
StructuredBuffer<RayMaterial>     g_materials         : register(t2, space0);
StructuredBuffer<UnifiedLight>    g_lights            : register(t3, space0);
StructuredBuffer<uint>            g_worldLightGrid    : register(t4, space0); // Flat stride-16: [count, id0..id14] (matches RtDirectLight)
Texture2D<uint>                   g_matMetaNg         : register(t5, space0); // Optional R32_UINT RT_MatMeta_Ng (reversed-Z viewmodel guard)
Texture3D<float4>                 g_airAmbientSh0     : register(t6, space0); // R channel L0+L1xyz
Texture3D<float4>                 g_airAmbientSh1     : register(t7, space0); // G channel L0+L1xyz
Texture3D<float4>                 g_airAmbientSh2     : register(t8, space0); // B channel L0+L1xyz
Texture3D<float>                  g_fogNoise3D        : register(t9, space0);
Texture2D<float4>                 g_groundFogFluid    : register(t10, space0);
Texture2D<float4>                 g_windFluid         : register(t11, space0);
Texture2D<float>                  g_sceneDepth        : register(t12, space0);
Texture2D<float>                  g_froxelHiZ         : register(t13, space0);
Texture3D<float4>                 g_vbufDensityIn     : register(t14, space0);
Texture3D<float4>                 g_vbufScatterPrev   : register(t15, space0);
Texture3D<float4>                 g_vbufIntegratedIn  : register(t16, space0);
Texture2D<float4>                 g_litOpaqueHdr      : register(t17, space0);
Texture2D<float4>                 g_sceneHdrStageD    : register(t18, space0);
Texture2D<float>                  g_smokeAbsorbance   : register(t19, space0);
Texture2D<float>                  g_glassDepth        : register(t20, space0);
Texture2D<float4>                 g_glassLitHdr       : register(t21, space0);

RWTexture2D<float4> g_outSmokeDirectAtlas : register(u0, space0);
RWTexture2D<float>  g_outFroxelHiZ        : register(u1, space0);
RWTexture3D<float4> g_outVbufDensity      : register(u2, space0);
RWTexture3D<float4> g_outVbufScatter      : register(u3, space0);
RWTexture3D<float4> g_outVbufIntegrated   : register(u4, space0);
RWTexture2D<float4> g_outCompositeHdr     : register(u5, space0);

// Bindless SM 6.5 tables (global heap start, pure 32-bit indices)
Texture2D<float4>            g_bindlessTex[]     : register(t0, space1);
StructuredBuffer<RayVertex>  g_bindlessVerts[]   : register(t0, space2);
StructuredBuffer<uint>       g_bindlessIndices[] : register(t0, space3);
ByteAddressBuffer            g_bindlessTriMats[] : register(t0, space4);

SamplerState sLinearClamp : register(s0, space0);
SamplerState sLinearWrap  : register(s1, space0);
SamplerState sPointClamp  : register(s2, space0);

// ----------------------------------------------------------------------------
// Deterministic Hashing & Low-Discrepancy Jitter Helpers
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

float3 R3Jitter(uint3 coord, uint frameIdx, uint sampleIdx) {
    uint seed = WangHash(coord.x + coord.y * 1973u + coord.z * 9277u + (frameIdx * 17u + sampleIdx) * 26699u);
    float3 r;
    r.x = Rand01(seed);
    r.y = Rand01(seed);
    r.z = Rand01(seed);
    return r;
}

// ----------------------------------------------------------------------------
// Depth / Froxel Coordinate Mapping (Exponential Z, Reverse-Z Aware)
// ----------------------------------------------------------------------------
bool IsViewmodelPixel(int3 px) {
    return (g_matMetaNg.Load(px) & RT_GBUF_FLAG_VIEWMODEL) != 0u;
}

bool IsSkyDepth(float rawDepth) {
    float minD = g_frame.depthParams.x;
    float span = g_frame.depthParams.y;
    bool rev   = g_frame.depthParams.z > 0.5;
    return rev ? (rawDepth <= minD + 1e-6) : (rawDepth >= minD + span - 1e-6);
}

float3 UnprojectScreenPos(float2 uv, float rawDepth, out bool valid) {
    valid = !IsSkyDepth(rawDepth);
    float minD = g_frame.depthParams.x;
    float span = max(g_frame.depthParams.y, 1e-6);
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float normZ = (rawDepth - minD) / span;
    float4 h = mul(g_frame.invViewProj, float4(ndc, normZ, 1.0));
    if (abs(h.w) <= 1e-8) {
        valid = false;
        return g_frame.cameraPosAndTime.xyz;
    }
    float3 p = h.xyz / h.w;
    if (!all(isfinite(p))) {
        valid = false;
        return g_frame.cameraPosAndTime.xyz;
    }
    return p;
}

// Slice edge depth along camera forward axis (exponential distribution).
float FroxelSliceToLinearDepth(float sliceF, float sliceCount) {
    float zNear = max(g_depthRangeAndTemporal.x, 1.0);
    float zFar  = max(g_depthRangeAndTemporal.y, zNear + 1.0);
    float t     = saturate(sliceF / max(sliceCount, 1.0));
    return zNear * pow(zFar / zNear, t);
}

float LinearDepthToFroxelW(float linearDepth) {
    float zNear = max(g_depthRangeAndTemporal.x, 1.0);
    float zFar  = max(g_depthRangeAndTemporal.y, zNear + 1.0);
    float d     = clamp(linearDepth, zNear, zFar);
    return log2(d / zNear) / max(log2(zFar / zNear), 1e-5);
}

float3 FroxelCellWorldPos(float2 uv, float linearDepth) {
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 farH = mul(g_frame.invViewProj, float4(ndc, g_frame.depthParams.z > 0.5 ? 0.01 : 0.99, 1.0));
    float3 camPos = g_frame.cameraPosAndTime.xyz;
    float3 rayDir = normalize(farH.xyz / max(abs(farH.w), 1e-6) * (farH.w < 0.0 ? -1.0 : 1.0) - camPos);
    float cosFwd = max(dot(rayDir, g_frame.cameraForwardAndFov.xyz), 0.15);
    return camPos + rayDir * (linearDepth / cosFwd);
}

float3 FroxelWorldToUvw(float3 worldPos, row_major float4x4 viewProjMat, float3 camPos, float3 camFwd, out bool inBounds) {
    float4 clip = mul(viewProjMat, float4(worldPos, 1.0));
    if (clip.w <= 1e-5) {
        inBounds = false;
        return float3(-1.0, -1.0, -1.0);
    }
    float2 ndc = clip.xy / clip.w;
    float2 uv  = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    float linZ = dot(worldPos - camPos, camFwd);
    float w    = LinearDepthToFroxelW(linZ);
    inBounds   = all(uv >= 0.0) && all(uv <= 1.0) && (linZ >= g_depthRangeAndTemporal.x) && (linZ <= g_depthRangeAndTemporal.y);
    return float3(uv, w);
}

// ----------------------------------------------------------------------------
// Henyey-Greenstein & Dual-Lobe Mie Phase Functions
// ----------------------------------------------------------------------------
float HenyeyGreenstein(float cosTheta, float g) {
    float g2 = g * g;
    float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4);
    return (1.0 - g2) / (4.0 * kPi * denom * sqrt(denom));
}

float DualLobeMiePhase(float cosTheta) {
    if ((g_froxelDimsAndFlags.w & kFroxelFlagAlyxStyle) != 0u) {
        // Half-Life: Alyx dual-lobe HG phase (creamy wrap + crisp forward god-ray cone)
        float gAlyx = lerp(0.45, 0.82, saturate(g_phaseAndDoorway.x));
        float pFwd  = HenyeyGreenstein(cosTheta, gAlyx);
        float pBack = HenyeyGreenstein(cosTheta, -0.25);
        return lerp(0.24 / (4.0 * kPi), 0.82 * pFwd + 0.18 * pBack, 0.85);
    }
    // 3-term multi-scatter Mie phase:
    //   1. Strong forward golden halo (gFwd ~ 0.80) for sun/doorway shafts facing camera
    //   2. Broad side-scattering shaft lobe (gMid = 0.36) so cross-lit roof-eave & tree-canopy beams pop visibly
    //   3. Soft back-scatter wrap (gBack ~ -0.18) for front-lit mist depth
    float pFwd  = HenyeyGreenstein(cosTheta, clamp(g_phaseAndDoorway.x, -0.95, 0.95));
    float pMid  = HenyeyGreenstein(cosTheta, 0.36);
    float pBack = HenyeyGreenstein(cosTheta, clamp(g_phaseAndDoorway.y, -0.95, 0.95));
    float fwdW  = saturate(g_phaseAndDoorway.z);
    return pFwd * (fwdW * 0.65) + pMid * (fwdW * 0.35 + 0.16) + pBack * max(1.0 - fwdW, 0.10);
}

float LocalLightFogPhase(float cosTheta, float localG) {
    if (localG <= -1.5)
        return 1.0 / (4.0 * kPi);
    if ((g_froxelDimsAndFlags.w & kFroxelFlagAlyxStyle) != 0u) {
        float gFwd = lerp(0.45, 0.80, saturate(localG));
        return lerp(0.24 / (4.0 * kPi),
                    0.78 * HenyeyGreenstein(cosTheta, gFwd) + 0.22 * HenyeyGreenstein(cosTheta, -0.25),
                    0.85);
    }
    return HenyeyGreenstein(cosTheta, localG);
}

// ----------------------------------------------------------------------------
// #50 Air Ambient L1 SH Consumer (Hardware Trilinear + Physical Sky Fallback)
// Never touches surface-only SHaRC hash grid (zero mid-air hash misses!).
// ----------------------------------------------------------------------------
float3 EvalEnvFallbackL1SH(float3 dir) {
    float3 d = normalize(dir);
    float4 shBasis = float4(1.0, d.y, d.z, d.x);
    float3 c;
    c.r = dot(float4(g_airAmbient.envShL0.r, g_airAmbient.envShL1R.xyz), shBasis);
    c.g = dot(float4(g_airAmbient.envShL0.g, g_airAmbient.envShL1G.xyz), shBasis);
    c.b = dot(float4(g_airAmbient.envShL0.b, g_airAmbient.envShL1B.xyz), shBasis);
    // If caller left envShL0 unpopulated (0), synthesize physical sky-horizon haze from HdriLightingParams
    // so distant buildings & skylines (2000..6400 HU) fade into luminous aerial perspective instead of black!
    if (dot(g_airAmbient.envShL0.rgb, float3(1.0, 1.0, 1.0)) < 1e-5) {
        float expScale = max(g_hdri.skyTintAndExposure.a, 0.25);
        float3 skyTint = max(g_hdri.skyTintAndExposure.rgb, float3(0.15, 0.15, 0.15)) * expScale;
        float3 sunDir  = normalize(g_hdri.sunDirAndRadius.xyz + float3(0.0, 0.0, 1e-5));
        float  sunSide = pow(saturate(dot(-d, sunDir) * 0.5 + 0.5), 2.0);
        float3 horizonWarm = lerp(float3(0.42, 0.50, 0.62), float3(0.95, 0.72, 0.44), sunSide * 0.72);
        float3 zenithTint  = float3(0.32, 0.44, 0.62);
        float  upMix       = saturate(d.z * 0.5 + 0.5);
        // Scale to irradiance units (~pi * L_sky) matching RtAirAmbient.hlsl Ramamoorthi-Hanrahan SH
        return lerp(horizonWarm, zenithTint, upMix * 0.55) * skyTint * (kPi * 0.70);
    }
    return max(c, 0.0);
}

float3 SampleAirAmbientL1SH(float3 worldPos, float3 dir) {
    float3 fallback = EvalEnvFallbackL1SH(dir);
    if (g_airAmbient.extentAndValid.w < 0.5)
        return fallback;

    float3 rel = worldPos - g_airAmbient.originAndInvCell.xyz;
    float3 uvw = rel / max(g_airAmbient.extentAndValid.xyz, float3(1.0, 1.0, 1.0));
    float3 edgeDist = min(uvw, 1.0 - uvw);
    float minEdge = min(edgeDist.x, min(edgeDist.y, edgeDist.z));
    float blend = smoothstep(0.0, 0.08, minEdge);
    if (blend <= 1e-4)
        return fallback;

    float3 clampedUvw = saturate(uvw);
    float4 shR = g_airAmbientSh0.SampleLevel(sLinearClamp, clampedUvw, 0.0);
    float4 shG = g_airAmbientSh1.SampleLevel(sLinearClamp, clampedUvw, 0.0);
    float4 shB = g_airAmbientSh2.SampleLevel(sLinearClamp, clampedUvw, 0.0);

    // Directional L1 evaluation weighted slightly isotropic for soft multi-scatter mist
    float3 d = normalize(dir);
    float4 shBasis = float4(1.0, d.y * 0.65, d.z * 0.65, d.x * 0.65);
    float3 volIr = max(float3(dot(shR, shBasis), dot(shG, shBasis), dot(shB, shBasis)), 0.0);
    return lerp(fallback, volIr, blend);
}

// ----------------------------------------------------------------------------
// SM 6.5 Bindless Cutout Alpha & Stained-Glass Shadow RayQuery (#48/#52)
// ----------------------------------------------------------------------------
float ApplyAddressMode(float u, uint mode) {
    if (mode == 1u) { // mirror
        float t = frac(u * 0.5) * 2.0;
        return t > 1.0 ? 2.0 - t : t;
    }
    if (mode == 2u) return saturate(u); // clamp
    return frac(u); // wrap default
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

// Returns RGB shadow transmittance (1 = lit, 0 = blocked, colored RGB through stained glass).
// Respects canonical #48 InstanceMask (0xAF / 0x2F), wind-refitted alpha foliage,
// skips INST_EMISSIVE_ONLY, and optionally attenuates through INST_PARTICLE_SMOKE.
float3 TraceVolumetricShadowRay(float3 origin, float3 dir, float tMin, float tMax, uint traceMask, bool allowParticles) {
    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = tMin;
    ray.TMax      = tMax;

    float3 transmittance = float3(1.0, 1.0, 1.0);
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_sceneTlas, RAY_FLAG_NONE, traceMask, ray);

    uint maxSteps = 24u;
    while (q.Proceed() && maxSteps > 0u) {
        --maxSteps;
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
            continue;

        uint instId = q.CandidateInstanceID();
        if (instId >= g_frame.sceneCounts.x)
            continue;
        RayInstanceInfo inst = g_instances[instId];

        // Non-shadow-casting emissive panels never occlude volumetric light
        if ((inst.flags & RT_INST_FLAG_EMISSIVE_ONLY) != 0u)
            continue;

        // Optional particle shadow attenuation
        if ((inst.flags & RT_INST_FLAG_PARTICLE_SMOKE) != 0u) {
            if (!allowParticles)
                continue;
            RayMaterial pMat;
            float alpha = SampleBindlessCutoutAlpha(inst, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), pMat);
            transmittance *= saturate(1.0 - alpha * 0.65);
            if (max(transmittance.r, max(transmittance.g, transmittance.b)) < 0.01) {
                q.CommitNonOpaqueTriangleHit();
                return float3(0.0, 0.0, 0.0);
            }
            continue;
        }

        // Stained glass colored transmittance (does not terminate ray)
        if ((inst.flags & RT_INST_FLAG_STAINED_GLASS) != 0u) {
            RayMaterial gMat;
            float alpha = SampleBindlessCutoutAlpha(inst, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), gMat);
            float3 tint = lerp(float3(1.0, 1.0, 1.0), gMat.albedoTint.rgb, saturate(alpha * max(gMat.translucency, 0.5)));
            transmittance *= tint;
            continue;
        }

        // Alpha-tested cutout foliage / fences / grates (wind-refitted animFoliageBlas!)
        RayMaterial cMat;
        float alpha = SampleBindlessCutoutAlpha(inst, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), cMat);
        float cutoff = cMat.albedoTint.w > 0.0 ? cMat.albedoTint.w : 0.5;
        if (alpha >= cutoff) {
            q.CommitNonOpaqueTriangleHit();
            return float3(0.0, 0.0, 0.0);
        }
    }

    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        return float3(0.0, 0.0, 0.0);
    return transmittance;
}

// ----------------------------------------------------------------------------
// UnifiedLight Volumetric Contribution (Point / Spot / Rect Doorway / Sphere)
// ----------------------------------------------------------------------------
float3 EvalUnifiedLightAtPoint(UnifiedLight L, float3 worldPos, out float3 outToLight, out float outDist) {
    uint typeFlags = asuint(L.posAndType.w);
    uint lightType = typeFlags & 0xFFu;
    float maxRange = max(L.colorAndRange.a, 1.0);

    float3 delta = L.posAndType.xyz - worldPos;
    float3 lightPos = L.posAndType.xyz;

    // Closest point on rect area / glowing doorway portal for realistic volumetric doorway cones
    if (lightType == RT_LIGHT_TYPE_RECT_AREA || lightType == RT_LIGHT_TYPE_EMISSIVE_CARD) {
        float3 fwd   = normalize(L.dirAndConeOrW.xyz);
        float3 right = normalize(L.rightAndInnerOrH.xyz);
        float3 up    = normalize(cross(fwd, right));
        float halfW  = max(L.dirAndConeOrW.w, 1.0);
        float halfH  = max(L.rightAndInnerOrH.w, 1.0);
        float3 rel   = worldPos - L.posAndType.xyz;
        float cx = clamp(dot(rel, right), -halfW, halfW);
        float cy = clamp(dot(rel, up), -halfH, halfH);
        lightPos = L.posAndType.xyz + right * cx + up * cy;
        delta = lightPos - worldPos;
    }

    float distSq = dot(delta, delta);
    float dist   = sqrt(max(distSq, 1e-4));
    outDist      = dist;
    outToLight   = delta / dist;

    if (dist >= maxRange)
        return float3(0.0, 0.0, 0.0);

    // Smooth Frostbite windowing attenuation
    float ratio  = dist / maxRange;
    float ratio2 = ratio * ratio;
    float win    = saturate(1.0 - ratio2 * ratio2);
    win *= win;

    // Physically matched volumetric solid-angle attenuation (exact parity with RtRestirDi.hlsl:497-555!):
    //   RECT_AREA / EMISSIVE_CARD store surface radiance (flux*10 / area) -> multiply by area = 4*halfW*halfH.
    //   POINT / SPHERE_AREA store Relight::Power (flux*10 / r^2) with r = dirAndConeOrW.w -> multiply by r^2.
    //   SPOT stores Relight::Power (flux*10 / r^2) with canonical r = 16 HU (RelightMath.h:34) -> multiply by r^2.
    float atten;
    if (lightType == RT_LIGHT_TYPE_RECT_AREA || lightType == RT_LIGHT_TYPE_EMISSIVE_CARD) {
        float halfW = max(L.dirAndConeOrW.w, 1.0);
        float halfH = max(L.rightAndInnerOrH.w, 1.0);
        float area  = 4.0 * halfW * halfH;
        // Softened volumetric solid-angle kernel capped at <= 2*pi sr near the emitter face
        atten = win * min(area / max(distSq + area * 0.25 + 1024.0, 256.0), 2.0 * kPi);
    } else {
        float radius = (lightType == RT_LIGHT_TYPE_POINT || lightType == RT_LIGHT_TYPE_SPHERE_AREA)
                     ? clamp(L.dirAndConeOrW.w, 1.0, 256.0) : 16.0;
        float r2 = radius * radius;
        // Softened volumetric kernel avoids harsh point spikes while matching RtRestirDi far-field flux
        atten = win * (r2 / max(distSq + r2 + 1024.0, 256.0));
    }

    // Spot / Area hemisphere falloff
    if (lightType == RT_LIGHT_TYPE_SPOT) {
        float3 fwd = normalize(L.dirAndConeOrW.xyz);
        float cosAng = dot(-outToLight, fwd);
        float cosOuter = L.dirAndConeOrW.w;
        float cosInner = max(L.rightAndInnerOrH.w, cosOuter + 1e-4);
        float cone = smoothstep(cosOuter, cosInner, cosAng);
        atten *= cone;
    } else if (lightType == RT_LIGHT_TYPE_RECT_AREA || lightType == RT_LIGHT_TYPE_EMISSIVE_CARD) {
        float3 fwd = normalize(L.dirAndConeOrW.xyz);
        float facing = dot(-outToLight, fwd);
        if ((typeFlags & RT_LIGHT_FLAG_TWO_SIDED) != 0u)
            facing = abs(facing);
        atten *= saturate(facing);
        if ((typeFlags & RT_LIGHT_FLAG_DOORWAY_PORTAL) != 0u)
            atten *= max(g_phaseAndDoorway.w, 1.0);
    }

    return L.colorAndRange.rgb * atten;
}

// Clustered World-Space Light Grid RIS (1-2 shadowed winners per froxel/smoke voxel)
float3 EvaluateClusteredLocalLightsRIS(
    float3 worldPos,
    float3 viewDir,
    float  localG,
    uint   traceMask,
    bool   allowParticles,
    bool   traceShadows,
    inout uint rngState)
{
    uint totalLights = min(g_frame.modeAndFlags.w, 2048u);
    if (totalLights == 0u)
        return float3(0.0, 0.0, 0.0);

    uint cellBase   = 0u;
    uint cellCount  = 0u;
    bool useGrid    = (g_lightGrid.flagsAndCount.x != 0u) && (g_lightGrid.originAndInvCell.w > 0.0);

    if (useGrid) {
        float3 cellF = (worldPos - g_lightGrid.originAndInvCell.xyz) * g_lightGrid.originAndInvCell.w;
        int3 cellI   = int3(floor(cellF));
        int3 dims    = int3(g_lightGrid.dimsAndMaxPerCell.xyz);
        if (any(cellI < 0) || any(cellI >= dims))
            return float3(0.0, 0.0, 0.0);
        uint flatIdx    = (uint(cellI.z) * uint(dims.y) + uint(cellI.y)) * uint(dims.x) + uint(cellI.x);
        uint cellStride = max(g_lightGrid.dimsAndMaxPerCell.w, 16u);
        cellBase        = flatIdx * cellStride;
        cellCount       = min(g_worldLightGrid[cellBase], cellStride - 1u);
        if (cellCount == 0u)
            return float3(0.0, 0.0, 0.0);
    } else {
        cellCount = min(totalLights, 32u);
    }

    // 2 independent RIS samples on multi-lamp cells (Balanced/High/Offline) for smooth multi-lamp fog glow
    uint risSamples = (cellCount >= 3u && g_frame.modeAndFlags.x != RT_QUALITY_PERF) ? 2u : 1u;
    float3 accumLocal = float3(0.0, 0.0, 0.0);

    for (uint rs = 0u; rs < risSamples; ++rs) {
        float  weightSum    = 0.0;
        float  chosenW      = 0.0;
        uint   chosenIdx    = RT_INVALID_INDEX;
        float3 chosenRad    = float3(0.0, 0.0, 0.0);
        float3 chosenDir    = float3(0.0, 0.0, 1.0);
        float  chosenDist   = 0.0;
        bool   chosenShadow = false;

        for (uint i = 0u; i < cellCount; ++i) {
            uint lightIdx = useGrid ? g_worldLightGrid[cellBase + 1u + i] : i;
            if (lightIdx >= totalLights)
                continue;
            UnifiedLight L = g_lights[lightIdx];
            // Skip bounce-only GI fill portals (RT_LIGHT_FLAG_INDIRECT_ONLY): never emit direct volumetric light cones
            if ((asuint(L.posAndType.w) & RT_LIGHT_FLAG_INDIRECT_ONLY) != 0u)
                continue;
            float3 toL;
            float distL;
            float3 irr = EvalUnifiedLightAtPoint(L, worldPos, toL, distL);
            float phase = LocalLightFogPhase(dot(viewDir, toL), localG);
            float3 contrib = irr * phase;
            float w = dot(contrib, float3(0.2126, 0.7152, 0.0722));
            if (w <= 1e-6)
                continue;
            weightSum += w;
            if (Rand01(rngState) * weightSum <= w) {
                chosenW      = w;
                chosenIdx    = lightIdx;
                chosenRad    = contrib;
                chosenDir    = toL;
                chosenDist   = distL;
                chosenShadow = (asuint(L.posAndType.w) & RT_LIGHT_FLAG_CASTS_SHADOW) != 0u;
            }
        }

        if (chosenIdx != RT_INVALID_INDEX && chosenW > 1e-6) {
            float3 vis = float3(1.0, 1.0, 1.0);
            if (traceShadows && chosenShadow && chosenDist > 12.0) {
                vis = TraceVolumetricShadowRay(worldPos, chosenDir, 1.0, max(chosenDist - 12.0, 1.0), traceMask, allowParticles);
            }
            accumLocal += chosenRad * vis * (weightSum / chosenW);
        }
    }

    return accumLocal / float(risSamples);
}

// ============================================================================
// ENTRY 1 (Sync A): SmokeVolumeLightCS
// 16x16x16 per active CS2 smoke grenade -> 256x128 RGBA16F Texture2D
// Packing: x = vz * 16 + vx [0..255], y = smokeIdx * 16 + vy [0..127]
// ============================================================================
[numthreads(4, 4, 4)]
void SmokeVolumeLightCS(uint3 dtid : SV_DispatchThreadID) {
    uint smokeCount = min(g_countsAndTile.y, RT_MAX_SMOKES);
    uint smokeIdx   = dtid.x / kSmokeGridDim;
    uint vx         = dtid.x % kSmokeGridDim;
    uint vy         = dtid.y;
    uint vz         = dtid.z;

    if (smokeIdx >= smokeCount || vy >= kSmokeGridDim || vz >= kSmokeGridDim)
        return;

    RtSmokeVolumeGpu sm = g_smokes[smokeIdx];
    float radius = max(sm.centerAndRadius.w, 8.0);
    float3 uvw   = (float3(vx, vy, vz) + 0.5) / float(kSmokeGridDim);
    float3 worldPos = sm.centerAndRadius.xyz + (uvw * 2.0 - 1.0) * radius;

    bool allowParticles = (g_froxelDimsAndFlags.w & kFroxelFlagParticleShadows) != 0u;
    uint traceMask      = allowParticles ? RT_TRACE_WORLD_SHADOW : RT_TRACE_WORLD_SHADOW_NO_FX;

    // 1. Direct Sun + Wind-Refitted Alpha Foliage + Stained Glass
    float3 sunDir = normalize(g_hdri.sunDirAndRadius.xyz);
    float3 sunVis = TraceVolumetricShadowRay(worldPos, sunDir, 1.0, 12000.0, traceMask, false);
    float3 directIrr = g_hdri.sunColorAndSolidAngle.rgb * sunVis;

    // 2. RIS Local / Doorway / Muzzle-Flash Light
    uint rng = WangHash(dtid.x + dtid.y * 257u + dtid.z * 4099u + g_frame.renderDims.z * 65537u);
    // localG = -2.0 requests isotropic irradiance for smoke shader phase evaluation
    directIrr += EvaluateClusteredLocalLightsRIS(worldPos, float3(0, 0, 1), -2.0, traceMask, false, true, rng) * (4.0 * kPi);

    float sunScalar = dot(sunVis, float3(0.2126, 0.7152, 0.0722));
    uint2 atlasPx = uint2(vz * kSmokeGridDim + vx, smokeIdx * kSmokeGridDim + vy);
    g_outSmokeDirectAtlas[atlasPx] = float4(min(directIrr, float3(65000.0, 65000.0, 65000.0)), sunScalar);
}

// ============================================================================
// ENTRY 2 (Sync B): BuildFroxelHiZCS
// Downsamples full-res sceneDepth to per-froxel-column max linear depth
// ============================================================================
[numthreads(8, 8, 1)]
void BuildFroxelHiZCS(uint3 dtid : SV_DispatchThreadID) {
    uint2 froxelXY = g_froxelDimsAndFlags.xy;
    if (any(dtid.xy >= froxelXY))
        return;

    uint2 renderDims = max(g_frame.renderDims.xy, uint2(1u, 1u));
    uint2 pxMin = (dtid.xy * renderDims) / froxelXY;
    uint2 pxMax = max(((dtid.xy + 1u) * renderDims + froxelXY - 1u) / froxelXY, pxMin + 1u);
    pxMax = min(pxMax, renderDims);

    // Stride-bounded scan for 4K safety while preserving conservative max linear depth
    uint2 span = pxMax - pxMin;
    uint2 step = max(span / 8u, uint2(1u, 1u));

    float zFar = g_depthRangeAndTemporal.y;
    float maxLinDepth = 0.0;
    float3 camPos = g_frame.cameraPosAndTime.xyz;
    float3 camFwd = g_frame.cameraForwardAndFov.xyz;

    for (uint y = pxMin.y; y < pxMax.y; y += step.y) {
        for (uint x = pxMin.x; x < pxMax.x; x += step.x) {
            int3 samplePx = int3(x, y, 0);
            if (IsViewmodelPixel(samplePx)) {
                // CS2 reversed-Z viewmodels live in [0, 0.1]; never expand Hi-Z column to zFar
                maxLinDepth = max(maxLinDepth, g_depthRangeAndTemporal.x);
                continue;
            }
            float rawD = g_sceneDepth.Load(samplePx);
            if (IsSkyDepth(rawD)) {
                maxLinDepth = zFar;
            } else {
                float2 uv = (float2(x, y) + 0.5) / float2(renderDims);
                bool valid;
                float3 wp = UnprojectScreenPos(uv, rawD, valid);
                float linZ = valid ? max(dot(wp - camPos, camFwd), 0.0) : zFar;
                maxLinDepth = max(maxLinDepth, min(linZ, zFar));
            }
        }
    }

    g_outFroxelHiZ[dtid.xy] = maxLinDepth;
}

// ============================================================================
// ENTRY 3 (Sync B): FroxelDensityCS
// Unifies exponential height fog + 3D wind-scrolled noise + local fog volumes
// + optional GroundFog & WindFluid 2D simulations into VBufferDensity
// ============================================================================
[numthreads(4, 4, 4)]
void FroxelDensityCS(uint3 dtid : SV_DispatchThreadID) {
    uint3 dims = g_froxelDimsAndFlags.xyz;
    if (any(dtid >= dims))
        return;

    float z0 = FroxelSliceToLinearDepth(float(dtid.z), float(dims.z));
    float z1 = FroxelSliceToLinearDepth(float(dtid.z + 1u), float(dims.z));
    float hiZ = g_froxelHiZ.Load(int3(dtid.xy, 0));
    if (z0 > hiZ + (z1 - z0)) {
        g_outVbufDensity[dtid] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float2 uv = (float2(dtid.xy) + 0.5) / float2(dims.xy);
    float zMid = 0.5 * (z0 + z1);
    float3 worldPos = FroxelCellWorldPos(uv, zMid);

    // 1. Global Exponential Height Fog (Hammer Units calibrated: 1000 HU ~ 25.4m)
    // When baseHeight == 0 (unspecified), auto-anchor to street level below the camera so elevated
    // CS2 maps (de_inferno Z~200, de_vertigo Z~11800) keep full street-to-canopy volumetric density
    // while high sky rays climb cleanly above the fog layer so storm clouds stay crisp & high-DR!
    float baseDensity   = max(g_fogHeightAndDensity.x, 0.0) * 0.54;
    float baseHeight    = (abs(g_fogHeightAndDensity.y) < 1e-4)
                        ? (g_frame.cameraPosAndTime.z - 80.0)
                        : g_fogHeightAndDensity.y;
    float heightFalloff = max(g_fogHeightAndDensity.z, 0.0);
    float hDelta        = max(worldPos.z - baseHeight, 0.0);
    // Keep immediate foreground crisp so shadowed arches never get a flat near-camera grey veil
    float distFade      = smoothstep(28.0, max(g_fogAlbedoAndDistFade.a, 48.0), zMid);
    float heightTerm    = exp(-hDelta * heightFalloff);
    float density       = baseDensity * heightTerm * distFade;

    // 2. Animated 3D Volumetric Noise (Half-Life: Alyx opposing drifting air currents OR standard wind-scrolled FBM)
    if (density > 1e-7) {
        if ((g_froxelDimsAndFlags.w & kFroxelFlagAlyxStyle) != 0u) {
            // Opposing drifting dual-octave 3D air currents + contrast stretch (matches EnvironmentClimateShaders.h:1805)
            float t = g_frame.cameraPosAndTime.w;
            float3 qa = (worldPos + float3( 64.0, 12.0,  -8.0) * (t * 0.35)) * 0.0017;
            float3 qb = (worldPos + float3(-14.0, 48.0, -48.0) * (t * 0.28)) * 0.0028;
            float nA0 = g_fogNoise3D.SampleLevel(sLinearWrap, qa, 0.0);
            float nA1 = g_fogNoise3D.SampleLevel(sLinearWrap, qa * 2.03 + float3(0.37, 0.19, 0.53), 0.0);
            float nB  = g_fogNoise3D.SampleLevel(sLinearWrap, qb, 0.0);
            float nMix = 0.65 * (0.62 * nA0 + 0.38 * nA1) + 0.35 * nB;
            float alyxMod = saturate((nMix - 0.5) * 2.8 + 0.5);
            float strength = max(saturate(g_noiseScaleAndScroll.y), 0.50);
            density *= max(0.0, lerp(1.0, 0.35 + 1.30 * alyxMod, strength));
        } else if (g_noiseScaleAndScroll.y > 1e-4) {
            float3 windDir = g_frame.windAndStrength.xyz;
            if (dot(windDir, windDir) < 1e-4) windDir = float3(0.74, 0.67, 0.0);
            float3 windDrift = normalize(windDir) * (g_frame.cameraPosAndTime.w * g_noiseScaleAndScroll.z);
            float3 noiseCoord = (worldPos - windDrift) * g_noiseScaleAndScroll.x;
            float n0 = g_fogNoise3D.SampleLevel(sLinearWrap, noiseCoord, 0.0);
            float n1 = g_fogNoise3D.SampleLevel(sLinearWrap, noiseCoord * 2.13 + float3(0.37, 0.19, 0.53), 0.0);
            float fbm = n0 * 0.65 + n1 * 0.35;
            density *= max(0.0, lerp(1.0, 0.45 + 1.15 * fbm, saturate(g_noiseScaleAndScroll.y)));
        }
    }

    float3 scatterAlbedoSum = g_fogAlbedoAndDistFade.rgb * density;
    float  totalSigmaS      = density;

    // 3. Optional 2D GroundFog Fluid Layer
    if (g_groundFogGrid.heightAndStrength.w > 0.5) {
        float2 gUv = (worldPos.xy - g_groundFogGrid.originCellAndValid.xy) * g_groundFogGrid.originCellAndValid.zw;
        if (all(gUv >= 0.0) && all(gUv <= 1.0)) {
            float gf = g_groundFogFluid.SampleLevel(sLinearClamp, gUv, 0.0).a;
            float hFrac = saturate(1.0 - max(worldPos.z - g_groundFogGrid.heightAndStrength.x, 0.0) / max(g_groundFogGrid.heightAndStrength.y, 8.0));
            float gfSigma = gf * hFrac * hFrac * g_groundFogGrid.heightAndStrength.z;
            scatterAlbedoSum += g_fogAlbedoAndDistFade.rgb * gfSigma;
            totalSigmaS += gfSigma;
        }
    }

    // 4. Optional 2D WindFluid Gust / Rain-Mist Sheets
    if (g_windFluidGrid.heightAndStrength.w > 0.5) {
        float2 wUv = (worldPos.xy - g_windFluidGrid.originCellAndValid.xy) * g_windFluidGrid.originCellAndValid.zw;
        if (all(wUv >= 0.0) && all(wUv <= 1.0)) {
            float wf = g_windFluid.SampleLevel(sLinearClamp, wUv, 0.0).a;
            float hBand = exp(-abs(worldPos.z - g_windFluidGrid.heightAndStrength.x) / max(g_windFluidGrid.heightAndStrength.y, 16.0));
            float wfSigma = wf * hBand * g_windFluidGrid.heightAndStrength.z;
            scatterAlbedoSum += g_fogAlbedoAndDistFade.rgb * wfSigma;
            totalSigmaS += wfSigma;
        }
    }

    // 5. Local Artistic Fog Volumes (Doorway Mist Pockets, Alley Haze)
    uint localCount = min(g_countsAndTile.x, kMaxLocalFogVolumes);
    for (uint i = 0u; i < localCount; ++i) {
        RtLocalFogVolumeGpu vol = g_localFogs[i];
        float3 rel = worldPos - vol.centerAndRadius.xyz;
        float falloff = 0.0;
        if (vol.extentAndFalloff.x > 0.0 && vol.extentAndFalloff.y > 0.0 && vol.extentAndFalloff.z > 0.0) {
            float3 q = abs(rel) / vol.extentAndFalloff.xyz;
            float m = max(q.x, max(q.y, q.z));
            falloff = 1.0 - smoothstep(1.0 - saturate(vol.extentAndFalloff.w), 1.0, m);
        } else {
            float r = length(rel) / max(vol.centerAndRadius.w, 1.0);
            falloff = 1.0 - smoothstep(1.0 - saturate(vol.extentAndFalloff.w), 1.0, r);
        }
        float vSigma = vol.albedoAndDensity.a * falloff * falloff;
        scatterAlbedoSum += vol.albedoAndDensity.rgb * vSigma;
        totalSigmaS += vSigma;
    }

    float sigmaT = totalSigmaS * max(g_fogHeightAndDensity.w, 1.0);
    g_outVbufDensity[dtid] = float4(scatterAlbedoSum, sigmaT);
}

// ============================================================================
// ENTRY 4 (Sync B): FroxelLightInjectCS
// 1-of-4 Temporal Checkerboard DXR Sun + Wind-Refitted Alpha Foliage +
// Clustered Doorway/Local RIS + #50 SampleAirAmbientL1SH (zero 3rd ray!)
// ============================================================================
[numthreads(4, 4, 4)]
void FroxelLightInjectCS(uint3 dtid : SV_DispatchThreadID) {
    uint3 dims = g_froxelDimsAndFlags.xyz;
    if (any(dtid >= dims))
        return;

    float z0 = FroxelSliceToLinearDepth(float(dtid.z), float(dims.z));
    float z1 = FroxelSliceToLinearDepth(float(dtid.z + 1u), float(dims.z));
    float hiZ = g_froxelHiZ.Load(int3(dtid.xy, 0));
    if (z0 > hiZ + (z1 - z0)) {
        g_outVbufScatter[dtid] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float4 dens = g_vbufDensityIn.Load(int4(dtid, 0));
    float3 sigmaS = dens.rgb;
    float  sigmaT = dens.a;

    // Early-out empty/zero-density froxels BEFORE temporal matrix reprojection & 3D texture fetches!
    float maxSigmaS = max(sigmaS.r, max(sigmaS.g, sigmaS.b));
    if (maxSigmaS <= 1e-7 && sigmaT <= 1e-7) {
        g_outVbufScatter[dtid] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float2 uvCenter = (float2(dtid.xy) + 0.5) / float2(dims.xy);
    float  zCenter  = 0.5 * (z0 + z1);
    float3 worldCenter = FroxelCellWorldPos(uvCenter, zCenter);

    // Temporal reprojection from previous frame
    bool isOffline     = (g_frame.modeAndFlags.x == RT_QUALITY_OFFLINE);
    bool cameraCut     = (g_frame.modeAndFlags.z & RT_DIRTY_CAMERA_CUT) != 0u;
    bool historyValid  = (g_froxelDimsAndFlags.w & kFroxelFlagHistoryValid) != 0u;
    bool lightingDirty = (g_frame.modeAndFlags.z & (RT_DIRTY_SUN | RT_DIRTY_LIGHTS | RT_DIRTY_SKY_TRANSFORM | RT_DIRTY_GI_ALBEDO)) != 0u;

    float4 prevScatter = float4(0.0, 0.0, 0.0, 0.0);
    float  historyWeight = 0.0;

    if (historyValid && !isOffline && !cameraCut) {
        // Reconstruct exact previous-frame camera forward axis from prevInvViewProj
        float4 prevFarH = mul(g_frame.prevInvViewProj, float4(0.0, 0.0, g_frame.depthParams.z > 0.5 ? 0.01 : 0.99, 1.0));
        float3 prevCamPos = g_frame.prevCameraPosAndDt.xyz;
        float3 prevCamFwd = (abs(prevFarH.w) > 1e-6)
                          ? normalize(prevFarH.xyz / prevFarH.w - prevCamPos)
                          : g_frame.cameraForwardAndFov.xyz;
        bool inPrevBounds;
        float3 prevUvw = FroxelWorldToUvw(
            worldCenter,
            g_frame.prevViewProj,
            prevCamPos,
            prevCamFwd,
            inPrevBounds);
        if (inPrevBounds) {
            prevScatter = g_vbufScatterPrev.SampleLevel(sLinearClamp, prevUvw, 0.0);
            if (all(isfinite(prevScatter))) {
                historyWeight = 1.0;
            } else {
                prevScatter = float4(0.0, 0.0, 0.0, 0.0);
            }
        }
    }

    // 1-of-4 temporal checkerboard ray update (force-trace 100% on Frame 0 / cut / disocclusion / offline)
    uint frameIdx = g_frame.renderDims.z;
    bool checkerActive = (((dtid.x + dtid.y + dtid.z) & 3u) == (frameIdx & 3u));
    bool shouldTrace   = isOffline || !historyValid || (historyWeight < 0.5) || checkerActive;

    if (!shouldTrace) {
        // Carry temporally reprojected scatter while tracking current-frame extinction density immediately
        g_outVbufScatter[dtid] = float4(prevScatter.rgb, sigmaT);
        return;
    }

    bool allowParticles = (g_froxelDimsAndFlags.w & kFroxelFlagParticleShadows) != 0u;
    bool lightShafts    = (g_froxelDimsAndFlags.w & kFroxelFlagLightShafts) != 0u;
    uint traceMask      = allowParticles ? RT_TRACE_WORLD_SHADOW : RT_TRACE_WORLD_SHADOW_NO_FX;
    uint spp            = isOffline ? clamp(uint(g_depthRangeAndTemporal.w + 0.5), 4u, 8u) : 1u;
    float lightScatterGain = ((g_lightGrid.flagsAndCount.w & 1u) != 0u)
                           ? clamp(asfloat(g_lightGrid.flagsAndCount.z), 0.0, 8.0) : 1.0;

    float3 sunDir = normalize(g_hdri.sunDirAndRadius.xyz);
    float3 camPos = g_frame.cameraPosAndTime.xyz;
    float3 accumInScatter = float3(0.0, 0.0, 0.0);

    for (uint s = 0u; s < spp; ++s) {
        float3 jit = R3Jitter(dtid, frameIdx, s);
        float2 uvJit = (float2(dtid.xy) + jit.xy) / float2(dims.xy);
        float  zJit  = FroxelSliceToLinearDepth(float(dtid.z) + jit.z, float(dims.z));
        float3 samplePos = FroxelCellWorldPos(uvJit, zJit);

        float3 viewDir = normalize(samplePos - camPos); // camera -> froxel

        // Ray 1: Coherent parallel sun + wind-refitted alpha foliage + stained glass (gated on kFroxelFlagLightShafts)
        float3 sunVis   = lightShafts
                        ? TraceVolumetricShadowRay(samplePos, sunDir, 0.5, 16000.0, traceMask, allowParticles)
                        : float3(1.0, 1.0, 1.0);
        float  cosSun   = dot(viewDir, sunDir);
        float  sunPhase = DualLobeMiePhase(cosSun);
        float3 sunLight = g_hdri.sunColorAndSolidAngle.rgb * sunVis * (sunPhase * 1.50 * lightScatterGain);

        // Ray 2: Clustered map & SceneObjects lamps + doorway portals RIS (1-2 samples, 0 rays when cell empty)
        // Calibrated to Half-Life: Alyx local-light volumetric scatter (EnvironmentClimateShaders.h:2711-2722)
        // with soft Reinhard shoulder so lamps glow visibly in mist without blowing out near bulbs.
        uint rng = WangHash(dtid.x + dtid.y * 257u + dtid.z * 65537u + (frameIdx * 8u + s) * 1973u);
        float3 localLight = EvaluateClusteredLocalLightsRIS(
            samplePos, viewDir, g_noiseScaleAndScroll.w, traceMask, allowParticles, lightShafts, rng) * (9.5 * lightScatterGain);
        localLight = localLight / (1.0 + localLight * 0.16);

        // 0-Ray Multi-Bounce & Aerial Perspective Mist via #50 Air Ambient L1 SH
        // Distance-ramp ambient scatter (zero flat grey veil on foreground shadows < 260 HU; smooth depth mist in background!)
        float ambientDistRamp = smoothstep(260.0, 1250.0, zJit);
        float3 airAmbient = SampleAirAmbientL1SH(samplePos, -viewDir) * ((0.22 / kPi) * ambientDistRamp);

        accumInScatter += sigmaS * (sunLight + localLight + airAmbient);
    }

    float3 currScatter = accumInScatter / float(spp);
    currScatter = all(isfinite(currScatter)) ? clamp(currScatter, 0.0, 65000.0) : float3(0.0, 0.0, 0.0);

    float alpha = saturate(g_depthRangeAndTemporal.z);
    if (isOffline || !historyValid || historyWeight < 0.5)
        alpha = 1.0;
    else if (lightingDirty)
        alpha = max(alpha, 0.65);

    float4 blended = lerp(prevScatter, float4(currScatter, sigmaT), alpha);
    g_outVbufScatter[dtid] = blended;
}

// ============================================================================
// ENTRY 5 (Sync B): FroxelIntegrateCS
// Hillaire 2015 analytical energy-conserving front-to-back slice accumulation
// ============================================================================
[numthreads(8, 8, 1)]
void FroxelIntegrateCS(uint3 dtid : SV_DispatchThreadID) {
    uint3 dims = g_froxelDimsAndFlags.xyz;
    if (any(dtid.xy >= dims.xy))
        return;

    // Exact ray-length correction (ds_ray = ds_z / cosFwd) so wide-FOV edges match center fog depth
    float2 uvCol = (float2(dtid.xy) + 0.5) / float2(dims.xy);
    float2 ndcCol = float2(uvCol.x * 2.0 - 1.0, 1.0 - uvCol.y * 2.0);
    float4 farH = mul(g_frame.invViewProj, float4(ndcCol, g_frame.depthParams.z > 0.5 ? 0.01 : 0.99, 1.0));
    float3 camPos = g_frame.cameraPosAndTime.xyz;
    float3 rayDir = normalize(farH.xyz / max(abs(farH.w), 1e-6) * (farH.w < 0.0 ? -1.0 : 1.0) - camPos);
    float invCosFwd = 1.0 / max(dot(rayDir, g_frame.cameraForwardAndFov.xyz), 0.25);

    float3 accumScatter = float3(0.0, 0.0, 0.0);
    float  accumTrans   = 1.0;
    float  prevZ        = FroxelSliceToLinearDepth(0.0, float(dims.z));

    for (uint z = 0u; z < dims.z; ++z) {
        float nextZ = FroxelSliceToLinearDepth(float(z + 1u), float(dims.z));
        float ds    = max(nextZ - prevZ, 1e-4) * invCosFwd;
        prevZ       = nextZ;

        float4 sVal    = g_vbufScatterPrev.Load(int4(dtid.xy, z, 0));
        float3 inScat  = max(sVal.rgb, 0.0);
        float  sigmaT  = max(sVal.a, 0.0);

        float  sliceTrans = exp(-sigmaT * ds);
        float3 sliceScat  = (sigmaT > 1e-5)
                          ? ((inScat - inScat * sliceTrans) / sigmaT)
                          : (inScat * ds);

        accumScatter += accumTrans * sliceScat;
        accumTrans   *= sliceTrans;

        g_outVbufIntegrated[uint3(dtid.xy, z)] = float4(
            min(accumScatter, float3(65000.0, 65000.0, 65000.0)),
            saturate(accumTrans));
    }
}

// ============================================================================
// ENTRY 6 (Sync B): FroxelCompositeCS
// Exact Linear-HDR Pre-Tonemap Composite with MBOIT Smoke & Glass Depth Split
//
// Invariant: litOpaqueHdr stayed UNFOGGED across Sync A -> Stage D.
//   T_smoke      = exp(-b0)
//   L_transOnly  = max(0, sceneHdrStageD - litOpaqueHdr * T_smoke)
//   Behind smoke : T_behind = T_opaque / max(T_entry, 1e-4)
//                  S_behind = max(0, (S_opaque - S_entry) / max(T_entry, 1e-4))
//   Final        = ((litOpaqueHdr * T_behind + S_behind) * T_smoke + L_transOnly) * T_entry + S_entry
// ============================================================================
float4 SampleFroxelIntegrated(float2 uv, float linearDepth) {
    // Linear sampling already interpolates adjacent slices. Offsetting depth
    // per screen pixel imprints stationary stripes on surfaces in dense fog.
    float w = LinearDepthToFroxelW(linearDepth);
    return g_vbufIntegratedIn.SampleLevel(sLinearClamp, float3(uv, w), 0.0);
}

// SmokeRayShare: nearest entry distance along view ray across active CS2 smokes
float FindSmokeEntryDepth(float3 camPos, float3 rayDir, float3 camFwd, float maxLinearDepth) {
    uint smokeCount = min(g_countsAndTile.y, RT_MAX_SMOKES);
    float bestEntry = maxLinearDepth;
    float cosFwd = max(dot(rayDir, camFwd), 0.15);

    for (uint i = 0u; i < smokeCount; ++i) {
        float3 center = g_smokes[i].centerAndRadius.xyz;
        float  r      = max(g_smokes[i].centerAndRadius.w, 1.0);
        float3 oc     = camPos - center;
        float  b      = dot(oc, rayDir);
        float  c      = dot(oc, oc) - r * r;
        float  disc   = b * b - c;
        if (disc <= 0.0)
            continue;
        float sqrtD = sqrt(disc);
        float tNear = max(-b - sqrtD, 0.0);
        float tFar  = -b + sqrtD;
        if (tFar <= 0.0)
            continue;
        float linEntry = tNear * cosFwd;
        bestEntry = min(bestEntry, linEntry);
    }
    return clamp(bestEntry, g_depthRangeAndTemporal.x, maxLinearDepth);
}

void SplitFroxelSegment(float4 farVal, float4 nearVal, out float3 outScatter, out float outTrans) {
    float tNear = max(nearVal.a, 1e-4);
    outTrans   = saturate(farVal.a / tNear);
    outScatter = max((farVal.rgb - nearVal.rgb) / tNear, 0.0);
}

[numthreads(8, 8, 1)]
void FroxelCompositeCS(uint3 dtid : SV_DispatchThreadID) {
    uint2 renderDims = g_frame.renderDims.xy;
    if (any(dtid.xy >= renderDims))
        return;

    int3 px = int3(dtid.xy, 0);
    float2 uv = (float2(dtid.xy) + 0.5) / float2(renderDims);

    float rawDepth = g_sceneDepth.Load(px);
    float3 camPos  = g_frame.cameraPosAndTime.xyz;
    float3 camFwd  = g_frame.cameraForwardAndFov.xyz;
    float  zNear   = g_depthRangeAndTemporal.x;
    float  zFar    = g_depthRangeAndTemporal.y;
    bool   isVm    = IsViewmodelPixel(px);

    float3 rayDir;
    float  dOpaque;
    bool   isSkyPx = false;
    if (isVm) {
        // CS2 reversed-Z viewmodels sit in [0, 0.1]: clamp to zNear so zero distant sky fog paints onto weapons
        float4 farH = mul(g_frame.invViewProj, float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, g_frame.depthParams.z > 0.5 ? 0.01 : 0.99, 1.0));
        rayDir  = normalize(farH.xyz / max(abs(farH.w), 1e-6) * (farH.w < 0.0 ? -1.0 : 1.0) - camPos);
        dOpaque = zNear;
    } else {
        bool validOpaque;
        float3 worldOpaque = UnprojectScreenPos(uv, rawDepth, validOpaque);
        if (validOpaque) {
            float3 delta = worldOpaque - camPos;
            rayDir  = normalize(delta);
            dOpaque = clamp(dot(delta, camFwd), zNear, zFar);
        } else {
            float4 farH = mul(g_frame.invViewProj, float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, g_frame.depthParams.z > 0.5 ? 0.01 : 0.99, 1.0));
            rayDir  = normalize(farH.xyz / max(abs(farH.w), 1e-6) * (farH.w < 0.0 ? -1.0 : 1.0) - camPos);
            dOpaque = zFar;
            isSkyPx = true;
        }
    }

    float4 fogOpaque = isVm ? float4(0.0, 0.0, 0.0, 1.0) : SampleFroxelIntegrated(uv, dOpaque);
    // On sky pixels, integrate strictly through the real near/mid occluder volume (trees, roofs, arches: 780..2200 HU)
    // instead of empty 6400 HU upper sky! This preserves 100% of golden crepuscular shafts streaming through
    // cypress/berry tree canopies while keeping dark overhead storm clouds deep and un-washed!
    if (isSkyPx) {
        float skyElevFade = smoothstep(0.02, 0.30, saturate(rayDir.z));
        float dSkyShaft   = lerp(2200.0, 780.0, skyElevFade);
        float4 fogSky     = SampleFroxelIntegrated(uv, dSkyShaft);
        float3 sunDirSky  = normalize(g_hdri.sunDirAndRadius.xyz + float3(0.0, 0.0, 1e-5));
        float sunCone     = smoothstep(0.68, 0.94, dot(rayDir, sunDirSky));
        float skyGain     = lerp(lerp(0.28, 0.10, skyElevFade), 0.92, sunCone);
        fogOpaque.a       = lerp(max(fogSky.a, 0.76), 1.0, skyElevFade);
        fogOpaque.rgb     = fogSky.rgb * skyGain;
    }

    // Optional volumetric debug view (RT_DEBUG_FROXEL_VOLUMETRICS)
    if (g_frame.modeAndFlags.y == RT_DEBUG_FROXEL_VOLUMETRICS) {
        g_outCompositeHdr[dtid.xy] = float4(fogOpaque.rgb, 1.0);
        return;
    }

    float3 litOpaque = max(g_litOpaqueHdr.Load(px).rgb, 0.0);
    bool   hasStageD = (g_froxelDimsAndFlags.w & kFroxelFlagHasStageD) != 0u;
    float3 stageDHdr = hasStageD ? max(g_sceneHdrStageD.Load(px).rgb, 0.0) : litOpaque;
    float  b0        = hasStageD ? max(g_smokeAbsorbance.Load(px), 0.0) : 0.0;
    float  tSmoke    = exp(-b0);

    // Exact Stage-D transparent emission/in-scatter separation (retires FrontMask/FrontNearby)
    float3 lTransOnly = max(stageDHdr - litOpaque * tSmoke, 0.0);

    bool hasGlassPixel = false;
    float dGlass = dOpaque;
    float4 glassLit = float4(0.0, 0.0, 0.0, 0.0);
    if ((g_froxelDimsAndFlags.w & kFroxelFlagHasGlass) != 0u) {
        float rawGlassD = g_glassDepth.Load(px);
        bool validGlass;
        float3 worldGlass = UnprojectScreenPos(uv, rawGlassD, validGlass);
        if (validGlass) {
            float gLin = clamp(dot(worldGlass - camPos, camFwd), g_depthRangeAndTemporal.x, zFar);
            if (gLin < dOpaque - 0.5) {
                hasGlassPixel = true;
                dGlass        = gLin;
                glassLit      = g_glassLitHdr.Load(px); // .rgb = glass RT reflection+dust, .a = (1 - transmittance)
            }
        }
    }

    bool hasSmoke = (b0 > 1e-3);
    float dEntry = hasSmoke ? FindSmokeEntryDepth(camPos, rayDir, camFwd, dOpaque) : dOpaque;

    float3 finalHdr;
    if (!hasGlassPixel) {
        if (hasSmoke && dEntry < dOpaque - 0.5) {
            float4 fogEntry = SampleFroxelIntegrated(uv, dEntry);
            float3 sBehind;
            float  tBehind;
            SplitFroxelSegment(fogOpaque, fogEntry, sBehind, tBehind);
            float3 lBehindFogged = litOpaque * tBehind + sBehind;
            float3 lAtEntry      = lBehindFogged * tSmoke + lTransOnly;
            finalHdr             = lAtEntry * fogEntry.a + fogEntry.rgb;
        } else {
            // Identity when b0 == 0: litOpaque * T_op + S_op (+ additive VFX)
            finalHdr = litOpaque * fogOpaque.a + fogOpaque.rgb + lTransOnly * fogOpaque.a;
        }
    } else {
        float4 fogGlass = SampleFroxelIntegrated(uv, dGlass);
        float  glassKeep = saturate(1.0 - glassLit.a);

        if (!hasSmoke) {
            // Fog behind glass [d_glass -> d_opaque] -> glass Fresnel/tint -> foreground fog [0 -> d_glass]
            float3 sBehindG;
            float  tBehindG;
            SplitFroxelSegment(fogOpaque, fogGlass, sBehindG, tBehindG);
            float3 behindGlass = litOpaque * tBehindG + sBehindG + lTransOnly * tBehindG;
            float3 atGlass     = behindGlass * glassKeep + max(glassLit.rgb, 0.0);
            finalHdr           = atGlass * fogGlass.a + fogGlass.rgb;
        } else if (dEntry >= dGlass) {
            // Smoke is BEHIND the glass pane
            float4 fogEntry = SampleFroxelIntegrated(uv, dEntry);
            float3 sBehindS, sBetween;
            float  tBehindS, tBetween;
            SplitFroxelSegment(fogOpaque, fogEntry, sBehindS, tBehindS);
            SplitFroxelSegment(fogEntry, fogGlass, sBetween, tBetween);

            float3 atSmoke     = (litOpaque * tBehindS + sBehindS) * tSmoke + lTransOnly;
            float3 behindGlass = atSmoke * tBetween + sBetween;
            float3 atGlass     = behindGlass * glassKeep + max(glassLit.rgb, 0.0);
            finalHdr           = atGlass * fogGlass.a + fogGlass.rgb;
        } else {
            // Smoke is IN FRONT OF the glass pane (smoke obscures window reflection!)
            float4 fogEntry = SampleFroxelIntegrated(uv, dEntry);
            float3 sBehindG, sBetween;
            float  tBehindG, tBetween;
            SplitFroxelSegment(fogOpaque, fogGlass, sBehindG, tBehindG);
            SplitFroxelSegment(fogGlass, fogEntry, sBetween, tBetween);

            float3 atGlass     = (litOpaque * tBehindG + sBehindG) * glassKeep + max(glassLit.rgb, 0.0);
            float3 behindSmoke = atGlass * tBetween + sBetween;
            float3 atSmoke     = behindSmoke * tSmoke + lTransOnly;
            finalHdr           = atSmoke * fogEntry.a + fogEntry.rgb;
        }
    }

    finalHdr = all(isfinite(finalHdr)) ? clamp(finalHdr, 0.0, 65000.0) : float3(0.0, 0.0, 0.0);
    g_outCompositeHdr[dtid.xy] = float4(finalHdr, 1.0);
}
