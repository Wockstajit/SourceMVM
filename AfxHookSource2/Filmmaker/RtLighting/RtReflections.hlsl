// ============================================================================
// RtReflections.hlsl — SourceMVM Ray-Traced Opaque & Dual-Lobe Wet Reflections
// Target: DXC SM 6.5 (-T cs_6_5 -O3, NO -enable-16bit-types)
//
// Entry Points (Sync A):
//   - BuildHiZCS           : Builds conservative R32_FLOAT Hi-Z depth pyramid
//   - ClassifyAndSsrCS     : Dual-lobe clearcoat/base selection, NRD normal/rough
//                            packing, Hi-Z linear-HDR SSR pre-pass, 8 B ray queue
//   - PrepareIndirectCS    : Converts rayQueue atomic count -> DispatchIndirectArgs
//   - TraceReflectionsCS   : ExecuteIndirect DXR 1.1 RayQuery (0xEF), ray-cone LOD,
//                            direct sun/local + SHaRC multi-bounce + HDRI misses
//   - ResolveReflectionsCS : Post-denoiser lobe-matched re-modulation, indoor-safe
//                            rough IBL blend, rough substrate clearcoat add-back
// ============================================================================

#include "RtLightingAbi.h"
#include "RtGroundCover.hlsli"

// ----------------------------------------------------------------------------
// Pass-Specific Constants & Structs (Strict 32-bit SM 6.5 Layout)
// ----------------------------------------------------------------------------
static const float RT_PI     = 3.14159265359;
static const float RT_INV_PI = 0.31830988618;
static const float RT_TWO_PI = 6.28318530718;

static const uint RT_REFL_FLAG_USE_SSR            = 1u << 0;
static const uint RT_REFL_FLAG_HALF_RES           = 1u << 1;
static const uint RT_REFL_FLAG_SHARC_ENABLED      = 1u << 2;
static const uint RT_REFL_FLAG_WRITE_VIRTUAL_MV   = 1u << 3;
static const uint RT_REFL_FLAG_WIND_REFIT_ACTIVE  = 1u << 4;
static const uint RT_REFL_FLAG_ALLOW_MIRROR_B2    = 1u << 5;
static const uint RT_REFL_FLAG_PARTICLE_SHADOWS   = 1u << 6;
static const uint RT_REFL_FLAG_USE_DENOISED_INPUT = 1u << 7;
static const uint RT_REFL_FLAG_WORLD_LIGHT_GRID   = 1u << 8;
static const uint RT_REFL_FLAG_IBL_ONLY           = 1u << 9;
static const uint RT_REFL_FLAG_PATH_TRACED        = 1u << 10; // Live path tracing (roughnessParams already open the full lobe)

static const uint RT_WORLD_GRID_X      = 32u;
static const uint RT_WORLD_GRID_Y      = 32u;
static const uint RT_WORLD_GRID_Z      = 16u;
static const uint RT_WORLD_CELL_MAX    = 15u;
static const uint RT_WORLD_CELL_STRIDE = 16u;

// Compact 8-byte queued ray item (100% full-screen 1080p = 15.82 MiB, zero overflow).
//   word0: x[12:0] | y[25:13] | rayFlags[31:26]
//          rayFlags bit0 = isCoatLobe
//          rayFlags bit1 = isDualGlossy
//          rayFlags bit2 = isGlassProxy
//          rayFlags bit3 = isViewmodel
//          rayFlags bit4 = selectedCoat (when isDualGlossy)
//   word1: 16x16 snorm octahedral ray direction (RtPackOctNormal)
struct RtReflectionRayItem {
    uint word0;
    uint word1;
};

// 32 B econ-skin / Tier-2 dynamic material tile metadata in g_dynTexAtlas.
struct RtDynMaterialMeta {
    float4 atlasUvRect;  // xy = tile uv offset, zw = tile uv scale (zw == 0 => use meanAlbedo)
    float3 meanAlbedo;   // linear RGB fallback albedo
    uint   flags;        // bit0 = valid atlas tile, bit1 = emissive
};

// 16 B volumetric smoke sphere/capsule record for analytical transmittance.
struct RtSmokeVolume {
    float4 centerAndRadius; // xyz = world center, w = radius
    float4 colorAndDensity; // rgb = linear scattering tint, w = extinction sigma_t
};

// 144 B reflection pass constants (cb3).
cbuffer RtLightingFrameCB   : register(b0) { RtLightingFrameParams g_frame; };
cbuffer HdriLightingCB      : register(b1) { HdriLightingParams    g_hdri;  };
cbuffer MaterialWeatherCB   : register(b2) { MaterialWeatherParams g_weather; };
cbuffer RtReflectionsPassCB : register(b3) {
    float4 g_roughnessParams;       // x = rFadeStart, y = rFadeEnd, z = vndfTrim, w = maxRayDist
    float4 g_environmentParams; // x = sky illumination gain
    float4 g_sharcParams;           // xyz = sharcCameraPos, w = sharcBaseCellSize (s_0 = 8.0 HU)
    float4 g_glassParams;           // x = ior (1.52), y = thinSlabThickness (1.5), z = sharcBaseDist (d_0 = 256.0 HU), w = specularIntensity
    uint4  g_hizAndQueue;           // x = srcW, y = srcH, z = dstW, w = dstH
    uint4  g_passFlags;             // x = RT_REFL_FLAG_*, y = maxBounces, z = sharcHashMask, w = dynMatCount
    uint4  g_dispatchMeta;          // x = hizMipCount, y = rayQueueCapacity, z = ssrMaxSteps, w = maxHitLocalShadows (0/1/2)
    float4 g_sharcExtra;            // x = pixelSpreadAngle, y = ssrThicknessScale, z = coatRoughnessFloor, w = envCubeMaxMip
    float4 g_worldGridOriginAndSize;// xyz = world grid origin, w = cellSize (128 HU; <=0 disables grid)
};

// ----------------------------------------------------------------------------
// Unified DX12 Root Signature Resource Bindings (Space 0 + Bindless Spaces 1..4)
// ----------------------------------------------------------------------------
RaytracingAccelerationStructure g_scene : register(t0, space0);

// Fixed SRV table (t1..t29, space0)
Texture2D<float>                g_gbufDepth             : register(t1,  space0);
Texture2D<float4>               g_gbufNormalRoughness   : register(t2,  space0);
Texture2D<float4>               g_gbufDiffuseAo         : register(t3,  space0);
Texture2D<float4>               g_gbufSpecularF0Metal   : register(t4,  space0);
Texture2D<float4>               g_gbufCoatAniso         : register(t5,  space0); // RtMaterialOverride u4: (coatRough, coatF0, signedAniso, puddleMask)
Texture2D<float4>               g_gbufCoatNormal        : register(t6,  space0); // RtMaterialOverride u3: (coatNormal.xyz, coatWeight)
Texture2D<uint>                 g_gbufMatMetaNg         : register(t7,  space0);
Texture2D<float4>               g_gbufMotionVec         : register(t8,  space0); // IN_MV (prevUv - currUv in .xy)
Texture2D<float4>               g_prevLitHdr            : register(t9,  space0);
Texture2D<float>                g_hizDepth              : register(t10, space0);
Texture2D<float4>               g_envMapLighting        : register(t11, space0);
Texture2D<float4>               g_envMapBackdrop        : register(t12, space0);
TextureCube<float4>             g_envSpecularCube       : register(t13, space0);
Texture2D<float2>               g_brdfLut               : register(t14, space0);
StructuredBuffer<RayInstanceInfo>       g_instances     : register(t15, space0);
StructuredBuffer<RayMaterial>           g_materials     : register(t16, space0);
StructuredBuffer<MaterialOverrideEntry> g_matOverrides  : register(t17, space0);
StructuredBuffer<UnifiedLight>          g_lights        : register(t18, space0);
StructuredBuffer<RtSmokeVolume>         g_smokes        : register(t19, space0);
StructuredBuffer<uint2>                 g_sharcHashKeys : register(t20, space0); // Matches RtSharcCache.hlsl g_sharcKeysUav
StructuredBuffer<uint2>                 g_sharcRadSky   : register(t21, space0); // Matches RtSharcCache.hlsl FP16 g_sharcResolvedUav
Texture2D<float4>                       g_dynTexAtlas   : register(t22, space0);
StructuredBuffer<RtDynMaterialMeta>     g_dynMatMeta    : register(t23, space0);
StructuredBuffer<RtReflectionRayItem>   g_rayQueueSrv   : register(t24, space0);
ByteAddressBuffer                       g_rayCounterSrv : register(t25, space0);
Texture2D<float4>                       g_denoisedSpec  : register(t26, space0);
StructuredBuffer<uint>                  g_worldLightGrid: register(t27, space0); // WorldLightGrid 32x32x16 x 16 uints (RtDirectLight)
StructuredBuffer<float4>                g_envDiffuseSh9 : register(t28, space0); // 7 float4 SH9 coeffs (#30)
StructuredBuffer<uint>                  g_sharcMeta     : register(t29, space0); // Matches RtSharcCache.hlsl g_sharcMetaUav
Texture2D<float>                        g_hizSrcMip     : register(t30, space0); // Dedicated BuildHiZCS rootSigHiZ input

// UAV table (u0..u8, space0)
RWTexture2D<float>                      g_hizDstMipUav       : register(u0, space0);
RWTexture2D<float4>                     g_outSpecRadHitDist  : register(u1, space0);
RWTexture2D<unorm float4>               g_outDenoiseNormRough: register(u2, space0);
RWTexture2D<uint>                       g_outSpecValidMask   : register(u3, space0);
RWTexture2D<float2>                     g_outSpecVirtualMv   : register(u4, space0);
RWStructuredBuffer<RtReflectionRayItem> g_outRayQueueUav     : register(u5, space0);
RWByteAddressBuffer                     g_outCounterUav      : register(u6, space0);
RWTexture2D<float4>                     g_outLitOpaqueHdr    : register(u7, space0);
RWByteAddressBuffer                     g_outIndirectArgsUav : register(u8, space0);

// SM 6.5 Tier 3 unbounded bindless pools (spaces 1..4)
Texture2D<float4>            g_tex[]        : register(t0, space1);
StructuredBuffer<RayVertex>  g_vbPool[]     : register(t0, space2);
StructuredBuffer<uint>       g_ibPool[]     : register(t0, space3);
ByteAddressBuffer            g_triMatPool[] : register(t0, space4);

// Static samplers
SamplerState g_linearWrapSampler   : register(s0);
SamplerState g_linearClampSampler  : register(s1);
SamplerState g_pointClampSampler   : register(s2);
SamplerState g_linearMirrorSampler : register(s3);
SamplerState g_linearBorderSampler : register(s4);

// ----------------------------------------------------------------------------
// Math, Packing, NRD, RNG & Coordinate Helpers
// ----------------------------------------------------------------------------
float Luminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 SafeNormalize(float3 v, float3 fallback) {
    float len2 = dot(v, v);
    return (len2 > 1e-12 && all(isfinite(v))) ? (v * rsqrt(len2)) : fallback;
}

float3 UnpackGBufGeoNormal(uint matMetaNg) {
    // Upper 16 bits of o4 (RT_MatMeta_Ng): snorm8x2 octahedral N_g (#44).
    int ix = int((matMetaNg >> 16u) << 24u) >> 24;
    int iy = int(matMetaNg) >> 24;
    float2 o = max(float2(-1.0, -1.0), float2(ix, iy) * (1.0 / 127.0));
    float3 n = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    return SafeNormalize(n, float3(0.0, 0.0, 1.0));
}

// NRD R10G10B10A2_UNORM normal + linear roughness packing (#49 §4 / RtSvgf.hlsl:68).
// .xy = octahedral normal mapped [-1,1] -> [0,1] (10-bit each)
// .z  = linear roughness [0,1] (10-bit)
// .w  = domainId / 3.0 (2-bit: 0=World, 1=Viewmodel, 2=CoatLobe/Glass, 3=Foliage)
float4 NRD_FrontEnd_PackNormalAndRoughness(float3 n, float linearRoughness, uint domainId) {
    n = SafeNormalize(n, float3(0.0, 0.0, 1.0));
    float invL1 = 1.0 / max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6);
    float2 o = n.xy * invL1;
    if (n.z < 0.0) {
        o = (1.0 - abs(o.yx)) * float2(o.x >= 0.0 ? 1.0 : -1.0, o.y >= 0.0 ? 1.0 : -1.0);
    }
    return float4(saturate(o * 0.5 + 0.5), saturate(linearRoughness), float(domainId & 3u) * (1.0 / 3.0));
}

void NRD_FrontEnd_UnpackNormalAndRoughness(float4 packed, out float3 n, out float linearRoughness, out uint domainId) {
    float2 o = packed.xy * 2.0 - 1.0;
    n = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    n = SafeNormalize(n, float3(0.0, 0.0, 1.0));
    linearRoughness = packed.z;
    domainId = uint(round(packed.w * 3.0)) & 3u;
}

bool IsSkyDepth(float rawDepth) {
    bool rev = g_frame.depthParams.z > 0.5;
    float minD = g_frame.depthParams.x;
    float maxD = minD + g_frame.depthParams.y;
    return rev ? (rawDepth <= minD + 1e-6) : (rawDepth >= maxD - 1e-6);
}

// Viewmodel renders into [0, vmMaxDepth=0.1], which overlaps world reversed-Z minD (0.05):
// never classify viewmodel weapon pixels with rawDepth <= 0.05 as sky!
bool IsPixelSky(float rawDepth, bool isViewmodel) {
    if (!isViewmodel) {
        return IsSkyDepth(rawDepth);
    }
    bool rev = g_frame.depthParams.z > 0.5;
    float vmMax = max(g_frame.depthParams.w, 1e-4);
    return rev ? (rawDepth <= 1e-6) : (rawDepth >= vmMax - 1e-6);
}

float3 ReconstructWorldPos(float2 uv, float rawDepth, bool isViewmodel) {
    float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    if (isViewmodel) {
        // Exact CS2 viewmodel eye-rebased reconstruction (matches RtDirectSun.hlsl:149-160)
        float vmSpan = max(g_frame.depthParams.w, 1e-4);
        float vmZ = saturate(rawDepth / vmSpan);
        float4 h = mul(g_frame.vmInvViewProj, float4(ndc, vmZ, 1.0));
        float4 eye = mul(g_frame.vmInvViewProj, float4(0.0, 0.0, 1.0, 0.0));
        float hw = abs(h.w) > 1e-7 ? h.w : 1.0;
        float ew = abs(eye.w) > 1e-7 ? eye.w : 1.0;
        return g_frame.cameraPosAndTime.xyz + (h.xyz / hw - eye.xyz / ew);
    }
    float zNorm = (rawDepth - g_frame.depthParams.x) / max(g_frame.depthParams.y, 1e-6);
    float4 h = mul(g_frame.invViewProj, float4(ndc, zNorm, 1.0));
    return h.xyz / max(abs(h.w), 1e-7) * (h.w >= 0.0 ? 1.0 : -1.0);
}

