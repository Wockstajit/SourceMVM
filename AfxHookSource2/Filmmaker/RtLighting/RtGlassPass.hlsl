// ============================================================================
// RtGlassPass.hlsl — Sync B Sparse Architectural Glass RT Reflections,
//                    Temporal/Bilateral Denoiser & Thin-Slab Refraction
// Target: DXC SM 6.5 (-T cs_6_5 -O3, NO -enable-16bit-types)
//
// Entry Points (Sync B — Zero CMake / Zero Heap Growth 3-Stage Dispatch):
//   - ScanGlassTilesCS         : 8x8 tile ballot over sparse GlassDepth; clears
//                                non-glass validMask & normRough (domain=0) and
//                                appends active glass tiles only (0 tiles => 0 ms!)
//   - PrepareGlassIndirectCS   : Converts active glass tile count -> DispatchIndirectArgs
//   - TraceAndCompositeGlassCS : Dispatched 3x via ExecuteIndirect using g_dispatchMeta.y:
//       passStage == 0 : Authoritative TLAS glass snap + depth-gradient fallback,
//                        adaptive 1-2 SPP GGX VNDF reflection trace (WorldLightGrid
//                        + RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA + RT_LIGHT_FLAG_INDIRECT_ONLY)
//       passStage == 1 : Sparse glass-isolated 3x3 firefly despeckle + dual-motion
//                        (virtual parallax + automatic analytic surface fallback)
//                        coplanar temporal reuse into rtGlassHist
//       passStage == 2 : Mirror fast-path (r<0.035 & hist>=3) / coplanar 5x5 +
//                        dilated edge-stopping bilateral filter (zero dark-pixel lockout)
//                        + thin-slab IOR 1.52 refraction + noise-free dust + Fresnel/smoke
// ============================================================================

#include "RtLightingAbi.h"
#include "RtGroundCover.hlsli"

static const float RT_PI     = 3.14159265359;
static const float RT_INV_PI = 0.31830988618;
static const float RT_TWO_PI = 6.28318530718;

static const uint RT_GLASS_FLAG_SHARC_ENABLED      = 1u << 0;
static const uint RT_GLASS_FLAG_WIND_REFIT_ACTIVE  = 1u << 1;
static const uint RT_GLASS_FLAG_ALLOW_GLASS_BOUNCE = 1u << 2;
static const uint RT_GLASS_FLAG_PARTICLE_SHADOWS   = 1u << 3;
static const uint RT_GLASS_FLAG_WRITE_DENOISE_BUF  = 1u << 4;
static const uint RT_GLASS_FLAG_DIRECT_COMPOSITE   = 1u << 5;
static const uint RT_GLASS_FLAG_WORLD_LIGHT_GRID   = 1u << 6;

static const uint RT_GLASS_STAGE_TRACE             = 0u;
static const uint RT_GLASS_STAGE_TEMPORAL          = 1u;
static const uint RT_GLASS_STAGE_BILATERAL_COMP    = 2u;

// Internal bit in g_outGlassValidMask (R8_UINT bits 0..4 used by RT_SPEC_MASK_*)
static const uint RT_GLASS_MASK_STAINED            = 1u << 5;
static const uint RT_GLASS_MASK_SUNLIT             = 1u << 6; // Frosted pane pixel the sun reaches

// RT_MAT_OVR_FLAG_CUSTOM_GLASS (RtMaterialOverride.h), stored asfloat in glassFoliage.w.
static const uint RT_GLASS_OVR_FLAG_CUSTOM         = 1u << 5;

// Matches RtRestirDi.hlsl WorldLightGrid layout (32x32x16 x 16 uints/cell)
static const uint RT_WORLD_GRID_X      = 32u;
static const uint RT_WORLD_GRID_Y      = 32u;
static const uint RT_WORLD_GRID_Z      = 16u;
static const uint RT_WORLD_CELL_MAX    = 15u;
static const uint RT_WORLD_CELL_STRIDE = 16u;

struct RtDynMaterialMeta {
    float4 atlasUvRect;
    float3 meanAlbedo;
    uint   flags;
};

struct RtSmokeVolume {
    float4 centerAndRadius;
    float4 colorAndDensity;
};

cbuffer RtLightingFrameCB   : register(b0) { RtLightingFrameParams g_frame; };
cbuffer HdriLightingCB      : register(b1) { HdriLightingParams    g_hdri;  };
cbuffer MaterialWeatherCB   : register(b2) { MaterialWeatherParams g_weather; };
cbuffer RtGlassPassCB       : register(b3) {
    float4 g_roughnessParams;        // x = rFadeStart, y = rFadeEnd, z = vndfTrim, w = maxRayDist
    float4 g_environmentParams; // x = sky illumination gain
    float4 g_sharcParams;            // xyz = sharcCameraPos, w = sharcBaseCellSize (s_0 = 8.0 HU)
    float4 g_glassParams;            // x = ior (1.52), y = thinSlabThickness (1.5), z = glassF0 (0.04..0.08), w = reflGain
    uint4  g_tileDims;               // x = tilesX, y = tilesY, z = maxTiles, w = asuint(sharcBaseDist = 256.0 HU)
    uint4  g_passFlags;              // x = RT_GLASS_FLAG_*, y = maxBounces, z = sharcHashMask, w = dynMatCount
    uint4  g_dispatchMeta;           // x = offlineSpp (1..8), y = passStage (0/1/2), z = histFlags (bit0=hasPrev), w = maxHitLocalShadows (0/1/2)
    float4 g_sharcExtra;             // x = pixelSpreadAngle, y = dustDiffuseGain, z = minGlassRoughness, w = envCubeMaxMip
    float4 g_worldGridOriginAndSize; // xyz = worldGridOrigin, w = cellSize (128 HU; <=0 => linear g_lights scan)
};

// ----------------------------------------------------------------------------
// Unified Root Signature Layout (Matches RtReflections.hlsl Space 0 + 1..4)
// ----------------------------------------------------------------------------
RaytracingAccelerationStructure g_scene : register(t0, space0);

Texture2D<float>                        g_opaqueDepth        : register(t1,  space0);
Texture2D<float>                        g_glassDepth         : register(t2,  space0);
Texture2D<float4>                       g_glassNormalRough   : register(t3,  space0); // Raw CS2 capture (untrusted fallback only)
Texture2D<float4>                       g_glassTintTrans     : register(t4,  space0); // Raw CS2 capture (untrusted fallback only)
Texture2D<float4>                       g_glassMotionVec     : register(t5,  space0); // Raw CS2 capture
Texture2D<float>                        g_smokeAbsorbance    : register(t6,  space0); // MBOIT b0
Texture2D<float4>                       g_litOpaqueHdr       : register(t7,  space0); // Strictly UNFOGGED (#48/#68)
Texture2D<float4>                       g_prevGlassHist      : register(t8,  space0); // RGBA16F: rgb=prevRefl, a=prevHistLen
Texture2D<float>                        g_prevGlassDepth     : register(t9,  space0); // R32_FLOAT: prev frame glassDepth
Texture2D<float4>                       g_prevGlassNormRough : register(t10, space0); // R10G10B10A2_UNORM: prev packed N, r, domain=2
Texture2D<float4>                       g_envMapLighting     : register(t11, space0);
Texture2D<float4>                       g_envMapBackdrop     : register(t12, space0);
TextureCube<float4>                     g_envSpecularCube    : register(t13, space0);
Texture2D<float2>                       g_brdfLut            : register(t14, space0);
StructuredBuffer<RayInstanceInfo>       g_instances          : register(t15, space0);
StructuredBuffer<RayMaterial>           g_materials          : register(t16, space0);
StructuredBuffer<MaterialOverrideEntry> g_matOverrides       : register(t17, space0);
StructuredBuffer<UnifiedLight>          g_lights             : register(t18, space0);
StructuredBuffer<RtSmokeVolume>         g_smokes             : register(t19, space0);
StructuredBuffer<uint2>                 g_sharcHashKeys      : register(t20, space0); // Matches RtSharcCache.hlsl
StructuredBuffer<uint2>                 g_sharcRadSky        : register(t21, space0); // Matches RtSharcCache.hlsl FP16
Texture2D<float4>                       g_dynTexAtlas        : register(t22, space0);
StructuredBuffer<RtDynMaterialMeta>     g_dynMatMeta         : register(t23, space0);
StructuredBuffer<uint>                  g_activeTilesSrv     : register(t24, space0);
ByteAddressBuffer                       g_tileCounterSrv     : register(t25, space0);
StructuredBuffer<uint>                  g_worldLightGrid     : register(t27, space0); // 32x32x16 x 16 uints (RtRestirDi)
StructuredBuffer<float4>                g_envDiffuseSh9      : register(t28, space0);
StructuredBuffer<uint>                  g_sharcMeta          : register(t29, space0); // Matches RtSharcCache.hlsl g_sharcMetaUav

// UAVs (u0..u8, space0 — TypedUAVLoadAdditionalFormats verified at init)
RWTexture2D<float4>                     g_outGlassMetaTint   : register(u0, space0); // RGBA16F: rgb=recovered glassTint, a=transmittance
RWTexture2D<float4>                     g_outGlassRadHitDist : register(u1, space0); // RGBA16F: stage0 raw L_refl + worldHitDist; stage2 filtered L_refl
RWTexture2D<unorm float4>               g_outGlassNormRough  : register(u2, space0); // R10G10B10A2_UNORM: packed N_pane, r_glass, domain=2 (0 if non-glass)
RWTexture2D<uint>                       g_outGlassValidMask  : register(u3, space0); // R8_UINT: 0 if non-glass, RT_SPEC_MASK_GLASS | dynHit
RWTexture2D<float4>                     g_outCurrGlassHist   : register(u4, space0); // RGBA16F: stage1 temporalRefl + newHistLen
RWStructuredBuffer<uint>                g_outActiveTilesUav  : register(u5, space0);
RWByteAddressBuffer                     g_outCounterUav      : register(u6, space0);
RWTexture2D<float4>                     g_outSceneHdr        : register(u7, space0);
RWByteAddressBuffer                     g_outIndirectArgsUav : register(u8, space0);

// SM 6.5 Tier 3 unbounded bindless pools (spaces 1..4)
Texture2D<float4>            g_tex[]        : register(t0, space1);
StructuredBuffer<RayVertex>  g_vbPool[]     : register(t0, space2);
StructuredBuffer<uint>       g_ibPool[]     : register(t0, space3);
ByteAddressBuffer            g_triMatPool[] : register(t0, space4);

SamplerState g_linearWrapSampler   : register(s0);
SamplerState g_linearClampSampler  : register(s1);
SamplerState g_pointClampSampler   : register(s2);
SamplerState g_linearMirrorSampler : register(s3);
SamplerState g_linearBorderSampler : register(s4);

// ----------------------------------------------------------------------------
// Shared Math, Color & Packing Helpers
// ----------------------------------------------------------------------------
float Luminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 RgbToYCoCg(float3 rgb) {
    float co = rgb.r - rgb.b;
    float t  = rgb.b + co * 0.5;
    float cg = rgb.g - t;
    float y  = t + cg * 0.5;
    return float3(y, co, cg);
}

float3 YCoCgToRgb(float3 ycocg) {
    float t = ycocg.x - ycocg.z * 0.5;
    float g = ycocg.z + t;
    float b = t - ycocg.y * 0.5;
    float r = b + ycocg.y;
    return float3(r, g, b);
}

float3 SafeNormalize(float3 v, float3 fallback) {
    float len2 = dot(v, v);
    return (len2 > 1e-12 && all(isfinite(v))) ? (v * rsqrt(len2)) : fallback;
}

bool IsSkyDepth(float rawDepth) {
    bool rev = g_frame.depthParams.z > 0.5;
    float minD = g_frame.depthParams.x;
    float maxD = minD + g_frame.depthParams.y;
    return rev ? (rawDepth <= minD + 1e-6) : (rawDepth >= maxD - 1e-6);
}

bool IsGlassInFrontOfOpaque(float glassDepth, float opaqueDepth) {
    if (IsSkyDepth(glassDepth)) return false;
    bool rev = g_frame.depthParams.z > 0.5;
    return rev ? (glassDepth >= opaqueDepth - 1e-6) : (glassDepth <= opaqueDepth + 1e-6);
}

float3 ReconstructWorldPos(float2 uv, float rawDepth) {
    float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float zNorm = (rawDepth - g_frame.depthParams.x) / max(g_frame.depthParams.y, 1e-6);
    float4 h = mul(g_frame.invViewProj, float4(ndc, zNorm, 1.0));
    return h.xyz / max(abs(h.w), 1e-7) * (h.w >= 0.0 ? 1.0 : -1.0);
}

float3 ReconstructPrevWorldPos(float2 uv, float rawDepth) {
    float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float zNorm = (rawDepth - g_frame.depthParams.x) / max(g_frame.depthParams.y, 1e-6);
    float4 h = mul(g_frame.prevInvViewProj, float4(ndc, zNorm, 1.0));
    return h.xyz / max(abs(h.w), 1e-7) * (h.w >= 0.0 ? 1.0 : -1.0);
}

uint PcgHash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word  = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float2 SpatioTemporalSample2D(uint2 px, uint frameIdx, uint subIdx, uint dimSalt) {
    uint seed = PcgHash(px.x + PcgHash(px.y + PcgHash(dimSalt)));
    float2 base = float2(seed & 0xFFFFu, seed >> 16u) * (1.0 / 65536.0);
    uint sampleIdx = frameIdx * max(g_frame.sceneCounts.w, 1u) + subIdx;
    return frac(base + float2(0.7548776662, 0.5698402910) * float(sampleIdx & 0x3FFFu));
}

void BuildOrthonormalBasis(float3 n, out float3 t, out float3 b) {
    float s = n.z >= 0.0 ? 1.0 : -1.0;
    float a = -1.0 / (s + n.z);
    float c = n.x * n.y * a;
    t = float3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
    b = float3(c, s + n.y * n.y * a, -n.y);
}

