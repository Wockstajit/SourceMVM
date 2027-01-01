// ============================================================================
// RtAirAmbient.hlsl - 32x32x16 Mid-Air L1 SH Ambient Volume + 512x96 Slice Atlas
//
// Solves mid-air SHaRC hash misses for froxels, backlit rain, wind debris, and
// D3D11 Stage D NativeSmokeProgram (#40/#50/#52):
//   - AirAmbientUpdateCS      : 4 spherical-Fibonacci rays/cell (16 in offline)
//                               against RT_TRACE_RTGI_BOUNCE (0xAF) -> surface
//                               SHaRC + sun-subtracted EnvMap_Lighting, with
//                               world-snapped temporal reprojection & inside-solid
//                               backface detection (>= 3/4 backfaces).
//   - AirAmbientFillAndPackCS : fills inside-solid cells from valid 6-neighbors
//                               (fallback EnvDiffuseSH9) and packs all 3 RGB L1 SH
//                               bands into Sync A 512x96 RGBA16F Texture2D atlas
//                               (512 = 32*16 Z-slices, 96 = 32*3 RGB channels).
//
// Compile: dxc.exe -T cs_6_5 -E <Entry> -O3 -WX RtAirAmbient.hlsl
// ============================================================================

#include "RtLightingAbi.h"

static const float kPi = 3.14159265359;
static const float kInvPi = 0.31830988618;
static const float kTwoPi = 6.28318530718;
static const float kGoldenAngle = 2.39996322972865;
static const uint  kAirDimX = 32u;
static const uint  kAirDimY = 32u;
static const uint  kAirDimZ = 16u;
static const uint  kSharcProbeSteps = 6u;
static const uint  kGiFlagWindRefitActive = 1u << 1;
static const uint  kGiFlagResetTemporal   = 1u << 5;
static const uint  kGiFlagResetAirHistory = 1u << 6;

struct RtGiPassParams {
    MaterialWeatherParams weather;
    float4 smokeVolumes[RT_MAX_SMOKES];
    float4 sharcParams;
    float4 airOriginAndPitch;     // xyz = snapped world origin, w = cellPitch (64 HU)
    float4 prevAirOriginAndBlend; // xyz = prev snapped origin, w = airBlendAlpha
    float4 giTuning;
    uint4  giDims;                // z = sharcSlotMask
    uint4  giFlags;
};

ConstantBuffer<RtLightingFrameParams> g_frame : register(b0, space0);
ConstantBuffer<HdriLightingParams>    g_hdri  : register(b1, space0);
ConstantBuffer<RtGiPassParams>        g_gi    : register(b2, space0);

RaytracingAccelerationStructure        g_tlas             : register(t0,  space0);
StructuredBuffer<RayInstanceInfo>      g_instances        : register(t1,  space0);
StructuredBuffer<RayMaterial>          g_materials        : register(t2,  space0);
StructuredBuffer<BlendMaterialMeta>    g_blendMetas       : register(t3,  space0);
StructuredBuffer<MaterialOverrideEntry> g_matOverrides    : register(t4,  space0);
StructuredBuffer<UnifiedLight>         g_lights           : register(t5,  space0);
Texture2D<float4>                      g_envMapLighting   : register(t6,  space0);
Buffer<float>                          g_envMarginalCdf   : register(t7,  space0);
Texture2D<float>                       g_envConditionalCdf: register(t8,  space0);
StructuredBuffer<float4>               g_envDiffuseSh9    : register(t9,  space0);
StructuredBuffer<uint2>                g_sharcKeysSrv     : register(t18, space0);
StructuredBuffer<uint2>                g_sharcResolvedSrv : register(t19, space0);
StructuredBuffer<uint>                 g_sharcMetaSrv     : register(t20, space0);
Texture3D<float4>                      g_airShRSrv        : register(t21, space0);
Texture3D<float4>                      g_airShGSrv        : register(t22, space0);
Texture3D<float4>                      g_airShBSrv        : register(t23, space0);

