// ============================================================================
// RtActorSkinMv.hlsl — Tier 1 GPU Actor Skinning, Viewmodel/Tier-2 Unpack,
// and Exact Per-Vertex Skinned Motion Vector Rasterization.
//
// Compiles cleanly under SM 6.5 (NO -enable-16bit-types):
//   dxc.exe -T cs_6_5 -O3 -E SkinActorsCS      RtActorSkinMv.hlsl
//   dxc.exe -T cs_6_5 -O3 -E CopyPrevVertsCS   RtActorSkinMv.hlsl
//   dxc.exe -T cs_6_5 -O3 -E UnpackViewmodelCS RtActorSkinMv.hlsl
//   dxc.exe -T vs_6_5 -O3 -E Tier1ActorVelocityVS RtActorSkinMv.hlsl
//   dxc.exe -T ps_6_5 -O3 -E Tier1ActorVelocityPS RtActorSkinMv.hlsl
// ============================================================================

#include "RtLightingAbi.h"

// 36 B immutable rest-pose skinned vertex (uploaded once per .vmdl_c model).
struct RestSkinVertex {
    float3 pos;               //  0..11: model-space bind-pose position
    float2 uv;                // 12..19: FP32 UV0
    uint   octNormal;         // 20..23: 16x16 snorm octahedral bind-pose normal
    uint   colorBlend;        // 24..27: R8G8B8A8 vertex tint / blend weight
    uint   packedBoneIndices; // 28..31: 4 x uint8 bone indices (0..255)
    uint   packedBoneWeights; // 32..35: 4 x uint8 UNORM weights (sum ~ 255)
};

// Per-dispatch constants for SkinActorsCS / CopyPrevVertsCS / UnpackViewmodelCS.
cbuffer SkinDispatchCB : register(b0) {
    uint  g_restVertOffset;  // starting vertex in g_restVerts
    uint  g_dstVertOffset;   // starting vertex in g_outCurrVerts
    uint  g_vertCount;       // number of vertices to process
    uint  g_boneOffset;      // starting bone matrix in g_bonePalettes
    uint  g_boneCount;       // clamped bone count for this actor (>= 1)
    uint  g_actorFlags;      // RT_INST_FLAG_* (e.g. RT_INST_FLAG_STALE_REANCHOR)
    uint  g_unpackMode;      // UnpackViewmodelCS: 0 = 12B pos-only float4 tex, 1 = 24B packed uint4 tex
    uint  g_uniformMatId;    // fallback material id for unpacked verts
    RtFloat3x4 g_reanchorDelta; // rigid world delta applied when RT_INST_FLAG_STALE_REANCHOR is set
};

// Shared per-frame constants (560 B, canonical RtLightingAbi.h layout).
cbuffer FrameParamsCB : register(b1) {
    RtLightingFrameParams g_frame;
};

// Per-draw constants for Tier1ActorVelocityVS / Tier1ActorVelocityPS.
cbuffer VelocityDrawCB : register(b2) {
    uint  g_velCurrVertOffset; // base vertex offset in g_currVerts
    uint  g_velPrevVertOffset; // base vertex offset in g_prevVerts
    uint  g_velIndexOffset;    // starting index in g_indices (0 if non-indexed)
    uint  g_velDrawFlags;      // bit0=indexed, bit1=hasPrevPose, bit2=isViewmodel, bit3=disoccluded
    RtFloat4x4 g_velCurrViewProj; // world or viewmodel unjittered curr ViewProj
    RtFloat4x4 g_velPrevViewProj; // world or viewmodel unjittered prev ViewProj
    RtFloat3x4 g_velCurrToPrev;   // rigid fallback delta when !hasPrevPose
    float4     g_velDepthEps;     // x=absMinEps(1.5), y=relEps(0.004), z=vmDepthScale, w=unused
};

// 48 B explicit row-major 3x4 bone matrix matching C++ RtFloat3x4 (3 x float4 rows).
// Avoids DXC dropping the `row_major` qualifier on bare StructuredBuffer<row_major float3x4>.
struct SkinBoneMatrix {
    float4 r0; // (R00, R01, R02, Tx)
    float4 r1; // (R10, R11, R12, Ty)
    float4 r2; // (R20, R21, R22, Tz)
};

