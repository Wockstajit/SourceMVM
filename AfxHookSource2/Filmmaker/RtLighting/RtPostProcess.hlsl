// ============================================================================
// RtPostProcess.hlsl (SM 6.5, -T cs_6_5 -O3, NO -enable-16bit-types)
//
// Sync B GPU Physical Camera Auto-Exposure, 6-Mip Karis/Jimenez Bloom +
// Film Halation, and Cinematic Tone Mapping (AgX Base / AgX Punchy /
// ACES 1.3 w/ AP1 Reference Gamut Compression / Khronos PBR Neutral).
//
// Output contract:
//   TonemapAndGradeCS writes post-tonemapped LINEAR [0, 1] into
//   R10G10B10A2_UNORM (postOutputShared), ready for D3D11 DisplayBlitPS
//   (which handles MSAA, FSR <100% RCAS, sRGB encoding & IGN dithering).
//
// Entrypoints:
//   1. LuminanceHistogramCS   (256-bin log2 histogram [-12, +14] EV)
//   2. ExposureAdaptCS        (trimmed percentile + Krawczyk PartialMeter + UE Adapt)
//   3. BloomPrefilterKarisCS  (half-res 13-tap Karis firefly-suppressing prefilter)
//   4. BloomDownsampleCS      (13-tap Jimenez mip chain 1..5)
//   5. BloomUpsampleTentCS    (3x3 tent filter progressive upsample)
//   6. TonemapAndGradeCS      (exposure + bloom + warm halation + filmic tonemap + LUT)
// ============================================================================

#include "RtLightingAbi.h"

static const float kPostFp16Max = 65000.0;
static const float kHistMinLog2 = -12.0;
static const float kHistMaxLog2 = 14.0;
static const float kHistRangeLog2 = 26.0;
static const uint  kHistBins = 256u;

cbuffer FrameParamsCb : register(b0, space0) {
    RtLightingFrameParams g_frame;
};

cbuffer HdriParamsCb : register(b1, space0) {
    HdriLightingParams g_hdri;
};

cbuffer PostProcessCb : register(b2, space0) {
    float4 g_exposureCfg0; // x=lowPct, y=highPct, z=partialRefLog2, w=partialStrength
    float4 g_exposureCfg1; // x=brightSpeed, y=darkSpeed, z=minScale, w=maxScale
    float4 g_exposureCfg2; // x=manualScale, y=compensationEv, z=dtOverride(<=0 uses frame dt), w=asfloat(flags)
    float4 g_bloomCfg;     // x=threshold, y=knee, z=filterRadiusTexels, w=upsampleWeight
    float4 g_gradeCfg;     // x=contrast, y=saturation, z=vignette, w=lutBlend
    float4 g_gradeTint;    // rgb=Color & lens tint x exposure, after metering and bloom (before g_passDims, as PostProcessCbGpu)
    uint4  g_passDims;     // x=srcW, y=srcH, z=dstW, w=dstH
};

// Post-process flags in asuint(g_exposureCfg2.w)
static const uint kPostFlagAutoExposure     = 1u << 0;
static const uint kPostFlagResetHistory     = 1u << 1;
static const uint kPostFlagHas3DLut         = 1u << 2;
static const uint kPostFlagPreserveGrading  = 1u << 3;

// Inputs
Texture2D<float4>         g_hdrInput        : register(t0, space0);
Texture2D<float4>         g_bloomSrc0       : register(t1, space0); // Bloom mip 0 (or downsample src)
Texture2D<float4>         g_bloomSrc1       : register(t2, space0); // Bloom mip 2 (tight warm halation)
StructuredBuffer<float4>  g_exposureStateIn : register(t3, space0); // [0]=float4(scale, invScale, currLog2, meteredLog2)
Texture3D<float4>         g_gradeLut3D      : register(t4, space0); // Optional 33x33x33 LUT

// Outputs
RWTexture2D<float4>        g_uavTex2D         : register(u0, space0);
RWBuffer<uint>             g_histogramUav     : register(u1, space0);
RWStructuredBuffer<float4> g_exposureStateUav : register(u2, space0);

SamplerState g_linearClamp : register(s0, space0);

// ----------------------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------------------
float3 PostSanitize(float3 c, float cap) {
    return float3(
        isfinite(c.x) ? clamp(c.x, 0.0, cap) : 0.0,
        isfinite(c.y) ? clamp(c.y, 0.0, cap) : 0.0,
        isfinite(c.z) ? clamp(c.z, 0.0, cap) : 0.0);
}

float PostLuminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 PostLinearToSrgb(float3 c) {
    c = saturate(c);
    float3 lo = 12.92 * c;
    float3 hi = 1.055 * pow(max(c, 1e-6), 1.0 / 2.4) - 0.055;
    return float3(
        c.x <= 0.0031308 ? lo.x : hi.x,
        c.y <= 0.0031308 ? lo.y : hi.y,
        c.z <= 0.0031308 ? lo.z : hi.z);
}

float3 PostSrgbToLinear(float3 c) {
    c = saturate(c);
    float3 lo = c / 12.92;
    float3 hi = pow(max((c + 0.055) / 1.055, 0.0), 2.4);
    return float3(
        c.x <= 0.04045 ? lo.x : hi.x,
        c.y <= 0.04045 ? lo.y : hi.y,
        c.z <= 0.04045 ? lo.z : hi.z);
}

// ----------------------------------------------------------------------------
// 1. 256-Bin Log2 Luminance Histogram [-12, +14] EV (Uncompressed Linear HDR)
// ----------------------------------------------------------------------------
groupshared uint gs_hist[kHistBins];

[numthreads(16, 16, 1)]
void LuminanceHistogramCS(uint3 tid : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    gs_hist[gi] = 0u;
    GroupMemoryBarrierWithGroupSync();

    uint2 dims = g_passDims.xy;
    if (tid.x < dims.x && tid.y < dims.y) {
        float3 hdr = g_hdrInput.Load(int3(tid.xy, 0)).rgb;
        if (all(isfinite(hdr))) {
            hdr = clamp(hdr, 0.0, kPostFp16Max);
            float lum = PostLuminance(hdr);

            // Center-weighted Gaussian metering + soft sky highlight attenuation
            float2 uv = (float2(tid.xy) + 0.5) / float2(max(dims, uint2(1u, 1u)));
            float2 centered = uv - 0.5;
            float centerWeight = exp(-2.2 * dot(centered, centered));

            uint bin = 0u;
            float weight = centerWeight;
            if (lum > 1e-5) {
                float log2Lum = log2(lum);
                float t = saturate((log2Lum - kHistMinLog2) / kHistRangeLog2);
                bin = min(uint(t * 254.0 + 1.0), 255u);
                // Soften bright sky & sunlit concrete dominance so backlit foreground operators never crush
                float skyDamp = lerp(1.0, 0.35, saturate((log2Lum - 2.5) / 4.0));
                weight *= skyDamp;
            }
            uint fixedWeight = max(1u, uint(round(weight * 32.0)));
            InterlockedAdd(gs_hist[bin], fixedWeight);
        }
    }

    GroupMemoryBarrierWithGroupSync();

    uint localCount = gs_hist[gi];
    if (localCount > 0u) {
        InterlockedAdd(g_histogramUav[gi], localCount);
    }
}

// ----------------------------------------------------------------------------
// 2. Exposure Adaptation (Trimmed Percentile + Krawczyk PartialMeter + UE Adapt)
// ----------------------------------------------------------------------------
groupshared uint gs_bins[kHistBins];

float PartialMeter(float meteredLog2, float refLog2, float strength) {
    return refLog2 + (meteredLog2 - refLog2) * saturate(strength);
}

float UnrealAdapt(float currentLog2, float targetLog2, float dt, float brightSpeed, float darkSpeed) {
    if (!(dt > 0.0) || !isfinite(targetLog2)) return currentLog2;
    if (!isfinite(currentLog2)) return targetLog2;

    float diff = targetLog2 - currentLog2;
    float speed = (diff < 0.0) ? max(brightSpeed, 0.05) : max(darkSpeed, 0.05);
    float dist = abs(diff);
    const float kTransitionStops = 1.5;
    if (dist > kTransitionStops) {
        float step = dt * speed;
        return (diff > 0.0) ? min(targetLog2, currentLog2 + step) : max(targetLog2, currentLog2 - step);
    }
    const float kRefDt = 1.0 / 60.0;
    float startTime = kTransitionStops / speed;
    float m = kRefDt / ((1.0 - exp2(-kRefDt * speed)) * startTime);
    float factor = min(1.0, (1.0 - exp2(-dt * speed)) * m);
    return currentLog2 + diff * factor;
}

