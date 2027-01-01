// ============================================================================
// RtHdriCompute.hlsl (SM 6.5, -T cs_6_5 -O3, NO -enable-16bit-types)
//
// GPU Compute Pipeline for:
//   1. Hillaire 2020 Physical Sky LUTs (Rayleigh + Mie + Ozone Chappuis +
//      Multi-Scattering + Dramatic Asymmetric Golden-Hour Cloud Layer)
//   2. FP32 Solar-Disc Downsample, Peak/Sky90 Reduction, Lobe Integration,
//      and Energy-Conserving Sun Subtraction BEFORE FP16 Quantization
//      (EnvMap_Backdrop <= 65000, EnvMap_Lighting <= 4096)
//   3. 2D Marginal + Conditional CDF Importance Sampling Table (512x256)
//   4. 256x256x6 7-Mip Prefiltered GGX Specular Cubemap + Split-Sum BRDF LUT
//   5. Cosine-Convolved Diffuse L2 Spherical Harmonics (Sloan 7xfloat4)
//   6. 32x32x32 Aerial Perspective Frustum LUT (for Froxel Volumetrics)
// ============================================================================

#include "RtLightingAbi.h"

static const float kPi = 3.14159265359;
static const float kTwoPi = 6.28318530718;
static const float kFp16SafeMax = 65000.0;
static const float kLightingEnvMax = 4096.0;

// Hillaire 2020 Earth Atmosphere Parameters (kilometers)
static const float kPlanetRadiusKm = 6360.0;
static const float kAtmoRadiusKm = 6460.0;
static const float kEyeAltitudeKm = 0.20;
static const float3 kRayleighScat = float3(5.802e-3, 13.558e-3, 33.1e-3);
static const float kRayleighScaleH = 8.0;
static const float kMieScatBase = 3.996e-3;
static const float kMieExtBase = 4.40e-3;
static const float kMieScaleH = 1.2;
static const float kMieG = 0.72;
static const float3 kOzoneAbsBase = float3(0.650e-3, 1.881e-3, 0.085e-3); // Chappuis band
static const float3 kGroundAlbedoEarth = float3(0.22, 0.20, 0.18);

cbuffer HdriComputeCB : register(b0) {
    float4 sunDirAndElev;       // xyz = procedural sun dir (Z-up), w = sun angular half-angle (rad)
    float4 atmoParams;          // x = turbidity (Mie scale), y = ozoneScale, z = sun or moon illuminance, w = reserved
    float4 horizonParams;       // x = horizonOffset, y = horizonSoftness, z = domeRadius, w = asfloat(groundMode)
    float4 groundColorAndFlags; // rgb = groundAlbedo, w = asfloat(flags: bit0=autoExtractSun)
    uint4  srcDstDims;          // x = srcW, y = srcH, z = dstW, w = dstH
    uint4  passParams;          // x = mip/slice index, y = mipCount, z = cubeFaceSize, w = reserved
    RtFloat4x4 invViewProj;     // for AerialPerspectiveLUT frustum unprojection
    float4 cameraAndFar;        // xyz = cameraPos, w = aerialFarDist
    RtCloudParams g_clouds;     // weather layer (RtSkyClouds.hlsli)
};

// Inputs
Texture2D<float4> g_rawFp32       : register(t0); // Transient RGBA32F raw HDRI
Texture2D<float4> g_workFp32      : register(t1); // Transient 512x256 RGBA32F downsampled HDRI
Texture2D<float4> g_transLut      : register(t2); // 256x64 Transmittance LUT
Texture2D<float4> g_multiScatLut  : register(t3); // 32x32 Multi-Scattering LUT
Texture2D<float4> g_skyViewLut    : register(t4); // 256x128 Sky-View LUT
Texture2D<float4> g_lightingEnv   : register(t5); // 1024x512 RGBA16F sun-subtracted lighting env
StructuredBuffer<float4> g_sunBuf : register(t6); // [0]=dirLocal+rad, [1]=illum+solidAngle, [2]=bg+conf, [3]=peak+sky90+thresh+meanLum
Buffer<float> g_rowSumsIn         : register(t7); // 256 row sums for marginal scan

// Outputs (aliased per dispatch via root descriptor table)
RWTexture2D<float4>      g_uavTex2D0   : register(u0);
RWTexture2D<float4>      g_uavTex2D1   : register(u1);
RWTexture2D<float>       g_uavR32F     : register(u2);
RWTexture2DArray<float4> g_uavCubeFace : register(u3);
RWTexture3D<float4>      g_uavTex3D    : register(u4);
RWStructuredBuffer<float4> g_uavStruct : register(u5);
RWBuffer<float>          g_uavRowSums  : register(u6);
RWBuffer<uint>           g_uavHist     : register(u7);

SamplerState g_linearWrap  : register(s0);
SamplerState g_linearClamp : register(s1);

// Weather layer: cumulus, cirrus, contrails, moon and stars.
Texture3D<float4> g_cloudShape  : register(t8);
Texture3D<float4> g_cloudDetail : register(t9);
SamplerState g_noiseWrap : register(s2);
#include "RtSkyClouds.hlsli"

// ----------------------------------------------------------------------------
// Shared Math Helpers
// ----------------------------------------------------------------------------
float3 SanitizeFp32(float3 c, float cap) {
    float3 r = float3(
        isfinite(c.x) ? clamp(c.x, 0.0, cap) : 0.0,
        isfinite(c.y) ? clamp(c.y, 0.0, cap) : 0.0,
        isfinite(c.z) ? clamp(c.z, 0.0, cap) : 0.0);
    return r;
}

float Luminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float2 DirToEquirectUv(float3 d) {
    d = normalize(d);
    float u = frac(atan2(d.y, d.x) / kTwoPi + 0.5);
    float v = acos(clamp(d.z, -1.0, 1.0)) / kPi;
    return float2(u, saturate(v));
}

float3 EquirectUvToDir(float2 uv) {
    float phi = (uv.x - 0.5) * kTwoPi;
    float theta = saturate(uv.y) * kPi;
    float s = sin(theta);
    return float3(s * cos(phi), s * sin(phi), cos(theta));
}

float2 RaySphereIntersect(float3 ro, float3 rd, float radius) {
    float b = dot(ro, rd);
    float c = dot(ro, ro) - radius * radius;
    float disc = b * b - c;
    if (disc < 0.0) return float2(1e9, -1e9);
    float s = sqrt(disc);
    return float2(-b - s, -b + s);
}

void GetAtmosphereMedia(float altKm, float turbidity, float ozoneScale,
                        out float3 rayleighScat, out float mieScat, out float3 extinction) {
    float h = max(altKm, 0.0);
    float dR = exp(-h / kRayleighScaleH);
    float dM = exp(-h / kMieScaleH);
    float dO = max(0.0, 1.0 - abs(h - 25.0) / 15.0) * ozoneScale;
    rayleighScat = kRayleighScat * dR;
    mieScat = kMieScatBase * turbidity * dM;
    float mieExt = kMieExtBase * turbidity * dM;
    float3 ozoneExt = kOzoneAbsBase * dO;
    extinction = rayleighScat + mieExt.xxx + ozoneExt;
}