// Spatio-temporal 2D R2 low-discrepancy sequence with PCG pixel scrambling.
uint PcgHash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word  = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float2 SpatioTemporalSample2D(uint2 px, uint frameIdx, uint subIdx, uint dimSalt) {
    uint seed = PcgHash(px.x + PcgHash(px.y + PcgHash(dimSalt)));
    float2 base = float2(seed & 0xFFFFu, seed >> 16u) * (1.0 / 65536.0);
    uint sampleIdx = frameIdx * max(g_frame.sceneCounts.w, 1u) + subIdx;
    // R2 quasi-random recurrence (Roberts 2018)
    float2 r2 = frac(base + float2(0.7548776662, 0.5698402910) * float(sampleIdx & 0x3FFFu));
    return r2;
}

void BuildOrthonormalBasis(float3 n, out float3 t, out float3 b) {
    float s = n.z >= 0.0 ? 1.0 : -1.0;
    float a = -1.0 / (s + n.z);
    float c = n.x * n.y * a;
    t = float3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
    b = float3(c, s + n.y * n.y * a, -n.y);
}

void ComputeAnisoAlpha(float linearRoughness, float anisotropy, out float ax, out float ay) {
    float alpha = max(0.0025, linearRoughness * linearRoughness);
    float aspect = sqrt(max(1.0 - 0.9 * abs(anisotropy), 0.1));
    ax = max(0.0025, alpha / aspect);
    ay = max(0.0025, alpha * aspect);
    if (anisotropy < 0.0) {
        float tmp = ax; ax = ay; ay = tmp;
    }
}

// Dupuy & Benyoub (2023) / Heitz (2018) GGX VNDF sampling in tangent space.
// V_local points toward camera (V_local.z > 0).
float3 SampleGGXVNDF(float3 V_local, float ax, float ay, float2 u, float trim) {
    // Stretch view into hemisphere configuration
    float3 Vh = SafeNormalize(float3(ax * V_local.x, ay * V_local.y, max(V_local.z, 1e-4)), float3(0.0, 0.0, 1.0));
    float phi = RT_TWO_PI * u.x;
    float u2 = u.y * (1.0 - saturate(trim));
    float z = mad((1.0 - u2), (1.0 + Vh.z), -Vh.z);
    float sinTheta = sqrt(saturate(1.0 - z * z));
    float x = sinTheta * cos(phi);
    float y = sinTheta * sin(phi);
    float3 Nh = float3(x, y, z) + Vh;
    // Unstretch back to ellipsoid
    return SafeNormalize(float3(ax * Nh.x, ay * Nh.y, max(Nh.z, 1e-5)), float3(0.0, 0.0, 1.0));
}

float3 FresnelSchlick(float3 f0, float cosTheta) {
    float m = saturate(1.0 - cosTheta);
    float m2 = m * m;
    return f0 + (1.0 - f0) * (m2 * m2 * m);
}

float3 EvaluateEnvBRDF(float3 f0, float linearRoughness, float NdotV) {
    float ndv = saturate(NdotV);
    float r = saturate(linearRoughness);
    float2 lut = g_brdfLut.SampleLevel(g_linearClampSampler, float2(ndv, r), 0.0);
    if (lut.x + lut.y <= 1e-5) {
        // Lazarov/Karis analytical GGX split-sum fallback when BRDF LUT is unbound
        float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022);
        float4 c1 = float4( 1.0,  0.0425,  1.04, -0.04);
        float4 rr = r * c0 + c1;
        float a004 = min(rr.x * rr.x, exp2(-9.28 * ndv)) * rr.x + rr.y;
        lut = saturate(float2(-1.04, 1.04) * a004 + rr.zw);
    }
    float Ess = max(lut.x + lut.y, 0.15);
    float3 singleScat = f0 * lut.x + lut.y;
    // Fdez-Aguera multi-scattering energy conservation (matches RtRestirDi.hlsl)
    float3 multiScat = 1.0 + f0 * min(1.0 / Ess - 1.0, 2.0);
    return saturate(singleScat * multiScat);
}

// Sanitize G-Buffer geometric normal so thin double-sided meshes (shutters, glass, cloth)
// never flip reflection origins behind the surface into black self-intersections.
float3 SanitizeGeoNormal(uint matMeta, float3 N_base, float3 V) {
    float3 Ng = UnpackGBufGeoNormal(matMeta);
    if (dot(Ng, V) < 0.0) Ng = -Ng;
    float agree = dot(Ng, N_base);
    if (agree < 0.25) {
        Ng = SafeNormalize(lerp(N_base, Ng, saturate(agree * 4.0)), N_base);
    }
    if (dot(Ng, V) < 0.0) Ng = -Ng;
    return Ng;
}

// Roughness-adaptive VNDF tail trim shared bit-identically by ClassifyAndSsrCS & TraceReflectionsCS:
// Keeps mirrors/puddles/glass and offline 100% untrimmed (trim=0) while tightening grazing firefly
// tails on rough grates/crates/concrete (activeR > 0.15 -> up to 0.32).
float ComputeVndfTrim(float activeR, bool isOffline, bool isGlassProxy) {
    if (isOffline || isGlassProxy || activeR <= 0.15) return 0.0;
    float baseTrim = saturate(g_roughnessParams.z);
    float roughT = saturate((activeR - 0.15) / 0.35);
    return lerp(min(baseTrim, 0.10), max(baseTrim, 0.32), roughT);
}

// Roughness-adaptive tiered metallic extension (#385/#400):
// Pure metals derive 100% of their look from reflections (diffuse=0), so extend RT roughness
// cleanly per quality tier (PERF 0.36..0.52, BALANCED 0.52..0.70, HIGH 0.72..0.92, OFFLINE 1.00..1.01).
// Untraced rough/Perf metals smoothly receive prefiltered HDRI metallic IBL in ResolveReflectionsCS
// so rough rusted industrial steel ceilings save ~1 ms without M=1 metals ever turning #000000 black!
void ComputeEffectiveRoughnessFade(float metallic, bool isOffline, out float effStart, out float effEnd) {
    if (isOffline) {
        effStart = 1.0;
        effEnd   = 1.01;
        return;
    }
    uint quality = g_frame.modeAndFlags.x;
    float metalStart = 0.52;
    float metalEnd   = 0.70;
    if (quality == RT_QUALITY_PERF) {
        metalStart = 0.36;
        metalEnd   = 0.52;
    } else if (quality >= RT_QUALITY_HIGH) {
        metalStart = 0.72;
        metalEnd   = 0.92;
    }
    float m = saturate(metallic);
    effStart = lerp(g_roughnessParams.x, max(g_roughnessParams.x, metalStart), m);
    effEnd   = max(lerp(g_roughnessParams.y, max(g_roughnessParams.y, metalEnd), m), effStart + 0.02);
}

// Detect architectural glass whether tagged in raw G-Buffer MatMeta OR promoted by RtMaterialOverrideCS
// (which sets coatWeight=1.0, coatF0=0.06..0.16 [default 0.12 vs deep puddle max 0.055], puddleMask=0,
// metallic=0, r_coat<=0.20).
bool IsGlassSurface(uint matMeta, bool isViewmodel, float coatWeight, float coatF0Raw,
                    float puddleMask, float metallic, float r_coat) {
    if ((matMeta & RT_GBUF_FLAG_GLASS_PROXY) != 0u) return true;
    return !isViewmodel && (coatWeight > 0.95) && (coatF0Raw > 0.056) &&
           (puddleMask < 0.05) && (metallic < 0.15) && (r_coat <= 0.20);
}

// Dual-lobe energy weights with physical water-submerged dielectric suppression:
// Under a water film/puddle, an air-stone interface (F0=0.04) becomes a water-stone interface
// (n_stone/n_water ~ 1.125 => F0 ~ 0.004), so standing puddles reflect crisply off flat N_coat
// while wet metals retain full metallic F0 underneath the clear water coat.
void ComputeDualLobeBrdf(float3 V, float3 N_base, float r_base, float3 F0_base, float metallic,
                         float3 N_coat, float r_coat, float coatF0Raw, float coatWeight, float puddleMask,
                         out float3 F_coat_brdf, out float3 F_base_brdf) {
    float puddleF0 = lerp(0.0204, 0.036, saturate(puddleMask));
    float coatF0Scalar = clamp(max(coatF0Raw, puddleF0), 0.0204, 0.16);
    float3 coatF0 = float3(coatF0Scalar, coatF0Scalar, coatF0Scalar);

    float NdotV_coat = saturate(dot(N_coat, V));
    float NdotV_base = saturate(dot(N_base, V));
    float F_coat_val = FresnelSchlick(coatF0, NdotV_coat).x;

    float submergedAtten = lerp(1.0, 0.12, saturate(max(puddleMask, coatWeight * 0.85)) * (1.0 - saturate(metallic)));
    float3 F0_sub = F0_base * submergedAtten;

    F_coat_brdf = coatWeight * EvaluateEnvBRDF(coatF0, r_coat, NdotV_coat);
    F_base_brdf = (1.0 - coatWeight * F_coat_val) * EvaluateEnvBRDF(F0_sub, r_base, NdotV_base);
}

// Deterministic lobe selection helper shared identically by ClassifyAndSsrCS & ResolveReflectionsCS:
//   - Architectural glass: 100% deterministic glass coat lobe (combines double-pane Fresnel cleanly)
//   - Standing puddles & dielectric wet film: 100% rays on mirror-flat N_coat (domainId=2 CoatLobe),
//     eliminating bumpy submerged-cobble ray/normal pollution!
//   - Wet/enamel metals: deterministic dominant lobe when normals/roughness match; weighted MIS otherwise.
void ClassifyReflectionLobes(bool isGlassProxy, bool coatGlossy, bool baseGlossy,
                             float coatWeight, float puddleMask, float metallic,
                             float r_coat, float r_base, float3 N_coat, float3 N_base,
                             out bool pureCoatTrace, out bool isDualGlossy) {
    pureCoatTrace = false;
    isDualGlossy  = false;
    if (isGlassProxy) {
        pureCoatTrace = true;
        return;
    }
    if (coatGlossy && !baseGlossy) {
        pureCoatTrace = true;
        return;
    }
    if (coatGlossy && baseGlossy) {
        bool dielectricWetCoat = (metallic < 0.35) &&
                                 (puddleMask > 0.15 || (coatWeight >= 0.45 && r_coat <= r_base + 0.08));
        if (dielectricWetCoat) {
            pureCoatTrace = true;
        } else {
            isDualGlossy = true;
        }
    }
}

// Hue-preserving roughness-adaptive soft-knee firefly clamp.
// Realtime: keeps mirror puddles, wet sheen, and dark glass highlights razor bright while preventing
// 1-spp indoor lamp/sky spikes from turning into SVGF A-Trous blotches on rough tiles.
// Offline: 100% unbiased on mirrors/glass/glossy (r <= 0.35) for OpenEXR accuracy; generous 24.0 soft
// knee on rough matte walls (r > 0.35) to eliminate salt-and-pepper specular spikes at 16-32 spp!
float3 SoftClampSpecularFirefly(float3 rad, float roughness, bool isOffline, bool isGlass) {
    rad = max(rad, 0.0);
    if (!all(isfinite(rad))) return float3(0.0, 0.0, 0.0);
    if (isOffline) {
        if (isGlass || roughness <= 0.35) return min(rad, 65000.0);
        const float kneeOff = 24.0;
        const float capOff  = 48.0;
        float lumOff = Luminance(rad);
        if (lumOff <= kneeOff || lumOff <= 1e-6) return rad;
        float spanOff = capOff - kneeOff;
        float excessOff = lumOff - kneeOff;
        float newLumOff = kneeOff + spanOff * (excessOff / (excessOff + spanOff));
        return rad * (newLumOff / lumOff);
    }
    float rT = saturate((roughness - 0.08) / 0.42);
    float knee = isGlass ? 24.0 : lerp(20.0, 3.5, rT);
    float cap  = isGlass ? 48.0 : lerp(40.0, 7.0, rT);
    float lum = Luminance(rad);
    if (lum <= knee || lum <= 1e-6) return rad;
    float span = max(cap - knee, 1e-3);
    float excess = lum - knee;
    float newLum = knee + span * (excess / (excess + span));
    return rad * (newLum / lum);
}

float3 EvaluateEnvDiffuseSH9(float3 worldNormal) {
    // 7 float4 packed L2 SH9 from HdriIrradianceShCS (in HDRI local space, irradiance E).
    float3 n = SafeNormalize(mul((float3x3)g_hdri.hdriWorldToLocal, worldNormal), worldNormal);
    float4 c0 = g_envDiffuseSh9[0];
    float4 c1 = g_envDiffuseSh9[1];
    float4 c2 = g_envDiffuseSh9[2];
    float4 c3 = g_envDiffuseSh9[3];
    float4 c4 = g_envDiffuseSh9[4];
    float4 c5 = g_envDiffuseSh9[5];
    float4 c6 = g_envDiffuseSh9[6];
    float3 x1 = float3(dot(c0, float4(n, 1.0)), dot(c1, float4(n, 1.0)), dot(c2, float4(n, 1.0)));
    float4 vB = n.xyzz * n.yzzx;
    float3 x2 = float3(dot(c3, vB), dot(c4, vB), dot(c5, vB));
    float vC = n.x * n.x - n.y * n.y;
    float3 x3 = c6.rgb * vC;
    return max(x1 + x2 + x3, 0.0) * g_hdri.skyTintAndExposure.rgb * g_hdri.skyTintAndExposure.w * g_environmentParams.x;
}

// ----------------------------------------------------------------------------
// HDRI Equirectangular & Prefiltered Specular Sampling (#30)
// ----------------------------------------------------------------------------
float2 DirToEquirectUv(float3 worldDir) {
    float3 localDir = SafeNormalize(mul((float3x3)g_hdri.hdriWorldToLocal, worldDir), worldDir);
    // Source 2 Z-up convention: atan2(y, x) azimuth, asin(z) elevation
    float u = atan2(localDir.y, localDir.x) * (0.5 * RT_INV_PI) + 0.5;
    float v = acos(clamp(localDir.z, -1.0, 1.0)) * RT_INV_PI;
    return float2(frac(u), saturate(v));
}

float3 SampleHdriMiss(float3 worldDir, float activeRoughness, bool allowSunDisc) {
    float2 uv = DirToEquirectUv(worldDir);
    float maxMip = max(g_sharcExtra.w, 1.0);
    float lod = saturate(activeRoughness * activeRoughness) * maxMip;
    float3 col;
    if (allowSunDisc && activeRoughness < 0.08) {
        col = g_envMapBackdrop.SampleLevel(g_linearWrapSampler, uv, lod).rgb;
    } else {
        col = g_envMapLighting.SampleLevel(g_linearWrapSampler, uv, lod).rgb;
    }
    return max(col * g_hdri.skyTintAndExposure.rgb * g_hdri.skyTintAndExposure.w * g_environmentParams.x, 0.0);
}

