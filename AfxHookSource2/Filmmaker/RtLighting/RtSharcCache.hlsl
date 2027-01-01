// ============================================================================
// RtSharcCache.hlsl - World-Space Spatial-Hash Radiance Cache (SHaRC, SM 6.5)
//
// Surface-only camera-distance-adaptive spatial hash grid (default 2M slots = 72 MiB):
//   - CacheClearCS   : clears all hash slots on init / map load / reset
//   - CacheUpdateCS  : traces sparse 2-bounce NEE paths (RT_TRACE_RTGI_BOUNCE 0xAF),
//                      evaluating direct sun (with alpha-tested foliage & stained glass),
//                      RIS local UnifiedLights, HDRI sky misses, MaterialOverride wet
//                      porosity darkening, analytical smokeVolumes[8] attenuation, and
//                      recursive previous-frame cache closure; deposits into static cells.
//   - CacheResolveCS : resolves fixed-point atomic sums into packed FP16 RGB + skyVis
//                      with fast-converge maxSamples ramp on RT_DIRTY_* and 360-frame LRU.
//
// Compile: dxc.exe -T cs_6_5 -E <Entry> -O3 -WX RtSharcCache.hlsl
// ============================================================================

#include "RtLightingAbi.h"
#include "RtGroundCover.hlsli"

static const float kPi = 3.14159265359;
static const float kInvPi = 0.31830988618;
static const float kTwoPi = 6.28318530718;
static const uint  kSharcProbeSteps = 6u;
// Long enough that a wall seen only in a reflection, which few rays reach, keeps its cells between samples.
static const uint  kSharcLruEvictFrames = 360u;
static const uint  kSharcMinPublishSamples = 2u;
static const uint  kSharcOutlierMinMaxSamples = 6u;

// Bit flags in g_gi.giFlags.x
static const uint kGiFlagHalfRes             = 1u << 0;
static const uint kGiFlagWindRefitActive     = 1u << 1;
static const uint kGiFlagSpatialVisRay       = 1u << 2;
static const uint kGiFlagOfflineTermCache    = 1u << 3;
static const uint kGiFlagOctGbufNormal       = 1u << 4;
static const uint kGiFlagResetTemporal       = 1u << 5;
static const uint kGiFlagResetAirHistory     = 1u << 6;

struct RtGiPassParams {
    MaterialWeatherParams weather;                 //   0..79
    float4 smokeVolumes[RT_MAX_SMOKES];            //  80..207: xyz=center, w=radius (<=0 inactive)
    float4 sharcParams;                            // 208..223: x=baseCell(8), y=baseDist(256), z=maxSamples, w=fixedScale(1024)
    float4 airOriginAndPitch;                      // 224..239: xyz=snapped origin, w=cellPitch(64)
    float4 prevAirOriginAndBlend;                  // 240..255: xyz=prev snapped origin, w=airBlendAlpha
    float4 giTuning;                               // 256..271: x=bounceGain, y=skyGain, z=smokeExtinction, w=offlineMaxBounces
    uint4  giDims;                                 // 272..287: x=giW, y=giH, z=sharcSlotMask, w=cacheUpdateStride
    uint4  giFlags;                                // 288..303: x=flags, y=spatialPassIdx, z=offlineBatchStart, w=offlineBatchCount
};

// Unified RTGI root signature bindings (shared across RtSharcCache, RtAirAmbient, RtRestirGi)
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
Texture2D<float>                       g_gbufDepth        : register(t10, space0);
Texture2D<float4>                      g_gbufNormalRough  : register(t11, space0);
Texture2D<float4>                      g_gbufDiffuseAo    : register(t12, space0);
Texture2D<uint>                        g_gbufMatMetaNg    : register(t13, space0);
Texture2D<float2>                      g_gbufMotionVec    : register(t14, space0);
Texture2D<float>                       g_prevGbufDepth    : register(t15, space0);
Texture2D<float4>                      g_prevGbufNormRough: register(t16, space0);
Texture2D<uint>                        g_prevGbufMatMeta  : register(t17, space0);

// All 4 SHaRC buffers stay strictly in UNORDERED_ACCESS throughout Clear -> Update -> Resolve
// (zero D3D12 SRV/UAV state aliasing; QuerySharcLevel reads u0/u2/u3 directly).
RWStructuredBuffer<uint2>              g_sharcKeysUav     : register(u0, space0);
RWStructuredBuffer<uint>               g_sharcAccumUav    : register(u1, space0);
RWStructuredBuffer<uint2>              g_sharcResolvedUav : register(u2, space0);
RWStructuredBuffer<uint>               g_sharcMetaUav     : register(u3, space0);

// SM 6.5 unbounded bindless descriptor tables (aliased to master SRV heap base)
Texture2D<float4>                      g_tex[]            : register(t0, space1);
StructuredBuffer<RayVertex>            g_vbs[]            : register(t0, space2);
StructuredBuffer<uint>                 g_ibs[]            : register(t0, space3);
ByteAddressBuffer                      g_triMats[]        : register(t0, space4);

SamplerState                           g_linearWrap       : register(s0, space0);
SamplerState                           g_linearClamp      : register(s1, space0);
SamplerState                           g_pointClamp       : register(s2, space0);

