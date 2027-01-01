#pragma once
#ifndef AFX_RT_GBUFFER_SHADERS_H
#define AFX_RT_GBUFFER_SHADERS_H

// ============================================================================
// Embedded SM5.0 HLSL Shaders for SourceMVM's DX11 G-Buffer Pass & 1x Resolve:
//   - FullscreenTriangleVS
//   - FallbackGBufferPS (Frame-0 zero-blackout fallback while DXBC derives)
//   - GBufferResolvePS (1x & MSAA nearest-depth resolve -> 1x SHARED_NTHANDLE
//     RTV|SRV targets + exact Citardauq (DiffuseColor, SpecularF0)->(BaseColor, M)
//     quadratic solver + exact reversible HDR emissive uncompression)
//   - StaticVelocityPS (analytic world / viewmodel / sky reprojection -> R16G16F)
//   - DynamicVelocityVS / DynamicVelocityPS (curr+prev SO / viewmodel vertex
//     streams with linear-Z epsilon gate -> overwrites dynamic actor pixels)
// ============================================================================

namespace Filmmaker::RtLighting::GBufferShaders {

inline constexpr char kFullscreenTriangleVsHlsl[] = R"HLSL(
struct VsOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VsOut main(uint id : SV_VertexID) {
    VsOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv = uv;
    return o;
}
)HLSL";

// Minimal Frame-0 fallback G-Buffer PS reading only SV_Position (guaranteed to
// link with ANY CS2 vertex shader signature). Stamps RT_GBUF_FLAG_FALLBACK_HEUR
// (1 << 13) and RT_GBUF_FLAG_NO_MATERIAL_AO (1 << 11) so GBufferResolvePS fills
// geometric normal from min-slope depth and DX12 MaterialOverrideCS substitutes
// authoritative VPK bindless PBR via MVMCAST8 snapped ray on Frame 0!
inline constexpr char kFallbackGBufferPsHlsl[] = R"HLSL(
cbuffer RtGbufMeta : register(b10) {
    uint4 g_meta;
};

struct PsOut {
    float4 o0 : SV_Target0;
    float4 o1 : SV_Target1;
    float4 o2 : SV_Target2;
    float4 o3 : SV_Target3;
    uint   o4 : SV_Target4;
};

PsOut main(float4 pos : SV_Position) {
    PsOut o;
    o.o0 = float4(0.0, 0.0, 0.0, 1.0);
    o.o1 = float4(0.5, 0.5, 0.5, 1.0);
    o.o2 = float4(0.0, 0.0, 1.0, 0.7);
    o.o3 = float4(0.04, 0.04, 0.04, 0.0);
    // Low 16 bits: class | flags | NO_MATERIAL_AO (0x0800) | FALLBACK_HEUR (0x2000).
    // Upper 16 bits = 0 triggers min-slope depth N_g reconstruction in GBufferResolvePS.
    o.o4 = (g_meta.x & 0xFFFFu) | 0x2800u;
    return o;
}
)HLSL";

// Fullscreen G-Buffer resolve writing directly to 1x SHARED_NTHANDLE RTV|SRV textures
// (no illegal SHARED_NTHANDLE on DSV/UAV, zero extra CopyResource).
// Compile twice: RT_MSAA_ENABLED=0 and RT_MSAA_ENABLED=1.
inline constexpr char kGBufferResolvePsHlsl[] = R"HLSL(
cbuffer RtGBufferResolveCB : register(b0) {
    row_major float4x4 g_invViewProj;
    row_major float4x4 g_vmInvViewProj;
    float4 g_cameraPosAndFlags;     // xyz = cameraPos, w = asfloat(flags: bit0=reversed, bit1=compressedHdr)
    float4 g_cameraForwardAndPad;   // xyz = cameraForward, w = 0
    float4 g_depthParams;           // x = minDepth, y = span, z = reversed(1/0), w = vmMaxDepth (0.1)
    uint4  g_dimsAndSubrect;        // x = outW, y = outH, z = usedDepthW, w = usedDepthH
};

