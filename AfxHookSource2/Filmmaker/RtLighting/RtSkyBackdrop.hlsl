// ============================================================================
// RtSkyBackdrop.hlsl (SM 6.5, -T cs_6_5 -O3, NO -enable-16bit-types)
//
// Sync A Sky Backdrop Pass + Shared HLSL HDRI / CDF / L2 SH9 Sampling Helpers.
//
// Reads CS2 scene depth (g_sceneDepth) and EnvMap_Backdrop (RGBA16F, clamped
// <= 65000). For sky pixels (IsSkyDepth), reconstructs the world view ray,
// transforms by HdriLightingParams::hdriWorldToLocal (0 ms live yaw/tilt/mirror),
// multiplies by skyTintAndExposure, and writes scene-referred linear HDR into
// litOpaqueHdr (RGBA16F) before Sync A completes.
// ============================================================================

#include "RtLightingAbi.h"

static const float kSkyPi = 3.14159265359;
static const float kSkyTwoPi = 6.28318530718;
static const float kSkyFp16SafeMax = 65000.0;

cbuffer FrameParamsCb : register(b0, space0) {
    RtLightingFrameParams g_frame;
};

cbuffer HdriParamsCb : register(b1, space0) {
    HdriLightingParams g_hdri;
};

cbuffer SkyBackdropExtraCb : register(b2, space0) {
    float4 g_skyExtra;       // x = saturation, y = horizonSoftness, z = sun illuminance, w = 1 when the procedural sky is drawn live
    float4 g_skyGround;      // rgb = ground albedo, w = horizon offset
    float4 g_skySunLocal;    // xyz = sun or moon direction in the sky's frame, w = angular radius
    uint4  g_skyCloudDims;   // xy = cloud layer size, z = march steps, w = reserved
    RtCloudParams g_clouds;
};

Texture2D<float>         g_sceneDepth    : register(t0, space0);
Texture2D<float4>        g_envBackdrop   : register(t1, space0);
Texture2D<uint>          g_matMetaNg     : register(t2, space0); // Optional RT_MatMeta_Ng (null SRV -> 0)
Texture2D<float4>        g_gbufDiffuseAo : register(t3, space0); // Optional resolved DiffuseColor(linear)+AO
Texture2D<float4>        g_gbufNormRough : register(t4, space0); // Optional resolved world N.xyz + roughness
Texture2D<float4>        g_gbufEmissive  : register(t5, space0); // Optional resolved linear HDR emissive
StructuredBuffer<float4> g_diffuseSh9    : register(t6, space0); // Sloan 7xfloat4 L2 SH9 sky irradiance

RWTexture2D<float4>      g_litOpaqueHdr  : register(u0, space0);

SamplerState             g_linearWrap    : register(s0, space0);

// Live weather layer of the procedural sky.
Texture3D<float4>        g_cloudShape    : register(t7, space0);
Texture3D<float4>        g_cloudDetail   : register(t8, space0);
Texture2D<float4>        g_skyViewLut    : register(t9, space0);
Texture2D<float4>        g_transLut      : register(t10, space0);
Texture2D<float4>        g_cloudLayer    : register(t11, space0);
RWTexture2D<float4>      g_cloudLayerOut : register(u1, space0);
SamplerState             g_linearClamp   : register(s1, space0);
SamplerState             g_noiseWrap     : register(s2, space0);
#include "RtSkyClouds.hlsli"

// ----------------------------------------------------------------------------
// Shared HDRI / Sky / 2D-CDF / L2-SH9 Utility Functions (Z-up Source 2)
// ----------------------------------------------------------------------------
float2 RtSkyEquirectUvFromDir(float3 d) {
    d = normalize(d);
    float u = frac(atan2(d.y, d.x) / kSkyTwoPi + 0.5);
    float v = acos(clamp(d.z, -1.0, 1.0)) / kSkyPi;
    return float2(u, saturate(v));
}

float3 RtSkyDirFromEquirectUv(float2 uv) {
    float phi = (uv.x - 0.5) * kSkyTwoPi;
    float theta = saturate(uv.y) * kSkyPi;
    float s = sin(theta);
    return float3(s * cos(phi), s * sin(phi), cos(theta));
}