[numthreads(256, 1, 1)]
void ExposureAdaptCS(uint gi : SV_GroupIndex) {
    gs_bins[gi] = g_histogramUav[gi];
    // Clear histogram in-place so the next frame starts at zero with no extra clear dispatch.
    g_histogramUav[gi] = 0u;
    GroupMemoryBarrierWithGroupSync();

    if (gi != 0u) return;

    uint flags = asuint(g_exposureCfg2.w);
    bool autoExp = (flags & kPostFlagAutoExposure) != 0u;
    bool resetHist = (flags & kPostFlagResetHistory) != 0u;

    float lowPct = clamp(g_exposureCfg0.x, 0.0, 0.90);
    float highPct = clamp(g_exposureCfg0.y, lowPct + 0.05, 1.0);
    float partialRefLog2 = g_exposureCfg0.z;
    float partialStrength = saturate(g_exposureCfg0.w);

    float brightSpeed = max(g_exposureCfg1.x, 0.05);
    float darkSpeed = max(g_exposureCfg1.y, 0.05);
    float minScale = max(g_exposureCfg1.z, 1e-4);
    float maxScale = max(g_exposureCfg1.w, minScale);

    float manualScale = max(g_exposureCfg2.x, 1e-5);
    float compEv = g_exposureCfg2.y;
    float dt = (g_exposureCfg2.z > 0.0) ? g_exposureCfg2.z : g_frame.prevCameraPosAndDt.w;

    // Sum non-black bins [1..255]
    float totalWeight = 0.0;
    [loop]
    for (uint b = 1u; b < kHistBins; ++b) {
        totalWeight += float(gs_bins[b]);
    }

    float meteredLumLog2 = -2.47393; // log2(0.18) neutral fallback
    float p97LumLog2 = 0.0;
    bool hasP97 = false;
    if (totalWeight > 1.0) {
        float lowCut = totalWeight * lowPct;
        float highCut = totalWeight * highPct;
        float p97Cut = totalWeight * 0.97;
        float running = 0.0;
        float weightedSum = 0.0;
        float trimmedWeight = 0.0;

        [loop]
        for (uint b = 1u; b < kHistBins; ++b) {
            float c = float(gs_bins[b]);
            float nextRun = running + c;
            float binCenter = (float(b) - 0.5) / 254.0;
            float binLog2 = kHistMinLog2 + binCenter * kHistRangeLog2;
            if (!hasP97 && nextRun >= p97Cut) {
                p97LumLog2 = binLog2;
                hasP97 = true;
            }
            float overlapLo = max(running, lowCut);
            float overlapHi = min(nextRun, highCut);
            float keep = max(0.0, overlapHi - overlapLo);
            if (keep > 0.0) {
                weightedSum += binLog2 * keep;
                trimmedWeight += keep;
            }
            running = nextRun;
        }
        if (trimmedWeight > 1e-3) {
            meteredLumLog2 = weightedSum / trimmedWeight;
        }
    }

    // Target exposure places metered middle-grey at 0.18 linear
    float targetExpLog2 = log2(0.18) - meteredLumLog2;
    targetExpLog2 = PartialMeter(targetExpLog2, partialRefLog2, partialStrength) + compEv;

    // Highlight-headroom guard: leverages AgX's 4-stop highlight shoulder (kMaxEv=+4.026 -> 16.3 linear)
    // so extreme sunlit stucco strips don't clip flat white while backlit shadowed actors never get slammed black.
    if (hasP97) {
        float highlightSafeLog2 = log2(6.0) - p97LumLog2;
        if (targetExpLog2 > highlightSafeLog2) {
            float pulled = lerp(targetExpLog2, highlightSafeLog2, 0.35);
            targetExpLog2 = max(pulled, targetExpLog2 - 0.65);
        }
    }

    float minLog2 = log2(minScale);
    float maxLog2 = log2(maxScale);
    targetExpLog2 = clamp(targetExpLog2, minLog2, maxLog2);

    float4 prev = g_exposureStateUav[0];
    bool prevValid = isfinite(prev.x) && prev.x > 1e-6 && isfinite(prev.z);

    float nextLog2 = targetExpLog2;
    if (!autoExp) {
        nextLog2 = clamp(log2(manualScale) + compEv, minLog2, maxLog2);
    } else if (!resetHist && prevValid) {
        // Freeze adaptation cleanly when demo playback is paused (dt <= 0).
        nextLog2 = (dt > 0.0) ? UnrealAdapt(prev.z, targetExpLog2, dt, brightSpeed, darkSpeed) : prev.z;
        nextLog2 = clamp(nextLog2, minLog2, maxLog2);
    }

    float scale = clamp(exp2(nextLog2), minScale, maxScale);
    g_exposureStateUav[0] = float4(scale, 1.0 / max(scale, 1e-6), nextLog2, meteredLumLog2);
}