#if RT_MSAA_ENABLED
Texture2DMS<float4> g_srcEmissive    : register(t0);
Texture2DMS<float4> g_srcDiffuseAo   : register(t1);
Texture2DMS<float4> g_srcNormalRough : register(t2);
Texture2DMS<float4> g_srcSpecF0Metal : register(t3);
Texture2DMS<uint>   g_srcMatMeta     : register(t4);
Texture2DMS<float>  g_srcDepth       : register(t5);
#else
Texture2D<float4>   g_srcEmissive    : register(t0);
Texture2D<float4>   g_srcDiffuseAo   : register(t1);
Texture2D<float4>   g_srcNormalRough : register(t2);
Texture2D<float4>   g_srcSpecF0Metal : register(t3);
Texture2D<uint>     g_srcMatMeta     : register(t4);
Texture2D<float>    g_srcDepth       : register(t5);
#endif

static const uint kFlagViewmodel    = 1u << 5;
static const uint kFlagHasEmissive  = 1u << 10;
static const uint kFlagSkinned      = 1u << 15;
static const uint kClassCloth       = 12u;
static const uint kFlagWeaponF0_02  = 1u << 12;

struct VsOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

struct ResolveOut {
    float  viewZ       : SV_Target0; // R32_FLOAT (linear positive ViewZ for NRD)
    float4 normRough   : SV_Target1; // R16G16B16A16_FLOAT (world shading N.xyz + linear roughness)
    float4 diffuseAo   : SV_Target2; // R8G8B8A8_UNORM_SRGB (linear DiffuseColor -> sRGB + linear AO)
    float4 specF0Metal : SV_Target3; // R8G8B8A8_UNORM (SpecularF0.rgb + exact solved Metallic)
    float4 emissive    : SV_Target4; // R16G16B16A16_FLOAT (uncompressed linear HDR emissive / Eevee+Hybrid native direct+spec)
    uint   matMetaNg   : SV_Target5; // R32_UINT (class | flags | snorm8x2 oct N_g << 16)
    float  rawDepth    : SV_Target6; // R32_FLOAT (nearest-sample hardware depth)
};

float LoadDepthSample(int2 px, uint sampleIdx) {
#if RT_MSAA_ENABLED
    return g_srcDepth.Load(px, sampleIdx);
#else
    return g_srcDepth.Load(int3(px, 0));
#endif
}

bool IsSkyRawDepth(float rawDepth, bool reversed, bool isViewmodel) {
    if (isViewmodel) {
        return rawDepth < 1e-7 || rawDepth > 0.999999;
    }
    float span = max(g_depthParams.y, 1e-12);
    float normD = (rawDepth - g_depthParams.x) / span;
    if (reversed) {
        return rawDepth < 1e-7 || normD < 1e-7;
    }
    return rawDepth > 0.999999 || normD > 0.999999;
}

bool IsTrueSky2DRawDepth(float rawDepth, bool reversed, bool isViewmodel) {
    if (isViewmodel) {
        return rawDepth <= 1e-6 || rawDepth >= (1.0 - 1e-6);
    }
    return reversed ? (rawDepth <= 1e-6) : (rawDepth >= (1.0 - 1e-6));
}

float3 UnprojectWorld(float2 uv, float rawDepth, bool isViewmodel) {
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    if (isViewmodel) {
        // CS2 [0, 0.1] separate-FOV projection + camera eye rebase (EnvironmentShaders.h:505, RtMaterialOverride.hlsl:211)
        float vmMax = max(g_depthParams.w, 1e-4);
        float4 h   = mul(g_vmInvViewProj, float4(ndc, saturate(rawDepth / vmMax), 1.0));
        float4 eye = mul(g_vmInvViewProj, float4(0.0, 0.0, 1.0, 0.0));
        if (abs(h.w) > 1e-8 && abs(eye.w) > 1e-8) {
            return g_cameraPosAndFlags.xyz + (h.xyz / h.w) - (eye.xyz / eye.w);
        }
        return (abs(h.w) > 1e-8) ? (h.xyz / h.w) : g_cameraPosAndFlags.xyz;
    }
    float span  = max(g_depthParams.y, 1e-12);
    float normD = saturate((rawDepth - g_depthParams.x) / span);
    float4 w = mul(g_invViewProj, float4(ndc, normD, 1.0));
    return w.xyz / (abs(w.w) > 1e-8 ? w.w : 1e-8);
}

