// ============================================================================
// RtOfflineAccum.hlsl — Phase 6 TDR-Safe Chunked Multi-SPP Linear HDR Unbiased
// Path-Traced Accumulator & Physical Sub-Frame Shutter Motion Blur Integrator.
//
// Compiles cleanly under SM 6.5 (NO -enable-16bit-types):
//   dxc.exe -T cs_6_5 -O3 -E OfflineAccumChunkCS    RtOfflineAccum.hlsl
//   dxc.exe -T cs_6_5 -O3 -E ShutterAccumSubframeCS RtOfflineAccum.hlsl
//   dxc.exe -T cs_6_5 -O3 -E ShutterResolveCS       RtOfflineAccum.hlsl
// ============================================================================

#include "RtLightingAbi.h"

cbuffer FrameParamsCB : register(b0) {
    RtLightingFrameParams g_frame;
};

// Constants driving both TDR-safe static-tick 4-spp chunks (offline & paused
// progressive preview) and RenderSessionDriver linear-HDR shutter integration.
cbuffer OfflineAccumCB : register(b1) {
    uint  g_accumSampleStart; // sample index already accumulated (0 on first chunk -> overwrites without clear)
    uint  g_chunkSpp;         // samples represented by g_chunkInput (typically 4 per TDR-safe dispatch)
    uint  g_totalTargetSpp;   // total target spp for this frame / sub-frame (e.g. 8..64, or up to 256 paused)
    uint  g_accumFlags;       // bit0=resetAccum, bit1=softFireflyClamp, bit2=pausedProgressiveMode, bit3=varianceNlmResolvePass
    float g_fireflyMaxLuma;   // soft indirect firefly ceiling (default 20.0 when bit1 set; 0 = pure unbiased)
    float g_shutterWeight;    // sub-frame shutter kernel weight (0 = outside open shutter -> skipped by host)
    uint  g_subFrameIndex;    // 0 .. K_sub - 1
    uint  g_subFrameCount;    // K_sub (1 = no shutter blur, 8 or 16 = physical shutter motion blur)
    uint  g_shutterFirstActive; // 1 if this is the first active (w > 0) sub-frame -> overwrites without clear
    uint  g_shutterKernel;    // 0 = Box, 1 = Tent, 2 = Trapezoid
    float g_shutterExposure;  // shutterAngle / 360.0 (e.g. 0.5 for 180 deg)
    float g_reserved;
};

Texture2D<float4>   g_chunkInput        : register(t0); // Pass 1: chunk HDR; Pass 2 (bit3): sppAccumHdr SRV (mean, count)
Texture2D<float4>   g_denoisedFallback  : register(t1); // Pass 1: paused denoised HDR; Pass 2 (bit3): sppVarHdr SRV (M2, sumW2)

RWTexture2D<float4> g_sppAccumHdr       : register(u0); // RGBA32F static-tick multi-spp accumulator (.rgb = mean, .a = sampleCount)
RWTexture2D<float4> g_shutterAccumHdr   : register(u1); // RGBA32F sub-frame shutter integrator (.rgb = weighted sum, .a = weightSum)
RWTexture2D<float4> g_finalLinearHdrOut : register(u2); // RGBA16F resolved linear HDR -> RenderHdrCapture EXR & AgX/ACES Tonemap
RWTexture2D<float4> g_sppVarHdr         : register(u3); // RG32F weighted Welford variance accumulator (.r = M2_rgb, .g = sumW2)

groupshared float4 s_nlmTile[16][16]; // .rgb = accumulated linear HDR mean, .a = unbiased Var(mean_RGB)

float OfflineLuminance(float3 rgb) {
    return dot(rgb, float3(0.2126, 0.7152, 0.0722));
}

float3 SanitizeOfflineHdr(float3 c, bool applyClamp, float maxLuma) {
    if (!all(isfinite(c)))
        return float3(0.0, 0.0, 0.0);
    c = max(c, 0.0);
    if (applyClamp && maxLuma > 0.0) {
        float l = OfflineLuminance(c);
        if (l > maxLuma) {
            // Smooth Reinhard-like knee above maxLuma preserves hue without hard clipping.
            float excess = l - maxLuma;
            float compressed = maxLuma + excess / (1.0 + excess / maxLuma);
            c *= (compressed / l);
        }
    }
    return c;
}

