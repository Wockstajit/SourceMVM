// ============================================================================
// RtRestirGi.hlsl - Half/Full-Res ReSTIR GI + Offline Multi-SPP Path Tracer
//
// Real-time interactive passes (Sync A List A, SM 6.5 -T cs_6_5 -O3):
//   1. RtgiInitialTraceCS    : 1 cosine diffuse ray/px (0xAF world; 0x01 VM wall
//                              guard + 0xA7 VM bounce), SHaRC cache hit eval,
//                              inline direct+cache for dynamic actors, analytical
//                              smokeVolumes[8] transmittance + Air L1 SH in-scatter.
//   2. RtgiTemporalReuseCS   : IN_MV reprojection, strict isViewmodel isolation,
//                              zero-ray SHaRC / HDRI refresh of temporal radiance,
//                              clamped Jacobian J in [0.1, 10], dirty M-cap ramp.
//   3. RtgiSpatialReuseCS    : Pairwise MIS spatial reuse (4 blue-noise neighbors)
//                              + 1 final visibility RayQuery against thin walls.
//   4. RtgiResolveUpsampleCS : 2x2 joint-bilateral upsample to full-res demodulated
//                              IN_DIFF_RADIANCE_HITDIST (RGBA16F) + zero-ray
//                              RTGI_Irradiance(-N) backlit foliage/cloth transmission.
//
// Offline cinematic pass (RenderSessionDriver TDR-safe 2-4 spp batches):
//   5. RtgiOfflinePathTraceCS: Unbiased 4-8 bounce path tracer with Russian Roulette,
//                              NEE + MIS (Sun disk + HDRI 2D CDF + UnifiedLights),
//                              optional terminal SHaRC closure at bounce >= 4.
// ============================================================================

#include "RtLightingAbi.h"
#include "RtGroundCover.hlsli"

static const float kPi = 3.14159265359;
static const float kInvPi = 0.31830988618;
static const float kTwoPi = 6.28318530718;
static const uint  kSharcProbeSteps = 6u;

static const uint kGiFlagHalfRes             = 1u << 0;
static const uint kGiFlagWindRefitActive     = 1u << 1;
static const uint kGiFlagSpatialVisRay       = 1u << 2;
static const uint kGiFlagOfflineTermCache    = 1u << 3;
static const uint kGiFlagOctGbufNormal       = 1u << 4;
static const uint kGiFlagResetTemporal       = 1u << 5;
static const uint kGiFlagResetAirHistory     = 1u << 6;
static const uint kGiFlagAiDenoiserInput     = 1u << 7;
static const uint kGiFlagSppShift            = 8u;
static const uint kGiFlagSppMask             = 0x7u;
static const uint kGiFlagLivePath            = 1u << 11;

static const uint kResFlagSky                = 1u << 16;
static const uint kResFlagDynamic            = 1u << 17;
static const uint kResFlagViewmodel          = 1u << 18;
static const uint kResFlagValid              = 1u << 19;

// 32 B ReSTIR GI Reservoir (exact match to C++ RtGiReservoir static_assert)
struct RtGiReservoir {
    float3 hitPos;       //  0..11: world bounce hit pos, or unit sky dir if kResFlagSky
    uint   hitNormalOct; // 12..15: RtPackOctNormal(hitNormal)
    uint2  radAndDist16; // 16..23: packed FP16 (rad.r, rad.g) in .x, (rad.b, hitDist) in .y
    float  W;            // 24..27: unbiased reservoir weight
    uint   mAndFlags;    // 28..31: low16 = M, high16 = kResFlag_*
};

struct RtGiPassParams {
    MaterialWeatherParams weather;
    float4 smokeVolumes[RT_MAX_SMOKES];
    float4 sharcParams;
    float4 airOriginAndPitch;
    float4 prevAirOriginAndBlend;
    float4 giTuning;     // x=bounceGain, y=skyGain, z=smokeExtinction, w=offlineMaxBounces
    uint4  giDims;       // x=giW, y=giH, z=sharcSlotMask, w=cacheUpdateStride
    uint4  giFlags;      // x=flags, y=spatialPassIdx, z=offlineBatchStart, w=offlineBatchCount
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
Texture2D<float>                       g_gbufDepth        : register(t10, space0);
Texture2D<float4>                      g_gbufNormalRough  : register(t11, space0);
Texture2D<float4>                      g_gbufDiffuseAo    : register(t12, space0);
Texture2D<uint>                        g_gbufMatMetaNg    : register(t13, space0);
Texture2D<float4>                      g_gbufMotionVec    : register(t14, space0);
Texture2D<float>                       g_prevGbufDepth    : register(t15, space0);
Texture2D<float4>                      g_prevGbufNormRough: register(t16, space0);
Texture2D<uint>                        g_prevGbufMatMeta  : register(t17, space0);
StructuredBuffer<uint2>                g_sharcKeysSrv     : register(t18, space0);
StructuredBuffer<uint2>                g_sharcResolvedSrv : register(t19, space0);
StructuredBuffer<uint>                 g_sharcMetaSrv     : register(t20, space0);
Texture3D<float4>                      g_airShRSrv        : register(t21, space0);
Texture3D<float4>                      g_airShGSrv        : register(t22, space0);
Texture3D<float4>                      g_airShBSrv        : register(t23, space0);
StructuredBuffer<RtGiReservoir>        g_reservoirsInSrv  : register(t24, space0);

RWStructuredBuffer<RtGiReservoir>      g_reservoirsOutUav : register(u8,  space0);
RWTexture2D<float4>                    g_rtgiOutUav       : register(u9,  space0);

Texture2D<float4>                      g_tex[]            : register(t0, space1);
StructuredBuffer<RayVertex>            g_vbs[]            : register(t0, space2);
StructuredBuffer<uint>                 g_ibs[]            : register(t0, space3);
ByteAddressBuffer                      g_triMats[]        : register(t0, space4);

SamplerState                           g_linearWrap       : register(s0, space0);
SamplerState                           g_linearClamp      : register(s1, space0);

// ----------------------------------------------------------------------------
// Math, RNG & Reservoir Packing Helpers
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

// Hue-preserving Reinhard soft firefly knee: exact identity below `knee`, smooth asymptote `cap`.
float3 SoftClampRadiance(float3 c, float knee, float cap) {
    if (!all(isfinite(c))) return float3(0.0, 0.0, 0.0); // An infinity turns into NaN below and stays in the history
    c = max(c, 0.0);
    float lum = Luminance(c);
    if (lum <= knee || lum <= 1e-6) return c;
    float span = max(cap - knee, 1e-3);
    float excess = lum - knee;
    float newLum = knee + span * (excess / (excess + span));
    return c * (newLum / lum);
}

uint2 PackFloat4ToFp16(float4 v) {
    float4 c = clamp(v, float4(0.0, 0.0, 0.0, 0.0), float4(65000.0, 65000.0, 65000.0, 65000.0));
    return uint2(
        (f32tof16(c.x) & 0xFFFFu) | ((f32tof16(c.y) & 0xFFFFu) << 16u),
        (f32tof16(c.z) & 0xFFFFu) | ((f32tof16(c.w) & 0xFFFFu) << 16u));
}

float4 UnpackFp16ToFloat4(uint2 p) {
    return float4(
        f16tof32(p.x & 0xFFFFu),
        f16tof32((p.x >> 16u) & 0xFFFFu),
        f16tof32(p.y & 0xFFFFu),
        f16tof32((p.y >> 16u) & 0xFFFFu));
}

RtGiReservoir EmptyReservoir() {
    RtGiReservoir r;
    r.hitPos = float3(0.0, 0.0, 0.0);
    r.hitNormalOct = 0u;
    r.radAndDist16 = uint2(0u, 0u);
    r.W = 0.0;
    r.mAndFlags = 0u;
    return r;
}

void BuildOrthonormalBasis(float3 n, out float3 t, out float3 b) {
    float3 up = abs(n.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

uint GetInteractiveSpp() {
    uint s = (g_gi.giFlags.x >> kGiFlagSppShift) & kGiFlagSppMask;
    return clamp(s == 0u ? 1u : s, 1u, 4u);
}

float3 SampleCosineHemisphere(float3 n, float u1, float u2) {
    // Clamp u1 <= 0.98 so cosTheta = sqrt(1 - u1) >= 0.141, eliminating grazing-angle 1/cosTheta fireflies.
    float u1Safe = saturate(u1) * 0.98;
    float r = sqrt(u1Safe);
    float phi = kTwoPi * u2;
    float3 t, b;
    BuildOrthonormalBasis(n, t, b);
    return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(0.0, 1.0 - u1Safe)));
}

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
    return outP + nGeom * 0.12 + toCam * max(0.15, viewDist * 0.0005);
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
    if (len2 < 1e-6 || !all(isfinite(ng))) return fallbackNormal;
    ng *= rsqrt(len2);
    // Orient D3D11 screen-space cross(ddx_fine, ddy_fine) N_g into shading normal's hemisphere (#232)
    if (dot(ng, fallbackNormal) < 0.0) ng = -ng;
    return normalize(lerp(fallbackNormal, ng, smoothstep(0.20, 0.50, dot(ng, fallbackNormal))));
}

bool ReconstructSurfacePos(uint2 px, uint2 dims, float depth, bool isVm, bool isPrev, out float3 worldPos) {
    float minD = g_frame.depthParams.x;
    float spanD = max(g_frame.depthParams.y, 1e-6);
    bool reversed = g_frame.depthParams.z > 0.5;
    float2 ndc = (float2(px) + 0.5) / float2(dims) * float2(2.0, -2.0) + float2(-1.0, 1.0);
    if (isVm) {
        // Exact CS2 [0, 0.1] viewmodel projection & reversed-Z depth validity (matches RtMaterialOverride.hlsl:213)
        float vmSpan = max(g_frame.depthParams.w, 1e-4);
        bool vmValid = reversed ? (depth > 1e-6) : (depth < 1.0 - 1e-6);
        float vmZ = saturate(depth / vmSpan);
        float4 h = mul(g_frame.vmInvViewProj, float4(ndc, vmZ, 1.0));
        float4 eye = mul(g_frame.vmInvViewProj, float4(0.0, 0.0, 1.0, 0.0));
        if (!vmValid || abs(h.w) <= 1e-8 || abs(eye.w) <= 1e-8) {
            worldPos = float3(0.0, 0.0, 0.0);
            return false;
        }
        float3 camPos = isPrev ? g_frame.prevCameraPosAndDt.xyz : g_frame.cameraPosAndTime.xyz;
        worldPos = camPos + (h.xyz / h.w - eye.xyz / eye.w);
        return all(isfinite(worldPos));
    }
    bool valid = reversed ? (depth > minD + 1e-6) : (depth < minD + spanD - 1e-6);
    float4 h = mul(isPrev ? g_frame.prevInvViewProj : g_frame.invViewProj, float4(ndc, (depth - minD) / spanD, 1.0));
    worldPos = h.xyz / (abs(h.w) > 1e-8 ? h.w : 1.0);
    return valid && abs(h.w) > 1e-8 && all(isfinite(worldPos));
}

uint2 GiToFullPixel(uint2 giPx, uint frameIdx) {
    if ((g_gi.giFlags.x & kGiFlagHalfRes) == 0u) return giPx;
    static const uint2 kOffsets[4] = { uint2(0u, 0u), uint2(1u, 1u), uint2(1u, 0u), uint2(0u, 1u) };
    uint2 fullPx = giPx * 2u + kOffsets[frameIdx & 3u];
    return min(fullPx, g_frame.renderDims.xy - 1u);
}

// ----------------------------------------------------------------------------
// Surface SHaRC + Mid-Air L1 SH + HDRI + Smoke Helpers
// ----------------------------------------------------------------------------
uint QuantizeNormal6(float3 n) {
    float3 a = abs(n);
    if (a.x >= a.y && a.x >= a.z) return n.x >= 0.0 ? 0u : 1u;
    if (a.y >= a.z) return n.y >= 0.0 ? 2u : 3u;
    return n.z >= 0.0 ? 4u : 5u;
}