// ----------------------------------------------------------------------------
// Deterministic RNG & Math Helpers
// ----------------------------------------------------------------------------
uint PcgHash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float Rand01(inout uint seed) {
    seed = PcgHash(seed);
    return float(seed & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

float Luminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 SoftClampRadiance(float3 c, float knee, float cap) {
    c = max(c, 0.0);
    float lum = Luminance(c);
    if (lum <= knee || lum <= 1e-6) return c;
    float span = max(cap - knee, 1e-3);
    float excess = lum - knee;
    float newLum = knee + span * (excess / (excess + span));
    return c * (newLum / lum);
}

void BuildOrthonormalBasis(float3 n, out float3 t, out float3 b) {
    float3 up = abs(n.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

float3 SampleCosineHemisphere(float3 n, float u1, float u2) {
    float r = sqrt(saturate(u1));
    float phi = kTwoPi * u2;
    float x = r * cos(phi);
    float y = r * sin(phi);
    float z = sqrt(max(0.0, 1.0 - u1));
    float3 t, b;
    BuildOrthonormalBasis(n, t, b);
    return normalize(t * x + b * y + n * z);
}

// Carsten Waechter Ray Tracing Gems Ch. 6 integer-ULP ray origin offset (Hammer-unit scaled)
float3 OffsetRayOrigin(float3 p, float3 nGeom, float3 toCam, float viewDist) {
    int3 ofI = int3(nGeom * 128.0);
    float3 pI = float3(
        asfloat(asint(p.x) + (p.x < 0.0 ? -ofI.x : ofI.x)),
        asfloat(asint(p.y) + (p.y < 0.0 ? -ofI.y : ofI.y)),
        asfloat(asint(p.z) + (p.z < 0.0 ? -ofI.z : ofI.z)));
    float3 outP = float3(
        abs(p.x) < (1.0 / 64.0) ? p.x + (1.0 / 4096.0) * nGeom.x : pI.x,
        abs(p.y) < (1.0 / 64.0) ? p.y + (1.0 / 4096.0) * nGeom.y : pI.y,
        abs(p.z) < (1.0 / 64.0) ? p.z + (1.0 / 4096.0) * nGeom.z : pI.z);
    float pull = max(0.15, viewDist * 0.0005);
    return outP + nGeom * 0.12 + toCam * pull;
}

float3 UnpackGbufNormal(float4 normRough) {
    if ((g_gi.giFlags.x & kGiFlagOctGbufNormal) != 0u) {
        float2 o = normRough.xy * 2.0 - 1.0;
        float3 n = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
        if (n.z < 0.0) {
            n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
        }
        return normalize(n);
    }
    float len2 = dot(normRough.xyz, normRough.xyz);
    return len2 > 1e-8 ? normRough.xyz * rsqrt(len2) : float3(0.0, 0.0, 1.0);
}

float3 UnpackGbufGeomNormal(uint matMeta, float3 fallbackNormal) {
    uint packed = (matMeta >> 16u) & 0xFFFFu;
    int ix = int((packed & 0xFFu) << 24u) >> 24;
    int iy = int(((packed >> 8u) & 0xFFu) << 24u) >> 24;
    float2 o = max(float2(-1.0, -1.0), float2(ix, iy) * (1.0 / 127.0));
    float3 ng = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (ng.z < 0.0) {
        ng.xy = (1.0 - abs(ng.yx)) * float2(ng.x >= 0.0 ? 1.0 : -1.0, ng.y >= 0.0 ? 1.0 : -1.0);
    }
    float len2 = dot(ng, ng);
    if (len2 < 1e-6 || !all(isfinite(ng))) {
        return fallbackNormal;
    }
    ng *= rsqrt(len2);
    // Orient D3D11 screen-space cross(ddx_fine, ddy_fine) N_g into shading normal's hemisphere (#232)
    if (dot(ng, fallbackNormal) < 0.0) ng = -ng;
    float agree = dot(ng, fallbackNormal);
    return normalize(lerp(fallbackNormal, ng, smoothstep(0.20, 0.50, agree)));
}

bool ReconstructWorldPos(uint2 px, uint2 dims, float depth, float4x4 invViewProj, out float3 worldPos) {
    float minD = g_frame.depthParams.x;
    float spanD = g_frame.depthParams.y;
    bool reversed = g_frame.depthParams.z > 0.5;
    bool valid = reversed ? (depth > minD + 1e-6) : (depth < minD + spanD - 1e-6);
    float2 ndc = (float2(px) + 0.5) / float2(dims) * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float4 h = mul(invViewProj, float4(ndc, (depth - minD) / max(spanD, 1e-6), 1.0));
    worldPos = h.xyz / (abs(h.w) > 1e-8 ? h.w : 1.0);
    return valid && abs(h.w) > 1e-8 && all(isfinite(worldPos));
}

// ----------------------------------------------------------------------------
// FP16 Packing (Pure 32-bit SM 6.5)
// ----------------------------------------------------------------------------
uint2 PackFloat4ToFp16(float4 v) {
    float4 c = clamp(v, float4(0.0, 0.0, 0.0, 0.0), float4(65000.0, 65000.0, 65000.0, 65000.0));
    uint x = (f32tof16(c.x) & 0xFFFFu) | ((f32tof16(c.y) & 0xFFFFu) << 16u);
    uint y = (f32tof16(c.z) & 0xFFFFu) | ((f32tof16(c.w) & 0xFFFFu) << 16u);
    return uint2(x, y);
}

float4 UnpackFp16ToFloat4(uint2 p) {
    return float4(
        f16tof32(p.x & 0xFFFFu),
        f16tof32((p.x >> 16u) & 0xFFFFu),
        f16tof32(p.y & 0xFFFFu),
        f16tof32((p.y >> 16u) & 0xFFFFu));
}

// ----------------------------------------------------------------------------
// SHaRC Spatial Hash Grid Addressing & Query
// ----------------------------------------------------------------------------
uint QuantizeNormal6(float3 n) {
    float3 a = abs(n);
    if (a.x >= a.y && a.x >= a.z) return n.x >= 0.0 ? 0u : 1u;
    if (a.y >= a.z) return n.y >= 0.0 ? 2u : 3u;
    return n.z >= 0.0 ? 4u : 5u;
}

uint SharcComputeLod(float3 worldPos) {
    float dist = length(worldPos - g_frame.cameraPosAndTime.xyz);
    float baseDist = max(g_gi.sharcParams.y, 32.0);
    float ratio = max(1.0, dist / baseDist);
    return min(5u, uint(floor(log2(ratio))));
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
        uint keyFp = g_sharcKeysUav[slot].x;
        if (keyFp == 0u) {
            return false;
        }
        if (keyFp == kh.y) {
            uint meta = g_sharcMetaUav[slot];
            if ((meta & 0xFFFFu) > 0u) {
                radSky = UnpackFp16ToFloat4(g_sharcResolvedUav[slot]);
                return true;
            }
            return false;
        }
    }
    return false;
}

float4 QuerySharcRadiance(float3 worldPos, float3 normal, out bool hitCache) {
    uint lod = SharcComputeLod(worldPos);
    float4 radSky;
    if (QuerySharcLevel(worldPos, normal, lod, radSky)) {
        hitCache = true;
        return radSky;
    }
    // Cap fallback at LOD 4 (128 HU) so giant 256 HU cells never bleed outdoor sky across thin walls
    if (lod < 4u && QuerySharcLevel(worldPos, normal, lod + 1u, radSky)) {
        hitCache = true;
        return radSky;
    }
    hitCache = false;
    return float4(0.0, 0.0, 0.0, 0.0);
}

void DepositSharcCell(float3 worldPos, float3 normal, uint lod, float3 radiance, float skyVis) {
    uint2 kh = SharcHashKey(worldPos, normal, lod);
    uint mask = g_gi.giDims.z;
    float fixedScale = max(g_gi.sharcParams.w, 64.0);
    float3 clamped = SoftClampRadiance(radiance, 6.0, 10.0);
    uint3 q = uint3(round(clamped * fixedScale));
    uint skyBit = skyVis > 0.5 ? (1u << 16u) : 0u;
    uint countSky = 1u | skyBit;

    [loop]
    for (uint probe = 0u; probe < kSharcProbeSteps; ++probe) {
        uint slot = (kh.x + probe) & mask;
        uint prev = 0u;
        InterlockedCompareExchange(g_sharcKeysUav[slot].x, 0u, kh.y, prev);
        if (prev == 0u || prev == kh.y) {
            uint baseIdx = slot * 4u;
            InterlockedAdd(g_sharcAccumUav[baseIdx + 0u], q.x);
            InterlockedAdd(g_sharcAccumUav[baseIdx + 1u], q.y);
            InterlockedAdd(g_sharcAccumUav[baseIdx + 2u], q.z);
            InterlockedAdd(g_sharcAccumUav[baseIdx + 3u], countSky);
            return;
        }
    }
}

// Every sample also goes into the next coarser cell. That one covers four times the surface, so it settles
// sooner and stands in for fine cells that hold too few samples (RtSharcBlend.hlsli).
void DepositSharcSample(float3 worldPos, float3 normal, float3 radiance, float skyVis) {
    if (!all(isfinite(radiance))) return;
    uint lod = SharcComputeLod(worldPos);
    DepositSharcCell(worldPos, normal, lod, radiance, skyVis);
    if (lod < 5u) DepositSharcCell(worldPos, normal, lod + 1u, radiance, skyVis);
}

// ----------------------------------------------------------------------------
// HDRI Sky Sampling & Analytical CS2 Smoke Attenuation
// ----------------------------------------------------------------------------
float3 SampleEnvMapLighting(float3 worldDir) {
    float3 d = normalize(mul((float3x3)g_hdri.hdriWorldToLocal, worldDir));
    float u = frac(atan2(d.y, d.x) * (0.5 * kInvPi) + 0.5);
    float v = acos(clamp(d.z, -1.0, 1.0)) * kInvPi;
    float3 sky = g_envMapLighting.SampleLevel(g_linearClamp, float2(u, v), 0.0).rgb;
    return max(sky, 0.0) * g_hdri.skyTintAndExposure.rgb * g_hdri.skyTintAndExposure.w * g_gi.giTuning.y;
}

float EvaluateSmokeTransmittance(float3 origin, float3 dir, float maxT) {
    uint count = min(g_frame.sceneCounts.z, RT_MAX_SMOKES);
    if (count == 0u) return 1.0;
    float ext = max(g_gi.giTuning.z, 0.005);
    float opticalDepth = 0.0;
    [loop]
    for (uint i = 0u; i < count; ++i) {
        float4 sv = g_gi.smokeVolumes[i];
        if (sv.w <= 0.0) continue;
        float3 oc = origin - sv.xyz;
        float b = dot(oc, dir);
        float c = dot(oc, oc) - sv.w * sv.w;
        float disc = b * b - c;
        if (disc > 0.0) {
            float s = sqrt(disc);
            float t0 = max(0.0, -b - s);
            float t1 = min(maxT, -b + s);
            if (t1 > t0) {
                float chord = t1 - t0;
                float midT = 0.5 * (t0 + t1);
                float3 midPt = origin + dir * midT;
                float radial = saturate(1.0 - dot(midPt - sv.xyz, midPt - sv.xyz) / (sv.w * sv.w));
                opticalDepth += chord * ext * (0.4 + 0.6 * radial);
            }
        }
    }
    return exp(-opticalDepth);
}

// ----------------------------------------------------------------------------
// Hit Geometry & Material Evaluation (SM 6.5 Bindless + MaterialOverride Wetness)
// ----------------------------------------------------------------------------
float DefaultClassPorosity(uint matClass) {
    if (matClass == RT_MAT_CLASS_CONCRETE || matClass == RT_MAT_CLASS_STONE_COBBLE) return 0.72;
    if (matClass == RT_MAT_CLASS_ASPHALT || matClass == RT_MAT_CLASS_DIRT_SAND) return 0.80;
    if (matClass == RT_MAT_CLASS_WOOD || matClass == RT_MAT_CLASS_CLOTH_FABRIC) return 0.65;
    if (matClass == RT_MAT_CLASS_GRASS_MUD) return 0.55;
    if (matClass == RT_MAT_CLASS_METAL || matClass == RT_MAT_CLASS_WEAPON_METAL || matClass == RT_MAT_CLASS_GLASS) return 0.0;
    return 0.35;
}

float FoldUvCoord(float c, uint mode) {
    if (mode == 1u) { // MIRROR
        float m = frac(c * 0.5) * 2.0;
        return m > 1.0 ? (2.0 - m) : m;
    }
    if (mode == 2u) return saturate(c); // CLAMP
    return frac(c); // WRAP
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

struct HitSurface {
    float3 pos;
    float3 faceNormal;
    float3 shadeNormal;
    float3 albedo;
    float3 emissive;
    float  roughness;
    float  translucency;
    uint   matFlags;
    uint   instFlags;
    bool   isBackface;
};

bool LoadTriangleVertices(RayInstanceInfo inst, uint primIdx, out RayVertex v0, out RayVertex v1, out RayVertex v2) {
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
        i0 = baseV + 0u;
        i1 = baseV + 1u;
        i2 = baseV + 2u;
    }
    v0 = g_vbs[NonUniformResourceIndex(inst.vbSrvIdx)][i0];
    v1 = g_vbs[NonUniformResourceIndex(inst.vbSrvIdx)][i1];
    v2 = g_vbs[NonUniformResourceIndex(inst.vbSrvIdx)][i2];
    return true;
}

uint ResolveHitMaterialId(RayInstanceInfo inst, uint primIdx) {
    uint matId = inst.uniformMatId;
    if (inst.triMatSrvIdx != RT_INVALID_INDEX) {
        matId = RtLoadTriMaterialId(g_triMats[NonUniformResourceIndex(inst.triMatSrvIdx)], primIdx);
    }
    return min(matId, max(g_frame.sceneCounts.y, 1u) - 1u);
}

float4 SampleCandidateAlbedoAlpha(uint instId, uint primIdx, float2 bary, out RayMaterial mat) {
    mat = (RayMaterial)0;
    if (instId >= g_frame.sceneCounts.x) {
        return float4(1.0, 1.0, 1.0, 0.0);
    }
    RayInstanceInfo inst = g_instances[instId];
    uint matId = ResolveHitMaterialId(inst, primIdx);
    mat = g_materials[matId];
    RayVertex v0, v1, v2;
    if (!LoadTriangleVertices(inst, primIdx, v0, v1, v2)) {
        return float4(mat.albedoTint.rgb, 1.0);
    }
    float w0 = 1.0 - bary.x - bary.y;
    float2 uv = v0.uv * w0 + v1.uv * bary.x + v2.uv * bary.y;
    uint albedoTex = RtUnpackLo16(mat.albedo_normalTex);
    if (albedoTex != RT_INVALID_TEX16) {
        return SampleBindlessTex(albedoTex, uv, RtMatAddrU(mat), RtMatAddrV(mat), 0.0);
    }
    return float4(mat.albedoTint.rgb, 1.0);
}

HitSurface EvaluateCommittedHit(uint instId, uint primIdx, float2 bary, float3x4 objToWorld, float3 rayOrigin, float3 rayDir, float rayT) {
    HitSurface s = (HitSurface)0;
    s.pos = rayOrigin + rayDir * rayT;
    s.faceNormal = -rayDir;
    s.shadeNormal = -rayDir;
    if (instId >= g_frame.sceneCounts.x) {
        return s;
    }

    RayInstanceInfo inst = g_instances[instId];
    s.instFlags = inst.flags;
    uint matId = ResolveHitMaterialId(inst, primIdx);
    RayMaterial mat = g_materials[matId];
    s.matFlags = RtMatFlags(mat);

    RayVertex v0, v1, v2;
    if (!LoadTriangleVertices(inst, primIdx, v0, v1, v2)) {
        s.albedo = min(saturate(mat.albedoTint.rgb), float3(0.92, 0.92, 0.92));
        s.emissive = max(mat.emissiveHdr, 0.0);
        return s;
    }
    float w0 = 1.0 - bary.x - bary.y;

    float3 p0 = mul(objToWorld, float4(v0.pos, 1.0));
    float3 p1 = mul(objToWorld, float4(v1.pos, 1.0));
    float3 p2 = mul(objToWorld, float4(v2.pos, 1.0));
    float3 rawFace = cross(p1 - p0, p2 - p0);
    float faceLen2 = dot(rawFace, rawFace);
    float3 fn = faceLen2 > 1e-12 ? rawFace * rsqrt(faceLen2) : -rayDir;

    float3 n0 = RtUnpackOctNormal(v0.octNormal);
    float3 n1 = RtUnpackOctNormal(v1.octNormal);
    float3 n2 = RtUnpackOctNormal(v2.octNormal);
    float3 snObj = n0 * w0 + n1 * bary.x + n2 * bary.y;
    float3 sn = mul((float3x3)objToWorld, snObj);
    float snLen2 = dot(sn, sn);
    sn = snLen2 > 1e-10 ? sn * rsqrt(snLen2) : fn;

    // Orient geometric face normal to match VPK outward vertex normal (handles both CW and CCW Source 2 meshes)
    if (snLen2 > 1e-10 && dot(fn, sn) < 0.0) {
        fn = -fn;
    }
    s.isBackface = (dot(fn, -rayDir) < 0.0);
    if (s.isBackface) {
        fn = -fn;
    }
    if (dot(sn, fn) < 0.0) {
        sn = -sn;
    }
    s.faceNormal = fn;
    s.shadeNormal = sn;

    float2 uv = v0.uv * w0 + v1.uv * bary.x + v2.uv * bary.y;
    uint addrU = RtMatAddrU(mat);
    uint addrV = RtMatAddrV(mat);
    float4 c0 = RtUnpackRgba8(v0.colorBlend);
    float4 c1 = RtUnpackRgba8(v1.colorBlend);
    float4 c2 = RtUnpackRgba8(v2.colorBlend);
    float4 vertCol = c0 * w0 + c1 * bary.x + c2 * bary.y;

    float3 albedo = mat.albedoTint.rgb;
    uint albedoTex = RtUnpackLo16(mat.albedo_normalTex);
    if (albedoTex != RT_INVALID_TEX16) {
        albedo *= SampleBindlessTex(albedoTex, uv, addrU, addrV, 1.0).rgb;
    }
    uint albedo2Tex = RtUnpackLo16(mat.albedo2_overrideIdx);
    if ((s.matFlags & (RT_MAT_FLAG_TWO_WAY_BLEND | RT_MAT_FLAG_THREE_WAY_BLEND)) != 0u && albedo2Tex != RT_INVALID_TEX16) {
        float3 a2 = SampleBindlessTex(albedo2Tex, uv, addrU, addrV, 1.0).rgb * mat.albedoTint.rgb;
        albedo = lerp(albedo, a2, vertCol.a);
    }

    float3 emissive = mat.emissiveHdr;
    uint emissiveTex = RtUnpackHi16(mat.roughMetal_emissiveTex);
    if ((s.matFlags & RT_MAT_FLAG_EMISSIVE) != 0u && emissiveTex != RT_INVALID_TEX16) {
        emissive *= SampleBindlessTex(emissiveTex, uv, addrU, addrV, 1.0).rgb;
    }

    // Extract surface roughness (supports Source 2 csgo_environment* roughness packed in normalTex.a)
    float hitRough = clamp(mat.roughnessScale, 0.04, 1.0);
    uint roughTex = RtUnpackLo16(mat.roughMetal_emissiveTex);
    if (roughTex != RT_INVALID_TEX16) {
        hitRough = saturate(SampleBindlessTex(roughTex, uv, addrU, addrV, 1.0).r * mat.roughnessScale);
    } else if ((s.matFlags & RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA) != 0u) {
        uint normalTex = RtUnpackHi16(mat.albedo_normalTex);
        if (normalTex != RT_INVALID_TEX16) {
            hitRough = saturate(SampleBindlessTex(normalTex, uv, addrU, addrV, 1.0).a * mat.roughnessScale);
        }
    }

    // Apply live MaterialOverrideEntry[256] + porosity-only wet bounce darkening (#21/#50)
    uint matClass = RtMatClass(mat);
    float porosity = DefaultClassPorosity(matClass) * smoothstep(0.12, 0.42, hitRough);
    if (mat.blendMetaIdx != RT_INVALID_INDEX) {
        BlendMaterialMeta bm = g_blendMetas[mat.blendMetaIdx];
        porosity = lerp(bm.layerPorosity.x, bm.layerPorosity.y, vertCol.a) * smoothstep(0.12, 0.42, hitRough);
    }
    float wetMult = 1.0;
    float emissiveScale = 1.0;
    float translucency = mat.translucency;
    uint overrideIdx = RtUnpackHi16(mat.albedo2_overrideIdx);
    if (overrideIdx == RT_INVALID_TEX16) {
        overrideIdx = matClass;
    }
    if (overrideIdx < RT_MAX_MATERIAL_OVERRIDES) {
        MaterialOverrideEntry ov = g_matOverrides[overrideIdx];
        if (ov.albedoTintGain.w > 0.0) {
            albedo *= ov.albedoTintGain.rgb * ov.albedoTintGain.w;
        }
        if (ov.roughMetalPorosity.w >= 0.0) {
            porosity = ov.roughMetalPorosity.w;
        }
        wetMult = ov.coatAnisoWet.z > 0.0 ? ov.coatAnisoWet.z : 1.0;
        emissiveScale = ov.coatAnisoWet.w > 0.0 ? ov.coatAnisoWet.w : 1.0;
        if (ov.glassFoliage.z > 0.0) {
            translucency = ov.glassFoliage.z;
        }
    }

    float metallic = saturate(mat.metallicScale);
    float globalWet = saturate(g_gi.weather.wetnessPuddle.x * wetMult);
    float skyFacing = saturate(fn.z * 0.7 + 0.3);
    float localWet = globalWet * skyFacing * (1.0 - 0.5 * saturate(g_gi.weather.shelterFoliage.x) * (1.0 - skyFacing));
    float porosityStr = saturate(g_gi.weather.porosityRain.x);
    if (metallic < 0.5 && porosity > 0.01 && localWet > 0.01) {
        float darkenExp = 1.0 + 0.7 * porosity * porosityStr * localWet;
        albedo = pow(max(albedo, float3(1e-4, 1e-4, 1e-4)), darkenExp);
    }

    float cover = RtGroundCoverAt(g_tlas, g_gi.weather.groundCover, s.instFlags, s.matFlags, s.pos, fn);
    albedo = lerp(albedo, g_gi.weather.groundCover.rgb, cover);
    metallic *= 1.0 - cover;
    emissiveScale *= 1.0 - cover;
    hitRough = lerp(hitRough, 0.9, cover);

    s.albedo = min(saturate(albedo), float3(0.92, 0.92, 0.92)) * (1.0 - 0.85 * metallic);
    s.emissive = max(emissive * emissiveScale, 0.0);
    s.roughness = hitRough;
    s.translucency = saturate(translucency);
    return s;
}

// ----------------------------------------------------------------------------
// Inline RayQuery Helpers (Visibility with Foliage Cutout & Stained Glass Tint)
// ----------------------------------------------------------------------------
float3 TraceShadowTransmittance(float3 origin, float3 dir, float tMin, float tMax) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = tMin;
    ray.TMax = tMax;

    float3 trans = float3(1.0, 1.0, 1.0);
    bool windRefit = (g_gi.giFlags.x & kGiFlagWindRefitActive) != 0u;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_tlas, RAY_FLAG_NONE, RT_TRACE_WORLD_SHADOW_NO_FX, ray);
    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            uint instId = q.CandidateInstanceID();
            if (instId >= g_frame.sceneCounts.x) {
                continue;
            }
            RayInstanceInfo inst = g_instances[instId];
            if ((inst.flags & RT_INST_FLAG_EMISSIVE_ONLY) != 0u) {
                continue;
            }
            RayMaterial mat;
            float4 tex = SampleCandidateAlbedoAlpha(instId, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), mat);
            uint mFlags = RtMatFlags(mat);
            if ((mFlags & RT_MAT_FLAG_GLASS_STAINED) != 0u) {
                trans *= lerp(float3(1.0, 1.0, 1.0), tex.rgb * mat.albedoTint.rgb, max(0.35, 1.0 - mat.translucency));
                if (max(trans.x, max(trans.y, trans.z)) < 0.02) {
                    q.CommitNonOpaqueTriangleHit();
                }
                continue;
            }
            if ((mFlags & RT_MAT_FLAG_FOLIAGE_ANIM) != 0u && !windRefit && q.CandidateTriangleRayT() < 12.0) {
                continue;
            }
            float cutoff = mat.albedoTint.w > 0.0 ? mat.albedoTint.w : 0.5;
            if (tex.a >= cutoff) {
                q.CommitNonOpaqueTriangleHit();
            }
        }
    }
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        return float3(0.0, 0.0, 0.0);
    }
    return trans * EvaluateSmokeTransmittance(origin, dir, tMax);
}