// ----------------------------------------------------------------------------
// 3. Half-Res Bloom Prefilter with 13-Tap Karis Firefly Suppression
// ----------------------------------------------------------------------------
float3 KarisBox(float3 c0, float3 c1, float3 c2, float3 c3) {
    float3 avg = 0.25 * (c0 + c1 + c2 + c3);
    float w = 1.0 / (1.0 + 0.25 * PostLuminance(avg));
    return avg * w;
}

float KarisWeight(float3 c0, float3 c1, float3 c2, float3 c3) {
    float3 avg = 0.25 * (c0 + c1 + c2 + c3);
    return 1.0 / (1.0 + 0.25 * PostLuminance(avg));
}

float3 ApplySoftKneeThreshold(float3 c, float threshold, float knee) {
    float br = max(c.r, max(c.g, c.b));
    float k = max(knee, 1e-4);
    float soft = clamp(br - threshold + k, 0.0, 2.0 * k);
    soft = (soft * soft) / (4.0 * k);
    float contrib = max(soft, br - threshold) / max(br, 1e-5);
    return c * saturate(contrib);
}

float3 SuppressFireflyTap(float3 c, float neighborCap) {
    float lum = PostLuminance(c);
    if (lum > neighborCap && lum > 1e-5) {
        return c * (neighborCap / lum);
    }
    return c;
}

// Returns the 2nd-highest value among 5 samples:
//   - For an isolated 1-pixel firefly (1 bright tap, 4 dark neighbors): returns dark -> kills firefly!
//   - For a genuine 2x2+ incandescent bulb, doorway slit, or grazing sun glint: returns full brightness!
float SecondMax5(float a, float b, float c, float d, float e) {
    float hi = a;
    float hi2 = -1.0;
    float vals[4] = {b, c, d, e};
    [unroll]
    for (int k = 0; k < 4; ++k) {
        if (vals[k] > hi) {
            hi2 = hi;
            hi = vals[k];
        } else if (vals[k] > hi2) {
            hi2 = vals[k];
        }
    }
    return max(hi2, 0.0);
}

