// ============================================================================
// RtSvgf.hlsl — Phase-2 Production SVGF / A-Trous Spatiotemporal Denoiser
// for Sun Penumbra (NRD SIGMA format), Diffuse RTGI, and Lobe-Matched
// Specular RT Reflections with Strict Domain Isolation + NRD R10G10B10A2
// Normal/Roughness Packing.
//
// Compiles cleanly under SM 6.5 (NO -enable-16bit-types):
//   dxc.exe -T cs_6_5 -O3 -E PackNrdNormalRoughnessCS RtSvgf.hlsl
//   dxc.exe -T cs_6_5 -O3 -E SvgfShadowTemporalCS     RtSvgf.hlsl
//   dxc.exe -T cs_6_5 -O3 -E SvgfShadowAtrousCS       RtSvgf.hlsl
//   dxc.exe -T cs_6_5 -O3 -E SvgfDiffuseTemporalCS    RtSvgf.hlsl
//   dxc.exe -T cs_6_5 -O3 -E SvgfSpecularTemporalCS   RtSvgf.hlsl
//   dxc.exe -T cs_6_5 -O3 -E SvgfAtrousCS             RtSvgf.hlsl
//   dxc.exe -T cs_6_5 -O3 -E SvgfCompositeHdrCS       RtSvgf.hlsl
// ============================================================================

#include "RtLightingAbi.h"

cbuffer FrameParamsCB : register(b0) {
    RtLightingFrameParams g_frame;
};

cbuffer SvgfPassCB : register(b1) {
    uint  g_stepSize;          // A-Trous stride: 1, 2, 4
    uint  g_channelMode;       // 0 = Diffuse RTGI, 1 = Specular Reflections, 2 = Sun Shadow
    uint  g_flags;             // bit0=resetHistory, bit1=spatialOnly, bit2=hasTranslucency, bit3=glassPass, bit4=hasSpecVirtualMv, bit5=writeSunVisOut, bit6=aoPreApplied, bit7=isLastAtrousIter, bit8=pathTracedDiffuse, bit9=lampHighlights
    uint  g_maxHistoryFrames;  // default 32 (diffuse), 12 (specular), 10 (shadow); 8 max on foliage
    float g_phiColor;          // luminance/color edge-stopping scale (e.g. 2.25 diffuse, 1.8 spec, 1.1 shadow)
    float g_phiNormal;         // normal power fallback (24 diffuse, 128 spec, 64 shadow)
    float g_phiDepth;          // linear depth edge scale (1.0)
    float g_tanSunHalfAngle;   // tan(sun angular radius) for contact-hardening penumbra scaling
    float g_historyAlphaMin;   // min temporal blend alpha (0.06 diffuse, 0.08 spec, 0.125 shadow)
    float g_virtualMotionBias; // specular virtual-motion blend factor (1.0)
    float g_fireflyMaxLuma;    // soft clamp ceiling for firefly suppression (0 = disabled)
    float g_detailPreserve;    // [0..1] Crisp SVGF v2 detail/sharpness weight (default 0.55)
};

// Shared geometric / material guides (SRV table t0..t11)
Texture2D<float>  g_viewZ               : register(t0);  // Current linear viewZ (R32F, >= 1e5 sky)
Texture2D<float>  g_prevViewZ           : register(t1);  // Previous linear viewZ (R32F)
Texture2D<float4> g_normalRoughness     : register(t2);  // Current NRD R10G10B10A2_UNORM (base or lobe-matched spec)
Texture2D<float4> g_prevNormalRoughness : register(t3);  // Previous NRD R10G10B10A2_UNORM
Texture2D<float4> g_motionVectors       : register(t4);  // IN_MV (RGBA16F: prevUv-currUv, dViewZ, confidence)
Texture2D<uint>   g_matMeta             : register(t5);  // Current RT_MatMeta_Ng (R32_UINT)
Texture2D<uint>   g_domainMask          : register(t6);  // Current rtSpecValidationMask / domain (R8_UINT)
Texture2D<uint>   g_prevDomainMask      : register(t7);  // Previous domain mask (R8_UINT)

// Signal & history inputs (SRV table t8..t15)
Texture2D<float4> g_noisySignal         : register(t8);  // Raw noisy input (RGBA16F diff/spec, or R16F penumbra in .r)
Texture2D<float4> g_historySignal       : register(t9);  // Previous temporal signal (RGBA16F)
Texture2D<float4> g_historyMoments      : register(t10); // Previous (m1, m2, historyLen, variance)
Texture2D<float4> g_noisyTranslucency   : register(t11); // Optional IN_TRANSLUCENCY (shadow) or precomputed inSpecVirtualMv (specular, bit4)
Texture2D<float4> g_diffuseAlbedoAO     : register(t12); // Demodulation / Composite: DiffuseColor.rgb, AO.a
Texture2D<float4> g_specEnvBrdf         : register(t13); // Composite: F_traced.rgb (from EnvBRDF/clearcoat)
Texture2D<float4> g_directLightHdr      : register(t14); // Composite: Direct sun/ReSTIR-DI linear radiance
Texture2D<float4> g_emissiveHdr         : register(t15); // Composite: Linear emissive radiance
Texture2D<float4> g_historyTranslucency : register(t16);        // Previous frame translucency (shadow pass, slot 16)
Texture2D<uint>   g_prevMatMeta         : register(t0, space1); // Previous frame RT_MatMeta_Ng (diff/spec temporal, aliased at slot 16)

// Outputs (UAV table u0..u3)
RWTexture2D<float4> g_outColor          : register(u0);  // Denoised / Temporal output (RGBA16F or R10G10B10A2 pack)
RWTexture2D<float4> g_outMoments        : register(u1);  // Updated (m1, m2, historyLen, variance)
RWTexture2D<float>  g_outSunVis         : register(u2);  // Optional R16F scalar sunVisOut for Sync A MBOIT smoke
RWTexture2D<float4> g_outTranslucency   : register(u3);  // Optional denoised stained-glass translucency

// ============================================================================
// NRD-Compatible R10G10B10A2_UNORM Normal/Roughness Packing (#49 §4)
//   RG10 = octahedral world normal (~0.1 deg precision)
//   B10  = linear roughness (1024 levels)
//   A2   = 2-bit domain ID (0=World, 1=Viewmodel, 2=CoatLobe/Glass, 3=Foliage)
// ============================================================================
float4 NrdPackNormalRoughness10A2(float3 nWorld, float linearRoughness, uint matId2Bit) {
    float nLen = length(nWorld);
    float3 n = (nLen > 1e-6 && all(isfinite(nWorld))) ? (nWorld / nLen) : float3(0.0, 0.0, 1.0);
    float invL1 = 1.0 / (abs(n.x) + abs(n.y) + abs(n.z));
    float2 oct = n.xy * invL1;
    if (n.z < 0.0) {
        oct = (1.0 - abs(oct.yx)) * float2(oct.x >= 0.0 ? 1.0 : -1.0, oct.y >= 0.0 ? 1.0 : -1.0);
    }
    float2 encOct = saturate(oct * 0.5 + 0.5);
    float  encR   = saturate(linearRoughness);
    float  encId  = float(matId2Bit & 3u) * (1.0 / 3.0);
    return float4(encOct.x, encOct.y, encR, encId);
}

