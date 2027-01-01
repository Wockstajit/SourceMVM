// ============================================================================
// RtDirectSun.hlsl — Independent DXR 1.1 Direct Sun Shadows & Unified Shading
// Target: SM 6.5 (-T cs_6_5 -O3, zero -enable-16bit-types)
//
// Features (#26 / #51 / #65):
//   - Soft angular-radius DXR sun cone sampling (STBN/R2 interactive, PMJ02/Sobol offline)
//   - Wind-refitted alpha-tested foliage (RT_MASK_CUTOUT_FOLIAGE, ZERO 12u sway-skip hack)
//   - Stained-glass RGB shadow transmittance (RT_MASK_STAINED_GLASS) + optional smoke FX
//   - ddx_fine/ddy_fine N_g silhouette clamp + Wachter/Binder ULP origin offset
//   - Low-poly curved-surface ray lift (NO 40u shift!)
//   - Unconditional authoritative camera->P_vm RT_MASK_STATIC_OPAQUE (0x01) viewmodel wall-clip
//     guard + separate 0x10 VM self-shadow & 0xA7/0x27 VM world-shadow queries
//   - Unified multi-scattering GGX + dual-lobe wet clearcoat + backlit foliage SSS BRDF
//   - Exact NRD SIGMA_SHADOW outputs: IN_PENUMBRA (R16F), IN_TRANSLUCENCY (RGBA8), Sync A sunVisOut (R16F)
//   - Bonus Phase-2 SVGF penumbra-aware fallback filter entry point (FilterDirectSunFallback)
// ============================================================================

#include "RtLightingAbi.h"

static const float RT_PI       = 3.14159265358979323846;
static const float RT_INV_PI   = 0.31830988618379067154;
static const float RT_TWO_PI   = 6.28318530717958647692;
static const float RT_FP16_MAX = 65504.0;

// Direct sun control flags (DirectSunConstants::sunConfig.w)
static const uint RT_SUN_FLAG_PARTICLE_FX     = 1u << 0;
static const uint RT_SUN_FLAG_STAINED_GLASS   = 1u << 1;
static const uint RT_SUN_FLAG_OFFLINE_ACCUM   = 1u << 2;
static const uint RT_SUN_FLAG_NRD_OCT_NORMAL  = 1u << 3;
static const uint RT_SUN_FLAG_USE_VM_GUARD    = 1u << 4;
static const uint RT_SUN_FLAG_DEFER_SHADOW_MOD = 1u << 5;

cbuffer DirectSunConstants : register(b0, space0) {
    RtLightingFrameParams g_frame;
    HdriLightingParams    g_hdri;
    // x = sunSamples (1..16), y = shadowSoftnessMul, z = maxRayDist, w = unused
    float4 g_sunParams;
    // x = biasScale (1.0 default), y = depthEpsScale, z = backlitSssStrength, w = asfloat(RT_SUN_FLAG_*)
    float4 g_sunFlagsAndBias;
};

// Space 0: Pass SRVs
RaytracingAccelerationStructure     g_scene           : register(t0, space0);
Texture2D<float>                    g_depth           : register(t1, space0);
Texture2D<float4>                   g_normalRoughness : register(t2, space0);
Texture2D<uint>                     g_matMetaNg       : register(t3, space0);
Texture2D<float4>                   g_diffuseAO        : register(t4, space0);
Texture2D<float4>                   g_specF0Metal      : register(t5, space0);
Texture2D<float4>                   g_coatNormalWeight : register(t6, space0); // xyz=signed world coatNormal, w=coatWeight (RtMaterialOverride u3)
Texture2D<float4>                   g_coatRoughF0Aniso : register(t7, space0); // x=coatRough, y=coatF0, z=modAniso, w=puddleMask (RtMaterialOverride u4)
Texture2D<float4>                   g_sssParams        : register(t8, space0); // rgb=sssColor, a=sssTransWeight
StructuredBuffer<RayInstanceInfo>   g_instances        : register(t9, space0);
StructuredBuffer<RayMaterial>       g_materials        : register(t10, space0);
Texture2D<float>                    g_rawPenumbraIn    : register(t11, space0); // Used by FilterDirectSunFallback
Texture2D<float>                    g_rawSunVisIn      : register(t12, space0); // Used by FilterDirectSunFallback

// Space 0: Pass UAVs
RWTexture2D<float>                  g_outPenumbra         : register(u0, space0); // NRD/SVGF IN_PENUMBRA (R16F: raw world hitDist when deferred)
RWTexture2D<float4>                 g_outTranslucency     : register(u1, space0); // NRD/SVGF IN_TRANSLUCENCY (RGBA8)
RWTexture2D<float>                  g_outSunVis           : register(u2, space0); // Sync A sunVisOut (R16F)
RWTexture2D<float4>                 g_outSunDiffuse       : register(u3, space0); // Demodulated diffuse + foliage SSS (RGBA16F)
RWTexture2D<float4>                 g_outSunSpecular      : register(u4, space0); // Specular + clearcoat radiance (RGBA16F)
RWTexture2D<float4>                 g_outSunUnshadowedHdr : register(u5, space0); // Pre-shadow linear HDR direct sun (diff*albedo + spec) for post-SVGF modulation

// Space 1..4: Bindless SM 6.5 RayScene tables (#48)
Texture2D<float4>                   g_bindlessTex[]    : register(t0, space1);
StructuredBuffer<RayVertex>         g_bindlessVb[]     : register(t0, space2);
StructuredBuffer<uint>              g_bindlessIb[]     : register(t0, space3);
ByteAddressBuffer                   g_bindlessTriMat[] : register(t0, space4);

SamplerState g_linearWrap   : register(s0, space0);
SamplerState g_linearClamp  : register(s1, space0);
SamplerState g_linearMirror : register(s2, space0);

// ----------------------------------------------------------------------------
// Deterministic Hashing & Spatiotemporal Blue-Noise / R2 Sequence
// ----------------------------------------------------------------------------
uint WangHash(uint s) {
    s = (s ^ 61u) ^ (s >> 16u);
    s *= 9u;
    s = s ^ (s >> 4u);
    s *= 0x27d4eb2du;
    s = s ^ (s >> 15u);
    return s;
}

