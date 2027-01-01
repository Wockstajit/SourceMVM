// Blended lookup into the world-space light cache (RtSharcCache.hlsl).
//
// Reading one cell shows the cell grid in every mirror-like reflection, and a cell with only a few samples
// flickers on its own. This blends the four cells around the point in the plane of the surface, trusts each
// one by how many samples it holds, and fills what is missing from the next coarser level.
//
// Include after ReadSharcCell(worldPos, normal, lod, out value, out samples) is declared.

static const float kSharcSteadySamples = 8.0; // A cell with this many samples counts fully

bool SharcBlendLevel(float3 worldPos, float3 normal, uint lod, float baseCell, out float4 value, out float trust) {
    float cell = max(baseCell, 2.0) * float(1u << lod);

    // The two axes the cache leaves free for this normal (same order as its 6-way normal quantisation).
    float3 a = abs(normal);
    float3 axisU = float3(1.0, 0.0, 0.0);
    float3 axisV = float3(0.0, 1.0, 0.0);
    if (a.x >= a.y && a.x >= a.z) {
        axisU = float3(0.0, 1.0, 0.0);
        axisV = float3(0.0, 0.0, 1.0);
    } else if (a.y >= a.z) {
        axisV = float3(0.0, 0.0, 1.0);
    }

    float2 at = float2(dot(worldPos, axisU), dot(worldPos, axisV));
    float2 grid = at / cell - 0.5;
    float2 lowCell = floor(grid);
    float2 f = grid - lowCell;

    value = float4(0.0, 0.0, 0.0, 0.0);
    trust = 0.0;
    [unroll]
    for (uint i = 0u; i < 4u; ++i) {
        float2 corner = float2(float(i & 1u), float(i >> 1u));
        float2 w2 = lerp(1.0 - f, f, corner);
        float2 offset = (lowCell + corner + 0.5) * cell - at;
        float4 v;
        uint samples;
        if (ReadSharcCell(worldPos + axisU * offset.x + axisV * offset.y, normal, lod, v, samples)) {
            float w = w2.x * w2.y * saturate(float(samples) / kSharcSteadySamples);
            value += v * w;
            trust += w;
        }
    }
    if (trust <= 1e-4) return false;
    value /= trust;
    return true;
}

bool QuerySharcBlended(float3 worldPos, float3 normal, uint lod, uint maxLod, float baseCell, out float4 value) {
    float trust;
    bool found = SharcBlendLevel(worldPos, normal, lod, baseCell, value, trust);
    if (trust < 0.999 && lod < maxLod) {
        float4 coarse;
        float coarseTrust;
        if (SharcBlendLevel(worldPos, normal, lod + 1u, baseCell, coarse, coarseTrust)) {
            float coarseShare = (1.0 - trust) * coarseTrust;
            value = (value * trust + coarse * coarseShare) / max(trust + coarseShare, 1e-5);
            found = true;
        }
    }
    return found;
}
