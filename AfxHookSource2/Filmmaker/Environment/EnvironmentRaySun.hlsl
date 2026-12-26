// DXR 1.1 screen-space soft sun visibility, alpha-cutout foliage testing,
// dynamic actor vertex unpacking, and plane+normal-aware bilateral filter.

RaytracingAccelerationStructure scene : register(t0);
Texture2D<float4> posValid : register(t1);
Texture2D<float4> rawVis : register(t2);
Texture2D<float4> dynTex : register(t3);

struct CutoutTri {
    float2 uv0;
    float2 uv1;
    float2 uv2;
    uint batchIndex;
    uint pad;
};

struct CutoutBatchInfo {
    uint alphaOffset;
    uint width;
    uint height;
    float cutoff;
    uint addressU;
    uint addressV;
    uint animated;
    uint pad1;
};

StructuredBuffer<CutoutTri> cutoutTris : register(t4);
StructuredBuffer<CutoutBatchInfo> cutoutBatches : register(t5);
ByteAddressBuffer cutoutAlpha : register(t6);

RWTexture2D<float4> outVis : register(u0);
RWByteAddressBuffer dynVertsOut : register(u1);

cbuffer RaySunParams : register(b0) {
    float4 sunDirTan;   // xyz = unit vector toward sun, w = tan(sun angular half-angle)
    float4 cameraBias;  // xyz = camera world position, w = minimum view-ray pullback bias (world units)
    uint4 dims;         // x = width, y = height, z = sampleCount (1..16) or dynVertCount for UnpackDyn, w = maxRayDistance
};

float3 ReconstructNormal(int2 px, float3 p, int2 size) {
    int2 pl = clamp(px + int2(-1, 0), int2(0, 0), size - 1);
    int2 pr = clamp(px + int2(1, 0), int2(0, 0), size - 1);
    int2 pu = clamp(px + int2(0, -1), int2(0, 0), size - 1);
    int2 pd = clamp(px + int2(0, 1), int2(0, 0), size - 1);
    float4 l = posValid.Load(int3(pl, 0));
    float4 r = posValid.Load(int3(pr, 0));
    float4 u = posValid.Load(int3(pu, 0));
    float4 d = posValid.Load(int3(pd, 0));
    bool vl = l.w > 0.5, vr = r.w > 0.5, vu = u.w > 0.5, vd = d.w > 0.5;
    float3 toCam = normalize(cameraBias.xyz - p);
    if (!(vl || vr) || !(vu || vd))
        return toCam;
    float3 dx = vr && (!vl || length(r.xyz - p) < length(p - l.xyz)) ? (r.xyz - p) : (p - l.xyz);
    float3 dy = vd && (!vu || length(d.xyz - p) < length(p - u.xyz)) ? (d.xyz - p) : (p - u.xyz);
    float3 n = cross(dx, dy);
    float n2 = dot(n, n);
    if (n2 < 1e-12 || !all(isfinite(n)))
        return toCam;
    n *= rsqrt(n2);
    if (dot(n, toCam) < 0.0)
        n = -n;
    return n;
}