float Hash01(uint s) {
    return float(WangHash(s) & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

float2 SampleSunDisk(uint2 px, uint frameIdx, uint subIdx, uint sampleIdx, uint totalSamples, bool offline) {
    // Offline subIdx is already the first sample of this chunk.
    uint temporalIndex = (offline ? subIdx : frameIdx * totalSamples) + sampleIdx;
    float2 r2 = RtDiskSample02(px, RT_INVALID_INDEX, temporalIndex);
    // Concentric Shirley & Chiu (1997) disk mapping (low distortion, uniform full-disk coverage)
    float a = 2.0 * r2.x - 1.0;
    float b = 2.0 * r2.y - 1.0;
    float r = 0.0, phi = 0.0;
    if (abs(a) > abs(b)) {
        r = a;
        phi = (RT_PI * 0.25) * (b / a);
    } else if (abs(b) > 1e-6) {
        r = b;
        phi = (RT_PI * 0.5) - (RT_PI * 0.25) * (a / b);
    }
    return float2(cos(phi), sin(phi)) * r;
}

void BuildOrthonormalBasis(float3 n, out float3 t, out float3 b) {
    float s = (n.z >= 0.0) ? 1.0 : -1.0;
    float a = -1.0 / (s + n.z);
    float c = n.x * n.y * a;
    t = float3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
    b = float3(c, s + n.y * n.y * a, -n.y);
}

// ----------------------------------------------------------------------------
// G-Buffer Decoding & Viewmodel/World Position Reconstruction
// ----------------------------------------------------------------------------
float3 DecodeOctUnorm(float2 e) {
    float2 o = e * 2.0 - 1.0;
    float3 n = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    float len2 = dot(n, n);
    return (len2 > 1e-12) ? (n * rsqrt(len2)) : float3(0.0, 0.0, 1.0);
}

// Decode 16-bit snorm8x2 geometric normal packed in g_matMetaNg[31:16] (#44)
float3 DecodeMatMetaGeoNormal(uint matMetaNg) {
    int qx = int(matMetaNg << 8u) >> 24;
    int qy = int(matMetaNg) >> 24;
    float2 o = max(float2(-1.0, -1.0), float2(qx, qy) * (1.0 / 127.0));
    float3 n = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    float len2 = dot(n, n);
    return (len2 > 1e-12) ? (n * rsqrt(len2)) : float3(0.0, 0.0, 1.0);
}

bool IsDepthSky(float rawDepth) {
    bool rev = g_frame.depthParams.z > 0.5;
    float minD = g_frame.depthParams.x;
    float span = max(g_frame.depthParams.y, 1e-6);
    return rev ? (rawDepth <= minD + 1e-6) : (rawDepth >= minD + span - 1e-6);
}

bool ReconstructSurfaceWorldPos(uint2 px, float rawDepth, bool isViewmodel, out float3 worldPos) {
    float2 dims = max(float2(g_frame.renderDims.xy), float2(1.0, 1.0));
    float2 ndc = (float2(px) + 0.5) / dims * float2(2.0, -2.0) + float2(-1.0, 1.0);
    if (isViewmodel) {
        // Exact CS2 viewmodel projection alignment (EnvironmentShaders.h:514-524, EnvironmentAnimatedCasters.cpp:527)
        float vmSpan = max(g_frame.depthParams.w, 1e-4);
        float vmZ = saturate(rawDepth / vmSpan);
        float4 h = mul(g_frame.vmInvViewProj, float4(ndc, vmZ, 1.0));
        float4 eye = mul(g_frame.vmInvViewProj, float4(0.0, 0.0, 1.0, 0.0));
        if (abs(h.w) <= 1e-8 || abs(eye.w) <= 1e-8) {
            worldPos = float3(0.0, 0.0, 0.0);
            return false;
        }
        worldPos = g_frame.cameraPosAndTime.xyz + (h.xyz / h.w - eye.xyz / eye.w);
    } else {
        float minD = g_frame.depthParams.x;
        float span = max(g_frame.depthParams.y, 1e-6);
        float zNorm = (rawDepth - minD) / span;
        float4 h = mul(g_frame.invViewProj, float4(ndc, zNorm, 1.0));
        if (abs(h.w) <= 1e-8) {
            worldPos = float3(0.0, 0.0, 0.0);
            return false;
        }
        worldPos = h.xyz / h.w;
    }
    return all(isfinite(worldPos));
}

// ----------------------------------------------------------------------------
// Wachter & Binder (RT Gems Ch. 6) Precision-Adaptive Origin Offset
// ----------------------------------------------------------------------------
float3 OffsetRayULP(float3 p, float3 n) {
    const float origin = 1.0 / 32.0;
    const float floatScale = 1.0 / 65536.0;
    const float intScale = 256.0;
    int3 of_i = int3(intScale * n.x, intScale * n.y, intScale * n.z);
    float3 p_i = float3(
        asfloat(asint(p.x) + ((p.x < 0.0) ? -of_i.x : of_i.x)),
        asfloat(asint(p.y) + ((p.y < 0.0) ? -of_i.y : of_i.y)),
        asfloat(asint(p.z) + ((p.z < 0.0) ? -of_i.z : of_i.z)));
    return float3(
        abs(p.x) < origin ? p.x + floatScale * n.x : p_i.x,
        abs(p.y) < origin ? p.y + floatScale * n.y : p_i.y,
        abs(p.z) < origin ? p.z + floatScale * n.z : p_i.z);
}

// ----------------------------------------------------------------------------
// Bindless Triangle Attribute Fetch (FP32 UVs + Address Modes)
// ----------------------------------------------------------------------------
float ApplyAddressMode(float c, uint mode, out bool borderOut) {
    borderOut = false;
    if (mode == 2u) return saturate(c); // CLAMP
    if (mode == 3u) { // BORDER
        if (c < 0.0 || c > 1.0) { borderOut = true; return 0.0; }
        return c;
    }
    if (mode == 4u) return saturate(abs(c)); // MIRROR_ONCE
    if (mode == 1u) { // MIRROR
        float f = frac(c * 0.5) * 2.0;
        return f > 1.0 ? (2.0 - f) : f;
    }
    return frac(c); // WRAP
}

bool FetchHitMaterialAndUv(uint instanceId, uint primIdx, float2 bary, out RayMaterial mat, out float2 uv) {
    uv = float2(0.0, 0.0);
    mat = (RayMaterial)0;
    if (instanceId >= g_frame.sceneCounts.x || g_frame.sceneCounts.y == 0u) {
        return false;
    }
    RayInstanceInfo inst = g_instances[instanceId];
    uint matId = inst.uniformMatId;
    if (inst.triMatSrvIdx != RT_INVALID_INDEX) {
        matId = RtLoadTriMaterialId(g_bindlessTriMat[NonUniformResourceIndex(inst.triMatSrvIdx)], primIdx);
    }
    matId = min(matId, g_frame.sceneCounts.y - 1u);
    mat = g_materials[matId];

    if (inst.vbSrvIdx == RT_INVALID_INDEX) {
        return true;
    }

    uint i0 = inst.vertexOffset + primIdx * 3u;
    uint i1 = i0 + 1u;
    uint i2 = i0 + 2u;
    if ((inst.flags & RT_INST_FLAG_INDEXED) != 0u && inst.ibSrvIdx != RT_INVALID_INDEX) {
        StructuredBuffer<uint> ib = g_bindlessIb[NonUniformResourceIndex(inst.ibSrvIdx)];
        i0 = inst.vertexOffset + ib[primIdx * 3u + 0u];
        i1 = inst.vertexOffset + ib[primIdx * 3u + 1u];
        i2 = inst.vertexOffset + ib[primIdx * 3u + 2u];
    }
    StructuredBuffer<RayVertex> vb = g_bindlessVb[NonUniformResourceIndex(inst.vbSrvIdx)];
    float2 uv0 = vb[i0].uv;
    float2 uv1 = vb[i1].uv;
    float2 uv2 = vb[i2].uv;
    uv = uv0 * (1.0 - bary.x - bary.y) + uv1 * bary.x + uv2 * bary.y;
    return true;
}

float4 SampleMaterialTexture(uint texIdx, float2 uv, uint addrU, uint addrV) {
    if (texIdx == RT_INVALID_TEX16) return float4(1.0, 1.0, 1.0, 1.0);
    if (addrU == 0u && addrV == 0u) {
        return g_bindlessTex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearWrap, uv, 0.0);
    }
    if (addrU == 1u && addrV == 1u) {
        return g_bindlessTex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearMirror, uv, 0.0);
    }
    bool outU = false, outV = false;
    float2 tc = float2(ApplyAddressMode(uv.x, addrU, outU), ApplyAddressMode(uv.y, addrV, outV));
    if (outU || outV) return float4(0.0, 0.0, 0.0, 0.0);
    return g_bindlessTex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearClamp, tc, 0.0);
}