RWTexture3D<float4>                    g_airShRUav        : register(u4,  space0);
RWTexture3D<float4>                    g_airShGUav        : register(u5,  space0);
RWTexture3D<float4>                    g_airShBUav        : register(u6,  space0);
RWTexture2D<float4>                    g_airAtlasOutUav   : register(u7,  space0);

Texture2D<float4>                      g_tex[]            : register(t0, space1);
StructuredBuffer<RayVertex>            g_vbs[]            : register(t0, space2);
StructuredBuffer<uint>                 g_ibs[]            : register(t0, space3);
ByteAddressBuffer                      g_triMats[]        : register(t0, space4);

SamplerState                           g_linearWrap       : register(s0, space0);
SamplerState                           g_linearClamp      : register(s1, space0);

// ----------------------------------------------------------------------------
// Shared Helpers (Bit-Exact with RtSharcCache.hlsl)
// ----------------------------------------------------------------------------
uint PcgHash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float4 UnpackFp16ToFloat4(uint2 p) {
    return float4(
        f16tof32(p.x & 0xFFFFu),
        f16tof32((p.x >> 16u) & 0xFFFFu),
        f16tof32(p.y & 0xFFFFu),
        f16tof32((p.y >> 16u) & 0xFFFFu));
}

uint QuantizeNormal6(float3 n) {
    float3 a = abs(n);
    if (a.x >= a.y && a.x >= a.z) return n.x >= 0.0 ? 0u : 1u;
    if (a.y >= a.z) return n.y >= 0.0 ? 2u : 3u;
    return n.z >= 0.0 ? 4u : 5u;
}

uint SharcComputeLod(float3 worldPos) {
    float dist = length(worldPos - g_frame.cameraPosAndTime.xyz);
    float baseDist = max(g_gi.sharcParams.y, 32.0);
    return min(5u, uint(floor(log2(max(1.0, dist / baseDist)))));
}

uint2 SharcHashKey(float3 worldPos, float3 normal, uint lod) {
    float cellSize = max(g_gi.sharcParams.x, 2.0) * float(1u << lod);
    int3 cell = int3(floor(worldPos / cellSize));
    uint face = QuantizeNormal6(normal);
    uint h0 = PcgHash(asuint(cell.x) ^ 0x9E3779B9u);
    h0 = PcgHash(h0 ^ asuint(cell.y) ^ 0x85EBCA6Bu);
    h0 = PcgHash(h0 ^ asuint(cell.z) ^ 0xC2B2AE35u);
    h0 = PcgHash(h0 ^ (face | (lod << 4u)));
    uint fp = PcgHash(h0 ^ 0x27D4EB2Du ^ (asuint(cell.x) * 1664525u + asuint(cell.y) * 1013904223u + asuint(cell.z) * 2246822519u));
    fp = PcgHash(fp ^ ((face << 16u) | lod));
    if (fp == 0u) fp = 1u;
    return uint2(h0, fp);
}

bool QuerySharcLevel(float3 worldPos, float3 normal, uint lod, out float4 radSky) {
    radSky = float4(0.0, 0.0, 0.0, 0.0);
    uint2 kh = SharcHashKey(worldPos, normal, lod);
    uint mask = g_gi.giDims.z;
    [unroll]
    for (uint probe = 0u; probe < kSharcProbeSteps; ++probe) {
        uint slot = (kh.x + probe) & mask;
        uint keyFp = g_sharcKeysSrv[slot].x;
        if (keyFp == 0u) return false;
        if (keyFp == kh.y) {
            if ((g_sharcMetaSrv[slot] & 0xFFFFu) > 0u) {
                radSky = UnpackFp16ToFloat4(g_sharcResolvedSrv[slot]);
                return true;
            }
            return false;
        }
    }
    return false;
}