uint PackOctNormal8x2(float3 n) {
    float lenSq = dot(n, n);
    n = (lenSq > 1e-12) ? (n * rsqrt(lenSq)) : float3(0.0, 0.0, 1.0);
    float l1 = abs(n.x) + abs(n.y) + abs(n.z);
    float2 oct = n.xy * rcp(max(l1, 1e-12));
    if (n.z < 0.0) {
        oct = (1.0 - abs(oct.yx)) * float2(oct.x >= 0.0 ? 1.0 : -1.0, oct.y >= 0.0 ? 1.0 : -1.0);
    }
    int2 q = clamp((int2)round(oct * 127.0), -127, 127);
    return (uint(q.x) & 0xFFu) | ((uint(q.y) & 0xFFu) << 8u);
}

float3 ReconstructMinSlopeNormal(int2 px, int2 maxPx, uint sampleIdx, float centerDepth, bool isViewmodel) {
    int2 pxL = int2(max(px.x - 1, 0), px.y);
    int2 pxR = int2(min(px.x + 1, maxPx.x), px.y);
    int2 pxU = int2(px.x, max(px.y - 1, 0));
    int2 pxD = int2(px.x, min(px.y + 1, maxPx.y));
    float2 invDim = rcp(max(float2(g_dimsAndSubrect.zw), float2(1.0, 1.0)));

    float3 pC = UnprojectWorld((float2(px)  + 0.5) * invDim, centerDepth, isViewmodel);
    float3 pL = UnprojectWorld((float2(pxL) + 0.5) * invDim, LoadDepthSample(pxL, sampleIdx), isViewmodel);
    float3 pR = UnprojectWorld((float2(pxR) + 0.5) * invDim, LoadDepthSample(pxR, sampleIdx), isViewmodel);
    float3 pU = UnprojectWorld((float2(pxU) + 0.5) * invDim, LoadDepthSample(pxU, sampleIdx), isViewmodel);
    float3 pD = UnprojectWorld((float2(pxD) + 0.5) * invDim, LoadDepthSample(pxD, sampleIdx), isViewmodel);

    float3 dx = (dot(pR - pC, pR - pC) < dot(pC - pL, pC - pL)) ? (pR - pC) : (pC - pL);
    float3 dy = (dot(pD - pC, pD - pC) < dot(pC - pU, pC - pU)) ? (pD - pC) : (pC - pU);
    float3 n = cross(dx, dy);
    float lenSq = dot(n, n);
    if (lenSq < 1e-12) return float3(0.0, 0.0, 1.0);
    n *= rsqrt(lenSq);
    if (dot(n, g_cameraPosAndFlags.xyz - pC) < 0.0) n = -n;
    return n;
}

// Exact Citardauq quadratic solver matching RtGBufferMath.h::RecoverBaseColorAndMetallic (#44 Sec. 2)
float SolveMetallicExact(float3 D, float3 F, bool weaponF0_02, float directMetallic) {
    if (directMetallic >= 0.0) return saturate(directMetallic);
    float f0 = weaponF0_02 ? 0.02 : 0.04;
    float d = max(D.x, max(D.y, D.z));
    float f = max(F.x, max(F.y, F.z));
    if (d < 1e-4) return (f > 1e-5) ? 1.0 : 0.0;
    if (f <= f0 + 0.002) return 0.0;
    float s = f + d;
    float disc = max(0.0, s * s - 4.0 * f0 * d);
    float denom = s + sqrt(disc);
    float u = (denom > 1e-8) ? saturate((2.0 * d) / denom) : 0.0;
    return 1.0 - u;
}