// Compute inputs / outputs
StructuredBuffer<RestSkinVertex> g_restVerts       : register(t0);
StructuredBuffer<SkinBoneMatrix> g_bonePalettes    : register(t1);
Texture2D<float4>                g_vmPackedFloat   : register(t2); // 1024-wide RGBA32F pos-only SO transport
Texture2D<uint4>                 g_vmPackedUint    : register(t3); // 1024-wide RGBA32U 24B/vert SO transport

// Velocity raster inputs
StructuredBuffer<RayVertex>      g_currVertsSrv    : register(t4);
StructuredBuffer<RayVertex>      g_prevVertsSrv    : register(t5);
StructuredBuffer<uint>           g_indicesSrv      : register(t6);
Texture2D<float>                 g_sceneViewZ      : register(t7); // Resolved linear viewZ (R32F)

RWStructuredBuffer<RayVertex>    g_outCurrVerts    : register(u0);
RWStructuredBuffer<RayVertex>    g_outPrevVerts    : register(u1);
RWTexture2D<uint>                g_matMetaFlagsUav : register(u2); // Optional R32_UINT RT_MatMeta_Ng flag stamp

float3 MulPointBone(SkinBoneMatrix m, float3 p) {
    float4 p4 = float4(p, 1.0);
    return float3(dot(m.r0, p4), dot(m.r1, p4), dot(m.r2, p4));
}

float3 MulDirBone(SkinBoneMatrix m, float3 d) {
    return float3(dot(m.r0.xyz, d), dot(m.r1.xyz, d), dot(m.r2.xyz, d));
}

float3 MulPoint3x4(RtFloat3x4 m, float3 p) {
    return mul(m, float4(p, 1.0));
}

float3 MulDir3x4(RtFloat3x4 m, float3 d) {
    return float3(
        dot(m[0].xyz, d),
        dot(m[1].xyz, d),
        dot(m[2].xyz, d));
}

// ----------------------------------------------------------------------------
// 1. Tier 1 GPU Skinning (4-bone LBS + INST_STALE_REANCHOR off-frustum guard)
//    Writes directly into ping-pong actorVerts[frame & 1] (28 B RayVertex).
// ----------------------------------------------------------------------------
[numthreads(64, 1, 1)]
void SkinActorsCS(uint3 tid : SV_DispatchThreadID) {
    uint i = tid.x;
    if (i >= g_vertCount)
        return;

    RestSkinVertex src = g_restVerts[g_restVertOffset + i];
    float3 bindNormal = RtUnpackOctNormal(src.octNormal);

    uint b0 = (src.packedBoneIndices >>  0u) & 0xFFu;
    uint b1 = (src.packedBoneIndices >>  8u) & 0xFFu;
    uint b2 = (src.packedBoneIndices >> 16u) & 0xFFu;
    uint b3 = (src.packedBoneIndices >> 24u) & 0xFFu;

    uint maxBone = max(g_boneCount, 1u) - 1u;
    b0 = min(b0, maxBone);
    b1 = min(b1, maxBone);
    b2 = min(b2, maxBone);
    b3 = min(b3, maxBone);

    float w0 = float((src.packedBoneWeights >>  0u) & 0xFFu) * (1.0 / 255.0);
    float w1 = float((src.packedBoneWeights >>  8u) & 0xFFu) * (1.0 / 255.0);
    float w2 = float((src.packedBoneWeights >> 16u) & 0xFFu) * (1.0 / 255.0);
    float w3 = float((src.packedBoneWeights >> 24u) & 0xFFu) * (1.0 / 255.0);

    float wSum = w0 + w1 + w2 + w3;
    float3 skinnedPos = float3(0.0, 0.0, 0.0);
    float3 skinnedNrm = float3(0.0, 0.0, 0.0);

    if (wSum > 1e-4) {
        float invW = 1.0 / wSum;
        w0 *= invW; w1 *= invW; w2 *= invW; w3 *= invW;

        SkinBoneMatrix m0 = g_bonePalettes[g_boneOffset + b0];
        skinnedPos += w0 * MulPointBone(m0, src.pos);
        skinnedNrm += w0 * MulDirBone(m0, bindNormal);

        if (w1 > 0.0) {
            SkinBoneMatrix m1 = g_bonePalettes[g_boneOffset + b1];
            skinnedPos += w1 * MulPointBone(m1, src.pos);
            skinnedNrm += w1 * MulDirBone(m1, bindNormal);
        }
        if (w2 > 0.0) {
            SkinBoneMatrix m2 = g_bonePalettes[g_boneOffset + b2];
            skinnedPos += w2 * MulPointBone(m2, src.pos);
            skinnedNrm += w2 * MulDirBone(m2, bindNormal);
        }
        if (w3 > 0.0) {
            SkinBoneMatrix m3 = g_bonePalettes[g_boneOffset + b3];
            skinnedPos += w3 * MulPointBone(m3, src.pos);
            skinnedNrm += w3 * MulDirBone(m3, bindNormal);
        }
    } else {
        // Rigid fallback to root bone 0 for unskinned attachments / weapons.
        SkinBoneMatrix m0 = g_bonePalettes[g_boneOffset];
        skinnedPos = MulPointBone(m0, src.pos);
        skinnedNrm = MulDirBone(m0, bindNormal);
    }

    // Off-frustum / out-of-PVS re-anchor guard (RT_INST_FLAG_STALE_REANCHOR):
    // When CS2 skips SetupBones outside frustum, translate/rotate the last valid
    // skeleton pose rigidly to match live C_BaseEntity::m_vecAbsOrigin.
    if ((g_actorFlags & RT_INST_FLAG_STALE_REANCHOR) != 0u) {
        skinnedPos = MulPoint3x4(g_reanchorDelta, skinnedPos);
        skinnedNrm = MulDir3x4(g_reanchorDelta, skinnedNrm);
    }

    float nLenSq = dot(skinnedNrm, skinnedNrm);
    skinnedNrm = (nLenSq > 1e-10 && all(isfinite(skinnedNrm))) ? (skinnedNrm * rsqrt(nLenSq)) : float3(0.0, 0.0, 1.0);
    if (!all(isfinite(skinnedPos)))
        skinnedPos = float3(0.0, 0.0, 0.0);

    RayVertex dst;
    dst.pos        = skinnedPos;
    dst.uv         = src.uv;
    dst.octNormal  = RtPackOctNormal(skinnedNrm);
    dst.colorBlend = src.colorBlend;
    g_outCurrVerts[g_dstVertOffset + i] = dst;
}

