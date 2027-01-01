// DXR 1.1 SM 6.5 (-T cs_6_5 -O3, zero 16-bit types) Wind-Animated Foliage Deformation.
// Exact GPU compute port of Source 2 csgo_foliage sway/flutter (EnvironmentFoliageShaders.h),
// writing deformed RayVertex positions for in-place ALLOW_UPDATE BLAS refits.

#include "RtLightingAbi.h"

cbuffer DeformFoliageParams : register(b0, space0) {
    float4 g_windAndStrength; // xyz = g_vWindDirection, w = g_vWindStrengthFreqMulHighStrength.x
    float4 g_timeAndMeta;     // x = g_flGameTime, y = asfloat(vertexCount), z = asfloat(batchCount), w = 0
};

StructuredBuffer<RayVertex>              g_restVerts     : register(t0, space0);
StructuredBuffer<FoliageAnimBatchParams> g_batches       : register(t1, space0);
StructuredBuffer<uint>                   g_vertBatchMap  : register(t2, space0);
Texture3D<float4>                        g_foliageNoise  : register(t3, space0);

RWStructuredBuffer<RayVertex>            g_deformedVerts : register(u0, space0);

SamplerState                             g_noiseSampler  : register(s0, space0);

float3 FoliageDeformPosition(float3 p, float3 color, float4 sway, float4 flutter,
                             float gameTime, float3 wind, float strength) {
    precise float3 weights = clamp(color, 0.001, 1.0);
    precise float phase = weights.g * 2.0 - 1.0;

    precise float3 uv = (p + phase * float3(100.0, 0.0, 50.0)) * (sway.z * float3(0.00075, 0.00075, 0.00005));
    uv += sway.y * float3(-0.3, 0.0, -0.03) * gameTime;
    float2 n = g_foliageNoise.SampleLevel(g_noiseSampler, uv, 0.0).xy - 0.5;
    float gust = g_foliageNoise.SampleLevel(g_noiseSampler, uv * float3(0.4, 0.4, 0.125), 0.0).z;
    gust = saturate(gust * gust * 1.5);
    float3 baseWind = float3(n.x, n.y, n.y * 0.5);
    precise float3 movement = (baseWind * gust + wind) * pow(weights.r, sway.w) * strength * (150.0 * sway.x) * gust;
    precise float3 result = p + movement;
    result.z -= length(movement.xy * 0.314);

    uv = (p + phase * float3(10.0, 5.0, 5.0)) * (flutter.z * float3(0.0025, 0.0025, 0.0005));
    uv += flutter.y * float3(-0.35, 0.0, 0.1) * gameTime;
    float3 noise = (g_foliageNoise.SampleLevel(g_noiseSampler, uv, 0.0).xyz - 0.5) * 2.0;
    movement = (noise * baseWind + noise * wind) * strength * (25.0 * flutter.x) * pow(weights.b, flutter.w);
    result += movement;
    result.z -= length(movement.xy) * 0.314;

    return result;
}

[numthreads(64, 1, 1)]
void Main(uint3 id : SV_DispatchThreadID) {
    uint vertCount = asuint(g_timeAndMeta.y);
    uint idx = id.x;
    if (idx >= vertCount) {
        return;
    }

    RayVertex v = g_restVerts[idx];
    uint batchCount = asuint(g_timeAndMeta.z);
    uint batchIdx = g_vertBatchMap[idx];

    float strength = g_windAndStrength.w;
    if (batchIdx < batchCount && strength > 1e-6) {
        FoliageAnimBatchParams batch = g_batches[batchIdx];
        if (batch.sway.x > 0.0 || batch.flutter.x > 0.0) {
            float3 animColor = RtUnpackRgba8(v.colorBlend).rgb;
            float3 deformed = FoliageDeformPosition(
                v.pos,
                animColor,
                batch.sway,
                batch.flutter,
                g_timeAndMeta.x,
                g_windAndStrength.xyz,
                strength);
            if (all(isfinite(deformed))) {
                v.pos = deformed;
            }
        }
    }

    g_deformedVerts[idx] = v;
}