float3 UncompressHdr(float3 c, bool compressed) {
    c = max(c, 0.0);
    if (!compressed) return c;
    float peak = min(max(c.r, max(c.g, c.b)), 0.99951171875);
    return c * rcp(max(1.0 - peak, 1e-4));
}

ResolveOut main(VsOut i) {
    uint flags = asuint(g_cameraPosAndFlags.w);
    bool reversed      = (flags & 1u) != 0u;
    bool compressedHdr = (flags & 2u) != 0u;

    int2 maxPx = int2(max(g_dimsAndSubrect.z, 1u) - 1u, max(g_dimsAndSubrect.w, 1u) - 1u);
    int2 srcPx = clamp(int2(i.uv * float2(g_dimsAndSubrect.zw)), int2(0, 0), maxPx);

    uint bestS = 0u;
    float bestDepth = LoadDepthSample(srcPx, 0u);

#if RT_MSAA_ENABLED
    uint dw = 0u, dh = 0u, numSamples = 1u;
    g_srcDepth.GetDimensions(dw, dh, numSamples);
    [unroll(8)]
    for (uint s = 1u; s < numSamples; ++s) {
        float d = g_srcDepth.Load(srcPx, s);
        bool closer = reversed ? (d > bestDepth) : (d < bestDepth);
        if (closer) {
            bestDepth = d;
            bestS = s;
        }
    }
    float4 emSample   = g_srcEmissive.Load(srcPx, bestS);
    float4 diffSample = g_srcDiffuseAo.Load(srcPx, bestS);
    float4 normSample = g_srcNormalRough.Load(srcPx, bestS);
    float4 specSample = g_srcSpecF0Metal.Load(srcPx, bestS);
    uint   meta       = g_srcMatMeta.Load(srcPx, bestS);
#else
    float4 emSample   = g_srcEmissive.Load(int3(srcPx, 0));
    float4 diffSample = g_srcDiffuseAo.Load(int3(srcPx, 0));
    float4 normSample = g_srcNormalRough.Load(int3(srcPx, 0));
    float4 specSample = g_srcSpecF0Metal.Load(int3(srcPx, 0));
    uint   meta       = g_srcMatMeta.Load(int3(srcPx, 0));
#endif

    ResolveOut o;
    o.rawDepth = bestDepth;

    bool isViewmodel = (meta & kFlagViewmodel) != 0u;
    bool isSky = IsSkyRawDepth(bestDepth, reversed, isViewmodel);
    bool isTrueSky2D = isSky && IsTrueSky2DRawDepth(bestDepth, reversed, isViewmodel);
    bool isSkybox3D = isSky && !isTrueSky2D;
    float3 emLinear = UncompressHdr(emSample.rgb, compressedHdr);

    if (isTrueSky2D) {
        o.viewZ       = 1e6;
        o.normRough   = float4(0.0, 0.0, 1.0, 1.0);
        o.diffuseAo   = float4(0.0, 0.0, 0.0, 1.0);
        o.specF0Metal = float4(0.0, 0.0, 0.0, 0.0);
        o.emissive    = float4(emLinear, 1.0);
        o.matMetaNg   = meta;
        return o;
    }

    float viewZ = 1e6;
    float3 nShade = normSample.xyz;
    float nLenSq = dot(nShade, nShade);
    if (isSkybox3D) {
        // Distant 3D skybox geometry (skyline/buildings/cranes/trees in [farEdge, 1.0) std-Z
        // or (0.0, minDepth] rev-Z): keep viewZ = 1e6 so 0 RT rays are traced, while preserving
        // resolved Albedo, Normal, Roughness, SpecularF0/Metal, Emissive & MatMeta so HDRI
        // SkyBackdropCS (#386/#392/#402) relights the 3D skyline cleanly instead of clipping black!
        nShade = (nLenSq >= 1e-6) ? (nShade * rsqrt(nLenSq)) : float3(0.0, 0.0, 1.0);
    } else {
        float2 subUv = (float2(srcPx) + 0.5) * rcp(max(float2(g_dimsAndSubrect.zw), float2(1.0, 1.0)));
        float3 worldPos = UnprojectWorld(subUv, bestDepth, isViewmodel);
        viewZ = max(0.01, dot(worldPos - g_cameraPosAndFlags.xyz, g_cameraForwardAndPad.xyz));

        float3 nGeoFallback = float3(0.0, 0.0, 1.0);
        bool needGeoNormal = ((meta >> 16u) == 0u) || (nLenSq < 1e-6);
        if (needGeoNormal) {
            nGeoFallback = ReconstructMinSlopeNormal(srcPx, maxPx, bestS, bestDepth, isViewmodel);
        }
        nShade = (nLenSq >= 1e-6) ? (nShade * rsqrt(nLenSq)) : nGeoFallback;
        if ((meta >> 16u) == 0u) {
            meta = (meta & 0xFFFFu) | (PackOctNormal8x2(nGeoFallback) << 16u);
        }
    }

    float3 diffColor = saturate(diffSample.rgb);
    float  matAo     = saturate(diffSample.a);
    float3 specF0    = saturate(specSample.rgb);
    bool   weaponF0  = (meta & kFlagWeaponF0_02) != 0u;
    float  f0Diel    = weaponF0 ? 0.02 : 0.04;
    // UNORM sentinel: o3.a == 0.0 triggers exact Citardauq algebraic solve;
    // o3.a >= 1/255 carries direct metallic encoded as (1 + 254*M) / 255.
    float  directM   = (specSample.a > (0.5 / 255.0)) ? saturate((specSample.a * 255.0 - 1.0) / 254.0) : -1.0;
    float  metallic  = SolveMetallicExact(diffColor, specF0, weaponF0, directM);
    // Sheen in csgo_character is not conductor F0. Solving for metal from a
    // nearly black diffuse term is ill-conditioned (even 0.04 can solve to 1).
    // Only repair inferred fabric. Preserve authored metallic, weapons and
    // bright low-diffuse hardware that shares this character draw.
    bool cloth = (meta & kFlagSkinned) != 0u && (meta & 15u) == kClassCloth;
    if (cloth && !weaponF0 && directM < 0.0) {
        float peakF = max(specF0.r, max(specF0.g, specF0.b));
        float peakD = max(diffColor.r, max(diffColor.g, diffColor.b));
        float hardware = smoothstep(0.16, 0.36, peakF) * (1.0 - smoothstep(0.004, 0.03, peakD));
        metallic *= hardware;
        specF0 = lerp(min(specF0, 0.036), specF0, hardware);
        normSample.w = lerp(max(normSample.w, 0.64), normSample.w, hardware);
    }
    if (directM >= 0.0) {
        // Project SpecularF0 onto the energy-conserving metallic-workflow manifold F0 = lerp(f0Diel, BaseColor, M):
        // CS2 cloth shaders output bright cloth-sheen F0_cloth = sqrt(BaseColor)*cb0[10] (~0.40) with M=0, and
        // specular-boost shaders scale dielectric F0 up to 4x with M=0; without this projection, downstream
        // RecoverBaseColor = diff + F0 - f0Diel*(1-M) adds +0.36 chalky silver-grey onto dark navy uniforms (#189/#192).
        float  mBlend  = smoothstep(0.80, 0.98, metallic);
        float3 baseEst = lerp(saturate(diffColor / max(1.0 - metallic, 0.05)), specF0, mBlend);
        specF0 = lerp(float3(f0Diel, f0Diel, f0Diel), baseEst, metallic);
    }

    if (max(emLinear.r, max(emLinear.g, emLinear.b)) > 1e-4) {
        meta |= kFlagHasEmissive;
    }

    o.viewZ       = viewZ;
    o.normRough   = float4(nShade, clamp(normSample.w, 0.04, 1.0));
    o.diffuseAo   = float4(diffColor, matAo);
    o.specF0Metal = float4(specF0, metallic);
    o.emissive    = float4(emLinear, 1.0);
    o.matMetaNg   = meta;
    return o;
}
)HLSL";