// ----------------------------------------------------------------------------
// 2. First-Frame Prev-Buffer Seed (copies currVerts -> prevVerts on spawn)
// ----------------------------------------------------------------------------
[numthreads(64, 1, 1)]
void CopyPrevVertsCS(uint3 tid : SV_DispatchThreadID) {
    uint i = tid.x;
    if (i >= g_vertCount)
        return;
    g_outPrevVerts[g_dstVertOffset + i] = g_outCurrVerts[g_dstVertOffset + i];
}

// ----------------------------------------------------------------------------
// 3. Viewmodel & Tier-2 SO Unpack (Texture2D SHARED_NTHANDLE -> 28 B RayVertex)
//    Supports:
//      mode 0: 1024-wide RGBA32F (pos.xyz, 1.0) - compatible with EnvironmentRaySun
//      mode 1: 1024-wide RGBA32_UINT (1.5 texels/vert = 24 B/vert: pos.xyz, uv.xy, octNormal16|matId16)
//    Runs per-triangle (1 thread per triangle = 3 vertices) so face normals can
//    be synthesized cleanly for mode 0 position-only SO streams.
// ----------------------------------------------------------------------------
float3 UnpackOctNormal16(uint packed16) {
    int ix = int((packed16 & 0xFFu) << 24u) >> 24;
    int iy = int(((packed16 >> 8u) & 0xFFu) << 24u) >> 24;
    float2 o = max(float2(-1.0, -1.0), float2(ix, iy) * (1.0 / 127.0));
    float3 n = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    float lenSq = dot(n, n);
    return lenSq > 1e-10 ? (n * rsqrt(lenSq)) : float3(0.0, 0.0, 1.0);
}

uint LoadPackedUint32(uint wordIdx) {
    uint texelIdx = wordIdx >> 2u;
    uint lane     = wordIdx & 3u;
    int2 coord    = int2(texelIdx & 1023u, texelIdx >> 10u);
    uint4 texel   = g_vmPackedUint.Load(int3(coord, 0));
    if (lane == 0u) return texel.x;
    if (lane == 1u) return texel.y;
    if (lane == 2u) return texel.z;
    return texel.w;
}