// ----------------------------------------------------------------------------
// Unified Physically Based BRDF (Multi-Scattering GGX + Dual-Lobe Wet Clearcoat + Foliage/Skin SSS)
// ----------------------------------------------------------------------------
float D_GGX(float NdotH, float alpha2) {
    float d = (NdotH * NdotH) * (alpha2 - 1.0) + 1.0;
    return alpha2 * RT_INV_PI / max(d * d, 1e-7);
}

float V_SmithGGXCorrelated(float NdotV, float NdotL, float alpha2) {
    float gv = NdotL * sqrt(NdotV * NdotV * (1.0 - alpha2) + alpha2);
    float gl = NdotV * sqrt(NdotL * NdotL * (1.0 - alpha2) + alpha2);
    return 0.5 / max(gv + gl, 1e-6);
}

float3 F_Schlick(float VdotH, float3 F0) {
    float f = pow(saturate(1.0 - VdotH), 5.0);
    return F0 + (1.0 - F0) * f;
}

// Analytic Turquin / Lazarov single-scattering directional albedo approximation E_ss(NdotV, r)
// for Kulla-Conty energy-conserving multi-scattering metallic/rough compensation.
float EvalGGXDirectionalAlbedo(float NdotV, float roughness) {
    float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022);
    float4 c1 = float4( 1.0,  0.0425,  1.04, -0.04);
    float4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * NdotV)) * r.x + r.y;
    float2 ab = float2(-1.04, 1.04) * a004 + r.zw;
    return saturate(ab.x + ab.y);
}

void EvalUnifiedDirectBRDF(
    float3 N_s,
    float3 N_g,
    float3 V,
    float3 L,
    float3 diffuseColor,
    float3 specF0,
    float  roughness,
    float3 N_coat,
    float  coatWeight,
    float  coatRoughness,
    float  coatF0Scalar,
    uint   matClass,
    out float3 outDiffuseWeight,
    out float3 outSpecularWeight)
{
    outDiffuseWeight = float3(0.0, 0.0, 0.0);
    outSpecularWeight = float3(0.0, 0.0, 0.0);

    float NdotL = dot(N_s, L);
    float NdotV = max(dot(N_s, V), 1e-4);

    // Brightness follows the smooth shading normal N_s only. N_g is the flat triangle normal (ddx/ddy), so
    // any multiplier built from it prints every triangle of a body or weapon onto the lit side.

    // Subtle skin wrap softening near terminator
    if (matClass == RT_MAT_CLASS_SKIN) {
        float wrapL = saturate((NdotL + 0.18) / 1.18);
        outDiffuseWeight = float3(1.0, 1.0, 1.0) * (wrapL * RT_INV_PI); // demodulated (multiplied by DiffuseColor post-denoise or by caller)
    } else if (NdotL > 0.0) {
        // Hammon GGX-coupled diffuse approximation (demodulated factor: caller/composite multiplies by DiffuseColor)
        // N.H comes from the clamped N.V. A bump map can tip N_s away from the camera on a pixel that is still
        // in view; dot(N_s, H) then reaches 0 and the 1/NdotH below turned matte paint up to 500x too bright.
        float LdotV = dot(L, V);
        float NdotH = (NdotV + NdotL) / max(length(V + L), 1e-3);
        float facing = 0.5 + 0.5 * LdotV;
        float rough = max(roughness, 0.04);
        float single = facing * (0.9 - 0.4 * facing) * ((0.5 + NdotH) / max(NdotH, 1e-3));
        float smoothDiff = 1.05 * (1.0 - pow(1.0 - NdotL, 5.0)) * (1.0 - pow(1.0 - NdotV, 5.0));
        float multi = 0.3641 * rough;
        float diffFactor = lerp(smoothDiff, single, rough) + multi * max(max(diffuseColor.r, diffuseColor.g), diffuseColor.b);
        outDiffuseWeight = float3(1.0, 1.0, 1.0) * (max(diffFactor, 0.0) * NdotL * RT_INV_PI);
    }

    // Base multi-scattering GGX specular lobe (with finite solar-disc roughness floor so
    // sub-pixel cobble/curb normal-map facets never produce 65,000-lumen 1px GGX Dirac pinpricks)
    float3 baseSpec = float3(0.0, 0.0, 0.0);
    if (NdotL > 0.0) {
        float3 H = normalize(V + L);
        float NdotH = saturate(dot(N_s, H));
        float VdotH = saturate(dot(V, H));
        float rClamped = max(roughness, 0.075);
        float alpha = rClamped * rClamped;
        float alpha2 = max(alpha * alpha, 1e-6);

        float D = D_GGX(NdotH, alpha2);
        float Vis = V_SmithGGXCorrelated(NdotV, NdotL, alpha2);
        float3 F = F_Schlick(VdotH, specF0);
        float Ess = max(EvalGGXDirectionalAlbedo(NdotV, rClamped), 0.15);
        float3 Ems = 1.0 + specF0 * (1.0 / Ess - 1.0);
        baseSpec = (D * Vis) * F * Ems * NdotL;
    }

    // Dual-lobe wet clearcoat (water film IOR=1.333 -> F0=0.0204, or lacquer 0.04)
    float3 coatSpec = float3(0.0, 0.0, 0.0);
    float coatAtten = 1.0;
    if (coatWeight > 1e-4) {
        float NcDotL = dot(N_coat, L);
        float NcDotV = max(dot(N_coat, V), 1e-4);
        if (NcDotL > 0.0) {
            float3 Hc = normalize(V + L);
            float NcDotH = saturate(dot(N_coat, Hc));
            float VdotHc = saturate(dot(V, Hc));
            float rc = max(coatRoughness, 0.065);
            float ac = rc * rc;
            float ac2 = max(ac * ac, 1e-5);
            float Dc = D_GGX(NcDotH, ac2);
            float Visc = V_SmithGGXCorrelated(NcDotV, NcDotL, ac2);
            float Fc = coatF0Scalar + (1.0 - coatF0Scalar) * pow(saturate(1.0 - VdotHc), 5.0);
            coatSpec = float3(1.0, 1.0, 1.0) * (coatWeight * Dc * Visc * Fc * NcDotL);
            coatAtten = 1.0 - coatWeight * Fc;
        }
    }

    outDiffuseWeight *= coatAtten;
    outSpecularWeight = baseSpec * coatAtten + coatSpec;
}