bool TraceBounceRay(float3 origin, float3 dir, float tMin, float tMax, uint mask, out HitSurface hitSurf, out float hitT, out float3 pathTint) {
    hitSurf = (HitSurface)0;
    hitT = tMax;
    pathTint = float3(1.0, 1.0, 1.0);
    bool windRefit = (g_gi.giFlags.x & kGiFlagWindRefitActive) != 0u;

    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = tMin;
    ray.TMax = tMax;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_tlas, RAY_FLAG_NONE, mask, ray);
    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            uint instId = q.CandidateInstanceID();
            if (instId >= g_frame.sceneCounts.x) {
                continue;
            }
            RayInstanceInfo inst = g_instances[instId];
            if ((inst.flags & RT_INST_FLAG_PARTICLE_SMOKE) != 0u) {
                continue;
            }
            if ((inst.flags & RT_INST_FLAG_EMISSIVE_ONLY) != 0u) {
                q.CommitNonOpaqueTriangleHit();
                continue;
            }
            RayMaterial mat;
            float4 tex = SampleCandidateAlbedoAlpha(instId, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), mat);
            uint mFlags = RtMatFlags(mat);
            if ((mFlags & RT_MAT_FLAG_GLASS_STAINED) != 0u) {
                pathTint *= lerp(float3(1.0, 1.0, 1.0), tex.rgb * mat.albedoTint.rgb, max(0.35, 1.0 - mat.translucency));
                continue;
            }
            if ((mFlags & RT_MAT_FLAG_FOLIAGE_ANIM) != 0u && !windRefit && q.CandidateTriangleRayT() < 12.0) {
                continue;
            }
            float cutoff = mat.albedoTint.w > 0.0 ? mat.albedoTint.w : 0.5;
            if (tex.a >= cutoff) {
                q.CommitNonOpaqueTriangleHit();
            }
        }
    }

    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        hitT = q.CommittedRayT();
        hitSurf = EvaluateCommittedHit(
            q.CommittedInstanceID(),
            q.CommittedPrimitiveIndex(),
            q.CommittedTriangleBarycentrics(),
            q.CommittedObjectToWorld3x4(),
            origin, dir, hitT);
        return true;
    }
    return false;
}