float3 SampleGGXVNDF(float3 V_local, float alpha, float2 u, float trim) {
    float3 Vh = SafeNormalize(float3(alpha * V_local.x, alpha * V_local.y, max(V_local.z, 1e-4)), float3(0, 0, 1));
    float phi = RT_TWO_PI * u.x;
    float u2 = u.y * (1.0 - saturate(trim));
    float z = mad((1.0 - u2), (1.0 + Vh.z), -Vh.z);
    float sinTheta = sqrt(saturate(1.0 - z * z));
    float3 Nh = float3(sinTheta * cos(phi), sinTheta * sin(phi), z) + Vh;
    return SafeNormalize(float3(alpha * Nh.x, alpha * Nh.y, max(Nh.z, 1e-5)), float3(0, 0, 1));
}

float3 SampleCosineHemisphere(float2 u, float3 T, float3 B, float3 N) {
    float r = sqrt(saturate(u.x));
    float phi = RT_TWO_PI * u.y;
    float x = r * cos(phi);
    float y = r * sin(phi);
    float z = sqrt(saturate(1.0 - u.x));
    return SafeNormalize(T * x + B * y + N * z, N);
}

float3 FresnelSchlickRough(float3 f0, float cosTheta, float roughness) {
    float3 fMax = max(f0, float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness));
    float m = saturate(1.0 - cosTheta);
    float m2 = m * m;
    return f0 + (fMax - f0) * (m2 * m2 * m);
}

float4 NRD_PackGlassNormalAndRoughness(float3 n, float linearRoughness) {
    n = SafeNormalize(n, float3(0, 0, 1));
    float invL1 = 1.0 / max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6);
    float2 o = n.xy * invL1;
    if (n.z < 0.0) {
        o = (1.0 - abs(o.yx)) * float2(o.x >= 0.0 ? 1.0 : -1.0, o.y >= 0.0 ? 1.0 : -1.0);
    }
    // Locked 2-bit domainId (#49 / RtSvgf.hlsl:68): 0=World/Empty, 1=Viewmodel, 2=CoatLobe/Glass, 3=Foliage
    return float4(saturate(o * 0.5 + 0.5), saturate(linearRoughness), 2.0 / 3.0);
}

void NRD_UnpackGlassNormalAndRoughness(float4 packed, out float3 outN, out float outRough, out bool outValidGlass) {
    outValidGlass = (packed.a > 0.5); // 2.0/3.0 on valid glass; 0.0 on cleared non-glass pixels
    float2 o = packed.xy * 2.0 - 1.0;
    float3 n = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    outN = SafeNormalize(n, float3(0.0, 0.0, 1.0));
    outRough = saturate(packed.z);
}

float2 DirToEquirectUv(float3 worldDir) {
    float3 localDir = SafeNormalize(mul((float3x3)g_hdri.hdriWorldToLocal, worldDir), worldDir);
    float u = atan2(localDir.y, localDir.x) * (0.5 * RT_INV_PI) + 0.5;
    float v = acos(clamp(localDir.z, -1.0, 1.0)) * RT_INV_PI;
    return float2(frac(u), saturate(v));
}

float3 SampleHdriMiss(float3 worldDir, float roughness, bool allowSunDisc) {
    float2 uv = DirToEquirectUv(worldDir);
    float lod = saturate(roughness * roughness) * max(g_sharcExtra.w, 1.0);
    float3 col = (allowSunDisc && roughness < 0.1)
               ? g_envMapBackdrop.SampleLevel(g_linearWrapSampler, uv, lod).rgb
               : g_envMapLighting.SampleLevel(g_linearWrapSampler, uv, lod).rgb;
    return max(col * g_hdri.skyTintAndExposure.rgb * g_hdri.skyTintAndExposure.w * g_environmentParams.x, 0.0);
}

float3 EvaluateEnvDiffuseSH9(float3 worldNormal) {
    float3 n = SafeNormalize(mul((float3x3)g_hdri.hdriWorldToLocal, worldNormal), worldNormal);
    float4 c0 = g_envDiffuseSh9[0], c1 = g_envDiffuseSh9[1], c2 = g_envDiffuseSh9[2];
    float4 c3 = g_envDiffuseSh9[3], c4 = g_envDiffuseSh9[4], c5 = g_envDiffuseSh9[5], c6 = g_envDiffuseSh9[6];
    float3 x1 = float3(dot(c0, float4(n, 1.0)), dot(c1, float4(n, 1.0)), dot(c2, float4(n, 1.0)));
    float4 vB = n.xyzz * n.yzzx;
    float3 x2 = float3(dot(c3, vB), dot(c4, vB), dot(c5, vB));
    return max(x1 + x2 + c6.rgb * (n.x * n.x - n.y * n.y), 0.0)
         * g_hdri.skyTintAndExposure.rgb * g_hdri.skyTintAndExposure.w * g_environmentParams.x;
}

// Roughness-adaptive hue-preserving firefly soft-clamp:
// preserves crisp HDR peaks on clean mirror panes while suppressing rough/frosted GGX tail fireflies.
float3 SoftClampGlassFirefly(float3 rad, float roughness, bool isOffline) {
    rad = max(rad, 0.0);
    if (!all(isfinite(rad))) return float3(0.0, 0.0, 0.0);
    if (isOffline) return min(rad, 65000.0);
    float roughT = saturate((roughness - 0.05) / 0.35);
    float knee = lerp(20.0, 3.5, roughT);
    float cap  = lerp(40.0, 7.0, roughT);
    float lum = Luminance(rad);
    if (lum <= knee || lum <= 1e-6) return rad;
    float span = cap - knee;
    float excess = lum - knee;
    float newLum = knee + span * (excess / (excess + span));
    return rad * (newLum / lum);
}

float3 SoftClampDiffuseFrost(float3 rad, bool isOffline) {
    rad = max(rad, 0.0);
    if (!all(isfinite(rad))) return float3(0.0, 0.0, 0.0);
    if (isOffline) return min(rad, 65000.0);
    const float knee = 2.0;
    const float cap  = 4.0;
    float lum = Luminance(rad);
    if (lum <= knee || lum <= 1e-6) return rad;
    float span = cap - knee;
    float excess = lum - knee;
    float newLum = knee + span * (excess / (excess + span));
    return rad * (newLum / lum);
}

// ----------------------------------------------------------------------------
// SHaRC Multi-Bounce Lookup (Used ONLY on Reflection Hit Points, Never Primary!)
// ----------------------------------------------------------------------------
float4 UnpackSharcFp16(uint2 p) {
    return float4(
        f16tof32(p.x & 0xFFFFu),
        f16tof32((p.x >> 16u) & 0xFFFFu),
        f16tof32(p.y & 0xFFFFu),
        f16tof32((p.y >> 16u) & 0xFFFFu));
}

uint SharcQuantizeNormal6(float3 n) {
    float3 a = abs(n);
    if (a.x >= a.y && a.x >= a.z) return n.x >= 0.0 ? 0u : 1u;
    if (a.y >= a.z) return n.y >= 0.0 ? 2u : 3u;
    return n.z >= 0.0 ? 4u : 5u;
}

uint SharcComputeLod(float3 worldPos) {
    float dist = length(worldPos - g_frame.cameraPosAndTime.xyz);
    float baseDist = max(asfloat(g_tileDims.w), 32.0); // d_0 = 256.0 HU (#50)
    float ratio = max(1.0, dist / baseDist);
    return min(5u, uint(floor(log2(ratio))));
}

uint2 SharcComputeHashKey(float3 worldPos, float3 worldNormal, uint lod) {
    float cellSize = max(g_sharcParams.w, 2.0) * float(1u << lod); // s_0 = 8.0 HU (#50)
    int3 cell = int3(floor(worldPos / cellSize));
    uint face = SharcQuantizeNormal6(worldNormal);

    uint h0 = PcgHash(asuint(cell.x) ^ 0x9E3779B9u);
    h0 = PcgHash(h0 ^ asuint(cell.y) ^ 0x85EBCA6Bu);
    h0 = PcgHash(h0 ^ asuint(cell.z) ^ 0xC2B2AE35u);
    h0 = PcgHash(h0 ^ (face | (lod << 4u)));

    uint fp = PcgHash(h0 ^ 0x27D4EB2Du ^ (asuint(cell.x) * 1664525u + asuint(cell.y) * 1013904223u + asuint(cell.z) * 2246822519u));
    fp = PcgHash(fp ^ ((face << 16u) | lod));
    if (fp == 0u) fp = 1u;
    return uint2(h0, fp);
}

bool ReadSharcCell(float3 worldPos, float3 queryNormal, uint lod, out float4 outVal, out uint samples) {
    outVal = float4(0.0, 0.0, 0.0, 0.0);
    samples = 0u;
    uint mask = g_passFlags.z;
    uint2 kh = SharcComputeHashKey(worldPos, queryNormal, lod);
    [unroll]
    for (uint probe = 0u; probe < 6u; ++probe) {
        uint slot = (kh.x + probe) & mask;
        uint keyFp = g_sharcHashKeys[slot].x;
        if (keyFp == 0u) return false;
        if (keyFp == kh.y) {
            uint meta = g_sharcMeta[slot];
            if ((meta & 0xFFFFu) > 0u) {
                float4 val = UnpackSharcFp16(g_sharcRadSky[slot]);
                if (all(isfinite(val))) {
                    outVal = float4(max(val.rgb, 0.0), saturate(val.a));
                    samples = meta & 0xFFFFu;
                    return true;
                }
            }
            return false;
        }
    }
    return false;
}

#include "RtSharcBlend.hlsli"

float4 QuerySharcRadianceCache(float3 worldPos, float3 worldNormal, float3 geoNormal, out bool sharcHit) {
    sharcHit = false;
    if ((g_passFlags.x & RT_GLASS_FLAG_SHARC_ENABLED) == 0u || g_passFlags.z == 0u) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    uint baseLod = SharcComputeLod(worldPos);
    float4 val;
    uint samples;
    if (QuerySharcBlended(worldPos, geoNormal, baseLod, 5u, g_sharcParams.w, val) ||
        ReadSharcCell(worldPos, geoNormal, min(baseLod + 2u, 5u), val, samples)) {
        sharcHit = true;
        return val;
    }
    if (SharcQuantizeNormal6(worldNormal) != SharcQuantizeNormal6(geoNormal)) {
        if (QuerySharcBlended(worldPos, worldNormal, baseLod, 5u, g_sharcParams.w, val)) {
            sharcHit = true;
            return val;
        }
    }
    uint nbLod = min(baseLod + 1u, 5u);
    float nbStep = max(g_sharcParams.w, 2.0) * float(1u << nbLod);
    float3 tAxis, bAxis;
    BuildOrthonormalBasis(geoNormal, tAxis, bAxis);
    float4 sumVal = float4(0.0, 0.0, 0.0, 0.0);
    float  sumCnt = 0.0;
    static const float2 kOffsets[4] = {
        float2( 1.0,  0.0), float2(-1.0,  0.0),
        float2( 0.0,  1.0), float2( 0.0, -1.0)
    };
    [unroll]
    for (uint ni = 0u; ni < 4u; ++ni) {
        float3 nbPos = worldPos + (tAxis * kOffsets[ni].x + bAxis * kOffsets[ni].y) * nbStep;
        if (ReadSharcCell(nbPos, geoNormal, nbLod, val, samples)) {
            sumVal += val;
            sumCnt += 1.0;
        }
    }
    if (sumCnt > 0.0) {
        sharcHit = true;
        return sumVal / sumCnt;
    }
    return float4(0.0, 0.0, 0.0, 0.0);
}

float TraceSkyVisibilityFast(float3 origin, float3 dir) {
    if (g_frame.sceneCounts.x == 0u) return 0.0;
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = 0.25;
    ray.TMax = 8192.0;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(g_scene, RAY_FLAG_NONE, RT_TRACE_WORLD_SHADOW_NO_FX, ray);
    while (q.Proceed()) {}
    return (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? 0.0 : 1.0;
}

// ----------------------------------------------------------------------------
// Bindless Texture & Hit Geometry Helpers
// ----------------------------------------------------------------------------
float ApplyAddress1D(float c, uint mode, out bool borderOut) {
    borderOut = false;
    if (mode == 2u) return saturate(c);
    if (mode == 3u) {
        if (c < 0.0 || c > 1.0) { borderOut = true; return 0.0; }
        return c;
    }
    if (mode == 4u) return saturate(abs(c));
    if (mode == 1u) {
        float f = frac(c * 0.5) * 2.0;
        return f > 1.0 ? (2.0 - f) : f;
    }
    return frac(c);
}

float4 SampleBindlessTex(uint texIdx, float2 uv, uint addrU, uint addrV, float lod) {
    if (addrU == addrV) {
        if (addrU == 0u) return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearWrapSampler, uv, lod);
        if (addrU == 1u) return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearMirrorSampler, uv, lod);
        if (addrU == 2u) return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearClampSampler, uv, lod);
        if (addrU == 3u) return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearBorderSampler, uv, lod);
        if (addrU == 4u) return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearClampSampler, saturate(abs(uv)), lod);
        return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearWrapSampler, uv, lod);
    }
    bool outU = false, outV = false;
    float2 tuv = float2(ApplyAddress1D(uv.x, addrU, outU), ApplyAddress1D(uv.y, addrV, outV));
    if (outU || outV) return float4(0.0, 0.0, 0.0, 0.0);
    return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearClampSampler, tuv, lod);
}