float3 RtSkyTransformWorldToLocal(float3 dirWorld, RtFloat4x4 hdriWorldToLocal) {
    return normalize(mul((float3x3)hdriWorldToLocal, dirWorld));
}

bool RtSkyIsTrueSky2D(float rawDepth, float4 depthParams) {
    if (depthParams.z > 0.5) {
        return rawDepth <= 1e-6;
    }
    return rawDepth >= 1.0 - 1e-6;
}

// Distinguishes CS2's distant 3D skybox geometry (buildings, cranes, mountains, trees)
// rendered in the reserved depth slice outside MainWorld:
//   Forward-Z: MainWorld [0.0, 0.95], Skybox3D [0.95, 1.0), 2D Sky = 1.0
//   Reversed-Z: MainWorld [0.05, 1.0], Skybox3D (0.0, 0.05], 2D Sky = 0.0
bool RtSkyIsSkybox3D(float rawDepth, float4 depthParams, bool isViewmodel, out float sky3dT) {
    sky3dT = 0.0;
    if (isViewmodel || RtSkyIsTrueSky2D(rawDepth, depthParams)) {
        return false;
    }
    if (depthParams.z > 0.5) {
        if (depthParams.x > 1e-4 && rawDepth <= depthParams.x + 1e-6) {
            sky3dT = saturate(1.0 - rawDepth / max(depthParams.x, 1e-4));
            return true;
        }
        return false;
    }
    float farEdge = (depthParams.y > 1e-4) ? (depthParams.x + depthParams.y) : 1.0;
    if (farEdge < 1.0 - 1e-4 && rawDepth >= farEdge - 1e-6) {
        sky3dT = saturate((rawDepth - farEdge) / max(1.0 - farEdge, 1e-4));
        return true;
    }
    return false;
}

bool RtSkyIsDepthSky(float rawDepth, float4 depthParams, bool isViewmodel) {
    if (depthParams.z > 0.5) {
        // CS2 reversed-Z: depth clears to 0.0; world lives in [minDepth, minDepth+span] (e.g. [0.05, 1.0]),
        // viewmodels live in [0.0, 0.1]. Never paint sky over viewmodel pixels!
        if (rawDepth <= 1e-6) return true;
        return !isViewmodel && (rawDepth <= depthParams.x + 1e-6);
    }
    if (rawDepth >= 1.0 - 1e-6) return true;
    float farEdge = (depthParams.y > 1e-4) ? (depthParams.x + depthParams.y) : 1.0;
    return !isViewmodel && (rawDepth >= farEdge - 1e-6);
}

float3 RtSkyBuildViewRay(uint2 px, uint2 dims, RtLightingFrameParams frame) {
    float2 uv = (float2(px) + 0.5) / float2(max(dims, uint2(1u, 1u)));
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);

    bool reversed = frame.depthParams.z > 0.5;
    float zNear = reversed ? 0.99 : 0.01;
    float zFar  = reversed ? 0.01 : 0.99;

    float4 hNear = mul(frame.invViewProj, float4(ndc, zNear, 1.0));
    float4 hFar  = mul(frame.invViewProj, float4(ndc, zFar, 1.0));

    if (abs(hNear.w) > 1e-7 && abs(hFar.w) > 1e-7) {
        float3 pNear = hNear.xyz / hNear.w;
        float3 pFar  = hFar.xyz / hFar.w;
        float3 delta = pFar - pNear;
        float lenSq = dot(delta, delta);
        if (lenSq > 1e-8 && all(isfinite(pNear)) && all(isfinite(delta))) {
            return delta * rsqrt(lenSq);
        }
    }

    // Fallback pinhole basis reconstruction if invViewProj is degenerate.
    float tanHalfY = max(frame.cameraForwardAndFov.w, 0.1);
    float aspect   = max(frame.cameraRightAndAspect.w, 0.1);
    return normalize(
        frame.cameraForwardAndFov.xyz +
        frame.cameraRightAndAspect.xyz * (ndc.x * tanHalfY * aspect) +
        frame.cameraUpAndNear.xyz * (ndc.y * tanHalfY));
}