float RayleighPhase(float cosTheta) {
    return (3.0 / (16.0 * kPi)) * (1.0 + cosTheta * cosTheta);
}

float CornetteShanksMiePhase(float cosTheta, float g) {
    float g2 = g * g;
    float num = 3.0 * (1.0 - g2) * (1.0 + cosTheta * cosTheta);
    float den = (8.0 * kPi) * (2.0 + g2) * pow(max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4), 1.5);
    return num / den;
}

float3 SampleTransmittance(float rKm, float cosZenith) {
    return g_transLut.SampleLevel(g_linearClamp, TransmittanceUvFromAltitudeCos(rKm, cosZenith), 0).rgb;
}

float3 SampleMultiScattering(float altKm, float cosSun) {
    float2 uv = float2(saturate(cosSun * 0.5 + 0.5), saturate(altKm / (kAtmoRadiusKm - kPlanetRadiusKm)));
    return g_multiScatLut.SampleLevel(g_linearClamp, uv, 0).rgb;
}

// ============================================================================
// 1. Hillaire 2020 Transmittance LUT (256 x 64)
// ============================================================================
[numthreads(8, 8, 1)]
void HillaireTransmittanceCS(uint3 id : SV_DispatchThreadID) {
    uint2 dims = srcDstDims.zw;
    if (id.x >= dims.x || id.y >= dims.y) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(dims);

    float H = sqrt(kAtmoRadiusKm * kAtmoRadiusKm - kPlanetRadiusKm * kPlanetRadiusKm);
    float rho = H * uv.y;
    float r = sqrt(rho * rho + kPlanetRadiusKm * kPlanetRadiusKm);
    float dMin = kAtmoRadiusKm - r;
    float dMax = rho + H;
    float d = lerp(dMin, dMax, uv.x);
    float cosZ = (d < 1e-4) ? 1.0 : clamp((H * H - rho * rho - d * d) / (2.0 * r * d), -1.0, 1.0);
    float sinZ = sqrt(max(0.0, 1.0 - cosZ * cosZ));

    float3 ro = float3(0.0, 0.0, r);
    float3 rd = float3(sinZ, 0.0, cosZ);

    const uint kSteps = 40u;
    float dt = d / float(kSteps);
    float3 od = 0.0;
    [loop]
    for (uint i = 0u; i < kSteps; ++i) {
        float3 p = ro + rd * ((float(i) + 0.5) * dt);
        float alt = length(p) - kPlanetRadiusKm;
        float3 scatR, ext;
        float scatM;
        GetAtmosphereMedia(alt, atmoParams.x, atmoParams.y, scatR, scatM, ext);
        od += ext * dt;
    }
    g_uavTex2D0[id.xy] = float4(exp(-od), 1.0);
}

// ============================================================================
// 2. Hillaire 2020 Multi-Scattering LUT (32 x 32)
// ============================================================================
[numthreads(8, 8, 1)]
void HillaireMultiScatterCS(uint3 id : SV_DispatchThreadID) {
    uint2 dims = srcDstDims.zw;
    if (id.x >= dims.x || id.y >= dims.y) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(dims);

    float cosSun = uv.x * 2.0 - 1.0;
    float altKm = uv.y * (kAtmoRadiusKm - kPlanetRadiusKm);
    float r = kPlanetRadiusKm + clamp(altKm, 0.01, kAtmoRadiusKm - kPlanetRadiusKm - 0.01);
    float3 sunDir = float3(sqrt(max(0.0, 1.0 - cosSun * cosSun)), 0.0, cosSun);
    float3 ro = float3(0.0, 0.0, r);

    const uint kDirs = 32u;
    const uint kSteps = 16u;
    float3 lumTotal = 0.0;
    float3 fmsTotal = 0.0;

    [loop]
    for (uint s = 0u; s < kDirs; ++s) {
        // Fibonacci sphere direction
        float z = 1.0 - 2.0 * (float(s) + 0.5) / float(kDirs);
        float rad = sqrt(max(0.0, 1.0 - z * z));
        float phi = float(s) * 2.399963229728653;
        float3 rd = float3(rad * cos(phi), rad * sin(phi), z);

        float2 hitAtmo = RaySphereIntersect(ro, rd, kAtmoRadiusKm);
        float2 hitGround = RaySphereIntersect(ro, rd, kPlanetRadiusKm);
        float tMax = hitAtmo.y;
        bool hitEarth = (hitGround.x > 0.0 && hitGround.x < tMax);
        if (hitEarth) tMax = hitGround.x;

        float dt = max(tMax, 0.0) / float(kSteps);
        float3 trans = 1.0;
        float3 lum = 0.0;
        float3 fms = 0.0;
        float isoPhase = 1.0 / (4.0 * kPi);

        [loop]
        for (uint i = 0u; i < kSteps; ++i) {
            float3 p = ro + rd * ((float(i) + 0.5) * dt);
            float pr = length(p);
            float3 up = p / max(pr, 1e-4);
            float3 scatR, ext;
            float scatM;
            GetAtmosphereMedia(pr - kPlanetRadiusKm, atmoParams.x, atmoParams.y, scatR, scatM, ext);
            float3 scat = scatR + scatM.xxx;
            float3 stepTrans = exp(-ext * dt);

            float2 earthShadow = RaySphereIntersect(p, sunDir, kPlanetRadiusKm);
            float sunVis = (earthShadow.x > 0.0) ? 0.0 : 1.0;
            float3 sunTrans = SampleTransmittance(pr, dot(up, sunDir)) * sunVis;

            float3 sInt = (scat - scat * stepTrans) / max(ext, 1e-6);
            lum += trans * sInt * sunTrans * isoPhase;
            fms += trans * sInt * isoPhase;
            trans *= stepTrans;
        }
        if (hitEarth) {
            float3 gp = ro + rd * tMax;
            float3 gUp = normalize(gp);
            float ndotl = saturate(dot(gUp, sunDir));
            float3 sunT = SampleTransmittance(kPlanetRadiusKm + 0.01, ndotl);
            lum += trans * (kGroundAlbedoEarth / kPi) * ndotl * sunT;
        }
        lumTotal += lum * (4.0 * kPi / float(kDirs));
        fmsTotal += fms * (4.0 * kPi / float(kDirs));
    }

    float3 psiMs = lumTotal / max(1.0 - fmsTotal, 0.05);
    g_uavTex2D0[id.xy] = float4(SanitizeFp32(psiMs, 100.0), 1.0);
}