[numthreads(8, 8, 1)]
void BloomPrefilterKarisCS(uint3 tid : SV_DispatchThreadID) {
    uint2 dstDims = g_passDims.zw;
    if (tid.x >= dstDims.x || tid.y >= dstDims.y) return;

    float2 invSrc = 1.0 / float2(max(g_passDims.xy, uint2(1u, 1u)));
    float2 uv = (float2(tid.xy) + 0.5) / float2(dstDims);

    float expScale = g_exposureStateIn[0].x;
    if (!isfinite(expScale) || expScale <= 1e-6) expScale = 1.0;

    // 13-tap Jimenez pattern
    float3 a = PostSanitize(g_hdrInput.SampleLevel(g_linearClamp, uv + float2(-2.0, -2.0) * invSrc, 0.0).rgb, kPostFp16Max) * expScale;
    float3 b = PostSanitize(g_hdrInput.SampleLevel(g_linearClamp, uv + float2( 0.0, -2.0) * invSrc, 0.0).rgb, kPostFp16Max) * expScale;
    float3 c = PostSanitize(g_hdrInput.SampleLevel(g_linearClamp, uv + float2( 2.0, -2.0) * invSrc, 0.0).rgb, kPostFp16Max) * expScale;
    float3 d = PostSanitize(g_hdrInput.SampleLevel(g_linearClamp, uv + float2(-1.0, -1.0) * invSrc, 0.0).rgb, kPostFp16Max) * expScale;
    float3 e = PostSanitize(g_hdrInput.SampleLevel(g_linearClamp, uv + float2( 1.0, -1.0) * invSrc, 0.0).rgb, kPostFp16Max) * expScale;
    float3 f = PostSanitize(g_hdrInput.SampleLevel(g_linearClamp, uv + float2(-2.0,  0.0) * invSrc, 0.0).rgb, kPostFp16Max) * expScale;
    float3 g = PostSanitize(g_hdrInput.SampleLevel(g_linearClamp, uv, 0.0).rgb, kPostFp16Max) * expScale;
    float3 h = PostSanitize(g_hdrInput.SampleLevel(g_linearClamp, uv + float2( 2.0,  0.0) * invSrc, 0.0).rgb, kPostFp16Max) * expScale;
    float3 i = PostSanitize(g_hdrInput.SampleLevel(g_linearClamp, uv + float2(-1.0,  1.0) * invSrc, 0.0).rgb, kPostFp16Max) * expScale;
    float3 j = PostSanitize(g_hdrInput.SampleLevel(g_linearClamp, uv + float2( 1.0,  1.0) * invSrc, 0.0).rgb, kPostFp16Max) * expScale;
    float3 k = PostSanitize(g_hdrInput.SampleLevel(g_linearClamp, uv + float2(-2.0,  2.0) * invSrc, 0.0).rgb, kPostFp16Max) * expScale;
    float3 l = PostSanitize(g_hdrInput.SampleLevel(g_linearClamp, uv + float2( 0.0,  2.0) * invSrc, 0.0).rgb, kPostFp16Max) * expScale;
    float3 m = PostSanitize(g_hdrInput.SampleLevel(g_linearClamp, uv + float2( 2.0,  2.0) * invSrc, 0.0).rgb, kPostFp16Max) * expScale;

    // 2nd-max isolated firefly guard: suppresses 1-pixel spikes on dark surfaces while
    // preserving full bloom energy on small 2x2+ incandescent bulbs, doorways & sun speculars!
    float secInner = SecondMax5(PostLuminance(d), PostLuminance(e), PostLuminance(i), PostLuminance(j), PostLuminance(g));
    float secOuter = SecondMax5(PostLuminance(b), PostLuminance(f), PostLuminance(h), PostLuminance(l), secInner);
    float spikeCap = min(max(max(secInner, secOuter) * 3.5 + 0.5, 1.5), 24.0);
    a = SuppressFireflyTap(a, spikeCap); b = SuppressFireflyTap(b, spikeCap); c = SuppressFireflyTap(c, spikeCap);
    d = SuppressFireflyTap(d, spikeCap); e = SuppressFireflyTap(e, spikeCap); f = SuppressFireflyTap(f, spikeCap);
    g = SuppressFireflyTap(g, spikeCap); h = SuppressFireflyTap(h, spikeCap); i = SuppressFireflyTap(i, spikeCap);
    j = SuppressFireflyTap(j, spikeCap); k = SuppressFireflyTap(k, spikeCap); l = SuppressFireflyTap(l, spikeCap);
    m = SuppressFireflyTap(m, spikeCap);

    // Apply soft-knee threshold per tap AFTER firefly suppression and BEFORE Karis averaging so
    // small 4-8px glowing incandescent bulbs on dark cellar walls aren't drowned below threshold!
    float thr = max(g_bloomCfg.x, 0.0);
    float kn  = max(g_bloomCfg.y, 1e-3);
    a = ApplySoftKneeThreshold(a, thr, kn); b = ApplySoftKneeThreshold(b, thr, kn); c = ApplySoftKneeThreshold(c, thr, kn);
    d = ApplySoftKneeThreshold(d, thr, kn); e = ApplySoftKneeThreshold(e, thr, kn); f = ApplySoftKneeThreshold(f, thr, kn);
    g = ApplySoftKneeThreshold(g, thr, kn); h = ApplySoftKneeThreshold(h, thr, kn); i = ApplySoftKneeThreshold(i, thr, kn);
    j = ApplySoftKneeThreshold(j, thr, kn); k = ApplySoftKneeThreshold(k, thr, kn); l = ApplySoftKneeThreshold(l, thr, kn);
    m = ApplySoftKneeThreshold(m, thr, kn);

    float3 s0 = KarisBox(d, e, i, j) * 0.5;
    float3 s1 = KarisBox(a, b, f, g) * 0.125;
    float3 s2 = KarisBox(b, c, g, h) * 0.125;
    float3 s3 = KarisBox(f, g, k, l) * 0.125;
    float3 s4 = KarisBox(g, h, l, m) * 0.125;

    float wSum =
        KarisWeight(d, e, i, j) * 0.5 +
        KarisWeight(a, b, f, g) * 0.125 +
        KarisWeight(b, c, g, h) * 0.125 +
        KarisWeight(f, g, k, l) * 0.125 +
        KarisWeight(g, h, l, m) * 0.125;

    float3 bloom = clamp((s0 + s1 + s2 + s3 + s4) / max(wSum, 1e-5), 0.0, 24.0);
    g_uavTex2D[tid.xy] = float4(bloom, 1.0);
}