// Fullscreen analytic camera reprojection for static world, viewmodel [0,0.1], and sky.
// Writes screen-space UV delta (prevUv - currUv) into 1x SHARED_NTHANDLE R16G16_FLOAT RTV.
inline constexpr char kStaticVelocityPsHlsl[] = R"HLSL(
cbuffer RtStaticVelocityCB : register(b0) {
    row_major float4x4 g_invViewProj;
    row_major float4x4 g_prevViewProj;
    row_major float4x4 g_vmInvViewProj;
    row_major float4x4 g_prevVmViewProj;
    float4 g_cameraPosAndPad; // xyz = cameraPos, w = 0
    float4 g_depthParams;     // x = minDepth, y = span, z = reversed(1/0), w = vmMaxDepth (0.1)
    float4 g_jitterAndFlags;  // xy = currJitterUv, zw = prevJitterUv
    float4 g_mvScaleAndFlags; // xy = mvOutputScale (1.0=UV, dims=px), z = asfloat(reversedDepth), w = unchanged VP and jitter
};

Texture2D<float> g_resolvedRawDepth : register(t0);
Texture2D<uint>  g_resolvedMatMeta  : register(t1);

static const uint kFlagViewmodel = 1u << 5;

struct VsOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

float2 main(VsOut i) : SV_Target0 {
    int2 px = int2(i.pos.xy);
    float rawDepth = g_resolvedRawDepth.Load(int3(px, 0));
    uint  meta     = g_resolvedMatMeta.Load(int3(px, 0));
    bool  reversed = (asuint(g_mvScaleAndFlags.z) & 1u) != 0u;
    bool  isVm     = (meta & kFlagViewmodel) != 0u;
    // Dynamic draws overwrite this base value. Avoid world-space roundoff at rest.
    if (!isVm && g_mvScaleAndFlags.w > 0.5) return float2(0.0, 0.0);

    float2 ndc = float2(i.uv.x * 2.0 - 1.0, 1.0 - i.uv.y * 2.0);
    float3 reprojPos;
    if (isVm) {
        // Keep reprojPos in g_vmInvViewProj's native coordinate space (CS2's viewmodel matrix is
        // camera-relative with eye at origin, while g_prevVmViewProj = Inverse(prev vmInvViewProj)
        // lives in that exact same space; rebasing by +g_cameraPos would project ~2000 HU off-screen!).
        float vmMax = max(g_depthParams.w, 1e-4);
        float4 h = mul(g_vmInvViewProj, float4(ndc, saturate(rawDepth / vmMax), 1.0));
        if (abs(h.w) <= 1e-8) return float2(0.0, 0.0);
        reprojPos = h.xyz / h.w;
    } else {
        float span  = max(g_depthParams.y, 1e-12);
        float normD = (rawDepth - g_depthParams.x) / span;
        bool  isSky = reversed ? (rawDepth < 1e-7 || normD < 1e-7) : (rawDepth > 0.999999 || normD > 0.999999);
        float reprojNormD = isSky ? (reversed ? 1e-5 : (1.0 - 1e-5)) : saturate(normD);
        float4 w = mul(g_invViewProj, float4(ndc, reprojNormD, 1.0));
        reprojPos = w.xyz / (abs(w.w) > 1e-8 ? w.w : 1e-8);
    }

    float4 prevClip = isVm ? mul(g_prevVmViewProj, float4(reprojPos, 1.0))
                           : mul(g_prevViewProj,   float4(reprojPos, 1.0));
    if (abs(prevClip.w) < 1e-6) return float2(0.0, 0.0);

    float2 prevNdc = prevClip.xy / prevClip.w;
    float2 prevUv  = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);

    float2 unjitteredCurr = i.uv   - g_jitterAndFlags.xy;
    float2 unjitteredPrev = prevUv - g_jitterAndFlags.zw;
    return (unjitteredPrev - unjitteredCurr) * g_mvScaleAndFlags.xy;
}
)HLSL";