float3 QuerySharcRgb(float3 worldPos, float3 normal) {
    uint lod = SharcComputeLod(worldPos);
    float4 rs;
    if (QuerySharcLevel(worldPos, normal, lod, rs)) return rs.rgb;
    if (lod < 4u && QuerySharcLevel(worldPos, normal, lod + 1u, rs)) return rs.rgb;
    return float3(0.0, 0.0, 0.0);
}

float3 SampleEnvMapLighting(float3 worldDir) {
    float3 d = normalize(mul((float3x3)g_hdri.hdriWorldToLocal, worldDir));
    float u = frac(atan2(d.y, d.x) * (0.5 * kInvPi) + 0.5);
    float v = acos(clamp(d.z, -1.0, 1.0)) * kInvPi;
    float3 sky = g_envMapLighting.SampleLevel(g_linearClamp, float2(u, v), 1.0).rgb;
    return max(sky, 0.0) * g_hdri.skyTintAndExposure.rgb * g_hdri.skyTintAndExposure.w * g_gi.giTuning.y;
}

float EvaluateSmokeTransmittance(float3 origin, float3 dir, float maxT) {
    uint count = min(g_frame.sceneCounts.z, RT_MAX_SMOKES);
    if (count == 0u) return 1.0;
    float ext = max(g_gi.giTuning.z, 0.005);
    float optical = 0.0;
    [loop]
    for (uint i = 0u; i < count; ++i) {
        float4 sv = g_gi.smokeVolumes[i];
        if (sv.w <= 0.0) continue;
        float3 oc = origin - sv.xyz;
        float b = dot(oc, dir);
        float disc = b * b - (dot(oc, oc) - sv.w * sv.w);
        if (disc > 0.0) {
            float s = sqrt(disc);
            float t0 = max(0.0, -b - s);
            float t1 = min(maxT, -b + s);
            if (t1 > t0) optical += (t1 - t0) * ext * 0.7;
        }
    }
    return exp(-optical);
}

float3 SoftClampRad(float3 c, float knee, float cap) {
    c = max(c, 0.0);
    float lum = dot(c, float3(0.2126, 0.7152, 0.0722));
    if (lum <= knee || lum <= 1e-6) return c;
    float span = max(cap - knee, 1e-3);
    float excess = lum - knee;
    float newLum = knee + span * (excess / (excess + span));
    return c * (newLum / lum);
}

// Pre-convolved Ramamoorthi-Hanrahan L1 irradiance SH basis:
//   E(n) = dot(sh, float4(1.0, n.y, n.z, n.x))  (matches RtFroxels.hlsl & RtRestirGi.hlsl)
// For N uniform sphere samples:
//   sh.x = (pi / N) * sum(L_i),  sh.yzw = (2*pi / N) * sum(L_i * dir.yzx)
float4 ShL1IrradianceBasis(float3 dir) {
    return float4(kPi, kTwoPi * dir.y, kTwoPi * dir.z, kTwoPi * dir.x);
}

float FoldUvCoord(float c, uint mode) {
    if (mode == 1u) {
        float m = frac(c * 0.5) * 2.0;
        return m > 1.0 ? (2.0 - m) : m;
    }
    if (mode == 2u) return saturate(c);
    return frac(c);
}

float4 SampleBindlessTex(uint texIdx, float2 uv, uint addrU, uint addrV, float mipLod) {
    if (addrU == 0u && addrV == 0u) {
        return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearWrap, uv, mipLod);
    }
    if (addrU == 2u && addrV == 2u) {
        return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearClamp, saturate(uv), mipLod);
    }
    float2 wuv = float2(FoldUvCoord(uv.x, addrU), FoldUvCoord(uv.y, addrV));
    return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearClamp, wuv, mipLod);
}