float3 SamplePrefilteredHdriSpec(float3 worldDir, float linearRoughness) {
    float3 localDir = SafeNormalize(mul((float3x3)g_hdri.hdriWorldToLocal, worldDir), worldDir);
    float maxMip = max(g_sharcExtra.w, 1.0);
    float mip = saturate(linearRoughness) * maxMip;
    return max(g_envSpecularCube.SampleLevel(g_linearClampSampler, localDir, mip).rgb *
               g_hdri.skyTintAndExposure.rgb * g_hdri.skyTintAndExposure.w * g_environmentParams.x, 0.0);
}

// ----------------------------------------------------------------------------
// SHaRC Surface Spatial Hash Cache Query (Bit-Exact with RtSharcCache.hlsl, #50)
//   s_0 = 8.0 HU (g_sharcParams.w), d_0 = 256.0 HU (g_glassParams.z), 6 probes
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
    float baseDist = max(g_glassParams.z, 32.0); // d_0 = 256.0 HU
    float ratio = max(1.0, dist / baseDist);
    return min(5u, uint(floor(log2(ratio))));
}

uint2 SharcComputeHashKey(float3 worldPos, float3 worldNormal, uint lod) {
    float cellSize = max(g_sharcParams.w, 2.0) * float(1u << lod); // s_0 = 8.0 HU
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

// Returns float4(averageIncidentRadianceRGB [E/pi], skyVis) matching RtSharcCache.hlsl units.
// Probing geoNormal first matches CacheUpdateCS faceNormal deposits, followed by coarser LODs
// and immediate tangent-plane neighbors so sparse 8-HU indoor floor gaps never miss into sky!
// On true miss: sets sharcHit=false and returns 0 (NEVER fabricates skyVis=0.5 or outdoor blue SH9).
float4 QuerySharcRadianceCache(float3 worldPos, float3 worldNormal, float3 geoNormal, out bool sharcHit) {
    sharcHit = false;
    if ((g_passFlags.x & RT_REFL_FLAG_SHARC_ENABLED) == 0u || g_passFlags.z == 0u) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    uint baseLod = SharcComputeLod(worldPos);
    float4 val;
    uint samples;

    // 1. Exact geometric face normal, blended over baseLod and baseLod+1 so a mirror never shows the cell grid,
    //    then the single cell at baseLod+2 (matches RtSharcCache DepositSharcSample)
    if (QuerySharcBlended(worldPos, geoNormal, baseLod, 5u, g_sharcParams.w, val) ||
        ReadSharcCell(worldPos, geoNormal, min(baseLod + 2u, 5u), val, samples)) {
        sharcHit = true;
        return val;
    }

    // 2. If normal-mapped shading normal crosses a 6-face quantization boundary, probe it too
    if (SharcQuantizeNormal6(worldNormal) != SharcQuantizeNormal6(geoNormal)) {
        if (QuerySharcBlended(worldPos, worldNormal, baseLod, 5u, g_sharcParams.w, val)) {
            sharcHit = true;
            return val;
        }
    }

    // 3. Tangent-plane 4-neighbor fallback (fills sparse bounce-seeded indoor floor cells smoothly!)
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

    // 4. Cap coarse fallback at LOD 4 (128 HU) — avoid giant LOD 5 (256 HU) cells bleeding outdoor sky across thin indoor walls!
    return float4(0.0, 0.0, 0.0, 0.0);
}

// Fast 1-hit opaque sky visibility probe (invoked ONLY on rare SHaRC misses) so uncached indoor
// rooms NEVER leak blue outdoor HDRI sky while uncached outdoor surfaces preserve full sky IBL.
float TraceSkyVisibilityFast(float3 origin, float3 dir, uint traceMask) {
    if (g_frame.sceneCounts.x == 0u) return 0.0;
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = 0.25;
    ray.TMax = 8192.0;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(g_scene, RAY_FLAG_NONE, traceMask, ray);
    while (q.Proceed()) {}
    return (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? 0.0 : 1.0;
}

// ----------------------------------------------------------------------------
// Ray Packing Helpers (8-byte RtReflectionRayItem)
// ----------------------------------------------------------------------------
RtReflectionRayItem PackRayItem(uint2 px, uint rayFlags, float3 dir) {
    RtReflectionRayItem item;
    item.word0 = (px.x & 0x1FFFu) | ((px.y & 0x1FFFu) << 13u) | ((rayFlags & 0x3Fu) << 26u);
    item.word1 = RtPackOctNormal(dir);
    return item;
}

void UnpackRayItem(RtReflectionRayItem item, out uint2 px, out uint rayFlags, out float3 dir) {
    px.x = item.word0 & 0x1FFFu;
    px.y = (item.word0 >> 13u) & 0x1FFFu;
    rayFlags = (item.word0 >> 26u) & 0x3Fu;
    dir = RtUnpackOctNormal(item.word1);
}

// ----------------------------------------------------------------------------
// Hit Geometry & Bindless Material Evaluation (Static + Cutout + Dynamic)
// ----------------------------------------------------------------------------
struct RtHitSurface {
    float3 pos;
    float3 normal;
    float3 geoNormal;
    float2 uv;
    float3 albedo;
    float3 emissive;
    float  roughness;
    float  metallic;
    float  translucency;
    uint   matFlags;
    uint   matClass;
    bool   isDynamic;
};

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
        i0 = baseV + 0u;
        i1 = baseV + 1u;
        i2 = baseV + 2u;
    }
    v0 = g_vbPool[NonUniformResourceIndex(inst.vbSrvIdx)][i0];
    v1 = g_vbPool[NonUniformResourceIndex(inst.vbSrvIdx)][i1];
    v2 = g_vbPool[NonUniformResourceIndex(inst.vbSrvIdx)][i2];
}

uint FetchHitMaterialId(RayInstanceInfo inst, uint primIdx) {
    if (inst.triMatSrvIdx != RT_INVALID_INDEX) {
        return RtLoadTriMaterialId(g_triMatPool[NonUniformResourceIndex(inst.triMatSrvIdx)], primIdx);
    }
    return inst.uniformMatId;
}

// Back-face winding alone cannot identify self hits. Source meshes use
// both windings. Orient the candidate face by its vertex normals as in GI.
bool IsReceiverShell(uint instId, uint primIdx, float3x4 toWorld,
                     float3 receiverNg, float3 rayDir, float3 delta, float rayT) {
    if (instId >= g_frame.sceneCounts.x || rayT >= 0.60) return false;
    RayInstanceInfo inst = g_instances[instId];
    if (inst.vbSrvIdx == RT_INVALID_INDEX ||
        (inst.flags & (RT_INST_FLAG_SKINNED | RT_INST_FLAG_DYNAMIC_ACTOR |
                       RT_INST_FLAG_FP_BODY | RT_INST_FLAG_NON_OPAQUE)) != 0u) return false;
    RayVertex a, b, c;
    FetchHitVertices(inst, primIdx, a, b, c);
    float3 e1 = mul((float3x3)toWorld, b.pos - a.pos);
    float3 e2 = mul((float3x3)toWorld, c.pos - a.pos);
    float3 face = cross(e1, e2);
    if (dot(face, face) < 1e-12) return false;
    face = normalize(face);
    float3 outward = mul((float3x3)toWorld, RtUnpackOctNormal(a.octNormal) +
                         RtUnpackOctNormal(b.octNormal) + RtUnpackOctNormal(c.octNormal));
    if (dot(face, outward) < 0.0) face = -face;
    return dot(face, rayDir) > 0.0 && RtReflectionSelfShell(dot(face, receiverNg), abs(dot(delta, face)), rayT);
}

bool EvaluateCutoutOpacity(uint instId, uint primIdx, float2 bary, float rayT) {
    if (instId >= g_frame.sceneCounts.x) return true;
    RayInstanceInfo inst = g_instances[instId];
    if ((inst.flags & RT_INST_FLAG_EMISSIVE_ONLY) != 0u) return true;
    if ((inst.flags & RT_INST_FLAG_PARTICLE_SMOKE) != 0u) return false;
    if ((inst.flags & RT_INST_FLAG_STAINED_GLASS) != 0u) return true;
    if (inst.vbSrvIdx == RT_INVALID_INDEX) return true;

    // Only apply legacy sway-skip if wind refit is NOT active (#50 §4).
    if ((inst.flags & RT_INST_FLAG_FOLIAGE) != 0u &&
        (g_passFlags.x & RT_REFL_FLAG_WIND_REFIT_ACTIVE) == 0u &&
        rayT < 12.0) {
        return false;
    }

    uint matId = FetchHitMaterialId(inst, primIdx);
    if (matId >= g_frame.sceneCounts.y) return true;
    RayMaterial mat = g_materials[matId];
    uint flags = RtMatFlags(mat);
    if ((flags & RT_MAT_FLAG_ALPHA_TEST) == 0u || mat.albedoTint.w <= 0.0) return true;

    uint albedoTex = RtUnpackLo16(mat.albedo_normalTex);
    if (albedoTex == RT_INVALID_TEX16) return true;

    RayVertex v0, v1, v2;
    FetchHitVertices(inst, primIdx, v0, v1, v2);
    float w0 = 1.0 - bary.x - bary.y;
    float2 uv = v0.uv * w0 + v1.uv * bary.x + v2.uv * bary.y;
    float alpha = SampleBindlessTex(albedoTex, uv, RtMatAddrU(mat), RtMatAddrV(mat), 0.0).a;
    return alpha >= mat.albedoTint.w;
}

RtHitSurface EvaluateCommittedHit(uint instId, uint primIdx, float2 bary, float3x4 objToWorld,
                                  float3 rayOrigin, float3 rayDir, float rayT, float coneWidth) {
    RtHitSurface s;
    s.pos = rayOrigin + rayDir * rayT;
    s.geoNormal = -rayDir;
    s.normal = -rayDir;
    s.uv = float2(0.0, 0.0);
    s.albedo = float3(0.5, 0.5, 0.5);
    s.emissive = float3(0.0, 0.0, 0.0);
    s.roughness = 0.6;
    s.metallic = 0.0;
    s.translucency = 0.0;
    s.matFlags = RT_MAT_FLAG_OPAQUE;
    s.matClass = RT_MAT_CLASS_DEFAULT;
    s.isDynamic = false;

    if (instId >= g_frame.sceneCounts.x) return s;
    RayInstanceInfo inst = g_instances[instId];
    s.isDynamic = (inst.flags & (RT_INST_FLAG_DYNAMIC_ACTOR | RT_INST_FLAG_SKINNED | RT_INST_FLAG_FP_BODY)) != 0u;

    float triAreaWorld = 16.0;
    float blendWeight = 0.0;
    if (inst.vbSrvIdx != RT_INVALID_INDEX) {
        RayVertex v0, v1, v2;
        FetchHitVertices(inst, primIdx, v0, v1, v2);
        float w0 = 1.0 - bary.x - bary.y;

        float3 p0 = mul(objToWorld, float4(v0.pos, 1.0));
        float3 p1 = mul(objToWorld, float4(v1.pos, 1.0));
        float3 p2 = mul(objToWorld, float4(v2.pos, 1.0));
        float3 e1 = p1 - p0;
        float3 e2 = p2 - p0;
        float3 crossE = cross(e1, e2);
        triAreaWorld = max(0.5 * length(crossE), 1e-4);
        s.geoNormal = SafeNormalize(crossE, -rayDir);
        if (dot(s.geoNormal, rayDir) > 0.0) s.geoNormal = -s.geoNormal;

        float3 n0 = RtUnpackOctNormal(v0.octNormal);
        float3 n1 = RtUnpackOctNormal(v1.octNormal);
        float3 n2 = RtUnpackOctNormal(v2.octNormal);
        float3 nObj = SafeNormalize(n0 * w0 + n1 * bary.x + n2 * bary.y, float3(0.0, 0.0, 1.0));
        float3 nWorld = SafeNormalize(mul((float3x3)objToWorld, nObj), s.geoNormal);
        s.normal = dot(nWorld, s.geoNormal) < 0.0 ? -nWorld : nWorld;
        s.uv = v0.uv * w0 + v1.uv * bary.x + v2.uv * bary.y;
        blendWeight = RtUnpackRgba8(v0.colorBlend).a * w0
                    + RtUnpackRgba8(v1.colorBlend).a * bary.x
                    + RtUnpackRgba8(v2.colorBlend).a * bary.y;
    }

    // Ray-cone mip LOD (Akenine-Moller approximation) to eliminate distant reflection shimmer
    float lod = clamp(0.5 * log2(max(coneWidth * coneWidth * 65536.0 / triAreaWorld, 1.0)), 0.0, 6.0);

    // Tier-2 SO dynamic econ-skin atlas lookup (when uniformMatId indexes g_dynMatMeta)
    if ((inst.flags & RT_INST_FLAG_INDEXED) == 0u && s.isDynamic && inst.uniformMatId < g_passFlags.w) {
        RtDynMaterialMeta dm = g_dynMatMeta[inst.uniformMatId];
        if ((dm.flags & 1u) != 0u && dm.atlasUvRect.z > 0.0 && dm.atlasUvRect.w > 0.0) {
            float2 tileUv = dm.atlasUvRect.xy + frac(s.uv) * dm.atlasUvRect.zw;
            s.albedo = g_dynTexAtlas.SampleLevel(g_linearClampSampler, tileUv, min(lod, 3.0)).rgb;
        } else {
            s.albedo = dm.meanAlbedo;
        }
        s.roughness = 0.45;
        s.metallic = 0.05;
        if ((dm.flags & 2u) != 0u) s.emissive = s.albedo * 2.0;
        return s;
    }

    uint matId = FetchHitMaterialId(inst, primIdx);
    if (matId >= g_frame.sceneCounts.y) return s;
    RayMaterial mat = g_materials[matId];
    s.matFlags = RtMatFlags(mat);
    s.matClass = RtMatClass(mat);
    s.translucency = mat.translucency;

    uint albedoTex  = RtUnpackLo16(mat.albedo_normalTex);
    uint normalTex  = RtUnpackHi16(mat.albedo_normalTex);
    uint roughTex   = RtUnpackLo16(mat.roughMetal_emissiveTex);
    uint emisTex    = RtUnpackHi16(mat.roughMetal_emissiveTex);
    uint albedo2Tex = RtUnpackLo16(mat.albedo2_overrideIdx);
    uint overrideId = RtUnpackHi16(mat.albedo2_overrideIdx);
    uint addrU = RtMatAddrU(mat);
    uint addrV = RtMatAddrV(mat);

    float3 baseCol = mat.albedoTint.rgb;
    if (albedoTex != RT_INVALID_TEX16) {
        baseCol *= SampleBindlessTex(albedoTex, s.uv, addrU, addrV, lod).rgb;
    }
    if ((s.matFlags & RT_MAT_FLAG_TWO_WAY_BLEND) != 0u && albedo2Tex != RT_INVALID_TEX16) {
        float3 col2 = SampleBindlessTex(albedo2Tex, s.uv, addrU, addrV, lod).rgb;
        baseCol = lerp(baseCol, col2, saturate(blendWeight));
    }
    s.albedo = max(baseCol, 0.0);

    s.roughness = clamp(mat.roughnessScale > 0.0 ? mat.roughnessScale : 0.65, 0.04, 1.0);
    s.metallic  = saturate(mat.metallicScale);
    if (roughTex != RT_INVALID_TEX16) {
        // CS2 g_tRoughness is frequently single-channel BC4 (r,0,0,1) or I8-expanded (r,r,r,1):
        // always read .r (never .g, which is 0.0 on BC4!) and trust mat.metallicScale directly.
        float4 rm = SampleBindlessTex(roughTex, s.uv, addrU, addrV, lod);
        s.roughness = clamp(rm.r * (mat.roughnessScale > 0.0 ? mat.roughnessScale : 1.0), 0.04, 1.0);
    } else if ((s.matFlags & RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA) != 0u && normalTex != RT_INVALID_TEX16) {
        // Source 2 csgo_environment* packs linear roughness in normalTex.a (#335/#338).
        float nRough = SampleBindlessTex(normalTex, s.uv, addrU, addrV, lod).a;
        s.roughness = clamp(nRough * (mat.roughnessScale > 0.0 ? mat.roughnessScale : 1.0), 0.04, 1.0);
    }

    s.emissive = mat.emissiveHdr;
    if (emisTex != RT_INVALID_TEX16 && (s.matFlags & RT_MAT_FLAG_EMISSIVE) != 0u) {
        s.emissive *= SampleBindlessTex(emisTex, s.uv, addrU, addrV, lod).rgb;
    }

    // Apply live MaterialOverrideEntry + wet porous darkening so reflections reflect live edits immediately (#21/#34)
    float wetMult = 1.0;
    float emisScale = 1.0;
    float porosity = (s.matClass == RT_MAT_CLASS_WOOD || s.matClass == RT_MAT_CLASS_STONE_COBBLE ||
                      s.matClass == RT_MAT_CLASS_CONCRETE || s.matClass == RT_MAT_CLASS_ASPHALT ||
                      s.matClass == RT_MAT_CLASS_DIRT_SAND || s.matClass == RT_MAT_CLASS_CLOTH_FABRIC) ? 0.65 : 0.0;
    if (overrideId == RT_INVALID_TEX16) overrideId = s.matClass;
    if (overrideId < RT_MAX_MATERIAL_OVERRIDES) {
        MaterialOverrideEntry ov = g_matOverrides[overrideId];
        if (ov.albedoTintGain.a > 0.0) {
            s.albedo *= ov.albedoTintGain.rgb * ov.albedoTintGain.a;
        }
        if (ov.roughMetalPorosity.x > 0.0 || ov.roughMetalPorosity.y != 0.0) {
            s.roughness = clamp(s.roughness * max(ov.roughMetalPorosity.x, 0.0) + ov.roughMetalPorosity.y, 0.04, 1.0);
        }
        s.metallic = saturate(s.metallic + ov.roughMetalPorosity.z);
        if (ov.roughMetalPorosity.w >= 0.0) porosity = ov.roughMetalPorosity.w;
        if (ov.coatAnisoWet.z > 0.0) wetMult = ov.coatAnisoWet.z;
        if (ov.coatAnisoWet.w > 0.0) emisScale = ov.coatAnisoWet.w;
        if (ov.glassFoliage.z > 0.0) s.translucency = ov.glassFoliage.z;
    }
    s.emissive *= emisScale;
    float wet = saturate(g_weather.wetnessPuddle.x * wetMult);
    if (wet > 0.0 && porosity > 0.0 && s.metallic < 0.5) {
        // Porosity darkening applies to dielectrics only (never metals!)
        float darken = 1.0 - wet * porosity * saturate(g_weather.porosityRain.x) * (1.0 - s.metallic) * 0.45;
        s.albedo *= saturate(darken);
        s.roughness = lerp(s.roughness, max(g_weather.porosityRain.y, 0.05), wet * 0.6);
    }
    float cover = s.isDynamic ? 0.0
        : RtGroundCoverAt(g_scene, g_weather.groundCover, inst.flags, s.matFlags, s.pos, s.geoNormal);
    s.albedo = lerp(s.albedo, g_weather.groundCover.rgb, cover);
    s.metallic *= 1.0 - cover;
    s.emissive *= 1.0 - cover;
    s.roughness = lerp(s.roughness, 0.9, cover);
    return s;
}