void FetchHitVertices(RayInstanceInfo inst, uint primIdx, out RayVertex v0, out RayVertex v1, out RayVertex v2) {
    uint i0, i1, i2;
    if ((inst.flags & RT_INST_FLAG_INDEXED) != 0u && inst.ibSrvIdx != RT_INVALID_INDEX) {
        uint baseIdx = primIdx * 3u;
        i0 = g_ibPool[NonUniformResourceIndex(inst.ibSrvIdx)][baseIdx + 0u] + inst.vertexOffset;
        i1 = g_ibPool[NonUniformResourceIndex(inst.ibSrvIdx)][baseIdx + 1u] + inst.vertexOffset;
        i2 = g_ibPool[NonUniformResourceIndex(inst.ibSrvIdx)][baseIdx + 2u] + inst.vertexOffset;
    } else {
        uint baseV = inst.vertexOffset + primIdx * 3u;
        i0 = baseV; i1 = baseV + 1u; i2 = baseV + 2u;
    }
    v0 = g_vbPool[NonUniformResourceIndex(inst.vbSrvIdx)][i0];
    v1 = g_vbPool[NonUniformResourceIndex(inst.vbSrvIdx)][i1];
    v2 = g_vbPool[NonUniformResourceIndex(inst.vbSrvIdx)][i2];
}

uint FetchHitMaterialId(RayInstanceInfo inst, uint primIdx) {
    return (inst.triMatSrvIdx != RT_INVALID_INDEX)
         ? RtLoadTriMaterialId(g_triMatPool[NonUniformResourceIndex(inst.triMatSrvIdx)], primIdx)
         : inst.uniformMatId;
}

bool EvaluateCutoutOpacity(uint instId, uint primIdx, float2 bary, float rayT) {
    if (instId >= g_frame.sceneCounts.x) return true;
    RayInstanceInfo inst = g_instances[instId];
    if ((inst.flags & RT_INST_FLAG_EMISSIVE_ONLY) != 0u) return true;
    if ((inst.flags & RT_INST_FLAG_PARTICLE_SMOKE) != 0u) return false;
    if ((inst.flags & RT_INST_FLAG_STAINED_GLASS) != 0u) return true;
    if (inst.vbSrvIdx == RT_INVALID_INDEX) return true;

    if ((inst.flags & RT_INST_FLAG_FOLIAGE) != 0u &&
        (g_passFlags.x & RT_GLASS_FLAG_WIND_REFIT_ACTIVE) == 0u && rayT < 12.0) {
        return false;
    }

    uint matId = FetchHitMaterialId(inst, primIdx);
    if (matId >= g_frame.sceneCounts.y) return true;
    RayMaterial mat = g_materials[matId];
    if ((RtMatFlags(mat) & RT_MAT_FLAG_ALPHA_TEST) == 0u || mat.albedoTint.w <= 0.0) return true;
    uint albedoTex = RtUnpackLo16(mat.albedo_normalTex);
    if (albedoTex == RT_INVALID_TEX16) return true;

    RayVertex v0, v1, v2;
    FetchHitVertices(inst, primIdx, v0, v1, v2);
    float w0 = 1.0 - bary.x - bary.y;
    float2 uv = v0.uv * w0 + v1.uv * bary.x + v2.uv * bary.y;
    return SampleBindlessTex(albedoTex, uv, RtMatAddrU(mat), RtMatAddrV(mat), 0.0).a >= mat.albedoTint.w;
}

float3 TraceShadowVis(float3 origin, float3 dir, float maxDist, uint mask) {
    RayDesc ray;
    ray.Origin = origin; ray.Direction = dir; ray.TMin = 0.1; ray.TMax = maxDist;
    float3 trans = float3(1.0, 1.0, 1.0);
    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(g_scene, RAY_FLAG_NONE, mask, ray);
    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            uint instId = q.CandidateInstanceID();
            if (instId < g_frame.sceneCounts.x) {
                RayInstanceInfo inst = g_instances[instId];
                if ((inst.flags & RT_INST_FLAG_EMISSIVE_ONLY) != 0u) continue;
                if ((inst.flags & RT_INST_FLAG_PARTICLE_SMOKE) != 0u) {
                    if ((g_passFlags.x & RT_GLASS_FLAG_PARTICLE_SHADOWS) == 0u) continue;
                    trans *= 0.65;
                    if (Luminance(trans) < 0.02) q.CommitNonOpaqueTriangleHit();
                    continue;
                }
                if ((inst.flags & RT_INST_FLAG_STAINED_GLASS) != 0u) {
                    uint matId = FetchHitMaterialId(inst, q.CandidatePrimitiveIndex());
                    if (matId < g_frame.sceneCounts.y) {
                        RayMaterial m = g_materials[matId];
                        trans *= saturate(m.albedoTint.rgb * max(m.translucency, 0.25));
                        if (Luminance(trans) < 0.02) q.CommitNonOpaqueTriangleHit();
                    }
                    continue;
                }
                uint paneId = FetchHitMaterialId(inst, q.CandidatePrimitiveIndex());
                if (paneId < g_frame.sceneCounts.y && g_materials[paneId].albedoTint.w >= RT_MAT_CUTOFF_LIGHT_PANE) continue;
            }
            if (EvaluateCutoutOpacity(instId, q.CandidatePrimitiveIndex(),
                                      q.CandidateTriangleBarycentrics(), q.CandidateTriangleRayT())) {
                q.CommitNonOpaqueTriangleHit();
            }
        }
    }
    return (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? float3(0.0, 0.0, 0.0) : trans;
}

// ----------------------------------------------------------------------------
// Authoritative Glass Surface Recovery (TLAS 0x60 Snap + Min-Slope Depth Fallback)
// Eliminates pitch-black windows & MBOIT-corrupted normals/roughness from CS2 PS!
// ----------------------------------------------------------------------------
bool TryReconstructGlassNormalFromDepth(int2 px, uint2 dims, float3 P, float3 V, float viewDist, out float3 outN) {
    outN = V;
    int2 pL = int2(max(px.x - 1, 0), px.y);
    int2 pR = int2(min(px.x + 1, int(dims.x) - 1), px.y);
    int2 pU = int2(px.x, max(px.y - 1, 0));
    int2 pD = int2(px.x, min(px.y + 1, int(dims.y) - 1));

    float dL = g_glassDepth.Load(int3(pL, 0));
    float dR = g_glassDepth.Load(int3(pR, 0));
    float dU = g_glassDepth.Load(int3(pU, 0));
    float dD = g_glassDepth.Load(int3(pD, 0));

    bool vL = (pL.x != px.x) && IsGlassInFrontOfOpaque(dL, g_opaqueDepth.Load(int3(pL, 0)));
    bool vR = (pR.x != px.x) && IsGlassInFrontOfOpaque(dR, g_opaqueDepth.Load(int3(pR, 0)));
    bool vU = (pU.y != px.y) && IsGlassInFrontOfOpaque(dU, g_opaqueDepth.Load(int3(pU, 0)));
    bool vD = (pD.y != px.y) && IsGlassInFrontOfOpaque(dD, g_opaqueDepth.Load(int3(pD, 0)));

    float2 invDims = 1.0 / float2(dims);
    float3 PL = vL ? ReconstructWorldPos((float2(pL) + 0.5) * invDims, dL) : P;
    float3 PR = vR ? ReconstructWorldPos((float2(pR) + 0.5) * invDims, dR) : P;
    float3 PU = vU ? ReconstructWorldPos((float2(pU) + 0.5) * invDims, dU) : P;
    float3 PD = vD ? ReconstructWorldPos((float2(pD) + 0.5) * invDims, dD) : P;

    float3 dPdx = float3(0.0, 0.0, 0.0);
    bool hasX = false;
    if (vL && vR) {
        float3 d1 = PR - P;
        float3 d2 = P - PL;
        dPdx = (dot(d1, d1) <= dot(d2, d2)) ? d1 : d2;
        hasX = true;
    } else if (vR) {
        dPdx = PR - P;
        hasX = true;
    } else if (vL) {
        dPdx = P - PL;
        hasX = true;
    }

    float3 dPdy = float3(0.0, 0.0, 0.0);
    bool hasY = false;
    if (vU && vD) {
        float3 d1 = PD - P;
        float3 d2 = P - PU;
        dPdy = (dot(d1, d1) <= dot(d2, d2)) ? d1 : d2;
        hasY = true;
    } else if (vD) {
        dPdy = PD - P;
        hasY = true;
    } else if (vU) {
        dPdy = P - PU;
        hasY = true;
    }

    if (!hasX || !hasY) return false;

    // Reject cross-pane depth discontinuities
    float maxStep = max(viewDist * 0.05, 8.0);
    if (dot(dPdx, dPdx) > maxStep * maxStep || dot(dPdy, dPdy) > maxStep * maxStep) return false;

    float3 n = cross(dPdx, dPdy);
    float len2 = dot(n, n);
    if (len2 < 1e-10 || !all(isfinite(n))) return false;
    n *= rsqrt(len2);
    if (dot(n, V) < 0.0) n = -n;
    outN = n;
    return true;
}