uint SharcComputeLod(float3 worldPos) {
    float dist = length(worldPos - g_frame.cameraPosAndTime.xyz);
    return min(5u, uint(floor(log2(max(1.0, dist / max(g_gi.sharcParams.y, 32.0))))));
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

bool ReadSharcCell(float3 worldPos, float3 normal, uint lod, out float4 radSky, out uint samples) {
    radSky = float4(0.0, 0.0, 0.0, 0.0);
    samples = 0u;
    uint2 kh = SharcHashKey(worldPos, normal, lod);
    uint mask = g_gi.giDims.z;
    [unroll]
    for (uint probe = 0u; probe < kSharcProbeSteps; ++probe) {
        uint slot = (kh.x + probe) & mask;
        uint keyFp = g_sharcKeysSrv[slot].x;
        if (keyFp == 0u) return false;
        if (keyFp == kh.y) {
            samples = g_sharcMetaSrv[slot] & 0xFFFFu;
            if (samples > 0u) {
                radSky = UnpackFp16ToFloat4(g_sharcResolvedSrv[slot]);
                return true;
            }
            return false;
        }
    }
    return false;
}

bool QuerySharcLevel(float3 worldPos, float3 normal, uint lod, out float4 radSky) {
    uint samples;
    return ReadSharcCell(worldPos, normal, lod, radSky, samples);
}

#include "RtSharcBlend.hlsli"

// Light cache lookup for a bounce hit, blended over the cells around it. (It used to pick one cell at random per
// ray, which hid the cell edges but added that randomness to every bounce as noise.) Coarser levels stop at
// LOD 4 (128 HU) so giant 256 HU cells never bleed outdoor sky across thin walls.
bool QuerySharc(float3 worldPos, float3 normal, out float4 radSky) {
    uint lod = SharcComputeLod(worldPos);
    if (QuerySharcBlended(worldPos, normal, lod, 4u, g_gi.sharcParams.x, radSky)) return true;
    if (lod + 2u <= 4u && QuerySharcLevel(worldPos, normal, lod + 2u, radSky)) return true;

    // Tangent-plane 4-neighbor fallback at min(lod+1, 4): fills sparse off-screen walls strictly along surface plane
    float3 t, b;
    BuildOrthonormalBasis(normal, t, b);
    uint nbLod = min(lod + 1u, 4u);
    float nbStep = max(g_gi.sharcParams.x, 2.0) * float(1u << nbLod);
    float4 nbSum = float4(0.0, 0.0, 0.0, 0.0);
    float  nbCnt = 0.0;
    float4 tmp;
    if (QuerySharcLevel(worldPos + t * nbStep, normal, nbLod, tmp)) { nbSum += tmp; nbCnt += 1.0; }
    if (QuerySharcLevel(worldPos - t * nbStep, normal, nbLod, tmp)) { nbSum += tmp; nbCnt += 1.0; }
    if (QuerySharcLevel(worldPos + b * nbStep, normal, nbLod, tmp)) { nbSum += tmp; nbCnt += 1.0; }
    if (QuerySharcLevel(worldPos - b * nbStep, normal, nbLod, tmp)) { nbSum += tmp; nbCnt += 1.0; }
    if (nbCnt > 0.0) {
        radSky = nbSum / nbCnt;
        return true;
    }
    radSky = float4(0.0, 0.0, 0.0, 0.0);
    return false;
}

// Sloan 7xfloat4 L2 Cosine-Convolved Diffuse SH9 evaluation (matches RtSkyBackdrop.hlsl:178-189)
float3 EvalEnvDiffuseSh9Sloan(float3 worldDir) {
    float3 n = normalize(mul((float3x3)g_hdri.hdriWorldToLocal, worldDir));
    float4 n1 = float4(n, 1.0);
    float4 vB = float4(n.x * n.y, n.y * n.z, n.z * n.z, n.z * n.x);
    float  vC = n.x * n.x - n.y * n.y;
    float3 res;
    res.x = dot(g_envDiffuseSh9[0], n1) + dot(g_envDiffuseSh9[3], vB) + g_envDiffuseSh9[6].x * vC;
    res.y = dot(g_envDiffuseSh9[1], n1) + dot(g_envDiffuseSh9[4], vB) + g_envDiffuseSh9[6].y * vC;
    res.z = dot(g_envDiffuseSh9[2], n1) + dot(g_envDiffuseSh9[5], vB) + g_envDiffuseSh9[6].z * vC;
    return max(res, 0.0) * g_hdri.skyTintAndExposure.rgb * g_hdri.skyTintAndExposure.w * g_gi.giTuning.y;
}

float3 SampleAirAmbientL1SH(float3 worldPos, float3 dir) {
    float pitch = max(g_gi.airOriginAndPitch.w, 8.0);
    float3 ext = float3(32.0, 32.0, 16.0) * pitch;
    float3 uvw = (worldPos - g_gi.airOriginAndPitch.xyz) / ext;
    if (all(uvw > 0.0) && all(uvw < 1.0)) {
        float4 shR = g_airShRSrv.SampleLevel(g_linearClamp, uvw, 0.0);
        float4 shG = g_airShGSrv.SampleLevel(g_linearClamp, uvw, 0.0);
        float4 shB = g_airShBSrv.SampleLevel(g_linearClamp, uvw, 0.0);
        // Pre-convolved L1 irradiance SH (matches RtAirAmbient.hlsl & RtFroxels.hlsl)
        float4 b = float4(1.0, dir.y, dir.z, dir.x);
        return max(float3(dot(shR, b), dot(shG, b), dot(shB, b)), 0.0);
    }
    return EvalEnvDiffuseSh9Sloan(dir);
}

float3 SampleEnvMapLighting(float3 worldDir) {
    float3 d = normalize(mul((float3x3)g_hdri.hdriWorldToLocal, worldDir));
    float u = frac(atan2(d.y, d.x) * (0.5 * kInvPi) + 0.5);
    float v = acos(clamp(d.z, -1.0, 1.0)) * kInvPi;
    float3 sky = g_envMapLighting.SampleLevel(g_linearClamp, float2(u, v), 0.0).rgb;
    return max(sky, 0.0) * g_hdri.skyTintAndExposure.rgb * g_hdri.skyTintAndExposure.w * g_gi.giTuning.y;
}

// Pure scalar smoke transmittance in [0, 1] for shadow rays (never adds in-scatter to visibility!)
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
            if (t1 > t0) {
                float midT = 0.5 * (t0 + t1);
                float3 midPt = origin + dir * midT;
                float radial = saturate(1.0 - dot(midPt - sv.xyz, midPt - sv.xyz) / (sv.w * sv.w));
                optical += (t1 - t0) * ext * (0.4 + 0.6 * radial);
            }
        }
    }
    return exp(-optical);
}

// Analytical smokeVolumes[8] transmittance + Air L1 SH in-scatter along ray segment
void ApplySmokeAlongRay(float3 origin, float3 dir, float maxT, inout float3 radiance) {
    uint count = min(g_frame.sceneCounts.z, RT_MAX_SMOKES);
    if (count == 0u) return;
    float ext = max(g_gi.giTuning.z, 0.005);
    float optical = 0.0;
    float nearestMidT = maxT;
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
            if (t1 > t0) {
                float midT = 0.5 * (t0 + t1);
                float3 midPt = origin + dir * midT;
                float radial = saturate(1.0 - dot(midPt - sv.xyz, midPt - sv.xyz) / (sv.w * sv.w));
                optical += (t1 - t0) * ext * (0.4 + 0.6 * radial);
                nearestMidT = min(nearestMidT, midT);
            }
        }
    }
    if (optical > 1e-4) {
        float T = exp(-optical);
        float3 inScatter = SampleAirAmbientL1SH(origin + dir * nearestMidT, -dir) * (0.55 * kInvPi);
        radiance = radiance * T + inScatter * (1.0 - T);
    }
}

// ----------------------------------------------------------------------------
// Hit Evaluation & Shadows (Matches RtSharcCache.hlsl)
// ----------------------------------------------------------------------------
float DefaultClassPorosity(uint matClass) {
    if (matClass == RT_MAT_CLASS_CONCRETE || matClass == RT_MAT_CLASS_STONE_COBBLE) return 0.72;
    if (matClass == RT_MAT_CLASS_ASPHALT || matClass == RT_MAT_CLASS_DIRT_SAND) return 0.80;
    if (matClass == RT_MAT_CLASS_WOOD || matClass == RT_MAT_CLASS_CLOTH_FABRIC) return 0.65;
    if (matClass == RT_MAT_CLASS_GRASS_MUD) return 0.55;
    if (matClass == RT_MAT_CLASS_METAL || matClass == RT_MAT_CLASS_WEAPON_METAL || matClass == RT_MAT_CLASS_GLASS) return 0.0;
    return 0.35;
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
        i0 = baseV + 0u; i1 = baseV + 1u; i2 = baseV + 2u;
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

float4 SampleCandidateAlbedoAlpha(uint instId, uint primIdx, float2 bary, out RayMaterial mat) {
    mat = (RayMaterial)0;
    if (instId >= g_frame.sceneCounts.x) {
        return float4(1.0, 1.0, 1.0, 0.0);
    }
    RayInstanceInfo inst = g_instances[instId];
    mat = g_materials[ResolveHitMaterialId(inst, primIdx)];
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

HitSurface EvaluateCommittedHit(uint instId, uint primIdx, float2 bary, float3x4 o2w, float3 rayOrigin, float3 rayDir, float rayT) {
    HitSurface s = (HitSurface)0;
    s.pos = rayOrigin + rayDir * rayT;
    s.faceNormal = -rayDir;
    s.shadeNormal = -rayDir;
    if (instId >= g_frame.sceneCounts.x) {
        return s;
    }
    RayInstanceInfo inst = g_instances[instId];
    s.instFlags = inst.flags;
    RayMaterial mat = g_materials[ResolveHitMaterialId(inst, primIdx)];
    s.matFlags = RtMatFlags(mat);

    RayVertex v0, v1, v2;
    if (!LoadTriangleVertices(inst, primIdx, v0, v1, v2)) {
        s.albedo = min(saturate(mat.albedoTint.rgb), float3(0.92, 0.92, 0.92));
        s.emissive = max(mat.emissiveHdr, 0.0);
        return s;
    }
    float w0 = 1.0 - bary.x - bary.y;
    float3 p0 = mul(o2w, float4(v0.pos, 1.0));
    float3 p1 = mul(o2w, float4(v1.pos, 1.0));
    float3 p2 = mul(o2w, float4(v2.pos, 1.0));
    float3 rawFace = cross(p1 - p0, p2 - p0);
    float fLen2 = dot(rawFace, rawFace);
    float3 fn = fLen2 > 1e-12 ? rawFace * rsqrt(fLen2) : -rayDir;

    float3 snObj = RtUnpackOctNormal(v0.octNormal) * w0 + RtUnpackOctNormal(v1.octNormal) * bary.x + RtUnpackOctNormal(v2.octNormal) * bary.y;
    float3 sn = mul((float3x3)o2w, snObj);
    float snLen2 = dot(sn, sn);
    sn = snLen2 > 1e-10 ? sn * rsqrt(snLen2) : fn;

    // Orient geometric face normal to match VPK outward vertex normal (handles both CW and CCW Source 2 meshes)
    if (snLen2 > 1e-10 && dot(fn, sn) < 0.0) {
        fn = -fn;
    }
    s.isBackface = (dot(fn, -rayDir) < 0.0);
    if (s.isBackface) fn = -fn;
    if (dot(sn, fn) < 0.0) sn = -sn;
    s.faceNormal = fn;
    s.shadeNormal = sn;

    float2 uv = v0.uv * w0 + v1.uv * bary.x + v2.uv * bary.y;
    uint addrU = RtMatAddrU(mat);
    uint addrV = RtMatAddrV(mat);
    float4 vertCol = RtUnpackRgba8(v0.colorBlend) * w0 + RtUnpackRgba8(v1.colorBlend) * bary.x + RtUnpackRgba8(v2.colorBlend) * bary.y;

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

    uint matClass = RtMatClass(mat);
    float porosity = DefaultClassPorosity(matClass) * smoothstep(0.12, 0.42, hitRough);
    if (mat.blendMetaIdx != RT_INVALID_INDEX) {
        BlendMaterialMeta bm = g_blendMetas[mat.blendMetaIdx];
        porosity = lerp(bm.layerPorosity.x, bm.layerPorosity.y, vertCol.a) * smoothstep(0.12, 0.42, hitRough);
    }
    float wetMult = 1.0, emissiveScale = 1.0, translucency = mat.translucency;
    uint ovIdx = RtUnpackHi16(mat.albedo2_overrideIdx);
    if (ovIdx == RT_INVALID_TEX16) ovIdx = matClass;
    if (ovIdx < RT_MAX_MATERIAL_OVERRIDES) {
        MaterialOverrideEntry ov = g_matOverrides[ovIdx];
        if (ov.albedoTintGain.w > 0.0) albedo *= ov.albedoTintGain.rgb * ov.albedoTintGain.w;
        if (ov.roughMetalPorosity.w >= 0.0) porosity = ov.roughMetalPorosity.w;
        wetMult = ov.coatAnisoWet.z > 0.0 ? ov.coatAnisoWet.z : 1.0;
        emissiveScale = ov.coatAnisoWet.w > 0.0 ? ov.coatAnisoWet.w : 1.0;
        if (ov.glassFoliage.z > 0.0) translucency = ov.glassFoliage.z;
    }

    float metallic = saturate(mat.metallicScale);
    float globalWet = saturate(g_gi.weather.wetnessPuddle.x * wetMult);
    float localWet = globalWet * saturate(fn.z * 0.7 + 0.3);
    if (metallic < 0.5 && porosity > 0.01 && localWet > 0.01) {
        albedo = pow(max(albedo, float3(1e-4, 1e-4, 1e-4)), 1.0 + 0.7 * porosity * saturate(g_gi.weather.porosityRain.x) * localWet);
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

float3 TraceShadowTransmittance(float3 origin, float3 dir, float tMin, float tMax) {
    RayDesc ray;
    ray.Origin = origin; ray.Direction = dir; ray.TMin = tMin; ray.TMax = tMax;
    float3 trans = float3(1.0, 1.0, 1.0);
    bool windRefit = (g_gi.giFlags.x & kGiFlagWindRefitActive) != 0u;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_tlas, RAY_FLAG_NONE, RT_TRACE_WORLD_SHADOW_NO_FX, ray);
    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            uint instId = q.CandidateInstanceID();
            if (instId >= g_frame.sceneCounts.x) continue;
            RayInstanceInfo inst = g_instances[instId];
            if ((inst.flags & RT_INST_FLAG_EMISSIVE_ONLY) != 0u) continue;
            RayMaterial mat;
            float4 tex = SampleCandidateAlbedoAlpha(instId, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), mat);
            uint mFlags = RtMatFlags(mat);
            if ((mFlags & RT_MAT_FLAG_GLASS_STAINED) != 0u) {
                trans *= lerp(float3(1.0, 1.0, 1.0), tex.rgb * mat.albedoTint.rgb, max(0.35, 1.0 - mat.translucency));
                if (max(trans.x, max(trans.y, trans.z)) < 0.02) q.CommitNonOpaqueTriangleHit();
                continue;
            }
            if ((mFlags & RT_MAT_FLAG_FOLIAGE_ANIM) != 0u && !windRefit && q.CandidateTriangleRayT() < 12.0) continue;
            if (tex.a >= (mat.albedoTint.w > 0.0 ? mat.albedoTint.w : 0.5)) q.CommitNonOpaqueTriangleHit();
        }
    }
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) return float3(0.0, 0.0, 0.0);
    return trans * EvaluateSmokeTransmittance(origin, dir, tMax);
}