// ============================================================================
// 3. Hillaire 2020 Sky-View LUT (256 x 128, non-linear horizon latitude)
// ============================================================================
float3 IntegrateHillaireSky(float3 rd, float3 sunDir, float turbidity, float ozoneScale, float sunScale) {
    float r = kPlanetRadiusKm + kEyeAltitudeKm;
    float3 ro = float3(0.0, 0.0, r);
    float2 hitAtmo = RaySphereIntersect(ro, rd, kAtmoRadiusKm);
    float2 hitGround = RaySphereIntersect(ro, rd, kPlanetRadiusKm);
    float tMax = hitAtmo.y;
    if (hitGround.x > 0.0) tMax = min(tMax, hitGround.x);
    if (tMax <= 0.0) return 0.0;

    float cosTheta = dot(rd, sunDir);
    float phaseR = RayleighPhase(cosTheta);
    float phaseM = CornetteShanksMiePhase(cosTheta, kMieG);

    const uint kSteps = 24u;
    float3 trans = 1.0;
    float3 lum = 0.0;
    float prevT = 0.0;
    [loop]
    for (uint i = 0u; i < kSteps; ++i) {
        float u = (float(i) + 1.0) / float(kSteps);
        float nextT = tMax * u * u; // quadratic distribution concentrates detail near horizon
        float midT = 0.5 * (prevT + nextT);
        float dt = nextT - prevT;
        prevT = nextT;

        float3 p = ro + rd * midT;
        float pr = length(p);
        float3 up = p / max(pr, 1e-4);
        float alt = pr - kPlanetRadiusKm;

        float3 scatR, ext;
        float scatM;
        GetAtmosphereMedia(alt, turbidity, ozoneScale, scatR, scatM, ext);
        float3 stepTrans = exp(-ext * dt);

        float2 shadow = RaySphereIntersect(p, sunDir, kPlanetRadiusKm);
        float sunVis = (shadow.x > 0.0) ? 0.0 : 1.0;
        float cosSun = dot(up, sunDir);
        float3 sunT = SampleTransmittance(pr, cosSun) * sunVis;
        float3 ms = SampleMultiScattering(alt, cosSun);

        float3 singleScat = sunT * (scatR * phaseR + scatM.xxx * (phaseM * 0.82 + 0.18 / (4.0 * kPi)));
        float3 multiScat = ms * (scatR + scatM.xxx * 1.35);
        float3 sInt = (singleScat + multiScat) * (1.0 - stepTrans) / max(ext, 1e-6);
        lum += trans * sInt;
        trans *= stepTrans;
    }

    // Subtle night airglow floor when sun is well below horizon
    float nightWeight = 1.0 - smoothstep(-0.18, 0.05, sunDir.z);
    float3 nightFloor = lerp(float3(0.008, 0.011, 0.025), float3(0.0015, 0.0025, 0.009), pow(saturate(rd.z), 0.4));
    return max(lum * sunScale + nightFloor * nightWeight, 0.0);
}

// Graded sky with wisps, contrails and cumulus, as the bake stores it for reflections and light.
float3 ComposeBakedSky(float3 rd, float3 sunDir, float footAngle, float jitter, out float cloudAlpha) {
    float storm = saturate(g_clouds.shape.w);
    float moonKey = saturate(g_clouds.night.w);
    float3 sky = CloudGradeSky(CloudSkyView(rd), rd, sunDir, storm, atmoParams.z, moonKey);
    CloudLighting L = CloudLightingFor(sunDir, atmoParams.z, storm, groundColorAndFlags.rgb);
    float thinAlpha = 0.0;
    sky = CloudThinLayers(sky, rd, footAngle, g_clouds, L, thinAlpha);
    float4 cumulus = CloudMarchCumulus(rd, g_clouds, L, 56u, jitter);
    cloudAlpha = saturate(1.0 - cumulus.a * (1.0 - thinAlpha * 0.5));
    return sky * cumulus.a + cumulus.rgb;
}

[numthreads(8, 8, 1)]
void HillaireSkyViewCS(uint3 id : SV_DispatchThreadID) {
    uint2 dims = srcDstDims.zw;
    if (id.x >= dims.x || id.y >= dims.y) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(dims);

    // Non-linear latitude concentrates resolution tightly around the horizon.
    float v = uv.y;
    float lat;
    if (v < 0.5) {
        float t = 1.0 - 2.0 * v;
        lat = -t * t * (0.5 * kPi);
    } else {
        float t = 2.0 * v - 1.0;
        lat = t * t * (0.5 * kPi);
    }
    float az = (uv.x - 0.5) * kTwoPi;
    float cl = cos(lat);
    float3 rd = float3(cl * cos(az), cl * sin(az), sin(lat));
    float3 sunDir = normalize(sunDirAndElev.xyz);

    // Store crisp atmospheric Hillaire sky in SkyViewLUT; clouds are drawn over it, live in the
    // backdrop and baked into the environment map by HillaireBakeEquirectCS.
    float3 sky = IntegrateHillaireSky(rd, sunDir, atmoParams.x, atmoParams.y, atmoParams.z);
    // With the moon as key light the atmosphere is moonlit; keep the deep-blue airglow floor too.
    if (g_clouds.night.w > 0.5) {
        sky += lerp(float3(0.006, 0.009, 0.020), float3(0.0012, 0.0022, 0.008), pow(saturate(rd.z), 0.4));
    }
    g_uavTex2D0[id.xy] = float4(SanitizeFp32(sky, kLightingEnvMax), 1.0);
}