void ResolveGlassSurface(int2 px, uint2 dims, float3 P, float3 V, float viewDist,
                         out float3 outN, out float outRough, out float3 outTint,
                         out float outTrans, out bool outIsStained) {
    float minRough = max(g_sharcExtra.z, 0.02);
    float maxRough = 0.48;

    // Safe architectural glass defaults (never trust zero-lit black o0 or MBOIT o1!)
    outN         = V;
    outRough     = clamp(0.045, minRough, maxRough);
    outTint      = float3(0.86, 0.91, 0.93);
    outTrans     = 0.80;
    outIsStained = false;

    bool snapped = false;
    if (g_frame.sceneCounts.x > 0u) {
        float pullBack = clamp(viewDist * 0.002, 0.5, 6.0);
        float snapTol  = clamp(viewDist * 0.008, 4.0, 24.0);
        RayDesc snapRay;
        snapRay.Origin    = P + V * pullBack;
        snapRay.Direction = -V;
        snapRay.TMin      = 0.0;
        snapRay.TMax      = pullBack + snapTol;

        RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> sq;
        sq.TraceRayInline(g_scene, RAY_FLAG_NONE, RT_MASK_CLEAR_GLASS_WATER | RT_MASK_STAINED_GLASS, snapRay);
        while (sq.Proceed()) {
            if (sq.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
                uint cInst = sq.CandidateInstanceID();
                uint cPrim = sq.CandidatePrimitiveIndex();
                float2 cBary = sq.CandidateTriangleBarycentrics();
                bool accept = true;
                if (cInst < g_frame.sceneCounts.x) {
                    RayInstanceInfo ci = g_instances[cInst];
                    if (ci.vbSrvIdx != RT_INVALID_INDEX) {
                        uint cMatId = FetchHitMaterialId(ci, cPrim);
                        if (cMatId < g_frame.sceneCounts.y) {
                            RayMaterial cm = g_materials[cMatId];
                            if ((RtMatFlags(cm) & RT_MAT_FLAG_ALPHA_TEST) != 0u && cm.albedoTint.w > 0.0) {
                                uint aTex = RtUnpackLo16(cm.albedo_normalTex);
                                if (aTex != RT_INVALID_TEX16) {
                                    RayVertex cv0, cv1, cv2;
                                    FetchHitVertices(ci, cPrim, cv0, cv1, cv2);
                                    float cw0 = 1.0 - cBary.x - cBary.y;
                                    float2 cuv = cv0.uv * cw0 + cv1.uv * cBary.x + cv2.uv * cBary.y;
                                    accept = SampleBindlessTex(aTex, cuv, RtMatAddrU(cm), RtMatAddrV(cm), 0.0).a >= cm.albedoTint.w;
                                }
                            }
                        }
                    }
                }
                if (accept) sq.CommitNonOpaqueTriangleHit();
            }
        }

        if (sq.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            uint instId = sq.CommittedInstanceID();
            uint primIdx = sq.CommittedPrimitiveIndex();
            float2 bary = sq.CommittedTriangleBarycentrics();
            float3x4 objToWorld = sq.CommittedObjectToWorld3x4();
            if (instId < g_frame.sceneCounts.x) {
                RayInstanceInfo inst = g_instances[instId];
                float2 hitUv = float2(0.0, 0.0);
                float triArea = 16.0;
                if (inst.vbSrvIdx != RT_INVALID_INDEX) {
                    RayVertex v0, v1, v2;
                    FetchHitVertices(inst, primIdx, v0, v1, v2);
                    float w0 = 1.0 - bary.x - bary.y;
                    float3 p0 = mul(objToWorld, float4(v0.pos, 1.0));
                    float3 p1 = mul(objToWorld, float4(v1.pos, 1.0));
                    float3 p2 = mul(objToWorld, float4(v2.pos, 1.0));
                    float3 ce = cross(p1 - p0, p2 - p0);
                    triArea = max(0.5 * length(ce), 1e-4);
                    float3 geoN = SafeNormalize(ce, V);
                    if (dot(geoN, V) < 0.0) geoN = -geoN;
                    float3 nObj = SafeNormalize(RtUnpackOctNormal(v0.octNormal) * w0
                                              + RtUnpackOctNormal(v1.octNormal) * bary.x
                                              + RtUnpackOctNormal(v2.octNormal) * bary.y, float3(0, 0, 1));
                    float3 smoothN = SafeNormalize(mul((float3x3)objToWorld, nObj), geoN);
                    if (dot(smoothN, geoN) < 0.0) smoothN = -smoothN;
                    outN = (dot(smoothN, geoN) > 0.25) ? smoothN : geoN;
                    if (dot(outN, V) < 0.0) outN = -outN;
                    hitUv = v0.uv * w0 + v1.uv * bary.x + v2.uv * bary.y;
                    snapped = true;
                }

                float coneW = viewDist * max(g_sharcExtra.x, 0.001);
                float glassLod = clamp(0.5 * log2(max(coneW * coneW * 65536.0 / triArea, 1.0)), 0.0, 4.0);

                uint matId = FetchHitMaterialId(inst, primIdx);
                if (matId < g_frame.sceneCounts.y) {
                    RayMaterial mat = g_materials[matId];
                    uint matFlags  = RtMatFlags(mat);
                    uint matClass  = RtMatClass(mat);
                    uint albedoTex = RtUnpackLo16(mat.albedo_normalTex);
                    uint normalTex = RtUnpackHi16(mat.albedo_normalTex);
                    uint roughTex  = RtUnpackLo16(mat.roughMetal_emissiveTex);
                    uint ovId      = RtUnpackHi16(mat.albedo2_overrideIdx);
                    uint addrU     = RtMatAddrU(mat);
                    uint addrV     = RtMatAddrV(mat);

                    // Roughness recovery:
                    //   1. Standalone BC4 roughTex.r
                    //   2. Source 2 csgo_environment* normalTex.a (RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA)
                    //   3. Source 2 csgo_glass.vfx 2-channel XY normal + linear roughness in normalTex.b!
                    //      (e.g. ch2_window_plastic_01 = 0.388, ch2_sheet_glass_02_trans = 0.106, bus_01_glass = 0.290;
                    //       disjoint from 3-channel tangent normals where nz >= sqrt(1 - nx^2 - ny^2) > 0.86)
                    float r = (mat.roughnessScale > 0.0) ? mat.roughnessScale : 0.06;
                    bool hasExplicitRough = false;
                    if (roughTex != RT_INVALID_TEX16) {
                        float rTex = SampleBindlessTex(roughTex, hitUv, addrU, addrV, glassLod).r;
                        r = (mat.roughnessScale > 0.12) ? (rTex * mat.roughnessScale) : rTex;
                        hasExplicitRough = true;
                    } else if (normalTex != RT_INVALID_TEX16) {
                        float4 nm = SampleBindlessTex(normalTex, hitUv, addrU, addrV, glassLod);
                        float2 nxy = nm.rg * 2.0 - 1.0;
                        float  expectedNz = sqrt(saturate(1.0 - dot(nxy, nxy)));
                        if ((matFlags & RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA) != 0u && nm.a < 0.985) {
                            r = nm.a * (mat.roughnessScale > 0.0 ? mat.roughnessScale : 1.0);
                            hasExplicitRough = true;
                        } else if (nm.b < min(expectedNz * 0.88, 0.86)) {
                            r = nm.b;
                            hasExplicitRough = true;
                        }
                    }

                    // Tint, frost opacity & clear transmittance recovery
                    float3 baseTint = mat.albedoTint.rgb;
                    if (Luminance(baseTint) < 0.06) {
                        baseTint = float3(0.86, 0.91, 0.93);
                    }
                    bool isStained = ((matFlags & RT_MAT_FLAG_GLASS_STAINED) != 0u)
                                  || ((inst.flags & RT_INST_FLAG_STAINED_GLASS) != 0u);
                    outIsStained = isStained;

                    float3 tint  = lerp(float3(0.86, 0.91, 0.93), baseTint, 0.55);
                    float  trans = (mat.translucency > 0.01) ? mat.translucency : (isStained ? 0.62 : 0.88);

                    if (albedoTex != RT_INVALID_TEX16) {
                        float4 aSamp = SampleBindlessTex(albedoTex, hitUv, addrU, addrV, glassLod);
                        if (isStained) {
                            tint  = lerp(float3(0.85, 0.88, 0.90), max(aSamp.rgb * baseTint, 0.08), 0.85);
                            trans = clamp(trans, 0.28, 0.90);
                        } else {
                            // Source 2 csgo_glass.vfx's tint alpha only means frost when the surface is rough:
                            //   ch2_window_plastic_01: a~0.75, r~0.39 -> frost~0.75, clearTrans~0.25 (milky fiberglass)
                            //   ch2_sheet_glass_02_trans: a~0.64, r~0.11 -> frost~0.07, clearTrans~0.93 (see-through,
                            //   as the game draws it; counting its alpha as frost turned counter panes opaque)
                            float alphaOp = saturate(aSamp.a);
                            if (!hasExplicitRough) {
                                r = max(r, alphaOp * 0.24);
                            }
                            // A see-through material (translucency near 1) stays mostly clear even
                            // when rough: the game shows what stands behind these panes.
                            float frostWeight = saturate(alphaOp * smoothstep(0.06, 0.28, r)) * (1.0 - 0.6 * saturate(trans));
                            trans = clamp(1.0 - frostWeight, 0.16, 0.94);

                            // Frost/dust surface albedo (energy-conserving <= 0.82; lifts dark teal tint
                            // on dusty booth glass so dust film still scatters readable pale grey-green)
                            float3 dustyTint = saturate(aSamp.rgb * lerp(float3(0.42, 0.48, 0.50), baseTint, 0.60));
                            tint = lerp(float3(0.86, 0.91, 0.93), dustyTint, saturate(frostWeight * 1.4));
                        }
                    } else {
                        trans = clamp(trans, 0.82, 0.94);
                    }

                    // Apply live per-material / glass-class override table
                    if (ovId == RT_INVALID_TEX16) ovId = matClass;
                    if (ovId < RT_MAX_MATERIAL_OVERRIDES) {
                        MaterialOverrideEntry ov = g_matOverrides[ovId];
                        if (ov.albedoTintGain.a > 0.0) {
                            tint = saturate(tint * ov.albedoTintGain.rgb * ov.albedoTintGain.a);
                        }
                        // The table's glass values are dark, mirror-smooth class defaults: only a glass
                        // override someone set may replace what this pane's own material says.
                        bool customGlass = (asuint(ov.glassFoliage.w) & RT_GLASS_OVR_FLAG_CUSTOM) != 0u;
                        if (customGlass) {
                            trans = clamp(ov.glassFoliage.x, 0.05, 0.98);
                            r = ov.glassFoliage.y;
                        } else if (ov.roughMetalPorosity.x > 0.0) {
                            r = r * ov.roughMetalPorosity.x + ov.roughMetalPorosity.y;
                        }
                    }

                    outRough = clamp(r, minRough, maxRough);
                    outTint  = saturate(tint);
                    outTrans = clamp(trans, 0.15, 0.95);
                }
            }
        }
    }

    if (!snapped) {
        // Dynamic / breakable glass not in static 0x60 BLAS: reconstruct pane normal from glassDepth
        float3 depthN;
        if (TryReconstructGlassNormalFromDepth(px, dims, P, V, viewDist, depthN)) {
            outN = depthN;
        }
        // Apply global RT_MAT_CLASS_GLASS override if active
        if (RT_MAT_CLASS_GLASS < RT_MAX_MATERIAL_OVERRIDES) {
            MaterialOverrideEntry ov = g_matOverrides[RT_MAT_CLASS_GLASS];
            if (ov.albedoTintGain.a > 0.0) {
                outTint = saturate(outTint * ov.albedoTintGain.rgb * ov.albedoTintGain.a);
            }
            if ((asuint(ov.glassFoliage.w) & RT_GLASS_OVR_FLAG_CUSTOM) != 0u) {
                outTrans = clamp(ov.glassFoliage.x, 0.05, 0.98);
                outRough = clamp(ov.glassFoliage.y, minRough, maxRough);
            }
        }
    }
}