// ----------------------------------------------------------------------------
// 4. 13-Tap Jimenez Bloom Downsample (Mips 1..5)
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void BloomDownsampleCS(uint3 tid : SV_DispatchThreadID) {
    uint2 dstDims = g_passDims.zw;
    if (tid.x >= dstDims.x || tid.y >= dstDims.y) return;

    float2 invSrc = 1.0 / float2(max(g_passDims.xy, uint2(1u, 1u)));
    float2 uv = (float2(tid.xy) + 0.5) / float2(dstDims);

    float3 a = g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2(-2.0, -2.0) * invSrc, 0.0).rgb;
    float3 b = g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2( 0.0, -2.0) * invSrc, 0.0).rgb;
    float3 c = g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2( 2.0, -2.0) * invSrc, 0.0).rgb;
    float3 d = g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2(-1.0, -1.0) * invSrc, 0.0).rgb;
    float3 e = g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2( 1.0, -1.0) * invSrc, 0.0).rgb;
    float3 f = g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2(-2.0,  0.0) * invSrc, 0.0).rgb;
    float3 g = g_bloomSrc0.SampleLevel(g_linearClamp, uv, 0.0).rgb;
    float3 h = g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2( 2.0,  0.0) * invSrc, 0.0).rgb;
    float3 i = g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2(-1.0,  1.0) * invSrc, 0.0).rgb;
    float3 j = g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2( 1.0,  1.0) * invSrc, 0.0).rgb;
    float3 k = g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2(-2.0,  2.0) * invSrc, 0.0).rgb;
    float3 l = g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2( 0.0,  2.0) * invSrc, 0.0).rgb;
    float3 m = g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2( 2.0,  2.0) * invSrc, 0.0).rgb;

    float3 res =
        (d + e + i + j) * (0.5 * 0.25) +
        (a + b + f + g) * (0.125 * 0.25) +
        (b + c + g + h) * (0.125 * 0.25) +
        (f + g + k + l) * (0.125 * 0.25) +
        (g + h + l + m) * (0.125 * 0.25);

    g_uavTex2D[tid.xy] = float4(PostSanitize(res, 64.0), 1.0);
}

// ----------------------------------------------------------------------------
// 5. 3x3 Tent Filter Progressive Bloom Upsample
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void BloomUpsampleTentCS(uint3 tid : SV_DispatchThreadID) {
    uint2 dstDims = g_passDims.zw;
    if (tid.x >= dstDims.x || tid.y >= dstDims.y) return;

    float2 invSrc = 1.0 / float2(max(g_passDims.xy, uint2(1u, 1u)));
    float2 uv = (float2(tid.xy) + 0.5) / float2(dstDims);
    float r = max(g_bloomCfg.z, 0.5);
    float2 d = invSrc * r;

    float3 s =
        g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2(-d.x, -d.y), 0.0).rgb * 1.0 +
        g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2( 0.0, -d.y), 0.0).rgb * 2.0 +
        g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2( d.x, -d.y), 0.0).rgb * 1.0 +
        g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2(-d.x,  0.0), 0.0).rgb * 2.0 +
        g_bloomSrc0.SampleLevel(g_linearClamp, uv,                      0.0).rgb * 4.0 +
        g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2( d.x,  0.0), 0.0).rgb * 2.0 +
        g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2(-d.x,  d.y), 0.0).rgb * 1.0 +
        g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2( 0.0,  d.y), 0.0).rgb * 2.0 +
        g_bloomSrc0.SampleLevel(g_linearClamp, uv + float2( d.x,  d.y), 0.0).rgb * 1.0;

    float3 up = s * (1.0 / 16.0);
    float3 base = g_uavTex2D[tid.xy].rgb;
    // Bounded multi-mip tent blend: produces creamy photographic halos around cellar bulbs
    // and doorways across all 6 mips while staying strictly energy-bounded (max gain <= 1.7x).
    float scatter = clamp((g_bloomCfg.w > 0.0) ? g_bloomCfg.w : 0.62, 0.25, 0.72);
    g_uavTex2D[tid.xy] = float4(PostSanitize(base * 0.68 + up * scatter, 24.0), 1.0);
}