// ============================================================================
// 4. Bake Procedural Sky-View LUT into EnvMap_Lighting (u0) & EnvMap_Backdrop (u1)
// ============================================================================
[numthreads(8, 8, 1)]
void HillaireBakeEquirectCS(uint3 id : SV_DispatchThreadID) {
    uint2 dims = srcDstDims.zw;
    if (id.x >= dims.x || id.y >= dims.y) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(dims);
    float3 rd = EquirectUvToDir(uv);
    float3 sunDir = normalize(sunDirAndElev.xyz);

    float footAngle = kPi / float(dims.y);
    float jitter = frac(52.9829189 * frac(dot(float2(id.xy), float2(0.06711056, 0.00583715))));
    float cloudAlpha = 0.0;
    float3 sky = ComposeBakedSky(rd, sunDir, footAngle, jitter, cloudAlpha);
    // Smooth lower-hemisphere sunlit ground bounce so reflections, eaves & GI misses get warm earth fill.
    float zShift = rd.z - horizonParams.x;
    float hBlend = smoothstep(-horizonParams.y, horizonParams.y, zShift);
    // Ground bounce wants two sky colours, not two marched cloud rays per texel: cover greys them.
    float greying = saturate(g_clouds.shape.x * 0.5 + g_clouds.shape.w * 0.5) * 0.5;
    float3 zenithClear = CloudSkyView(float3(0.0, 0.0, 1.0));
    float3 zenithApprox = lerp(zenithClear, Luminance(zenithClear).xxx * 1.15, greying);
    float3 horizonDir = normalize(float3(sunDir.x, sunDir.y, 0.08));
    float3 horizonClear = CloudSkyView(horizonDir);
    float3 horizonApprox = lerp(horizonClear, Luminance(horizonClear).xxx * 1.15, greying);
    float3 sunTGround = SampleTransmittance(kPlanetRadiusKm + kEyeAltitudeKm, max(sunDir.z, 0.0));
    float3 sunGroundBounce = sunTGround * atmoParams.z * max(sunDir.z, 0.0) * (1.0 / kPi);
    float3 bounceFloor = (zenithApprox * 0.30 + horizonApprox * 0.45 + sunGroundBounce * 0.35) * groundColorAndFlags.rgb;
    float3 lightingCol = lerp(bounceFloor, sky, hBlend);

    // Lighting map stays sun-disc-free (sun is carried analytically in ExtractedSunLight -> zero double counting).
    // Sample with lDims UV so the 1024x512 lighting map spans the full 360x180 sphere independently of backdrop dims.
    if (id.x < srcDstDims.x && id.y < srcDstDims.y) {
        float2 luv = (float2(id.xy) + 0.5) / float2(srcDstDims.xy);
        float3 lrd = EquirectUvToDir(luv);
        float lCloudA = 0.0;
        float3 lSky = ComposeBakedSky(lrd, sunDir, footAngle * 2.0, jitter, lCloudA);
        float lBlend = smoothstep(-horizonParams.y, horizonParams.y, lrd.z - horizonParams.x);
        float3 lCol = lerp(bounceFloor, lSky, lBlend);
        g_uavTex2D0[id.xy] = float4(SanitizeFp32(lCol, kLightingEnvMax), 1.0);
    }

    // Backdrop (mirrors and reflections) adds the sun disc or the moon and stars.
    if (g_clouds.night.w > 0.5 || g_clouds.night.y > 0.01) {
        float moonCover = 0.0;
        float3 moon = CloudMoonDisc(rd, g_clouds, moonCover);
        float3 stars = CloudStars(rd, footAngle, g_clouds) * (1.0 - moonCover);
        lightingCol += (moon + stars) * (g_clouds.night.y * (1.0 - cloudAlpha));
    }
    if (g_clouds.night.w > 0.5) {
        g_uavTex2D1[id.xy] = float4(SanitizeFp32(lightingCol, kFp16SafeMax), 1.0);
        return;
    }
    float3 backdrop = lightingCol + CloudSunDisc(rd, sunDir, sunDirAndElev.w, atmoParams.z,
                                                 saturate(g_clouds.shape.w), 1.0 - cloudAlpha);
    g_uavTex2D1[id.xy] = float4(SanitizeFp32(backdrop, kFp16SafeMax), 1.0);
}

// ============================================================================
// 4b. Tileable 3D noise for the clouds, generated once. passParams.z = texture size.
// ============================================================================
uint3 NoiseHashU(uint3 v) {
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return v;
}

float3 NoiseHash3(int3 cell, int period) {
    int3 w = ((cell % period) + period) % period;
    return float3(NoiseHashU(uint3(w) + uint3(period, period * 7, period * 13))) * (1.0 / 4294967296.0);
}

// Gradient noise repeating every `period` cells, about 0..1.
float PerlinTiled(float3 x, int period) {
    int3 i = int3(floor(x));
    float3 f = frac(x);
    float3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float v[8];
    [unroll]
    for (int k = 0; k < 8; ++k) {
        int3 o = int3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
        float3 grad = normalize(NoiseHash3(i + o, period) * 2.0 - 1.0 + 1e-4);
        v[k] = dot(grad, f - float3(o));
    }
    float n = lerp(lerp(lerp(v[0], v[1], u.x), lerp(v[2], v[3], u.x), u.y),
                   lerp(lerp(v[4], v[5], u.x), lerp(v[6], v[7], u.x), u.y), u.z);
    return saturate(n * 0.85 + 0.5);
}

// Inverted cellular noise (1 at a feature point) repeating every `period` cells.
float WorleyTiled(float3 x, int period) {
    int3 i = int3(floor(x));
    float3 f = frac(x);
    float minD2 = 1.0;
    [unroll]
    for (int z = -1; z <= 1; ++z) {
        [unroll]
        for (int y = -1; y <= 1; ++y) {
            [unroll]
            for (int k = -1; k <= 1; ++k) {
                int3 o = int3(k, y, z);
                float3 d = float3(o) + NoiseHash3(i + o, period) - f;
                minD2 = min(minD2, dot(d, d));
            }
        }
    }
    return saturate(1.0 - sqrt(minD2));
}

[numthreads(4, 4, 4)]
void CloudNoiseShapeCS(uint3 id : SV_DispatchThreadID) {
    float3 uvw = (float3(id) + 0.5) / float(passParams.z);
    float perlin = PerlinTiled(uvw * 4.0, 4) * 0.57 + PerlinTiled(uvw * 8.0, 8) * 0.29 +
                   PerlinTiled(uvw * 16.0, 16) * 0.14;
    float w4 = WorleyTiled(uvw * 4.0, 4);
    float w8 = WorleyTiled(uvw * 8.0, 8);
    float w16 = WorleyTiled(uvw * 16.0, 16);
    float w32 = WorleyTiled(uvw * 32.0, 32);
    float low = w4 * 0.625 + w8 * 0.25 + w16 * 0.125;
    // Perlin-Worley: Perlin's connected masses with Worley's rounded billows.
    float perlinWorley = saturate(low + saturate((perlin - 0.5) * 1.6 + 0.5) * (1.0 - low));
    g_uavTex3D[id] = float4(perlinWorley, low, w8 * 0.625 + w16 * 0.25 + w32 * 0.125,
                            w16 * 0.75 + w32 * 0.25);
}

[numthreads(4, 4, 4)]
void CloudNoiseDetailCS(uint3 id : SV_DispatchThreadID) {
    float3 uvw = (float3(id) + 0.5) / float(passParams.z);
    float w2 = WorleyTiled(uvw * 2.0, 2);
    float w4 = WorleyTiled(uvw * 4.0, 4);
    float w8 = WorleyTiled(uvw * 8.0, 8);
    float w16 = WorleyTiled(uvw * 16.0, 16);
    g_uavTex3D[id] = float4(w2 * 0.625 + w4 * 0.25 + w8 * 0.125, w4 * 0.625 + w8 * 0.25 + w16 * 0.125,
                            w8 * 0.75 + w16 * 0.25, 1.0);
}

// ============================================================================
// 5. FP32 Raw HDRI Box Downsample -> Transient 512x256 RGBA32F (Zero +INF)
// ============================================================================
[numthreads(8, 8, 1)]
void HdriDownsampleFp32CS(uint3 id : SV_DispatchThreadID) {
    uint2 dstDims = srcDstDims.zw;
    uint2 srcDims = srcDstDims.xy;
    if (id.x >= dstDims.x || id.y >= dstDims.y) return;

    float2 scale = float2(srcDims) / float2(dstDims);
    uint2 p0 = uint2(floor(float2(id.xy) * scale));
    uint2 p1 = min(srcDims, max(p0 + 1u, uint2(ceil(float2(id.xy + 1u) * scale))));

    float3 sum = 0.0;
    uint count = 0u;
    [loop]
    for (uint y = p0.y; y < p1.y; ++y) {
        [loop]
        for (uint x = p0.x; x < p1.x; ++x) {
            sum += SanitizeFp32(g_rawFp32.Load(int3(x, y, 0)).rgb, 1.0e7);
            ++count;
        }
    }
    g_uavTex2D0[id.xy] = float4(sum / max(float(count), 1.0), 1.0);
}