// ----------------------------------------------------------------------------
// Inline Visibility & Hit-Point Shading (Direct Sun + Local + SHaRC + Smoke)
// ----------------------------------------------------------------------------
float3 TraceShadowTransmittance(float3 origin, float3 dir, float maxDist, uint traceMask) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = 0.1;
    ray.TMax = maxDist;

    float3 trans = float3(1.0, 1.0, 1.0);
    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(g_scene, RAY_FLAG_NONE, traceMask, ray);
    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            uint instId = q.CandidateInstanceID();
            if (instId < g_frame.sceneCounts.x) {
                RayInstanceInfo inst = g_instances[instId];
                if ((inst.flags & RT_INST_FLAG_EMISSIVE_ONLY) != 0u) continue;
                if ((inst.flags & RT_INST_FLAG_PARTICLE_SMOKE) != 0u) {
                    if ((g_passFlags.x & RT_REFL_FLAG_PARTICLE_SHADOWS) == 0u) continue;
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

// viewRough is the roughness of the surface the ray left. A highlight at the hit is never sharper than the
// lobe that sees it: one ray from a rough surface that lands in a mirror-sharp sun glint is a firefly.
// Mirrors (low viewRough) keep the glint exactly as it is.
float3 EvaluateHitLighting(RtHitSurface h, float3 viewDir, float viewRough, bool approximateSpecular, bool allowShadowRays) {
    float viewAlpha = viewRough * viewRough;
    float3 directDiffuse = float3(0.0, 0.0, 0.0);
    float3 L = h.emissive;
    float3 diffuseCol = h.albedo * (1.0 - h.metallic);
    float3 f0 = lerp(float3(0.04, 0.04, 0.04), h.albedo, h.metallic);
    float3 shadowOrig = h.pos + h.geoNormal * 0.25;

    // 1. Direct Sun + Alpha Foliage + Stained-Glass Colored Transmission
    float3 sunDir = SafeNormalize(g_hdri.sunDirAndRadius.xyz, float3(0.0, 0.0, 1.0));
    float3 sunCol = max(g_hdri.sunColorAndSolidAngle.rgb, 0.0);
    float NdotL = dot(h.normal, sunDir);
    bool isTransmissive = ((h.matFlags & RT_MAT_FLAG_TRANSMISSIVE) != 0u) || (h.matClass == RT_MAT_CLASS_FOLIAGE_LEAF);
    if ((NdotL > 0.0 || (isTransmissive && h.translucency > 0.01 && NdotL < 0.0)) && Luminance(sunCol) > 1e-5) {
        uint shadowMask = ((g_passFlags.x & RT_REFL_FLAG_PARTICLE_SHADOWS) != 0u)
                        ? RT_TRACE_WORLD_SHADOW : RT_TRACE_WORLD_SHADOW_NO_FX;
        float3 sunVis = allowShadowRays ? TraceShadowTransmittance(shadowOrig, sunDir, 16384.0, shadowMask) : float3(1.0, 1.0, 1.0);
        if (NdotL > 0.0) {
            float3 H = SafeNormalize(sunDir + viewDir, h.normal);
            float a = max(max(0.04, viewAlpha), h.roughness * h.roughness);
            float a2 = a * a;
            float NdotH = saturate(dot(h.normal, H));
            float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
            float D = a2 / max(RT_PI * d * d, 1e-5);
            float3 F = FresnelSchlick(f0, saturate(dot(viewDir, H)));
            float3 spec = F * D * 0.25;
            L += spec * sunCol * sunVis * NdotL;
            directDiffuse += RT_INV_PI * sunCol * sunVis * NdotL;
        } else if (isTransmissive && h.translucency > 0.01) {
            // Backlit foliage translucency so sunlit canopy glows in wet wood/puddles (#18)
            float backNdotL = saturate(-NdotL);
            float3 leafWarmth = lerp(float3(1.0, 1.0, 1.0), float3(1.10, 1.22, 0.55), saturate(g_weather.shelterFoliage.z));
            L += diffuseCol * leafWarmth * RT_INV_PI * sunCol * sunVis * backNdotL * h.translucency;
        }
    }

    // 2. Top-2 Local / Area / Doorway Portal Lights (O(1) WorldLightGrid when bound; linear fallback outside grid!)
    uint totalSceneLights = g_frame.modeAndFlags.w;
    if (totalSceneLights > 0u) {
        int bestIdx[2] = { -1, -1 };
        float bestScore[2] = { 0.0, 0.0 };
        float3 bestDir[2] = { float3(0, 0, 1), float3(0, 0, 1) };
        float bestDist[2] = { 0.0, 0.0 };
        float bestClearance[2] = { 16.0, 16.0 };
        float3 bestContrib[2] = { float3(0, 0, 0), float3(0, 0, 0) };

        bool useWorldGrid = ((g_passFlags.x & RT_REFL_FLAG_WORLD_LIGHT_GRID) != 0u) && (g_worldGridOriginAndSize.w > 0.0);
        uint gridBase = 0u;
        uint loopCount = min(totalSceneLights, 512u);
        if (useWorldGrid) {
            float cellSize = max(g_worldGridOriginAndSize.w, 16.0);
            int3 gc = int3(floor((h.pos - g_worldGridOriginAndSize.xyz) / cellSize));
            if (all(gc >= int3(0, 0, 0)) && all(gc < int3(RT_WORLD_GRID_X, RT_WORLD_GRID_Y, RT_WORLD_GRID_Z))) {
                uint cellIdx = (uint(gc.z) * RT_WORLD_GRID_Y + uint(gc.y)) * RT_WORLD_GRID_X + uint(gc.x);
                gridBase = cellIdx * RT_WORLD_CELL_STRIDE;
                loopCount = min(g_worldLightGrid[gridBase], RT_WORLD_CELL_MAX);
            } else {
                useWorldGrid = false;
            }
        }

        [loop]
        for (uint iter = 0u; iter < loopCount; ++iter) {
            uint li = useWorldGrid ? g_worldLightGrid[gridBase + 1u + iter] : iter;
            if (li >= totalSceneLights) continue;
            UnifiedLight ul = g_lights[li];
            uint typeAndFlags = asuint(ul.posAndType.w);
            // Skip directlight=0 GI-only fill portals in direct hit specular/diffuse (already accumulated in SHaRC!)
            if ((typeAndFlags & RT_LIGHT_FLAG_INDIRECT_ONLY) != 0u) continue;
            uint lType = typeAndFlags & 0xFFu;
            float3 lPos = ul.posAndType.xyz;
            // For rect doorway portals, pick representative point clamped onto rect
            if (lType == RT_LIGHT_TYPE_RECT_AREA || lType == RT_LIGHT_TYPE_EMISSIVE_CARD) {
                float3 lFwd = SafeNormalize(ul.dirAndConeOrW.xyz, float3(0.0, 0.0, -1.0));
                float3 lRight = SafeNormalize(ul.rightAndInnerOrH.xyz, float3(1.0, 0.0, 0.0));
                float3 lUp = cross(lFwd, lRight);
                float3 rel = h.pos - lPos;
                float uOff = clamp(dot(rel, lRight), -ul.dirAndConeOrW.w, ul.dirAndConeOrW.w);
                float vOff = clamp(dot(rel, lUp), -ul.rightAndInnerOrH.w, ul.rightAndInnerOrH.w);
                lPos += lRight * uOff + lUp * vOff;
            }
            float3 toL = lPos - h.pos;
            float d2 = dot(toL, toL);
            float maxR = max(ul.colorAndRange.w, 1.0);
            if (d2 >= maxR * maxR || d2 < 1e-6) continue;
            float dist = sqrt(d2);
            float3 lDir = toL / dist;
            float nl = saturate(dot(h.normal, lDir));
            if (nl <= 0.0) continue;

            // Match RtRestirDi.hlsl / RtSharcCache.hlsl bounded near-field attenuation & smooth range window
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
                // CS2 hanging lamp emitters sit inside/next to metal shades/bulbs: pull shadow TMax
                // cleanly outside fixture housing so reflected indoor rooms never flicker black!
                clearance = max(rad + 8.0, 16.0);
                if (lType == RT_LIGHT_TYPE_SPOT) {
                    float cosA = dot(-lDir, SafeNormalize(ul.dirAndConeOrW.xyz, float3(0, 0, -1)));
                    atten *= smoothstep(ul.dirAndConeOrW.w, max(ul.rightAndInnerOrH.w, ul.dirAndConeOrW.w + 1e-4), cosA);
                }
            }
            if (atten <= 1e-6) continue;
            float3 c = ul.colorAndRange.rgb * atten * nl;
            float score = Luminance(c);
            if (score > bestScore[0]) {
                bestScore[1] = bestScore[0]; bestIdx[1] = bestIdx[0]; bestDir[1] = bestDir[0];
                bestDist[1] = bestDist[0]; bestClearance[1] = bestClearance[0]; bestContrib[1] = bestContrib[0];
                bestScore[0] = score; bestIdx[0] = int(li); bestDir[0] = lDir;
                bestDist[0] = dist; bestClearance[0] = clearance; bestContrib[0] = c;
            } else if (score > bestScore[1]) {
                bestScore[1] = score; bestIdx[1] = int(li); bestDir[1] = lDir;
                bestDist[1] = dist; bestClearance[1] = clearance; bestContrib[1] = c;
            }
        }

        uint maxLocalShadows = min(g_dispatchMeta.w, 2u);
        [unroll]
        for (uint k = 0u; k < 2u; ++k) {
            if (bestIdx[k] < 0 || bestScore[k] <= 1e-5) continue;
            float3 vis = float3(1.0, 1.0, 1.0);
            uint lFlags = asuint(g_lights[bestIdx[k]].posAndType.w);
            float shadowMaxT = bestDist[k] - bestClearance[k];
            // Tiered deterministic visibility (0 Perf, 1 Balanced, 2 High/Offline) with fixture clearance
            if (k < maxLocalShadows && allowShadowRays && (lFlags & RT_LIGHT_FLAG_CASTS_SHADOW) != 0u && shadowMaxT > 0.25) {
                vis = TraceShadowTransmittance(shadowOrig, bestDir[k], shadowMaxT, RT_TRACE_WORLD_SHADOW_NO_FX);
            }
            float3 H_loc = SafeNormalize(bestDir[k] + viewDir, h.normal);
            float a_loc = max(max(0.08, viewAlpha), h.roughness * h.roughness);
            float a2_loc = a_loc * a_loc;
            float NdotH_loc = saturate(dot(h.normal, H_loc));
            float d_loc = NdotH_loc * NdotH_loc * (a2_loc - 1.0) + 1.0;
            float D_loc = min(a2_loc / max(RT_PI * d_loc * d_loc, 1e-5), 8.0);
            float3 F_loc = FresnelSchlick(f0, saturate(dot(viewDir, H_loc)));
            float3 specLoc = F_loc * D_loc * 0.25;
            L += specLoc * bestContrib[k] * vis;
            directDiffuse += RT_INV_PI * bestContrib[k] * vis;
        }
    }

    // 3. Multi-Bounce Indirect via SHaRC Surface Spatial Hash Cache (#50)
    // Note: sharc.rgb already stores average incident radiance (E / PI), matching RtSharcCache.hlsl!
    bool sharcHit = false;
    float4 sharc = QuerySharcRadianceCache(h.pos, h.normal, h.geoNormal, sharcHit);
    if (!sharcHit && allowShadowRays && h.geoNormal.z > -0.30) {
        // Zenith-biased open-sky probe clears opposite alley walls in narrow outdoor streets while
        // still hitting closed ceilings indoors (zero cellar blue-sky leak!).
        float3 skyProbeDir = SafeNormalize(h.geoNormal * 0.45 + float3(0.0, 0.0, 0.90), h.geoNormal);
        float openSky = TraceSkyVisibilityFast(shadowOrig, skyProbeDir, RT_TRACE_WORLD_SHADOW_NO_FX);
        if (openSky > 0.5) {
            sharc = float4(EvaluateEnvDiffuseSH9(h.normal) * (0.75 * RT_INV_PI), 0.75);
        }
    }
    // The cache already holds this spot's sun and lamp light as well as the bounce (RtSharcCache.hlsl deposits
    // both), so the sharp direct light above replaces that part of it instead of being added on top.
    L += diffuseCol * (sharcHit ? max(directDiffuse, sharc.rgb) : directDiffuse + sharc.rgb);

    // 4. Secondary Metallic/Glossy Specular Approximation at Hit Point (strictly indoor-safe!)
    // A continued bounce supplies this light itself. Adding a sky estimate
    // as well doubles glints and makes them depend on cache occupancy.
    if (approximateSpecular && (h.metallic > 0.2 || h.roughness < 0.25)) {
        float3 R = reflect(-viewDir, h.normal);
        float hitSkySpec = saturate(sharc.a * smoothstep(0.02, 0.14, sharc.a));
        float3 envSpec = SamplePrefilteredHdriSpec(R, h.roughness) * hitSkySpec
                       + sharc.rgb * (1.0 - hitSkySpec);
        float3 hitBrdf = EvaluateEnvBRDF(f0, h.roughness, saturate(dot(h.normal, viewDir)));
        L += envSpec * hitBrdf;
    }

    return max(L, 0.0);
}

// Analytical CS2 smoke volume attenuation along reflection ray [0, hitT].
float3 ApplySmokeVolumesAlongRay(float3 radiance, float3 origin, float3 dir, float hitT) {
    uint count = min(g_frame.sceneCounts.z, RT_MAX_SMOKES);
    if (count == 0u) return radiance;
    float transmittance = 1.0;
    float3 inScatter = float3(0.0, 0.0, 0.0);
    [loop]
    for (uint i = 0u; i < count; ++i) {
        RtSmokeVolume sv = g_smokes[i];
        float r = sv.centerAndRadius.w;
        if (r <= 1.0) continue;
        float3 oc = origin - sv.centerAndRadius.xyz;
        float b = dot(oc, dir);
        float c = dot(oc, oc) - r * r;
        float disc = b * b - c;
        if (disc <= 0.0) continue;
        float sq = sqrt(disc);
        float t0 = max(-b - sq, 0.0);
        float t1 = min(-b + sq, hitT);
        if (t1 <= t0) continue;
        float seg = t1 - t0;
        float opticalDepth = seg * max(sv.colorAndDensity.w, 0.004);
        float T = exp(-opticalDepth);
        inScatter += transmittance * (1.0 - T) * sv.colorAndDensity.rgb;
        transmittance *= T;
    }
    return radiance * transmittance + inScatter;
}

// ----------------------------------------------------------------------------
// Entry 1: BuildHiZCS — Conservative Closest-Depth Pyramid (Reverse-Z Safe)
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void BuildHiZCS(uint3 id : SV_DispatchThreadID) {
    uint2 dstDim = g_hizAndQueue.zw;
    if (id.x >= dstDim.x || id.y >= dstDim.y) return;

    uint2 srcDim = g_hizAndQueue.xy;
    bool rev = g_frame.depthParams.z > 0.5;

    // Mip 0 copy directly from g_hizSrcMip (bound to resolved gbufDepth for mip 0)
    if (srcDim.x == dstDim.x && srcDim.y == dstDim.y) {
        g_hizDstMipUav[id.xy] = g_hizSrcMip.Load(int3(id.xy, 0));
        return;
    }

    int2 base = int2(id.xy * 2u);
    int2 maxCoord = int2(srcDim) - 1;
    float d0 = g_hizSrcMip.Load(int3(min(base + int2(0, 0), maxCoord), 0));
    float d1 = g_hizSrcMip.Load(int3(min(base + int2(1, 0), maxCoord), 0));
    float d2 = g_hizSrcMip.Load(int3(min(base + int2(0, 1), maxCoord), 0));
    float d3 = g_hizSrcMip.Load(int3(min(base + int2(1, 1), maxCoord), 0));
    float best = rev ? max(max(d0, d1), max(d2, d3)) : min(min(d0, d1), min(d2, d3));

    // Conservative 3rd column/row on odd source dimensions so no blocker is skipped
    bool oddX = ((srcDim.x & 1u) != 0u) && (id.x + 1u == dstDim.x);
    bool oddY = ((srcDim.y & 1u) != 0u) && (id.y + 1u == dstDim.y);
    if (oddX) {
        float e0 = g_hizSrcMip.Load(int3(min(base + int2(2, 0), maxCoord), 0));
        float e1 = g_hizSrcMip.Load(int3(min(base + int2(2, 1), maxCoord), 0));
        best = rev ? max(best, max(e0, e1)) : min(best, min(e0, e1));
    }
    if (oddY) {
        float e0 = g_hizSrcMip.Load(int3(min(base + int2(0, 2), maxCoord), 0));
        float e1 = g_hizSrcMip.Load(int3(min(base + int2(1, 2), maxCoord), 0));
        best = rev ? max(best, max(e0, e1)) : min(best, min(e0, e1));
    }
    if (oddX && oddY) {
        float ec = g_hizSrcMip.Load(int3(min(base + int2(2, 2), maxCoord), 0));
        best = rev ? max(best, ec) : min(best, ec);
    }
    g_hizDstMipUav[id.xy] = best;
}

// ----------------------------------------------------------------------------
// Hi-Z Linear-HDR SSR Helper (Front-Face & Disocclusion Guarded)
// ----------------------------------------------------------------------------
bool TraceHiZSsr(float3 P, float3 Ng, float3 L, float viewDist, uint2 dims,
                 out float3 hitRad, out float hitDist) {
    hitRad = float3(0.0, 0.0, 0.0);
    hitDist = 0.0;
    bool rev = g_frame.depthParams.z > 0.5;

    // Project start and end of reflection ray into clip/UV+depth space
    float3 pStart = P + Ng * max(0.25, viewDist * 0.002);
    float maxLen = min(g_roughnessParams.w, 2400.0);
    float4 c0 = mul(g_frame.viewProj, float4(pStart, 1.0));
    if (c0.w <= 1e-4) return false;

    // Clamp ray before crossing near plane
    float4 cDir = mul(g_frame.viewProj, float4(L, 0.0));
    if (cDir.w < -1e-5) {
        float nearT = (c0.w - max(g_frame.cameraUpAndNear.w, 2.0)) / (-cDir.w);
        if (nearT <= 1.0) return false;
        maxLen = min(maxLen, nearT);
    }

    float4 c1 = mul(g_frame.viewProj, float4(pStart + L * maxLen, 1.0));
    if (c1.w <= 1e-4) return false;

    float3 ndc0 = c0.xyz / c0.w;
    float3 ndc1 = c1.xyz / c1.w;
    float2 uv0 = ndc0.xy * float2(0.5, -0.5) + 0.5;
    float2 uv1 = ndc1.xy * float2(0.5, -0.5) + 0.5;
    float z0 = ndc0.z * g_frame.depthParams.y + g_frame.depthParams.x;
    float z1 = ndc1.z * g_frame.depthParams.y + g_frame.depthParams.x;

    float2 dUv = uv1 - uv0;
    float pixLen = length(dUv * float2(dims));
    if (pixLen < 2.0) return false;

    // Clip ray segment to [margin, 1 - margin]
    float2 margin = 2.0 / float2(dims);
    float tClip = 1.0;
    if (dUv.x > 1e-6)  tClip = min(tClip, (1.0 - margin.x - uv0.x) / dUv.x);
    if (dUv.x < -1e-6) tClip = min(tClip, (margin.x - uv0.x) / dUv.x);
    if (dUv.y > 1e-6)  tClip = min(tClip, (1.0 - margin.y - uv0.y) / dUv.y);
    if (dUv.y < -1e-6) tClip = min(tClip, (margin.y - uv0.y) / dUv.y);
    tClip = saturate(tClip);
    if (tClip <= 1e-4) return false;

    float3 rayOriginScreen = float3(uv0, z0);
    float3 rayDeltaScreen  = float3(dUv, z1 - z0) * tClip;

    int maxMip = int(min(g_dispatchMeta.x > 0u ? g_dispatchMeta.x - 1u : 0u, 6u));
    int mip = 0;
    // Start 4 pixels clear of starting surface to prevent grazing cobble/tile/slat self-hits
    float t = 4.0 / max(pixLen * tClip, 1.0);
    float lastT = 0.0;
    bool hit = false;
    uint maxSteps = clamp(g_dispatchMeta.z, 16u, 48u);

    [loop]
    for (uint step = 0u; step < maxSteps && t < 1.0; ++step) {
        float3 pos = rayOriginScreen + rayDeltaScreen * t;
        if (any(pos.xy < margin) || any(pos.xy > 1.0 - margin)) break;

        uint2 mipDim = max(dims >> uint(mip), uint2(1u, 1u));
        int2 cell = clamp(int2(pos.xy * float2(mipDim)), int2(0, 0), int2(mipDim) - 1);
        float hizZ = g_hizDepth.Load(int3(cell, mip));

        bool behind = rev ? (pos.z < hizZ) : (pos.z > hizZ);
        if (behind && !IsSkyDepth(hizZ)) {
            if (mip == 0) {
                // Refine hit with 4-step binary search at mip 0
                float lo = lastT, hi = t;
                [unroll]
                for (uint b = 0u; b < 4u; ++b) {
                    float mid = 0.5 * (lo + hi);
                    float3 mp = rayOriginScreen + rayDeltaScreen * mid;
                    int2 mc = clamp(int2(mp.xy * float2(dims)), int2(0, 0), int2(dims) - 1);
                    float mz = g_hizDepth.Load(int3(mc, 0));
                    bool mb = rev ? (mp.z < mz) : (mp.z > mz);
                    if (mb && !IsSkyDepth(mz)) hi = mid; else lo = mid;
                }
                t = hi;
                hit = true;
                break;
            }
            // Drop mip level to step carefully near potential surface
            mip = max(mip - 1, 0);
            t = lastT + (t - lastT) * 0.25;
        } else {
            lastT = t;
            float cellStep = max(1.0 / float(max(mipDim.x, mipDim.y)), 0.002);
            float dt = cellStep / max(length(rayDeltaScreen.xy), 1e-4);
            t += clamp(dt, 1.0 / max(pixLen * tClip, 1.0), 0.12);
            mip = min(mip + 1, maxMip);
        }
    }

    if (!hit) return false;

    float3 hitScreen = rayOriginScreen + rayDeltaScreen * t;
    int2 hitPx = clamp(int2(hitScreen.xy * float2(dims)), int2(0, 0), int2(dims) - 1);
    float sceneDepth = g_gbufDepth.Load(int3(hitPx, 0));
    if (IsSkyDepth(sceneDepth)) return false;

    uint hitMeta = g_gbufMatMetaNg.Load(int3(hitPx, 0));
    const uint invalidSsr = RT_GBUF_FLAG_VIEWMODEL | RT_GBUF_FLAG_DYNAMIC_ACTOR |
                            RT_GBUF_FLAG_SKINNED | RT_GBUF_FLAG_DISOCCLUDED;
    if ((hitMeta & invalidSsr) != 0u) return false;

    float3 hitWorldRay   = ReconstructWorldPos(hitScreen.xy, hitScreen.z, false);
    float3 hitWorldScene = ReconstructWorldPos(hitScreen.xy, sceneDepth, false);
    float sceneDist = length(hitWorldScene - g_frame.cameraPosAndTime.xyz);
    float travelDist = length(hitWorldScene - P);
    // Reject near-field grazing floor/ridge self-intersections (< 16 HU) so DXR traces clean reflections!
    if (travelDist < max(16.0, viewDist * 0.04)) return false;
    float thickness = clamp(sceneDist * 0.015, 2.5, 16.0);
    if (length(hitWorldRay - hitWorldScene) > thickness) return false;

    // Front-face normal check: reject hits from behind an object (critical for oblique glass/enemy!)
    float3 hitNormal = SafeNormalize(g_gbufNormalRoughness.Load(int3(hitPx, 0)).xyz, float3(0, 0, 1));
    if (dot(hitNormal, -L) <= 0.20) return false;

    // Reproject hit into previous-frame linear HDR buffer via locked IN_MV convention (prevUv = currUv + mv, #49)
    float2 hitMv = g_gbufMotionVec.Load(int3(hitPx, 0)).xy;
    float2 prevUv = hitScreen.xy + hitMv;
    if (any(prevUv < margin) || any(prevUv > 1.0 - margin)) return false;

    // A filtered history lookup straddling a shelf lip can pick up the
    // bright wall behind it. Validate the full footprint in the current
    // frame, otherwise trace this ray against geometry.
    int2 corner = int2(floor(hitScreen.xy * float2(dims) - 0.5));
    [unroll]
    for (int tap = 0; tap < 4; ++tap) {
        int2 at = corner + int2(tap & 1, tap >> 1);
        if (any(at < 0) || any(at >= int2(dims))) return false;
        uint m = g_gbufMatMetaNg.Load(int3(at, 0));
        float z = g_gbufDepth.Load(int3(at, 0));
        if ((m & invalidSsr) != 0u || IsSkyDepth(z)) return false;
        float3 pTap = ReconstructWorldPos((float2(at) + 0.5) / float2(dims), z, false);
        if (abs(dot(pTap - hitWorldScene, hitNormal)) > max(0.35, sceneDist * 0.002)) return false;
    }
    float3 rad = g_prevLitHdr.SampleLevel(g_linearClampSampler, prevUv, 0.0).rgb;
    if (!all(isfinite(rad))) return false;

    hitRad = max(rad, 0.0);
    hitDist = max(travelDist, 0.1);
    return true;
}

// ----------------------------------------------------------------------------
// Entry 2: ClassifyAndSsrCS — Lobe Selection, NRD Packing, SSR & Ray Queueing
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void ClassifyAndSsrCS(uint3 id : SV_DispatchThreadID) {
    uint2 dims = g_frame.renderDims.xy;
    if (id.x >= dims.x || id.y >= dims.y) return;

    int2 px = int2(id.xy);
    float rawDepth = g_gbufDepth.Load(int3(px, 0));
    uint matMeta = g_gbufMatMetaNg.Load(int3(px, 0));
    bool isViewmodel  = (matMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;
    if (IsPixelSky(rawDepth, isViewmodel)) {
        g_outSpecRadHitDist[px]   = 0.0;
        g_outDenoiseNormRough[px] = NRD_FrontEnd_PackNormalAndRoughness(float3(0, 0, 1), 1.0, 0u);
        g_outSpecValidMask[px]    = 0u;
        return;
    }

    bool isFoliage      = (matMeta & RT_GBUF_FLAG_FOLIAGE) != 0u;
    bool isDynamicActor = (matMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u;
    bool isCloth        = ((matMeta & RT_GBUF_FLAG_CLOTH) != 0u) ||
                          ((matMeta & RT_GBUF_CLASS_MASK) == RT_MAT_CLASS_CLOTH_FABRIC);
    bool isOffline      = (g_frame.modeAndFlags.x == RT_QUALITY_OFFLINE);

    float2 uv = (float2(px) + 0.5) / float2(dims);
    float3 P = ReconstructWorldPos(uv, rawDepth, isViewmodel);
    float3 V = SafeNormalize(g_frame.cameraPosAndTime.xyz - P, float3(0, 0, 1));
    float viewDist = length(g_frame.cameraPosAndTime.xyz - P);

    float4 normRough = g_gbufNormalRoughness.Load(int3(px, 0));
    float3 N_base = SafeNormalize(normRough.xyz, V);
    if (dot(N_base, V) < -0.15) N_base = -N_base;
    float3 Ng = SanitizeGeoNormal(matMeta, N_base, V);
    float  r_base = clamp(normRough.w, 0.02, 1.0);

    float4 specF0M = g_gbufSpecularF0Metal.Load(int3(px, 0));
    float3 F0_base = saturate(specF0M.rgb);
    float  metallic = saturate(specF0M.a);

    // Unpack RtMaterialOverride u3 (coatNormal.xyz, coatWeight) & u4 (coatRough, coatF0, signedAniso, puddleMask)
    float4 coatRoughF0Aniso = g_gbufCoatAniso.Load(int3(px, 0));
    float4 coatNormWeight   = g_gbufCoatNormal.Load(int3(px, 0));
    float  coatWeight       = saturate(coatNormWeight.w);
    float  r_coat           = clamp(coatRoughF0Aniso.r, max(g_sharcExtra.z, 0.015), 1.0);
    float  puddleMask       = saturate(coatRoughF0Aniso.w);
    float  anisotropy       = clamp(coatRoughF0Aniso.b, -0.95, 0.95);
    float3 N_coat           = SafeNormalize(coatNormWeight.xyz, N_base);
    if (dot(N_coat, V) < -0.15) N_coat = -N_coat;

    bool isGlassProxy = IsGlassSurface(matMeta, isViewmodel, coatWeight, coatRoughF0Aniso.g,
                                       puddleMask, metallic, r_coat);

    float3 F_coat_brdf, F_base_brdf;
    ComputeDualLobeBrdf(V, N_base, r_base, F0_base, metallic,
                        N_coat, r_coat, coatRoughF0Aniso.g, coatWeight, puddleMask,
                        F_coat_brdf, F_base_brdf);

    float rFadeStart, rFadeEnd;
    ComputeEffectiveRoughnessFade(metallic, isOffline, rFadeStart, rFadeEnd);
    float coatFadeEnd = isOffline ? 1.01 : max(g_roughnessParams.y, g_roughnessParams.x + 0.02);

    bool coatGlossy = (coatWeight > 0.05) && (r_coat < coatFadeEnd);
    bool baseGlossy = (r_base < rFadeEnd) || isGlassProxy;

    // Active traced lobe decision (puddles & glass route 100% cleanly to flat N_coat / glass lobe!)
    bool traceAny     = isOffline || coatGlossy || baseGlossy;
    bool pureCoatTrace = false;
    bool isDualGlossy  = false;
    ClassifyReflectionLobes(isGlassProxy, coatGlossy, baseGlossy, coatWeight, puddleMask, metallic,
                            r_coat, r_base, N_coat, N_base, pureCoatTrace, isDualGlossy);

    bool isCoatLobe   = false;
    bool selectedCoat = false;
    bool traceBothLayers = isDualGlossy;

    float2 rnd = SpatioTemporalSample2D(id.xy, g_frame.renderDims.z, g_frame.renderDims.w, 17u);
    float2 rndLobe = SpatioTemporalSample2D(id.xy, g_frame.renderDims.z, g_frame.renderDims.w, 73u);

    if (pureCoatTrace) {
        // Standing mirror puddles, wet dielectric cobbles/wood, and architectural glass:
        // 100% ray budget and denoiser normal go to flat N_coat / glass surface!
        isCoatLobe = true;
        selectedCoat = true;
    } else if (isDualGlossy) {
        // Different layers have different normals and hit distances. Keep the
        // dominant layer first every frame and trace the other one separately.
        // Almost identical layers can share one sample and the summed BRDF.
        float wc = Luminance(F_coat_brdf);
        float wb = Luminance(F_base_brdf);
        isCoatLobe = wc > wb;
        selectedCoat = isCoatLobe;
        if (dot(N_coat, N_base) > 0.985 && abs(r_coat - r_base) < 0.08) {
            isDualGlossy = false;
        } else if (isOffline) {
            float pCoat = clamp(wc / max(wc + wb, 1e-5), 0.15, 0.85);
            selectedCoat = (rndLobe.x < pCoat);
        }
    }

    float3 activeN = selectedCoat ? N_coat : N_base;
    float  activeR = selectedCoat ? r_coat : r_base;
    float  denoiseR = isCoatLobe ? r_coat : r_base;
    float3 denoiseN = isDualGlossy ? (isCoatLobe ? N_coat : N_base) : activeN;
    float  activeAniso = selectedCoat ? 0.0 : anisotropy;

    // Write lobe-matched NRD NormalRoughness + domain validation mask (#49 §4 / RtSvgf.hlsl:68)
    // 2-bit domainId: 0=World, 1=Viewmodel, 2=CoatLobe/Glass, 3=Foliage
    uint domainId = isViewmodel ? 1u : ((isGlassProxy || isCoatLobe) ? 2u : (isFoliage ? 3u : 0u));
    g_outDenoiseNormRough[px] = NRD_FrontEnd_PackNormalAndRoughness(denoiseN, denoiseR, domainId);

    uint validMask = (isViewmodel ? RT_SPEC_MASK_VIEWMODEL : 0u)
                   | (isCoatLobe  ? RT_SPEC_MASK_COAT_LOBE : 0u)
                   | (isGlassProxy ? RT_SPEC_MASK_GLASS    : 0u)
                   | (traceBothLayers ? RT_SPEC_MASK_DUAL : 0u);
    g_outSpecValidMask[px] = validMask;

    if (!traceAny) {
        // Rough matte surface: 0 reflection rays, analytic indoor-safe IBL in Resolve
        g_outSpecRadHitDist[px] = 0.0;
        return;
    }

    // Half-res checkerboard in RT_QUALITY_PERF (always trace glass & mirror puddles at full res).
    // Stamp RT_SPEC_MASK_UNTRACED so SvgfSpecularTemporalCS reconstructs cleanly from 4-connected neighbors!
    if ((g_passFlags.x & RT_REFL_FLAG_HALF_RES) != 0u && !isOffline && !isGlassProxy &&
        activeR > 0.08 && !(coatGlossy && r_coat <= 0.08)) {
        uint checker = (id.x ^ id.y ^ g_frame.renderDims.z) & 1u;
        if (checker != 0u) {
            // A thin lip can disappear every other frame if neither side
            // of it is a valid reconstruction source. Keep those rays.
            static const int2 taps[4] = {int2(-1,0), int2(1,0), int2(0,-1), int2(0,1)};
            uint support = 0u;
            [unroll]
            for (uint i = 0u; i < 4u; ++i) {
                int2 q = px + taps[i];
                if (any(q < 0) || any(q >= int2(dims))) continue;
                float d = g_gbufDepth.Load(int3(q, 0));
                if (IsPixelSky(d, isViewmodel)) continue;
                uint m = g_gbufMatMetaNg.Load(int3(q, 0));
                if (((m ^ matMeta) & (RT_GBUF_CLASS_MASK | RT_GBUF_FLAG_VIEWMODEL | RT_GBUF_FLAG_DYNAMIC_ACTOR)) != 0u) continue;
                float3 qP = ReconstructWorldPos((float2(q) + 0.5) / float2(dims), d, isViewmodel);
                if (abs(dot(qP - P, Ng)) <= max(0.40, viewDist * 0.002)) ++support;
            }
            if (support < 2u) checker = 0u;
        }
        if (checker != 0u) {
            // Supply current surface motion for the reconstructed value.
            // A skipped pixel has no virtual hit from this frame.
            if ((g_passFlags.x & RT_REFL_FLAG_WRITE_VIRTUAL_MV) != 0u)
                g_outSpecVirtualMv[px] = g_gbufMotionVec.Load(int3(px, 0)).xy;
            g_outSpecValidMask[px] = validMask | RT_SPEC_MASK_UNTRACED;
            g_outSpecRadHitDist[px] = float4(0.0, 0.0, 0.0, 0.0);
            return;
        }
    }

    // GGX VNDF importance-sampled reflection ray in tangent frame
    float3 T, B;
    BuildOrthonormalBasis(activeN, T, B);
    float3 V_local = float3(dot(V, T), dot(V, B), max(dot(V, activeN), 1e-4));
    float ax, ay;
    ComputeAnisoAlpha(activeR, activeAniso, ax, ay);
    float spread = RtReflectionSlopeScale(activeR, isOffline);
    ax *= spread;
    ay *= spread;
    bool  isPath = isOffline || (g_passFlags.x & RT_REFL_FLAG_PATH_TRACED) != 0u;
    float trim = ComputeVndfTrim(activeR, isPath, isGlassProxy);

    float3 H_local = SampleGGXVNDF(V_local, ax, ay, rnd, trim);
    float3 H = SafeNormalize(T * H_local.x + B * H_local.y + activeN * H_local.z, activeN);
    float3 L = reflect(-V, H);

    // Geometric horizon guard: prevent normal-mapped plank crevices from shooting into floor
    if (dot(L, Ng) <= 0.002) {
        float2 rnd2 = frac(rnd + float2(0.5, 0.5));
        H_local = SampleGGXVNDF(V_local, ax, ay, rnd2, trim);
        H = SafeNormalize(T * H_local.x + B * H_local.y + activeN * H_local.z, activeN);
        L = reflect(-V, H);
        if (dot(L, Ng) <= 0.002) {
            L = SafeNormalize(reflect(-V, Ng), Ng);
        }
    }

    // Hybrid Hi-Z Linear-HDR SSR Pre-Pass:
    // Bypass SSR for mirrors, standing puddles, glass, metals, and grazing rays so they ALWAYS
    // trace exact DXR 1.1 rays (zero floor/shutter/kickplate SSR self-hits or off-screen dropouts!).
    bool useSsr = ((g_passFlags.x & RT_REFL_FLAG_USE_SSR) != 0u) && !isOffline && !isGlassProxy &&
                  !isViewmodel && !isDynamicActor && !traceBothLayers && !selectedCoat &&
                  (activeR >= 0.18) && (puddleMask <= 0.15) && (metallic <= 0.40) &&
                  (dot(V, Ng) > 0.22) && (dot(L, Ng) > 0.12);
    if (useSsr) {
        float3 ssrRad;
        float ssrDist;
        if (TraceHiZSsr(P, Ng, L, viewDist, dims, ssrRad, ssrDist)) {
            // Single base lobe only. Trace wet and layered surfaces in the scene.
            float3 demod = ssrRad;
            // Energy-preserving compensation for truncated VNDF tail + roughness-adaptive firefly clamp
            demod *= (1.0 / max(1.0 - trim * 0.5, 0.5));
            demod = SoftClampSpecularFirefly(demod, activeR, isOffline, isGlassProxy);
            g_outSpecRadHitDist[px] = float4(demod, ssrDist);

            if ((g_passFlags.x & RT_REFL_FLAG_WRITE_VIRTUAL_MV) != 0u) {
                // Corrected virtual reflection point sign P_virt = P - V * hitDist (#33 §4)
                // and locked IN_MV convention mv = prevUv - currUv (#49 / RtSvgf.hlsl:46)
                float3 P_virt = P - V * ssrDist;
                float4 prevClip = mul(g_frame.prevViewProj, float4(P_virt, 1.0));
                float2 prevUv = (prevClip.xy / max(abs(prevClip.w), 1e-6)) * float2(0.5, -0.5) + 0.5;
                g_outSpecVirtualMv[px] = (prevClip.w > 1e-4) ? (prevUv - uv) : g_gbufMotionVec.Load(int3(px, 0)).xy;
            }
            return;
        }
    }

    // Queue compact 8-byte ray for coherent DXR ExecuteIndirect dispatch
    uint slot = 0u;
    g_outCounterUav.InterlockedAdd(0u, 1u, slot);
    if (slot < g_dispatchMeta.y) {
        uint rayFlags = (isCoatLobe   ? 1u : 0u)
                      | (isDualGlossy ? 2u : 0u)
                      | (isGlassProxy ? 4u : 0u)
                      | (isViewmodel  ? 8u : 0u)
                      | (selectedCoat ? 16u : 0u);
        g_outRayQueueUav[slot] = PackRayItem(id.xy, rayFlags, L);
    }
    g_outSpecRadHitDist[px] = float4(0.0, 0.0, 0.0, 0.0);
}

// ----------------------------------------------------------------------------
// Entry 3: PrepareIndirectCS — Atomic Ray Count -> D3D12_DISPATCH_ARGUMENTS
// ----------------------------------------------------------------------------
[numthreads(1, 1, 1)]
void PrepareIndirectCS(uint3 id : SV_DispatchThreadID) {
    uint count = min(g_rayCounterSrv.Load(0u), g_dispatchMeta.y);
    uint groupsX = (count + 63u) >> 6u;
    g_outIndirectArgsUav.Store3(0u, uint3(RtQueueGroupsX(groupsX), RtQueueGroupsY(groupsX), 1u));
}

// ----------------------------------------------------------------------------
// Entry 4: TraceReflectionsCS — ExecuteIndirect Coherent DXR 1.1 Reflection Pass
// ----------------------------------------------------------------------------
[numthreads(64, 1, 1)]
void TraceReflectionsCS(uint3 id : SV_DispatchThreadID) {
    uint totalRays = min(g_rayCounterSrv.Load(0u), g_dispatchMeta.y);
    uint rayIndex = RtQueueIndex(id.x, id.y, 64u);
    if (rayIndex >= totalRays) return;

    RtReflectionRayItem item = g_rayQueueSrv[rayIndex];
    uint2 uPx;
    uint rayFlags;
    float3 L;
    UnpackRayItem(item, uPx, rayFlags, L);
    int2 px = int2(uPx);
    uint2 dims = g_frame.renderDims.xy;
    if (uPx.x >= dims.x || uPx.y >= dims.y) return;

    bool isCoatLobe     = (rayFlags & 1u) != 0u;
    bool isDualGlossy   = (rayFlags & 2u) != 0u;
    bool isGlassProxy   = (rayFlags & 4u) != 0u;
    bool isViewmodel    = (rayFlags & 8u) != 0u;
    bool selectedCoat   = (rayFlags & 16u) != 0u;
    bool isOffline      = (g_frame.modeAndFlags.x == RT_QUALITY_OFFLINE);

    float rawDepth = g_gbufDepth.Load(int3(px, 0));
    uint matMeta   = g_gbufMatMetaNg.Load(int3(px, 0));
    bool isDynamicActor = (matMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u;
    float2 uv      = (float2(px) + 0.5) / float2(dims);
    float3 P       = ReconstructWorldPos(uv, rawDepth, isViewmodel);
    float3 V       = SafeNormalize(g_frame.cameraPosAndTime.xyz - P, float3(0, 0, 1));
    float viewDist = length(g_frame.cameraPosAndTime.xyz - P);

    float4 normRough = g_gbufNormalRoughness.Load(int3(px, 0));
    float3 N_base    = SafeNormalize(normRough.xyz, V);
    if (dot(N_base, V) < -0.15) N_base = -N_base;
    float3 Ng        = SanitizeGeoNormal(matMeta, N_base, V);
    float  r_base    = clamp(normRough.w, 0.02, 1.0);
    float4 specF0M          = g_gbufSpecularF0Metal.Load(int3(px, 0));
    float  metallic         = saturate(specF0M.a);
    float4 coatRoughF0Aniso = g_gbufCoatAniso.Load(int3(px, 0));
    float4 coatNormWeight   = g_gbufCoatNormal.Load(int3(px, 0));
    float  coatWeight       = saturate(coatNormWeight.w);
    float  r_coat           = clamp(coatRoughF0Aniso.r, max(g_sharcExtra.z, 0.015), 1.0);
    float  puddleMask       = saturate(coatRoughF0Aniso.w);
    float3 N_coat           = SafeNormalize(coatNormWeight.xyz, N_base);
    if (dot(N_coat, V) < -0.15) N_coat = -N_coat;

    float activeR  = selectedCoat ? r_coat : r_base;

    // Safe geometric-normal origin offset: clears G-Buffer vs TLAS prop/door/mullion depth offsets
    // while preserving tight boot/prop contact (< 0.4 HU at 200 HU).
    float nBias = isGlassProxy ? max(0.40, viewDist * 0.0020) : max(0.30, viewDist * 0.0016);
    float vBias = isGlassProxy ? max(0.15, viewDist * 0.0008) : max(0.12, viewDist * 0.0006);
    // Keep a distant character's ray on the same side of nearby clothing.
    // Map-scale offsets can jump over another limb before traversal begins.
    if (isDynamicActor && !isGlassProxy) {
        nBias = min(nBias, 0.50);
        vBias = min(vBias, 0.20);
    }
    if (!isGlassProxy && !isDynamicActor && !isViewmodel) {
        // Preserve sub-unit occluders where shelf panels meet a back wall.
        nBias = clamp(viewDist * 0.0002, 0.08, 0.25);
        vBias = clamp(viewDist * 0.0001, 0.03, 0.10);
    }
    float3 origin = P + Ng * nBias + V * vBias;

    // Viewmodel wall-clip guard (#26/#50): ensure viewmodel reflection origin stays on camera side of walls
    if (isViewmodel) {
        RayDesc wallRay;
        wallRay.Origin = g_frame.cameraPosAndTime.xyz;
        wallRay.Direction = SafeNormalize(P - g_frame.cameraPosAndTime.xyz, -V);
        wallRay.TMin = 0.1;
        wallRay.TMax = max(viewDist, 0.2);
        RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> wq;
        wq.TraceRayInline(g_scene, RAY_FLAG_NONE, RT_TRACE_VM_WALL_GUARD, wallRay);
        while (wq.Proceed()) {}
        if (wq.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            origin = wallRay.Origin + wallRay.Direction * max(0.5, wq.CommittedRayT() - 1.5);
        }
    }

    // In Phase 6 Offline mode, trace 4 stratified GGX samples per chunk (matching Direct & Offline GI's
    // 4 spp/chunk -> true 32 SPP across all lobes at offline_spp=32 instead of 8-spp under-sampling!).
    // Keep the four weapon samples. Only distinct wet/enamel layers
    // require a second world ray. Pair the two lobes rather than switching
    // between them across frames.
    bool paired = isDualGlossy && !isOffline;
    uint sampleCount = (isOffline || isViewmodel) ? 4u : (paired ? 2u : 1u);
    float anisotropy = clamp(coatRoughF0Aniso.b, -0.95, 0.95);
    bool  isPath = isOffline || (g_passFlags.x & RT_REFL_FLAG_PATH_TRACED) != 0u;

    float3 F_coat_brdf = float3(0.0, 0.0, 0.0);
    float3 F_base_brdf = float3(0.0, 0.0, 0.0);
    float  pCoat = 0.5;
    if (isDualGlossy) {
        ComputeDualLobeBrdf(V, N_base, r_base, saturate(specF0M.rgb), metallic,
                            N_coat, r_coat, coatRoughF0Aniso.g, coatWeight, puddleMask,
                            F_coat_brdf, F_base_brdf);
        float wc = Luminance(F_coat_brdf);
        float wb = Luminance(F_base_brdf);
        pCoat = paired ? 0.5 : clamp(wc / max(wc + wb, 1e-5), 0.15, 0.85);
    }

    float3 demodSum      = float3(0.0, 0.0, 0.0);
    // Guide reprojection with the nearest first hit. A single sky miss must
    // not pull a close reflection out to the ray limit in a multisample pixel.
    float primaryHitDist = g_roughnessParams.w;
    bool   hitDynamic    = false;

    [loop]
    for (uint s = 0u; s < sampleCount; ++s) {
        bool   sSelectedCoat = selectedCoat;
        float3 sDir          = L;
        float  sRough        = activeR;
        float  trim          = ComputeVndfTrim(activeR, isPath, isGlassProxy);

        if (s > 0u) {
            if (paired) {
                sSelectedCoat = (s & 1u) != 0u ? !selectedCoat : selectedCoat;
            } else if (isDualGlossy) {
                float2 rndLobeS = SpatioTemporalSample2D(uPx, g_frame.renderDims.z, g_frame.renderDims.w + s, 73u + s * 19u);
                sSelectedCoat = (rndLobeS.x < pCoat);
            }
            float3 sN     = sSelectedCoat ? N_coat : N_base;
            sRough        = sSelectedCoat ? r_coat : r_base;
            float  sAniso = sSelectedCoat ? 0.0 : anisotropy;

            float3 sT, sB;
            BuildOrthonormalBasis(sN, sT, sB);
            float3 sV_local = float3(dot(V, sT), dot(V, sB), max(dot(V, sN), 1e-4));
            float sAx, sAy;
            ComputeAnisoAlpha(sRough, sAniso, sAx, sAy);
            float sSpread = RtReflectionSlopeScale(sRough, isOffline);
            sAx *= sSpread;
            sAy *= sSpread;
            trim = ComputeVndfTrim(sRough, isPath, isGlassProxy);
            float2 rndS = SpatioTemporalSample2D(uPx, g_frame.renderDims.z, g_frame.renderDims.w + s, 17u + s * 29u);
            float3 sH_loc = SampleGGXVNDF(sV_local, sAx, sAy, rndS, trim);
            float3 sH = SafeNormalize(sT * sH_loc.x + sB * sH_loc.y + sN * sH_loc.z, sN);
            sDir = reflect(-V, sH);
            if (dot(sDir, Ng) <= 0.002) {
                float2 rndS2 = frac(rndS + float2(0.5, 0.5));
                sH_loc = SampleGGXVNDF(sV_local, sAx, sAy, rndS2, trim);
                sH = SafeNormalize(sT * sH_loc.x + sB * sH_loc.y + sN * sH_loc.z, sN);
                sDir = reflect(-V, sH);
                if (dot(sDir, Ng) <= 0.002) {
                    sDir = SafeNormalize(reflect(-V, Ng), Ng);
                }
            }
        }

        // Offline: full 4-bounce specular on glossy/mirrors/metals; 1 bounce + SHaRC on rough matte walls
        // (keeps 4 spp/chunk fast & TDR-safe while eliminating 8-spp wall grain!).
        uint maxBounces = isPath
                        ? ((sRough >= 0.45 && metallic < 0.20) ? 1u : clamp(g_passFlags.y, 1u, 4u))
                        : (((g_passFlags.x & RT_REFL_FLAG_ALLOW_MIRROR_B2) != 0u && sRough < 0.12) ? 2u : 1u);

        float3 accumRad   = float3(0.0, 0.0, 0.0);
        float3 throughput = float3(1.0, 1.0, 1.0);
        float3 curOrig    = origin;
        float3 curDir     = sDir;
        float  curRough   = sRough;
        float  sPrimaryHit = g_roughnessParams.w;

        [loop]
        for (uint bounce = 0u; bounce < maxBounces; ++bounce) {
            RayDesc ray;
            ray.Origin = curOrig;
            ray.Direction = curDir;
            float tMinB0 = isGlassProxy ? max(0.25, viewDist * 0.0008) : max(0.20, viewDist * 0.0006);
            if (isDynamicActor && !isGlassProxy) tMinB0 = min(tMinB0, 0.25);
            if (!isGlassProxy && !isDynamicActor && !isViewmodel) tMinB0 = 0.05;
            ray.TMin = (bounce == 0u) ? tMinB0 : 0.20;
            ray.TMax = g_roughnessParams.w;

            // Canonical #48 mask:
            // The visible character can occlude itself and other players. Only
            // the invisible first-person body enclosing the eye needs exclusion.
            uint traceMask = RT_TRACE_REFLECTION_OPAQUE;
            if (bounce == 0u) {
                if (isGlassProxy) {
                    traceMask = RT_TRACE_REFLECTION_GLASS0;
                } else if (isViewmodel || RtIsOwnBodyPixel(matMeta, P, g_frame.cameraPosAndTime.xyz)) {
                    traceMask &= ~RT_MASK_FP_BODY;
                }
            }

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

            bool escape = false;
            bool staticReceiver = !isDynamicActor && !isViewmodel && !isGlassProxy;
            if (bounce == 0u && q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
                float t = q.CommittedRayT();
                if (staticReceiver) {
                    if (t < 0.60)
                        escape = IsReceiverShell(q.CommittedInstanceID(), q.CommittedPrimitiveIndex(),
                            q.CommittedObjectToWorld3x4(), Ng, curDir, (curOrig - P) + curDir * t, t);
                } else {
                    escape = t < (isDynamicActor ? 0.60 : 2.5) && !q.CommittedTriangleFrontFace();
                }
            }
            if (escape) {
                ray.TMin = q.CommittedRayT() + (staticReceiver ? 0.015 : 0.35);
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

            if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
                // Sky / HDRI Miss
                float3 missRad = SampleHdriMiss(curDir, curRough, bounce == 0u || isPath);
                missRad = ApplySmokeVolumesAlongRay(missRad, curOrig, curDir, min(g_roughnessParams.w, 4096.0));
                accumRad += throughput * missRad;
                if (bounce == 0u) sPrimaryHit = g_roughnessParams.w;
                break;
            }

            float hitT = q.CommittedRayT();
            if (bounce == 0u) sPrimaryHit = hitT;

            float coneWidth = hitT * max(g_sharcExtra.x, 2.0 * tan(min(curRough * curRough * 1.25, 1.3)));
            RtHitSurface hit = EvaluateCommittedHit(
                q.CommittedInstanceID(), q.CommittedPrimitiveIndex(), q.CommittedTriangleBarycentrics(),
                q.CommittedObjectToWorld3x4(), curOrig, curDir, hitT, coneWidth);
            if (bounce == 0u && hit.isDynamic) hitDynamic = true;

            float2 rndHit = SpatioTemporalSample2D(uPx, g_frame.renderDims.z, g_frame.renderDims.w + s, 131u + bounce * 37u);
            bool continueSpecular = (bounce + 1u < maxBounces) && (isPath || hit.roughness < 0.15 || hit.metallic > 0.7);
            float3 hitRad = EvaluateHitLighting(hit, -curDir, curRough, !continueSpecular, true);
            hitRad = ApplySmokeVolumesAlongRay(hitRad, curOrig, curDir, hitT);
            if (!continueSpecular) {
                accumRad += throughput * hitRad;
                break;
            }

            // Accumulate direct/diffuse contribution at hit, then reflect specular throughput
            accumRad += throughput * hitRad;
            float3 hitF0 = lerp(float3(0.04, 0.04, 0.04), hit.albedo, hit.metallic);
            float3 bounceF = EvaluateEnvBRDF(hitF0, hit.roughness, saturate(dot(hit.normal, -curDir)));
            throughput *= bounceF;

            // Russian roulette after bounce 1 when path tracing
            if (isPath && bounce >= 1u) {
                float rr = clamp(max(throughput.r, max(throughput.g, throughput.b)), 0.05, 0.95);
                if (rndHit.y > rr) break;
                throughput /= rr;
            }

            float3 bT, bB;
            BuildOrthonormalBasis(hit.normal, bT, bB);
            float3 bV_loc = float3(dot(-curDir, bT), dot(-curDir, bB), max(dot(-curDir, hit.normal), 1e-4));
            float bAlpha = max(0.0025, hit.roughness * hit.roughness) * RtReflectionSlopeScale(hit.roughness, isOffline);
            float3 bH_loc = SampleGGXVNDF(bV_loc, bAlpha, bAlpha, rndHit, isPath ? 0.0 : 0.1);
            float3 bH = SafeNormalize(bT * bH_loc.x + bB * bH_loc.y + hit.normal * bH_loc.z, hit.normal);
            curDir = reflect(curDir, bH);
            if (dot(curDir, hit.geoNormal) <= 0.002) break;
            curOrig = hit.pos + hit.geoNormal * 0.15;
            curRough = max(curRough, hit.roughness);
        }

        // Lobe-matched demodulation (matches ResolveReflectionsCS re-multiplication exactly!)
        float3 sDemod = accumRad / max(1.0 - trim * 0.5, 0.5);
        if (isDualGlossy) {
            float  pSel  = sSelectedCoat ? pCoat : (1.0 - pCoat);
            float3 F_sel = sSelectedCoat ? F_coat_brdf : F_base_brdf;
            sDemod = (sDemod * (F_sel / max(pSel, 0.05))) / max(F_coat_brdf + F_base_brdf, 1e-3);
        }
        sDemod = SoftClampSpecularFirefly(sDemod, sRough, isOffline, isGlassProxy);
        demodSum += sDemod;
        // Keep the guide distance on the layer that supplied the normal.
        if (!paired || sSelectedCoat == selectedCoat)
            primaryHitDist = min(primaryHitDist, sPrimaryHit);
    }

    float invSamples = 1.0 / float(sampleCount);
    float3 demod = demodSum * invSamples;

    // Flag dynamic hit so denoiser / virtual reprojection suppresses moving-actor trails in glass
    if (hitDynamic) {
        g_outSpecValidMask[px] = g_outSpecValidMask[px] | RT_SPEC_MASK_DYNAMIC_HIT;
    }

    g_outSpecRadHitDist[px] = float4(demod, primaryHitDist);

    if ((g_passFlags.x & RT_REFL_FLAG_WRITE_VIRTUAL_MV) != 0u) {
        // Corrected virtual reflection point sign P_virt = P - V * hitDist (#33 §4)
        // and locked IN_MV convention mv = prevUv - currUv (#49 / RtSvgf.hlsl:46)
        float3 P_virt = P - V * primaryHitDist;
        float4 prevClip = mul(g_frame.prevViewProj, float4(P_virt, 1.0));
        float2 prevUv = (prevClip.xy / max(abs(prevClip.w), 1e-6)) * float2(0.5, -0.5) + 0.5;
        float2 surfaceMv = g_gbufMotionVec.Load(int3(px, 0)).xy;
        // Fall back to surface MV when dynamic actor moved or virtual point fell behind prev camera
        g_outSpecVirtualMv[px] = (!hitDynamic && prevClip.w > 1e-4) ? (prevUv - uv) : surfaceMv;
    }
}

// Physically occluded metallic IBL for untraced metals (metallic > 0.35 && (!tracedPixel || iblOnly)):
//   - Closed indoor rooms (wine cellar barrel racks/hoops, indoor steel beams): skyVis == 0 -> warm dark
//     SHaRC / local room bounce ONLY (0% outdoor daylight sky blowout -> eliminates #439 #1 pure-white racks!).
//   - Outdoor / recessed courtyard metals (Full Perf brass kickplates/doorknobs): skyVis > 0 -> smooth
//     prefiltered HDRI metallic IBL + courtyard bounce (0% #000000 black collapse!).
float3 EvaluateUntracedMetalIbl(float3 P, float3 V, float3 N_base, float3 Ng, float viewDist,
                                float r_base, float matAo, float3 curHdrRgb, float3 diffRgb,
                                bool isViewmodel) {
    float3 R_metal = reflect(-V, N_base);
    if (dot(R_metal, Ng) < 0.05) {
        R_metal = SafeNormalize(reflect(-V, Ng), Ng);
    }
    bool sharcHit = false;
    float4 sharc = QuerySharcRadianceCache(P, N_base, Ng, sharcHit);
    float skyVis = 0.0;
    float3 bounceIbl = float3(0.0, 0.0, 0.0);
    if (sharcHit) {
        skyVis = saturate(sharc.a * smoothstep(0.02, 0.14, sharc.a));
        bounceIbl = sharc.rgb;
    } else {
        // 1-hit opaque sky probe along upward-biased reflection ray with TMin=3.5 HU to clear recessed
        // prop/door kickplate shells; if an oblique ray grazes a side doorjamb, fall back once to a
        // normal-facing outward probe (clears doorframes while hitting enclosed cellar walls/ceilings 100%!).
        float3 probeDir = SafeNormalize(R_metal * 0.72 + float3(0.0, 0.0, 0.28), Ng);
        float3 probeOrig = P + Ng * max(1.0, viewDist * 0.002) + V * 0.15;
        uint probeMask = isViewmodel ? (RT_TRACE_WORLD_SHADOW_NO_FX & ~RT_MASK_FP_BODY)
                                     : RT_TRACE_WORLD_SHADOW_NO_FX;
        if (g_frame.sceneCounts.x > 0u) {
            RayDesc sRay;
            sRay.Origin = probeOrig;
            sRay.Direction = probeDir;
            sRay.TMin = 3.5;
            sRay.TMax = 8192.0;
            RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> sq;
            sq.TraceRayInline(g_scene, RAY_FLAG_NONE, probeMask, sRay);
            while (sq.Proceed()) {}
            if (sq.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
                skyVis = 0.75;
            } else {
                sRay.Direction = SafeNormalize(Ng * 0.72 + float3(0.0, 0.0, 0.28), Ng);
                sq.TraceRayInline(g_scene, RAY_FLAG_NONE, probeMask, sRay);
                while (sq.Proceed()) {}
                skyVis = (sq.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? 0.0 : 0.75;
            }
        }
        float3 safeAlbM = max(diffRgb, float3(0.18, 0.18, 0.18));
        bounceIbl = min(max(curHdrRgb, 0.0) / safeAlbM, float3(2.0, 2.0, 2.0)) * 0.45;
    }
    float3 envMetal = SamplePrefilteredHdriSpec(R_metal, r_base);
    if (Luminance(envMetal) < 1e-4) {
        envMetal = SampleHdriMiss(R_metal, r_base, false);
    }
    float envLum = Luminance(envMetal);
    float3 softEnv = (envLum > 1.8) ? (envMetal * (1.8 / envLum)) : envMetal;
    float3 combined = softEnv * (0.55 * skyVis) + bounceIbl * (1.0 - skyVis * 0.5);
    return max(combined, 0.0) * matAo;
}

// ----------------------------------------------------------------------------
// Entry 5: ResolveReflectionsCS — Post-Denoiser Re-Modulation & Unfogged HDR Composite
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void ResolveReflectionsCS(uint3 id : SV_DispatchThreadID) {
    uint2 dims = g_frame.renderDims.xy;
    if (id.x >= dims.x || id.y >= dims.y) return;

    int2 px = int2(id.xy);
    float rawDepth = g_gbufDepth.Load(int3(px, 0));
    uint matMeta = g_gbufMatMetaNg.Load(int3(px, 0));
    bool isViewmodel  = (matMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;
    if (IsPixelSky(rawDepth, isViewmodel)) return;

    bool isFoliage      = (matMeta & RT_GBUF_FLAG_FOLIAGE) != 0u;
    bool isDynamicActor = (matMeta & RT_GBUF_FLAG_DYNAMIC_ACTOR) != 0u;
    bool isCloth        = ((matMeta & RT_GBUF_FLAG_CLOTH) != 0u) ||
                          ((matMeta & RT_GBUF_CLASS_MASK) == RT_MAT_CLASS_CLOTH_FABRIC);
    bool isOffline      = (g_frame.modeAndFlags.x == RT_QUALITY_OFFLINE);

    float2 uv = (float2(px) + 0.5) / float2(dims);
    float3 P  = ReconstructWorldPos(uv, rawDepth, isViewmodel);
    float3 V  = SafeNormalize(g_frame.cameraPosAndTime.xyz - P, float3(0, 0, 1));
    float viewDist = length(g_frame.cameraPosAndTime.xyz - P);

    float4 normRough = g_gbufNormalRoughness.Load(int3(px, 0));
    float3 N_base    = SafeNormalize(normRough.xyz, V);
    if (dot(N_base, V) < -0.15) N_base = -N_base;
    float3 Ng        = SanitizeGeoNormal(matMeta, N_base, V);
    float  r_base    = clamp(normRough.w, 0.02, 1.0);
    float4 specF0M   = g_gbufSpecularF0Metal.Load(int3(px, 0));
    float3 F0_base   = saturate(specF0M.rgb);
    float  metallic  = saturate(specF0M.a);
    float4 diffAo    = g_gbufDiffuseAo.Load(int3(px, 0));
    float  matAo     = saturate(diffAo.a);

    float4 coatRoughF0Aniso = g_gbufCoatAniso.Load(int3(px, 0));
    float4 coatNormWeight   = g_gbufCoatNormal.Load(int3(px, 0));
    float  coatWeight       = saturate(coatNormWeight.w);
    float  r_coat           = clamp(coatRoughF0Aniso.r, max(g_sharcExtra.z, 0.015), 1.0);
    float  puddleMask       = saturate(coatRoughF0Aniso.w);
    float3 N_coat           = SafeNormalize(coatNormWeight.xyz, N_base);
    if (dot(N_coat, V) < -0.15) N_coat = -N_coat;

    bool isGlassProxy = IsGlassSurface(matMeta, isViewmodel, coatWeight, coatRoughF0Aniso.g,
                                       puddleMask, metallic, r_coat);

    float3 F_coat_brdf, F_base_brdf;
    ComputeDualLobeBrdf(V, N_base, r_base, F0_base, metallic,
                        N_coat, r_coat, coatRoughF0Aniso.g, coatWeight, puddleMask,
                        F_coat_brdf, F_base_brdf);

    float rFadeStart, rFadeEnd;
    ComputeEffectiveRoughnessFade(metallic, isOffline, rFadeStart, rFadeEnd);
    float coatFadeStart = isOffline ? 1.0  : g_roughnessParams.x;
    float coatFadeEnd   = isOffline ? 1.01 : max(g_roughnessParams.y, coatFadeStart + 0.02);

    bool coatGlossy  = (coatWeight > 0.05) && (r_coat < coatFadeEnd);
    bool baseGlossy  = (r_base < rFadeEnd) || isGlassProxy;
    bool tracedPixel = coatGlossy || baseGlossy || isOffline;

    bool pureCoatTrace = false;
    bool isDualGlossy  = false;
    ClassifyReflectionLobes(isGlassProxy, coatGlossy, baseGlossy, coatWeight, puddleMask, metallic,
                            r_coat, r_base, N_coat, N_base, pureCoatTrace, isDualGlossy);

    bool iblOnly = (g_passFlags.x & RT_REFL_FLAG_IBL_ONLY) != 0u;
    float4 curHdr = g_outLitOpaqueHdr[px];
    float specScale = max(g_glassParams.w, 0.0);

    // Zero-ray/occluded metallic EnvMap_Prefiltered IBL fallback when RT_FEAT_REFLECTIONS == 0 (e.g. Full Perf):
    // Prevents outdoor shadowed M=1 metals (brass kickplates/doorknobs) from collapsing to #000000 black
    // while keeping enclosed indoor cellar racks/hoops 100% immune to outdoor sky blowout!
    if (iblOnly) {
        if (metallic > 0.35) {
            float3 metalIbl = EvaluateUntracedMetalIbl(P, V, N_base, Ng, viewDist, r_base, matAo,
                                                       curHdr.rgb, diffAo.rgb, isViewmodel);
            float3 targetSpec = F_base_brdf * metalIbl;
            float3 addSpec = max(targetSpec - max(curHdr.rgb, 0.0) * 0.5, 0.0);
            g_outLitOpaqueHdr[px] = float4(curHdr.rgb + addSpec * specScale, curHdr.a);
        }
        return;
    }

    // Read specular radiance + world hit distance from t26 (denoiser output or raw rtSpecRadianceHitDist SRV)
    float4 specSample   = g_denoisedSpec.Load(int3(px, 0));
    float3 rtDemod      = max(specSample.rgb, 0.0);

    // Pixel-smooth, 100%-occluded specular fallback for untraced rough surfaces & rough-fade tails:
    // NEVER point-sample nearest-neighbor SHaRC or unoccluded envSpecularCube on primary dielectric
    // pixels after the denoiser (coarse 8..32 HU world-space cells straddling thin temple/cellar walls
    // stamp sharp unblurred voxel squares & cyan mortar speckles, and unoccluded sky cubes frost
    // shadowed actors/grazing walls!). For untraced M>0.35 metals (skipped by Perf/Balanced metal rFade),
    // EvaluateUntracedMetalIbl gates outdoor HDRI spec on SHaRC/TLAS skyVis so outdoor brass never turns
    // #000000 black AND enclosed indoor iron barrel racks/hoops NEVER turn #FFFFFF white!
    float3 smoothIbl;
    if (metallic > 0.35 && tracedPixel) {
        // Pure metals (e.g. shadowed brass kickplate) have diffuse=0 so curHdr==0 before reflections:
        // anchor fallback directly to traced rtDemod (never black zero!).
        smoothIbl = rtDemod * matAo;
    } else if (metallic > 0.35) {
        smoothIbl = EvaluateUntracedMetalIbl(P, V, N_base, Ng, viewDist, r_base, matAo,
                                             curHdr.rgb, diffAo.rgb, isViewmodel);
    } else {
        float3 safeAlb = max(diffAo.rgb, float3(0.18, 0.18, 0.18));
        float3 approxIrrad = min(max(curHdr.rgb, 0.0) / safeAlb, float3(3.0, 3.0, 3.0));
        smoothIbl = approxIrrad * (0.45 * matAo);
    }

    // Woven dielectric cloth micro-fiber absorption: dampens grazing GGX white sheen on rough uniforms/sleeves
    // while retaining subtle natural separation on backlit CTs (0.55 floor, #335/#337) and full specular on metals/glass/puddles.
    float clothIblAtten = (isCloth && metallic < 0.20)
                        ? lerp(1.0, 0.55, smoothstep(0.40, 0.70, r_base))
                        : 1.0;

    float3 iblBase = smoothIbl * clothIblAtten;
    float3 iblCoat = smoothIbl;

    float3 finalSpec = float3(0.0, 0.0, 0.0);
    if (isGlassProxy) {
        // Dark/coated architectural glass: 100% razor-sharp RT with combined double-pane Fresnel
        finalSpec = (F_coat_brdf + F_base_brdf) * rtDemod;
    } else if (pureCoatTrace) {
        // Standing mirror puddles & wet dielectric cobbles/wood: 100% traced water mirror on N_coat
        // + clean submerged rough substrate fallback!
        float wRt = isOffline ? 1.0 : (1.0 - smoothstep(coatFadeStart, coatFadeEnd, r_coat));
        finalSpec = F_coat_brdf * lerp(iblCoat, rtDemod, wRt) + F_base_brdf * iblBase;
    } else if (isDualGlossy) {
        float wRt = isOffline ? 1.0
                  : max(1.0 - smoothstep(coatFadeStart, coatFadeEnd, r_coat),
                        1.0 - smoothstep(rFadeStart, rFadeEnd, r_base));
        float3 F_dual = F_coat_brdf + F_base_brdf;
        float3 iblDual = (F_coat_brdf * iblCoat + F_base_brdf * iblBase) / max(F_dual, 1e-3);
        finalSpec = F_dual * lerp(iblDual, rtDemod, wRt);
    } else if (baseGlossy) {
        float wRt = isOffline ? 1.0 : (1.0 - smoothstep(rFadeStart, rFadeEnd, r_base));
        finalSpec = F_base_brdf * lerp(iblBase, rtDemod, wRt);
    } else {
        finalSpec = F_base_brdf * iblBase;
    }

    g_outLitOpaqueHdr[px] = float4(curHdr.rgb + max(finalSpec, 0.0) * specScale, curHdr.a);
}