bool LoadTriVerts(RayInstanceInfo inst, uint primIdx, out RayVertex v0, out RayVertex v1, out RayVertex v2) {
    v0 = (RayVertex)0;
    v1 = (RayVertex)0;
    v2 = (RayVertex)0;
    if (inst.vbSrvIdx == RT_INVALID_INDEX) {
        return false;
    }
    uint i0, i1, i2;
    if ((inst.flags & RT_INST_FLAG_INDEXED) != 0u && inst.ibSrvIdx != RT_INVALID_INDEX) {
        uint baseI = primIdx * 3u;
        i0 = g_ibs[NonUniformResourceIndex(inst.ibSrvIdx)][baseI + 0u] + inst.vertexOffset;
        i1 = g_ibs[NonUniformResourceIndex(inst.ibSrvIdx)][baseI + 1u] + inst.vertexOffset;
        i2 = g_ibs[NonUniformResourceIndex(inst.ibSrvIdx)][baseI + 2u] + inst.vertexOffset;
    } else {
        uint baseV = primIdx * 3u + inst.vertexOffset;
        i0 = baseV + 0u; i1 = baseV + 1u; i2 = baseV + 2u;
    }
    v0 = g_vbs[NonUniformResourceIndex(inst.vbSrvIdx)][i0];
    v1 = g_vbs[NonUniformResourceIndex(inst.vbSrvIdx)][i1];
    v2 = g_vbs[NonUniformResourceIndex(inst.vbSrvIdx)][i2];
    return true;
}

uint ResolveMatId(RayInstanceInfo inst, uint primIdx) {
    uint matId = inst.uniformMatId;
    if (inst.triMatSrvIdx != RT_INVALID_INDEX) {
        matId = RtLoadTriMaterialId(g_triMats[NonUniformResourceIndex(inst.triMatSrvIdx)], primIdx);
    }
    return min(matId, max(g_frame.sceneCounts.y, 1u) - 1u);
}

float4 SampleCandidateTex(uint instId, uint primIdx, float2 bary, out RayMaterial mat) {
    mat = (RayMaterial)0;
    if (instId >= g_frame.sceneCounts.x) {
        return float4(1.0, 1.0, 1.0, 0.0);
    }
    RayInstanceInfo inst = g_instances[instId];
    mat = g_materials[ResolveMatId(inst, primIdx)];
    RayVertex v0, v1, v2;
    if (!LoadTriVerts(inst, primIdx, v0, v1, v2)) {
        return float4(mat.albedoTint.rgb, 1.0);
    }
    float w0 = 1.0 - bary.x - bary.y;
    float2 uv = v0.uv * w0 + v1.uv * bary.x + v2.uv * bary.y;
    uint texIdx = RtUnpackLo16(mat.albedo_normalTex);
    if (texIdx != RT_INVALID_TEX16) {
        return SampleBindlessTex(texIdx, uv, RtMatAddrU(mat), RtMatAddrV(mat), 2.0);
    }
    return float4(mat.albedoTint.rgb, 1.0);
}

// Consumer helper: evaluate pre-convolved L1 SH irradiance along world direction `dir`
float3 EvalAirL1SH(float4 shR, float4 shG, float4 shB, float3 dir) {
    float4 evalBasis = float4(1.0, dir.y, dir.z, dir.x);
    return max(float3(dot(shR, evalBasis), dot(shG, evalBasis), dot(shB, evalBasis)), 0.0);
}