// Dynamic actor / viewmodel velocity raster pass (#44 Sec. 4):
// Reads dual 12B vertex buffers (POSITION0 = currWorldPos, POSITION1 = prevWorldPos),
// rasterizes with toward-camera depth bias + polarity-aware depth test + linear-Z
// epsilon guard against resolved ViewZ so only visible dynamic pixels overwrite MV.
inline constexpr char kDynamicVelocityVsHlsl[] = R"HLSL(
cbuffer RtDynamicVelocityCB : register(b0) {
    row_major float4x4 g_currViewProj;
    row_major float4x4 g_prevViewProj;
    float4 g_cameraPosAndVmFlag;     // xyz = cameraPos, w = asfloat(expectViewmodel ? 1 : 0)
    float4 g_cameraForwardAndScale;  // xyz = cameraForward, w = 0
    float4 g_jitterAndScale;         // xy = currJitterUv - prevJitterUv, zw = mvOutputScale
};

struct VsIn {
    float3 currPos : POSITION0;
    float3 prevPos : POSITION1;
};

struct VsOut {
    float4 pos      : SV_Position;
    float4 currClip : TEXCOORD0;
    float4 prevClip : TEXCOORD1;
    float  linZ     : TEXCOORD2;
};

VsOut main(VsIn v) {
    VsOut o;
    o.currClip = mul(g_currViewProj, float4(v.currPos, 1.0));
    o.prevClip = mul(g_prevViewProj, float4(v.prevPos, 1.0));
    o.pos      = o.currClip;
    o.linZ     = dot(v.currPos - g_cameraPosAndVmFlag.xyz, g_cameraForwardAndScale.xyz);
    return o;
}
)HLSL";