// Deterministic per-pixel Owen-scrambled / R2 quasi-random offset helper (SM 6.5 pure 32-bit).
// Ensures offline re-renders of the exact same frameIndex are 100% bit-reproducible.
uint OfflineHash32(uint x) {
    x ^= x >> 16u;
    x *= 0x7FEB352Du;
    x ^= x >> 15u;
    x *= 0x846CA68Bu;
    x ^= x >> 16u;
    return x;
}

// ----------------------------------------------------------------------------
// Entry 1: TDR-Safe Chunked Multi-SPP Linear HDR Accumulator (RGBA32F) +
//          Optional Pass-2 (bit3) Welford Variance-Guided Non-Local Means Resolve
//   Pass 1 (bit3 == 0): Accumulates M = ceil(N_spp / 4) chunks in FP32 with
//   exact weighted Welford variance tracking (u3) and online chunk outlier guard.
//   Pass 2 (bit3 == 1): Dispatched ONCE on the final chunk for 8..48 spp offline
//   renders (bypassed at >= 64 spp so 64-128+ spp remains 100% raw unbiased).
//   Eliminates 16-32 spp Monte-Carlo wall grain & chunk-0 fireflies while keeping
//   low-variance mirror puddles, brick joints, wrought-iron bars, and crisp
//   specular highlights untouched.
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void OfflineAccumChunkCS(uint3 tid : SV_DispatchThreadID,
                         uint3 gtid : SV_GroupThreadID,
                         uint3 gid : SV_GroupID) {
    int2 dims = int2(g_frame.renderDims.xy);
    int2 px   = int2(tid.xy);

    // Pass 2: Uniform-branch groupshared Variance-Guided Non-Local Means (Rousselle et al., EGSR 2012)
    if ((g_accumFlags & 8u) != 0u) {
        uint gi = gtid.y * 8u + gtid.x;
        int2 tileOrigin = int2(gid.xy) * 8 - int2(4, 4);

        [unroll]
        for (uint k = 0u; k < 4u; ++k) {
            uint idx = gi + k * 64u;
            uint ty  = idx >> 4u;
            uint tx  = idx & 15u;
            int2 srcPx = clamp(tileOrigin + int2(int(tx), int(ty)), int2(0, 0), dims - 1);
            float4 acc  = g_chunkInput.Load(int3(srcPx, 0));
            float2 vDat = g_denoisedFallback.Load(int3(srcPx, 0)).xy;
            float Wsum  = max(acc.a, 1.0);
            float sumW2 = max(vDat.y, 0.0);
            float denom = Wsum * Wsum * max(Wsum - sumW2 / Wsum, 0.0);
            float varMean = (denom > 1e-6 && isfinite(vDat.x)) ? max(vDat.x * sumW2 / denom, 0.0) : 0.0;
            s_nlmTile[ty][tx] = float4(SanitizeOfflineHdr(acc.rgb, false, 0.0), varMean);
        }

        GroupMemoryBarrierWithGroupSync();

        if (any(px >= dims))
            return;

        int cx = int(gtid.x) + 4;
        int cy = int(gtid.y) + 4;
        float4 cData = s_nlmTile[cy][cx];
        float3 cRgb  = cData.rgb;
        float  cVar  = cData.w;
        float  cLuma = OfflineLuminance(cRgb);
        float  cStd  = sqrt(cVar * (1.0 / 3.0));
        float  relNoise = cStd / max(cLuma, 0.03);

        // Low-variance pixels (mirror puddles, sky, crisp highlights, converged direct sun) bypass cleanly.
        if (cVar <= 1e-8 || relNoise < 0.012) {
            g_finalLinearHdrOut[px] = float4(min(cRgb, 65000.0), 1.0);
            return;
        }

        // Smooth blend ramp: full strength <= 32 spp, tapering linearly to 0 at 64 spp.
        float sppBlend   = saturate((64.0 - float(g_totalTargetSpp)) / 32.0);
        float noiseBlend = saturate((relNoise - 0.012) / 0.025);
        float blendT     = sppBlend * noiseBlend;

        const float kParam2 = 0.42; // Rousselle k ~= 0.65 (smooths 16-32 spp wall grain, stops hard at edges)
        float cInvVar = 1.0 / max(cVar, 1e-6);
        float3 sumRgb = cRgb * cInvVar;
        float  sumW   = cInvVar;

        [loop]
        for (int dy = -3; dy <= 3; ++dy) {
            [unroll]
            for (int dx = -3; dx <= 3; ++dx) {
                if (dx == 0 && dy == 0)
                    continue;

                float d2Sum = 0.0;
                [unroll]
                for (int py = -1; py <= 1; ++py) {
                    [unroll]
                    for (int pxo = -1; pxo <= 1; ++pxo) {
                        float4 pTap = s_nlmTile[cy + py][cx + pxo];
                        float4 qTap = s_nlmTile[cy + dy + py][cx + dx + pxo];
                        float3 diff = pTap.rgb - qTap.rgb;
                        float  dist2 = dot(diff, diff);
                        float  vp = pTap.w;
                        float  vq = qTap.w;
                        float  expectedNoise = vp + min(vp, vq);
                        float  denomNlm = 1e-5 + kParam2 * (vp + vq);
                        d2Sum += (dist2 - expectedNoise) / denomNlm;
                    }
                }

                float d2 = d2Sum * (1.0 / 9.0);
                float wPatch = exp(-max(d2, 0.0));
                if (wPatch < 1e-3)
                    continue;

                float4 qData = s_nlmTile[cy + dy][cx + dx];
                // Inverse-variance weighting suppresses high-variance firefly neighbors while
                // letting clean low-variance similar-patch neighbors replace chunk-0 fireflies.
                float qInvVar  = min(1.0 / max(qData.w, 1e-6), cInvVar * 8.0);
                float wSpatial = exp(-0.06 * float(dx * dx + dy * dy));
                float w = wPatch * qInvVar * wSpatial;
                sumRgb += qData.rgb * w;
                sumW   += w;
            }
        }

        float3 nlmRgb = sumRgb / max(sumW, 1e-6);
        float3 outRgb = lerp(cRgb, nlmRgb, blendT);
        g_finalLinearHdrOut[px] = float4(min(max(outRgb, 0.0), 65000.0), 1.0);
        return;
    }

    if (any(px >= dims))
        return;

    bool resetAccum = (g_accumFlags & 1u) != 0u || (g_accumSampleStart == 0u);
    bool softClamp  = (g_accumFlags & 2u) != 0u;
    bool pausedMode = (g_accumFlags & 4u) != 0u;
    if (pausedMode && !resetAccum && g_accumSampleStart >= g_totalTargetSpp) {
        g_finalLinearHdrOut[px] = float4(min(g_sppAccumHdr[px].rgb, 65000.0), 1.0);
        return;
    }
    bool pureUnbiased = (!pausedMode && g_totalTargetSpp >= 64u);

    float4 chunkVal = g_chunkInput.Load(int3(px, 0));
    float3 chunkRgb = SanitizeOfflineHdr(chunkVal.rgb, softClamp && !pureUnbiased, g_fireflyMaxLuma);
    float  chunkW   = float(max(g_chunkSpp, 1u));

    float3 newMean;
    float  newCount;
    float  newM2;
    float  newSumW2;

    if (resetAccum) {
        newMean  = chunkRgb;
        newCount = chunkW;
        newM2    = 0.0;
        newSumW2 = chunkW * chunkW;
    } else {
        float4 prev = g_sppAccumHdr[px];
        float2 prevVar = g_sppVarHdr[px].xy;
        float  prevCount = (isfinite(prev.a) && prev.a > 0.0) ? prev.a : float(g_accumSampleStart);
        float3 prevMean  = all(isfinite(prev.rgb)) ? max(prev.rgb, 0.0) : chunkRgb;
        float  prevM2    = (isfinite(prevVar.x) && prevVar.x >= 0.0) ? prevVar.x : 0.0;
        float  prevSumW2 = (isfinite(prevVar.y) && prevVar.y > 0.0) ? prevVar.y : (prevCount * chunkW);

        // Online per-chunk firefly suppressor for < 64 spp renders once >= 8 samples have
        // established the pixel's true scale (steady highlights already have high prevMean,
        // while rare single-chunk sun-bounce fireflies get smoothly compressed before averaging).
        if (softClamp && !pureUnbiased && prevCount >= 8.0) {
            float prevLuma  = OfflineLuminance(prevMean);
            float chunkLuma = OfflineLuminance(chunkRgb);
            float chunkCap  = max(prevLuma * 3.5 + 0.65, 1.50);
            if (chunkLuma > chunkCap) {
                float excess = chunkLuma - chunkCap;
                float knee   = max(chunkCap * 0.25, 0.25);
                float compressed = chunkCap + (excess * knee) / (knee + excess);
                chunkRgb *= (compressed / max(chunkLuma, 1e-6));
            }
        }

        newCount = prevCount + chunkW;
        // Exact weighted Welford online update for vector mean & scalar RGB sum-of-squares M2.
        float3 d1 = chunkRgb - prevMean;
        newMean   = prevMean + d1 * (chunkW / max(newCount, 1.0));
        float3 d2 = chunkRgb - newMean;
        newM2     = prevM2 + max(dot(d1, d2), 0.0) * chunkW;
        newSumW2  = prevSumW2 + chunkW * chunkW;
    }

    g_sppAccumHdr[px] = float4(newMean, newCount);
    g_sppVarHdr[px]   = float4(newM2, newSumW2, 0.0, 0.0);

    // On paused progressive preview (k = 1..15), smoothly crossfade from denoised realtime HDR
    // to unbiased accumulated HDR so pausing never flashes raw 1-spp noise; >= 16 spp is 100% pure.
    if (pausedMode) {
        float t = saturate((newCount - 1.0) / 15.0);
        float3 denoised = SanitizeOfflineHdr(g_denoisedFallback.Load(int3(px, 0)).rgb, false, 0.0);
        float3 displayHdr = lerp(denoised, newMean, t);
        g_finalLinearHdrOut[px] = float4(min(displayHdr, 65000.0), 1.0);
    } else if (g_subFrameCount <= 1u && uint(newCount + 0.5) >= g_totalTargetSpp) {
        // Non-shutter offline export: emit directly on final chunk (when Pass 2 NLM is bypassed,
        // e.g. >= 64 spp or single-chunk <= 4 spp; Pass 2 overwrites finalLinearHdrOut when enabled).
        g_finalLinearHdrOut[px] = float4(min(newMean, 65000.0), 1.0);
    }
}