// 2D Marginal + Conditional CDF Importance Sampler for RTGI & Glossy Specular Misses.
//   condCdf: R32F Texture2D of size (cdfDims.x, cdfDims.y), normalized inclusive scan per row.
//   margCdf: R32F Buffer of length (cdfDims.y + 1), [0..H-1] normalized inclusive scan, [H] = totalWeight.
void RtSkySampleEnvCdf2D(
    Texture2D<float> condCdf,
    Buffer<float> margCdf,
    uint2 cdfDims,
    float2 xi,
    out float3 dirLocal,
    out float2 uv,
    out float pdfOmega)
{
    uint w = max(cdfDims.x, 1u);
    uint h = max(cdfDims.y, 1u);
    float u1 = clamp(xi.x, 1e-6, 0.999999);
    float u2 = clamp(xi.y, 1e-6, 0.999999);

    // Binary search marginal CDF for row y in [0, h-1].
    uint lo = 0u;
    uint hi = h - 1u;
    [loop]
    while (lo < hi) {
        uint mid = (lo + hi) >> 1u;
        if (margCdf[mid] < u2) lo = mid + 1u;
        else hi = mid;
    }
    uint y = lo;
    float prevM = (y > 0u) ? margCdf[y - 1u] : 0.0;
    float pRow = max(margCdf[y] - prevM, 1e-8);
    float dy = saturate((u2 - prevM) / pRow);

    // Binary search conditional CDF row y for column x in [0, w-1].
    lo = 0u;
    hi = w - 1u;
    [loop]
    while (lo < hi) {
        uint mid = (lo + hi) >> 1u;
        if (condCdf.Load(int3(mid, y, 0)) < u1) lo = mid + 1u;
        else hi = mid;
    }
    uint x = lo;
    float prevC = (x > 0u) ? condCdf.Load(int3(x - 1u, y, 0)) : 0.0;
    float pCol = max(condCdf.Load(int3(x, y, 0)) - prevC, 1e-8);
    float dx = saturate((u1 - prevC) / pCol);

    uv = float2((float(x) + dx) / float(w), (float(y) + dy) / float(h));
    dirLocal = RtSkyDirFromEquirectUv(uv);

    float theta = saturate(uv.y) * kSkyPi;
    float sinT = max(sin(theta), 1e-5);
    float pUv = (pRow * pCol) * float(w * h);
    pdfOmega = pUv / (kSkyTwoPi * kSkyPi * sinT);
}

// Exact O(1) solid-angle PDF matching RtSkySampleEnvCdf2D (for MIS with BRDF sampling).
float RtSkyEvalEnvPdf2D(
    Texture2D<float> condCdf,
    Buffer<float> margCdf,
    uint2 cdfDims,
    float3 dirLocal)
{
    uint w = max(cdfDims.x, 1u);
    uint h = max(cdfDims.y, 1u);
    float2 uv = RtSkyEquirectUvFromDir(dirLocal);
    uint x = min(uint(uv.x * float(w)), w - 1u);
    uint y = min(uint(uv.y * float(h)), h - 1u);

    float prevM = (y > 0u) ? margCdf[y - 1u] : 0.0;
    float pRow = max(margCdf[y] - prevM, 1e-8);
    float prevC = (x > 0u) ? condCdf.Load(int3(x - 1u, y, 0)) : 0.0;
    float pCol = max(condCdf.Load(int3(x, y, 0)) - prevC, 1e-8);

    float theta = (float(y) + 0.5) / float(h) * kSkyPi;
    float sinT = max(sin(theta), 1e-5);
    float pUv = (pRow * pCol) * float(w * h);
    return pUv / (kSkyTwoPi * kSkyPi * sinT);
}

// Sloan 7xfloat4 L2 Cosine-Convolved Diffuse SH9 evaluation.
float3 RtSkyEvalDiffuseSh9(StructuredBuffer<float4> shBuf, float3 nLocal) {
    float3 n = normalize(nLocal);
    float4 n1 = float4(n, 1.0);
    float4 vB = float4(n.x * n.y, n.y * n.z, n.z * n.z, n.z * n.x);
    float  vC = n.x * n.x - n.y * n.y;
    float3 res;
    res.x = dot(shBuf[0], n1) + dot(shBuf[3], vB) + shBuf[6].x * vC;
    res.y = dot(shBuf[1], n1) + dot(shBuf[4], vB) + shBuf[6].y * vC;
    res.z = dot(shBuf[2], n1) + dot(shBuf[5], vB) + shBuf[6].z * vC;
    return max(res, 0.0);
}