// ----------------------------------------------------------------------------
// Core DXR Shadow Ray Query (Alpha Foliage + Stained Glass RGB + Smoke FX)
// ----------------------------------------------------------------------------
struct SunRayResult {
    bool   hitOpaque;
    float  hitDist;         // Nearest blocker distance (RT_FP16_MAX if unoccluded)
    float3 transmittance;   // RGB transmittance through stained glass & stochastic smoke
    // The opaque blocker's triangle (only set when hitOpaque), for RtIsOwnSmoothFacet
    float    opaqueT;
    uint     hitInst;
    uint     hitPrim;
    float2   hitBary;
    float3x4 hitObjToWorld;
};

#include "RtSmoothFacet.hlsli"

SunRayResult TraceSunShadowRay(
    float3 origin,
    float3 dir,
    float  tMin,
    float  tMax,
    uint   traceMask,
    uint   sunFlags,
    uint   randSeed)
{
    SunRayResult res = (SunRayResult)0;
    res.hitDist = RT_FP16_MAX;
    res.transmittance = float3(1.0, 1.0, 1.0);

    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = tMin;
    ray.TMax = tMax;

    bool allowStainedGlass = (sunFlags & RT_SUN_FLAG_STAINED_GLASS) != 0u;
    bool allowParticles = (sunFlags & RT_SUN_FLAG_PARTICLE_FX) != 0u;

    // A blocker distance or a smooth-facet retry needs the nearest blocker.
    // Traversal order is not sorted by distance.
    if (!allowStainedGlass && !allowParticles) {
        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(g_scene, RAY_FLAG_NONE, traceMask, ray);
        while (q.Proceed()) {
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
                uint instId = q.CandidateInstanceID();
                if (instId >= g_frame.sceneCounts.x) {
                    continue;
                }
                RayInstanceInfo inst = g_instances[instId];
                if ((inst.flags & (RT_INST_FLAG_EMISSIVE_ONLY | RT_INST_FLAG_STAINED_GLASS | RT_INST_FLAG_PARTICLE_SMOKE)) != 0u) {
                    continue;
                }
                RayMaterial mat;
                float2 uv;
                if (!FetchHitMaterialAndUv(instId, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), mat, uv)) {
                    continue;
                }
                float cutoff = mat.albedoTint.w;
                if (cutoff <= 0.0 || inst.vbSrvIdx == RT_INVALID_INDEX) {
                    q.CommitNonOpaqueTriangleHit();
                } else {
                    float alpha = SampleMaterialTexture(RtUnpackLo16(mat.albedo_normalTex), uv, RtMatAddrU(mat), RtMatAddrV(mat)).a;
                    if (alpha >= cutoff) {
                        q.CommitNonOpaqueTriangleHit();
                    }
                }
            }
        }
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            res.hitOpaque = true;
            res.hitDist = q.CommittedRayT();
            res.transmittance = float3(0.0, 0.0, 0.0);
            res.opaqueT = q.CommittedRayT();
            res.hitInst = q.CommittedInstanceID();
            res.hitPrim = q.CommittedPrimitiveIndex();
            res.hitBary = q.CommittedTriangleBarycentrics();
            res.hitObjToWorld = q.CommittedObjectToWorld3x4();
        }
        return res;
    }

    // Full transmittance path (alpha foliage + colored stained glass + optional stochastic smoke)
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_scene, RAY_FLAG_NONE, traceMask, ray);
    uint hitSalt = randSeed;
    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            uint instId = q.CandidateInstanceID();
            if (instId >= g_frame.sceneCounts.x) {
                continue;
            }
            RayInstanceInfo inst = g_instances[instId];

            // Non-shadow-casting emissive panels never cast shadows
            if ((inst.flags & RT_INST_FLAG_EMISSIVE_ONLY) != 0u) {
                continue;
            }

            RayMaterial mat;
            float2 uv;
            if (!FetchHitMaterialAndUv(instId, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), mat, uv)) {
                continue;
            }

            if ((inst.flags & RT_INST_FLAG_STAINED_GLASS) != 0u) {
                // Accumulate colored transmittance without committing opaque stop
                uint glassTex = RtUnpackHi16(mat.roughMetal_emissiveTex);
                if (glassTex == RT_INVALID_TEX16) glassTex = RtUnpackLo16(mat.albedo_normalTex);
                float4 glassSample = (inst.vbSrvIdx != RT_INVALID_INDEX)
                    ? SampleMaterialTexture(glassTex, uv, RtMatAddrU(mat), RtMatAddrV(mat))
                    : float4(1.0, 1.0, 1.0, 1.0);
                float3 tint = glassSample.rgb * mat.albedoTint.rgb;
                float opacity = saturate(glassSample.a * (1.0 - mat.translucency));
                res.transmittance *= lerp(float3(1.0, 1.0, 1.0), tint, saturate(glassSample.a));
                res.transmittance *= (1.0 - opacity * 0.5);
                res.hitDist = min(res.hitDist, q.CandidateTriangleRayT());
                if (max(res.transmittance.r, max(res.transmittance.g, res.transmittance.b)) < 0.01) {
                    q.CommitNonOpaqueTriangleHit();
                }
                continue;
            }

            if ((inst.flags & RT_INST_FLAG_PARTICLE_SMOKE) != 0u) {
                if (!allowParticles) continue;
                uint sheetTex = RtUnpackHi16(mat.roughMetal_emissiveTex);
                float alpha = ((inst.vbSrvIdx != RT_INVALID_INDEX)
                    ? SampleMaterialTexture(sheetTex, uv, RtMatAddrU(mat), RtMatAddrV(mat)).a : 1.0) * mat.albedoTint.a;
                hitSalt = WangHash(hitSalt ^ q.CandidatePrimitiveIndex());
                if (Hash01(hitSalt) < saturate(alpha)) {
                    q.CommitNonOpaqueTriangleHit();
                }
                continue;
            }

            // Wind-refitted alpha-tested foliage / fences / grates (ZERO 12u rest-pose skip!)
            float cutoff = mat.albedoTint.w;
            if (cutoff <= 0.0 || inst.vbSrvIdx == RT_INVALID_INDEX) {
                q.CommitNonOpaqueTriangleHit();
            } else {
                float alpha = SampleMaterialTexture(RtUnpackLo16(mat.albedo_normalTex), uv, RtMatAddrU(mat), RtMatAddrV(mat)).a;
                if (alpha >= cutoff) {
                    q.CommitNonOpaqueTriangleHit();
                }
            }
        }
    }

    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        res.hitOpaque = true;
        res.hitDist = min(res.hitDist, q.CommittedRayT());
        res.transmittance = float3(0.0, 0.0, 0.0);
        res.opaqueT = q.CommittedRayT();
        res.hitInst = q.CommittedInstanceID();
        res.hitPrim = q.CommittedPrimitiveIndex();
        res.hitBary = q.CommittedTriangleBarycentrics();
        res.hitObjToWorld = q.CommittedObjectToWorld3x4();
    }
    return res;
}