void BuildBasis(float3 n, out float3 t, out float3 b) {
    float3 up = abs(n.z) < 0.99 ? float3(0, 0, 1) : float3(1, 0, 0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

float ApplyAddress(float c, uint mode, out bool borderOut) {
    borderOut = false;
    if (mode == 2u) // D3D11_TEXTURE_ADDRESS_CLAMP
        return saturate(c);
    if (mode == 3u) { // D3D11_TEXTURE_ADDRESS_BORDER (black/transparent outside [0,1])
        if (c < 0.0 || c > 1.0) {
            borderOut = true;
            return 0.0;
        }
        return c;
    }
    if (mode == 4u) // D3D11_TEXTURE_ADDRESS_MIRROR_ONCE
        return saturate(abs(c));
    if (mode == 1u) { // D3D11_TEXTURE_ADDRESS_MIRROR
        float f = frac(c * 0.5) * 2.0;
        return f > 1.0 ? (2.0 - f) : f;
    }
    return frac(c); // D3D11_TEXTURE_ADDRESS_WRAP
}

float LoadAlphaTexel(uint alphaOffset, uint width, uint height, int tx, int ty, uint addressU, uint addressV) {
    if (addressU == 3u && (tx < 0 || tx >= int(width)))
        return 0.0;
    if (addressV == 3u && (ty < 0 || ty >= int(height)))
        return 0.0;
    uint ux = (addressU == 0u) ? (uint((tx % int(width)) + int(width)) % width) : uint(clamp(tx, 0, int(width) - 1));
    uint uy = (addressV == 0u) ? (uint((ty % int(height)) + int(height)) % height) : uint(clamp(ty, 0, int(height) - 1));
    uint byteIndex = alphaOffset + uy * width + ux;
    uint word = cutoutAlpha.Load(byteIndex & ~3u);
    uint byteVal = (word >> ((byteIndex & 3u) * 8u)) & 0xFFu;
    return float(byteVal) * (1.0 / 255.0);
}

float SampleCutoutAlpha(uint primIndex, float2 bary) {
    CutoutTri tri = cutoutTris[primIndex];
    CutoutBatchInfo batch = cutoutBatches[tri.batchIndex];
    if (batch.width == 0u || batch.height == 0u)
        return 1.0;
    float2 uv = tri.uv0 * (1.0 - bary.x - bary.y) + tri.uv1 * bary.x + tri.uv2 * bary.y;
    bool outU = false, outV = false;
    float u = ApplyAddress(uv.x, batch.addressU, outU);
    float v = ApplyAddress(uv.y, batch.addressV, outV);
    if (outU || outV)
        return 0.0;
    // 2x2 bilinear filtering matching D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT in EnvironmentShadowMaps.cpp
    float fx = u * float(batch.width) - 0.5;
    float fy = v * float(batch.height) - 0.5;
    int x0 = int(floor(fx));
    int y0 = int(floor(fy));
    float wx = frac(fx);
    float wy = frac(fy);
    float a00 = LoadAlphaTexel(batch.alphaOffset, batch.width, batch.height, x0,     y0,     batch.addressU, batch.addressV);
    float a10 = LoadAlphaTexel(batch.alphaOffset, batch.width, batch.height, x0 + 1, y0,     batch.addressU, batch.addressV);
    float a01 = LoadAlphaTexel(batch.alphaOffset, batch.width, batch.height, x0,     y0 + 1, batch.addressU, batch.addressV);
    float a11 = LoadAlphaTexel(batch.alphaOffset, batch.width, batch.height, x0 + 1, y0 + 1, batch.addressU, batch.addressV);
    return lerp(lerp(a00, a10, wx), lerp(a01, a11, wx), wy);
}

[numthreads(64, 1, 1)]
void UnpackDyn(uint3 id : SV_DispatchThreadID) {
    uint idx = id.x;
    if (idx >= dims.z)
        return;
    int2 coord = int2(idx & 1023u, idx >> 10u);
    float3 p = dynTex.Load(int3(coord, 0)).xyz;
    dynVertsOut.Store3(idx * 12u, asuint(p));
}

[numthreads(8, 8, 1)]
void Trace(uint3 id : SV_DispatchThreadID) {
    if (id.x >= dims.x || id.y >= dims.y)
        return;
    int2 px = int2(id.xy);
    int2 size = int2(dims.xy);
    float4 pv = posValid.Load(int3(px, 0));
    if (pv.w < 0.5) {
        outVis[px] = float4(1.0, 1.0, 1.0, 0.0);
        return;
    }

    float3 p = pv.xyz;
    float3 sunDir = normalize(sunDirTan.xyz);
    float3 toCam = normalize(cameraBias.xyz - p);
    float3 n = ReconstructNormal(px, p, size);

    // Do NOT early-out on dot(n, sunDir) <= 0: depth-reconstructed normals on recessed door panels,
    // trim bevels, and grazing walls can tilt past zero and turn sunlit surfaces pitch black.
    // CS2's own pixel shader evaluates true normal-mapped NdotL; this pass only tests sun occlusion.
    float viewDist = length(p - cameraBias.xyz);
    float viewBias = max(cameraBias.w, viewDist * 0.0014);
    float normBias = max(cameraBias.w * 0.6, viewDist * 0.0007);
    float3 origin = p + toCam * viewBias + n * normBias;

    uint samples = clamp(dims.z, 1u, 16u);
    float tanHalf = max(sunDirTan.w, 0.0);
    float maxDist = max(float(dims.w), 64.0);
    float tMin = max(0.15, viewDist * 0.0003);

    float3 tangent, bitangent;
    BuildBasis(sunDir, tangent, bitangent);

    // Deterministic per-pixel Interleaved Gradient Noise rotates the Vogel disk without temporal
    // shimmer, breaking up multi-copy leaf-shadow ghosting so the 5x5 bilateral filter yields
    // smooth foliage penumbras.
    float ign = frac(52.9829189 * frac(dot(float2(px), float2(0.06711056, 0.00583715))));
    float baseAngle = (samples > 1u && tanHalf > 1e-5) ? (ign * 6.28318530718) : 0.0;
    float lit = 0.0;

    [loop]
    for (uint s = 0; s < samples; ++s) {
        float3 dir = sunDir;
        if (tanHalf > 1e-5 && samples > 1u) {
            float r = sqrt((float(s) + 0.5) / float(samples));
            float theta = baseAngle + float(s) * 2.39996322972865332;
            float2 disk = float2(cos(theta), sin(theta)) * (r * tanHalf);
            dir = normalize(sunDir + tangent * disk.x + bitangent * disk.y);
        }

        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = dir;
        ray.TMin = tMin;
        ray.TMax = maxDist;

        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
        q.TraceRayInline(scene, RAY_FLAG_NONE, 0xFF, ray);
        while (q.Proceed()) {
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
                uint prim = q.CandidatePrimitiveIndex();
                CutoutTri tri = cutoutTris[prim];
                CutoutBatchInfo batch = cutoutBatches[tri.batchIndex];
                // Wind-animated foliage sways relative to its static rest-pose BLAS.
                // Skip near self-intersections within sway amplitude so tree canopies never blotch
                // against their own rest pose, while still casting full shadows onto ground/walls.
                if (batch.animated != 0u && q.CandidateTriangleRayT() < max(12.0, viewDist * 0.02))
                    continue;
                if (batch.cutoff <= 0.0) {
                    q.CommitNonOpaqueTriangleHit();
                } else {
                    float alpha = SampleCutoutAlpha(prim, q.CandidateTriangleBarycentrics());
                    if (alpha >= batch.cutoff)
                        q.CommitNonOpaqueTriangleHit();
                }
            }
        }
        if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
            lit += 1.0;
    }

    float vis = lit / float(samples);
    outVis[px] = float4(vis, vis, vis, 1.0);
}

groupshared float4 s_filterPos[14][14];
groupshared float4 s_filterNormVis[12][12]; // xyz = normal, w = rawVis.r when valid else -1.0

[numthreads(8, 8, 1)]
void Filter(uint3 id : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID) {
    int2 size = int2(dims.xy);
    int2 tileOrigin = int2(gid.xy * 8u);
    uint linearIdx = gtid.y * 8u + gtid.x;

    // 1. Collaboratively load 14x14 posValid halo (8x8 + 2 filter radius + 1 normal radius).
    for (uint i = linearIdx; i < 196u; i += 64u) {
        uint ly = i / 14u;
        uint lx = i - ly * 14u;
        int2 coord = clamp(tileOrigin - 3 + int2(int(lx), int(ly)), int2(0, 0), size - 1);
        s_filterPos[ly][lx] = posValid.Load(int3(coord, 0));
    }
    GroupMemoryBarrierWithGroupSync();

    // 2. Collaboratively reconstruct normals and load rawVis for the 12x12 filter tile.
    for (uint i = linearIdx; i < 144u; i += 64u) {
        uint ly = i / 12u;
        uint lx = i - ly * 12u;
        int2 unclamped = tileOrigin - 2 + int2(int(lx), int(ly));
        int2 q = clamp(unclamped, int2(0, 0), size - 1);
        float4 qv = rawVis.Load(int3(q, 0));
        float3 qn = float3(0.0, 0.0, 1.0);
        if (qv.a >= 0.5) {
            float3 qp = s_filterPos[ly + 1u][lx + 1u].xyz;
            // Fast shared-memory normal reconstruction for all interior pixels; exact fallback on
            // the 2-pixel screen border so clamped neighbor offsets stay bit-identical.
            if (unclamped.x > 0 && unclamped.x < size.x - 1 && unclamped.y > 0 && unclamped.y < size.y - 1) {
                float4 l = s_filterPos[ly + 1u][lx];
                float4 r = s_filterPos[ly + 1u][lx + 2u];
                float4 u = s_filterPos[ly][lx + 1u];
                float4 d = s_filterPos[ly + 2u][lx + 1u];
                bool vl = l.w > 0.5, vr = r.w > 0.5, vu = u.w > 0.5, vd = d.w > 0.5;
                float3 toCam = normalize(cameraBias.xyz - qp);
                if (!(vl || vr) || !(vu || vd)) {
                    qn = toCam;
                } else {
                    float3 dx = vr && (!vl || length(r.xyz - qp) < length(qp - l.xyz)) ? (r.xyz - qp) : (qp - l.xyz);
                    float3 dy = vd && (!vu || length(d.xyz - qp) < length(qp - u.xyz)) ? (d.xyz - qp) : (qp - u.xyz);
                    float3 cn = cross(dx, dy);
                    float n2 = dot(cn, cn);
                    if (n2 < 1e-12 || !all(isfinite(cn))) {
                        qn = toCam;
                    } else {
                        cn *= rsqrt(n2);
                        if (dot(cn, toCam) < 0.0)
                            cn = -cn;
                        qn = cn;
                    }
                }
            } else {
                qn = ReconstructNormal(q, qp, size);
            }
        }
        s_filterNormVis[ly][lx] = float4(qn, qv.a >= 0.5 ? qv.r : -1.0);
    }
    GroupMemoryBarrierWithGroupSync();

    if (id.x >= dims.x || id.y >= dims.y)
        return;
    int2 px = int2(id.xy);
    uint cx = gtid.x + 2u;
    uint cy = gtid.y + 2u;
    float4 centerNV = s_filterNormVis[cy][cx];
    if (centerNV.w < 0.0) {
        outVis[px] = rawVis.Load(int3(px, 0));
        return;
    }

    if (sunDirTan.w <= 1e-5) {
        outVis[px] = float4(centerNV.w, centerNV.w, centerNV.w, 1.0);
        return;
    }

    float3 p = s_filterPos[cy + 1u][cx + 1u].xyz;
    float3 n = centerNV.xyz;
    float viewDist = length(p - cameraBias.xyz);
    float planeEps = max(0.3, viewDist * 0.0025);
    float distEps = max(3.0, viewDist * 0.02);

    static const float kKernel[5] = { 0.0625, 0.25, 0.375, 0.25, 0.0625 };
    float sum = 0.0;
    float weightSum = 0.0;

    [unroll]
    for (int dy = -2; dy <= 2; ++dy) {
        [unroll]
        for (int dx = -2; dx <= 2; ++dx) {
            uint sx = uint(int(cx) + dx);
            uint sy = uint(int(cy) + dy);
            float4 qnv = s_filterNormVis[sy][sx];
            if (qnv.w < 0.0)
                continue;
            float3 qp = s_filterPos[sy + 1u][sx + 1u].xyz;
            float3 delta = qp - p;
            float planeDist = abs(dot(delta, n));
            float worldDist = length(delta);
            float normW = pow(saturate(dot(n, qnv.xyz)), 8.0);
            float w = kKernel[dx + 2] * kKernel[dy + 2]
                    * normW
                    * exp(-planeDist / planeEps)
                    * exp(-worldDist / distEps);
            sum += qnv.w * w;
            weightSum += w;
        }
    }

    float vis = weightSum > 1e-5 ? (sum / weightSum) : centerNV.w;
    outVis[px] = float4(vis, vis, vis, 1.0);
}