// ----------------------------------------------------------------------------
// Reflection Hit Shading (WorldLightGrid O(1) + ROUGH_IN_NORMAL_ALPHA + SHaRC)
// ----------------------------------------------------------------------------
float3 ShadeGlassRayHit(uint instId, uint primIdx, float2 bary, float3x4 objToWorld,
                        float3 rayOrigin, float3 rayDir, float rayT, float coneWidth,
                        out bool hitDynamic) {
    hitDynamic = false;
    float3 pos = rayOrigin + rayDir * rayT;
    float3 geoN = -rayDir;
    float3 smoothN = -rayDir;
    float2 uv = float2(0.0, 0.0);
    float3 albedo = float3(0.5, 0.5, 0.5);
    float3 emissive = float3(0.0, 0.0, 0.0);
    float roughness = 0.55;
    float metallic = 0.0;
    float translucency = 0.0;
    uint matFlags = RT_MAT_FLAG_OPAQUE;
    uint matClass = RT_MAT_CLASS_DEFAULT;

    if (instId < g_frame.sceneCounts.x) {
        RayInstanceInfo inst = g_instances[instId];
        hitDynamic = (inst.flags & (RT_INST_FLAG_DYNAMIC_ACTOR | RT_INST_FLAG_SKINNED | RT_INST_FLAG_FP_BODY)) != 0u;
        float triArea = 16.0;
        float blendW = 0.0;
        if (inst.vbSrvIdx != RT_INVALID_INDEX) {
            RayVertex v0, v1, v2;
            FetchHitVertices(inst, primIdx, v0, v1, v2);
            float w0 = 1.0 - bary.x - bary.y;
            float3 p0 = mul(objToWorld, float4(v0.pos, 1.0));
            float3 p1 = mul(objToWorld, float4(v1.pos, 1.0));
            float3 p2 = mul(objToWorld, float4(v2.pos, 1.0));
            float3 ce = cross(p1 - p0, p2 - p0);
            triArea = max(0.5 * length(ce), 1e-4);
            geoN = SafeNormalize(ce, -rayDir);
            if (dot(geoN, rayDir) > 0.0) geoN = -geoN;
            float3 nObj = SafeNormalize(RtUnpackOctNormal(v0.octNormal) * w0
                                      + RtUnpackOctNormal(v1.octNormal) * bary.x
                                      + RtUnpackOctNormal(v2.octNormal) * bary.y, float3(0, 0, 1));
            smoothN = SafeNormalize(mul((float3x3)objToWorld, nObj), geoN);
            if (dot(smoothN, geoN) < 0.0) smoothN = -smoothN;
            uv = v0.uv * w0 + v1.uv * bary.x + v2.uv * bary.y;
            blendW = (RtUnpackRgba8(v0.colorBlend).a * w0
                    + RtUnpackRgba8(v1.colorBlend).a * bary.x
                    + RtUnpackRgba8(v2.colorBlend).a * bary.y);
        }
        float lod = clamp(0.5 * log2(max(coneWidth * coneWidth * 65536.0 / triArea, 1.0)), 0.0, 6.0);

        if ((inst.flags & RT_INST_FLAG_INDEXED) == 0u && hitDynamic && inst.uniformMatId < g_passFlags.w) {
            RtDynMaterialMeta dm = g_dynMatMeta[inst.uniformMatId];
            if ((dm.flags & 1u) != 0u && dm.atlasUvRect.z > 0.0) {
                float2 tileUv = dm.atlasUvRect.xy + frac(uv) * dm.atlasUvRect.zw;
                albedo = g_dynTexAtlas.SampleLevel(g_linearClampSampler, tileUv, min(lod, 3.0)).rgb;
            } else {
                albedo = dm.meanAlbedo;
            }
            roughness = 0.45;
            metallic = 0.05;
        } else {
            uint matId = FetchHitMaterialId(inst, primIdx);
            if (matId < g_frame.sceneCounts.y) {
                RayMaterial mat = g_materials[matId];
                matFlags = RtMatFlags(mat);
                matClass = RtMatClass(mat);
                translucency = mat.translucency;
                uint albedoTex  = RtUnpackLo16(mat.albedo_normalTex);
                uint normalTex  = RtUnpackHi16(mat.albedo_normalTex);
                uint roughTex   = RtUnpackLo16(mat.roughMetal_emissiveTex);
                uint emisTex    = RtUnpackHi16(mat.roughMetal_emissiveTex);
                uint albedo2Tex = RtUnpackLo16(mat.albedo2_overrideIdx);
                uint ovId       = RtUnpackHi16(mat.albedo2_overrideIdx);
                uint addrU = RtMatAddrU(mat);
                uint addrV = RtMatAddrV(mat);
                albedo = mat.albedoTint.rgb;
                if (albedoTex != RT_INVALID_TEX16)
                    albedo *= SampleBindlessTex(albedoTex, uv, addrU, addrV, lod).rgb;
                if ((matFlags & RT_MAT_FLAG_TWO_WAY_BLEND) != 0u && albedo2Tex != RT_INVALID_TEX16)
                    albedo = lerp(albedo, SampleBindlessTex(albedo2Tex, uv, addrU, addrV, lod).rgb, saturate(blendW));
                roughness = clamp(mat.roughnessScale > 0.0 ? mat.roughnessScale : 0.6, 0.04, 1.0);
                metallic = saturate(mat.metallicScale);
                if (roughTex != RT_INVALID_TEX16) {
                    // CS2 g_tRoughness is frequently single-channel BC4 (r,0,0,1): read .r, never .g!
                    float4 rm = SampleBindlessTex(roughTex, uv, addrU, addrV, lod);
                    roughness = clamp(rm.r * (mat.roughnessScale > 0.0 ? mat.roughnessScale : 1.0), 0.04, 1.0);
                } else if ((matFlags & RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA) != 0u && normalTex != RT_INVALID_TEX16) {
                    // Source 2 csgo_environment* packs roughness in normalTex.a
                    float4 nm = SampleBindlessTex(normalTex, uv, addrU, addrV, lod);
                    roughness = clamp(nm.a * (mat.roughnessScale > 0.0 ? mat.roughnessScale : 1.0), 0.04, 1.0);
                }
                emissive = mat.emissiveHdr;
                if (emisTex != RT_INVALID_TEX16 && (matFlags & RT_MAT_FLAG_EMISSIVE) != 0u)
                    emissive *= SampleBindlessTex(emisTex, uv, addrU, addrV, lod).rgb;
                if (ovId == RT_INVALID_TEX16) ovId = matClass;
                if (ovId < RT_MAX_MATERIAL_OVERRIDES) {
                    MaterialOverrideEntry ov = g_matOverrides[ovId];
                    if (ov.albedoTintGain.a > 0.0) {
                        albedo *= ov.albedoTintGain.rgb * ov.albedoTintGain.a;
                    }
                    if (ov.coatAnisoWet.w > 0.0) {
                        emissive *= ov.coatAnisoWet.w;
                    }
                }
            }
            if (!hitDynamic) {
                float cover = RtGroundCoverAt(g_scene, g_weather.groundCover, inst.flags, matFlags, pos, geoN);
                albedo = lerp(albedo, g_weather.groundCover.rgb, cover);
                metallic *= 1.0 - cover;
                emissive *= 1.0 - cover;
                roughness = lerp(roughness, 0.9, cover);
            }
        }
    }

    float3 L = emissive;
    float3 directDiffuse = float3(0.0, 0.0, 0.0);
    float3 diff = albedo * (1.0 - metallic);
    float3 shadowOrig = pos + geoN * 0.25;

    // 1. Direct sun + backlit foliage transmission
    float3 sunDir = SafeNormalize(g_hdri.sunDirAndRadius.xyz, float3(0, 0, 1));
    float3 sunCol = max(g_hdri.sunColorAndSolidAngle.rgb, 0.0);
    float nl = dot(smoothN, sunDir);
    bool transLeaf = ((matFlags & RT_MAT_FLAG_TRANSMISSIVE) != 0u) || (matClass == RT_MAT_CLASS_FOLIAGE_LEAF);
    if ((nl > 0.0 || (transLeaf && translucency > 0.01 && nl < 0.0)) && Luminance(sunCol) > 1e-5) {
        uint sMask = ((g_passFlags.x & RT_GLASS_FLAG_PARTICLE_SHADOWS) != 0u) ? RT_TRACE_WORLD_SHADOW : RT_TRACE_WORLD_SHADOW_NO_FX;
        float3 sVis = TraceShadowVis(shadowOrig, sunDir, 16384.0, sMask);
        if (nl > 0.0) {
            directDiffuse += RT_INV_PI * sunCol * sVis * nl;
            // Subtle clamped GGX sun specular on metallic/glossy reflected hits (zero extra rays!)
            if (metallic > 0.15) {
                float3 Vhit = -rayDir;
                float3 Hsun = SafeNormalize(sunDir + Vhit, smoothN);
                float ndh = saturate(dot(smoothN, Hsun));
                float ndv = max(dot(smoothN, Vhit), 0.05);
                float a2  = max(roughness * roughness, 0.08);
                a2 *= a2;
                float dDen = ndh * ndh * (a2 - 1.0) + 1.0;
                float D = a2 / max(RT_PI * dDen * dDen, 1e-4);
                float3 F0m = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);
                float3 specSun = F0m * min(D * 0.25 / max(ndv, 0.1), 4.0) * sunCol * sVis * nl;
                L += specSun;
            }
        } else {
            L += diff * float3(1.2, 1.12, 0.6) * RT_INV_PI * sunCol * sVis * saturate(-nl) * translucency;
        }
    }

    // 2. O(1) WorldLightGrid local lamps (falls back to linear scan when grid unbound/out-of-bounds)
    // Tracks top-2 local lights and respects g_dispatchMeta.w (maxHitLocalShadows: 0 Perf, 1 Bal, 2 High/Off)
    uint totalLights = g_frame.modeAndFlags.w;
    bool useGrid = ((g_passFlags.x & RT_GLASS_FLAG_WORLD_LIGHT_GRID) != 0u) && (g_worldGridOriginAndSize.w > 1.0);
    uint cellBase = 0u;
    uint loopCount = min(totalLights, 512u);
    if (useGrid) {
        int3 gc = int3(floor((pos - g_worldGridOriginAndSize.xyz) / g_worldGridOriginAndSize.w));
        if (all(gc >= int3(0, 0, 0)) && all(gc < int3(RT_WORLD_GRID_X, RT_WORLD_GRID_Y, RT_WORLD_GRID_Z))) {
            uint cellIdx = (uint(gc.z) * RT_WORLD_GRID_Y + uint(gc.y)) * RT_WORLD_GRID_X + uint(gc.x);
            cellBase = cellIdx * RT_WORLD_CELL_STRIDE;
            loopCount = min(g_worldLightGrid[cellBase], RT_WORLD_CELL_MAX);
        } else {
            useGrid = false;
            loopCount = min(totalLights, 64u);
        }
    }

    int    best0 = -1, best1 = -1;
    float  score0 = 0.0, score1 = 0.0;
    float3 dir0 = float3(0, 0, 1), dir1 = float3(0, 0, 1);
    float  dist0 = 0.0, dist1 = 0.0;
    float  clr0 = 16.0, clr1 = 16.0;
    float3 contrib0 = float3(0, 0, 0), contrib1 = float3(0, 0, 0);

    [loop]
    for (uint iter = 0u; iter < loopCount; ++iter) {
        uint li = useGrid ? g_worldLightGrid[cellBase + 1u + iter] : iter;
        if (li >= totalLights) continue;

        UnifiedLight ul = g_lights[li];
        uint typeAndFlags = asuint(ul.posAndType.w);
        if ((typeAndFlags & RT_LIGHT_FLAG_INDIRECT_ONLY) != 0u) continue;

        uint lType = typeAndFlags & 0xFFu;
        float3 lPos = ul.posAndType.xyz;
        if (lType == RT_LIGHT_TYPE_RECT_AREA || lType == RT_LIGHT_TYPE_EMISSIVE_CARD) {
            float3 lFwd = SafeNormalize(ul.dirAndConeOrW.xyz, float3(0, 0, -1));
            float3 lRight = SafeNormalize(ul.rightAndInnerOrH.xyz, float3(1, 0, 0));
            float3 lUp = cross(lFwd, lRight);
            float3 rel = pos - lPos;
            lPos += lRight * clamp(dot(rel, lRight), -ul.dirAndConeOrW.w, ul.dirAndConeOrW.w)
                  + lUp    * clamp(dot(rel, lUp),    -ul.rightAndInnerOrH.w, ul.rightAndInnerOrH.w);
        }
        float3 toL = lPos - pos;
        float d2 = dot(toL, toL);
        float maxR = max(ul.colorAndRange.w, 1.0);
        if (d2 >= maxR * maxR || d2 < 1e-6) continue;
        float dist = sqrt(d2);
        float3 lDir = toL / dist;
        float ndl = saturate(dot(smoothN, lDir));
        if (ndl <= 0.0) continue;

        float window = RtLightWindow(typeAndFlags, dist, maxR);
        float atten = 0.0;
        float clearance = 16.0;
        if (lType == RT_LIGHT_TYPE_RECT_AREA || lType == RT_LIGHT_TYPE_EMISSIVE_CARD) {
            float facing = dot(-lDir, SafeNormalize(ul.dirAndConeOrW.xyz, float3(0, 0, -1)));
            if ((typeAndFlags & RT_LIGHT_FLAG_TWO_SIDED) != 0u) facing = abs(facing);
            float area = 4.0 * max(ul.dirAndConeOrW.w, 0.5) * max(ul.rightAndInnerOrH.w, 0.5);
            atten = min(area * saturate(facing) / max(d2, 16.0), RT_TWO_PI) * window;
            clearance = 10.0;
        } else {
            float rad = (lType == RT_LIGHT_TYPE_SPOT) ? 8.0 : clamp(ul.dirAndConeOrW.w, 1.0, 256.0);
            float r2 = rad * rad;
            atten = (r2 / max(r2, d2)) * window;
            clearance = max(rad + 8.0, 16.0);
            if (lType == RT_LIGHT_TYPE_SPOT) {
                float cosA = dot(-lDir, SafeNormalize(ul.dirAndConeOrW.xyz, float3(0, 0, -1)));
                atten *= smoothstep(ul.dirAndConeOrW.w, max(ul.rightAndInnerOrH.w, ul.dirAndConeOrW.w + 1e-4), cosA);
            }
        }
        if (atten <= 1e-6) continue;
        float3 c = ul.colorAndRange.rgb * atten * ndl;
        float sc = Luminance(c);
        if (sc > score0) {
            score1 = score0; best1 = best0; dir1 = dir0; dist1 = dist0; clr1 = clr0; contrib1 = contrib0;
            score0 = sc;     best0 = int(li); dir0 = lDir; dist0 = dist; clr0 = clearance; contrib0 = c;
        } else if (sc > score1) {
            score1 = sc; best1 = int(li); dir1 = lDir; dist1 = dist; clr1 = clearance; contrib1 = c;
        }
    }

    uint maxHitLocalShadows = g_dispatchMeta.w;
    if (best0 >= 0 && score0 > 1e-5) {
        uint lf0 = asuint(g_lights[best0].posAndType.w);
        float shadowMaxT0 = dist0 - clr0;
        float3 lVis0 = float3(1.0, 1.0, 1.0);
        if ((lf0 & RT_LIGHT_FLAG_CASTS_SHADOW) != 0u && shadowMaxT0 > 0.25) {
            lVis0 = (maxHitLocalShadows >= 1u)
                  ? TraceShadowVis(shadowOrig, dir0, shadowMaxT0, RT_TRACE_WORLD_SHADOW_NO_FX)
                  : float3(0.55, 0.55, 0.55); // PERF 0-shadow-ray mode: gentle damping prevents wall bleed
        }
        directDiffuse += RT_INV_PI * contrib0 * lVis0;
    }
    if (best1 >= 0 && score1 > 1e-5 && maxHitLocalShadows >= 2u) {
        uint lf1 = asuint(g_lights[best1].posAndType.w);
        float shadowMaxT1 = dist1 - clr1;
        float3 lVis1 = ((lf1 & RT_LIGHT_FLAG_CASTS_SHADOW) != 0u && shadowMaxT1 > 0.25)
                     ? TraceShadowVis(shadowOrig, dir1, shadowMaxT1, RT_TRACE_WORLD_SHADOW_NO_FX)
                     : float3(1.0, 1.0, 1.0);
        directDiffuse += RT_INV_PI * contrib1 * lVis1;
    }

    // 3. SHaRC multi-bounce indirect radiance (strictly indoor-safe on misses!)
    bool sharcHit = false;
    float4 sharc = QuerySharcRadianceCache(pos, smoothN, geoN, sharcHit);
    if (!sharcHit && geoN.z > -0.30) {
        float3 skyProbeDir = SafeNormalize(geoN * 0.45 + float3(0.0, 0.0, 0.90), geoN);
        if (TraceSkyVisibilityFast(shadowOrig, skyProbeDir) > 0.5) {
            sharc.rgb = EvaluateEnvDiffuseSH9(smoothN) * (0.75 * RT_INV_PI);
        }
    }
    // The cache already holds this spot's sun and lamp light: see EvaluateHitLighting in RtReflections.hlsl.
    L += diff * (sharcHit ? max(directDiffuse, sharc.rgb) : directDiffuse + sharc.rgb);
    if (metallic > 0.15) {
        // Metallic ambient reflection floor from SHaRC/env so dark metals don't turn black in glass
        L += albedo * metallic * sharc.rgb * 0.65;
    }
    return max(L, 0.0);
}