// ============================================================================
// 6. FP32 Solar-Disc Peak & Upper-Hemisphere Sky90 Histogram Reduction
//    (Single 16x16 threadgroup scans 512x256 workFp32 -> exact FP32 peak + sky90)
// ============================================================================
groupshared float  gs_peakLum[256];
groupshared uint   gs_peakCoord[256];
groupshared uint   gs_skyHist[256];
groupshared float  gs_meanLum[256];

[numthreads(16, 16, 1)]
void SunPeakReduceCS(uint3 gtid : SV_GroupThreadID, uint gi : SV_GroupIndex) {
    uint W = srcDstDims.x;
    uint H = srcDstDims.y;
    gs_skyHist[gi] = 0u;
    GroupMemoryBarrierWithGroupSync();

    float bestMed = -1.0;
    uint bestCoord = 0u;
    float lumSum = 0.0;
    float minSinZ = -sin(5.0 * kPi / 180.0);

    [loop]
    for (uint y = gtid.y; y < H; y += 16u) {
        float cosT = cos((float(y) + 0.5) / float(H) * kPi);
        bool upper = (cosT >= minSinZ);
        [loop]
        for (uint x = gtid.x; x < W; x += 16u) {
            float3 c = SanitizeFp32(g_workFp32.Load(int3(x, y, 0)).rgb, 1.0e7);
            float l = Luminance(c);
            lumSum += l;
            if (!upper) continue;

            // Log2 histogram in [-10, +22] for exact 90th-percentile sky floor
            float binF = saturate((log2(max(l, 1e-6)) + 10.0) / 32.0) * 255.0;
            InterlockedAdd(gs_skyHist[uint(binF + 0.5)], 1u);

            // 3x3 cross-5 median prefilter rejects single-pixel hot artifacts cleanly
            float lL = Luminance(SanitizeFp32(g_workFp32.Load(int3((x + W - 1u) % W, y, 0)).rgb, 1.0e7));
            float lR = Luminance(SanitizeFp32(g_workFp32.Load(int3((x + 1u) % W, y, 0)).rgb, 1.0e7));
            float lU = Luminance(SanitizeFp32(g_workFp32.Load(int3(x, max(int(y) - 1, 0), 0)).rgb, 1.0e7));
            float lD = Luminance(SanitizeFp32(g_workFp32.Load(int3(x, min(y + 1u, H - 1u), 0)).rgb, 1.0e7));
            float lo2 = max(min(lL, lR), min(lU, lD));
            float hi2 = min(max(lL, lR), max(lU, lD));
            float med = clamp(l, min(lo2, hi2), max(lo2, hi2));
            if (med > bestMed) {
                bestMed = med;
                bestCoord = (y << 16u) | x;
            }
        }
    }

    gs_peakLum[gi] = bestMed;
    gs_peakCoord[gi] = bestCoord;
    gs_meanLum[gi] = lumSum;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint s = 128u; s > 0u; s >>= 1u) {
        if (gi < s) {
            if (gs_peakLum[gi + s] > gs_peakLum[gi]) {
                gs_peakLum[gi] = gs_peakLum[gi + s];
                gs_peakCoord[gi] = gs_peakCoord[gi + s];
            }
            gs_meanLum[gi] += gs_meanLum[gi + s];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (gi == 0u) {
        uint totalUpper = 0u;
        [loop] for (uint b = 0u; b < 256u; ++b) totalUpper += gs_skyHist[b];
        uint target90 = uint(float(totalUpper) * 0.90);
        uint acc = 0u;
        float sky90 = 0.0;
        [loop] for (uint b = 0u; b < 256u; ++b) {
            acc += gs_skyHist[b];
            if (acc >= target90) {
                sky90 = exp2(-10.0 + 32.0 * (float(b) / 255.0));
                break;
            }
        }
        uint px = gs_peakCoord[0] & 0xFFFFu;
        uint py = gs_peakCoord[0] >> 16u;
        float3 peakDir = EquirectUvToDir((float2(px, py) + 0.5) / float2(W, H));
        float peakL = max(gs_peakLum[0], 0.0);
        float thresh = max(5.0 * sky90, 0.15 * peakL);
        float meanL = gs_meanLum[0] / max(float(W * H), 1.0);

        g_uavStruct[0] = float4(peakDir, 0.00465);
        g_uavStruct[3] = float4(peakL, sky90, thresh, meanL);
    }
}

// ============================================================================
// 7. FP32 Solar Lobe Integration (8-deg cone + 8..12-deg annulus background)
// ============================================================================
groupshared float4 gs_bgAccum[256];    // rgb * dOmega, dOmega
groupshared float4 gs_illumAccum[256]; // rgb * dOmega, wSum
groupshared float4 gs_dirAccum[256];   // dir * w, varSum

[numthreads(16, 16, 1)]
void SunClusterCS(uint3 gtid : SV_GroupThreadID, uint gi : SV_GroupIndex) {
    uint W = srcDstDims.x;
    uint H = srcDstDims.y;
    float3 peakDir = normalize(g_uavStruct[0].xyz);
    float4 stats = g_uavStruct[3]; // peakL, sky90, thresh, meanL
    float peakL = stats.x;
    float sky90 = stats.y;
    float thresh = stats.z;

    float cos8 = cos(8.0 * kPi / 180.0);
    float cos12 = cos(12.0 * kPi / 180.0);
    float dPhiDTheta = (kTwoPi / float(W)) * (kPi / float(H));

    // Pass A: Annulus background radiance (8..12 deg)
    float4 bg = 0.0;
    [loop]
    for (uint y = gtid.y; y < H; y += 16u) {
        float v = (float(y) + 0.5) / float(H);
        float dOmega = dPhiDTheta * sin(v * kPi);
        [loop]
        for (uint x = gtid.x; x < W; x += 16u) {
            float3 d = EquirectUvToDir(float2((float(x) + 0.5) / float(W), v));
            float cd = dot(d, peakDir);
            if (cd < cos8 && cd >= cos12) {
                float3 c = SanitizeFp32(g_workFp32.Load(int3(x, y, 0)).rgb, 1.0e7);
                bg += float4(c * dOmega, dOmega);
            }
        }
    }
    gs_bgAccum[gi] = bg;
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint s = 128u; s > 0u; s >>= 1u) {
        if (gi < s) gs_bgAccum[gi] += gs_bgAccum[gi + s];
        GroupMemoryBarrierWithGroupSync();
    }
    float3 bgRad = (gs_bgAccum[0].w > 1e-8) ? (gs_bgAccum[0].rgb / gs_bgAccum[0].w) : 0.0;
    float confidence = smoothstep(3.0, 6.0, peakL / max(sky90, 1e-4));

    // Pass B: Excess lobe integration (0..8 deg)
    float4 ill = 0.0;
    float4 cen = 0.0;
    if (confidence > 1e-4) {
        [loop]
        for (uint y = gtid.y; y < H; y += 16u) {
            float v = (float(y) + 0.5) / float(H);
            float dOmega = dPhiDTheta * sin(v * kPi);
            [loop]
            for (uint x = gtid.x; x < W; x += 16u) {
                float3 d = EquirectUvToDir(float2((float(x) + 0.5) / float(W), v));
                float cd = dot(d, peakDir);
                if (cd < cos8) continue;
                float3 c = SanitizeFp32(g_workFp32.Load(int3(x, y, 0)).rgb, 1.0e7);
                if (Luminance(c) <= thresh) continue;
                float3 excess = max(c - bgRad, 0.0);
                float w = Luminance(excess) * dOmega;
                if (w <= 0.0) continue;
                float ang = acos(clamp(cd, -1.0, 1.0));
                ill += float4(excess * dOmega, w);
                cen += float4(d * w, w * ang * ang);
            }
        }
    }
    gs_illumAccum[gi] = ill;
    gs_dirAccum[gi] = cen;
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint s = 128u; s > 0u; s >>= 1u) {
        if (gi < s) {
            gs_illumAccum[gi] += gs_illumAccum[gi + s];
            gs_dirAccum[gi] += gs_dirAccum[gi + s];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (gi == 0u) {
        float wSum = gs_illumAccum[0].w;
        float3 sunDir = peakDir;
        float3 sunIllum = 0.0;
        float angRad = 0.2665 * kPi / 180.0;
        if (wSum > 1e-10 && confidence > 1e-4) {
            sunDir = normalize(gs_dirAccum[0].xyz);
            sunIllum = gs_illumAccum[0].rgb * confidence;
            float sigma = sqrt(max(gs_dirAccum[0].w / wSum, 0.0));
            angRad = clamp(1.41421356 * sigma, 0.265 * kPi / 180.0, 6.0 * kPi / 180.0);
        } else {
            confidence = 0.0;
        }
        float solidAngle = kTwoPi * (1.0 - cos(angRad));
        g_uavStruct[0] = float4(sunDir, angRad);
        g_uavStruct[1] = float4(sunIllum, solidAngle);
        g_uavStruct[2] = float4(bgRad, confidence);
    }
}

// ============================================================================
// 8. FP32 Sun-Subtraction + Ground Projection + Safe FP16 Quantization
//    Writes EnvMap_Lighting (u0, <= 4096) and EnvMap_Backdrop (u1, <= 65000)
// ============================================================================
[numthreads(8, 8, 1)]
void SunSubtractAndQuantizeCS(uint3 id : SV_DispatchThreadID) {
    uint2 bDims = srcDstDims.zw; // Backdrop dims (e.g. 2048x1024)
    uint2 lDims = srcDstDims.xy; // Lighting dims (e.g. 1024x512)
    if (id.x >= bDims.x || id.y >= bDims.y) return;

    float2 uv = (float2(id.xy) + 0.5) / float2(bDims);
    float3 d = EquirectUvToDir(uv);
    float3 raw = SanitizeFp32(g_rawFp32.SampleLevel(g_linearWrap, uv, 0).rgb, 1.0e7);

    // Full backdrop clamped strictly below FP16 max (65000 < 65504) -> zero +INF!
    g_uavTex2D1[id.xy] = float4(min(raw, kFp16SafeMax.xxx), 1.0);

    // Lighting map written for pixels inside lDims (using UV over lDims)
    if (id.x < lDims.x && id.y < lDims.y) {
        float2 luv = (float2(id.xy) + 0.5) / float2(lDims);
        float3 ld = EquirectUvToDir(luv);
        float3 col = SanitizeFp32(g_rawFp32.SampleLevel(g_linearWrap, luv, 0).rgb, 1.0e7);

        float3 sunDir = normalize(g_sunBuf[0].xyz);
        float3 bgRad = g_sunBuf[2].rgb;
        float conf = g_sunBuf[2].w;
        float thresh = g_sunBuf[3].z;
        float meanL = g_sunBuf[3].w;

        uint flags = asuint(groundColorAndFlags.w);
        bool autoExtract = (flags & 1u) != 0u;
        float cos8 = cos(8.0 * kPi / 180.0);
        if (autoExtract && conf > 1e-4 && dot(ld, sunDir) >= cos8 && Luminance(col) > thresh) {
            col -= max(col - bgRad, 0.0) * conf;
        }

        uint gMode = asuint(horizonParams.w);
        if (gMode == 2u) { // BounceFloorBlend
            float t = smoothstep(-horizonParams.y, horizonParams.y, ld.z - horizonParams.x);
            float3 bounceFloor = groundColorAndFlags.rgb * meanL;
            col = lerp(bounceFloor, col, t);
        } else if (gMode == 1u && ld.z < -1e-4) { // GroundDomeProjection
            float domeR = max(horizonParams.z, 64.0);
            float tPlane = -domeR * 0.25 / ld.z;
            float3 hitP = normalize(float3(ld.xy * min(tPlane, domeR * 4.0), -domeR * 0.25));
            col = SanitizeFp32(g_rawFp32.SampleLevel(g_linearWrap, DirToEquirectUv(hitP), 0).rgb, kLightingEnvMax);
        }

        g_uavTex2D0[id.xy] = float4(SanitizeFp32(col, kLightingEnvMax), 1.0);
    }
}

// ============================================================================
// 9. 2D CDF Conditional Row Prefix Scan (512 threads x 256 groups)
// ============================================================================
groupshared float gs_rowScan[512];

[numthreads(512, 1, 1)]
void HdriBuildCdfRowCS(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    uint x = gtid.x;
    uint y = gid.y;
    uint W = srcDstDims.z; // 512
    uint H = srcDstDims.w; // 256
    if (y >= H) return;

    float2 uv = (float2(x, y) + 0.5) / float2(W, H);
    float3 col = SanitizeFp32(g_lightingEnv.SampleLevel(g_linearWrap, uv, 0).rgb, kLightingEnvMax);
    float meanL = max(g_sunBuf[3].w, 1e-3);
    float sinT = sin(uv.y * kPi);
    float w = (Luminance(col) + 0.02 * meanL) * sinT;

    gs_rowScan[x] = w;
    GroupMemoryBarrierWithGroupSync();

    // Inclusive Hillis-Steele scan in shared memory (9 steps for 512)
    [unroll]
    for (uint offset = 1u; offset < 512u; offset <<= 1u) {
        float prev = (x >= offset) ? gs_rowScan[x - offset] : 0.0;
        GroupMemoryBarrierWithGroupSync();
        gs_rowScan[x] += prev;
        GroupMemoryBarrierWithGroupSync();
    }

    float rowSum = gs_rowScan[W - 1u];
    float normVal = (x + 1u == W) ? 1.0 : ((rowSum > 1e-12) ? saturate(gs_rowScan[x] / rowSum) : float(x + 1u) / float(W));
    g_uavR32F[uint2(x, y)] = normVal;
    if (x == 0u) {
        g_uavRowSums[y] = rowSum;
    }
}

// ============================================================================
// 10. 2D CDF Marginal Column Prefix Scan (256 threads, 1 group)
// ============================================================================
groupshared float gs_margScan[256];

[numthreads(256, 1, 1)]
void HdriBuildCdfMarginalCS(uint3 gtid : SV_GroupThreadID) {
    uint y = gtid.x;
    uint H = srcDstDims.w; // 256
    gs_margScan[y] = (y < H) ? g_rowSumsIn[y] : 0.0;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint offset = 1u; offset < 256u; offset <<= 1u) {
        float prev = (y >= offset) ? gs_margScan[y - offset] : 0.0;
        GroupMemoryBarrierWithGroupSync();
        gs_margScan[y] += prev;
        GroupMemoryBarrierWithGroupSync();
    }

    float totalW = gs_margScan[H - 1u];
    if (y < H) {
        float val = (y + 1u == H) ? 1.0 : ((totalW > 1e-12) ? saturate(gs_margScan[y] / totalW) : float(y + 1u) / float(H));
        g_uavRowSums[y] = val;
    }
    if (y == 0u) {
        g_uavRowSums[H] = totalW; // element [H] stores exact totalWeight for O(1) PDF eval
    }
}