void NrdUnpackNormalRoughness10A2(float4 packed, out float3 nWorld, out float linearRoughness, out uint matId2Bit) {
    float2 oct = packed.xy * 2.0 - 1.0;
    float3 n = float3(oct.x, oct.y, 1.0 - abs(oct.x) - abs(oct.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    float lenSq = dot(n, n);
    nWorld = lenSq > 1e-10 ? (n * rsqrt(lenSq)) : float3(0.0, 0.0, 1.0);
    linearRoughness = saturate(packed.z);
    matId2Bit = uint(round(saturate(packed.w) * 3.0)) & 3u;
}

float Luminance(float3 rgb) {
    return dot(rgb, float3(0.2126, 0.7152, 0.0722));
}

float3 RgbToYCoCg(float3 c) {
    float y  =  0.25 * c.r + 0.5 * c.g + 0.25 * c.b;
    float co =  0.5  * c.r             - 0.5  * c.b;
    float cg = -0.25 * c.r + 0.5 * c.g - 0.25 * c.b;
    return float3(y, co, cg);
}

float3 YCoCgToRgb(float3 ycc) {
    float tmp = ycc.x - ycc.z;
    return max(float3(tmp + ycc.y, ycc.x + ycc.z, tmp - ycc.y), 0.0);
}

float3 SanitizeRadiance(float3 c, float maxLuma) {
    if (!all(isfinite(c)))
        return float3(0.0, 0.0, 0.0);
    c = max(c, 0.0);
    if (maxLuma > 0.0) {
        float l = Luminance(c);
        if (l > maxLuma)
            c *= (maxLuma / l);
    }
    return c;
}

bool IsSkyViewZ(float z) {
    return !isfinite(z) || z <= 0.0 || z >= 50000.0;
}

// Strict domain isolation bits: bit0=isViewmodel, bit1=isCoatLobe, bit2=isGlass.
uint DomainIsolationKey(uint mask) {
    return mask & (RT_SPEC_MASK_VIEWMODEL | RT_SPEC_MASK_COAT_LOBE | RT_SPEC_MASK_GLASS);
}

// Unpack snorm8x2 geometric normal N_g from RT_MatMeta_Ng[31:16] (matches RtGBuffer/RtReflections).
float3 UnpackGBufGeoNormal(uint matMetaNg) {
    int ix = int((matMetaNg >> 16u) << 24u) >> 24;
    int iy = int(matMetaNg) >> 24;
    float2 o = max(float2(-1.0, -1.0), float2(ix, iy) * (1.0 / 127.0));
    float3 n = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    float len2 = dot(n, n);
    return (len2 > 1e-10) ? (n * rsqrt(len2)) : float3(0.0, 0.0, 1.0);
}

// Reconstruct world position from pixel UV and linear depth along camera ray.
// Unprojects at mid-frustum z=0.5 (avoids reversed-Z z=0.0001 near-infinity FP32 cancellation).
float3 ReconstructWorldPosFromViewZ(int2 px, int2 dims, float viewZ) {
    float2 uv  = (float2(px) + 0.5) / float2(dims);
    float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float4 hMid = mul(g_frame.invViewProj, float4(ndc, 0.5, 1.0));
    if (abs(hMid.w) < 1e-6 || !all(isfinite(hMid)))
        return g_frame.cameraPosAndTime.xyz + g_frame.cameraForwardAndFov.xyz * viewZ;
    float3 midP = hMid.xyz / hMid.w;
    float3 dir  = midP - g_frame.cameraPosAndTime.xyz;
    float  len2 = dot(dir, dir);
    if (len2 < 1e-10 || !all(isfinite(dir)))
        return g_frame.cameraPosAndTime.xyz + g_frame.cameraForwardAndFov.xyz * viewZ;
    float3 rayDir = dir * rsqrt(len2);
    float cosTheta = max(dot(rayDir, g_frame.cameraForwardAndFov.xyz), 0.05);
    return g_frame.cameraPosAndTime.xyz + rayDir * (viewZ / cosTheta);
}

// Reconstruct previous-frame world position at previous pixel q from prevViewZ & prevInvViewProj.
bool TryReconstructPrevWorldPos(int2 q, int2 dims, float prevViewZ, float3 prevFwd, out float3 outPrevWorldP) {
    outPrevWorldP = float3(0.0, 0.0, 0.0);
    float2 uv  = (float2(q) + 0.5) / float2(dims);
    float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float4 hMid = mul(g_frame.prevInvViewProj, float4(ndc, 0.5, 1.0));
    if (abs(hMid.w) < 1e-6 || !all(isfinite(hMid)))
        return false;
    float3 dir  = (hMid.xyz / hMid.w) - g_frame.prevCameraPosAndDt.xyz;
    float  len2 = dot(dir, dir);
    if (len2 < 1e-10 || !all(isfinite(dir)))
        return false;
    float3 rayDir = dir * rsqrt(len2);
    float cosTheta = max(dot(rayDir, prevFwd), 0.05);
    outPrevWorldP = g_frame.prevCameraPosAndDt.xyz + rayDir * (prevViewZ / cosTheta);
    return all(isfinite(outPrevWorldP));
}

bool TryGetPrevCameraForward(out float3 outPrevFwd) {
    outPrevFwd = g_frame.cameraForwardAndFov.xyz;
    float4 prevMidH = mul(g_frame.prevInvViewProj, float4(0.0, 0.0, 0.5, 1.0));
    if (abs(prevMidH.w) < 1e-6 || !all(isfinite(prevMidH)))
        return false;
    float3 prevDir  = (prevMidH.xyz / prevMidH.w) - g_frame.prevCameraPosAndDt.xyz;
    float  prevLen2 = dot(prevDir, prevDir);
    if (prevLen2 < 1e-10 || !all(isfinite(prevDir)))
        return false;
    outPrevFwd = prevDir * rsqrt(prevLen2);
    return true;
}

// Compute expected previous-frame linear ViewZ. When IN_MV is 2-channel RG16F (mv.z == 0),
// derive exact previous ViewZ for BOTH translation AND pure in-place camera rotation
// (pure yaw/pitch rotation changes linear viewZ at screen edges by 10-20%!).
float ComputeExpectedPrevViewZ(int2 px, int2 dims, float viewZ, float4 mv, bool isVm) {
    if (isVm || abs(mv.z) > 1e-5)
        return max(viewZ + mv.z, 0.05);
    float3 camDelta = g_frame.cameraPosAndTime.xyz - g_frame.prevCameraPosAndDt.xyz;
    // Short-circuit ONLY when BOTH camera position AND pixel motion are zero.
    if (dot(camDelta, camDelta) < 1e-6 && dot(mv.xy, mv.xy) < 1e-8)
        return max(viewZ, 0.05);
    float3 prevFwd;
    if (!TryGetPrevCameraForward(prevFwd))
        return max(viewZ, 0.05);
    float3 worldP = ReconstructWorldPosFromViewZ(px, dims, viewZ);
    float  prevZ  = dot(worldP - g_frame.prevCameraPosAndDt.xyz, prevFwd);
    return (isfinite(prevZ) && prevZ > 0.05) ? prevZ : max(viewZ, 0.05);
}

// Hue-preserving soft luminance clamp: crushes 1-spp firefly spikes without shifting chroma.
float3 ClampLumaHuePreserving(float3 rgb, float maxLuma) {
    float l = Luminance(rgb);
    if (l > maxLuma && maxLuma > 0.0) {
        float excess = l - maxLuma;
        float knee   = max(maxLuma * 0.15, 0.02);
        float compressed = maxLuma + (excess * knee) / (knee + excess);
        rgb *= (compressed / max(l, 1e-6));
    }
    return rgb;
}

// 8-tap depth/normal/domain-aware trimmed-top-2 neighborhood firefly ceiling.
// Excludes the center pixel and drops the top 2 neighbor luminances when >= 5 valid
// neighbors exist (top 1 when >= 3 exist). At stride=2, every tap lands in a distinct
// half-res ReSTIR GI texel, eliminating both 1-px specular sparkles AND 2x2/3x3 upsampled
// half-res GI fireflies BEFORE temporal accumulation & A-Trous without dimming real sunlit edges.
// 4-tap cardinal cross firefly ceiling at +/-stride (50% fewer scattered loads than 8-tap box):
// At stride=3, ALL 4 cardinal taps land strictly outside any 2x2 or 3x3 half-res ReSTIR GI outlier
// cluster (crushing stray dark-interior polka dots) while staying inside >=8px real lamp pools.
float ComputeNeighborhoodFireflyCeiling(
    int2 px, int2 dims, int stride,
    float viewZ, float3 currN, uint currMatId, uint currDomain,
    float currR, bool checkRoughness,
    float sigmaScale, float refMaxScale, float minFloor, float hardCap)
{
    static const int2 kCross4[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
    float sumL  = 0.0;
    float sumL2 = 0.0;
    float max1  = 0.0;
    float max2  = 0.0;
    float count = 0.0;

    [unroll]
    for (int i = 0; i < 4; ++i) {
        int2 q = clamp(px + kCross4[i] * stride, int2(0, 0), dims - 1);
        uint qMask = g_domainMask.Load(int3(q, 0));
        if (DomainIsolationKey(qMask) != currDomain)
            continue;
        if (checkRoughness && (qMask & RT_SPEC_MASK_UNTRACED) != 0u)
            continue;

        float qz = g_viewZ.Load(int3(q, 0));
        if (IsSkyViewZ(qz))
            continue;
        if (abs(qz - viewZ) > max(3.0 * float(stride), 0.08 * viewZ * float(stride)))
            continue;

        float3 qn; float qr; uint qMatId;
        NrdUnpackNormalRoughness10A2(g_normalRoughness.Load(int3(q, 0)), qn, qr, qMatId);
        if (qMatId != currMatId || dot(currN, qn) < 0.72)
            continue;
        if (checkRoughness && abs(qr - currR) > 0.18)
            continue;

        float ql = Luminance(SanitizeRadiance(g_noisySignal.Load(int3(q, 0)).rgb, hardCap));
        sumL  += ql;
        sumL2 += ql * ql;
        if (ql >= max1)      { max2 = max1; max1 = ql; }
        else if (ql > max2)  { max2 = ql; }
        count += 1.0;
    }

    if (count < 2.5)
        return -1.0;

    // Trim top-1 brightest tap out of 3..4 valid taps: immune to single outlier neighbor while
    // preserving >=8px indoor lamp pools (where >=2 cardinal taps lie inside the pool).
    float trimSum   = max(0.0, sumL  - max1);
    float trimSum2  = max(0.0, sumL2 - max1 * max1);
    float trimCount = count - 1.0;
    float meanL     = trimSum / max(trimCount, 1.0);
    float varL      = max(0.0, trimSum2 / max(trimCount, 1.0) - meanL * meanL);
    float stdL      = sqrt(varL);
    float ceiling   = max(max2 * refMaxScale, meanL + sigmaScale * stdL) + minFloor;
    return (hardCap > 0.0) ? min(ceiling, hardCap) : ceiling;
}

// ----------------------------------------------------------------------------
// Entry 1: Pack arbitrary float4(N.xyz, linearRoughness) + RT_MatMeta_Ng into
// NRD-compatible R10G10B10A2_UNORM.
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void PackNrdNormalRoughnessCS(uint3 tid : SV_DispatchThreadID) {
    int2 dims = int2(g_frame.renderDims.xy);
    int2 px   = int2(tid.xy);
    if (any(px >= dims))
        return;

    float4 nr = g_noisySignal.Load(int3(px, 0)); // xyz = world normal, w = linear roughness
    uint meta = g_matMeta.Load(int3(px, 0));
    uint dmask = g_domainMask.Load(int3(px, 0));

    uint matId2Bit = 0u;
    if ((meta & RT_GBUF_FLAG_VIEWMODEL) != 0u || (dmask & RT_SPEC_MASK_VIEWMODEL) != 0u)
        matId2Bit = 1u;
    else if ((dmask & (RT_SPEC_MASK_COAT_LOBE | RT_SPEC_MASK_GLASS)) != 0u || (meta & RT_GBUF_FLAG_GLASS_PROXY) != 0u)
        matId2Bit = 2u;
    else if ((meta & RT_GBUF_FLAG_FOLIAGE) != 0u)
        matId2Bit = 3u;

    g_outColor[px] = NrdPackNormalRoughness10A2(nr.xyz, nr.w, matId2Bit);
}

// ----------------------------------------------------------------------------
// Entry 2: Sun Penumbra Temporal Reprojection (SIGMA_SHADOW input contract)
//   g_noisySignal.r = IN_PENUMBRA (hitDist clamped to penumbra; >= 65000 = miss/lit)
//   g_outColor      = float4(vis, penumbraRadiusPx, rawHitDist, valid)
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void SvgfShadowTemporalCS(uint3 tid : SV_DispatchThreadID) {
    int2 dims = int2(g_frame.renderDims.xy);
    int2 px   = int2(tid.xy);
    if (any(px >= dims))
        return;

    float viewZ = g_viewZ.Load(int3(px, 0));
    if (IsSkyViewZ(viewZ)) {
        g_outColor[px]   = float4(1.0, 0.0, 65504.0, 0.0);
        g_outMoments[px] = float4(1.0, 1.0, 0.0, 0.0);
        if ((g_flags & 32u) != 0u)
            g_outSunVis[px] = 1.0;
        if ((g_flags & 4u) != 0u)
            g_outTranslucency[px] = float4(1.0, 1.0, 1.0, 1.0);
        return;
    }

    float rawPenumbra = g_noisySignal.Load(int3(px, 0)).r;
    float currVis = (!isfinite(rawPenumbra) || rawPenumbra >= 65000.0) ? 1.0 : 0.0;
    float currHitDist = (currVis < 0.5) ? max(rawPenumbra, 0.0) : 65504.0;

    float3 currN; float currR; uint currMatId;
    NrdUnpackNormalRoughness10A2(g_normalRoughness.Load(int3(px, 0)), currN, currR, currMatId);
    uint currMeta   = g_matMeta.Load(int3(px, 0));
    uint currDomain = DomainIsolationKey(g_domainMask.Load(int3(px, 0)));

    // SIGMA-style 3x3 depth/normal/domain-gated spatial neighborhood moments of current-frame
    // visibility and blocker hit distance. On static soft penumbras nbVisStd is high (~0.4-0.5)
    // and nbVisMean matches histVis (smooth temporal convergence); when a moving player shadow
    // sweeps across a static floor (zero floor MV!), nbVisStd drops to ~0 or nbVisMean diverges
    // sharply from histVis, clamping/flushing stale shadow history within 1-2 frames (zero TAA trail).
    float nbVisSum  = currVis;
    float nbVisSum2 = currVis * currVis;
    float nbCount   = 1.0;
    float nbMinHit  = currHitDist;
    [loop]
    for (int ny = -1; ny <= 1; ++ny) {
        [unroll]
        for (int nx = -1; nx <= 1; ++nx) {
            if (nx == 0 && ny == 0)
                continue;
            int2 nq = clamp(px + int2(nx, ny), int2(0, 0), dims - 1);
            if (DomainIsolationKey(g_domainMask.Load(int3(nq, 0))) != currDomain)
                continue;
            float nqz = g_viewZ.Load(int3(nq, 0));
            if (IsSkyViewZ(nqz) || abs(nqz - viewZ) > max(2.5, 0.05 * viewZ))
                continue;
            float3 nqn; float nqr; uint nqMatId;
            NrdUnpackNormalRoughness10A2(g_normalRoughness.Load(int3(nq, 0)), nqn, nqr, nqMatId);
            if (nqMatId != currMatId || dot(currN, nqn) < 0.80)
                continue;
            float nRaw = g_noisySignal.Load(int3(nq, 0)).r;
            float nVis = (!isfinite(nRaw) || nRaw >= 65000.0) ? 1.0 : 0.0;
            float nHit = (nVis < 0.5) ? max(nRaw, 0.0) : 65504.0;
            nbVisSum  += nVis;
            nbVisSum2 += nVis * nVis;
            nbMinHit   = min(nbMinHit, nHit);
            nbCount   += 1.0;
        }
    }
    float nbVisMean = nbVisSum / nbCount;
    float nbVisVar  = max(0.0, nbVisSum2 / nbCount - nbVisMean * nbVisMean);
    float nbVisStd  = sqrt(nbVisVar);

    float4 mv = g_motionVectors.Load(int3(px, 0));
    bool hardReset = (g_flags & 3u) != 0u
        || (g_frame.modeAndFlags.z & (RT_DIRTY_CAMERA_CUT | RT_DIRTY_SUN)) != 0u
        || (currMeta & RT_GBUF_FLAG_DISOCCLUDED) != 0u
        || mv.w < 0.5;

    float4 currTrans = ((g_flags & 4u) != 0u) ? g_noisyTranslucency.Load(int3(px, 0)) : float4(1.0, 1.0, 1.0, 1.0);

    float  histVis = currVis;
    float  histHit = currHitDist;
    float  histM1  = currVis;
    float  histM2  = currVis * currVis;
    float  histLen = 0.0;
    float4 histTrans = currTrans;
    bool   hasValidHistory = false;

    if (!hardReset) {
        float2 currUv = (float2(px) + 0.5) / float2(dims);
        float2 prevUv = currUv + mv.xy;
        if (all(prevUv > 0.0) && all(prevUv < 1.0)) {
            float2 prevPos = prevUv * float2(dims) - 0.5;
            int2   basePx  = int2(floor(prevPos));
            float2 fracPx  = prevPos - float2(basePx);

            float expectedZ = ComputeExpectedPrevViewZ(px, dims, viewZ, mv, (currMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u);
            float wSum = 0.0;
            float accVis = 0.0, accHit = 0.0, accM1 = 0.0, accM2 = 0.0, accLen = 0.0;
            float4 accTrans = 0.0;

            [unroll]
            for (int oy = 0; oy <= 1; ++oy) {
                [unroll]
                for (int ox = 0; ox <= 1; ++ox) {
                    int2 q = clamp(basePx + int2(ox, oy), int2(0, 0), dims - 1);
                    uint prevDom = DomainIsolationKey(g_prevDomainMask.Load(int3(q, 0)));
                    if (prevDom != currDomain)
                        continue;

                    float pz = g_prevViewZ.Load(int3(q, 0));
                    if (IsSkyViewZ(pz))
                        continue;
                    if (abs(pz - expectedZ) > max(1.5, 0.04 * expectedZ))
                        continue;

                    float3 pn; float pr; uint pMatId;
                    NrdUnpackNormalRoughness10A2(g_prevNormalRoughness.Load(int3(q, 0)), pn, pr, pMatId);
                    if (pMatId != currMatId || dot(currN, pn) < 0.85)
                        continue;

                    float bw = (ox == 1 ? fracPx.x : (1.0 - fracPx.x)) * (oy == 1 ? fracPx.y : (1.0 - fracPx.y));
                    float4 hs = g_historySignal.Load(int3(q, 0));
                    float4 hm = g_historyMoments.Load(int3(q, 0));
                    accVis += hs.x * bw;
                    accHit += hs.z * bw;
                    accM1  += hm.x * bw;
                    accM2  += hm.y * bw;
                    accLen += hm.z * bw;
                    if ((g_flags & 4u) != 0u)
                        accTrans += g_historyTranslucency.Load(int3(q, 0)) * bw;
                    wSum   += bw;
                }
            }

            if (wSum > 0.05) {
                float invW = 1.0 / wSum;
                histVis = accVis * invW;
                histHit = accHit * invW;
                histM1  = accM1 * invW;
                histM2  = accM2 * invW;
                histLen = accLen * invW;
                if ((g_flags & 4u) != 0u)
                    histTrans = accTrans * invW;
                hasValidHistory = true;
            }
        }
    }

    // Reactive dynamic-shadow-sweep detection + SIGMA neighborhood variance clamping:
    //   - Compare spatial neighborhood mean `nbVisMean` vs `histVis` (stays small ~0.05-0.15
    //     on static noisy penumbras, spikes >0.30-1.0 when a moving player shadow sweeps across
    //     a static floor!).
    //   - Also detect blocker hit-distance jumps (e.g. moving player entering an existing shadow).
    float dynamicSweep = 0.0;
    if (hasValidHistory) {
        float visDelta = abs(nbVisMean - histVis);
        // How far the mean of a few one-ray pixels strays from the truth by chance. Inside a still soft edge that is a
        // lot, and taking it for a moving shadow threw the history away every few frames. Fully lit or shadowed: near 0.
        float pVis       = clamp(histVis, 0.02, 0.98);
        float chanceTol  = sqrt(pVis * (1.0 - pVis) / nbCount);
        bool currOccluded = (currHitDist < 65000.0);
        bool  histOccluded = (histHit < 65000.0);
        float hitJump = 0.0;
        if (currOccluded && histOccluded) {
            float hitDiff = abs(currHitDist - histHit);
            float hitTol  = max(12.0, 0.30 * max(currHitDist, histHit));
            hitJump = saturate((hitDiff - hitTol) / max(hitTol, 1.0));
        } else if (currOccluded != histOccluded && abs(currVis - nbVisMean) < 0.25) {
            // Blocker appeared or vanished AND local neighborhood agrees -> dynamic shadow sweep!
            hitJump = saturate(visDelta / 0.35);
        }

        // A new blocker only matters here when it changes how much sun arrives.
        hitJump *= saturate((visDelta - 2.0 * chanceTol) / 0.15);
        float sweepSignal = max(saturate((visDelta - max(0.22, 2.5 * chanceTol)) / 0.30), hitJump);
        dynamicSweep = sweepSignal;

        // Clamp stale history into current spatial neighborhood [mu - k*sigma, mu + k*sigma].
        // When neighborhood is uniformly lit or uniformly shadowed (nbVisStd ~ 0), stale
        // moving-player shadow history collapses immediately on Frame 1!
        float clampK = lerp(1.35, 0.50, dynamicSweep);
        float clampTol = max(clampK * nbVisStd, 2.5 * chanceTol * (1.0 - dynamicSweep));
        float vMin   = saturate(nbVisMean - clampTol);
        float vMax   = saturate(nbVisMean + clampTol);
        histVis = clamp(histVis, vMin, vMax);
        histM1  = clamp(histM1, vMin, vMax);
        histM2  = clamp(histM2, vMin * vMin, vMax * vMax);

        if (dynamicSweep > 0.05) {
            histLen = min(histLen, lerp(float(max(g_maxHistoryFrames, 1u)), 2.0, dynamicSweep));
        }
    }

    float maxHist = ((currMeta & RT_GBUF_FLAG_FOLIAGE) != 0u) ? min(float(g_maxHistoryFrames), 8.0) : float(g_maxHistoryFrames);
    float newLen  = min(histLen + 1.0, max(maxHist, 1.0));
    float alpha   = max(g_historyAlphaMin, 1.0 / newLen);
    alpha = max(alpha, lerp(0.0, 0.65, dynamicSweep));

    float outVis = lerp(histVis, currVis, alpha);

    // Update blocker hit distance cleanly without latching stale moving-player hit distances:
    //   - Uncovered sunlit ground (currVis lit & neighborhood mostly lit) resets outHit -> 65504.
    //   - Newly shadowed ground snaps immediately to currHitDist.
    //   - Blocker distance jump snaps quickly to new blocker.
    float outHit = currHitDist;
    if (currHitDist >= 65000.0) {
        if (nbVisMean > 0.85 || dynamicSweep > 0.35 || !hasValidHistory)
            outHit = 65504.0;
        else
            outHit = min(nbMinHit, histHit);
    } else if (hasValidHistory && histHit < 65000.0) {
        float hitAlpha = max(alpha, lerp(0.25, 0.80, dynamicSweep));
        outHit = lerp(histHit, currHitDist, hitAlpha);
    }

    float m1 = lerp(histM1, currVis, alpha);
    float m2 = lerp(histM2, currVis * currVis, alpha);
    float variance = max(0.0, m2 - m1 * m1);

    // Project physical penumbra radius (world units -> screen pixels) for A-Trous kernel scaling.
    // Capped at 12px so flat concrete sun shadow edges never over-blur into muddy grey bands.
    float penumbraWorld = (outHit < 65000.0) ? (outHit * max(g_tanSunHalfAngle, 0.001)) : 0.0;
    float pxPerWorld    = float(dims.y) / max(2.0 * viewZ * max(g_frame.cameraForwardAndFov.w, 0.1), 1e-3);
    float penumbraPx    = clamp(penumbraWorld * pxPerWorld, 0.0, 12.0);

    g_outColor[px]   = float4(outVis, penumbraPx, outHit, 1.0);
    g_outMoments[px] = float4(m1, m2, newLen, variance);
    if ((g_flags & 32u) != 0u)
        g_outSunVis[px] = outVis;
    if ((g_flags & 4u) != 0u)
        g_outTranslucency[px] = lerp(histTrans, currTrans, alpha);
}

// ----------------------------------------------------------------------------
// Entry 3: Contact-Hardening Sun Penumbra A-Trous Spatial Filter
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void SvgfShadowAtrousCS(uint3 tid : SV_DispatchThreadID) {
    int2 dims = int2(g_frame.renderDims.xy);
    int2 px   = int2(tid.xy);
    if (any(px >= dims))
        return;

    float4 center = g_noisySignal.Load(int3(px, 0));
    float4 mom    = g_historyMoments.Load(int3(px, 0));
    float  viewZ  = g_viewZ.Load(int3(px, 0));
    bool   isLast = (g_flags & 32u) != 0u;
    if (IsSkyViewZ(viewZ) || center.w < 0.5) {
        if (!isLast) {
            g_outColor[px]   = center;
            g_outMoments[px] = mom;
        } else {
            g_outSunVis[px] = center.x;
        }
        if ((g_flags & 4u) != 0u)
            g_outTranslucency[px] = g_noisyTranslucency.Load(int3(px, 0));
        return;
    }

    // Contact hardening: NEVER blur tight boot/weapon/corner contact shadows (hitDist < 8 HU),
    // skip step=1 on razor-crisp low-variance edges (penumbraPx < 0.55 && var < 0.02), and skip
    // wide A-Trous steps whenever projected penumbra radius is smaller than the step!
    float stepF = float(max(g_stepSize, 1u));
    if (center.z < 8.0
        || (g_stepSize == 1u && center.y < 0.55 && mom.w < 0.02)
        || (center.y < stepF * 0.65 && g_stepSize > 1u)) {
        if (!isLast) {
            g_outColor[px]   = center;
            g_outMoments[px] = mom;
        } else {
            g_outSunVis[px] = center.x;
        }
        if ((g_flags & 4u) != 0u)
            g_outTranslucency[px] = g_noisyTranslucency.Load(int3(px, 0));
        return;
    }

    float3 centerN; float centerR; uint centerMatId;
    NrdUnpackNormalRoughness10A2(g_normalRoughness.Load(int3(px, 0)), centerN, centerR, centerMatId);
    uint centerMeta   = g_matMeta.Load(int3(px, 0));
    bool hasCenterNg  = ((centerMeta >> 16u) != 0u) || (centerN.z > 0.5);
    float3 centerNg   = hasCenterNg ? UnpackGBufGeoNormal(centerMeta) : centerN;
    uint centerDomain = DomainIsolationKey(g_domainMask.Load(int3(px, 0)));

    static const float kW[2] = { 1.0, 0.5 };
    float sigmaL = max(g_phiColor * sqrt(max(mom.w, 1e-4)), 0.04);

    // Min-slope screen-space depth gradient so soft penumbras on receding cobbles stay smooth
    // without bleeding across player/wall silhouettes.
    float zL   = g_viewZ.Load(int3(clamp(px + int2(-1, 0), int2(0, 0), dims - 1), 0));
    float zR   = g_viewZ.Load(int3(clamp(px + int2( 1, 0), int2(0, 0), dims - 1), 0));
    float zU   = g_viewZ.Load(int3(clamp(px + int2( 0,-1), int2(0, 0), dims - 1), 0));
    float zD   = g_viewZ.Load(int3(clamp(px + int2( 0, 1), int2(0, 0), dims - 1), 0));
    float dzdx = min(IsSkyViewZ(zL) ? 1e4 : abs(viewZ - zL), IsSkyViewZ(zR) ? 1e4 : abs(zR - viewZ));
    float dzdy = min(IsSkyViewZ(zU) ? 1e4 : abs(viewZ - zU), IsSkyViewZ(zD) ? 1e4 : abs(zD - viewZ));
    if (dzdx > 1e3) dzdx = 0.0;
    if (dzdy > 1e3) dzdy = 0.0;
    float baseZTol = max(g_phiDepth * max(viewZ * 0.010, 0.35), 1e-4);

    float sumVis = center.x;
    float sumVar = mom.w;
    float4 sumTrans = ((g_flags & 4u) != 0u) ? g_noisyTranslucency.Load(int3(px, 0)) : float4(1.0, 1.0, 1.0, 1.0);
    float wSum   = 1.0;

    // Schied-2017 3x3 A-Trous kernel (8 neighbors, {1, 0.5, 0.25}): 3x fewer fetches, zero
    // VGPR spill, batched guide loads & fused single-SFU exp2.
    float invSigmaL = 1.0 / sigmaL;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0)
                continue;
            int2 offset = int2(dx, dy) * int(g_stepSize);
            int2 q = clamp(px + offset, int2(0, 0), dims - 1);

            uint  qMask = g_domainMask.Load(int3(q, 0));
            float qz    = g_viewZ.Load(int3(q, 0));
            if (DomainIsolationKey(qMask) != centerDomain || IsSkyViewZ(qz))
                continue;

            float planeTol = max(baseZTol, g_phiDepth * (abs(float(offset.x)) * dzdx + abs(float(offset.y)) * dzdy) * 1.25);
            float zTerm = abs(qz - viewZ) / max(planeTol, 1e-4);
            if (zTerm > 6.9)
                continue;

            float4 qNrPacked = g_normalRoughness.Load(int3(q, 0));
            float4 qSig      = g_noisySignal.Load(int3(q, 0));
            uint   qMeta     = hasCenterNg ? g_matMeta.Load(int3(q, 0)) : 0u;
            float  qVar      = isLast ? 0.0 : g_historyMoments.Load(int3(q, 0)).w;

            float3 qn; float qr; uint qMatId;
            NrdUnpackNormalRoughness10A2(qNrPacked, qn, qr, qMatId);
            if (qMatId != centerMatId || qSig.w < 0.5 || (qSig.z < 8.0 && g_stepSize > 1u))
                continue;

            float wN;
            if (hasCenterNg && (((qMeta >> 16u) != 0u) || (qn.z > 0.5))) {
                float dNg = saturate(dot(centerNg, UnpackGBufGeoNormal(qMeta)));
                float d2 = dNg * dNg; float d4 = d2 * d2; float d8 = d4 * d4;
                float d16 = d8 * d8; float d32 = d16 * d16;
                float dNs = saturate(dot(centerN, qn));
                float dNs2 = dNs * dNs;
                wN = (d32 * d32) * (dNs2 * dNs2); // exact Ng^64 * Ns^4, ZERO SFUs!
            } else {
                wN = pow(saturate(dot(centerN, qn)), g_phiNormal);
            }

            float wZL = exp2(-(zTerm + abs(qSig.x - center.x) * invSigmaL) * 1.44269504);
            float k   = kW[abs(dx)] * kW[abs(dy)];
            float w   = k * wZL * wN;

            sumVis += qSig.x * w;
            if (!isLast)
                sumVar += qVar * w * w;
            if ((g_flags & 4u) != 0u)
                sumTrans += g_noisyTranslucency.Load(int3(q, 0)) * w;
            wSum   += w;
        }
    }

    float invW   = 1.0 / max(wSum, 1e-6);
    float outVis = sumVis * invW;
    if (!isLast) {
        g_outColor[px]   = float4(outVis, center.y, center.z, 1.0);
        g_outMoments[px] = float4(mom.xyz, sumVar * invW * invW);
    } else {
        g_outSunVis[px] = outVis;
    }
    if ((g_flags & 4u) != 0u)
        g_outTranslucency[px] = sumTrans * invW;
}

// ----------------------------------------------------------------------------
// Entry 4: Diffuse RTGI Temporal Accumulation (Demodulated Irradiance + HitDist)
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void SvgfDiffuseTemporalCS(uint3 tid : SV_DispatchThreadID) {
    int2 dims = int2(g_frame.renderDims.xy);
    int2 px   = int2(tid.xy);
    if (any(px >= dims))
        return;

    float viewZ = g_viewZ.Load(int3(px, 0));
    if (IsSkyViewZ(viewZ)) {
        g_outColor[px]   = float4(0.0, 0.0, 0.0, 0.0);
        g_outMoments[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float4 rawSample = g_noisySignal.Load(int3(px, 0));
    float3 currRad   = SanitizeRadiance(rawSample.rgb, g_fireflyMaxLuma);
    float  currHit   = isfinite(rawSample.a) ? max(rawSample.a, 0.0) : 0.0;

    float3 currN; float currR; uint currMatId;
    NrdUnpackNormalRoughness10A2(g_normalRoughness.Load(int3(px, 0)), currN, currR, currMatId);
    uint currMeta   = g_matMeta.Load(int3(px, 0));
    bool hasCurrNg  = ((currMeta >> 16u) != 0u) || (currN.z > 0.5);
    float3 currNg   = hasCurrNg ? UnpackGBufGeoNormal(currMeta) : currN;
    uint currDomain = DomainIsolationKey(g_domainMask.Load(int3(px, 0)));

    // Depth/normal-aware neighborhood firefly suppressor BEFORE temporal accumulation & A-Trous:
    // Stride-3 ring (7x7) steps outside BOTH 2x2 and 3x3 half-res ReSTIR GI outlier clusters
    // (defense-in-depth against dark-interior polka dots while staying inside >=8px lamp pools);
    // falls back to stride-1 on thin geometry.
    // Raw paths are different: most pixels are dark and a few carry all the light, so a bright pixel among dark
    // neighbors is the signal. Cutting it darkens the room, so those frames are only averaged.
    bool rawPaths = (g_flags & 256u) != 0u;
    float nbCeiling = -1.0;
    if (!rawPaths) {
        nbCeiling = ComputeNeighborhoodFireflyCeiling(
            px, dims, 3, viewZ, currN, currMatId, currDomain, currR, false,
            2.0, 1.35, 0.06, g_fireflyMaxLuma);
    }
    if (!rawPaths && nbCeiling < 0.0) {
        nbCeiling = ComputeNeighborhoodFireflyCeiling(
            px, dims, 1, viewZ, currN, currMatId, currDomain, currR, false,
            2.25, 1.45, 0.08, g_fireflyMaxLuma);
    }
    if (nbCeiling > 0.0) {
        currRad = ClampLumaHuePreserving(currRad, nbCeiling);
    }
    float currLuma = Luminance(currRad);

    // Single 3x3 depth/geo-normal/domain-gated pass supplies BOTH:
    //   1) Reactive YCoCg neighborhood clamp (kills orbit smear & swimming GI puffballs)
    //   2) Capped stride-1 spatial variance for early disocclusion (newLen < 4)
    float  tapCap  = (nbCeiling > 0.0) ? max(nbCeiling * 1.5, 0.25) : g_fireflyMaxLuma;
    float3 yccCurr = RgbToYCoCg(currRad);
    float3 yccMean = yccCurr;
    float3 yccM2   = yccCurr * yccCurr;
    float  sM1     = currLuma;
    float  sM2     = currLuma * currLuma;
    float  sW      = 1.0;
    float  maxSlopeZ = 0.0;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            int2 q = clamp(px + int2(dx, dy), int2(0, 0), dims - 1);
            uint   qMask = g_domainMask.Load(int3(q, 0));
            float  qz    = g_viewZ.Load(int3(q, 0));
            if (DomainIsolationKey(qMask) != currDomain || IsSkyViewZ(qz)) continue;
            float dz = abs(qz - viewZ);
            if (dz > max(2.5, 0.06 * viewZ)) continue;
            if (abs(dx) + abs(dy) == 1)
                maxSlopeZ = max(maxSlopeZ, dz);
            uint   qMeta = hasCurrNg ? g_matMeta.Load(int3(q, 0)) : 0u;
            float3 qRaw  = g_noisySignal.Load(int3(q, 0)).rgb;
            if (hasCurrNg) {
                bool hasQNg = ((qMeta >> 16u) != 0u);
                if (!hasQNg) {
                    float3 qnTmp; float qrTmp; uint qMatTmp;
                    NrdUnpackNormalRoughness10A2(g_normalRoughness.Load(int3(q, 0)), qnTmp, qrTmp, qMatTmp);
                    hasQNg = (qnTmp.z > 0.5);
                }
                if (hasQNg && dot(currNg, UnpackGBufGeoNormal(qMeta)) < 0.75) continue;
            }
            float3 qRgb = ClampLumaHuePreserving(SanitizeRadiance(qRaw, g_fireflyMaxLuma), tapCap);
            float3 qc   = RgbToYCoCg(qRgb);
            float  ql   = Luminance(qRgb);
            yccMean += qc;
            yccM2   += qc * qc;
            sM1     += ql;
            sM2     += ql * ql;
            sW      += 1.0;
        }
    }
    yccMean /= sW;
    yccM2   /= sW;
    float3 yccStd = sqrt(max(yccM2 - yccMean * yccMean, 0.0));
    sM1 /= sW;
    sM2 /= sW;
    float spatialVar = max(0.0, sM2 - sM1 * sM1);

    float4 mv = g_motionVectors.Load(int3(px, 0));
    float  mvPxLen = length(mv.xy * float2(dims));
    bool lightingDirty = (g_frame.modeAndFlags.z & (RT_DIRTY_SUN | RT_DIRTY_SKY_TRANSFORM | RT_DIRTY_GI_ALBEDO | RT_DIRTY_LIGHTS)) != 0u;
    bool hardReset = (g_flags & 3u) != 0u
        || (g_frame.modeAndFlags.z & RT_DIRTY_CAMERA_CUT) != 0u
        || (currMeta & RT_GBUF_FLAG_DISOCCLUDED) != 0u
        || mv.w < 0.5;

    float3 histRad = currRad;
    float  histHit = currHit;
    float  histM1  = currLuma;
    float  histM2  = currLuma * currLuma;
    float  histLen = 0.0;
    bool   hasValidHist = false;

    if (!hardReset) {
        float2 currUv = (float2(px) + 0.5) / float2(dims);
        float2 prevUv = currUv + mv.xy;
        if (all(prevUv > 0.0) && all(prevUv < 1.0)) {
            float2 prevPos = prevUv * float2(dims) - 0.5;
            int2   basePx  = int2(floor(prevPos));
            float2 fracPx  = prevPos - float2(basePx);
            // Snap tiny stationary / micro-jitter motion (< 0.15 px) to nearest texel to avoid bilinear softening.
            if (mvPxLen < 0.15) {
                basePx = clamp(int2(round(prevPos)), int2(0, 0), dims - 1);
                fracPx = float2(0.0, 0.0);
            }
            float  expectedZ = ComputeExpectedPrevViewZ(px, dims, viewZ, mv, (currMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u);
            float  depthTol  = max(max(2.0, 0.05 * expectedZ), maxSlopeZ * 2.0);

            float3 accRad = 0.0;
            float  accHit = 0.0, accM1 = 0.0, accM2 = 0.0, accLen = 0.0, wSum = 0.0;

            [loop]
            for (int oy = 0; oy <= 1; ++oy) {
                [loop]
                for (int ox = 0; ox <= 1; ++ox) {
                    float bw = (ox == 1 ? fracPx.x : (1.0 - fracPx.x)) * (oy == 1 ? fracPx.y : (1.0 - fracPx.y));
                    if (bw < 1e-4)
                        continue;
                    int2 q = clamp(basePx + int2(ox, oy), int2(0, 0), dims - 1);
                    uint  pMask = g_prevDomainMask.Load(int3(q, 0));
                    float pz    = g_prevViewZ.Load(int3(q, 0));
                    if (DomainIsolationKey(pMask) != currDomain || IsSkyViewZ(pz) || abs(pz - expectedZ) > depthTol)
                        continue;

                    float4 pNrPacked = g_prevNormalRoughness.Load(int3(q, 0));
                    uint   pMeta     = hasCurrNg ? g_prevMatMeta.Load(int3(q, 0)) : 0u;
                    float3 pn; float pr; uint pMatId;
                    NrdUnpackNormalRoughness10A2(pNrPacked, pn, pr, pMatId);
                    if (pMatId != currMatId)
                        continue;

                    // Validate diffuse history primarily on geometric normal Ng (stops brick/locker
                    // normal-map fragmentation during camera orbit while rejecting corners cleanly).
                    bool hasPrevNg = ((pMeta >> 16u) != 0u) || (pn.z > 0.5);
                    if (hasCurrNg && hasPrevNg) {
                        float3 prevNg = UnpackGBufGeoNormal(pMeta);
                        if (dot(currNg, prevNg) < 0.85 || dot(currN, pn) < 0.50)
                            continue;
                    } else if (dot(currN, pn) < 0.72) {
                        continue;
                    }

                    float4 hs = g_historySignal.Load(int3(q, 0));
                    float4 hm = g_historyMoments.Load(int3(q, 0));
                    accRad += SanitizeRadiance(hs.rgb, 0.0) * bw;
                    accHit += hs.a * bw;
                    accM1  += hm.x * bw;
                    accM2  += hm.y * bw;
                    accLen += hm.z * bw;
                    wSum   += bw;
                }
            }

            if (wSum > 0.05) {
                float invW = 1.0 / wSum;
                histRad = accRad * invW;
                histHit = accHit * invW;
                histM1  = accM1 * invW;
                histM2  = accM2 * invW;
                histLen = accLen * invW;
                hasValidHist = true;

                // Reactive YCoCg neighborhood variance clamp: kills orbit smear & swimming GI
                // lag within 1-2 frames while keeping static surfaces temporally stable.
                // Nine raw paths say too little about the local light to correct the history with.
                if (sW >= 3.5 && !rawPaths) {
                    float histLuma     = Luminance(histRad);
                    float relLumaDelta = abs(histLuma - yccMean.x) / max(max(histLuma, yccMean.x), 0.02);
                    float clampK       = lightingDirty ? 1.2 : lerp(2.6, 1.5, saturate(relLumaDelta));
                    if (mvPxLen > 0.5)
                        clampK = min(clampK, 2.2);
                    float3 yccHist = clamp(RgbToYCoCg(histRad), yccMean - clampK * yccStd, yccMean + clampK * yccStd);
                    histRad = YCoCgToRgb(yccHist);
                }
            }
        }
    }

    // Temporal outlier guard on converged static/slow pixels: rejects residual single-frame
    // spikes that disagree with BOTH spatial neighbors AND temporal history (zero lag on real
    // flashes because neighbors brighten together and raise nbCeiling).
    if (hasValidHist && histLen >= 4.0 && !lightingDirty && !rawPaths) {
        float histLuma = Luminance(histRad);
        float tempCap  = max(histLuma * 3.0 + 0.30, (nbCeiling > 0.0) ? nbCeiling : 0.0);
        currRad  = ClampLumaHuePreserving(currRad, tempCap);
        currLuma = Luminance(currRad);
    }

    float maxHist = float(max(g_maxHistoryFrames, 1u));
    if ((currMeta & RT_GBUF_FLAG_FOLIAGE) != 0u) maxHist = min(maxHist, 8.0);
    if (lightingDirty) maxHist = min(maxHist, rawPaths ? 12.0 : 4.0);
    // A highlight slides over the surface as the camera moves, the more so the shinier it is. Keep less of it then.
    if ((g_flags & 512u) != 0u && mvPxLen > 0.25)
        maxHist = min(maxHist, lerp(6.0, 20.0, saturate((currR - 0.1) / 0.5)));

    float newLen = min(histLen + 1.0, maxHist);
    float alpha  = max(g_historyAlphaMin, 1.0 / newLen);
    float mAlpha = max(rawPaths ? 0.05 : 0.2, alpha);

    float3 outRad = lerp(histRad, currRad, alpha);
    float  outHit = lerp(histHit, currHit, alpha);
    float  m1     = lerp(histM1, currLuma, mAlpha);
    float  m2     = lerp(histM2, currLuma * currLuma, mAlpha);
    float  var    = max(0.0, m2 - m1 * m1);

    // Capped stride-1 geo-normal-gated spatial variance during disocclusion (historyLen < 4):
    // Fresh Frame-0 disocclusion (newLen < 2) gets slightly higher headroom to eliminate 1-frame
    // blocky grain on newly-revealed dark overhangs while settled frames stay razor-crisp.
    if (newLen < 4.0) {
        bool  freshDisoccl = (newLen < 2.0);
        float lRef   = freshDisoccl ? max(max(currLuma, sM1), 0.025) : max(currLuma, 0.015);
        float varCap = freshDisoccl ? (lRef * lRef * 2.5 + 0.0004) : (lRef * lRef * 1.5 + 0.0001);
        var = max(var, rawPaths ? spatialVar : min(spatialVar, varCap));
    }

    g_outColor[px]   = float4(outRad, outHit);
    g_outMoments[px] = float4(m1, m2, newLen, var);
}

// Helper for Specular bilinear temporal sampling (supports both reflector-plane virtual MV
// and automatic surfaceUv fallback when virtual parallax misses narrow windows/grates).
bool SampleSpecHistory(
    float2 sampleUv, int2 dims, float mvPxLen,
    float viewZ, float expectedZ, float3 worldP, float3 currNg, bool hasCurrNg,
    float3 currN, float currR, uint currMatId, uint currDomain,
    bool useReflectorPlane, float3 prevFwd, bool hasPrevFwd,
    out float3 outRad, out float outHit, out float outM1, out float outM2, out float outLen)
{
    outRad = float3(0.0, 0.0, 0.0);
    outHit = 0.0; outM1 = 0.0; outM2 = 0.0; outLen = 0.0;
    if (!all(sampleUv > 0.0) || !all(sampleUv < 1.0))
        return false;

    float2 prevPos = sampleUv * float2(dims) - 0.5;
    int2   basePx  = int2(floor(prevPos));
    float2 fracPx  = prevPos - float2(basePx);
    if (!useReflectorPlane && mvPxLen < 0.15) {
        basePx = clamp(int2(round(prevPos)), int2(0, 0), dims - 1);
        fracPx = float2(0.0, 0.0);
    }

    float rT       = saturate(currR / 0.50);
    float nDotMin  = lerp(0.90, 0.72, rT);
    float rDiffMax = lerp(0.08, 0.22, rT);

    float3 accRad = 0.0;
    float  accHit = 0.0, accM1 = 0.0, accM2 = 0.0, accLen = 0.0, wSum = 0.0;

    [loop]
    for (int oy = 0; oy <= 1; ++oy) {
        [loop]
        for (int ox = 0; ox <= 1; ++ox) {
            float bw = (ox == 1 ? fracPx.x : (1.0 - fracPx.x)) * (oy == 1 ? fracPx.y : (1.0 - fracPx.y));
            if (bw < 1e-4)
                continue;
            int2 q = clamp(basePx + int2(ox, oy), int2(0, 0), dims - 1);
            uint  pMask = g_prevDomainMask.Load(int3(q, 0));
            float pz    = g_prevViewZ.Load(int3(q, 0));
            if (DomainIsolationKey(pMask) != currDomain || IsSkyViewZ(pz))
                continue;

            bool depthOk = (abs(pz - expectedZ) <= max(2.5, 0.06 * expectedZ));
            if (!depthOk && useReflectorPlane && hasCurrNg && hasPrevFwd) {
                float3 prevWorldP;
                if (TryReconstructPrevWorldPos(q, dims, pz, prevFwd, prevWorldP)) {
                    float planeErr = abs(dot(prevWorldP - worldP, currNg));
                    depthOk = (planeErr <= max(2.5, 0.04 * viewZ));
                }
            }
            if (!depthOk)
                continue;

            float3 pn; float pr; uint pMatId;
            NrdUnpackNormalRoughness10A2(g_prevNormalRoughness.Load(int3(q, 0)), pn, pr, pMatId);
            if (pMatId != currMatId || abs(currR - pr) > rDiffMax)
                continue;
            if (dot(currN, pn) < nDotMin)
                continue;

            float4 hs = g_historySignal.Load(int3(q, 0));
            float4 hm = g_historyMoments.Load(int3(q, 0));
            accRad += SanitizeRadiance(hs.rgb, 0.0) * bw;
            accHit += hs.a * bw;
            accM1  += hm.x * bw;
            accM2  += hm.y * bw;
            accLen += hm.z * bw;
            wSum   += bw;
        }
    }

    if (wSum <= 0.05)
        return false;

    float invW = 1.0 / wSum;
    outRad = accRad * invW;
    outHit = accHit * invW;
    outM1  = accM1 * invW;
    outM2  = accM2 * invW;
    outLen = accLen * invW;
    return true;
}

// ----------------------------------------------------------------------------
// Entry 5: Lobe-Matched Specular RT Reflections Temporal Accumulation
//   - Consumes denoiseSpecNormalRoughness (R10G10B10A2_UNORM) + rtSpecValidationMask
//   - Reconstructs RT_SPEC_MASK_UNTRACED checkerboard pixels (PERF half-res)
//   - Enforces strict isViewmodel | isCoatLobe | isGlass isolation
//   - Coherence-gated virtual MV with automatic surfaceUv fallback (zero glass/grate resets!)
//   - Tight YCoCg variance clamp on RT_SPEC_MASK_DYNAMIC_HIT (zero glass trails!)
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void SvgfSpecularTemporalCS(uint3 tid : SV_DispatchThreadID) {
    int2 dims = int2(g_frame.renderDims.xy);
    int2 px   = int2(tid.xy);
    if (any(px >= dims))
        return;

    float viewZ = g_viewZ.Load(int3(px, 0));
    if (IsSkyViewZ(viewZ)) {
        g_outColor[px]   = float4(0.0, 0.0, 0.0, 0.0);
        g_outMoments[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float3 currN; float currR; uint currMatId;
    NrdUnpackNormalRoughness10A2(g_normalRoughness.Load(int3(px, 0)), currN, currR, currMatId);
    uint currMask   = g_domainMask.Load(int3(px, 0));
    uint currDomain = DomainIsolationKey(currMask);
    bool isDynHit   = (currMask & RT_SPEC_MASK_DYNAMIC_HIT) != 0u;
    bool isVm       = (currMask & RT_SPEC_MASK_VIEWMODEL) != 0u;
    uint currMeta   = g_matMeta.Load(int3(px, 0));
    bool hasCurrNg  = ((currMeta >> 16u) != 0u) || (currN.z > 0.5);
    float3 currNg   = hasCurrNg ? UnpackGBufGeoNormal(currMeta) : currN;

    float4 rawSample = g_noisySignal.Load(int3(px, 0));
    float3 currRad   = SanitizeRadiance(rawSample.rgb, g_fireflyMaxLuma);
    float  currHit   = isfinite(rawSample.a) ? max(rawSample.a, 0.0) : 0.0;

    // Checkerboard hole fill (PERF half-res): reconstruct RT_SPEC_MASK_UNTRACED pixels from
    // 4-connected valid same-domain/depth/normal neighbors BEFORE firefly clamp & accumulation.
    if ((currMask & RT_SPEC_MASK_UNTRACED) != 0u) {
        static const int2 kOff4[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
        float3 sumC = 0.0;
        float  sumH = 0.0, sumW = 0.0;
        [unroll]
        for (int k = 0; k < 4; ++k) {
            int2 q = clamp(px + kOff4[k], int2(0, 0), dims - 1);
            uint qMask = g_domainMask.Load(int3(q, 0));
            if ((qMask & RT_SPEC_MASK_UNTRACED) != 0u || DomainIsolationKey(qMask) != currDomain)
                continue;
            float qz = g_viewZ.Load(int3(q, 0));
            if (IsSkyViewZ(qz) || abs(qz - viewZ) > max(2.5, 0.06 * viewZ))
                continue;
            float3 qn; float qr; uint qMatId;
            NrdUnpackNormalRoughness10A2(g_normalRoughness.Load(int3(q, 0)), qn, qr, qMatId);
            if (qMatId != currMatId || abs(qr - currR) > 0.18)
                continue;
            float nw = pow(saturate(dot(currN, qn)), 8.0);
            if (nw < 0.05)
                continue;
            float4 qs = g_noisySignal.Load(int3(q, 0));
            sumC += SanitizeRadiance(qs.rgb, g_fireflyMaxLuma) * nw;
            sumH += (isfinite(qs.a) ? max(qs.a, 0.0) : 0.0) * nw;
            sumW += nw;
        }
        if (sumW > 1e-4) {
            currRad = sumC / sumW;
            currHit = sumH / sumW;
        }
    }

    // Unified SINGLE 3x3 pass for Specular (merges firefly ceiling + trimmed YCoCg moments +
    // hitDist coherence -> 50% fewer texture loads & eliminates 55 KB register spilling!).
    float  ffSumL  = 0.0, ffSumL2 = 0.0, ffCount = 0.0;
    float  ffMax1  = 0.0, ffMax2  = 0.0, ffMax3  = 0.0;
    float3 yccNbSum = 0.0, yccNbSum2 = 0.0, yccMax1 = 0.0;
    float  yccMaxL  = -1.0, yccNbCount = 0.0;
    float  hitMin   = currHit, hitMax = currHit;

    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            int2 q = clamp(px + int2(dx, dy), int2(0, 0), dims - 1);
            uint  qMask = g_domainMask.Load(int3(q, 0));
            float qz    = g_viewZ.Load(int3(q, 0));
            if ((qMask & RT_SPEC_MASK_UNTRACED) != 0u || DomainIsolationKey(qMask) != currDomain
                || IsSkyViewZ(qz) || abs(qz - viewZ) > max(3.0, 0.08 * viewZ))
                continue;

            float4 qSample   = g_noisySignal.Load(int3(q, 0));
            float4 qNrPacked = g_normalRoughness.Load(int3(q, 0));
            float3 qRaw      = SanitizeRadiance(qSample.rgb, g_fireflyMaxLuma);
            float  ql        = Luminance(qRaw);

            // Depth-strict YCoCg & hitDist coherence neighborhood
            if (abs(qz - viewZ) <= max(2.5, 0.06 * viewZ)) {
                float3 qc = RgbToYCoCg(qRaw);
                yccNbSum  += qc;
                yccNbSum2 += qc * qc;
                yccNbCount += 1.0;
                if (ql > yccMaxL) {
                    yccMaxL = ql;
                    yccMax1 = qc;
                }
                if (isfinite(qSample.a) && qSample.a > 0.0) {
                    hitMin = min(hitMin, qSample.a);
                    hitMax = max(hitMax, qSample.a);
                }
            }

            // Normal + roughness-gated trimmed-top-2 firefly ceiling
            float3 qn; float qr; uint qMatId;
            NrdUnpackNormalRoughness10A2(qNrPacked, qn, qr, qMatId);
            if (qMatId != currMatId || dot(currN, qn) < 0.72 || abs(qr - currR) > 0.18)
                continue;

            ffSumL  += ql;
            ffSumL2 += ql * ql;
            if (ql >= ffMax1)      { ffMax3 = ffMax2; ffMax2 = ffMax1; ffMax1 = ql; }
            else if (ql >= ffMax2) { ffMax3 = ffMax2; ffMax2 = ql; }
            else if (ql > ffMax3)  { ffMax3 = ql; }
            ffCount += 1.0;
        }
    }

    float specNbCeiling = -1.0;
    if (ffCount >= 2.5) {
        bool  trim2    = (ffCount >= 5.0);
        float tSum     = trim2 ? max(0.0, ffSumL  - ffMax1 - ffMax2)                 : max(0.0, ffSumL  - ffMax1);
        float tSum2    = trim2 ? max(0.0, ffSumL2 - ffMax1 * ffMax1 - ffMax2 * ffMax2) : max(0.0, ffSumL2 - ffMax1 * ffMax1);
        float tCount   = trim2 ? (ffCount - 2.0) : (ffCount - 1.0);
        float refMax   = trim2 ? ffMax3 : ffMax2;
        float meanL    = tSum / max(tCount, 1.0);
        float stdL     = sqrt(max(0.0, tSum2 / max(tCount, 1.0) - meanL * meanL));
        float sigScale = (currR >= 0.05) ? 2.5 : 3.5;
        float refScale = (currR >= 0.05) ? 1.5 : 2.2;
        float minFlr   = (currR >= 0.05) ? 0.10 : 0.25;
        float ceilL    = max(refMax * refScale, meanL + sigScale * stdL) + minFlr;
        specNbCeiling  = (g_fireflyMaxLuma > 0.0) ? min(ceilL, g_fireflyMaxLuma) : ceilL;
        currRad        = ClampLumaHuePreserving(currRad, specNbCeiling);
    }
    float currLuma = Luminance(currRad);

    // Trim the single brightest outlier tap out of the 3x3 YCoCg moments when >= 4 neighbors exist
    // so an isolated 1-spp spike cannot blow open the anti-ghosting box (0 extra texture loads!).
    float3 yccCurr = RgbToYCoCg(currRad);
    float3 yccMean = yccCurr + yccNbSum;
    float3 yccM2   = yccCurr * yccCurr + yccNbSum2;
    float  nbCount = 1.0 + yccNbCount;
    if (yccNbCount >= 4.0 && yccMaxL > 0.0) {
        yccMean -= yccMax1;
        yccM2   -= yccMax1 * yccMax1;
        nbCount -= 1.0;
    }
    yccMean /= max(nbCount, 1.0);
    yccM2   /= max(nbCount, 1.0);
    float3 yccStd = sqrt(max(yccM2 - yccMean * yccMean, 0.0));
    bool   hitCoherent = (hitMax <= max(hitMin * 2.5 + 0.15, 0.25));

    float4 mv = g_motionVectors.Load(int3(px, 0));
    float  mvPxLen = length(mv.xy * float2(dims));
    bool reflReset = (g_flags & 3u) != 0u
        || (g_frame.modeAndFlags.z & (RT_DIRTY_CAMERA_CUT | RT_DIRTY_REFLECTION_RESET)) != 0u
        || (currMeta & RT_GBUF_FLAG_DISOCCLUDED) != 0u
        || mv.w < 0.5;

    float3 histRad = currRad;
    float  histHit = currHit;
    float  histM1  = currLuma;
    float  histM2  = currLuma * currLuma;
    float  histLen = 0.0;

    if (!reflReset) {
        float2 currUv    = (float2(px) + 0.5) / float2(dims);
        float2 surfaceUv = currUv + mv.xy;
        float  expectedZ = ComputeExpectedPrevViewZ(px, dims, viewZ, mv, isVm);
        float3 worldP    = ReconstructWorldPosFromViewZ(px, dims, viewZ);
        float3 prevFwd;
        bool   hasPrevFwd = TryGetPrevCameraForward(prevFwd);

        // Coherence-gated virtual reflection point: P_virt = P - V * worldHitDist (#33 §4).
        // Only blend virtual MV when 3x3 hitDist is coherent (prevents grate/broken-glass jumps!).
        float2 reprojectUv = surfaceUv;
        bool   usedVirtUv  = false;
        if (!isVm && !isDynHit && hitCoherent && currR < 0.35 && g_virtualMotionBias > 0.0) {
            float virtW = saturate(exp(-currR * 10.0) * g_virtualMotionBias);
            if ((g_flags & 16u) != 0u) {
                float2 precompVirtMv = g_noisyTranslucency.Load(int3(px, 0)).xy;
                float2 virtUv = currUv + precompVirtMv;
                if (all(isfinite(virtUv)) && all(virtUv > 0.0) && all(virtUv < 1.0)) {
                    reprojectUv = lerp(surfaceUv, virtUv, virtW);
                    usedVirtUv  = any(abs(reprojectUv - surfaceUv) > 1e-5);
                }
            } else {
                float worldHitDist = currHit;
                if (worldHitDist > 0.25) {
                    float3 V      = normalize(g_frame.cameraPosAndTime.xyz - worldP);
                    float3 pVirt  = worldP - V * min(worldHitDist, 4096.0);
                    float4 prevClipV = mul(g_frame.prevViewProj, float4(pVirt, 1.0));
                    if (prevClipV.w > 1e-4) {
                        float2 virtUv = (prevClipV.xy / prevClipV.w) * float2(0.5, -0.5) + 0.5;
                        if (all(virtUv > 0.0) && all(virtUv < 1.0)) {
                            reprojectUv = lerp(surfaceUv, virtUv, virtW);
                            usedVirtUv  = any(abs(reprojectUv - surfaceUv) > 1e-5);
                        }
                    }
                }
            }
        }

        bool fellBackToSurface = false;
        bool validHist = SampleSpecHistory(
            reprojectUv, dims, mvPxLen,
            viewZ, expectedZ, worldP, currNg, hasCurrNg,
            currN, currR, currMatId, currDomain,
            usedVirtUv, prevFwd, hasPrevFwd,
            histRad, histHit, histM1, histM2, histLen);

        // If virtual parallax landed off a narrow window/grate/pane, fall back cleanly to surfaceUv
        // with a tighter YCoCg clamp instead of collapsing histLen to 1 every orbit frame!
        if (!validHist && usedVirtUv) {
            validHist = SampleSpecHistory(
                surfaceUv, dims, mvPxLen,
                viewZ, expectedZ, worldP, currNg, hasCurrNg,
                currN, currR, currMatId, currDomain,
                false, prevFwd, hasPrevFwd,
                histRad, histHit, histM1, histM2, histLen);
            fellBackToSurface = validHist;
        }

        if (validHist) {
            // Anti-ghosting YCoCg variance clamp (tighter on dynamic hits, surface fallback & smooth mirrors).
            float clampK = isDynHit ? 1.25 : (fellBackToSurface ? 1.35 : lerp(1.5, 2.5, currR));
            float3 yccHist = clamp(RgbToYCoCg(histRad), yccMean - clampK * yccStd, yccMean + clampK * yccStd);
            histRad = YCoCgToRgb(yccHist);
        }
    }

    // Dynamic enemy reflected in dark glass caps history tightly so movement stays razor crisp.
    float maxHist = float(max(g_maxHistoryFrames, 1u));
    if (isDynHit) maxHist = min(maxHist, 6.0);
    if ((g_frame.modeAndFlags.z & (RT_DIRTY_SUN | RT_DIRTY_SKY_TRANSFORM | RT_DIRTY_LIGHTS)) != 0u)
        maxHist = min(maxHist, 4.0);

    float newLen = min(histLen + 1.0, maxHist);
    float alpha  = max(g_historyAlphaMin, 1.0 / newLen);
    float mAlpha = max(0.25, alpha);

    float3 outRad = lerp(histRad, currRad, alpha);
    float  outHit = lerp(histHit, currHit, alpha);
    float  m1     = lerp(histM1, currLuma, mAlpha);
    float  m2     = lerp(histM2, currLuma * currLuma, mAlpha);
    float  var    = max(0.0, m2 - m1 * m1);

    // 3x3 spatial variance boost during disocclusion / early frames (historyLen < 4):
    //   - Smoothly engages from r >= 0.03 (so newly-disoccluded frosted panes & damp puddles
    //     never flash raw 1-spp salt-and-pepper grain on Frame 0..2)
    //   - Capped relative to local luminance to preserve crisp glossy reflection stripes.
    bool highStaticSpike = (newLen < 2.5 && yccStd.x > 0.60 * max(yccMean.x, 0.04) && currR >= 0.02);
    if (newLen < 4.0 && (currR >= 0.03 || highStaticSpike)) {
        float spatialSpecVar = max(0.0, yccM2.x - yccMean.x * yccMean.x);
        float roughVarScale  = highStaticSpike ? max(saturate((currR - 0.02) / 0.16), 0.85)
                                               : saturate((currR - 0.02) / 0.16);
        float lRef   = max(max(currLuma, yccMean.x), 0.015);
        float varCap = lRef * lRef * 2.0 + 0.0001;
        var = max(var, min(spatialSpecVar * roughVarScale, varCap));
    }

    g_outColor[px]   = float4(outRad, outHit);
    g_outMoments[px] = float4(m1, m2, newLen, var);
}

// ----------------------------------------------------------------------------
// Entry 6: Variance-Guided Edge-Stopping A-Trous Spatial Filter (Diffuse & Specular)
//   Crisp SVGF v2:
//     - Relative-luminance edge-stopping (fixes dark-shadow 29x29 blur & dark lockout)
//     - Converged step>=4 skip (cuts steady-state blur from 29x29 -> 9x9!)
//     - Strict domain isolation across Viewmodel / CoatLobe / Glass boundaries
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void SvgfAtrousCS(uint3 tid : SV_DispatchThreadID) {
    int2 dims = int2(g_frame.renderDims.xy);
    int2 px   = int2(tid.xy);
    if (any(px >= dims))
        return;

    float4 center = g_noisySignal.Load(int3(px, 0));
    float4 mom    = g_historyMoments.Load(int3(px, 0));
    float  viewZ  = g_viewZ.Load(int3(px, 0));
    bool   isLast = (g_flags & 128u) != 0u;
    if (IsSkyViewZ(viewZ)) {
        g_outColor[px] = center;
        if (!isLast) g_outMoments[px] = mom;
        return;
    }

    // Fast early-out for converged pixels on step>=4 BEFORE loading guides or neighbors:
    // On step>1, mom.w is already spatially filtered by the preceding A-Trous pass, so we can
    // short-circuit converged pixels in just 3 texture loads (cuts steady-state footprint to 7x7!).
    float centerLuma = Luminance(center.rgb);
    float lRef       = max(max(centerLuma, mom.x), 0.015);
    // Bounce light never takes this exit: its noise is blotches that hold still, which look converged over time.
    if (g_channelMode != 0u && g_stepSize >= 4u && mom.z >= 10.0) {
        float relStdFast = sqrt(max(mom.w, 0.0)) / max(lRef, 0.02);
        if (relStdFast < lerp(0.16, 0.28, g_detailPreserve)) {
            g_outColor[px] = center;
            if (!isLast) g_outMoments[px] = mom;
            return;
        }
    }

    float3 centerN; float centerR; uint centerMatId;
    NrdUnpackNormalRoughness10A2(g_normalRoughness.Load(int3(px, 0)), centerN, centerR, centerMatId);
    uint centerMeta   = g_matMeta.Load(int3(px, 0));
    // Note: snorm8x2 octahedral encoding of exact +Z up (0,0,1) is 0x0000, so treat
    // meta>>16 == 0 as valid +Z geometric normal whenever shading normal faces upward (centerN.z > 0.5).
    bool hasCenterNg  = ((centerMeta >> 16u) != 0u) || (centerN.z > 0.5);
    float3 centerNg   = hasCenterNg ? UnpackGBufGeoNormal(centerMeta) : centerN;
    uint centerMask   = g_domainMask.Load(int3(px, 0));
    uint centerDomain = DomainIsolationKey(centerMask);
    bool isSpec       = (g_channelMode == 1u);
    bool isGlassPx    = (centerMask & RT_SPEC_MASK_GLASS) != 0u;

    // Converged mirror puddles & architectural glass (r < 0.04, histLen >= 3, low var) skip wide A-Trous.
    if (isSpec && centerR < 0.04 && mom.z >= 3.0 && mom.w < 0.15 && g_stepSize >= 4u) {
        g_outColor[px] = center;
        if (!isLast) g_outMoments[px] = mom;
        return;
    }

    // 5-tap cross variance pre-filter ONLY on step=1; step>=2 already receives A-Trous-filtered variance!
    float filteredVar = mom.w;
    if (g_stepSize == 1u) {
        filteredVar = mom.w * 0.5;
        float varW = 0.5;
        static const int2 kCross4[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
        [unroll]
        for (int vi = 0; vi < 4; ++vi) {
            int2 vq = clamp(px + kCross4[vi], int2(0, 0), dims - 1);
            if (DomainIsolationKey(g_domainMask.Load(int3(vq, 0))) != centerDomain) continue;
            filteredVar += g_historyMoments.Load(int3(vq, 0)).w * 0.125;
            varW += 0.125;
        }
        filteredVar /= max(varW, 1e-4);
    }

    // History-adaptive edge-stopping: gentler on fresh Frame-0..2 disocclusions (eliminates
    // 1-frame blocky noise on newly-revealed awnings & frosted panes r>=0.04) while full crispness
    // locks in by Frame 4 and true mirrors (r<0.04) stay sharp even on Frame 0.
    float histT         = saturate((mom.z - 1.0) / 3.0);
    float specRoughT    = saturate((centerR - 0.05) / 0.45);
    float basePhiColor  = isSpec ? lerp(1.1, 2.4, specRoughT) : g_phiColor;
    float disocclPhi    = (isSpec && centerR >= 0.04) ? max(basePhiColor * 1.5, 2.8) : (basePhiColor * 1.45);
    float effPhiColor   = lerp(disocclPhi, basePhiColor, histT);
    float basePhiNormal = isSpec ? lerp(128.0, 24.0, specRoughT) : g_phiNormal;
    float effPhiNormal  = (isSpec && centerR >= 0.05)
        ? lerp(min(basePhiNormal, 32.0), basePhiNormal, histT)
        : basePhiNormal;
    bool  rawPaths      = (g_flags & 256u) != 0u;
    // The variance is one frame's. What is left after averaging N frames is N times smaller, so settled highlights
    // keep their shape instead of being blurred as if they were still one frame old.
    if ((g_flags & 512u) != 0u && g_stepSize == 1u)
        filteredVar *= saturate(4.0 / max(mom.z, 1.0));
    float cappedVar    = rawPaths ? filteredVar : min(filteredVar, lRef * lRef * 2.5 + 0.0001);
    float minSigma      = isSpec ? (lRef * lerp(0.08, 0.20, specRoughT) + 0.0015)
                                 : (lRef * 0.14 + 0.002);
    // On surfaces that just came into view the variance is a guess: a flat orange blotch a few pixels wide looks
    // clean, and dark pixels refuse the bright paths next to them. Until some history exists, bounce light is
    // blended by surface shape more than by brightness. Raw paths need this most, and equally from both sides.
    bool freshDiffuse = !isSpec && mom.z < 16.0;
    if (freshDiffuse) {
        minSigma = max(minSigma, lRef * lerp(1.5, 0.14, saturate((mom.z - 1.0) / 15.0)));
        if (rawPaths)
            minSigma = max(minSigma, 4.0 * exp2(-0.4 * mom.z));
    }
    float sigmaL        = max(effPhiColor * sqrt(max(cappedVar, 1e-6)), minSigma);
    float invSigmaL     = 1.0 / sigmaL;
    float invPhiR       = isSpec ? (1.0 / max(0.04, 0.20 * centerR)) : 0.0;

    // Screen-space depth gradient (min of left/right, up/down) so grazing cobblestones &
    // receding stucco walls smooth cleanly while true silhouettes stay razor-sharp.
    float zL   = g_viewZ.Load(int3(clamp(px + int2(-1, 0), int2(0, 0), dims - 1), 0));
    float zR   = g_viewZ.Load(int3(clamp(px + int2( 1, 0), int2(0, 0), dims - 1), 0));
    float zU   = g_viewZ.Load(int3(clamp(px + int2( 0,-1), int2(0, 0), dims - 1), 0));
    float zD   = g_viewZ.Load(int3(clamp(px + int2( 0, 1), int2(0, 0), dims - 1), 0));
    float dzdx = min(IsSkyViewZ(zL) ? 1e4 : abs(viewZ - zL), IsSkyViewZ(zR) ? 1e4 : abs(zR - viewZ));
    float dzdy = min(IsSkyViewZ(zU) ? 1e4 : abs(viewZ - zU), IsSkyViewZ(zD) ? 1e4 : abs(zD - viewZ));
    if (dzdx > 1e3) dzdx = 0.0;
    if (dzdy > 1e3) dzdy = 0.0;
    float baseZTol = max(g_phiDepth * max(viewZ * 0.008, 0.35), 1e-4);

    static const float kW[2] = { 1.0, 0.5 };

    float3 sumRad = center.rgb;
    float  sumHit = center.a;
    float  sumVar = mom.w;
    float  wSum   = 1.0;
    float  nbMaxLuma = 0.0, nbCount = 0.0;

    // Precompute history-adaptive & step-1-aware normal-map power:
    //   - On step=1 (tiny 3x3 1px radius), gentler diffuse nsPow blends away 2x2 half-res ReSTIR GI
    //     checkerboarding on curved CT vests/pants while Ng^48 keeps all corners & silhouettes crisp.
    //   - On step>=2, full detailPreserve nsPow locks in brick mortar & rusted metal micro-contrast.
    //   - For specular with r >= 0.05 (frosted glass, damp puddles, brushed metal), Ng^48 protects
    //     90-deg corners while history-adaptive nsPow smooths Frame-0 corrugated disocclusion noise.
    float settledDiffNs = (g_stepSize == 1u)
        ? lerp(2.0, 4.0, g_detailPreserve)
        : lerp(4.0, 8.0, g_detailPreserve);
    float settledSpecNs = isGlassPx ? 8.0
        : ((centerR < 0.20) ? lerp(48.0, 16.0, saturate((centerR - 0.05) / 0.15))
                            : lerp(16.0, 4.0, saturate((centerR - 0.20) / 0.25)));
    float activeNsPow   = !isSpec
        ? lerp(1.5, settledDiffNs, histT)
        : lerp(1.5, settledSpecNs, histT);
    bool  ngPow48       = (!isSpec || isGlassPx);
    bool  useGeoNormal  = hasCenterNg && (!isSpec || isGlassPx || centerR >= 0.05);

    // Schied-2017 3x3 A-Trous kernel (8 neighbors, {1, 0.5, 0.25}): unrolled 8-tap with batched
    // texture loads, zero-SFU Ng^(32|48) multiply chain, and fused single-SFU exp2!
    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0)
                continue;
            int2 offset = int2(dx, dy) * int(g_stepSize);
            int2 q = clamp(px + offset, int2(0, 0), dims - 1);

            // Batch domainMask + viewZ together (hides memory latency) before rejecting.
            uint  qMask = g_domainMask.Load(int3(q, 0));
            float qz    = g_viewZ.Load(int3(q, 0));
            if (DomainIsolationKey(qMask) != centerDomain || IsSkyViewZ(qz))
                continue;

            float planeTol = max(baseZTol, g_phiDepth * (abs(float(offset.x)) * dzdx + abs(float(offset.y)) * dzdy) * 1.25);
            float zTerm = abs(qz - viewZ) / max(planeTol, 1e-4);
            if (zTerm > 6.9)
                continue;

            // Batch all remaining neighbor loads in parallel (eliminates 4-stage serial waterfall!).
            float4 qNrPacked = g_normalRoughness.Load(int3(q, 0));
            float4 qSig      = g_noisySignal.Load(int3(q, 0));
            uint   qMeta     = useGeoNormal ? g_matMeta.Load(int3(q, 0)) : 0u;
            nbMaxLuma = max(nbMaxLuma, Luminance(qSig.rgb));
            nbCount  += 1.0;
            float  qVar     = isLast ? 0.0 : g_historyMoments.Load(int3(q, 0)).w;

            float3 qn; float qr; uint qMatId;
            NrdUnpackNormalRoughness10A2(qNrPacked, qn, qr, qMatId);
            if (qMatId != centerMatId)
                continue;

            float wN;
            if (useGeoNormal && (((qMeta >> 16u) != 0u) || (qn.z > 0.5))) {
                float dNg = saturate(dot(centerNg, UnpackGBufGeoNormal(qMeta)));
                float d2 = dNg * dNg; float d4 = d2 * d2; float d8 = d4 * d4;
                float d16 = d8 * d8; float d32 = d16 * d16;
                float wNg = ngPow48 ? (d32 * d16) : d32; // exact Ng^48 or Ng^32, ZERO SFUs!
                // Round pipes: pixels around the curve share the same light, so let fresh ones blend. Square corners
                // still give zero.
                if (freshDiffuse)
                    wNg = lerp(d4, wNg, saturate((mom.z - 1.0) / 15.0));
                wN = wNg * pow(saturate(dot(centerN, qn)), activeNsPow);
            } else {
                wN = pow(saturate(dot(centerN, qn)), effPhiNormal);
            }

            float qLuma = Luminance(qSig.rgb);
            float expSum = zTerm + abs(qLuma - centerLuma) * invSigmaL
                         + (isSpec ? (abs(qr - centerR) * invPhiR) : 0.0);
            float wZLR  = exp2(-expSum * 1.44269504); // fused wZ * wL * wR in ONE SFU!
            float k     = kW[abs(dx)] * kW[abs(dy)];
            float w     = k * wZLR * wN;

            sumRad += qSig.rgb * w;
            sumHit += qSig.a * w;
            if (!isLast)
                sumVar += qVar * w * w;
            wSum   += w;
        }
    }

    float invW = 1.0 / max(wSum, 1e-6);
    float3 outRad = sumRad * invW;
    // The first pass has already shared a bright path with every pixel that could take it. One that still outshines
    // all its neighbors sits on a pipe or rough edge with nothing to blend with, and would show as a white speck.
    // Without raw paths a blotch is up to four pixels wide, so only the wider passes can see past it.
    if (((rawPaths && g_stepSize >= 2u) || (freshDiffuse && g_stepSize >= 4u)) && nbCount >= 3.0)
        outRad = ClampLumaHuePreserving(outRad, nbMaxLuma * 1.1 + 0.01);
    g_outColor[px] = float4(outRad, sumHit * invW);
    if (!isLast)
        g_outMoments[px] = float4(mom.xyz, sumVar * invW * invW);
}

// ----------------------------------------------------------------------------
// Entry 7: Linear HDR Demodulation Re-Composite (Opaque Unfogged Sync A Output)
//   Re-multiplies denoised diffuse (* DiffuseColor * (aoPreApplied ? 1 : AO))
//   and denoised specular (* F_traced) with direct lighting + emissive.
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void SvgfCompositeHdrCS(uint3 tid : SV_DispatchThreadID) {
    int2 dims = int2(g_frame.renderDims.xy);
    int2 px   = int2(tid.xy);
    if (any(px >= dims))
        return;

    float viewZ = g_viewZ.Load(int3(px, 0));
    if (IsSkyViewZ(viewZ))
        return; // Sky backdrop already populated by RtSkyBackdrop.hlsl

    float3 denoisedDiff = SanitizeRadiance(g_noisySignal.Load(int3(px, 0)).rgb, 0.0);
    float3 denoisedSpec = SanitizeRadiance(g_historySignal.Load(int3(px, 0)).rgb, 0.0);
    float4 diffAlbAO    = g_diffuseAlbedoAO.Load(int3(px, 0));
    float3 specBrdf     = g_specEnvBrdf.Load(int3(px, 0)).rgb;
    float3 directHdr    = SanitizeRadiance(g_directLightHdr.Load(int3(px, 0)).rgb, 0.0);
    float3 emissive     = SanitizeRadiance(g_emissiveHdr.Load(int3(px, 0)).rgb, 0.0);

    float diffAoMul = ((g_flags & 64u) != 0u) ? 1.0 : diffAlbAO.a;
    float3 linearHdr = directHdr
        + denoisedDiff * diffAlbAO.rgb * diffAoMul
        + denoisedSpec * specBrdf
        + emissive;

    g_outColor[px] = float4(clamp(SanitizeRadiance(linearHdr, 0.0), 0.0, 65000.0), 1.0);
}