// Same ray, but it carries on through the low-poly facets of the rounded surface it started on.
SunRayResult TraceSunShadowRaySmooth(
    float3 origin,
    float3 dir,
    float  tMin,
    float  tMax,
    uint   traceMask,
    uint   sunFlags,
    uint   randSeed,
    float3 shadeNormal)
{
    SunRayResult res = TraceSunShadowRay(origin, dir, tMin, tMax, traceMask, sunFlags, randSeed);
    [loop]
    for (uint skip = 0u; skip < kSmoothFacetMaxSkips && res.hitOpaque; ++skip) {
        if (!RtIsOwnSmoothFacet(res.hitInst, res.hitPrim, res.hitBary, res.hitObjToWorld, dir, res.opaqueT, shadeNormal)) break;
        res = TraceSunShadowRay(origin, dir, res.opaqueT + kSmoothFacetSkipEps, tMax, traceMask, sunFlags, randSeed);
    }
    return res;
}

// Pack NRD SIGMA_SHADOW penumbra (matches NVIDIA NRD SIGMA_FrontEnd_PackPenumbra)
float PackSigmaPenumbra(float hitDist, float tanHalfAngle) {
    if (hitDist >= RT_FP16_MAX * 0.99) return RT_FP16_MAX;
    float tanEff = max(tanHalfAngle, 1e-4);
    return clamp(hitDist * tanEff, 0.0, RT_FP16_MAX - 4.0);
}