// ----------------------------------------------------------------------------
// Entry 2: Linear-HDR Physical Shutter Sub-Frame Integrator (RGBA32F)
//   Accumulates K_sub sub-frames (host_framerate = out.fps * K_sub) in linear
//   HDR BEFORE Auto-Exposure, Bloom, and AgX/ACES tone mapping.
//   Host skips dispatching this pass entirely for sub-frames outside the open
//   shutter window (g_shutterWeight <= 0).
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void ShutterAccumSubframeCS(uint3 tid : SV_DispatchThreadID) {
    int2 dims = int2(g_frame.renderDims.xy);
    int2 px   = int2(tid.xy);
    if (any(px >= dims))
        return;

    float w = max(g_shutterWeight, 0.0);
    if (w <= 0.0)
        return;

    // Read finished multi-spp linear HDR for this sub-frame (from g_sppAccumHdr or g_chunkInput).
    float4 subSample = (g_totalTargetSpp > 1u) ? g_sppAccumHdr[px] : g_chunkInput.Load(int3(px, 0));
    float3 subRgb    = SanitizeOfflineHdr(subSample.rgb, false, 0.0);

    if (g_shutterFirstActive != 0u) {
        g_shutterAccumHdr[px] = float4(subRgb * w, w);
    } else {
        float4 acc = g_shutterAccumHdr[px];
        if (!all(isfinite(acc)))
            acc = float4(0.0, 0.0, 0.0, 0.0);
        g_shutterAccumHdr[px] = acc + float4(subRgb * w, w);
    }
}

// ----------------------------------------------------------------------------
// Entry 3: Final Sub-Frame Shutter Resolve (RGBA32F -> RGBA16F Linear HDR)
//   Runs ONCE on s_subFrameIndex == K_sub - 1, producing the exact shutter-
//   integrated linear HDR frame that tees directly to RenderHdrCapture (EXR)
//   and AgX/ACES Tonemap + Bloom -> CAfxCapture (MP4/NVENC at out.fps).
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void ShutterResolveCS(uint3 tid : SV_DispatchThreadID) {
    int2 dims = int2(g_frame.renderDims.xy);
    int2 px   = int2(tid.xy);
    if (any(px >= dims))
        return;

    float4 acc = g_shutterAccumHdr[px];
    float3 resolved = (all(isfinite(acc)) && acc.a > 1e-6) ? (acc.rgb / acc.a) : float3(0.0, 0.0, 0.0);
    resolved = clamp(resolved, 0.0, 65000.0);

    g_finalLinearHdrOut[px] = float4(resolved, 1.0);
    g_shutterAccumHdr[px]   = float4(0.0, 0.0, 0.0, 0.0);
}