// ----------------------------------------------------------------------------
// Filmic Tone Mapping Operators (Exact GPU Counterparts of RtHdriMath.h)
// ----------------------------------------------------------------------------
float3 TonemapAgx(float3 linearRgb, bool punchy) {
    static const float3x3 kAgxInset = float3x3(
        0.842479062253094,  0.0784335999999992, 0.0792237451477643,
        0.0423282422610123, 0.878468636469772,  0.0791661274605434,
        0.0423756549057051, 0.0784336,          0.879142973793104);

    static const float3x3 kAgxOutset = float3x3(
         1.19687900512017,   -0.0980208811401368, -0.0990297440797205,
        -0.0528968517574562,  1.15190312990417,   -0.0989611768448433,
        -0.0529716355144438, -0.0980434501171241,  1.15107367264116);

    const float kMinEv = -12.47393;
    const float kMaxEv = 4.026069;

    float3 v = mul(kAgxInset, max(linearRgb, 0.0));
    v = saturate((log2(max(v, 1e-10)) - kMinEv) / (kMaxEv - kMinEv));

    float3 x2 = v * v;
    float3 x4 = x2 * x2;
    v = +15.5 * x4 * x2
        - 40.14 * x4 * v
        + 31.96 * x4
        - 6.868 * x2 * v
        + 0.4298 * x2
        + 0.1191 * v
        - 0.00232;

    v = max(v, 0.0);

    // Apply Outset BEFORE optional Punchy look so negative off-diagonals never crush shadowed reds into violet.
    v = saturate(mul(kAgxOutset, v));

    if (punchy) {
        float luma0 = PostLuminance(v);
        // Toe-protected Punchy CDL: keeps AgX Base shadow legibility below ~0.06
        // (zero black-crushed shadowed actors) while preserving crisp Punchy midtones/highlights.
        float punchyPow = 1.0 + 0.10 * smoothstep(0.06, 0.30, luma0);
        v = pow(max(v, 0.0), punchyPow);
        float luma = PostLuminance(v);
        float sat = 1.0 + 0.08 * smoothstep(0.06, 0.35, luma);
        v = saturate(luma.xxx + sat * (v - luma.xxx));
    }

    // Exact IEC sRGB EOTF inverse -> DisplayBlitPS / _SRGB RTV round-trips with zero dark-toe crush.
    return PostSrgbToLinear(v);
}

float AcesCompressChannel(float d, float lim, float thr) {
    if (d <= thr) return d;
    float s = (lim - thr) / pow(pow((1.0 - thr) / (lim - thr), -1.2) - 1.0, 1.0 / 1.2);
    float t = (d - thr) / s;
    return thr + s * t / pow(1.0 + pow(t, 1.2), 1.0 / 1.2);
}

float3 TonemapAces(float3 linearRgb) {
    static const float3x3 kRec709ToAp1 = float3x3(
        0.613097, 0.339523, 0.047379,
        0.070194, 0.916354, 0.013452,
        0.020616, 0.109570, 0.869815);
    static const float3x3 kAp1ToRec709 = float3x3(
         1.705051, -0.621792, -0.083259,
        -0.130256,  1.140805, -0.010548,
        -0.024003, -0.128969,  1.152972);
    static const float3x3 kAcesInput = float3x3(
        0.59719, 0.35458, 0.04823,
        0.07600, 0.90834, 0.01566,
        0.02840, 0.13383, 0.83777);
    static const float3x3 kAcesOutput = float3x3(
         1.60475, -0.53108, -0.07367,
        -0.10208,  1.10813, -0.00605,
        -0.00327, -0.07276,  1.07602);

    float3 c = max(linearRgb, 0.0);
    float3 ap1 = mul(kRec709ToAp1, c);
    float ach = max(ap1.x, max(ap1.y, ap1.z));
    if (ach > 1e-6) {
        float dr = AcesCompressChannel((ach - ap1.x) / ach, 1.147, 0.815);
        float dg = AcesCompressChannel((ach - ap1.y) / ach, 1.264, 0.803);
        float db = AcesCompressChannel((ach - ap1.z) / ach, 1.312, 0.880);
        ap1 = float3(ach - dr * ach, ach - dg * ach, ach - db * ach);
        c = max(mul(kAp1ToRec709, ap1), 0.0);
    }

    float3 v = mul(kAcesInput, c);
    float3 a = v * (v + 0.0245786) - 0.000090537;
    float3 b = v * (0.983729 * v + 0.4329510) + 0.238081;
    v = a / b;
    return saturate(mul(kAcesOutput, v));
}

float3 TonemapPbrNeutral(float3 linearRgb) {
    float3 color = max(linearRgb, 0.0);
    const float startCompression = 0.8 - 0.04;
    const float desaturation = 0.15;
    float x = min(color.r, min(color.g, color.b));
    float offset = (x < 0.08) ? (x - 6.25 * x * x) : 0.04;
    color -= offset;
    float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression) return color;
    float d = 1.0 - startCompression;
    float newPeak = 1.0 - d * d / (peak + d - startCompression);
    color *= newPeak / peak;
    float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
    return lerp(color, newPeak.xxx, g);
}