// ----------------------------------------------------------------------------
// Stage 0: Sparse Glass Surface Recovery + Adaptive 1-2 SPP DXR Trace
// ----------------------------------------------------------------------------
void ExecuteGlassStageTrace(uint2 uPx, int2 px, uint2 dims) {
    float gd = g_glassDepth.Load(int3(px, 0));
    float od = g_opaqueDepth.Load(int3(px, 0));
    if (!IsGlassInFrontOfOpaque(gd, od)) return;

    float2 uv = (float2(px) + 0.5) / float2(dims);
    float3 P = ReconstructWorldPos(uv, gd);
    float3 viewVec = g_frame.cameraPosAndTime.xyz - P;
    float  viewDist = max(length(viewVec), 1e-3);
    float3 V = viewVec / viewDist;

    float3 N;
    float  r_glass;
    float3 glassTint;
    float  transmittance;
    bool   isStained;
    ResolveGlassSurface(px, dims, P, V, viewDist, N, r_glass, glassTint, transmittance, isStained);

    float thickness = max(g_glassParams.y, 0.25);
    uint quality = g_frame.modeAndFlags.x;
    bool isOffline = (quality == RT_QUALITY_OFFLINE);

    // Adaptive SPP: 2 stratified samples on rough/dirty glass (>=Balanced), 1 SPP on clean mirror / Perf
    uint spp = 1u;
    if (isOffline) {
        spp = clamp(g_dispatchMeta.x, 1u, 8u);
    } else if (quality >= RT_QUALITY_BALANCED && r_glass > 0.08) {
        spp = 2u;
    }

    float3 T, B;
    BuildOrthonormalBasis(N, T, B);
    float3 V_local = float3(dot(V, T), dot(V, B), max(dot(V, N), 1e-4));
    float alpha = max(0.0025, r_glass * r_glass);

    // Roughness-adaptive VNDF lobe trim (unbiased 0 on mirror/offline; trims grazing tail on frosted glass)
    float baseTrim = saturate(g_roughnessParams.z > 0.0 ? g_roughnessParams.z : 0.24);
    float trim = isOffline ? 0.0 : lerp(0.0, max(baseTrim, 0.32), saturate((r_glass - 0.06) / 0.34));
    float3 origin = P + N * max(0.15, viewDist * 0.0008) + V * max(0.05, viewDist * 0.0004);

    float3 reflSum = float3(0.0, 0.0, 0.0);
    float  hitDistSum = 0.0;
    bool   anyDynamicHit = false;
    bool   pastPane = (g_passFlags.x & RT_GLASS_FLAG_ALLOW_GLASS_BOUNCE) != 0u;
    uint   traceMask = pastPane ? RT_TRACE_REFLECTION_OPAQUE : RT_TRACE_REFLECTION_GLASS0;

    [loop]
    for (uint s = 0u; s < spp; ++s) {
        float2 rnd = SpatioTemporalSample2D(uPx, g_frame.renderDims.z, g_frame.renderDims.w * spp + s, 211u);
        if (spp > 1u && !isOffline) {
            // Azimuthal stratification across the 2 samples reduces single-frame lobe variance
            rnd.x = frac((rnd.x + float(s)) / float(spp));
        }
        float3 H_loc = SampleGGXVNDF(V_local, alpha, rnd, trim);
        float3 H = SafeNormalize(T * H_loc.x + B * H_loc.y + N * H_loc.z, N);
        float3 L = reflect(-V, H);
        if (dot(L, N) <= 0.002) L = SafeNormalize(reflect(-V, N), N);

        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = L;
        ray.TMin = pastPane ? max(thickness * 1.5, 2.0) : max(0.1, viewDist * 0.0004);
        ray.TMax = g_roughnessParams.w;

        RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
        q.TraceRayInline(g_scene, RAY_FLAG_NONE, traceMask, ray);
        while (q.Proceed()) {
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
                if (EvaluateCutoutOpacity(q.CandidateInstanceID(), q.CandidatePrimitiveIndex(),
                                          q.CandidateTriangleBarycentrics(), q.CandidateTriangleRayT())) {
                    q.CommitNonOpaqueTriangleHit();
                }
            }
        }

        // Push-through guard for thin back-facing coplanar frames
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT &&
            q.CommittedRayT() < 2.5 && !q.CommittedTriangleFrontFace()) {
            ray.Origin = origin + L * (q.CommittedRayT() + 0.35);
            ray.TMin   = 0.10;
            q.TraceRayInline(g_scene, RAY_FLAG_NONE, traceMask, ray);
            while (q.Proceed()) {
                if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
                    if (EvaluateCutoutOpacity(q.CandidateInstanceID(), q.CandidatePrimitiveIndex(),
                                              q.CandidateTriangleBarycentrics(), q.CandidateTriangleRayT())) {
                        q.CommitNonOpaqueTriangleHit();
                    }
                }
            }
        }

        float3 sampleRad;
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            float hitT = q.CommittedRayT();
            hitDistSum += hitT;
            float coneW = hitT * max(g_sharcExtra.x, 2.0 * tan(min(alpha * 1.25, 1.3)));
            bool dynHit = false;
            sampleRad = ShadeGlassRayHit(q.CommittedInstanceID(), q.CommittedPrimitiveIndex(),
                                         q.CommittedTriangleBarycentrics(), q.CommittedObjectToWorld3x4(),
                                         origin, L, hitT, coneW, dynHit);
            anyDynamicHit = anyDynamicHit || dynHit;
        } else {
            hitDistSum += g_roughnessParams.w;
            sampleRad = SampleHdriMiss(L, r_glass, true);
        }
        reflSum += SoftClampGlassFirefly(sampleRad, r_glass, isOffline);
    }

    float3 L_refl = (reflSum / float(spp)) * (1.0 / max(1.0 - trim * 0.45, 0.55)) * max(g_glassParams.w, 0.0);
    L_refl = SoftClampGlassFirefly(L_refl, r_glass, isOffline);
    float avgHitDist = hitDistSum / float(spp);

    // Sun on a frosted pane, front or back. Stored per pixel so the composite can average it with its
    // neighbours: this pass runs after the denoiser, and one yes/no ray per pixel left ragged edges.
    bool sunlit = false;
    if (!isStained && transmittance < 0.95 && Luminance(g_hdri.sunColorAndSolidAngle.rgb) > 1e-5) {
        float3 sunDir = SafeNormalize(g_hdri.sunDirAndRadius.xyz, float3(0, 0, 1));
        uint sunMask = ((g_passFlags.x & RT_GLASS_FLAG_PARTICLE_SHADOWS) != 0u)
                     ? RT_TRACE_WORLD_SHADOW : RT_TRACE_WORLD_SHADOW_NO_FX;
        float nl = dot(N, sunDir);
        if (abs(nl) > 0.02) {
            float3 sunOrigin = (nl > 0.0) ? (P + N * 0.5) : (P - N * max(thickness, 1.5));
            sunlit = Luminance(TraceShadowVis(sunOrigin, sunDir, 16384.0, sunMask)) > 0.5;
        }
    }

    // Store Stage 0 sparse outputs (consumed by Stage 1 TemporalReuse & Stage 2 BilateralComposite):
    // u0.rgb = exact recovered glassTint / frostAlbedo, u0.a = clearTransmittance (0 noisy diffuse rays!)
    g_outGlassMetaTint[px]   = float4(saturate(glassTint), saturate(transmittance));
    g_outGlassRadHitDist[px] = float4(min(L_refl, 65000.0), clamp(avgHitDist, 0.0, 65000.0));
    g_outGlassNormRough[px]  = NRD_PackGlassNormalAndRoughness(N, r_glass);
    g_outGlassValidMask[px]  = RT_SPEC_MASK_GLASS
                             | (anyDynamicHit ? RT_SPEC_MASK_DYNAMIC_HIT : 0u)
                             | (isStained ? RT_GLASS_MASK_STAINED : 0u)
                             | (sunlit ? RT_GLASS_MASK_SUNLIT : 0u);
}

// ----------------------------------------------------------------------------
// Stage 1: Glass-Isolated Firefly Despeckle + Dual-Motion Coplanar Temporal Reuse
// ----------------------------------------------------------------------------
bool SampleValidatedGlassHistory(float2 reprojUv, uint2 dims, float3 P, float3 N,
                                 float r_glass, float viewDist, bool virtualMode,
                                 out float3 outHistRefl, out float outHistLen) {
    outHistRefl = float3(0.0, 0.0, 0.0);
    outHistLen  = 0.0;
    if (any(reprojUv <= 0.0) || any(reprojUv >= 1.0)) return false;

    float2 f = reprojUv * float2(dims) - 0.5;
    int2   p0 = int2(floor(f));
    float2 fracF = frac(f);
    float2 invDims = 1.0 / float2(dims);

    float planeTol = max(viewDist * (virtualMode ? 0.04 : 0.03), virtualMode ? 6.0 : 4.0);
    float posTolSq = max(viewDist * 0.09, 14.0);
    posTolSq *= posTolSq;

    float3 histSum = float3(0.0, 0.0, 0.0);
    float  lenSum  = 0.0;
    float  wSum    = 0.0;

    static const int2 kBilin[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };
    float bWeights[4] = {
        (1.0 - fracF.x) * (1.0 - fracF.y),
        fracF.x         * (1.0 - fracF.y),
        (1.0 - fracF.x) * fracF.y,
        fracF.x         * fracF.y
    };

    [unroll]
    for (uint i = 0u; i < 4u; ++i) {
        int2 cp = p0 + kBilin[i];
        if (cp.x < 0 || cp.y < 0 || cp.x >= int(dims.x) || cp.y >= int(dims.y)) continue;

        float4 prevNr = g_prevGlassNormRough.Load(int3(cp, 0));
        float3 prevN;
        float  prevR;
        bool   prevIsGlass;
        NRD_UnpackGlassNormalAndRoughness(prevNr, prevN, prevR, prevIsGlass);
        if (!prevIsGlass) continue;
        if (dot(N, prevN) < 0.85) continue;
        if (abs(r_glass - prevR) > 0.14) continue;

        float prevGd = g_prevGlassDepth.Load(int3(cp, 0));
        if (IsSkyDepth(prevGd)) continue;
        float2 cpUv = (float2(cp) + 0.5) * invDims;
        float3 prevP = ReconstructPrevWorldPos(cpUv, prevGd);
        float3 dp = prevP - P;
        // Coplanar pane check accepts parallax slide along the SAME flat window while rejecting
        // different panes/depths; surface mode also checks 3D proximity to reject distant coplanar walls.
        if (abs(dot(dp, N)) > planeTol) continue;
        if (!virtualMode && dot(dp, dp) > posTolSq) continue;

        float4 prevHist = g_prevGlassHist.Load(int3(cp, 0));
        if (!all(isfinite(prevHist)) || prevHist.a <= 0.0) continue;

        float w = bWeights[i];
        histSum += max(prevHist.rgb, 0.0) * w;
        lenSum  += prevHist.a * w;
        wSum    += w;
    }

    if (wSum < 0.05) return false;
    outHistRefl = histSum / wSum;
    outHistLen  = lenSum / wSum;
    return true;
}

void ExecuteGlassStageTemporal(int2 px, uint2 dims) {
    uint validMask = g_outGlassValidMask[px];
    if ((validMask & RT_SPEC_MASK_GLASS) == 0u) return;

    float4 rawRadHit = g_outGlassRadHitDist[px];
    float3 rawRefl   = max(rawRadHit.rgb, 0.0);
    float  hitDist   = max(rawRadHit.a, 0.0);
    bool   isDynHit  = (validMask & RT_SPEC_MASK_DYNAMIC_HIT) != 0u;

    float3 N;
    float  r_glass;
    bool   validNr;
    NRD_UnpackGlassNormalAndRoughness(g_outGlassNormRough[px], N, r_glass, validNr);

    bool isOffline = (g_frame.modeAndFlags.x == RT_QUALITY_OFFLINE);
    if (isOffline) {
        g_outCurrGlassHist[px] = float4(min(rawRefl, 65000.0), 1.0);
        return;
    }

    // 1. Glass-isolated 3x3 neighborhood stats (despeckle + YCoCg moments + hitDist coherence)
    float3 nbM1 = float3(0.0, 0.0, 0.0);
    float3 nbM2 = float3(0.0, 0.0, 0.0);
    float  nbLumSum  = 0.0;
    float  nbLumMax1 = 0.0;
    float  nbLumMax2 = 0.0;
    uint   nbCount   = 0u;
    float  hdSum     = hitDist;
    float  hdSqSum   = hitDist * hitDist;
    uint   hdCount   = 1u;

    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            int2 qp = px + int2(dx, dy);
            if (qp.x < 0 || qp.y < 0 || qp.x >= int(dims.x) || qp.y >= int(dims.y)) continue;
            if ((g_outGlassValidMask[qp] & RT_SPEC_MASK_GLASS) == 0u) continue;

            float3 qN;
            float  qR;
            bool   qValid;
            NRD_UnpackGlassNormalAndRoughness(g_outGlassNormRough[qp], qN, qR, qValid);
            if (!qValid || dot(N, qN) < 0.78) continue;

            float4 qRadHit = g_outGlassRadHitDist[qp];
            float3 qCol    = max(qRadHit.rgb, 0.0);
            float  qLum    = Luminance(qCol);
            float3 qY      = RgbToYCoCg(qCol);

            nbM1 += qY;
            nbM2 += qY * qY;
            nbLumSum += qLum;
            if (qLum > nbLumMax1) {
                nbLumMax2 = nbLumMax1;
                nbLumMax1 = qLum;
            } else if (qLum > nbLumMax2) {
                nbLumMax2 = qLum;
            }
            nbCount += 1u;

            float qHd = max(qRadHit.a, 0.0);
            hdSum   += qHd;
            hdSqSum += qHd * qHd;
            hdCount += 1u;
        }
    }

    // 2. Conservative 3x3 trimmed firefly despeckler on rawRefl (even on low-roughness panes!)
    if (nbCount >= 3u) {
        float nbMeanLum = nbLumSum / float(nbCount);
        float roughT = saturate((r_glass - 0.05) / 0.18);
        float refPeak = lerp(nbLumMax1, nbLumMax2, roughT);
        float capLum = (r_glass < 0.05)
                     ? (max(nbLumMax1 * 1.5, nbMeanLum * 4.0) + 0.35)
                     : (max(refPeak * 1.35, nbMeanLum * 2.4) + 0.12);
        float rawLum = Luminance(rawRefl);
        if (rawLum > capLum && rawLum > 1e-5) {
            rawRefl *= (capLum / rawLum);
        }
    }

    // Include despeckled center in 3x3 YCoCg moments for variance clamp
    float3 centerY = RgbToYCoCg(rawRefl);
    float  invN = 1.0 / float(nbCount + 1u);
    float3 mu    = (nbM1 + centerY) * invN;
    float3 varY  = max((nbM2 + centerY * centerY) * invN - mu * mu, 0.0);
    float3 sigma = sqrt(varY);

    float hdMean = hdSum / float(hdCount);
    float hdStd  = sqrt(max(hdSqSum / float(hdCount) - hdMean * hdMean, 0.0));
    float hitCoherence = saturate(1.0 - hdStd / max(hdMean * 0.5 + 16.0, 16.0));

    // 3. Dual-Motion Reprojection (Virtual Reflection Parallax + Automatic Surface Fallback)
    bool hasPrevHist = (g_dispatchMeta.z & 1u) != 0u;
    bool cameraCut   = (g_frame.modeAndFlags.z & (RT_DIRTY_CAMERA_CUT | RT_DIRTY_REFLECTION_RESET)) != 0u;
    bool lightDirty  = (g_frame.modeAndFlags.z & (RT_DIRTY_SUN | RT_DIRTY_LIGHTS | RT_DIRTY_SKY_TRANSFORM | RT_DIRTY_MAT_OVERRIDE)) != 0u;

    float3 accumRefl  = rawRefl;
    float  newHistLen = 1.0;

    if (hasPrevHist && !cameraCut) {
        float  gd = g_glassDepth.Load(int3(px, 0));
        float2 uv = (float2(px) + 0.5) / float2(dims);
        float3 P = ReconstructWorldPos(uv, gd);
        float3 viewVec = g_frame.cameraPosAndTime.xyz - P;
        float  viewDist = max(length(viewVec), 1e-3);
        float3 V = viewVec / viewDist;

        // Analytic static surface MV (never depends on empty g_glassMotionVec!)
        float4 prevSurfClip = mul(g_frame.prevViewProj, float4(P, 1.0));
        bool   surfValid = (prevSurfClip.w > 1e-4);
        float2 surfUv = (prevSurfClip.xy / max(abs(prevSurfClip.w), 1e-6)) * float2(0.5, -0.5) + 0.5;

        // Virtual reflection parallax MV (P_virt = P - V * hitDist)
        float  effHitDist = min(hitDist, 4096.0);
        float3 P_virt = P - V * effHitDist;
        float4 prevVirtClip = mul(g_frame.prevViewProj, float4(P_virt, 1.0));
        bool   virtValid = (!isDynHit && prevVirtClip.w > 1e-4 && effHitDist > 2.0);
        float2 virtUv = (prevVirtClip.xy / max(abs(prevVirtClip.w), 1e-6)) * float2(0.5, -0.5) + 0.5;

        float virtW = virtValid ? (exp(-r_glass * 10.0) * hitCoherence) : 0.0;
        bool  tryVirt = (virtW > 0.05) && surfValid;
        float2 candUv = tryVirt ? lerp(surfUv, virtUv, virtW) : surfUv;

        float3 histRefl = float3(0.0, 0.0, 0.0);
        float  prevLen  = 0.0;
        bool   gotHist  = false;

        if (tryVirt) {
            gotHist = SampleValidatedGlassHistory(candUv, dims, P, N, r_glass, viewDist, true, histRefl, prevLen);
            if (!gotHist) {
                // Automatic surface-MV fallback when virtual parallax overshoots a window frame edge!
                gotHist = SampleValidatedGlassHistory(surfUv, dims, P, N, r_glass, viewDist, false, histRefl, prevLen);
            }
        } else if (surfValid) {
            gotHist = SampleValidatedGlassHistory(surfUv, dims, P, N, r_glass, viewDist, false, histRefl, prevLen);
        }

        if (gotHist) {
            // 4. Glass-isolated YCoCg variance clamp (prevents ghosting without stalling convergence)
            float gamma = isDynHit ? 1.25 : lerp(1.65, 2.65, saturate(r_glass / 0.25));
            if (nbCount <= 2u) gamma += 0.75; // Don't crush 1-2px glass slivers
            // A frosted pane averages a very wide lobe: its 2 rays either hit a bright window or miss
            // it, so this frame's neighbours say nothing about the right value. Clamping the history to
            // them put the noise back every frame and the pane flickered.
            float frosted = isDynHit ? 0.0 : smoothstep(0.16, 0.30, r_glass);
            gamma = lerp(gamma, 64.0, frosted);
            float3 sigPad = max(sigma, float3(0.025, 0.015, 0.015));
            float3 histY = RgbToYCoCg(histRefl);
            float3 clampedHist = max(YCoCgToRgb(clamp(histY, mu - gamma * sigPad, mu + gamma * sigPad)), 0.0);

            if (lightDirty) {
                prevLen = min(prevLen, 2.0);
            }
            float maxHist = isDynHit ? 5.0 : lerp(lerp(12.0, 24.0, saturate(r_glass / 0.35)), 96.0, frosted);
            newHistLen = min(prevLen + 1.0, maxHist);
            float alpha = max(1.0 / max(newHistLen, 1.0), isDynHit ? 0.20 : lerp(0.04, 0.01, frosted));
            accumRefl = lerp(clampedHist, rawRefl, alpha);
        }
    }

    if (!all(isfinite(accumRefl))) {
        accumRefl = rawRefl;
        newHistLen = 1.0;
    }
    g_outCurrGlassHist[px] = float4(min(max(accumRefl, 0.0), 65000.0), newHistLen);
}