float3 RtSkyApplyTintAndSaturation(float3 col, float3 tint, float exposureScale, float saturation) {
    col *= tint * exposureScale;
    float lum = dot(col, float3(0.2126, 0.7152, 0.0722));
    col = max(lerp(lum.xxx, col, max(saturation, 0.0)), 0.0);
    float3 safe = float3(
        isfinite(col.x) ? clamp(col.x, 0.0, kSkyFp16SafeMax) : 0.0,
        isfinite(col.y) ? clamp(col.y, 0.0, kSkyFp16SafeMax) : 0.0,
        isfinite(col.z) ? clamp(col.z, 0.0, kSkyFp16SafeMax) : 0.0);
    return safe;
}

// ----------------------------------------------------------------------------
// Live weather: half-resolution cumulus, marched every frame so the clouds move with the wind.
// rgb = light the cumulus adds, a = how much of the sky behind still shows.
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void CloudLayerCS(uint3 id : SV_DispatchThreadID) {
    uint2 dims = g_skyCloudDims.xy;
    if (id.x >= dims.x || id.y >= dims.y) return;
    float4 result = float4(0.0, 0.0, 0.0, 1.0);

    // March only where the sky shows within reach of this texel (indoors this costs almost nothing).
    float2 invFull = 1.0 / float2(g_frame.renderDims.xy);
    bool sky = false;
    for (int y = -1; y <= 3 && !sky; y += 2) {
        for (int x = -1; x <= 3 && !sky; x += 2) {
            float4 d = g_sceneDepth.GatherRed(g_linearClamp, float2(int2(id.xy) * 2 + int2(x, y)) * invFull);
            sky = RtSkyIsTrueSky2D(d.x, g_frame.depthParams) || RtSkyIsTrueSky2D(d.y, g_frame.depthParams) ||
                  RtSkyIsTrueSky2D(d.z, g_frame.depthParams) || RtSkyIsTrueSky2D(d.w, g_frame.depthParams);
        }
    }
    if (sky) {
        uint2 fullPx = min(id.xy * 2u + 1u, g_frame.renderDims.xy - 1u);
        float3 rd = RtSkyTransformWorldToLocal(RtSkyBuildViewRay(fullPx, g_frame.renderDims.xy, g_frame),
                                               g_hdri.hdriWorldToLocal);
        CloudLighting L = CloudLightingFor(g_skySunLocal.xyz, g_skyExtra.z, saturate(g_clouds.shape.w), g_skyGround.rgb);
        // Interleaved gradient noise on the screen grid hides step bands and holds still over time.
        float jitter = 0.5 + 0.6 * (frac(52.9829189 * frac(dot(float2(id.xy), float2(0.06711056, 0.00583715)))) - 0.5);
        result = CloudMarchCumulus(rd, g_clouds, L, g_skyCloudDims.z, jitter);
    }
    result.rgb = float3(isfinite(result.r) ? min(result.r, kSkyFp16SafeMax) : 0.0,
                        isfinite(result.g) ? min(result.g, kSkyFp16SafeMax) : 0.0,
                        isfinite(result.b) ? min(result.b, kSkyFp16SafeMax) : 0.0);
    result.a = isfinite(result.a) ? saturate(result.a) : 1.0;
    g_cloudLayerOut[id.xy] = result;
}