// ----------------------------------------------------------------------------
// 6. Exposure + Bloom + Warm Film Halation + Filmic Tone Mapping + Grade
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void TonemapAndGradeCS(uint3 tid : SV_DispatchThreadID) {
    uint2 dims = g_passDims.zw;
    if (tid.x >= dims.x || tid.y >= dims.y) return;

    float2 uv = (float2(tid.xy) + 0.5) / float2(dims);
    float3 hdr = PostSanitize(g_hdrInput.Load(int3(tid.xy, 0)).rgb, kPostFp16Max);

    float expScale = g_exposureStateIn[0].x;
    if (!isfinite(expScale) || expScale <= 1e-6) expScale = 1.0;

    float3 col = hdr * expScale;

    // 6-mip optical bloom + warm red-orange emulsion halation (pre-tonemap!)
    float bloomMix = clamp(g_hdri.tonemapParams.z, 0.0, 1.0);
    float halationStrength = clamp(g_hdri.tonemapParams.w, 0.0, 1.0);

    if (bloomMix > 1e-4) {
        float3 bloom = PostSanitize(g_bloomSrc0.SampleLevel(g_linearClamp, uv, 0.0).rgb, 24.0);
        col += bloom * bloomMix;
    }
    if (halationStrength > 1e-4) {
        // Creamy 35mm film halation from tight 1/4-res halo (bloomMip1), gated above 0.65 excess
        // so cellar bulbs & bright doorways bloom warmly while dark roof timber eaves stay crisp.
        float3 tightHalo = PostSanitize(g_bloomSrc1.SampleLevel(g_linearClamp, uv, 0.0).rgb, 24.0);
        float3 excessHalo = max(tightHalo - 0.65, 0.0);
        float3 warmScatter = float3(1.0, 0.58, 0.28);
        col += excessHalo * warmScatter * halationStrength;
    }

    // Color & lens: its own exposure and tint, so they never move the sky's or the metered ones.
    col *= max(g_gradeTint.rgb, 0.0);

    // Log-space contrast around 0.18 middle-grey pivot & pre-tonemap saturation
    float contrast = clamp(g_gradeCfg.x, 0.5, 2.0);
    if (abs(contrast - 1.0) > 1e-3) {
        col = 0.18 * pow(max(col / 0.18, 1e-6), contrast);
    }
    float sat = clamp(g_gradeCfg.y, 0.0, 2.0);
    if (abs(sat - 1.0) > 1e-3) {
        float lum = PostLuminance(col);
        col = max(lerp(lum.xxx, col, sat), 0.0);
    }

    // Filmic tone mapping -> linear display-referred [0, 1]
    uint tmOp = asuint(g_hdri.tonemapParams.x);
    float3 displayLinear;
    if (tmOp == RT_TONEMAP_AGX_BASE) {
        displayLinear = TonemapAgx(col, false);
    } else if (tmOp == RT_TONEMAP_ACES) {
        displayLinear = TonemapAces(col);
    } else if (tmOp == RT_TONEMAP_PBR_NEUTRAL) {
        displayLinear = TonemapPbrNeutral(col);
    } else {
        displayLinear = TonemapAgx(col, true);
    }

    // Optional 33^3 artist 3D LUT in display sRGB domain
    uint flags = asuint(g_exposureCfg2.w);
    float lutBlend = saturate(g_gradeCfg.w);
    if ((flags & kPostFlagHas3DLut) != 0u && lutBlend > 1e-4) {
        float3 srgb = PostLinearToSrgb(displayLinear);
        float3 lutCoord = (srgb * 32.0 + 0.5) / 33.0;
        float3 lutSrgb = g_gradeLut3D.SampleLevel(g_linearClamp, lutCoord, 0.0).rgb;
        displayLinear = lerp(displayLinear, PostSrgbToLinear(lutSrgb), lutBlend);
    }

    // Subtle cinematic lens vignette
    float vig = clamp(g_gradeCfg.z, 0.0, 1.0);
    if (vig > 1e-4) {
        float2 p = uv * 2.0 - 1.0;
        float r2 = dot(p, p);
        float vigFactor = saturate(1.0 - vig * 0.35 * r2);
        displayLinear *= vigFactor;
    }

    // Emit post-tonemapped LINEAR [0, 1] into R10G10B10A2_UNORM.
    // D3D11 DisplayBlitPS handles MSAA target writes, FSR <100% RCAS, sRGB encoding & IGN dither.
    g_uavTex2D[tid.xy] = float4(saturate(displayLinear), 1.0);
}