bool TraceVisibilitySegment(float3 origin, float3 targetPos, uint mask) {
    float3 delta = targetPos - origin;
    float dist = length(delta);
    if (dist < 0.5) return true;
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = delta / dist;
    ray.TMin = 0.25;
    ray.TMax = dist * 0.99;
    bool windRefit = (g_gi.giFlags.x & kGiFlagWindRefitActive) != 0u;

    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(g_tlas, RAY_FLAG_NONE, mask, ray);
    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            uint instId = q.CandidateInstanceID();
            if (instId >= g_frame.sceneCounts.x) continue;
            RayInstanceInfo inst = g_instances[instId];
            if ((inst.flags & (RT_INST_FLAG_PARTICLE_SMOKE | RT_INST_FLAG_EMISSIVE_ONLY)) != 0u) continue;
            RayMaterial mat;
            float4 tex = SampleCandidateAlbedoAlpha(instId, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), mat);
            uint mFlags = RtMatFlags(mat);
            if ((mFlags & RT_MAT_FLAG_GLASS_STAINED) != 0u) continue;
            if ((mFlags & RT_MAT_FLAG_FOLIAGE_ANIM) != 0u && !windRefit && q.CandidateTriangleRayT() < 12.0) continue;
            if (tex.a >= (mat.albedoTint.w > 0.0 ? mat.albedoTint.w : 0.5)) q.CommitNonOpaqueTriangleHit();
        }
    }
    return q.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}

bool TraceBounceRay(float3 origin, float3 dir, float tMin, float tMax, uint mask, out HitSurface hitSurf, out float hitT, out float3 pathTint) {
    hitSurf = (HitSurface)0;
    hitT = tMax;
    pathTint = float3(1.0, 1.0, 1.0);
    bool windRefit = (g_gi.giFlags.x & kGiFlagWindRefitActive) != 0u;

    RayDesc ray;
    ray.Origin = origin; ray.Direction = dir; ray.TMin = tMin; ray.TMax = tMax;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_tlas, RAY_FLAG_NONE, mask, ray);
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
            float4 tex = SampleCandidateAlbedoAlpha(instId, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), mat);
            uint mFlags = RtMatFlags(mat);
            if ((mFlags & RT_MAT_FLAG_GLASS_STAINED) != 0u) {
                pathTint *= lerp(float3(1.0, 1.0, 1.0), tex.rgb * mat.albedoTint.rgb, max(0.35, 1.0 - mat.translucency));
                continue;
            }
            if ((mFlags & RT_MAT_FLAG_FOLIAGE_ANIM) != 0u && !windRefit && q.CandidateTriangleRayT() < 12.0) continue;
            if (tex.a >= (mat.albedoTint.w > 0.0 ? mat.albedoTint.w : 0.5)) q.CommitNonOpaqueTriangleHit();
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

// Authoritative unconditional camera -> P_vm wall-clip guard (#50/#51)
float3 ClampViewmodelOriginToRoom(float3 pVm) {
    float3 cam = g_frame.cameraPosAndTime.xyz;
    float3 delta = pVm - cam;
    float dist = length(delta);
    if (dist < 0.5) return pVm;
    float3 vVm = delta / dist;

    RayDesc ray;
    ray.Origin = cam;
    ray.Direction = vVm;
    ray.TMin = 0.25;
    ray.TMax = dist;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(g_tlas, RAY_FLAG_NONE, RT_TRACE_VM_WALL_GUARD, ray);
    while (q.Proceed()) {}
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        return cam + vVm * max(0.5, q.CommittedRayT() - 1.5);
    }
    return pVm;
}

// Target function p_hat(x_v, n_v -> sample) & ReSTIR Jacobian
float EvalTargetPdf(float3 vPos, float3 vNorm, RtGiReservoir r, out float3 sampleDir, out float sampleDist) {
    bool isSky = (r.mAndFlags & kResFlagSky) != 0u;
    float4 radDist = UnpackFp16ToFloat4(r.radAndDist16);
    if (isSky) {
        sampleDir = normalize(r.hitPos);
        sampleDist = 65504.0;
    } else {
        float3 delta = r.hitPos - vPos;
        float d2 = dot(delta, delta);
        if (d2 < 1e-4) {
            sampleDir = vNorm;
            sampleDist = 0.0;
            return 0.0;
        }
        sampleDist = sqrt(d2);
        sampleDir = delta / sampleDist;
    }
    float cosTheta = max(0.0, dot(vNorm, sampleDir));
    return Luminance(radDist.rgb) * cosTheta;
}

// Forward shift Jacobian (dst <- src): strictly rejects extreme geometric-factor distortion [0.35, 2.0].
float ComputeJacobianForward(float3 dstPos, float3 srcPos, RtGiReservoir r) {
    if ((r.mAndFlags & kResFlagSky) != 0u) return 1.0;
    float3 srcToHit = r.hitPos - srcPos;
    float3 dstToHit = r.hitPos - dstPos;
    float srcD2 = dot(srcToHit, srcToHit);
    float dstD2 = dot(dstToHit, dstToHit);
    if (srcD2 < 1e-4 || dstD2 < 1e-4) return 0.0;
    float3 hitN = RtUnpackOctNormal(r.hitNormalOct);
    float cosSrc = abs(dot(hitN, -srcToHit * rsqrt(srcD2)));
    float cosDst = abs(dot(hitN, -dstToHit * rsqrt(dstD2)));
    if (cosSrc < 0.05 || cosDst < 0.05) return 0.0;
    float j = (cosDst / cosSrc) * (srcD2 / dstD2);
    if (j < 0.35 || j > 2.0) return 0.0;
    return j;
}

// Reverse-shift MIS denominator Jacobian: strictly bounded in [0.35, 2.5] (NEVER 0.0!) so balance-heuristic
// MIS weight mWeightCur/mWeightC cannot explode by (1 + mPrev)x on nearby/grazing hits!
float ComputeJacobianMis(float3 dstPos, float3 srcPos, RtGiReservoir r) {
    if ((r.mAndFlags & kResFlagSky) != 0u) return 1.0;
    float3 srcToHit = r.hitPos - srcPos;
    float3 dstToHit = r.hitPos - dstPos;
    float srcD2 = dot(srcToHit, srcToHit);
    float dstD2 = dot(dstToHit, dstToHit);
    if (srcD2 < 1e-4 || dstD2 < 1e-4) return 0.35;
    float3 hitN = RtUnpackOctNormal(r.hitNormalOct);
    float cosSrc = abs(dot(hitN, -srcToHit * rsqrt(srcD2)));
    float cosDst = abs(dot(hitN, -dstToHit * rsqrt(dstD2)));
    if (cosSrc < 0.05 || cosDst < 0.05) return 0.35;
    return clamp((cosDst / cosSrc) * (srcD2 / dstD2), 0.35, 2.5);
}

// Lamps and other local lights on a surface: RIS over up to 8 random lights, one shadow ray.
float3 EvalLocalLightNee(HitSurface surf, float knee, float cap, inout uint seed) {
    uint lightCount = g_frame.modeAndFlags.w;
    if (lightCount == 0u) return float3(0.0, 0.0, 0.0);

    float3 origin = surf.pos + surf.faceNormal * 0.35;
    uint candidates = min(lightCount, 8u);
    float wSum = 0.0;
    float3 chosenContrib = float3(0.0, 0.0, 0.0);
    float3 chosenToL = float3(0.0, 0.0, 1.0);
    float chosenDist = 0.0;
    float chosenClearance = 16.0;
    bool chosenShadow = false;
    float chosenTarget = 0.0;

    [loop]
    for (uint c = 0u; c < candidates; ++c) {
        uint idx = PcgHash(seed + c * 7919u) % lightCount;
        UnifiedLight lt = g_lights[idx];
        uint typeFlags = asuint(lt.posAndType.w);
        uint lType = typeFlags & 0xFFu;
        bool castSh = (typeFlags & RT_LIGHT_FLAG_CASTS_SHADOW) != 0u;
        bool isIndirectPortal = (typeFlags & RT_LIGHT_FLAG_INDIRECT_ONLY) != 0u;
        float3 samplePos = lt.posAndType.xyz;
        float3 rectFwd = float3(0.0, 0.0, -1.0);
        if (lType == RT_LIGHT_TYPE_RECT_AREA || lType == RT_LIGHT_TYPE_EMISSIVE_CARD) {
            float halfW = max(lt.dirAndConeOrW.w, 0.5);
            float halfH = max(lt.rightAndInnerOrH.w, 0.5);
            float fLen2 = dot(lt.dirAndConeOrW.xyz, lt.dirAndConeOrW.xyz);
            rectFwd = fLen2 > 1e-6 ? (lt.dirAndConeOrW.xyz * rsqrt(fLen2)) : float3(0.0, 0.0, -1.0);
            float3 right = lt.rightAndInnerOrH.xyz;
            float rLen2 = dot(right, right);
            if (rLen2 > 1e-6) {
                right *= rsqrt(rLen2);
                float3 up = cross(rectFwd, right);
                float uLen2 = dot(up, up);
                if (uLen2 > 1e-6) {
                    up *= rsqrt(uLen2);
                    right = cross(up, rectFwd);
                    samplePos += right * ((Rand01(seed) * 2.0 - 1.0) * halfW)
                               + up    * ((Rand01(seed) * 2.0 - 1.0) * halfH);
                }
            }
        }
        float3 delta = samplePos - surf.pos;
        float d2 = dot(delta, delta);
        float maxR = max(lt.colorAndRange.w, 1.0);
        if (d2 >= maxR * maxR || d2 <= 1e-6) continue;
        float d = sqrt(d2);
        float3 toL = delta / d;
        float ndl = dot(surf.shadeNormal, toL);
        if (ndl <= 0.0) continue;

        float win = RtLightWindow(typeFlags, d, maxR) * RtLightBounceScale(typeFlags);
        float atten = 0.0;
        float clearance = isIndirectPortal ? 14.0 : 16.0;
        if (lType == RT_LIGHT_TYPE_RECT_AREA || lType == RT_LIGHT_TYPE_EMISSIVE_CARD) {
            clearance = isIndirectPortal ? 14.0 : 10.0;
            float facing = dot(-toL, rectFwd);
            if ((typeFlags & RT_LIGHT_FLAG_TWO_SIDED) != 0u) facing = abs(facing);
            float area = 4.0 * max(lt.dirAndConeOrW.w, 0.5) * max(lt.rightAndInnerOrH.w, 0.5);
            atten = min(area * saturate(facing) / max(d2, 16.0), kTwoPi) * win;
        } else {
            float rad = (lType == RT_LIGHT_TYPE_SPOT) ? 8.0 : clamp(lt.dirAndConeOrW.w, 1.0, 256.0);
            clearance = max(rad + 8.0, 16.0);
            float r2 = rad * rad;
            atten = (r2 / max(r2, d2)) * win;
            if (lType == RT_LIGHT_TYPE_SPOT) {
                atten *= smoothstep(lt.dirAndConeOrW.w, max(lt.dirAndConeOrW.w + 0.001, lt.rightAndInnerOrH.w), dot(-toL, normalize(lt.dirAndConeOrW.xyz)));
            }
        }
        if (atten <= 1e-6) continue;
        float3 contrib = lt.colorAndRange.rgb * (atten * ndl);
        float target = Luminance(contrib);
        float w = target * float(lightCount);
        wSum += w;
        if (w > 0.0 && Rand01(seed) * wSum <= w) {
            chosenContrib = contrib;
            chosenToL = toL;
            chosenDist = d;
            chosenClearance = clearance;
            chosenShadow = castSh;
            chosenTarget = target;
        }
    }
    if (chosenTarget <= 1e-6 || wSum <= 0.0) return float3(0.0, 0.0, 0.0);
    float weight = wSum / (float(candidates) * chosenTarget);
    float3 vis = (chosenShadow && chosenDist > chosenClearance + 0.25)
        ? TraceShadowTransmittance(origin, chosenToL, 0.25, chosenDist - chosenClearance)
        : float3(1.0, 1.0, 1.0);
    return SoftClampRadiance(chosenContrib * (weight * kInvPi) * vis, knee, cap);
}