inline constexpr char kDynamicVelocityPsHlsl[] = R"HLSL(
cbuffer RtDynamicVelocityCB : register(b0) {
    row_major float4x4 g_currViewProj;
    row_major float4x4 g_prevViewProj;
    float4 g_cameraPosAndVmFlag;
    float4 g_cameraForwardAndScale;
    float4 g_jitterAndScale;
};

Texture2D<float> g_sceneViewZ   : register(t0);
Texture2D<uint>  g_sceneMatMeta : register(t1);

static const uint kFlagViewmodel = 1u << 5;

struct VsOut {
    float4 pos      : SV_Position;
    float4 currClip : TEXCOORD0;
    float4 prevClip : TEXCOORD1;
    float  linZ     : TEXCOORD2;
};

float2 main(VsOut i) : SV_Target0 {
    int2 px = int2(i.pos.xy);
    uint meta = g_sceneMatMeta.Load(int3(px, 0));
    bool expectVm = (asuint(g_cameraPosAndVmFlag.w) & 1u) != 0u;
    bool pixelVm  = (meta & kFlagViewmodel) != 0u;
    if (pixelVm != expectVm) discard;

    float sceneZ = g_sceneViewZ.Load(int3(px, 0));
    float eps = expectVm ? max(0.075, 0.003 * sceneZ) : max(1.5, 0.004 * sceneZ);
    if (!isfinite(i.linZ) || abs(i.linZ - sceneZ) > eps) discard;

    if (i.currClip.w <= 1e-6 || i.prevClip.w <= 1e-6 || !all(isfinite(i.prevClip))) discard;
    float2 currNdc = i.currClip.xy / i.currClip.w;
    float2 prevNdc = i.prevClip.xy / i.prevClip.w;
    float2 currUv  = float2(currNdc.x * 0.5 + 0.5, 0.5 - currNdc.y * 0.5);
    float2 prevUv  = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
    return ((prevUv - currUv) + g_jitterAndScale.xy) * g_jitterAndScale.zw;
}
)HLSL";

} // namespace Filmmaker::RtLighting::GBufferShaders

#endif // AFX_RT_GBUFFER_SHADERS_H