// The procedural sky as it is this frame: clear atmosphere, moon and stars, wisps and contrails,
// the cumulus layer, then the sun through whatever covers it. Below the horizon the bake's ground
// bounce takes over.
float3 RtSkyComposeLive(float3 ld, uint2 px, uint2 dims, float3 baked) {
    float soft = max(g_skyExtra.y, 0.01);
    float hBlend = smoothstep(-soft, soft, ld.z - g_skyGround.w);
    if (hBlend <= 0.0) return baked;

    float3 sunDir = g_skySunLocal.xyz;
    float storm = saturate(g_clouds.shape.w);
    float moonKey = saturate(g_clouds.night.w);
    float footAngle = 2.0 * max(g_frame.cameraForwardAndFov.w, 0.1) / float(max(dims.y, 1u));

    float3 sky = CloudGradeSky(CloudSkyView(ld), ld, sunDir, storm, g_skyExtra.z, moonKey);
    if (g_clouds.night.y > 0.01) {
        float moonCover = 0.0;
        float3 moon = CloudMoonDisc(ld, g_clouds, moonCover);
        sky += (moon + CloudStars(ld, footAngle, g_clouds) * (1.0 - moonCover)) * g_clouds.night.y;
    }
    CloudLighting L = CloudLightingFor(sunDir, g_skyExtra.z, storm, g_skyGround.rgb);
    float thinAlpha = 0.0;
    sky = CloudThinLayers(sky, ld, footAngle, g_clouds, L, thinAlpha);
    float4 cumulus = g_cloudLayer.SampleLevel(g_linearClamp, (float2(px) + 0.5) / float2(dims), 0.0);
    sky = sky * cumulus.a + cumulus.rgb;
    if (moonKey < 0.5) {
        float through = cumulus.a * (1.0 - thinAlpha * 0.5);
        sky += CloudSunDisc(ld, sunDir, g_skySunLocal.w, g_skyExtra.z, storm, through);
    }
    return lerp(baked, sky, hBlend);
}