// ============================================================================
// Kernel 1: AirAmbientUpdateCS (32x32x16 cells, 4 Fibonacci rays/cell)
// ============================================================================
[numthreads(4, 4, 4)]
void AirAmbientUpdateCS(uint3 id : SV_DispatchThreadID) {
    if (id.x >= kAirDimX || id.y >= kAirDimY || id.z >= kAirDimZ) return;

    float pitch = max(g_gi.airOriginAndPitch.w, 8.0);
    float3 origin = g_gi.airOriginAndPitch.xyz;
    float3 cellPos = origin + (float3(id) + 0.5) * pitch;

    // Temporal world-cell reprojection
    bool hasHistory = (g_frame.modeAndFlags.z & RT_DIRTY_CAMERA_CUT) == 0u &&
                      (g_gi.giFlags.x & (kGiFlagResetTemporal | kGiFlagResetAirHistory)) == 0u &&
                      g_frame.renderDims.z > 0u;
    float4 prevR = 0.0, prevG = 0.0, prevB = 0.0;
    if (hasHistory) {
        int3 prevIdx = int3(round((cellPos - g_gi.prevAirOriginAndBlend.xyz) / pitch - 0.5));
        if (all(prevIdx >= int3(0, 0, 0)) && all(prevIdx < int3(kAirDimX, kAirDimY, kAirDimZ))) {
            prevR = g_airShRSrv.Load(int4(prevIdx, 0));
            prevG = g_airShGSrv.Load(int4(prevIdx, 0));
            prevB = g_airShBSrv.Load(int4(prevIdx, 0));
            if (prevR.x < 0.0) {
                hasHistory = false;
            }
        } else {
            hasHistory = false;
        }
    }

    bool offline = g_frame.modeAndFlags.x == RT_QUALITY_OFFLINE;
    uint rayCount = offline ? 16u : 4u;
    uint seed = PcgHash(id.x + id.y * 64u + id.z * 4096u + g_frame.renderDims.z * 2654435761u);
    float rotPhi = float(seed & 0xFFFFu) * (kTwoPi / 65536.0);
    float zJitter = float((seed >> 16u) & 0xFFFFu) * (1.0 / 65536.0);
    bool windRefit = (g_gi.giFlags.x & kGiFlagWindRefitActive) != 0u;

    float4 shR = 0.0, shG = 0.0, shB = 0.0;
    uint backfaceHits = 0u;

    [loop]
    for (uint i = 0u; i < rayCount; ++i) {
        // Stratified spherical-Fibonacci direction rotated per cell & frame
        float u = (float(i) + zJitter) / float(rayCount);
        float z = 1.0 - 2.0 * u;
        float r = sqrt(max(0.0, 1.0 - z * z));
        float phi = rotPhi + float(i) * kGoldenAngle;
        float3 dir = float3(r * cos(phi), r * sin(phi), z);

        RayDesc ray;
        ray.Origin = cellPos;
        ray.Direction = dir;
        ray.TMin = 0.5;
        ray.TMax = 512.0;

        float3 tint = float3(1.0, 1.0, 1.0);
        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(g_tlas, RAY_FLAG_NONE, RT_TRACE_RTGI_BOUNCE, ray);
        while (q.Proceed()) {
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
                uint instId = q.CandidateInstanceID();
                if (instId >= g_frame.sceneCounts.x) continue;
                RayInstanceInfo inst = g_instances[instId];
                if ((inst.flags & RT_INST_FLAG_PARTICLE_SMOKE) != 0u) continue;
                if ((inst.flags & RT_INST_FLAG_EMISSIVE_ONLY) != 0u) {
                    q.CommitNonOpaqueTriangleHit();
                    continue;
                }
                RayMaterial mat;
                float4 tex = SampleCandidateTex(instId, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), mat);
                uint mFlags = RtMatFlags(mat);
                if ((mFlags & RT_MAT_FLAG_GLASS_STAINED) != 0u) {
                    tint *= lerp(float3(1.0, 1.0, 1.0), tex.rgb * mat.albedoTint.rgb, max(0.35, 1.0 - mat.translucency));
                    continue;
                }
                if ((mFlags & RT_MAT_FLAG_FOLIAGE_ANIM) != 0u && !windRefit && q.CandidateTriangleRayT() < 12.0) continue;
                if (tex.a >= (mat.albedoTint.w > 0.0 ? mat.albedoTint.w : 0.5)) {
                    q.CommitNonOpaqueTriangleHit();
                }
            }
        }

        float3 rad;
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            float hitT = q.CommittedRayT();
            float3 hitPos = cellPos + dir * hitT;
            uint instId = q.CommittedInstanceID();
            uint primIdx = q.CommittedPrimitiveIndex();
            if (instId < g_frame.sceneCounts.x) {
                RayInstanceInfo inst = g_instances[instId];
                RayMaterial mat = g_materials[ResolveMatId(inst, primIdx)];
                uint mFlags = RtMatFlags(mat);

                RayVertex v0, v1, v2;
                float3 fn = -dir;
                bool hasVerts = LoadTriVerts(inst, primIdx, v0, v1, v2);
                if (hasVerts) {
                    float3x4 o2w = q.CommittedObjectToWorld3x4();
                    float3 p0 = mul(o2w, float4(v0.pos, 1.0));
                    float3 p1 = mul(o2w, float4(v1.pos, 1.0));
                    float3 p2 = mul(o2w, float4(v2.pos, 1.0));
                    float3 rawN = cross(p1 - p0, p2 - p0);
                    float nLen2 = dot(rawN, rawN);
                    fn = nLen2 > 1e-12 ? rawN * rsqrt(nLen2) : -dir;
                    // Orient face normal to match VPK outward vertex normal (handles both CW and CCW Source 2 meshes)
                    float2 baryN = q.CommittedTriangleBarycentrics();
                    float w0N = 1.0 - baryN.x - baryN.y;
                    float3 snObj = RtUnpackOctNormal(v0.octNormal) * w0N
                                 + RtUnpackOctNormal(v1.octNormal) * baryN.x
                                 + RtUnpackOctNormal(v2.octNormal) * baryN.y;
                    float3 sn = mul((float3x3)o2w, snObj);
                    float snLen2 = dot(sn, sn);
                    if (snLen2 > 1e-10 && dot(fn, sn) < 0.0) {
                        fn = -fn;
                    }
                }

                bool oneSided = (mFlags & (RT_MAT_FLAG_DOUBLE_SIDED | RT_MAT_FLAG_TRANSMISSIVE | RT_MAT_FLAG_ALPHA_TEST)) == 0u;
                bool isOneSidedBack = oneSided && dot(fn, dir) > 0.15;
                if (isOneSidedBack) {
                    ++backfaceHits;
                    rad = float3(0.0, 0.0, 0.0);
                } else {
                    if (dot(fn, -dir) < 0.0) fn = -fn;

                    float3 hitAlb = mat.albedoTint.rgb;
                    uint albTex = RtUnpackLo16(mat.albedo_normalTex);
                    if (hasVerts && albTex != RT_INVALID_TEX16) {
                        float2 bary = q.CommittedTriangleBarycentrics();
                        float2 uv = v0.uv * (1.0 - bary.x - bary.y) + v1.uv * bary.x + v2.uv * bary.y;
                        hitAlb *= SampleBindlessTex(albTex, uv, RtMatAddrU(mat), RtMatAddrV(mat), 2.0).rgb;
                    }
                    float3 sharcIrr = QuerySharcRgb(hitPos, fn);
                    float smokeT = EvaluateSmokeTransmittance(cellPos, dir, hitT);
                    rad = (mat.emissiveHdr + min(saturate(hitAlb), 0.92) * (1.0 - 0.85 * saturate(mat.metallicScale)) * sharcIrr * g_gi.giTuning.x) * tint * smokeT;
                }
            } else {
                rad = float3(0.0, 0.0, 0.0);
            }
        } else {
            float smokeT = EvaluateSmokeTransmittance(cellPos, dir, 512.0);
            rad = SampleEnvMapLighting(dir) * tint * smokeT;
        }

        // Pre-convolved L1 irradiance SH Monte Carlo accumulation (firefly-clamped per ray)
        rad = SoftClampRad(rad, 8.0, 14.0);
        float4 basis = ShL1IrradianceBasis(dir);
        shR += basis * rad.r;
        shG += basis * rad.g;
        shB += basis * rad.b;
    }

    // Mark cell inside-solid/void when any ray hits a true one-sided room backface (prevents void skybox cells leaking indoors)
    if (backfaceHits >= 1u) {
        g_airShRUav[id] = float4(-1.0, 0.0, 0.0, 0.0);
        g_airShGUav[id] = float4(0.0, 0.0, 0.0, 0.0);
        g_airShBUav[id] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float invN = 1.0 / float(rayCount);
    shR *= invN;
    shG *= invN;
    shB *= invN;

    float alpha = (offline || !hasHistory) ? 1.0 : saturate(g_gi.prevAirOriginAndBlend.w);
    g_airShRUav[id] = lerp(prevR, shR, alpha);
    g_airShGUav[id] = lerp(prevG, shG, alpha);
    g_airShBUav[id] = lerp(prevB, shB, alpha);
}