// ============================================================================
// 11. 256x256x6 7-Mip Prefiltered GGX Specular Cubemap (64 Hammersley taps)
// ============================================================================
float3 CubeFaceDir(uint face, float2 uv) {
    float2 c = uv * 2.0 - 1.0;
    float3 d = (face == 0u) ? float3( 1.0, -c.y, -c.x) :
               (face == 1u) ? float3(-1.0, -c.y,  c.x) :
               (face == 2u) ? float3( c.x,  1.0,  c.y) :
               (face == 3u) ? float3( c.x, -1.0, -c.y) :
               (face == 4u) ? float3( c.x, -c.y,  1.0) :
                              float3(-c.x, -c.y, -1.0);
    return normalize(d);
}

float RadicalInverseVdC(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

float3 ImportanceSampleGgx(float2 xi, float3 N, float roughness) {
    float a = roughness * roughness;
    float phi = kTwoPi * xi.x;
    float cosTheta = sqrt((1.0 - xi.y) / max(1.0 + (a * a - 1.0) * xi.y, 1e-6));
    float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    float3 H = float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
    float3 up = (abs(N.z) < 0.999) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 tangent = normalize(cross(up, N));
    float3 bitangent = cross(N, tangent);
    return normalize(tangent * H.x + bitangent * H.y + N * H.z);
}

[numthreads(8, 8, 1)]
void HdriPrefilterGgxCS(uint3 id : SV_DispatchThreadID) {
    uint mip = passParams.x;
    uint mipCount = max(passParams.y, 1u);
    uint mipSize = max(passParams.z >> mip, 1u);
    if (id.x >= mipSize || id.y >= mipSize || id.z >= 6u) return;

    float2 uv = (float2(id.xy) + 0.5) / float(mipSize);
    float3 N = CubeFaceDir(id.z, uv);
    float3 V = N;

    if (mip == 0u) {
        float3 c = SanitizeFp32(g_lightingEnv.SampleLevel(g_linearWrap, DirToEquirectUv(N), 0).rgb, kLightingEnvMax);
        g_uavCubeFace[id] = float4(c, 1.0);
        return;
    }

    float roughness = float(mip) / float(max(mipCount - 1u, 1u));
    float a = roughness * roughness;
    float a2 = max(a * a, 1e-5);
    float envTexelOmega = (4.0 * kPi) / max(float(srcDstDims.x * srcDstDims.y), 1.0);

    const uint kSamples = 64u;
    float3 sum = 0.0;
    float wSum = 0.0;
    [loop]
    for (uint i = 0u; i < kSamples; ++i) {
        float2 xi = float2((float(i) + 0.5) / float(kSamples), RadicalInverseVdC(i));
        float3 H = ImportanceSampleGgx(xi, N, roughness);
        float3 L = normalize(2.0 * dot(V, H) * H - V);
        float ndotl = saturate(dot(N, L));
        if (ndotl > 0.0) {
            float ndoth = saturate(dot(N, H));
            float denom = ndoth * ndoth * (a2 - 1.0) + 1.0;
            float D = a2 / max(kPi * denom * denom, 1e-6);
            float pdf = max((D * ndoth) / (4.0 * max(dot(V, H), 1e-4)), 1e-6);
            float saSample = 1.0 / (float(kSamples) * pdf);
            float lod = max(0.0, 0.5 * log2(saSample / envTexelOmega) + 1.0);
            float3 sampleCol = SanitizeFp32(g_lightingEnv.SampleLevel(g_linearWrap, DirToEquirectUv(L), lod).rgb, kLightingEnvMax);
            sum += sampleCol * ndotl;
            wSum += ndotl;
        }
    }
    g_uavCubeFace[id] = float4(sum / max(wSum, 1e-6), 1.0);
}

// ============================================================================
// 12. Split-Sum GGX BRDF LUT (256 x 256 RG16F, one-time startup bake)
// ============================================================================
float GeometrySmithIbl(float ndotv, float ndotl, float roughness) {
    float k = (roughness * roughness) * 0.5;
    float gv = ndotv / max(ndotv * (1.0 - k) + k, 1e-5);
    float gl = ndotl / max(ndotl * (1.0 - k) + k, 1e-5);
    return gv * gl;
}

[numthreads(8, 8, 1)]
void HdriBrdfLutCS(uint3 id : SV_DispatchThreadID) {
    uint2 dims = srcDstDims.zw;
    if (id.x >= dims.x || id.y >= dims.y) return;
    float ndotv = max((float(id.x) + 0.5) / float(dims.x), 1e-3);
    float roughness = max((float(id.y) + 0.5) / float(dims.y), 0.02);

    float3 V = float3(sqrt(max(0.0, 1.0 - ndotv * ndotv)), 0.0, ndotv);
    float3 N = float3(0.0, 0.0, 1.0);

    float A = 0.0, B = 0.0;
    const uint kSamples = 128u;
    [loop]
    for (uint i = 0u; i < kSamples; ++i) {
        float2 xi = float2((float(i) + 0.5) / float(kSamples), RadicalInverseVdC(i));
        float3 H = ImportanceSampleGgx(xi, N, roughness);
        float3 L = normalize(2.0 * dot(V, H) * H - V);
        float ndotl = saturate(L.z);
        float ndoth = saturate(H.z);
        float vdoth = saturate(dot(V, H));
        if (ndotl > 0.0) {
            float G = GeometrySmithIbl(ndotv, ndotl, roughness);
            float GVis = (G * vdoth) / max(ndoth * ndotv, 1e-5);
            float Fc = pow(1.0 - vdoth, 5.0);
            A += (1.0 - Fc) * GVis;
            B += Fc * GVis;
        }
    }
    g_uavTex2D0[id.xy] = float4(A / float(kSamples), B / float(kSamples), 0.0, 1.0);
}

// ============================================================================
// 13. Diffuse Irradiance L2 Spherical Harmonics Reduction (Sloan 7 x float4)
// ============================================================================
groupshared float3 gs_sh[256][9];

[numthreads(16, 16, 1)]
void HdriIrradianceShCS(uint3 gtid : SV_GroupThreadID, uint gi : SV_GroupIndex) {
    uint W = 128u;
    uint H = 64u;
    float dPhiDTheta = (kTwoPi / float(W)) * (kPi / float(H));

    float3 acc[9];
    [unroll] for (int k = 0; k < 9; ++k) acc[k] = 0.0;

    [loop]
    for (uint y = gtid.y; y < H; y += 16u) {
        float v = (float(y) + 0.5) / float(H);
        float dOmega = dPhiDTheta * sin(v * kPi);
        [loop]
        for (uint x = gtid.x; x < W; x += 16u) {
            float2 uv = float2((float(x) + 0.5) / float(W), v);
            float3 d = EquirectUvToDir(uv);
            float3 col = SanitizeFp32(g_lightingEnv.SampleLevel(g_linearWrap, uv, 3.0).rgb, kLightingEnvMax);
            float3 cw = col * dOmega;
            acc[0] += cw * 0.28209479;
            acc[1] += cw * (0.48860251 * d.y);
            acc[2] += cw * (0.48860251 * d.z);
            acc[3] += cw * (0.48860251 * d.x);
            acc[4] += cw * (1.09254843 * d.x * d.y);
            acc[5] += cw * (1.09254843 * d.y * d.z);
            acc[6] += cw * (0.31539157 * (3.0 * d.z * d.z - 1.0));
            acc[7] += cw * (1.09254843 * d.x * d.z);
            acc[8] += cw * (0.54627422 * (d.x * d.x - d.y * d.y));
        }
    }

    [unroll] for (int k = 0; k < 9; ++k) gs_sh[gi][k] = acc[k];
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint s = 128u; s > 0u; s >>= 1u) {
        if (gi < s) {
            [unroll] for (int k = 0; k < 9; ++k) gs_sh[gi][k] += gs_sh[gi + s][k];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (gi == 0u) {
        float3 c[9];
        c[0] = gs_sh[0][0] * kPi;
        c[1] = gs_sh[0][1] * (2.0 * kPi / 3.0);
        c[2] = gs_sh[0][2] * (2.0 * kPi / 3.0);
        c[3] = gs_sh[0][3] * (2.0 * kPi / 3.0);
        c[4] = gs_sh[0][4] * (0.25 * kPi);
        c[5] = gs_sh[0][5] * (0.25 * kPi);
        c[6] = gs_sh[0][6] * (0.25 * kPi);
        c[7] = gs_sh[0][7] * (0.25 * kPi);
        c[8] = gs_sh[0][8] * (0.25 * kPi);

        const float c0 = 0.28209479, c1 = 0.48860251, c2 = 1.09254843, c3 = 0.31539157, c4 = 0.54627422;
        g_uavStruct[0] = float4(c1 * c[3].x, c1 * c[1].x, c1 * c[2].x, c0 * c[0].x - c3 * c[6].x);
        g_uavStruct[1] = float4(c1 * c[3].y, c1 * c[1].y, c1 * c[2].y, c0 * c[0].y - c3 * c[6].y);
        g_uavStruct[2] = float4(c1 * c[3].z, c1 * c[1].z, c1 * c[2].z, c0 * c[0].z - c3 * c[6].z);
        g_uavStruct[3] = float4(c2 * c[4].x, c2 * c[5].x, 3.0 * c3 * c[6].x, c2 * c[7].x);
        g_uavStruct[4] = float4(c2 * c[4].y, c2 * c[5].y, 3.0 * c3 * c[6].y, c2 * c[7].y);
        g_uavStruct[5] = float4(c2 * c[4].z, c2 * c[5].z, 3.0 * c3 * c[6].z, c2 * c[7].z);
        g_uavStruct[6] = float4(c4 * c[8].x, c4 * c[8].y, c4 * c[8].z, 0.0);
    }
}

// ============================================================================
// 14. 32 x 32 x 32 Aerial Perspective Frustum LUT (for Froxel Volumetrics)
// ============================================================================
[numthreads(8, 8, 1)]
void HillaireAerialLutCS(uint3 id : SV_DispatchThreadID) {
    if (id.x >= 32u || id.y >= 32u || id.z >= 32u) return;
    float2 uv = (float2(id.xy) + 0.5) / 32.0;
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    bool reversed = (passParams.w != 0u);
    float zNear = reversed ? 0.99 : 0.01;
    float zFar  = reversed ? 0.01 : 0.99;
    float4 nearH = mul(invViewProj, float4(ndc, zNear, 1.0));
    float4 farH  = mul(invViewProj, float4(ndc, zFar, 1.0));
    float3 pNear = nearH.xyz / (abs(nearH.w) > 1e-6 ? nearH.w : 1.0);
    float3 pFar  = farH.xyz  / (abs(farH.w)  > 1e-6 ? farH.w  : 1.0);
    float3 delta = pFar - pNear;
    float dLenSq = dot(delta, delta);
    float3 rd = (dLenSq > 1e-8 && all(isfinite(delta))) ? (delta * rsqrt(dLenSq)) : float3(1.0, 0.0, 0.0);
    float3 sunDir = normalize(sunDirAndElev.xyz);

    float sliceDistKm = ((float(id.z) + 0.5) / 32.0) * max(cameraAndFar.w * 0.0000254, 0.25); // Source units -> km
    float r0 = kPlanetRadiusKm + kEyeAltitudeKm;
    float3 ro = float3(0.0, 0.0, r0);

    float cosTheta = dot(rd, sunDir);
    float phaseR = RayleighPhase(cosTheta);
    float phaseM = CornetteShanksMiePhase(cosTheta, kMieG);

    const uint kSteps = 8u;
    float dt = sliceDistKm / float(kSteps);
    float3 trans = 1.0;
    float3 lum = 0.0;
    [loop]
    for (uint i = 0u; i < kSteps; ++i) {
        float3 p = ro + rd * ((float(i) + 0.5) * dt);
        float pr = length(p);
        float3 up = p / max(pr, 1e-4);
        float alt = pr - kPlanetRadiusKm;
        float3 scatR, ext;
        float scatM;
        GetAtmosphereMedia(alt, atmoParams.x, atmoParams.y, scatR, scatM, ext);
        float3 stepT = exp(-ext * dt);
        float cosS = dot(up, sunDir);
        float3 sunT = SampleTransmittance(pr, cosS);
        float3 ms = SampleMultiScattering(alt, cosS);
        float3 sInt = (sunT * (scatR * phaseR + scatM.xxx * phaseM) + ms * (scatR + scatM.xxx)) * (1.0 - stepT) / max(ext, 1e-6);
        lum += trans * sInt;
        trans *= stepT;
    }
    float avgTrans = dot(trans, float3(0.3333, 0.3333, 0.3334));
    g_uavTex3D[id] = float4(SanitizeFp32(lum * atmoParams.z, kLightingEnvMax), saturate(avgTrans));
}