// ----------------------------------------------------------------------------
// Stage 2: Coplanar Edge-Stopping Bilateral Filter + Thin-Slab Composite
// ----------------------------------------------------------------------------
void ExecuteGlassStageBilateralComposite(int2 px, uint2 dims) {
    uint validMask = g_outGlassValidMask[px];
    if ((validMask & RT_SPEC_MASK_GLASS) == 0u) return;

    float  gd = g_glassDepth.Load(int3(px, 0));
    float2 invDims = 1.0 / float2(dims);
    float2 uv = (float2(px) + 0.5) * invDims;
    float3 P = ReconstructWorldPos(uv, gd);
    float3 viewVec = g_frame.cameraPosAndTime.xyz - P;
    float  viewDist = max(length(viewVec), 1e-3);
    float3 V = viewVec / viewDist;

    float3 N;
    float  r_glass;
    bool   validNr;
    NRD_UnpackGlassNormalAndRoughness(g_outGlassNormRough[px], N, r_glass, validNr);

    float4 currHist   = g_outCurrGlassHist[px];
    float3 centerRefl = max(currHist.rgb, 0.0);
    float  histLen    = max(currHist.a, 1.0);

    float4 metaTint     = g_outGlassMetaTint[px];
    bool   isStained    = (validMask & RT_GLASS_MASK_STAINED) != 0u;
    float  clearTrans   = clamp(metaTint.a, 0.15, 0.98);
    float  frostOpacity = isStained ? 0.0 : saturate(1.0 - clearTrans);
    float3 glassTint    = saturate(metaTint.rgb);

    bool isOffline    = (g_frame.modeAndFlags.x == RT_QUALITY_OFFLINE);
    bool skipReflBlur = isOffline || (r_glass < 0.035 && histLen >= 3.0);

    float3 filteredRefl = centerRefl;

    // Mirror fast-path skips spatial filter completely on clean converged glass (r < 0.035 && hist >= 3)
    if (!skipReflBlur) {
        float roughT = saturate((r_glass - 0.03) / 0.35);
        float convT  = saturate((histLen - 1.0) / 6.0);
        float planeTol = max(viewDist * 0.025, 3.0);
        float maxDistSq = max(viewDist * 0.24, 28.0);
        maxDistSq *= maxDistSq;
        float nExp = lerp(48.0, 10.0, roughT);

        // Pre-pass 3x3 glass-isolated mean/variance luma: eliminates dark-pixel salt-and-pepper lockout!
        float centerLum = Luminance(centerRefl);
        float lSum = centerLum;
        float lSqSum = centerLum * centerLum;
        float lCnt = 1.0;

        [unroll]
        for (int py = -1; py <= 1; ++py) {
            [unroll]
            for (int pxo = -1; pxo <= 1; ++pxo) {
                if (pxo == 0 && py == 0) continue;
                int2 qp = px + int2(pxo, py);
                if (qp.x < 0 || qp.y < 0 || qp.x >= int(dims.x) || qp.y >= int(dims.y)) continue;
                if ((g_outGlassValidMask[qp] & RT_SPEC_MASK_GLASS) == 0u) continue;
                float3 qN; float qR; bool qV;
                NRD_UnpackGlassNormalAndRoughness(g_outGlassNormRough[qp], qN, qR, qV);
                if (!qV || dot(N, qN) < 0.78) continue;
                float ql = Luminance(max(g_outCurrGlassHist[qp].rgb, 0.0));
                lSum   += ql;
                lSqSum += ql * ql;
                lCnt   += 1.0;
            }
        }
        float localMeanLum = lSum / lCnt;
        float localVarLum  = max(lSqSum / lCnt - localMeanLum * localMeanLum, 0.0);

        // Progressive luminance edge-stop relaxation for rough/frosted glass:
        // On crisp glass (r < 0.07), tight wL preserves mirror detail; on frosted fiberglass (r >= 0.20),
        // neighboring coplanar pixels share a wide GGX cone, so luminance deltas are Monte-Carlo static!
        float lumaRelax     = smoothstep(0.07, 0.20, r_glass);
        float refLum        = lerp(localMeanLum, centerLum, convT * 0.75);
        float baseLumaScale = lerp(0.85, 3.0, max(roughT, 1.0 - convT));
        float sigmaL        = max(max(centerLum, localMeanLum) * baseLumaScale + sqrt(localVarLum) * 1.5, 0.20);
        float sigmaS        = lerp(0.95, 2.65, max(roughT, 1.0 - convT));
        float invTwoSigmaS2 = 0.5 / (sigmaS * sigmaS);

        float centerW  = lerp(0.65, 1.0, convT);
        float3 sumRefl = centerRefl * centerW;
        float  sumW    = centerW;

        // Core 5x5 coplanar edge-stopping bilateral filter
        [loop]
        for (int dy = -2; dy <= 2; ++dy) {
            [loop]
            for (int dx = -2; dx <= 2; ++dx) {
                if (dx == 0 && dy == 0) continue;
                int2 qp = px + int2(dx, dy);
                if (qp.x < 0 || qp.y < 0 || qp.x >= int(dims.x) || qp.y >= int(dims.y)) continue;
                if ((g_outGlassValidMask[qp] & RT_SPEC_MASK_GLASS) == 0u) continue;

                float3 qN; float qR; bool qV;
                NRD_UnpackGlassNormalAndRoughness(g_outGlassNormRough[qp], qN, qR, qV);
                if (!qV) continue;

                float wN = pow(saturate(dot(N, qN)), nExp);
                if (wN < 1e-3) continue;

                float qGd = g_glassDepth.Load(int3(qp, 0));
                if (IsSkyDepth(qGd)) continue;
                float3 qP = ReconstructWorldPos((float2(qp) + 0.5) * invDims, qGd);
                float3 dp = qP - P;
                if (dot(dp, dp) > maxDistSq) continue;

                float wP   = exp(-abs(dot(dp, N)) / planeTol);
                float wS   = exp(-float(dx * dx + dy * dy) * invTwoSigmaS2);
                float wR   = exp(-abs(r_glass - qR) / 0.10);
                float3 qCol = max(g_outCurrGlassHist[qp].rgb, 0.0);
                float qLum  = Luminance(qCol);
                float wL    = lerp(exp(-abs(qLum - refLum) / sigmaL), 1.0, lumaRelax);

                float w = wS * wN * wP * wR * wL;
                sumRefl += qCol * w;
                sumW    += w;
            }
        }

        // Dilated 8-tap ring (stride 3px => effective 7x7 support) for rough or unconverged glass
        if (r_glass > 0.09 || histLen < 2.5) {
            static const int2 kDilated3[8] = {
                int2(-3,  0), int2( 3,  0), int2( 0, -3), int2( 0,  3),
                int2(-3, -3), int2( 3, -3), int2(-3,  3), int2( 3,  3)
            };
            float dilSigmaS = sigmaS * 1.45;
            float invTwoDilS2 = 0.5 / (dilSigmaS * dilSigmaS);
            [loop]
            for (uint k = 0u; k < 8u; ++k) {
                int2 off = kDilated3[k];
                int2 qp = px + off;
                if (qp.x < 0 || qp.y < 0 || qp.x >= int(dims.x) || qp.y >= int(dims.y)) continue;
                if ((g_outGlassValidMask[qp] & RT_SPEC_MASK_GLASS) == 0u) continue;

                float3 qN; float qR; bool qV;
                NRD_UnpackGlassNormalAndRoughness(g_outGlassNormRough[qp], qN, qR, qV);
                if (!qV) continue;

                float wN = pow(saturate(dot(N, qN)), nExp);
                if (wN < 1e-3) continue;

                float qGd = g_glassDepth.Load(int3(qp, 0));
                if (IsSkyDepth(qGd)) continue;
                float3 qP = ReconstructWorldPos((float2(qp) + 0.5) * invDims, qGd);
                float3 dp = qP - P;
                if (dot(dp, dp) > maxDistSq) continue;

                float wP   = exp(-abs(dot(dp, N)) / planeTol);
                float wS   = exp(-float(off.x * off.x + off.y * off.y) * invTwoDilS2);
                float wR   = exp(-abs(r_glass - qR) / 0.10);
                float3 qCol = max(g_outCurrGlassHist[qp].rgb, 0.0);
                float qLum  = Luminance(qCol);
                float wL    = lerp(exp(-abs(qLum - refLum) / sigmaL), 1.0, lumaRelax);

                float w = wS * wN * wP * wR * wL;
                sumRefl += qCol * w;
                sumW    += w;
            }
        }

        // Outer 8-tap ring (stride 5px => effective 11x11 coplanar support) for heavy frosted fiberglass
        if (r_glass > 0.22) {
            static const int2 kDilated5[8] = {
                int2(-5,  0), int2( 5,  0), int2( 0, -5), int2( 0,  5),
                int2(-5, -5), int2( 5, -5), int2(-5,  5), int2( 5,  5)
            };
            float dil5SigmaS = sigmaS * 2.15;
            float invTwoDil5S2 = 0.5 / (dil5SigmaS * dil5SigmaS);
            [loop]
            for (uint k5 = 0u; k5 < 8u; ++k5) {
                int2 off = kDilated5[k5];
                int2 qp = px + off;
                if (qp.x < 0 || qp.y < 0 || qp.x >= int(dims.x) || qp.y >= int(dims.y)) continue;
                if ((g_outGlassValidMask[qp] & RT_SPEC_MASK_GLASS) == 0u) continue;

                float3 qN; float qR; bool qV;
                NRD_UnpackGlassNormalAndRoughness(g_outGlassNormRough[qp], qN, qR, qV);
                if (!qV) continue;

                float wN = pow(saturate(dot(N, qN)), nExp);
                if (wN < 1e-3) continue;

                float qGd = g_glassDepth.Load(int3(qp, 0));
                if (IsSkyDepth(qGd)) continue;
                float3 qP = ReconstructWorldPos((float2(qp) + 0.5) * invDims, qGd);
                float3 dp = qP - P;
                if (dot(dp, dp) > maxDistSq) continue;

                float wP   = exp(-abs(dot(dp, N)) / planeTol);
                float wS   = exp(-float(off.x * off.x + off.y * off.y) * invTwoDil5S2);
                float wR   = exp(-abs(r_glass - qR) / 0.12);
                float3 qCol = max(g_outCurrGlassHist[qp].rgb, 0.0);
                float qLum  = Luminance(qCol);
                float wL    = lerp(exp(-abs(qLum - refLum) / sigmaL), 1.0, lumaRelax);

                float w = wS * wN * wP * wR * wL;
                sumRefl += qCol * w;
                sumW    += w;
            }
        }

        if (sumW > 1e-5) {
            filteredRefl = sumRefl / sumW;
        }
    }

    if (!all(isfinite(filteredRefl))) filteredRefl = centerRefl;
    filteredRefl = min(max(filteredRefl, 0.0), 65000.0);

    // Update u1 with denoised L_refl (preserving worldHitDist in .a) for debug views / downstream readers
    float worldHitDist = g_outGlassRadHitDist[px].a;
    g_outGlassRadHitDist[px] = float4(filteredRefl, worldHitDist);

    // Composite onto Stage D / Froxel linear HDR scene buffer
    if ((g_passFlags.x & RT_GLASS_FLAG_DIRECT_COMPOSITE) != 0u) {
        // 1. Thin-Slab Refraction (IOR = 1.52) over UNFOGGED litOpaqueHdr
        //    with depth-guarded 5-tap frosted blur for milky/frosted glass (r > 0.08)!
        float ior = max(g_glassParams.x, 1.01);
        float thickness = max(g_glassParams.y, 0.25);
        float3 I = -V;
        float3 T_dir = refract(I, N, 1.0 / ior);
        if (dot(T_dir, T_dir) < 1e-6) T_dir = I;
        float3 P_refract = P + (T_dir - I) * thickness;
        float4 refClip = mul(g_frame.viewProj, float4(P_refract, 1.0));
        float2 refUv = uv;
        if (refClip.w > 1e-4) {
            float2 candUv = (refClip.xy / refClip.w) * float2(0.5, -0.5) + 0.5;
            if (all(candUv >= 0.0) && all(candUv <= 1.0)) {
                int2 candPx = clamp(int2(candUv * float2(dims)), int2(0, 0), int2(dims) - 1);
                float candOpaqueD = g_opaqueDepth.Load(int3(candPx, 0));
                if (IsGlassInFrontOfOpaque(gd, candOpaqueD)) {
                    refUv = candUv;
                }
            }
        }
        float3 behindHdr = max(g_litOpaqueHdr.SampleLevel(g_linearClampSampler, refUv, 0.0).rgb, 0.0);
        float3 behindFrosted = behindHdr;
        float frostBlurPx = lerp(0.0, 6.0, smoothstep(0.08, 0.38, r_glass));
        if (frostBlurPx > 0.5) {
            static const float2 kBlurTap[4] = {
                float2(-1.0, -0.5), float2( 1.0,  0.5),
                float2( 0.5, -1.0), float2(-0.5,  1.0)
            };
            float3 bSum = behindHdr;
            float  bW   = 1.0;
            [unroll]
            for (uint bi = 0u; bi < 4u; ++bi) {
                float2 bUv = saturate(refUv + kBlurTap[bi] * frostBlurPx * invDims);
                int2   bPx = clamp(int2(bUv * float2(dims)), int2(0, 0), int2(dims) - 1);
                float  bOpD = g_opaqueDepth.Load(int3(bPx, 0));
                if (IsGlassInFrontOfOpaque(gd, bOpD)) {
                    bSum += max(g_litOpaqueHdr.SampleLevel(g_linearClampSampler, bUv, 0.0).rgb, 0.0);
                    bW   += 1.0;
                }
            }
            behindFrosted = bSum / bW;
        }

        // 2. Roughness & Frost-Aware Dielectric Fresnel + 0-Ray Silky-Smooth Translucent Frost Body
        float glassF0 = clamp(g_weather.glassViewmodel.x > 0.0 ? g_weather.glassViewmodel.x : g_glassParams.z, 0.03, 0.16);
        float3 F_glass = FresnelSchlickRough(float3(glassF0, glassF0, glassF0), saturate(dot(N, V)), r_glass);
        // Heavy milky frost/fiberglass diffuses mirror glare broadly into its diffuse body lobe
        float frostSpecDamp = lerp(1.0, 0.16, frostOpacity * smoothstep(0.14, 0.38, r_glass));
        F_glass *= frostSpecDamp;

        float3 clearTint = isStained ? glassTint : float3(0.88, 0.92, 0.94);
        float3 L_body;
        if (isStained || frostOpacity <= 0.05) {
            // Clean architectural glass or stained glass: crisp refraction + subtle surface dust
            float3 dustDiff = (filteredRefl * 0.25 + behindHdr * 0.15) * clearTint * (max(g_sharcExtra.y, 0.0) * r_glass);
            L_body = behindFrosted * clearTint * clearTrans + dustDiff;
        } else {
            // 100% noise-free, 0-stochastic-ray diffuse frost illumination (zero bubble-wrap dots on Frame 0!):
            //   1) Softly compressed denoised room reflection (prevents doorway cutouts from stamping into frost)
            //   2) Indoor/outdoor-aware smooth EnvDiffuseSH9 hemisphere ambient
            //   3) Deterministic front + backlit direct sunlight & O(1) WorldLightGrid local lamps
            //   4) Soft backlit optical forward-scattering from depth-blurred behindFrosted
            float reflLum   = Luminance(filteredRefl);
            float compLum   = 0.55 * reflLum / (reflLum + 0.55);
            float3 reflSoft = (reflLum > 1e-5) ? (filteredRefl * (compLum / reflLum)) : float3(0.0, 0.0, 0.0);

            // Sky ambient only where the pane can see the sky: indoor panes glowed sky blue.
            // Two fixed directions, so it adds no noise.
            float skyVis = 0.5 * (Luminance(TraceShadowVis(P + N, float3(0, 0, 1), 16384.0, RT_TRACE_WORLD_SHADOW_NO_FX))
                                + Luminance(TraceShadowVis(P + N, SafeNormalize(N + float3(0, 0, 1), N), 16384.0,
                                                           RT_TRACE_WORLD_SHADOW_NO_FX)));
            float3 shAmb = EvaluateEnvDiffuseSH9(N) * (0.14 * RT_INV_PI);
            float3 frostIrradOverPi = shAmb * skyVis + reflSoft * 0.42;

            // Deterministic direct sun (front back-scatter + backlit forward transmission)
            float3 sunDir = SafeNormalize(g_hdri.sunDirAndRadius.xyz, float3(0, 0, 1));
            float3 sunCol = max(g_hdri.sunColorAndSolidAngle.rgb, 0.0);
            if (Luminance(sunCol) > 1e-5) {
                // Frost scatters light inside the pane, so a shadow edge on it is soft over a few pixels
                float litSum = 0.0;
                float litW   = 0.0;
                [loop]
                for (int sy = -2; sy <= 2; ++sy) {
                    [loop]
                    for (int sx = -2; sx <= 2; ++sx) {
                        int2 qp = px + int2(sx, sy);
                        if (qp.x < 0 || qp.y < 0 || qp.x >= int(dims.x) || qp.y >= int(dims.y)) continue;
                        uint qMask = g_outGlassValidMask[qp];
                        if ((qMask & RT_SPEC_MASK_GLASS) == 0u || (qMask & RT_GLASS_MASK_STAINED) != 0u) continue;
                        float3 qN; float qR; bool qV;
                        NRD_UnpackGlassNormalAndRoughness(g_outGlassNormRough[qp], qN, qR, qV);
                        if (!qV || dot(N, qN) < 0.90) continue;
                        float w = exp(-float(sx * sx + sy * sy) * 0.22);
                        litSum += ((qMask & RT_GLASS_MASK_SUNLIT) != 0u) ? w : 0.0;
                        litW   += w;
                    }
                }
                float nl = dot(N, sunDir);
                float side = (nl > 0.0) ? (nl * 0.35) : (-nl * 0.45);
                frostIrradOverPi += sunCol * ((litSum / max(litW, 1e-4)) * side * RT_INV_PI);
            }

            // O(1) WorldLightGrid local lamps illuminating frosted glass (0 shadow rays, distance-clamped!)
            if ((g_passFlags.x & RT_GLASS_FLAG_WORLD_LIGHT_GRID) != 0u && g_worldGridOriginAndSize.w > 1.0) {
                int3 gc = int3(floor((P - g_worldGridOriginAndSize.xyz) / g_worldGridOriginAndSize.w));
                if (all(gc >= int3(0, 0, 0)) && all(gc < int3(RT_WORLD_GRID_X, RT_WORLD_GRID_Y, RT_WORLD_GRID_Z))) {
                    uint cellBase = ((uint(gc.z) * RT_WORLD_GRID_Y + uint(gc.y)) * RT_WORLD_GRID_X + uint(gc.x)) * RT_WORLD_CELL_STRIDE;
                    uint cCnt = min(g_worldLightGrid[cellBase], RT_WORLD_CELL_MAX);
                    float3 localAccum = float3(0.0, 0.0, 0.0);
                    [loop]
                    for (uint ci = 0u; ci < cCnt; ++ci) {
                        uint li = g_worldLightGrid[cellBase + 1u + ci];
                        if (li >= g_frame.modeAndFlags.w) continue;
                        UnifiedLight ul = g_lights[li];
                        uint tf = asuint(ul.posAndType.w);
                        if ((tf & RT_LIGHT_FLAG_INDIRECT_ONLY) != 0u) continue;
                        float3 toL = ul.posAndType.xyz - P;
                        float d2 = dot(toL, toL);
                        float maxR = min(max(ul.colorAndRange.w, 1.0), 512.0);
                        if (d2 >= maxR * maxR || d2 < 1e-4) continue;
                        float dist = sqrt(d2);
                        float ndl = dot(N, toL / dist);
                        float side = (ndl >= 0.0) ? (ndl * 0.35) : (saturate(-ndl) * 0.20);
                        float tR = saturate(1.0 - dist / maxR);
                        float win = tR * tR * (3.0 - 2.0 * tR);
                        float r2 = 64.0;
                        localAccum += ul.colorAndRange.rgb * ((r2 / max(r2, d2)) * win * side * RT_INV_PI);
                    }
                    frostIrradOverPi += SoftClampDiffuseFrost(localAccum, isOffline) * 0.5;
                }
            }

            float3 backlitGlow = behindFrosted * float3(0.78, 0.82, 0.85) * 0.42;
            float3 L_frost = glassTint * max(frostIrradOverPi, 0.0) + backlitGlow;
            L_body = behindFrosted * clearTint * clearTrans + L_frost * frostOpacity;
        }

        // 3. Foreground MBOIT smoke attenuation + clean composite preserving Stage D / Froxel overlays
        float b0 = max(g_smokeAbsorbance.Load(int3(px, 0)), 0.0);
        float T_smokeFront = exp(-b0);

        float3 L_glass = (L_body * (1.0 - F_glass) + filteredRefl * F_glass) * T_smokeFront;
        float4 cur = g_outSceneHdr[px];
        float3 opaqueHere = max(g_litOpaqueHdr.Load(int3(px, 0)).rgb, 0.0);
        float3 transOnlyStageD = max(cur.rgb - opaqueHere * T_smokeFront, 0.0);
        float3 finalOut = min(L_glass + transOnlyStageD, 65000.0);
        if (!all(isfinite(finalOut))) finalOut = max(cur.rgb, 0.0);
        g_outSceneHdr[px] = float4(finalOut, cur.a);
    }
}