[numthreads(64, 1, 1)]
void UnpackViewmodelCS(uint3 tid : SV_DispatchThreadID) {
    uint triIdx = tid.x;
    uint triCount = g_vertCount / 3u;
    if (triIdx >= triCount)
        return;

    uint baseV = triIdx * 3u;
    if (g_unpackMode == 0u) {
        // Position-only 1024-wide RGBA32F stream (EnvironmentRaySun compatible).
        float3 p0 = g_vmPackedFloat.Load(int3((baseV + 0u) & 1023u, (baseV + 0u) >> 10u, 0)).xyz;
        float3 p1 = g_vmPackedFloat.Load(int3((baseV + 1u) & 1023u, (baseV + 1u) >> 10u, 0)).xyz;
        float3 p2 = g_vmPackedFloat.Load(int3((baseV + 2u) & 1023u, (baseV + 2u) >> 10u, 0)).xyz;

        float3 fn = cross(p1 - p0, p2 - p0);
        float fn2 = dot(fn, fn);
        uint packedN = RtPackOctNormal(fn2 > 1e-12 ? (fn * rsqrt(fn2)) : float3(0.0, 0.0, 1.0));

        RayVertex v0; v0.pos = p0; v0.uv = float2(0.0, 0.0); v0.octNormal = packedN; v0.colorBlend = 0xFFFFFFFFu;
        RayVertex v1; v1.pos = p1; v1.uv = float2(1.0, 0.0); v1.octNormal = packedN; v1.colorBlend = 0xFFFFFFFFu;
        RayVertex v2; v2.pos = p2; v2.uv = float2(0.0, 1.0); v2.octNormal = packedN; v2.colorBlend = 0xFFFFFFFFu;

        g_outCurrVerts[g_dstVertOffset + baseV + 0u] = v0;
        g_outCurrVerts[g_dstVertOffset + baseV + 1u] = v1;
        g_outCurrVerts[g_dstVertOffset + baseV + 2u] = v2;
    } else {
        // 24 B/vert = 6 x uint32 words packed tightly across RGBA32_UINT 1024-wide texture:
        //   [0..2] = float3 pos, [3..4] = float2 fp32 uv, [5] = low16 octNormal16 | high16 drawMatId
        [unroll]
        for (uint k = 0u; k < 3u; ++k) {
            uint vIdx = baseV + k;
            uint wBase = vIdx * 6u;
            float3 pos = float3(
                asfloat(LoadPackedUint32(wBase + 0u)),
                asfloat(LoadPackedUint32(wBase + 1u)),
                asfloat(LoadPackedUint32(wBase + 2u)));
            float2 uv = float2(
                asfloat(LoadPackedUint32(wBase + 3u)),
                asfloat(LoadPackedUint32(wBase + 4u)));
            uint nrmMat = LoadPackedUint32(wBase + 5u);
            float3 n = UnpackOctNormal16(nrmMat & 0xFFFFu);

            RayVertex dst;
            dst.pos        = all(isfinite(pos)) ? pos : float3(0.0, 0.0, 0.0);
            dst.uv         = all(isfinite(uv))  ? uv  : float2(0.0, 0.0);
            dst.octNormal  = RtPackOctNormal(n);
            dst.colorBlend = (nrmMat >> 16u) & 0xFFFFu; // carry drawMatId in low16
            g_outCurrVerts[g_dstVertOffset + vIdx] = dst;
        }
    }
}

// ----------------------------------------------------------------------------
// 4. Tier 1 Skinned & Viewmodel Per-Vertex Motion Vector Rasterizer
//    Draws ping-pong (currVerts, prevVerts) with DepthBias + Linear-Z epsilon
//    guard into IN_MV (RG16F: prevUv - currUv).
// ----------------------------------------------------------------------------
struct VelVsOut {
    float4 svPos    : SV_Position;
    float4 clipCurr : TEXCOORD0;
    float4 clipPrev : TEXCOORD1;
    float2 viewZ    : TEXCOORD2; // x = currViewZ, y = prevViewZ
};