// ----------------------------------------------------------------------------
// Sync A Sky Backdrop Compute Pass
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void SkyBackdropCS(uint3 id : SV_DispatchThreadID) {
    uint2 dims = g_frame.renderDims.xy;
    if (id.x >= dims.x || id.y >= dims.y) {
        return;
    }

    float rawDepth = g_sceneDepth.Load(int3(id.xy, 0));
    uint matMeta = g_matMetaNg.Load(int3(id.xy, 0));
    bool isViewmodel = (matMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;
    bool isTrueSky = RtSkyIsTrueSky2D(rawDepth, g_frame.depthParams);
    float sky3dT = 0.0;
    bool isSky3d = !isTrueSky && RtSkyIsSkybox3D(rawDepth, g_frame.depthParams, isViewmodel, sky3dT);
    if (!isTrueSky && !isSky3d) {
        return;
    }

    float3 rdWorld = RtSkyBuildViewRay(id.xy, dims, g_frame);
    float3 rdLocal = RtSkyTransformWorldToLocal(rdWorld, g_hdri.hdriWorldToLocal);
    float2 skyUv = RtSkyEquirectUvFromDir(rdLocal);

    float3 skyRad = g_envBackdrop.SampleLevel(g_linearWrap, skyUv, 0.0).rgb;
    if (isTrueSky && g_skyExtra.w > 0.5) {
        skyRad = RtSkyComposeLive(rdLocal, id.xy, dims, skyRad);
    }
    float sat = (g_skyExtra.x > 0.0) ? g_skyExtra.x : 1.0;
    float3 finalSky = RtSkyApplyTintAndSaturation(
        skyRad,
        g_hdri.skyTintAndExposure.rgb,
        g_hdri.skyTintAndExposure.a,
        sat);

    if (isSky3d) {
        float4 diffAo = g_gbufDiffuseAo.Load(int3(id.xy, 0));
        float4 normRough = g_gbufNormRough.Load(int3(id.xy, 0));
        float3 emissive = max(g_gbufEmissive.Load(int3(id.xy, 0)).rgb, 0.0);
        float3 albedo = max(diffAo.rgb, 0.0);
        float ao = saturate(diffAo.a);

        // Relight 3D skybox geometry (buildings, cranes, mountains, trees) with our live HDRI/Hillaire
        // sun + L2 SH9 sky ambient + horizon aerial perspective (0.00 ms extra rays!).
        // If G-Buffer wasn't provided or the pixel wrote empty albedo+emissive, fall back to 2D sky.
        if (dot(albedo + emissive, float3(1.0, 1.0, 1.0)) > 1e-4) {
            float nLenSq = dot(normRough.xyz, normRough.xyz);
            float3 nWorld = (nLenSq > 1e-4) ? (normRough.xyz * rsqrt(nLenSq)) : float3(0.0, 0.0, 1.0);
            float3 nLocal = RtSkyTransformWorldToLocal(nWorld, g_hdri.hdriWorldToLocal);

            float3 sunDir = normalize(g_hdri.sunDirAndRadius.xyz);
            float sunHorizon = smoothstep(-0.02, 0.08, sunDir.z);
            float ndl = saturate(dot(nWorld, sunDir));
            float sunVis = saturate(ao * 0.80 + 0.20) * sunHorizon;

            // Add gentle backlit leaf translucency on 3D skybox foliage (e.g. de_cache distant poplars)
            bool isFoliage = (matMeta & RT_GBUF_FLAG_FOLIAGE) != 0u;
            float backTrans = isFoliage ? (saturate(dot(-nWorld, sunDir)) * 0.35) : 0.0;

            float3 sunIrr = g_hdri.sunColorAndSolidAngle.rgb * (ndl + backTrans) * sunVis;
            float3 skyIrr = RtSkyEvalDiffuseSh9(g_diffuseSh9, nLocal)
                          * g_hdri.skyTintAndExposure.rgb
                          * g_hdri.skyTintAndExposure.a;
            float3 lit3d = (albedo * (1.0 / kSkyPi)) * (sunIrr + skyIrr * lerp(0.45, 1.0, ao));

            // Subtle distant GGX specular glint so towers, cranes & glass silhouettes read naturally
            float3 viewDir = -rdWorld;
            float3 hVec = sunDir + viewDir;
            float hLenSq = dot(hVec, hVec);
            if (hLenSq > 1e-6 && ndl > 1e-4) {
                float3 H = hVec * rsqrt(hLenSq);
                float ndh = saturate(dot(nWorld, H));
                float ndv = max(saturate(dot(nWorld, viewDir)), 0.05);
                float r = clamp(normRough.w, 0.30, 1.0);
                float a2 = (r * r) * (r * r);
                float dDen = ndh * ndh * (a2 - 1.0) + 1.0;
                float D = a2 / max(kSkyPi * dDen * dDen, 1e-4);
                float spec = min(D * 0.04 / max(4.0 * ndv, 0.2), 1.5);
                lit3d += g_hdri.sunColorAndSolidAngle.rgb * (spec * ndl * sunVis);
            }

            lit3d += emissive;

            // Cloud-free atmospheric Rayleigh/Mie aerial perspective (#435):
            // Use smooth L2 SH9 horizon irradiance + gentle forward sun Mie glow instead of
            // sampling g_envBackdrop so clouds NEVER bleed in front of 3D skybox buildings/trees!
            float3 horizDirWorld = normalize(float3(rdWorld.x, rdWorld.y, max(rdWorld.z, 0.08)));
            float3 horizDirLocal = RtSkyTransformWorldToLocal(horizDirWorld, g_hdri.hdriWorldToLocal);
            float3 rayleighHaze = (RtSkyEvalDiffuseSh9(g_diffuseSh9, horizDirLocal) * (1.0 / kSkyPi))
                                * g_hdri.skyTintAndExposure.rgb
                                * g_hdri.skyTintAndExposure.a;
            float cosSunView = saturate(dot(rdWorld, sunDir));
            float mieGlow = pow(cosSunView, 6.0) * (0.10 / kSkyPi) * sunHorizon;
            float3 hazeSky = rayleighHaze + g_hdri.sunColorAndSolidAngle.rgb * mieGlow;

            // Calibrated for CS2's hyperbolic [0.95, 1.0) 3D skybox depth compression so nearby
            // cranes/trees stay crisp (~6-11% haze) and farthest horizon buildings stay readable (~18-22%).
            float horizonBand = 1.0 - smoothstep(0.0, 0.35, saturate(rdWorld.z));
            float hazeDist = smoothstep(0.65, 0.995, sky3dT);
            float hazeAmt = lerp(0.05, 0.22, hazeDist * hazeDist) * lerp(0.50, 1.0, horizonBand);
            finalSky = lerp(lit3d, hazeSky, saturate(hazeAmt));
        }
    }

    float3 safeOut = float3(
        isfinite(finalSky.x) ? clamp(finalSky.x, 0.0, kSkyFp16SafeMax) : 0.0,
        isfinite(finalSky.y) ? clamp(finalSky.y, 0.0, kSkyFp16SafeMax) : 0.0,
        isfinite(finalSky.z) ? clamp(finalSky.z, 0.0, kSkyFp16SafeMax) : 0.0);
    g_litOpaqueHdr[id.xy] = float4(safeOut, 1.0);
}