// ----------------------------------------------------------------------------
// Entry 1: ScanGlassTilesCS — Sparse 8x8 Glass Tile Detection (0 ms early-out!)
// ----------------------------------------------------------------------------
groupshared uint gs_tileHasGlass;

[numthreads(8, 8, 1)]
void ScanGlassTilesCS(uint3 id : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID) {
    if (gtid.x == 0u && gtid.y == 0u) {
        gs_tileHasGlass = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    uint2 dims = g_frame.renderDims.xy;
    if (id.x < dims.x && id.y < dims.y) {
        int2 px = int2(id.xy);
        float gd = g_glassDepth.Load(int3(px, 0));
        float od = g_opaqueDepth.Load(int3(px, 0));
        if (IsGlassInFrontOfOpaque(gd, od)) {
            uint ignored;
            InterlockedOr(gs_tileHasGlass, 1u, ignored);
        } else {
            // Unconditionally clear non-glass pixels so Stage 1/2 neighborhoods and
            // next-frame prevGlassNormRough (domain=0) remain strictly glass-isolated!
            g_outGlassValidMask[px] = 0u;
            g_outGlassNormRough[px] = float4(0.0, 0.0, 0.0, 0.0);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (gtid.x == 0u && gtid.y == 0u && gs_tileHasGlass != 0u) {
        uint slot = 0u;
        g_outCounterUav.InterlockedAdd(0u, 1u, slot);
        if (slot < g_tileDims.z) {
            g_outActiveTilesUav[slot] = (gid.x & 0xFFFFu) | ((gid.y & 0xFFFFu) << 16u);
        }
    }
}

// ----------------------------------------------------------------------------
// Entry 2: PrepareGlassIndirectCS — Active Tile Count -> DispatchIndirectArgs
// ----------------------------------------------------------------------------
[numthreads(1, 1, 1)]
void PrepareGlassIndirectCS(uint3 id : SV_DispatchThreadID) {
    uint count = min(g_tileCounterSrv.Load(0u), g_tileDims.z);
    g_outIndirectArgsUav.Store3(0u, uint3(RtQueueGroupsX(count), RtQueueGroupsY(count), 1u));
}

// ----------------------------------------------------------------------------
// Entry 3: TraceAndCompositeGlassCS — 3-Stage Sparse ExecuteIndirect Glass Pass
//   g_dispatchMeta.y == 0 : Stage 0 Trace (TLAS snap + adaptive 1-2 SPP DXR)
//   g_dispatchMeta.y == 1 : Stage 1 Temporal Reuse (despeckle + dual-MV coplanar)
//   g_dispatchMeta.y == 2 : Stage 2 Bilateral Filter + Thin-Slab Composite
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void TraceAndCompositeGlassCS(uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID) {
    uint tileCount = min(g_tileCounterSrv.Load(0u), g_tileDims.z);
    uint tileIndex = RtQueueIndex(gid.x, gid.y, 1u);
    if (tileIndex >= tileCount) return;

    uint packedTile = g_activeTilesSrv[tileIndex];
    uint2 tileCoord = uint2(packedTile & 0xFFFFu, packedTile >> 16u);
    uint2 uPx = tileCoord * 8u + gtid.xy;
    uint2 dims = g_frame.renderDims.xy;
    if (uPx.x >= dims.x || uPx.y >= dims.y) return;

    int2 px = int2(uPx);
    uint passStage = g_dispatchMeta.y;
    if (passStage == RT_GLASS_STAGE_TRACE) {
        ExecuteGlassStageTrace(uPx, px, dims);
    } else if (passStage == RT_GLASS_STAGE_TEMPORAL) {
        ExecuteGlassStageTemporal(px, dims);
    } else {
        ExecuteGlassStageBilateralComposite(px, dims);
    }
}