// ============================================================================
// Entry Point 1: TraceDirectSun — Primary DXR Sun Shadow & Direct Sun BRDF Pass
// ============================================================================
[numthreads(8, 8, 1)]
void TraceDirectSun(uint3 id : SV_DispatchThreadID) {
    uint2 dims = g_frame.renderDims.xy;
    if (id.x >= dims.x || id.y >= dims.y) return;
    int2 px = int2(id.xy);

    float rawDepth = g_depth.Load(int3(px, 0));
    uint matMeta = g_matMetaNg.Load(int3(px, 0));
    bool isViewmodel = (matMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;

    if (!isViewmodel && IsDepthSky(rawDepth)) {
        g_outPenumbra[px] = RT_FP16_MAX;
        g_outTranslucency[px] = float4(1.0, 1.0, 1.0, 1.0);
        g_outSunVis[px] = 1.0;
        g_outSunDiffuse[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_outSunSpecular[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_outSunUnshadowedHdr[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float3 P;
    if (!ReconstructSurfaceWorldPos(id.xy, rawDepth, isViewmodel, P)) {
        g_outPenumbra[px] = RT_FP16_MAX;
        g_outTranslucency[px] = float4(1.0, 1.0, 1.0, 1.0);
        g_outSunVis[px] = 1.0;
        g_outSunDiffuse[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_outSunSpecular[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_outSunUnshadowedHdr[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    uint sunFlags = asuint(g_sunFlagsAndBias.w);
    uint matClass = matMeta & RT_GBUF_CLASS_MASK;
    bool isFoliage = ((matMeta & RT_GBUF_FLAG_FOLIAGE) != 0u) || (matClass == RT_MAT_CLASS_FOLIAGE_LEAF);
    bool isCurvedActorOrVM = isViewmodel || ((matMeta & (RT_GBUF_FLAG_DYNAMIC_ACTOR | RT_GBUF_FLAG_SKINNED)) != 0u);

    float3 toCam = g_frame.cameraPosAndTime.xyz - P;
    float viewDist = max(length(toCam), 1e-4);
    float3 V = toCam / viewDist;

    // Decode shading normal N_s + linear roughness
    //   NRD_OCT_NORMAL == 1: R10G10B10A2_UNORM (xy=octNormal, z=linearRoughness, w=domainId)
    //   NRD_OCT_NORMAL == 0: RGBA16F from RtGBuffer/RtMaterialOverride (xyz=signed world normal [-1,1], w=linearRoughness)
    float4 nr = g_normalRoughness.Load(int3(px, 0));
    bool useOctNormal = (sunFlags & RT_SUN_FLAG_NRD_OCT_NORMAL) != 0u;
    float3 N_s = useOctNormal
        ? DecodeOctUnorm(nr.xy)
        : ((dot(nr.xyz, nr.xyz) > 1e-10) ? normalize(nr.xyz) : float3(0.0, 0.0, 1.0));
    float roughness = clamp(useOctNormal ? nr.z : nr.w, 0.04, 1.0);

    // Decode ddx_fine/ddy_fine geometric normal N_g from o4[31:16] with silhouette sanity clamp (#44 / #51)
    float3 N_g = DecodeMatMetaGeoNormal(matMeta);
    if (dot(N_g, V) < 0.0) N_g = -N_g;
    float gnAlign = dot(N_g, N_s);
    bool ngDegraded = (!all(isfinite(N_g)) || gnAlign < 0.25);
    if (ngDegraded) {
        float w = saturate((gnAlign - 0.20) / 0.30);
        N_g = normalize(lerp(N_s, all(isfinite(N_g)) ? N_g : N_s, w));
    }

    float3 sunDir = normalize(g_hdri.sunDirAndRadius.xyz);
    float3 sunIlluminance = max(g_hdri.sunColorAndSolidAngle.rgb, float3(0.0, 0.0, 0.0));
    float tanHalf = max(g_hdri.sunDirAndRadius.w * max(g_sunParams.y, 0.0), 0.0);

    // Early out if sun is off / below horizon
    if (max(sunIlluminance.r, max(sunIlluminance.g, sunIlluminance.b)) <= 1e-6 || sunDir.z < -0.02) {
        g_outPenumbra[px] = 0.0;
        g_outTranslucency[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_outSunVis[px] = 0.0;
        g_outSunDiffuse[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_outSunSpecular[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_outSunUnshadowedHdr[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float4 diffAo = g_diffuseAO.Load(int3(px, 0));
    float4 specM = g_specF0Metal.Load(int3(px, 0));
    float4 coatNW = g_coatNormalWeight.Load(int3(px, 0));
    float4 coatRF = g_coatRoughF0Aniso.Load(int3(px, 0));
    float4 sss = g_sssParams.Load(int3(px, 0));

    float coatWeight = saturate(coatNW.w);
    float3 N_coat = (coatWeight > 1e-4 && dot(coatNW.xyz, coatNW.xyz) > 1e-6) ? normalize(coatNW.xyz) : N_s;
    float coatRoughness = clamp(coatRF.x, 0.02, 0.5);
    float coatF0 = (coatRF.y > 1e-4)
        ? clamp(coatRF.y, 0.01, 0.25)
        : ((matClass == RT_MAT_CLASS_WEAPON_METAL || matClass == RT_MAT_CLASS_PLASTIC_TILE) ? 0.04 : 0.0204);

    bool isGlassPx = (matClass == RT_MAT_CLASS_GLASS) || ((matMeta & RT_GBUF_FLAG_GLASS_PROXY) != 0u)
        || (coatWeight > 0.90 && coatRoughness < 0.04 && !isFoliage && coatRF.w < 0.05);
    // Trust g_sssParams.a from RtMaterialOverride (which upgrades VPK foliage materials without mutating g_matMetaNg),
    // and also synthesize chlorophyll SSS if a CS2 foliage pixel has sss.a==0 (e.g. Direct-only mode).
    float4 effSss = (sss.a > 1e-3)
        ? sss
        : (isFoliage ? float4(max(diffAo.rgb * float3(1.35, 1.45, 0.45), float3(0.0, 0.0, 0.0)), 0.70)
                     : float4(0.0, 0.0, 0.0, 0.0));
    bool hasBacklitSss = (effSss.a > 1e-3) && !isGlassPx && !isViewmodel;
    bool isFoliageSss  = isFoliage || (hasBacklitSss && ((matMeta & RT_GBUF_FLAG_CLOTH) == 0u));
    float NdotL_geo = dot(N_g, sunDir);
    float NdotL_shade = dot(N_s, sunDir);

    // Screen-space 4-neighbor normal-variance Specular AA (Kaplanyan & Hill 2016 / Vlachos):
    // Eliminates isolated 1-2px GGX Dirac firefly pinpricks along beveled sunlit curbs & high-frequency
    // cobble seams while leaving smooth flat surfaces (where neighbor variance == 0) razor crisp.
    // The spread is measured from this pixel: two neighbours that agree with each other say nothing
    // about a single facet between them, which is what glints.
    float4 nrR = g_normalRoughness.Load(int3(min(px + int2(1, 0), int2(dims) - 1), 0));
    float4 nrL = g_normalRoughness.Load(int3(max(px - int2(1, 0), int2(0, 0)), 0));
    float4 nrD = g_normalRoughness.Load(int3(min(px + int2(0, 1), int2(dims) - 1), 0));
    float4 nrU = g_normalRoughness.Load(int3(max(px - int2(0, 1), int2(0, 0)), 0));
    float3 nR = useOctNormal ? DecodeOctUnorm(nrR.xy) : ((dot(nrR.xyz, nrR.xyz) > 1e-10) ? normalize(nrR.xyz) : N_s);
    float3 nL = useOctNormal ? DecodeOctUnorm(nrL.xy) : ((dot(nrL.xyz, nrL.xyz) > 1e-10) ? normalize(nrL.xyz) : N_s);
    float3 nD = useOctNormal ? DecodeOctUnorm(nrD.xy) : ((dot(nrD.xyz, nrD.xyz) > 1e-10) ? normalize(nrD.xyz) : N_s);
    float3 nU = useOctNormal ? DecodeOctUnorm(nrU.xy) : ((dot(nrU.xyz, nrU.xyz) > 1e-10) ? normalize(nrU.xyz) : N_s);
    float3 dR = nR - N_s, dL = nL - N_s, dD = nD - N_s, dU = nU - N_s;
    float normalVar = clamp(0.5 * (dot(dR, dR) + dot(dL, dL) + dot(dD, dD) + dot(dU, dU)), 0.0, 0.35);
    float geoBend = saturate(1.0 - max(dot(N_s, N_g), 0.0));
    float specAaVar = min(normalVar * 0.50 + geoBend * 0.14, 0.28);
    float r2 = roughness * roughness;
    float roughnessAa = clamp(sqrt(sqrt(r2 * r2 + 2.0 * specAaVar)), 0.085, 1.0);
    float coatBend = saturate(1.0 - max(dot(N_coat, N_g), 0.0));
    float coatAaVar = min(normalVar * 0.25 + coatBend * 0.10, 0.20);
    float cr2 = coatRoughness * coatRoughness;
    float coatRoughAa = clamp(sqrt(sqrt(cr2 * cr2 + 2.0 * coatAaVar)), 0.065, 0.5);

    // Unconditional authoritative camera -> P_vm wall-clip guard for EVERY viewmodel pixel (#51 §4)
    float3 P_worldShadow = P;
    if (isViewmodel && ((sunFlags & RT_SUN_FLAG_USE_VM_GUARD) != 0u)) {
        float3 V_vm = -V; // camera -> P_vm
        RayDesc wallRay;
        wallRay.Origin = g_frame.cameraPosAndTime.xyz;
        wallRay.Direction = V_vm;
        wallRay.TMin = 0.25;
        wallRay.TMax = max(viewDist, 0.30);
        RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> wq;
        wq.TraceRayInline(g_scene, RAY_FLAG_NONE, RT_TRACE_VM_WALL_GUARD, wallRay);
        while (wq.Proceed()) {}
        if (wq.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            P_worldShadow = g_frame.cameraPosAndTime.xyz + V_vm * max(0.5, wq.CommittedRayT() - 1.5);
        }
    }

    // Precision-adaptive origin offset along N_g + bounded low-poly curvature lift (NO 40u pushback!)
    float biasScale = max(g_sunFlagsAndBias.x, 0.25);
    float depthEps = biasScale * (isViewmodel ? 0.015 :
        RtShadowReceiverBias(viewDist, g_frame.depthParams.z > 0.5, max(g_sunFlagsAndBias.y, 1.0)));

    float curvatureLift = 0.0;
    if (isCurvedActorOrVM && !ngDegraded && NdotL_shade > 0.0 && NdotL_geo < 0.15) {
        float sinAlpha = length(cross(N_s, N_g));
        float hTri = clamp(viewDist * 0.004, 0.08, isViewmodel ? 0.25 : 0.85);
        curvatureLift = clamp((0.15 - NdotL_geo) * sinAlpha * 1.5 * hTri, 0.0, isViewmodel ? 0.15 : 0.45);
    }

    float3 originFront = OffsetRayULP(P, N_g) + N_g * (depthEps + curvatureLift);
    float3 originWorld = isViewmodel
        ? (OffsetRayULP(P_worldShadow, N_g) + N_g * (0.03 * biasScale))
        : originFront;

    float tMin = isViewmodel ? 0.003 : 0.005;
    float maxDist = max(g_sunParams.z, 256.0);
    bool offline = ((sunFlags & RT_SUN_FLAG_OFFLINE_ACCUM) != 0u) || (g_frame.modeAndFlags.x == RT_QUALITY_OFFLINE);
    bool deferShadowMod = ((sunFlags & RT_SUN_FLAG_DEFER_SHADOW_MOD) != 0u) && !offline;
    // Binary visibility consumers are capped at one ray in RecordSyncA.
    uint samples = clamp(uint(g_sunParams.x + 0.5), 1u, 16u);
    if (tanHalf <= 1e-5) samples = 1u;

    uint worldMask = ((sunFlags & RT_SUN_FLAG_PARTICLE_FX) != 0u)
        ? (isViewmodel ? RT_TRACE_VM_WORLD_SHADOW : RT_TRACE_WORLD_SHADOW)
        : (isViewmodel ? RT_TRACE_VM_WORLD_SHADOW_NO_FX : RT_TRACE_WORLD_SHADOW_NO_FX);
    if ((sunFlags & RT_SUN_FLAG_STAINED_GLASS) == 0u) {
        worldMask &= ~RT_MASK_STAINED_GLASS;
    }
    if (RtIsOwnBodyPixel(matMeta, P, g_frame.cameraPosAndTime.xyz)) {
        worldMask &= ~RT_MASK_FP_BODY;
    }

    float3 tangent, bitangent;
    BuildOrthonormalBasis(sunDir, tangent, bitangent);

    float3 frontTransSum = float3(0.0, 0.0, 0.0);
    float  frontVisSum = 0.0;
    float  hitDistAccum = 0.0;
    float  hitCount = 0.0;
    float  opaqueHitDistAccum = 0.0;
    float  opaqueHitCount = 0.0;

    bool traceFront = (NdotL_shade > -0.18) || (coatWeight > 1e-4 && dot(N_coat, sunDir) > 0.0) || (matClass == RT_MAT_CLASS_SKIN);
    if (traceFront) {
        [loop]
        for (uint s = 0u; s < samples; ++s) {
            float3 rayDir = sunDir;
            if (tanHalf > 1e-5) {
                float2 disk = SampleSunDisk(id.xy, g_frame.renderDims.z, g_frame.renderDims.w, s, samples, offline);
                rayDir = normalize(sunDir + (tangent * disk.x + bitangent * disk.y) * tanHalf);
            }
            uint seed = WangHash(id.x * 374761393u + id.y * 668265263u + g_frame.renderDims.z * 2246822519u + s * 3266489917u);

            float3 sampleTrans = float3(1.0, 1.0, 1.0);
            float sampleHitDist = RT_FP16_MAX;
            bool  sampleHitOpaque = false;

            if (isViewmodel) {
                // 1) Crisp viewmodel self-shadow (0x10) from exact metric P_vm
                SunRayResult vmSelf = TraceSunShadowRay(originFront, rayDir, tMin, 80.0, RT_TRACE_VM_SELF_SHADOW, 0u, seed);
                if (vmSelf.hitOpaque) {
                    sampleTrans = float3(0.0, 0.0, 0.0);
                    sampleHitDist = vmSelf.hitDist;
                    sampleHitOpaque = true;
                } else {
                    // 2) World/other-actor shadow (0xA7 / 0x27) from wall-clamped P_worldShadow
                    SunRayResult vmWorld = TraceSunShadowRay(originWorld, rayDir, 0.01, maxDist, worldMask, sunFlags, seed ^ 0x9E3779B9u);
                    sampleTrans = vmWorld.transmittance;
                    sampleHitDist = vmWorld.hitDist;
                    sampleHitOpaque = vmWorld.hitOpaque;
                }
            } else {
                // Only near the edge of the light can the surface's own flat triangles be in the way
                SunRayResult wr;
                if (!isFoliage && NdotL_shade > 0.0 && NdotL_geo < 0.25) {
                    wr = TraceSunShadowRaySmooth(originFront, rayDir, tMin, maxDist, worldMask, sunFlags, seed, N_s);
                } else {
                    wr = TraceSunShadowRay(originFront, rayDir, tMin, maxDist, worldMask, sunFlags, seed);
                }
                sampleTrans = wr.transmittance;
                sampleHitDist = wr.hitDist;
                sampleHitOpaque = wr.hitOpaque;
            }

            float visScalar = dot(sampleTrans, float3(0.2126, 0.7152, 0.0722));
            frontTransSum += sampleTrans;
            frontVisSum += visScalar;
            if (sampleHitDist < RT_FP16_MAX * 0.99) {
                hitDistAccum += sampleHitDist;
                hitCount += 1.0;
            }
            if (sampleHitOpaque) {
                opaqueHitDistAccum += sampleHitDist;
                opaqueHitCount += 1.0;
            }
        }
    } else {
        hitDistAccum = 0.0;
        hitCount = 1.0;
        opaqueHitDistAccum = 0.0;
        opaqueHitCount = 1.0;
    }

    float invSamples = 1.0 / float(samples);
    float3 avgTrans = frontTransSum * invSamples;
    float avgVis = frontVisSum * invSamples;
    float avgHitDist = (hitCount > 0.0) ? (hitDistAccum / hitCount) : RT_FP16_MAX;
    float avgOpaqueHitDist = (opaqueHitCount > 0.0) ? (opaqueHitDistAccum / opaqueHitCount) : RT_FP16_MAX;

    // Backlit foliage / cloth two-sided subsurface transmission:
    // CS2 bushes/trees stack alpha-tested leaf cards 2-6 HU apart around opaque wooden twigs (<10 HU).
    // Distant solid walls/buildings (>=10 HU) block transmission 100%, sub-10-HU twigs attenuate softly,
    // and deep canopies (>20 HU) softly dampen transmission so both cypress trees and dark red-berry
    // bushes exhibit rich backlit chlorophyll translucency without double-darkening low-albedo foliage.
    float3 backlitIrradiance = float3(0.0, 0.0, 0.0);
    if (hasBacklitSss && NdotL_shade < 0.85) {
        float3 originBack = OffsetRayULP(P, -N_g) - N_g * (depthEps + 0.04);
        uint bSeed = WangHash(id.x * 1664525u + id.y * 1013904223u + g_frame.renderDims.z * 374761393u);
        float3 bDir = sunDir;
        if (tanHalf > 1e-5) {
            float2 bd = SampleSunDisk(id.xy ^ uint2(7u, 13u), g_frame.renderDims.z, g_frame.renderDims.w, 0u, 1u, offline);
            bDir = normalize(sunDir + (tangent * bd.x + bitangent * bd.y) * tanHalf);
        }
        float3 backTrans = float3(1.0, 1.0, 1.0);
        if (isFoliageSss) {
            // 1) Solid opaque walls/buildings/actors at >=10 HU block 100%; nearby bush stems/twigs (<10 HU)
            //    attenuate transmission softly unless a solid wall also blocks beyond 10 HU.
            SunRayResult wallHit = TraceSunShadowRay(originBack, bDir, 10.0, maxDist, RT_MASK_STATIC_OPAQUE | RT_MASK_DYNAMIC_ACTORS, 0u, bSeed);
            if (wallHit.hitOpaque) {
                backTrans = float3(0.0, 0.0, 0.0);
            } else {
                SunRayResult stemHit = TraceSunShadowRay(originBack, bDir, 0.25, 10.0, RT_MASK_STATIC_OPAQUE | RT_MASK_DYNAMIC_ACTORS, 0u, bSeed ^ 0x27D4EB2Du);
                float stemAtten = stemHit.hitOpaque ? 0.38 : 1.0;
                // 2) Thick deep canopy (>20 HU of foliage) attenuates transmission softly
                SunRayResult deepCanopy = TraceSunShadowRay(originBack, bDir, 20.0, maxDist, worldMask, sunFlags, bSeed ^ 0x517CC1B7u);
                backTrans = lerp(deepCanopy.transmittance, float3(1.0, 1.0, 1.0), 0.35) * stemAtten;
            }
        } else {
            SunRayResult br = TraceSunShadowRay(originBack, bDir, 0.02, maxDist, worldMask, sunFlags, bSeed);
            backTrans = br.transmittance;
        }
        float3 backLight = sunIlluminance * backTrans;
        float wrapBack = saturate((0.85 - NdotL_shade) / 1.85);
        float viewForward = pow(saturate(dot(V, normalize(-sunDir + N_s * 0.35))), 2.2);
        float phase = isFoliageSss ? (0.58 * wrapBack + 0.85 * viewForward) : (0.35 * wrapBack + 0.65 * viewForward);
        float sssScale = max(g_sunFlagsAndBias.z, 0.0) * effSss.a;
        // Demodulate relative to actual diffuseColor (0.015 floor avoids 3x double-darkening deep-green bushes!)
        float3 safeDiv = max(diffAo.rgb, float3(0.015, 0.015, 0.015));
        backlitIrradiance = (backLight * effSss.rgb * (sssScale * phase * RT_INV_PI)) / safeDiv;
        float bLum = dot(backlitIrradiance, float3(0.2126, 0.7152, 0.0722));
        if (bLum > 14.0) backlitIrradiance *= (14.0 / bLum);
    }

    // Unified direct sun BRDF evaluation (using specular-AA roughnesses)
    float3 diffW, specW;
    EvalUnifiedDirectBRDF(
        N_s, N_g, V, sunDir,
        diffAo.rgb, specM.rgb, roughnessAa,
        N_coat, coatWeight, coatRoughAa, coatF0,
        matClass,
        diffW, specW);

    g_outTranslucency[px] = float4(saturate(avgTrans), saturate(avgVis));
    g_outSunVis[px] = saturate(avgVis);

    float maxSunSpecLum = lerp(10.0, 24.0, saturate(specM.a));
    if (deferShadowMod) {
        // SvgfShadowTemporalCS contract: raw world blocker distance in [0, 65000) on opaque hit,
        // 65504.0 on miss (stained-glass-only rays do NOT mark opaque shadow so currVis stays 1
        // and colored transmittance flows cleanly through denoisedSunTrans).
        g_outPenumbra[px] = (opaqueHitCount > 0.0)
            ? clamp(avgOpaqueHitDist, 0.0, RT_FP16_MAX - 4.0)
            : RT_FP16_MAX;
        float3 sunSpecRaw = sunIlluminance * specW;
        float specLum = dot(max(sunSpecRaw, float3(0.0, 0.0, 0.0)), float3(0.2126, 0.7152, 0.0722));
        if (specLum > maxSunSpecLum) sunSpecRaw *= (maxSunSpecLum / specLum);
        float3 sunUnshadowed = sunIlluminance * (diffW * max(diffAo.rgb, float3(0.0, 0.0, 0.0))) + sunSpecRaw;
        g_outSunUnshadowedHdr[px] = float4(min(max(sunUnshadowed, float3(0.0, 0.0, 0.0)), float3(65000.0, 65000.0, 65000.0)), 1.0);
        // Keep DirectDiffuse / DirectSpecular strictly for backlit SSS + ReSTIR DI local lights
        // so direct sun is modulated ONLY by the contact-hardening denoised shadow post-SVGF.
        g_outSunDiffuse[px] = float4(backlitIrradiance, avgVis);
        g_outSunSpecular[px] = float4(0.0, 0.0, 0.0, 1.0);
    } else {
        float3 litSun = sunIlluminance * avgTrans;
        float3 sunDiffIrradiance = litSun * diffW + backlitIrradiance;
        float3 sunSpecRadiance = litSun * specW;
        float specLum = dot(max(sunSpecRadiance, float3(0.0, 0.0, 0.0)), float3(0.2126, 0.7152, 0.0722));
        if (specLum > maxSunSpecLum) sunSpecRadiance *= (maxSunSpecLum / specLum);
        g_outPenumbra[px] = PackSigmaPenumbra(avgHitDist, tanHalf);
        g_outSunUnshadowedHdr[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_outSunDiffuse[px] = float4(sunDiffIrradiance, avgVis);
        g_outSunSpecular[px] = float4(sunSpecRadiance, 1.0);    }
}

// ============================================================================
// Entry Point 2: FilterDirectSunFallback — Phase-2 Penumbra-Aware 5x5 Edge-Stopping Filter
// (Used when external NRD SIGMA is not yet linked; preserves sharp contact shadows & VM isolation)
// ============================================================================
[numthreads(8, 8, 1)]
void FilterDirectSunFallback(uint3 id : SV_DispatchThreadID) {
    uint2 dims = g_frame.renderDims.xy;
    if (id.x >= dims.x || id.y >= dims.y) return;
    int2 px = int2(id.xy);

    float centerDepth = g_depth.Load(int3(px, 0));
    uint centerMeta = g_matMetaNg.Load(int3(px, 0));
    bool centerVM = (centerMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;
    float centerVis = g_rawSunVisIn.Load(int3(px, 0));
    float centerPen = g_rawPenumbraIn.Load(int3(px, 0));

    if (!centerVM && IsDepthSky(centerDepth)) {
        g_outSunVis[px] = 1.0;
        return;
    }

    // Contact-shadow preservation: tiny penumbra stays sharp without blurring
    float tanHalf = max(g_hdri.sunDirAndRadius.w * max(g_sunParams.y, 0.0), 0.0);
    if (tanHalf <= 1e-5 || (centerPen < 0.12 && centerVis < 0.02)) {
        g_outSunVis[px] = centerVis;
        return;
    }

    float3 centerP;
    if (!ReconstructSurfaceWorldPos(id.xy, centerDepth, centerVM, centerP)) {
        g_outSunVis[px] = centerVis;
        return;
    }
    float3 centerNg = DecodeMatMetaGeoNormal(centerMeta);
    float viewDist = max(length(centerP - g_frame.cameraPosAndTime.xyz), 1.0);
    float planeEps = max(0.25, viewDist * 0.0025);
    float distEps = max(2.5, viewDist * 0.02);

    static const float kW[5] = { 0.0625, 0.25, 0.375, 0.25, 0.0625 };
    float visSum = 0.0;
    float wSum = 0.0;

    [unroll]
    for (int dy = -2; dy <= 2; ++dy) {
        [unroll]
        for (int dx = -2; dx <= 2; ++dx) {
            int2 q = clamp(px + int2(dx, dy), int2(0, 0), int2(dims) - 1);
            uint qMeta = g_matMetaNg.Load(int3(q, 0));
            bool qVM = (qMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;
            if (qVM != centerVM) continue; // Strict viewmodel/world domain isolation

            float qDepth = g_depth.Load(int3(q, 0));
            if (!qVM && IsDepthSky(qDepth)) continue;

            float3 qP;
            if (!ReconstructSurfaceWorldPos(uint2(q), qDepth, qVM, qP)) continue;
            float3 qNg = DecodeMatMetaGeoNormal(qMeta);
            float3 delta = qP - centerP;
            float planeDist = abs(dot(delta, centerNg));
            float worldDist = length(delta);

            float normW = pow(saturate(dot(centerNg, qNg)), 8.0);
            float w = kW[dx + 2] * kW[dy + 2]
                    * normW
                    * exp(-planeDist / planeEps)
                    * exp(-worldDist / distEps);
            visSum += g_rawSunVisIn.Load(int3(q, 0)) * w;
            wSum += w;
        }
    }

    g_outSunVis[px] = (wSum > 1e-5) ? (visSum / wSum) : centerVis;
}