// ----------------------------------------------------------------------------
// Direct Lighting NEE at Cache Vertices (Sun Disk + RIS Local UnifiedLights,
// including RT_LIGHT_FLAG_INDIRECT_ONLY GI fill portals such as de_cache CT/Garage!)
// ----------------------------------------------------------------------------
float3 EvalUnifiedLightUnshadowed(UnifiedLight light, float3 p, float3 n, inout uint seed, out float3 toLight, out float dist, out float clearance, out bool castShadow) {
    uint typeFlags = asuint(light.posAndType.w);
    uint lType = typeFlags & 0xFFu;
    castShadow = (typeFlags & RT_LIGHT_FLAG_CASTS_SHADOW) != 0u;
    bool isIndirectPortal = (typeFlags & RT_LIGHT_FLAG_INDIRECT_ONLY) != 0u;
    clearance = isIndirectPortal ? 14.0 : 16.0;

    float3 samplePos = light.posAndType.xyz;
    float3 rectFwd = float3(0.0, 0.0, -1.0);
    if (lType == RT_LIGHT_TYPE_RECT_AREA || lType == RT_LIGHT_TYPE_EMISSIVE_CARD) {
        float halfW = max(light.dirAndConeOrW.w, 0.5);
        float halfH = max(light.rightAndInnerOrH.w, 0.5);
        float fLen2 = dot(light.dirAndConeOrW.xyz, light.dirAndConeOrW.xyz);
        rectFwd = fLen2 > 1e-6 ? (light.dirAndConeOrW.xyz * rsqrt(fLen2)) : float3(0.0, 0.0, -1.0);
        float3 right = light.rightAndInnerOrH.xyz;
        float rLen2 = dot(right, right);
        if (rLen2 > 1e-6) {
            right *= rsqrt(rLen2);
            float3 up = cross(rectFwd, right);
            float uLen2 = dot(up, up);
            if (uLen2 > 1e-6) {
                up *= rsqrt(uLen2);
                right = cross(up, rectFwd);
                float su = (Rand01(seed) * 2.0 - 1.0) * halfW;
                float sv = (Rand01(seed) * 2.0 - 1.0) * halfH;
                samplePos += right * su + up * sv;
            }
        }
    }

    float3 delta = samplePos - p;
    float d2 = dot(delta, delta);
    float maxR = max(light.colorAndRange.w, 1.0);
    if (d2 >= maxR * maxR || d2 < 1e-6) {
        toLight = float3(0.0, 0.0, 1.0);
        dist = 0.0;
        return float3(0.0, 0.0, 0.0);
    }
    dist = sqrt(d2);
    toLight = delta / dist;
    float ndl = dot(n, toLight);
    if (ndl <= 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    float window = RtLightWindow(typeFlags, dist, maxR) * RtLightBounceScale(typeFlags);
    float atten = 0.0;
    if (lType == RT_LIGHT_TYPE_RECT_AREA || lType == RT_LIGHT_TYPE_EMISSIVE_CARD) {
        clearance = isIndirectPortal ? 14.0 : 10.0;
        float facing = dot(-toLight, rectFwd);
        if ((typeFlags & RT_LIGHT_FLAG_TWO_SIDED) != 0u) {
            facing = abs(facing);
        }
        float area = 4.0 * max(light.dirAndConeOrW.w, 0.5) * max(light.rightAndInnerOrH.w, 0.5);
        atten = min(area * saturate(facing) / max(d2, 16.0), kTwoPi) * window;
    } else {
        // Match RtRestirDi.hlsl:527-528 bounded near-field r^2 / max(r^2, d^2) attenuation
        float rad = (lType == RT_LIGHT_TYPE_SPOT) ? 8.0 : clamp(light.dirAndConeOrW.w, 1.0, 256.0);
        clearance = max(rad + 8.0, 16.0);
        float r2 = rad * rad;
        atten = (r2 / max(r2, d2)) * window;
        if (lType == RT_LIGHT_TYPE_SPOT) {
            float cosOuter = light.dirAndConeOrW.w;
            float cosInner = light.rightAndInnerOrH.w;
            float cosTheta = dot(-toLight, normalize(light.dirAndConeOrW.xyz));
            atten *= smoothstep(cosOuter, max(cosOuter + 0.001, cosInner), cosTheta);
        }
    }
    return light.colorAndRange.rgb * (atten * ndl);
}

float3 EvaluateDirectNee(HitSurface surf, inout uint seed) {
    float3 direct = float3(0.0, 0.0, 0.0);
    float3 origin = surf.pos + surf.faceNormal * 0.35;

    // 1. Directional Sun Disk (with backlit foliage/cloth transmission)
    float3 sunDir = normalize(g_hdri.sunDirAndRadius.xyz);
    float3 sunColor = g_hdri.sunColorAndSolidAngle.rgb;
    if (Luminance(sunColor) > 1e-5) {
        float tanHalf = max(g_hdri.sunDirAndRadius.w, 0.0);
        float3 sampleSunDir = sunDir;
        if (tanHalf > 1e-5) {
            float3 st, sb;
            BuildOrthonormalBasis(sunDir, st, sb);
            float r = sqrt(Rand01(seed)) * tanHalf;
            float phi = kTwoPi * Rand01(seed);
            sampleSunDir = normalize(sunDir + (st * cos(phi) + sb * sin(phi)) * r);
        }
        float ndl = dot(surf.shadeNormal, sampleSunDir);
        if (ndl > 0.0) {
            float3 vis = TraceShadowTransmittance(origin, sampleSunDir, 0.25, 16384.0);
            direct += sunColor * (ndl * kInvPi) * vis;
        } else if ((surf.matFlags & RT_MAT_FLAG_TRANSMISSIVE) != 0u && surf.translucency > 0.01) {
            float backNdl = saturate(-ndl * 0.7 + 0.3);
            float3 backOrigin = surf.pos - surf.faceNormal * 0.35;
            float3 vis = TraceShadowTransmittance(backOrigin, sampleSunDir, 0.25, 16384.0);
            direct += sunColor * (backNdl * surf.translucency * kInvPi) * vis;
        }
    }

    // 2. RIS Local / Area UnifiedLights (1 shadow ray from up to 32 random candidates for fast indoor cellar convergence)
    uint lightCount = g_frame.modeAndFlags.w;
    if (lightCount > 0u) {
        uint candidates = min(lightCount, 32u);
        float wSum = 0.0;
        float3 chosenContrib = float3(0.0, 0.0, 0.0);
        float3 chosenToLight = float3(0.0, 0.0, 1.0);
        float chosenDist = 0.0;
        float chosenClearance = 16.0;
        bool chosenShadow = false;
        float chosenTarget = 0.0;

        [loop]
        for (uint c = 0u; c < candidates; ++c) {
            uint idx = PcgHash(seed + c * 7919u) % lightCount;
            float3 toL;
            float d;
            float clr;
            bool sh;
            float3 contrib = EvalUnifiedLightUnshadowed(g_lights[idx], surf.pos, surf.shadeNormal, seed, toL, d, clr, sh);
            float target = Luminance(contrib);
            float w = target * float(lightCount);
            wSum += w;
            if (w > 0.0 && Rand01(seed) * wSum <= w) {
                chosenContrib = contrib;
                chosenToLight = toL;
                chosenDist = d;
                chosenClearance = clr;
                chosenShadow = sh;
                chosenTarget = target;
            }
        }
        if (chosenTarget > 1e-6 && wSum > 0.0) {
            float weight = wSum / (float(candidates) * chosenTarget);
            float3 vis = (chosenShadow && chosenDist > chosenClearance + 0.25)
                ? TraceShadowTransmittance(origin, chosenToLight, 0.25, chosenDist - chosenClearance)
                : float3(1.0, 1.0, 1.0);
            // Soft-clamp single-deposit RIS local-light variance spikes so lucky 1-in-N lamp hits don't poison SHaRC cells
            direct += SoftClampRadiance(chosenContrib * (weight * kInvPi) * vis, 3.0, 6.0);
        }
    }

    return direct;
}

// ============================================================================
// Kernel 1: CacheClearCS
// ============================================================================
[numthreads(256, 1, 1)]
void CacheClearCS(uint3 id : SV_DispatchThreadID) {
    uint slot = id.x;
    uint slotCount = g_gi.giDims.z + 1u;
    if (slot >= slotCount) return;
    g_sharcKeysUav[slot] = uint2(0u, 0u);
    g_sharcResolvedUav[slot] = uint2(0u, 0u);
    g_sharcMetaUav[slot] = 0u;
    uint baseIdx = slot * 4u;
    g_sharcAccumUav[baseIdx + 0u] = 0u;
    g_sharcAccumUav[baseIdx + 1u] = 0u;
    g_sharcAccumUav[baseIdx + 2u] = 0u;
    g_sharcAccumUav[baseIdx + 3u] = 0u;
}

// ============================================================================
// Kernel 2: CacheUpdateCS (Sparse 2-Bounce World-Space Cache Seeding)
// ============================================================================
[numthreads(8, 8, 1)]
void CacheUpdateCS(uint3 id : SV_DispatchThreadID) {
    uint stride = max(g_gi.giDims.w, 2u);
    uint frameIdx = g_frame.renderDims.z;
    uint2 tileJitter = uint2((frameIdx * 3u) % stride, (frameIdx * 5u + (frameIdx / stride)) % stride);
    uint2 px = id.xy * stride + tileJitter;
    uint2 dims = g_frame.renderDims.xy;
    if (px.x >= dims.x || px.y >= dims.y) return;

    uint matMeta = g_gbufMatMetaNg.Load(int3(px, 0));
    if ((matMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u) return;

    float depth = g_gbufDepth.Load(int3(px, 0));
    float3 p0;
    if (!ReconstructWorldPos(px, dims, depth, g_frame.invViewProj, p0)) return;

    float4 normRough = g_gbufNormalRough.Load(int3(px, 0));
    float3 nS = UnpackGbufNormal(normRough);
    float3 nG = UnpackGbufGeomNormal(matMeta, nS);

    uint seed = PcgHash(px.x + px.y * 16384u + frameIdx * 747796405u);

    float3 toCam = g_frame.cameraPosAndTime.xyz - p0;
    float viewDist = length(toCam);
    toCam = viewDist > 1e-5 ? toCam / viewDist : float3(0.0, 0.0, 1.0);

    float3 rayOrigin = OffsetRayOrigin(p0, nG, toCam, viewDist);
    float3 rayDir = SampleCosineHemisphere(nS, Rand01(seed), Rand01(seed));
    if (dot(rayDir, nG) <= 0.01) {
        rayDir = normalize(rayDir - 2.0 * dot(rayDir, nG) * nG);
    }

    // Trace 2-bounce path: vertex 0 = hit x1, vertex 1 = hit x2
    HitSurface verts[2];
    float3 directVert[2];
    float3 tintVert[2];
    float  smokeVert[2];
    float  skyVisVert[2];
    uint   validCount = 0u;
    float3 terminalRad = float3(0.0, 0.0, 0.0);

    [loop]
    for (uint bounce = 0u; bounce < 2u; ++bounce) {
        HitSurface hs;
        float hitT;
        float3 tint;
        if (!TraceBounceRay(rayOrigin, rayDir, 0.20, 16384.0, RT_TRACE_RTGI_BOUNCE, hs, hitT, tint)) {
            float smokeT = EvaluateSmokeTransmittance(rayOrigin, rayDir, 4096.0);
            terminalRad = SampleEnvMapLighting(rayDir) * tint * smokeT;
            if (bounce > 0u) {
                skyVisVert[bounce - 1u] = 1.0;
            }
            break;
        }
        // Reject rays that slipped through hairline seams into hollow one-sided CS2 modular walls/stones:
        // do not deposit or bounce further inside the hollow wall (eliminates cyan mortar/cornice leaks).
        bool oneSidedBack = hs.isBackface &&
            (hs.matFlags & (RT_MAT_FLAG_DOUBLE_SIDED | RT_MAT_FLAG_TRANSMISSIVE | RT_MAT_FLAG_ALPHA_TEST)) == 0u;
        if (oneSidedBack) {
            terminalRad = float3(0.0, 0.0, 0.0);
            break;
        }
        float smokeT = EvaluateSmokeTransmittance(rayOrigin, rayDir, hitT);
        verts[bounce] = hs;
        directVert[bounce] = EvaluateDirectNee(hs, seed);
        tintVert[bounce] = tint;
        smokeVert[bounce] = smokeT;
        skyVisVert[bounce] = 0.0;
        validCount = bounce + 1u;

        // Next bounce direction
        float3 nextDir = SampleCosineHemisphere(hs.shadeNormal, Rand01(seed), Rand01(seed));
        if (dot(nextDir, hs.faceNormal) <= 0.01) {
            nextDir = normalize(nextDir - 2.0 * dot(nextDir, hs.faceNormal) * hs.faceNormal);
        }
        rayOrigin = hs.pos + hs.faceNormal * 0.35;
        rayDir = nextDir;
    }

    // Recursive cache closure at bounce 2 (distinct downstream surface hs2 -> provably convergent Neumann series)
    if (validCount == 2u) {
        HitSurface hs2;
        float hitT2;
        float3 tint2;
        if (!TraceBounceRay(rayOrigin, rayDir, 0.20, 16384.0, RT_TRACE_RTGI_BOUNCE, hs2, hitT2, tint2)) {
            float smokeT2 = EvaluateSmokeTransmittance(rayOrigin, rayDir, 4096.0);
            terminalRad = SampleEnvMapLighting(rayDir) * tint2 * smokeT2;
            skyVisVert[1] = 1.0;
        } else {
            float smokeT2 = EvaluateSmokeTransmittance(rayOrigin, rayDir, hitT2);
            bool oneSidedBack2 = hs2.isBackface &&
                (hs2.matFlags & (RT_MAT_FLAG_DOUBLE_SIDED | RT_MAT_FLAG_TRANSMISSIVE | RT_MAT_FLAG_ALPHA_TEST)) == 0u;
            if (oneSidedBack2) {
                terminalRad = float3(0.0, 0.0, 0.0);
            } else {
                bool found2 = false;
                float4 cached2 = QuerySharcRadiance(hs2.pos, hs2.faceNormal, found2);
                float3 out2 = hs2.emissive + (found2 ? hs2.albedo * cached2.rgb : float3(0.0, 0.0, 0.0));
                terminalRad = out2 * tint2 * smokeT2;
            }
            // skyVis strictly tracks direct 1-hop open-sky hemisphere visibility; never propagate multi-bounce skyVis indoors
            skyVisVert[1] = 0.0;
        }
    }

    // Back-propagate and deposit into static SHaRC cells (energy-conserving albedo <= 0.92 guarantees convergence)
    float3 incoming = terminalRad;
    [loop]
    for (int k = int(validCount) - 1; k >= 0; --k) {
        HitSurface hs = verts[k];
        float3 totalIrradiance = directVert[k] + incoming;
        float3 outgoing = hs.emissive + hs.albedo * totalIrradiance;

        if ((hs.instFlags & RT_INST_FLAG_DYNAMIC_ACTOR) == 0u) {
            DepositSharcSample(hs.pos, hs.faceNormal, totalIrradiance, skyVisVert[k]);
        }

        incoming = outgoing * tintVert[k] * smokeVert[k];
    }
}

// ============================================================================
// Kernel 3: CacheResolveCS (EMA Resolve, Fast-Converge Ramp & 120-Frame LRU)
// ============================================================================
[numthreads(256, 1, 1)]
void CacheResolveCS(uint3 id : SV_DispatchThreadID) {
    uint slot = id.x;
    uint slotCount = g_gi.giDims.z + 1u;
    if (slot >= slotCount) return;

    uint keyFp = g_sharcKeysUav[slot].x;
    if (keyFp == 0u) return;

    uint baseIdx = slot * 4u;
    uint qR = g_sharcAccumUav[baseIdx + 0u];
    uint qG = g_sharcAccumUav[baseIdx + 1u];
    uint qB = g_sharcAccumUav[baseIdx + 2u];
    uint qCS = g_sharcAccumUav[baseIdx + 3u];

    uint frameSamples = qCS & 0xFFFFu;
    uint skyHits = (qCS >> 16u) & 0xFFFFu;
    uint curFrame16 = g_frame.renderDims.z & 0xFFFFu;

    // g_sharcKeysUav[slot].y exclusively stages raw convergence state (low16 = rawSamples, high16 = unbiased rawSky16);
    // g_sharcKeys[slot].x (keyFp) and g_sharcMeta[slot] binary ABI remain 100% unchanged for all consumers.
    uint aux = g_sharcKeysUav[slot].y;
    uint oldRaw = aux & 0xFFFFu;
    float oldRawSky = float((aux >> 16u) & 0xFFFFu) * (1.0 / 65535.0);

    uint meta = g_sharcMetaUav[slot];
    uint lastFrame16 = (meta >> 16u) & 0xFFFFu;

    if (frameSamples > 0u) {
        // Clear accumulation bucket for next frame
        g_sharcAccumUav[baseIdx + 0u] = 0u;
        g_sharcAccumUav[baseIdx + 1u] = 0u;
        g_sharcAccumUav[baseIdx + 2u] = 0u;
        g_sharcAccumUav[baseIdx + 3u] = 0u;

        float invDenom = 1.0 / (max(g_gi.sharcParams.w, 64.0) * float(frameSamples));
        float3 newRad = float3(float(qR), float(qG), float(qB)) * invDenom;
        float newSky = saturate(float(skyHits) / float(frameSamples));

        float4 oldRadSky = UnpackFp16ToFloat4(g_sharcResolvedUav[slot]);
        uint maxSamples = max(1u, uint(round(g_gi.sharcParams.z)));
        uint effPrev = min(oldRaw, maxSamples > 1u ? (maxSamples - 1u) : 0u);

        // Softly suppress isolated 1..2-sample outlier spikes into an established dark cell
        // (bypassed during RT_DIRTY_* ramps where maxSamples < 6 so real light changes react fast).
        if (oldRaw >= 2u && frameSamples <= 2u && maxSamples >= kSharcOutlierMinMaxSamples) {
            float oldLum = Luminance(oldRadSky.rgb);
            float newLum = Luminance(newRad);
            float softLimit = max(oldLum * 2.5, 0.50);
            if (newLum > softLimit && newLum > 1e-6) {
                float excess = newLum - softLimit;
                float clampedLum = softLimit + softLimit * (excess / (excess + softLimit));
                newRad *= (clampedLum / newLum);
            }
        }

        float denom = float(effPrev + frameSamples);
        float3 blendedRad = (oldRadSky.rgb * float(effPrev) + newRad * float(frameSamples)) / max(denom, 1.0);
        float blendedSky = (oldRawSky * float(effPrev) + newSky * float(frameSamples)) / max(denom, 1.0);

        uint nextRaw = min(effPrev + frameSamples, maxSamples);
        uint rawSky16 = uint(round(saturate(blendedSky) * 65535.0));
        g_sharcKeysUav[slot].y = (nextRaw & 0xFFFFu) | ((rawSky16 & 0xFFFFu) << 16u);

        // Conservative indoor skyVis threshold: stray doorway/seam hits (<= 14% of hemisphere) publish 0.00 skyVis,
        // and low-sample cells (< 3 samples) stay at 0.00 skyVis while RGB irradiance publishes at >= 1 sample
        // for instant Frame-1 bounce fill during rapid 180-deg camera orbits (#318/#337).
        float skyRamp = smoothstep(2.0, 6.0, float(nextRaw));
        float pubSky = saturate((blendedSky - 0.14) / 0.86) * skyRamp;
        g_sharcResolvedUav[slot] = PackFloat4ToFp16(float4(blendedRad, pubSky));

        // Publish RGB immediately on sample 1 (zero polka-dot/voxel risk after #281 & #297)
        uint minPub = min(kSharcMinPublishSamples, maxSamples);
        uint pubSamples = (nextRaw >= minPub) ? nextRaw : 0u;
        g_sharcMetaUav[slot] = (pubSamples & 0xFFFFu) | (curFrame16 << 16u);
    } else {
        uint age = (curFrame16 - lastFrame16) & 0xFFFFu;
        if (age > kSharcLruEvictFrames) {
            g_sharcKeysUav[slot] = uint2(0u, 0u);
            g_sharcResolvedUav[slot] = uint2(0u, 0u);
            g_sharcMetaUav[slot] = 0u;
            g_sharcAccumUav[baseIdx + 0u] = 0u;
            g_sharcAccumUav[baseIdx + 1u] = 0u;
            g_sharcAccumUav[baseIdx + 2u] = 0u;
            g_sharcAccumUav[baseIdx + 3u] = 0u;
        }
    }
}