VelVsOut Tier1ActorVelocityVS(uint vertexId : SV_VertexID) {
    bool isIndexed   = (g_velDrawFlags & 1u) != 0u;
    bool hasPrevPose = (g_velDrawFlags & 2u) != 0u;

    uint localIdx = isIndexed ? g_indicesSrv[g_velIndexOffset + vertexId] : vertexId;
    float3 currPos = g_currVertsSrv[g_velCurrVertOffset + localIdx].pos;
    float3 prevPos = hasPrevPose
        ? g_prevVertsSrv[g_velPrevVertOffset + localIdx].pos
        : MulPoint3x4(g_velCurrToPrev, currPos);

    float4 clipCurr = mul(g_velCurrViewProj, float4(currPos, 1.0));
    float4 clipPrev = mul(g_velPrevViewProj, float4(prevPos, 1.0));

    // Linear view-space Z along each frame's own camera forward vector so fast flicks
    // never skew dViewZ = prevViewZ - currViewZ.
    float currViewZ = max(dot(currPos - g_frame.cameraPosAndTime.xyz, g_frame.cameraForwardAndFov.xyz), 0.05);
    float4 prevFarH = mul(g_frame.prevInvViewProj, float4(0.0, 0.0, g_frame.depthParams.z > 0.5 ? 0.0001 : 0.9999, 1.0));
    float  prevFarW = (prevFarH.w >= 0.0) ? max(prevFarH.w, 1e-6) : min(prevFarH.w, -1e-6);
    float3 prevDir  = (prevFarH.xyz / prevFarW) - g_frame.prevCameraPosAndDt.xyz;
    float  prevLen2 = dot(prevDir, prevDir);
    float3 prevFwd  = (prevLen2 > 1e-10 && all(isfinite(prevDir))) ? (prevDir * rsqrt(prevLen2)) : g_frame.cameraForwardAndFov.xyz;
    float  prevViewZ = max(dot(prevPos - g_frame.prevCameraPosAndDt.xyz, prevFwd), 0.05);
    if ((g_velDrawFlags & 4u) != 0u) {
        // Viewmodel space: use clip.w directly (matches viewmodel camera-relative linear depth).
        currViewZ = max(abs(clipCurr.w), 0.01);
        prevViewZ = max(abs(clipPrev.w), 0.01);
    }

    VelVsOut o;
    o.svPos    = clipCurr;
    o.clipCurr = clipCurr;
    o.clipPrev = clipPrev;
    o.viewZ    = float2(currViewZ, prevViewZ);
    return o;
}

float2 Tier1ActorVelocityPS(VelVsOut i) : SV_Target0 {
    int2 px = int2(i.svPos.xy);
    int2 dims = int2(g_frame.renderDims.xy);
    if (any(px < 0) || any(px >= dims))
        discard;

    // Linear-depth epsilon guard (#44 §4.1): prevents both Z-fighting self-rejection
    // and silhouette velocity leakage onto distant background geometry.
    float sceneZ = g_sceneViewZ.Load(int3(px, 0));
    float maxEps = max(g_velDepthEps.x, g_velDepthEps.y * max(sceneZ, 1.0));
    if (abs(i.viewZ.x - sceneZ) > maxEps)
        discard;

    if (i.clipCurr.w <= 1e-6 || i.clipPrev.w <= 1e-6)
        discard;

    float2 currUv = (i.clipCurr.xy / i.clipCurr.w) * float2(0.5, -0.5) + 0.5;
    float2 prevUv = (i.clipPrev.xy / i.clipPrev.w) * float2(0.5, -0.5) + 0.5;
    float2 mvUv   = prevUv - currUv;
    float  dViewZ = i.viewZ.y - i.viewZ.x;

    bool hasPrevPose = (g_velDrawFlags & 2u) != 0u;
    bool isViewmodel = (g_velDrawFlags & 4u) != 0u;
    bool disoccluded = (g_velDrawFlags & 8u) != 0u || !hasPrevPose;

    // The skin mesh can sit just behind an arm or a wall within the depth tolerance.
    // Keep the visible raster surface's motion in those pixels.
    uint surface = g_matMetaFlagsUav[px];
    if (((surface & RT_GBUF_FLAG_VIEWMODEL) != 0u) != isViewmodel ||
        (!isViewmodel && (surface & RT_GBUF_FLAG_DYNAMIC_ACTOR) == 0u) ||
        !all(isfinite(mvUv)) || !isfinite(dViewZ))
        discard;

    // Stamp dynamic/viewmodel/disoccluded flag bits into RT_MatMeta_Ng UAV if bound.
    // Bits [31:16] (octahedral N_g) and [3:0] (class) are preserved via atomic OR.
    uint stampBits = RT_GBUF_FLAG_DYNAMIC_ACTOR | RT_GBUF_FLAG_SKINNED;
    if (isViewmodel) stampBits |= RT_GBUF_FLAG_VIEWMODEL;
    if (disoccluded) stampBits |= RT_GBUF_FLAG_DISOCCLUDED;
    InterlockedOr(g_matMetaFlagsUav[px], stampBits);

    return mvUv;
}