// ============================================================================
// Kernel 1: RtgiInitialTraceCS (Multi-Ray Stratified Bounce + SHaRC Hit Eval)
// ============================================================================
[numthreads(8, 8, 1)]
void RtgiInitialTraceCS(uint3 id : SV_DispatchThreadID) {
    uint2 giDims = g_gi.giDims.xy;
    if (id.x >= giDims.x || id.y >= giDims.y) return;

    uint outIdx = id.y * giDims.x + id.x;
    uint2 fullPx = GiToFullPixel(id.xy, g_frame.renderDims.z);
    uint2 fullDims = g_frame.renderDims.xy;

    float depth = g_gbufDepth.Load(int3(fullPx, 0));
    uint matMeta = g_gbufMatMetaNg.Load(int3(fullPx, 0));
    bool isVm = (matMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;

    float3 p0;
    if (!ReconstructSurfacePos(fullPx, fullDims, depth, isVm, false, p0)) {
        g_reservoirsOutUav[outIdx] = EmptyReservoir();
        return;
    }

    float4 normRough = g_gbufNormalRough.Load(int3(fullPx, 0));
    float3 nS = UnpackGbufNormal(normRough);
    float3 nG = UnpackGbufGeomNormal(matMeta, nS);

    float3 pTrace = isVm ? ClampViewmodelOriginToRoom(p0) : p0;
    float3 toCam = g_frame.cameraPosAndTime.xyz - pTrace;
    float viewDist = length(toCam);
    toCam = viewDist > 1e-5 ? toCam / viewDist : float3(0.0, 0.0, 1.0);
    float3 origin = OffsetRayOrigin(pTrace, nG, toCam, viewDist);

    uint seed = PcgHash(id.x + id.y * 8192u + g_frame.renderDims.z * 747796405u + 1337u);
    uint spp = GetInteractiveSpp();
    // Decorrelate adjacent receivers while spreading short runs of samples
    // over the hemisphere. Keep the random stream for light selection separate.
    float2 phase = RtDiskSample02(fullPx, 0x4749u, g_frame.renderDims.z);

    uint matClass = matMeta & RT_GBUF_CLASS_MASK;
    bool isDynSurface = ((matMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u);
    bool isCharCloth = isDynSurface || (matClass == RT_MAT_CLASS_SKIN) || (matClass == RT_MAT_CLASS_CLOTH_FABRIC);
    uint traceMask = isVm
        ? RT_TRACE_RTGI_VM_BOUNCE
        : (isDynSurface ? (RT_TRACE_RTGI_BOUNCE & ~RT_MASK_DYNAMIC_ACTORS) : RT_TRACE_RTGI_BOUNCE);
    if (RtIsOwnBodyPixel(matMeta, p0, g_frame.cameraPosAndTime.xyz)) {
        traceMask &= ~RT_MASK_FP_BODY;
    }

    float3 radSum = float3(0.0, 0.0, 0.0);
    float  distWeightedSum = 0.0;
    float  distWeightTotal = 0.0;
    float  repWeightSum = 0.0;

    float3 repHitPos = nS;
    uint   repHitNormOct = RtPackOctNormal(-nS);
    uint   repFlags = kResFlagValid | (isVm ? kResFlagViewmodel : 0u);
    float  repCos = 1.0;
    float  repDist = 65504.0;

    // Trace K = 1..4 stratified cosine-hemisphere rays:
    //   - Zenith strata [s/K, (s+1)/K) + Cranley-Patterson 360/K azimuthal separation ensure every
    //     pixel simultaneously probes overhead ceiling/sky AND opposite horizontal walls/windows/lamps.
    //   - ALL K rays contribute their exact RGB average to radSum/K (cutting 1-frame variance & color
    //     noise by Kx while naturally filling dark interiors with zero discarded rays).
    //   - Streaming RIS selects the dominant non-grazing representative geometry for ReSTIR Jacobians
    //     & spatial visibility validation.
    [loop]
    for (uint s = 0u; s < spp; ++s) {
        float u1 = (float(s) + phase.x) / float(spp);
        float u2 = frac(phase.y + float(s) / float(spp));
        float3 dir = SampleCosineHemisphere(nS, u1, u2);
        if (dot(dir, nG) <= 0.02) {
            dir = normalize(dir - 2.0 * dot(dir, nG) * nG);
        }
        if (dot(dir, nS) < 0.08) {
            dir = normalize(nS + nG * 0.5);
        }

        HitSurface hs;
        float hitT;
        float3 tint;
        uint rayFlags = kResFlagValid | (isVm ? kResFlagViewmodel : 0u);
        float3 L_s = float3(0.0, 0.0, 0.0);
        float effDist = 65504.0;
        float3 hitPos = dir;
        uint hitNormOct = RtPackOctNormal(-dir);

        bool hit = TraceBounceRay(origin, dir, 0.20, 16384.0, traceMask, hs, hitT, tint);
        // Escape coarse procedural humanoid proxy capsule self-intersections without losing floor/wall actor contact AO.
        if (hit && !isVm && (hs.instFlags & RT_INST_FLAG_DYNAMIC_ACTOR) != 0u &&
            (hs.isBackface || (isCharCloth && hitT < 18.0))) {
            hit = TraceBounceRay(origin, dir, 0.20, 16384.0, traceMask & ~RT_MASK_DYNAMIC_ACTORS, hs, hitT, tint);
        }

        if (!hit) {
            L_s = SampleEnvMapLighting(dir) * tint;
            ApplySmokeAlongRay(origin, dir, 4096.0, L_s);
            hitPos = dir;
            hitNormOct = RtPackOctNormal(-dir);
            rayFlags |= kResFlagSky;
            effDist = 65504.0;
        } else {
            effDist = hitT;
            bool isDyn = (hs.instFlags & RT_INST_FLAG_DYNAMIC_ACTOR) != 0u;
            if (isDyn) rayFlags |= kResFlagDynamic;

            bool oneSidedBack = !isDyn && hs.isBackface &&
                (hs.matFlags & (RT_MAT_FLAG_DOUBLE_SIDED | RT_MAT_FLAG_TRANSMISSIVE | RT_MAT_FLAG_ALPHA_TEST)) == 0u;
            if (oneSidedBack) {
                L_s = float3(0.0, 0.0, 0.0);
                hitPos = hs.pos;
                hitNormOct = RtPackOctNormal(hs.faceNormal);
            } else {
                float4 radSky;
                bool found = QuerySharc(hs.pos, hs.faceNormal, radSky);
                float3 hitIrr = found ? radSky.rgb : float3(0.0, 0.0, 0.0);

                // Backlit foliage / cloth hit transmission
                if ((hs.matFlags & RT_MAT_FLAG_TRANSMISSIVE) != 0u && hs.translucency > 0.01) {
                    float4 backRadSky;
                    if (QuerySharc(hs.pos, -hs.faceNormal, backRadSky)) {
                        hitIrr += backRadSky.rgb * hs.translucency;
                    }
                }

                // A room nobody has looked into yet has no cache: light it from its lamps now, so it
                // does not fade in as the camera gets there.
                if (!found) {
                    hitIrr += EvalLocalLightNee(hs, 3.0, 6.0, seed);
                }

                // Dynamic actor hits (and rare uncached static hits) evaluate shadow-tested inline direct sun
                if (isDyn || !found) {
                    float3 sunDir = normalize(g_hdri.sunDirAndRadius.xyz);
                    float ndl = max(0.0, dot(hs.shadeNormal, sunDir));
                    if (ndl > 0.0 && Luminance(g_hdri.sunColorAndSolidAngle.rgb) > 1e-5) {
                        float3 vis = TraceShadowTransmittance(hs.pos + hs.faceNormal * 0.35, sunDir, 0.25, 16384.0);
                        hitIrr += g_hdri.sunColorAndSolidAngle.rgb * (ndl * kInvPi) * vis;
                    }
                }

                L_s = (hs.emissive + hs.albedo * hitIrr * g_gi.giTuning.x) * tint;
                ApplySmokeAlongRay(origin, dir, hitT, L_s);
                hitPos = hs.pos;
                hitNormOct = RtPackOctNormal(hs.faceNormal);
            }
        }

        // Hue-preserving soft firefly knee per bounce ray (exact identity <= 3.5, kills 1-ray spikes)
        L_s = SoftClampRadiance(L_s, 3.5, 6.5);
        radSum += L_s;

        float cosTheta = max(0.0, dot(nS, dir));
        float lumS = Luminance(L_s);
        float distW = max(lumS, 0.01);
        distWeightedSum += min(effDist, 65504.0) * distW;
        distWeightTotal += distW;

        // Prefer non-grazing light-bearing hits as the stored reservoir geometry
        float repW = max(lumS * cosTheta, 1e-6);
        repWeightSum += repW;
        if (s == 0u || Rand01(seed) * repWeightSum < repW) {
            repHitPos = hitPos;
            repHitNormOct = hitNormOct;
            repFlags = rayFlags;
            repCos = cosTheta;
            repDist = effDist;
        }
    }

    float3 L_avg = radSum / float(spp);
    float finalDist = distWeightTotal > 1e-6 ? (distWeightedSum / distWeightTotal) : repDist;

    RtGiReservoir res = EmptyReservoir();
    res.hitPos = repHitPos;
    res.hitNormalOct = repHitNormOct;
    res.radAndDist16 = PackFloat4ToFp16(float4(L_avg, clamp(finalDist, 0.0, 65504.0)));
    float lumAvg = Luminance(L_avg);
    // Exact K-ray stratified unbiased estimator: L_avg * cos(rep) * (pi / cos(rep)) / pi == L_avg (white furnace = 1.0)
    res.W = (lumAvg > 1e-6 && repCos >= 0.08) ? min(kPi / repCos, 16.0) : 0.0;
    res.mAndFlags = (spp & 0xFFFFu) | repFlags;
    g_reservoirsOutUav[outIdx] = res;
}

// ============================================================================
// Kernel 2: RtgiTemporalReuseCS (Strict 1-to-1 Stationary + Bounded Balance MIS)
// ============================================================================
[numthreads(8, 8, 1)]
void RtgiTemporalReuseCS(uint3 id : SV_DispatchThreadID) {
    uint2 giDims = g_gi.giDims.xy;
    if (id.x >= giDims.x || id.y >= giDims.y) return;

    uint idx = id.y * giDims.x + id.x;
    RtGiReservoir cur = g_reservoirsOutUav[idx];
    if ((cur.mAndFlags & kResFlagValid) == 0u) return;

    uint dirty = g_frame.modeAndFlags.z;
    if ((dirty & RT_DIRTY_CAMERA_CUT) != 0u || (g_gi.giFlags.x & kGiFlagResetTemporal) != 0u || g_frame.renderDims.z == 0u) return;

    uint2 fullDims = g_frame.renderDims.xy;
    uint frameIdx = g_frame.renderDims.z;
    uint2 fullPx = GiToFullPixel(id.xy, frameIdx);
    uint matMeta = g_gbufMatMetaNg.Load(int3(fullPx, 0));
    if ((matMeta & RT_GBUF_FLAG_DISOCCLUDED) != 0u) return;

    bool isVm = (matMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;
    bool isDynSurface = (matMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u;
    float depth = g_gbufDepth.Load(int3(fullPx, 0));
    float3 pCur;
    if (!ReconstructSurfacePos(fullPx, fullDims, depth, isVm, false, pCur)) return;
    float3 nCur = UnpackGbufNormal(g_gbufNormalRough.Load(int3(fullPx, 0)));
    float3 nGCur = UnpackGbufGeomNormal(matMeta, nCur);

    float2 curUv = (float2(fullPx) + 0.5) / float2(fullDims);
    float2 mv = g_gbufMotionVec.Load(int3(fullPx, 0)).xy;
    float2 prevUv = curUv + mv;
    if (any(prevUv < 0.0) || any(prevUv >= 1.0)) return;

    bool halfRes = (g_gi.giFlags.x & kGiFlagHalfRes) != 0u;
    uint prevFrameIdx = frameIdx - 1u;
    float distTol = max(2.0, length(pCur - g_frame.cameraPosAndTime.xyz) * 0.015);
    float ngMin = isDynSurface ? 0.72 : 0.82;
    float nsMin = isDynSurface ? 0.45 : 0.65;
    // The weapon travels with the camera, so its surfaces are compared from the eye. In world space a
    // running player moves further each frame than distTol, and the weapon would lose its history.
    float3 vmCarry = isVm ? (g_frame.cameraPosAndTime.xyz - g_frame.prevCameraPosAndDt.xyz) : float3(0.0, 0.0, 0.0);

    bool foundPrev = false;
    bool usedFallbackNeighbor = false;
    RtGiReservoir prev = EmptyReservoir();
    float3 pPrev = pCur;
    float3 nPrev = nCur;

    if (!halfRes) {
        uint2 prevGiPx = min(uint2(prevUv * float2(giDims)), giDims - 1u);
        uint prevMeta = g_prevGbufMatMeta.Load(int3(prevGiPx, 0));
        if (((prevMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u) == isVm &&
            ((prevMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u) == isDynSurface) {
            float prevDepth = g_prevGbufDepth.Load(int3(prevGiPx, 0));
            float3 pCand;
            if (ReconstructSurfacePos(prevGiPx, fullDims, prevDepth, isVm, true, pCand)) {
                float3 nCand = UnpackGbufNormal(g_prevGbufNormRough.Load(int3(prevGiPx, 0)));
                float3 nGCand = UnpackGbufGeomNormal(prevMeta, nCand);
                if (dot(nGCur, nGCand) >= ngMin && dot(nCur, nCand) >= nsMin &&
                    abs(dot(pCur - pCand - vmCarry, nGCur)) <= distTol) {
                    RtGiReservoir rCand = g_reservoirsInSrv[prevGiPx.y * giDims.x + prevGiPx.x];
                    if ((rCand.mAndFlags & kResFlagValid) != 0u &&
                        (((rCand.mAndFlags & kResFlagViewmodel) != 0u) == isVm)) {
                        prev = rCand; pPrev = pCand; nPrev = nCand; foundPrev = true;
                    }
                }
            }
        }
    } else {
        // 1. ALWAYS test canonical 1-to-1 half-res slot exactGi = floor(prevUv * fullDims * 0.5) FIRST!
        //    On a stationary camera (mv == 0), exactGi == id.xy across ALL 4 sub-pixel phases,
        //    preventing persistent-buffer cross-pixel reservoir cloning (polka-dot cluster root cause).
        float2 prevTargetFull = prevUv * float2(fullDims);
        int2 exactGi = clamp(int2(floor(prevTargetFull * 0.5)), int2(0, 0), int2(giDims) - 1);
        {
            uint2 cFull = GiToFullPixel(uint2(exactGi), prevFrameIdx);
            uint prevMeta = g_prevGbufMatMeta.Load(int3(cFull, 0));
            if (((prevMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u) == isVm &&
                ((prevMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u) == isDynSurface) {
                float prevDepth = g_prevGbufDepth.Load(int3(cFull, 0));
                float3 pCand;
                if (ReconstructSurfacePos(cFull, fullDims, prevDepth, isVm, true, pCand)) {
                    float3 nCand = UnpackGbufNormal(g_prevGbufNormRough.Load(int3(cFull, 0)));
                    float3 nGCand = UnpackGbufGeomNormal(prevMeta, nCand);
                    if (dot(nGCur, nGCand) >= ngMin && dot(nCur, nCand) >= nsMin &&
                        abs(dot(pCur - pCand - vmCarry, nGCur)) <= distTol) {
                        RtGiReservoir rCand = g_reservoirsInSrv[uint(exactGi.y) * giDims.x + uint(exactGi.x)];
                        if ((rCand.mAndFlags & kResFlagValid) != 0u &&
                            (((rCand.mAndFlags & kResFlagViewmodel) != 0u) == isVm)) {
                            prev = rCand; pPrev = pCand; nPrev = nCand; foundPrev = true;
                        }
                    }
                }
            }
        }

        // 2. Fall back to 2x2 neighborhood ONLY when exactGi fails geometry validation (silhouette/motion)
        //    and NOT feeding an AI denoiser (keeps AI denoiser input strictly uncorrelated!).
        if (!foundPrev && (g_gi.giFlags.x & kGiFlagAiDenoiserInput) == 0u) {
            float2 prevGiF = prevTargetFull * 0.5 - 0.5;
            int2 basePrevGi = int2(floor(prevGiF));
            float bestScore = 1e9;
            [loop]
            for (int dy = 0; dy <= 1; ++dy) {
                [loop]
                for (int dx = 0; dx <= 1; ++dx) {
                    int2 cGi = clamp(basePrevGi + int2(dx, dy), int2(0, 0), int2(giDims) - 1);
                    if (all(cGi == exactGi)) continue;
                    uint2 cFull = GiToFullPixel(uint2(cGi), prevFrameIdx);
                    uint prevMeta = g_prevGbufMatMeta.Load(int3(cFull, 0));
                    if (((prevMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u) != isVm) continue;
                    if (((prevMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u) != isDynSurface) continue;

                    float prevDepth = g_prevGbufDepth.Load(int3(cFull, 0));
                    float3 pCand;
                    if (!ReconstructSurfacePos(cFull, fullDims, prevDepth, isVm, true, pCand)) continue;

                    float3 nCand = UnpackGbufNormal(g_prevGbufNormRough.Load(int3(cFull, 0)));
                    float3 nGCand = UnpackGbufGeomNormal(prevMeta, nCand);
                    if (dot(nGCur, nGCand) < ngMin || dot(nCur, nCand) < nsMin) continue;

                    float planeD = abs(dot(pCur - pCand - vmCarry, nGCur));
                    if (planeD > distTol) continue;

                    RtGiReservoir rCand = g_reservoirsInSrv[uint(cGi.y) * giDims.x + uint(cGi.x)];
                    if ((rCand.mAndFlags & kResFlagValid) == 0u) continue;
                    if (((rCand.mAndFlags & kResFlagViewmodel) != 0u) != isVm) continue;

                    float2 dScreen = (float2(cFull) + 0.5) - prevTargetFull;
                    float score = dot(dScreen, dScreen) + planeD * 4.0;
                    if (score < bestScore) {
                        bestScore = score;
                        prev = rCand; pPrev = pCand; nPrev = nCand; foundPrev = true;
                        usedFallbackNeighbor = true;
                    }
                }
            }
        }
    }
    if (!foundPrev) return;

    uint lightingDirty = dirty & (RT_DIRTY_GI_ALBEDO | RT_DIRTY_SKY_TRANSFORM | RT_DIRTY_SKY_CONTENT | RT_DIRTY_SUN | RT_DIRTY_LIGHTS);
    if ((lightingDirty & (RT_DIRTY_SKY_TRANSFORM | RT_DIRTY_SKY_CONTENT)) != 0u && (prev.mAndFlags & kResFlagSky) != 0u) {
        float4 prevRadDist = UnpackFp16ToFloat4(prev.radAndDist16);
        float3 freshSky = SoftClampRadiance(SampleEnvMapLighting(normalize(prev.hitPos)), 3.5, 6.5);
        prev.radAndDist16 = PackFloat4ToFp16(float4(freshSky, prevRadDist.a));
    }

    float jCP = ComputeJacobianForward(pCur, pPrev, prev);
    // Reject geometrically incompatible temporal history WITHOUT inflating cur's M-count!
    if (jCP <= 0.0) return;

    uint spp = GetInteractiveSpp();
    bool aiDenoiserInput = (g_gi.giFlags.x & kGiFlagAiDenoiserInput) != 0u;
    uint steadyMaxM = aiDenoiserInput ? (4u * spp) : (10u * spp);
    uint maxM = lightingDirty != 0u ? (aiDenoiserInput ? spp : (2u * spp)) : (usedFallbackNeighbor ? (4u * spp) : steadyMaxM);
    uint mCur = max(1u, cur.mAndFlags & 0xFFFFu);
    uint mPrev = min(prev.mAndFlags & 0xFFFFu, maxM);

    float3 d1, d2;
    float dist1, dist2;
    float pHatCur        = EvalTargetPdf(pCur,  nCur,  cur,  d1, dist1);
    float pHatPrevAtCur  = EvalTargetPdf(pCur,  nCur,  prev, d2, dist2);
    float pHatCurAtPrev  = EvalTargetPdf(pPrev, nPrev, cur,  d1, dist1);
    float pHatPrevAtPrev = EvalTargetPdf(pPrev, nPrev, prev, d2, dist2);

    // Bounded reverse-shift MIS denominator prevents (1 + mPrev)x energy spikes on grazing/bump shifts
    // while remaining 1.0000 exact on flat white-furnace surfaces.
    float jPC = ComputeJacobianMis(pPrev, pCur, cur);
    float pHatCurAtPrevMis = max(pHatCurAtPrev, 0.5 * pHatCur);
    float denomCur = float(mCur) * pHatCur + float(mPrev) * pHatCurAtPrevMis * jPC;
    float mWeightCur = denomCur > 1e-6 ? (float(mCur) * pHatCur / denomCur) : 1.0;
    mWeightCur = min(mWeightCur, (float(mCur) * 2.0) / float(mCur + mPrev));

    float effPrevShift = (pHatPrevAtPrev > 1e-6) ? min(pHatPrevAtCur * jCP, pHatPrevAtPrev * 1.5) : 0.0;
    float denomPrev = float(mCur) * effPrevShift + float(mPrev) * pHatPrevAtPrev;
    float mWeightPrev = denomPrev > 1e-6 ? (float(mPrev) * pHatPrevAtPrev / denomPrev) : 0.0;

    float wCur  = mWeightCur  * pHatCur      * cur.W;
    float wPrev = mWeightPrev * effPrevShift * prev.W;
    float wSum  = wCur + wPrev;

    uint seed = PcgHash(id.x * 1973u + id.y * 9277u + g_frame.renderDims.z * 26699u);
    RtGiReservoir merged = cur;
    float selectedPHat = pHatCur;
    if (wPrev > 0.0 && Rand01(seed) * wSum < wPrev) {
        merged = prev;
        selectedPHat = pHatPrevAtCur;
    }

    uint mTotal = min(mCur + mPrev, maxM + spp);
    merged.W = (selectedPHat > 1e-6 && mTotal > 0u) ? min(wSum / selectedPHat, 16.0) : 0.0;
    merged.mAndFlags = (mTotal & 0xFFFFu) | (merged.mAndFlags & 0xFFFF0000u);
    g_reservoirsOutUav[idx] = merged;
}

// ============================================================================
// Kernel 3: RtgiSpatialReuseCS (Pairwise MIS + Full Surface & Sky Visibility)
// ============================================================================
[numthreads(8, 8, 1)]
void RtgiSpatialReuseCS(uint3 id : SV_DispatchThreadID) {
    uint2 giDims = g_gi.giDims.xy;
    if (id.x >= giDims.x || id.y >= giDims.y) return;

    uint idx = id.y * giDims.x + id.x;
    RtGiReservoir center = g_reservoirsInSrv[idx];
    if ((center.mAndFlags & kResFlagValid) == 0u) {
        g_reservoirsOutUav[idx] = EmptyReservoir();
        return;
    }

    uint2 fullDims = g_frame.renderDims.xy;
    uint2 fullPx = GiToFullPixel(id.xy, g_frame.renderDims.z);
    uint matMeta = g_gbufMatMetaNg.Load(int3(fullPx, 0));
    bool isVm = (matMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;
    bool isDynSurface = (matMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u;
    float depth = g_gbufDepth.Load(int3(fullPx, 0));
    float3 pC;
    if (!ReconstructSurfacePos(fullPx, fullDims, depth, isVm, false, pC)) {
        g_reservoirsOutUav[idx] = center;
        return;
    }
    float3 nC = UnpackGbufNormal(g_gbufNormalRough.Load(int3(fullPx, 0)));
    float3 nG = UnpackGbufGeomNormal(matMeta, nC);

    uint seed = PcgHash(id.x * 4099u + id.y * 131071u + g_frame.renderDims.z * 9187u + g_gi.giFlags.y * 31337u);
    float baseAngle = Rand01(seed) * kTwoPi;
    bool halfRes = (g_gi.giFlags.x & kGiFlagHalfRes) != 0u;
    float baseRadius = halfRes ? 12.0 : 16.0;
    float radius = g_gi.giFlags.y == 0u ? baseRadius : (baseRadius * 0.5);
    float spatialPlaneTol = max(1.5, length(pC - g_frame.cameraPosAndTime.xyz) * 0.012);
    float ngMin = isDynSurface ? 0.65 : 0.85;
    float nsMin = isDynSurface ? 0.45 : 0.70;

    uint spp = GetInteractiveSpp();
    uint maxMSpat = 12u * spp;
    uint mC = min(max(1u, center.mAndFlags & 0xFFFFu), maxMSpat);
    float3 dirC;
    float distC;
    float pHatCC = EvalTargetPdf(pC, nC, center, dirC, distC);

    // Pairwise MIS accumulator (exact sum-to-1 white-furnace invariant even on rejected neighbors)
    float canonicalMis = 0.0;
    float wSum = 0.0;
    uint validNeighbors = 0u;
    RtGiReservoir chosen = center;
    float chosenPHat = pHatCC;
    bool chosenFromNeighbor = false;

    static const uint kNeighbors = 4u;
    [loop]
    for (uint n = 0u; n < kNeighbors; ++n) {
        float r = sqrt((float(n) + 0.5) / float(kNeighbors)) * radius;
        float ang = baseAngle + float(n) * 2.39996323;
        int2 qGi = int2(id.xy) + int2(round(float2(cos(ang), sin(ang)) * r));
        if (any(qGi < int2(0, 0)) || any(qGi >= int2(giDims))) { canonicalMis += 1.0; continue; }

        uint2 qFull = GiToFullPixel(uint2(qGi), g_frame.renderDims.z);
        uint qMeta = g_gbufMatMetaNg.Load(int3(qFull, 0));
        if (((qMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u) != isVm) { canonicalMis += 1.0; continue; }
        if (((qMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u) != isDynSurface) { canonicalMis += 1.0; continue; }

        float qDepth = g_gbufDepth.Load(int3(qFull, 0));
        float3 pQ;
        if (!ReconstructSurfacePos(qFull, fullDims, qDepth, isVm, false, pQ)) { canonicalMis += 1.0; continue; }
        float3 nQ = UnpackGbufNormal(g_gbufNormalRough.Load(int3(qFull, 0)));
        float3 nGQ = UnpackGbufGeomNormal(qMeta, nQ);

        if (dot(nG, nGQ) < ngMin || dot(nC, nQ) < nsMin) { canonicalMis += 1.0; continue; }
        float planeDist = abs(dot(pQ - pC, nG));
        if (planeDist > spatialPlaneTol) { canonicalMis += 1.0; continue; }

        RtGiReservoir nRes = g_reservoirsInSrv[uint(qGi.y) * giDims.x + uint(qGi.x)];
        if ((nRes.mAndFlags & kResFlagValid) == 0u) { canonicalMis += 1.0; continue; }
        uint mQ = min(max(1u, nRes.mAndFlags & 0xFFFFu), maxMSpat);

        float3 d1, d2;
        float dist1, dist2;
        float pHatCQ = EvalTargetPdf(pC, nC, nRes, d1, dist1);
        float pHatQQ = EvalTargetPdf(pQ, nQ, nRes, d2, dist2);
        float pHatQC = EvalTargetPdf(pQ, nQ, center, d2, dist2);

        float jCQ = ComputeJacobianForward(pC, pQ, nRes);
        float jQC = ComputeJacobianMis(pQ, pC, center);

        // Pairwise MIS weights (Bitterli 2022) with bounded grazing amplification
        float effShiftQ = (pHatQQ > 1e-6) ? min(pHatCQ * jCQ, pHatQQ * 1.6) : 0.0;
        float denomQ = float(mC) * effShiftQ + float(mQ) * pHatQQ;
        float mWeightQ = denomQ > 1e-6 ? (float(mQ) * pHatQQ / denomQ) : 0.0;

        float pHatQCMis = max(pHatQC, 0.35 * pHatCC);
        float denomC = float(mC) * pHatCC + float(mQ) * pHatQCMis * jQC;
        float mWeightC = denomC > 1e-6 ? (float(mC) * pHatCC / denomC) : 1.0;

        canonicalMis += mWeightC;
        ++validNeighbors;

        float wQ = (mWeightQ / float(kNeighbors)) * effShiftQ * nRes.W;
        wSum += wQ;
        if (wQ > 0.0 && Rand01(seed) * wSum < wQ) {
            chosen = nRes;
            chosenPHat = pHatCQ;
            chosenFromNeighbor = true;
        }
    }

    float centerWeight = (canonicalMis / float(kNeighbors)) * pHatCC * center.W;
    wSum += centerWeight;
    if (centerWeight > 0.0 && Rand01(seed) * wSum < centerWeight) {
        chosen = center;
        chosenPHat = pHatCC;
        chosenFromNeighbor = false;
    }

    chosen.W = (chosenPHat > 1e-6) ? min(wSum / chosenPHat, 16.0) : 0.0;

    // Final visibility validation RayQuery validates BOTH surface bounce AND sky samples against thin walls/pillars
    if (chosenFromNeighbor && chosen.W > 0.0 && (g_gi.giFlags.x & kGiFlagSpatialVisRay) != 0u) {
        float3 pTrace = isVm ? ClampViewmodelOriginToRoom(pC) : pC;
        float3 camDelta = g_frame.cameraPosAndTime.xyz - pTrace;
        float camDist = length(camDelta);
        float3 toCam = camDist > 1e-5 ? camDelta / camDist : float3(0.0, 0.0, 1.0);
        float3 visOrigin = OffsetRayOrigin(pTrace, nG, toCam, camDist);
        uint matClass = matMeta & RT_GBUF_CLASS_MASK;
        bool skipDynSelf = isDynSurface || (matClass == RT_MAT_CLASS_SKIN) || (matClass == RT_MAT_CLASS_CLOTH_FABRIC);
        uint traceMask = isVm
            ? RT_TRACE_RTGI_VM_BOUNCE
            : (skipDynSelf ? (RT_TRACE_RTGI_BOUNCE & ~RT_MASK_DYNAMIC_ACTORS) : RT_TRACE_RTGI_BOUNCE);
        if (RtIsOwnBodyPixel(matMeta, pC, g_frame.cameraPosAndTime.xyz)) {
            traceMask &= ~RT_MASK_FP_BODY;
        }
        float3 visTarget= ((chosen.mAndFlags & kResFlagSky) != 0u)
            ? (visOrigin + normalize(chosen.hitPos) * 4096.0)
            : chosen.hitPos;
        if (!TraceVisibilitySegment(visOrigin, visTarget, traceMask)) {
            chosen.W = 0.0;
        }
    }

    chosen.mAndFlags = (min(mC + validNeighbors, maxMSpat + 4u) & 0xFFFFu) | (chosen.mAndFlags & 0xFFFF0000u);
    g_reservoirsOutUav[idx] = chosen;
}

// ============================================================================
// Kernel 4: RtgiResolveUpsampleCS (3x3 Symmetric Bilateral + Winsorized Guard)
// ============================================================================
[numthreads(8, 8, 1)]
void RtgiResolveUpsampleCS(uint3 id : SV_DispatchThreadID) {
    uint2 fullDims = g_frame.renderDims.xy;
    if (id.x >= fullDims.x || id.y >= fullDims.y) return;

    float depth = g_gbufDepth.Load(int3(id.xy, 0));
    uint matMeta = g_gbufMatMetaNg.Load(int3(id.xy, 0));
    bool isVm = (matMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;
    bool isDynSurface = (matMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u;

    float3 p0;
    if (!ReconstructSurfacePos(id.xy, fullDims, depth, isVm, false, p0)) {
        g_rtgiOutUav[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float3 nS = UnpackGbufNormal(g_gbufNormalRough.Load(int3(id.xy, 0)));
    float3 nG = UnpackGbufGeomNormal(matMeta, nS);
    uint2 giDims = g_gi.giDims.xy;
    bool halfRes = (g_gi.giFlags.x & kGiFlagHalfRes) != 0u;
    bool aiDenoiserInput = (g_gi.giFlags.x & kGiFlagAiDenoiserInput) != 0u;
    float viewDist = length(p0 - g_frame.cameraPosAndTime.xyz);
    float planeEps = max(1.5, viewDist * 0.010);
    float ngReject = isDynSurface ? 0.60 : 0.78;

    float3 irrSum = float3(0.0, 0.0, 0.0);
    float distSum = 0.0;
    float weightSum = 0.0;

    if (!halfRes) {
        RtGiReservoir r = g_reservoirsInSrv[id.y * giDims.x + id.x];
        if ((r.mAndFlags & kResFlagValid) != 0u && (aiDenoiserInput || r.W > 0.0)) {
            // No resampling in the full-res AI path. Rebuilding the direction
            // from p0 instead of the offset ray origin changes the cosine at
            // close contacts and modulates the entire batch by a random hit.
            float cosTheta = 1.0;
            if (!aiDenoiserInput) {
                float3 sDir; float sDist;
                EvalTargetPdf(p0, nS, r, sDir, sDist);
                cosTheta = max(0.0, dot(nS, sDir));
            }
            float4 radDist = UnpackFp16ToFloat4(r.radAndDist16);
            float geom = RtGiResolveGain(aiDenoiserInput, cosTheta, r.W);
            float3 centerIrr = SoftClampRadiance(radDist.rgb * geom, 4.0, 7.0);

            // In SVGF mode, apply lightweight 4-neighbor cardinal Winsorized spike guard.
            // The AI denoisers get each pixel's own light: a neighbour guard removes real light at one
            // ray per pixel (see PackDlssRrInputsCS).
            float centerLum = Luminance(centerIrr);
            if (!aiDenoiserInput && centerLum > 0.50) {
                static const int2 kCross[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
                float maxNbLum = 0.0;
                uint validNb = 0u;
                [loop]
                for (uint k = 0u; k < 4u; ++k) {
                    int2 qPx = clamp(int2(id.xy) + kCross[k], int2(0, 0), int2(fullDims) - 1);
                    uint qMeta = g_gbufMatMetaNg.Load(int3(qPx, 0));
                    if (((qMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u) != isVm) continue;
                    if (((qMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u) != isDynSurface) continue;
                    float qDepth = g_gbufDepth.Load(int3(qPx, 0));
                    float3 pQ;
                    if (!ReconstructSurfacePos(uint2(qPx), fullDims, qDepth, isVm, false, pQ)) continue;
                    float3 nQ = UnpackGbufNormal(g_gbufNormalRough.Load(int3(qPx, 0)));
                    float3 nGQ = UnpackGbufGeomNormal(qMeta, nQ);
                    if (dot(nG, nGQ) < ngReject || abs(dot(pQ - p0, nG)) > planeEps * 3.0) continue;
                    RtGiReservoir nr = g_reservoirsInSrv[uint(qPx.y) * giDims.x + uint(qPx.x)];
                    float nbLum = 0.0;
                    if ((nr.mAndFlags & kResFlagValid) != 0u && nr.W > 0.0) {
                        float3 nd; float nsd;
                        EvalTargetPdf(pQ, nQ, nr, nd, nsd);
                        float4 nrd = UnpackFp16ToFloat4(nr.radAndDist16);
                        float ngm = min(max(0.0, dot(nQ, nd)) * nr.W * kInvPi, 1.5);
                        nbLum = Luminance(SoftClampRadiance(nrd.rgb * ngm, 4.0, 7.0));
                    }
                    maxNbLum = max(maxNbLum, nbLum);
                    ++validNb;
                }
                if (validNb >= 3u && centerLum > max(maxNbLum * 3.5, 0.50)) {
                    float clampedLum = max(maxNbLum * 2.2, 0.50);
                    centerIrr *= (clampedLum / centerLum);
                }
            }

            irrSum = centerIrr;
            distSum = radDist.a;
            weightSum = 1.0;
        }
    } else if (aiDenoiserInput) {
        // Half-res AI-denoiser fallback (<= 2x2 footprint, ZERO 3x3 / 6x6 blob spreading!):
        // Read exact owning half-res cell centerGi = id.xy >> 1u; only fall back to nearest co-planar
        // 2x2 sibling if centerGi crosses a silhouette edge.
        int2 centerGi = clamp(int2(id.xy >> 1u), int2(0, 0), int2(giDims) - 1);
        RtGiReservoir r = g_reservoirsInSrv[uint(centerGi.y) * giDims.x + uint(centerGi.x)];
        bool acceptedCenter = false;
        if ((r.mAndFlags & kResFlagValid) != 0u && (((r.mAndFlags & kResFlagViewmodel) != 0u) == isVm)) {
            uint2 qFull = GiToFullPixel(uint2(centerGi), g_frame.renderDims.z);
            uint qMeta = g_gbufMatMetaNg.Load(int3(qFull, 0));
            if (((qMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u) == isVm &&
                ((qMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u) == isDynSurface) {
                float qDepth = g_gbufDepth.Load(int3(qFull, 0));
                float3 pQ;
                if (ReconstructSurfacePos(qFull, fullDims, qDepth, isVm, false, pQ)) {
                    float3 nQ = UnpackGbufNormal(g_gbufNormalRough.Load(int3(qFull, 0)));
                    float3 nGQ = UnpackGbufGeomNormal(qMeta, nQ);
                    float planeDelta = max(abs(dot(pQ - p0, nG)), abs(dot(pQ - p0, nGQ)));
                    if (dot(nG, nGQ) >= ngReject && planeDelta <= planeEps) {
                        float3 sDir; float sDist;
                        EvalTargetPdf(p0, nS, r, sDir, sDist);
                        float4 radDist = UnpackFp16ToFloat4(r.radAndDist16);
                        float geom = min(max(0.0, dot(nS, sDir)) * r.W * kInvPi, 1.5);
                        irrSum = SoftClampRadiance(radDist.rgb * geom, 4.0, 7.0);
                        distSum = radDist.a;
                        weightSum = 1.0;
                        acceptedCenter = true;
                    }
                }
            }
        }
        if (!acceptedCenter) {
            float bestScore = 1e9;
            float2 giF = (float2(id.xy) + 0.5) * 0.5 - 0.5;
            int2 baseGi = int2(floor(giF));
            [loop]
            for (int dy = 0; dy <= 1; ++dy) {
                [loop]
                for (int dx = 0; dx <= 1; ++dx) {
                    int2 qGi = clamp(baseGi + int2(dx, dy), int2(0, 0), int2(giDims) - 1);
                    RtGiReservoir nr = g_reservoirsInSrv[uint(qGi.y) * giDims.x + uint(qGi.x)];
                    if ((nr.mAndFlags & kResFlagValid) == 0u || (((nr.mAndFlags & kResFlagViewmodel) != 0u) != isVm)) continue;
                    uint2 qFull = GiToFullPixel(uint2(qGi), g_frame.renderDims.z);
                    uint qMeta = g_gbufMatMetaNg.Load(int3(qFull, 0));
                    if (((qMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u) != isVm ||
                        ((qMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u) != isDynSurface) continue;
                    float qDepth = g_gbufDepth.Load(int3(qFull, 0));
                    float3 pQ;
                    if (!ReconstructSurfacePos(qFull, fullDims, qDepth, isVm, false, pQ)) continue;
                    float3 nQ = UnpackGbufNormal(g_gbufNormalRough.Load(int3(qFull, 0)));
                    float3 nGQ = UnpackGbufGeomNormal(qMeta, nQ);
                    float planeDelta = max(abs(dot(pQ - p0, nG)), abs(dot(pQ - p0, nGQ)));
                    if (dot(nG, nGQ) < ngReject || planeDelta > planeEps) continue;
                    float score = planeDelta / planeEps + (1.0 - saturate(dot(nG, nGQ))) * 4.0;
                    if (score < bestScore) {
                        bestScore = score;
                        float3 sDir; float sDist;
                        EvalTargetPdf(p0, nS, nr, sDir, sDist);
                        float4 radDist = UnpackFp16ToFloat4(nr.radAndDist16);
                        float geom = min(max(0.0, dot(nS, sDir)) * nr.W * kInvPi, 1.5);
                        irrSum = SoftClampRadiance(radDist.rgb * geom, 4.0, 7.0);
                        distSum = radDist.a;
                        weightSum = 1.0;
                    }
                }
            }
        }
    } else {
        // Symmetric centered 3x3 half-res bilateral upsample:
        //   - Eliminates 2x2 CT vest checkerboard stipple (all 4 full-res pixels in a 2x2 quad share
        //     a balanced Gaussian support across co-planar half-res reservoirs).
        //   - Smooths Frame-0 orbit disocclusions without crossing geometric silhouettes.
        //   - Winsorized single-outlier guard tames isolated 1-tap sky/lamp spikes BEFORE SVGF
        //     while leaving real edges and >= 2-tap lamp pools 100.0% untouched!
        int2 centerGi = int2(id.xy >> 1u);

        float3 fallbackIrr = float3(0.0, 0.0, 0.0);
        float  fallbackDist = 65504.0;
        float  bestFallbackScore = 1e9;

        float  maxTapLum = -1.0;
        float  secondMaxTapLum = -1.0;
        float3 maxTapIrr = float3(0.0, 0.0, 0.0);
        float  maxTapW = 0.0;
        uint   validTaps = 0u;

        [loop]
        for (int dy = -1; dy <= 1; ++dy) {
            [loop]
            for (int dx = -1; dx <= 1; ++dx) {
                int2 qGi = centerGi + int2(dx, dy);
                if (any(qGi < int2(0, 0)) || any(qGi >= int2(giDims))) continue;

                RtGiReservoir r = g_reservoirsInSrv[uint(qGi.y) * giDims.x + uint(qGi.x)];
                if ((r.mAndFlags & kResFlagValid) == 0u) continue;
                if (((r.mAndFlags & kResFlagViewmodel) != 0u) != isVm) continue;

                uint2 qFull = GiToFullPixel(uint2(qGi), g_frame.renderDims.z);
                uint qMeta = g_gbufMatMetaNg.Load(int3(qFull, 0));
                if (((qMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u) != isVm) continue;
                if (((qMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u) != isDynSurface) continue;

                float qDepth = g_gbufDepth.Load(int3(qFull, 0));
                float3 pQ;
                if (!ReconstructSurfacePos(qFull, fullDims, qDepth, isVm, false, pQ)) continue;
                float3 nQ = UnpackGbufNormal(g_gbufNormalRough.Load(int3(qFull, 0)));
                float3 nGQ = UnpackGbufGeomNormal(qMeta, nQ);

                float3 sDir; float sDist;
                EvalTargetPdf(p0, nS, r, sDir, sDist);
                float4 radDist = UnpackFp16ToFloat4(r.radAndDist16);
                float geom = min(max(0.0, dot(nS, sDir)) * r.W * kInvPi, 1.5);
                float3 irr = SoftClampRadiance(radDist.rgb * geom, 4.0, 7.0);

                float planeDelta = max(abs(dot(pQ - p0, nG)), abs(dot(pQ - p0, nGQ)));
                float ngDot = dot(nG, nGQ);
                // Reject incompatible surfaces before scoring the fallback too.
                // Otherwise a shelf with zero valid taps inherits the wall behind it.
                if (ngDot < ngReject || planeDelta > planeEps) continue;
                float fbScore = planeDelta / planeEps + (1.0 - saturate(ngDot)) * 4.0;
                if (fbScore < bestFallbackScore) {
                    bestFallbackScore = fbScore;
                    fallbackIrr = irr;
                    fallbackDist = radDist.a;
                }

                // Symmetric phase-exact Gaussian (sigma = 1.6 px) eliminates 2x2 traced/untraced stipple
                float2 dPx = float2(id.xy) - float2(qFull);
                float spatW = exp(-0.5 * dot(dPx, dPx) / 2.56);
                float normW = pow(saturate(dot(nS, nQ)), isDynSurface ? 1.5 : 2.5);
                float planeW = exp(-planeDelta / planeEps);
                float w = spatW * normW * planeW;
                if (w <= 1e-6) continue;

                irrSum += irr * w;
                distSum += radDist.a * w;
                weightSum += w;
                ++validTaps;

                float tapLum = Luminance(irr);
                if (tapLum > maxTapLum) {
                    secondMaxTapLum = maxTapLum;
                    maxTapLum = tapLum;
                    maxTapIrr = irr;
                    maxTapW = w;
                } else if (tapLum > secondMaxTapLum) {
                    secondMaxTapLum = tapLum;
                }
            }
        }

        // Winsorized single-outlier suppression: tames isolated 1-tap sky/lamp fireflies BEFORE SVGF
        // (including dark garage 0.03..0.40 spikes!) while preserving 100.0% energy on edges & multi-tap pools.
        if (validTaps >= 4u && secondMaxTapLum >= 0.0 && maxTapW > 0.0) {
            float thresh = max(secondMaxTapLum * 3.0, 0.03);
            if (maxTapLum > thresh) {
                float targetLum = max(secondMaxTapLum * 2.2, 0.03);
                float dropFrac = saturate(1.0 - targetLum / maxTapLum);
                irrSum = max(irrSum - maxTapIrr * (maxTapW * dropFrac), 0.0);
            }
        }

        if (weightSum <= 1e-6 && bestFallbackScore < 1e8) {
            irrSum = fallbackIrr;
            distSum = fallbackDist;
            weightSum = 1.0;
        }
    }

    float3 finalIrr = weightSum > 1e-6 ? (irrSum / weightSum) : float3(0.0, 0.0, 0.0);
    float finalHitDist = weightSum > 1e-6 ? (distSum / weightSum) : 65504.0;

    // Zero-ray backlit indirect foliage / cloth transmission RTGI_Irradiance(-N) (#21/#50)
    if ((matMeta & (RT_GBUF_FLAG_FOLIAGE | RT_GBUF_FLAG_CLOTH)) != 0u) {
        float4 backRadSky;
        if (QuerySharc(p0, -nS, backRadSky)) {
            uint matClass = matMeta & RT_GBUF_CLASS_MASK;
            float trans = matClass == RT_MAT_CLASS_FOLIAGE_LEAF ? 0.45 : 0.35;
            if (matClass < RT_MAX_MATERIAL_OVERRIDES && g_matOverrides[matClass].glassFoliage.z > 0.0) {
                trans = g_matOverrides[matClass].glassFoliage.z;
            }
            finalIrr += backRadSky.rgb * (0.35 * trans);
        }
    }

    // Hue-preserving soft firefly clamp in realtime mode (protects NRD/SVGF from single-ray spikes)
    finalIrr = SoftClampRadiance(finalIrr, 4.0, 7.0);

    g_rtgiOutUav[id.xy] = float4(max(finalIrr, 0.0), clamp(finalHitDist, 0.0, 65504.0));
}

// ============================================================================
// Kernel 5: RtgiOfflinePathTraceCS (TDR-Safe Multi-SPP Unbiased Path Tracer)
// ============================================================================
// Exact 2D HDRI CDF importance sampling matching RtHdriSky / RtSkyBackdrop.hlsl:110-173
float3 SampleHdri2dCdf(float u1, float u2, out float pdf) {
    uint w = 0u, h = 0u;
    g_envConditionalCdf.GetDimensions(w, h);
    if (w == 0u || h == 0u) {
        pdf = 0.0;
        return float3(0.0, 0.0, 1.0);
    }
    float xi1 = clamp(u1, 1e-6, 0.999999);
    float xi2 = clamp(u2, 1e-6, 0.999999);

    uint lo = 0u, hi = h - 1u;
    [loop]
    while (lo < hi) {
        uint mid = (lo + hi) >> 1u;
        if (g_envMarginalCdf[mid] < xi2) lo = mid + 1u; else hi = mid;
    }
    uint row = lo;
    float margPrev = row > 0u ? g_envMarginalCdf[row - 1u] : 0.0;
    float margP = max(g_envMarginalCdf[row] - margPrev, 1e-8);
    float dy = saturate((xi2 - margPrev) / margP);

    lo = 0u; hi = w - 1u;
    [loop]
    while (lo < hi) {
        uint mid = (lo + hi) >> 1u;
        if (g_envConditionalCdf.Load(int3(mid, row, 0)) < xi1) lo = mid + 1u; else hi = mid;
    }
    uint col = lo;
    float condPrev = col > 0u ? g_envConditionalCdf.Load(int3(col - 1u, row, 0)) : 0.0;
    float condP = max(g_envConditionalCdf.Load(int3(col, row, 0)) - condPrev, 1e-8);
    float dx = saturate((xi1 - condPrev) / condP);

    float u = (float(col) + dx) / float(w);
    float v = (float(row) + dy) / float(h);
    float theta = saturate(v) * kPi;
    float phi = (u - 0.5) * kTwoPi;
    float sinT = max(sin(theta), 1e-5);
    float3 localDir = float3(sinT * cos(phi), sinT * sin(phi), cos(theta));
    // Transpose rotation from HDRI local back to world
    float3 worldDir = normalize(mul(localDir, (float3x3)g_hdri.hdriWorldToLocal));
    pdf = (margP * condP * float(w * h)) / (kTwoPi * kPi * sinT);
    return worldDir;
}

float3 EvalOfflineDirectNee(HitSurface surf, inout uint seed) {
    float3 direct = float3(0.0, 0.0, 0.0);
    float3 origin = surf.pos + surf.faceNormal * 0.35;

    // 1. Sun disk NEE
    float3 sunDir = normalize(g_hdri.sunDirAndRadius.xyz);
    float3 sunColor = g_hdri.sunColorAndSolidAngle.rgb;
    if (Luminance(sunColor) > 1e-5) {
        float tanHalf = max(g_hdri.sunDirAndRadius.w, 0.0);
        float3 sd = sunDir;
        if (tanHalf > 1e-5) {
            float3 st, sb; BuildOrthonormalBasis(sunDir, st, sb);
            float r = sqrt(Rand01(seed)) * tanHalf;
            float phi = kTwoPi * Rand01(seed);
            sd = normalize(sunDir + (st * cos(phi) + sb * sin(phi)) * r);
        }
        float ndl = dot(surf.shadeNormal, sd);
        if (ndl > 0.0) {
            direct += sunColor * (ndl * kInvPi) * TraceShadowTransmittance(origin, sd, 0.25, 16384.0);
        } else if ((surf.matFlags & RT_MAT_FLAG_TRANSMISSIVE) != 0u && surf.translucency > 0.01) {
            float backNdl = saturate(-ndl * 0.7 + 0.3);
            direct += sunColor * (backNdl * surf.translucency * kInvPi) * TraceShadowTransmittance(surf.pos - surf.faceNormal * 0.35, sd, 0.25, 16384.0);
        }
    }

    // 2. HDRI 2D CDF NEE with power-heuristic MIS against cosine BSDF
    float skyPdf;
    float3 skyDir = SampleHdri2dCdf(Rand01(seed), Rand01(seed), skyPdf);
    float skyNdl = dot(surf.shadeNormal, skyDir);
    if (skyNdl > 0.0 && skyPdf > 1e-5) {
        float bsdfPdf = skyNdl * kInvPi;
        float misW = (skyPdf * skyPdf) / max(skyPdf * skyPdf + bsdfPdf * bsdfPdf, 1e-8);
        float3 vis = TraceShadowTransmittance(origin, skyDir, 0.25, 16384.0);
        direct += SampleEnvMapLighting(skyDir) * (skyNdl * kInvPi * misW / skyPdf) * vis;
    }

    // 3. Local lights
    direct += EvalLocalLightNee(surf, 20.0, 32.0, seed);

    return direct;
}

float EvaluateHdri2dCdfPdf(float3 worldDir) {
    uint w = 0u, h = 0u;
    g_envConditionalCdf.GetDimensions(w, h);
    if (w == 0u || h == 0u) return 0.0;
    float3 d = normalize(mul((float3x3)g_hdri.hdriWorldToLocal, worldDir));
    float u = frac(atan2(d.y, d.x) * (0.5 * kInvPi) + 0.5);
    float v = acos(clamp(d.z, -1.0, 1.0)) * kInvPi;
    uint col = min(uint(u * float(w)), w - 1u);
    uint row = min(uint(v * float(h)), h - 1u);
    float theta = (float(row) + 0.5) / float(h) * kPi;
    float sinT = max(sin(theta), 1e-5);
    float margPrev = row > 0u ? g_envMarginalCdf[row - 1u] : 0.0;
    float margP = max(g_envMarginalCdf[row] - margPrev, 1e-8);
    float condPrev = col > 0u ? g_envConditionalCdf.Load(int3(col - 1u, row, 0)) : 0.0;
    float condP = max(g_envConditionalCdf.Load(int3(col, row, 0)) - condPrev, 1e-8);
    return (margP * condP * float(w * h)) / (kTwoPi * kPi * sinT);
}

[numthreads(8, 8, 1)]
void RtgiOfflinePathTraceCS(uint3 id : SV_DispatchThreadID) {
    uint2 dims = g_frame.renderDims.xy;
    if (id.x >= dims.x || id.y >= dims.y) return;

    float depth = g_gbufDepth.Load(int3(id.xy, 0));
    uint matMeta = g_gbufMatMetaNg.Load(int3(id.xy, 0));
    bool isVm = (matMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;

    float3 p0;
    if (!ReconstructSurfacePos(id.xy, dims, depth, isVm, false, p0)) {
        if (g_gi.giFlags.z == 0u) g_rtgiOutUav[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float3 nS = UnpackGbufNormal(g_gbufNormalRough.Load(int3(id.xy, 0)));
    float3 nG = UnpackGbufGeomNormal(matMeta, nS);
    float3 pTrace = isVm ? ClampViewmodelOriginToRoom(p0) : p0;
    float3 camDelta = g_frame.cameraPosAndTime.xyz - pTrace;
    float camDist = length(camDelta);
    float3 toCam = camDist > 1e-5 ? camDelta / camDist : float3(0.0, 0.0, 1.0);
    float3 baseOrigin = OffsetRayOrigin(pTrace, nG, toCam, camDist);

    uint batchStart = g_gi.giFlags.z;
    uint batchCount = max(1u, g_gi.giFlags.w);
    uint maxBounces = clamp(uint(round(g_gi.giTuning.w)), 2u, 8u);
    bool useTermCache = (g_gi.giFlags.x & kGiFlagOfflineTermCache) != 0u;

    float4 accum = batchStart > 0u ? g_rtgiOutUav[id.xy] : float4(0.0, 0.0, 0.0, 0.0);
    float3 batchIrr = float3(0.0, 0.0, 0.0);
    float  batchDist = 0.0;

    [loop]
    for (uint s = 0u; s < batchCount; ++s) {
        uint sampleIdx = batchStart + s;
        uint seed = PcgHash(id.x * 1973u + id.y * 9277u + sampleIdx * 26699u + g_frame.renderDims.z * 747796405u);

        float3 origin = baseOrigin;
        float3 dir = SampleCosineHemisphere(nS, Rand01(seed), Rand01(seed));
        if (dot(dir, nG) <= 0.01) dir = normalize(dir - 2.0 * dot(dir, nG) * nG);
        float prevBsdfPdf = max(dot(nS, dir), 1e-4) * kInvPi;

        float3 throughput = float3(1.0, 1.0, 1.0);
        float3 pathIrr = float3(0.0, 0.0, 0.0);
        float  firstHitDist = 65504.0;
        uint matClass = matMeta & RT_GBUF_CLASS_MASK;
        bool isDynSurface = ((matMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u);
        bool isCharCloth = isDynSurface || (matClass == RT_MAT_CLASS_SKIN) || (matClass == RT_MAT_CLASS_CLOTH_FABRIC);
        uint mask = isVm
            ? RT_TRACE_RTGI_VM_BOUNCE
            : (isDynSurface ? (RT_TRACE_RTGI_BOUNCE & ~RT_MASK_DYNAMIC_ACTORS) : RT_TRACE_RTGI_BOUNCE);
        if (RtIsOwnBodyPixel(matMeta, p0, g_frame.cameraPosAndTime.xyz)) {
            mask &= ~RT_MASK_FP_BODY;
        }

        [loop]
        for (uint bounce = 0u; bounce < maxBounces; ++bounce) {
            HitSurface hs;
            float hitT;
            float3 tint;
            bool hit = TraceBounceRay(origin, dir, 0.20, 16384.0, mask, hs, hitT, tint);
            if (bounce == 0u && hit && !isVm && (hs.instFlags & RT_INST_FLAG_DYNAMIC_ACTOR) != 0u &&
                (hs.isBackface || (isCharCloth && hitT < 18.0))) {
                hit = TraceBounceRay(origin, dir, 0.20, 16384.0, RT_TRACE_RTGI_BOUNCE & ~RT_MASK_DYNAMIC_ACTORS, hs, hitT, tint);
            }
            if (!hit) {
                float3 sky = SampleEnvMapLighting(dir) * tint;
                ApplySmokeAlongRay(origin, dir, 4096.0, sky);
                float skyMis = 1.0;
                if (bounce > 0u) {
                    float skyPdf = EvaluateHdri2dCdfPdf(dir);
                    skyMis = (prevBsdfPdf * prevBsdfPdf) / max(prevBsdfPdf * prevBsdfPdf + skyPdf * skyPdf, 1e-8);
                }
                pathIrr += throughput * sky * skyMis;
                break;
            }
            if (bounce == 0u) firstHitDist = hitT;
            mask = RT_TRACE_RTGI_BOUNCE;

            bool oneSidedBack = ((hs.instFlags & RT_INST_FLAG_DYNAMIC_ACTOR) == 0u) && hs.isBackface &&
                (hs.matFlags & (RT_MAT_FLAG_DOUBLE_SIDED | RT_MAT_FLAG_TRANSMISSIVE | RT_MAT_FLAG_ALPHA_TEST)) == 0u;
            if (oneSidedBack) {
                break;
            }

            float3 hitContribution = hs.emissive + hs.albedo * EvalOfflineDirectNee(hs, seed) * g_gi.giTuning.x;
            ApplySmokeAlongRay(origin, dir, hitT, hitContribution);
            pathIrr += throughput * tint * hitContribution;

            throughput *= hs.albedo * tint;
            // Short live previews can close the final bounce with cached indirect light.
            bool lastLiveBounce = (g_gi.giFlags.x & kGiFlagLivePath) != 0u && bounce + 1u == maxBounces;
            if (useTermCache && (bounce >= 3u || lastLiveBounce)) {
                float4 termRad;
                if (QuerySharc(hs.pos, hs.faceNormal, termRad)) {
                    pathIrr += throughput * termRad.rgb * g_gi.giTuning.x;
                    break;
                }
            }
            if (bounce >= 2u) {
                float pSurvive = clamp(max(throughput.x, max(throughput.y, throughput.z)), 0.05, 0.95);
                if (Rand01(seed) > pSurvive) break;
                throughput /= pSurvive;
            }

            origin = hs.pos + hs.faceNormal * 0.35;
            dir = SampleCosineHemisphere(hs.shadeNormal, Rand01(seed), Rand01(seed));
            if (dot(dir, hs.faceNormal) <= 0.01) dir = normalize(dir - 2.0 * dot(dir, hs.faceNormal) * hs.faceNormal);
            prevBsdfPdf = max(dot(hs.shadeNormal, dir), 1e-4) * kInvPi;
        }

        // Live, a pixel gets one path, so it takes the live limits of RtgiResolveUpsampleCS.
        batchIrr += (g_gi.giFlags.x & kGiFlagLivePath) != 0u ? SoftClampRadiance(pathIrr, 4.0, 7.0)
                                                             : SoftClampRadiance(pathIrr, 18.0, 32.0);
        batchDist += firstHitDist;
    }

    float totalDone = float(batchStart + batchCount);
    float3 mergedIrr = (accum.rgb * float(batchStart) + batchIrr) / totalDone;
    float mergedDist = (accum.a * float(batchStart) + batchDist) / totalDone;
    g_rtgiOutUav[id.xy] = float4(mergedIrr, mergedDist);
}