// ============================================================================
// Kernel 2: AirAmbientFillAndPackCS (Inside-Solid Neighbor Fill + 512x96 Atlas)
// ============================================================================
[numthreads(4, 4, 4)]
void AirAmbientFillAndPackCS(uint3 id : SV_DispatchThreadID) {
    if (id.x >= kAirDimX || id.y >= kAirDimY || id.z >= kAirDimZ) return;

    float4 shR = g_airShRSrv.Load(int4(id, 0));
    float4 shG = g_airShGSrv.Load(int4(id, 0));
    float4 shB = g_airShBSrv.Load(int4(id, 0));

    if (shR.x < 0.0) {
        static const int3 kOffsets[6] = {
            int3(1, 0, 0), int3(-1, 0, 0),
            int3(0, 1, 0), int3(0, -1, 0),
            int3(0, 0, 1), int3(0, 0, -1)
        };
        float4 accR = 0.0, accG = 0.0, accB = 0.0;
        float count = 0.0;
        [unroll]
        for (uint k = 0u; k < 6u; ++k) {
            int3 q = int3(id) + kOffsets[k];
            if (all(q >= int3(0, 0, 0)) && all(q < int3(kAirDimX, kAirDimY, kAirDimZ))) {
                float4 nr = g_airShRSrv.Load(int4(q, 0));
                if (nr.x >= 0.0) {
                    accR += nr;
                    accG += g_airShGSrv.Load(int4(q, 0));
                    accB += g_airShBSrv.Load(int4(q, 0));
                    count += 1.0;
                }
            }
        }
        if (count > 0.0) {
            float inv = 1.0 / count;
            shR = accR * inv;
            shG = accG * inv;
            shB = accB * inv;
        } else {
            // Deeply buried inside solid brush / map void: dark zero (never inject outdoor sky blue underground!)
            shR = float4(0.0, 0.0, 0.0, 0.0);
            shG = float4(0.0, 0.0, 0.0, 0.0);
            shB = float4(0.0, 0.0, 0.0, 0.0);
        }
    }

    // Clamp finite range for FP16 storage
    shR = clamp(shR, float4(0.0, -65000.0, -65000.0, -65000.0), float4(65000.0, 65000.0, 65000.0, 65000.0));
    shG = clamp(shG, float4(0.0, -65000.0, -65000.0, -65000.0), float4(65000.0, 65000.0, 65000.0, 65000.0));
    shB = clamp(shB, float4(0.0, -65000.0, -65000.0, -65000.0), float4(65000.0, 65000.0, 65000.0, 65000.0));

    g_airShRUav[id] = shR;
    g_airShGUav[id] = shG;
    g_airShBUav[id] = shB;

    // Pack into Sync A 512x96 RGBA16F Texture2D slice-atlas (#50/#52):
    //   X = id.x + id.z * 32  (0..511)
    //   Y = id.y + ch * 32    (0..95; ch 0=R, 1=G, 2=B)
    uint atlasX = id.x + id.z * kAirDimX;
    g_airAtlasOutUav[uint2(atlasX, id.y + 0u * kAirDimY)] = shR;
    g_airAtlasOutUav[uint2(atlasX, id.y + 1u * kAirDimY)] = shG;
    g_airAtlasOutUav[uint2(atlasX, id.y + 2u * kAirDimY)] = shB;
}
