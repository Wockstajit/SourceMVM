// DXR 1.1 SM 6.5 (-T cs_6_5 -O3, zero 16-bit types) Phase 0 Live Diagnostic Renderer.
// Traces primary rays against the unified TLAS with bindless VPK PBR textures (space1),
// FP32 UVs, octahedral smooth normals, alpha-tested foliage, stained/clear glass, and
// canonical 8-bit InstanceMasks into a linear RGBA16F diagnostic output.

#include "RtLightingAbi.h"

cbuffer FrameParamsCb : register(b0, space0) {
    RtLightingFrameParams g_frame;
};

cbuffer DebugViewParamsCb : register(b1, space0) {
    uint4 g_debugParams; // x = RT_DEBUG_*, y = width, z = height, w = traceMask
};

RaytracingAccelerationStructure     g_scene      : register(t0, space0);
StructuredBuffer<RayMaterial>       g_materials  : register(t1, space0);
StructuredBuffer<RayInstanceInfo>   g_instances  : register(t2, space0);
StructuredBuffer<BlendMaterialMeta> g_blendMetas : register(t3, space0);

// SM 6.5 unbounded bindless descriptor tables
Texture2D<float4>                   g_tex[]      : register(t0, space1);
StructuredBuffer<RayVertex>         g_vbs[]      : register(t0, space2);
StructuredBuffer<uint>              g_ibs[]      : register(t0, space3);
ByteAddressBuffer                   g_triMats[]  : register(t0, space4);

RWTexture2D<float4>                 g_outDebug   : register(u0, space0);

// Static samplers covering all 5 D3D11 texture address modes (0..4)
SamplerState g_sampWrap       : register(s0, space0);
SamplerState g_sampMirror     : register(s1, space0);
SamplerState g_sampClamp      : register(s2, space0);
SamplerState g_sampBorder     : register(s3, space0);
SamplerState g_sampMirrorOnce : register(s4, space0);

float ApplyAddress1D(float c, uint mode, out bool borderOut) {
    borderOut = false;
    if (mode == 2u) {
        return saturate(c);
    }
    if (mode == 3u) {
        if (c < 0.0 || c > 1.0) {
            borderOut = true;
            return 0.0;
        }
        return c;
    }
    if (mode == 4u) {
        return saturate(abs(c));
    }
    if (mode == 1u) {
        float f = frac(c * 0.5) * 2.0;
        return f > 1.0 ? (2.0 - f) : f;
    }
    return frac(c);
}

float4 SampleBindlessTex(uint texIdx, float2 uv, uint addrU, uint addrV) {
    if (texIdx == RT_INVALID_TEX16) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }
    if (addrU == addrV) {
        if (addrU == 0u) return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_sampWrap, uv, 0.0);
        if (addrU == 1u) return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_sampMirror, uv, 0.0);
        if (addrU == 2u) return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_sampClamp, uv, 0.0);
        if (addrU == 3u) return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_sampBorder, uv, 0.0);
        if (addrU == 4u) return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_sampMirrorOnce, uv, 0.0);
        return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_sampWrap, uv, 0.0);
    }
    bool outU = false;
    bool outV = false;
    float2 addressed = float2(ApplyAddress1D(uv.x, addrU, outU), ApplyAddress1D(uv.y, addrV, outV));
    if (outU || outV) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    return g_tex[NonUniformResourceIndex(texIdx)].SampleLevel(g_sampClamp, addressed, 0.0);
}

uint ResolveTriMaterialId(RayInstanceInfo inst, uint primIdx) {
    uint matId = inst.uniformMatId;
    if (inst.triMatSrvIdx != RT_INVALID_INDEX) {
        matId = RtLoadTriMaterialId(g_triMats[NonUniformResourceIndex(inst.triMatSrvIdx)], primIdx);
    }
    uint matCount = max(g_frame.sceneCounts.y, 1u);
    return min(matId, matCount - 1u);
}

void FetchTriangleAttrs(
    RayInstanceInfo inst,
    uint primIdx,
    float2 bary,
    out float2 outUv,
    out float3 outSmoothNormal,
    out float3 outGeomNormal,
    out float4 outColorBlend) {

    uint i0 = inst.vertexOffset + primIdx * 3u + 0u;
    uint i1 = inst.vertexOffset + primIdx * 3u + 1u;
    uint i2 = inst.vertexOffset + primIdx * 3u + 2u;

    if ((inst.flags & RT_INST_FLAG_INDEXED) != 0u && inst.ibSrvIdx != RT_INVALID_INDEX) {
        i0 = g_ibs[NonUniformResourceIndex(inst.ibSrvIdx)][primIdx * 3u + 0u] + inst.vertexOffset;
        i1 = g_ibs[NonUniformResourceIndex(inst.ibSrvIdx)][primIdx * 3u + 1u] + inst.vertexOffset;
        i2 = g_ibs[NonUniformResourceIndex(inst.ibSrvIdx)][primIdx * 3u + 2u] + inst.vertexOffset;
    }

    RayVertex v0 = g_vbs[NonUniformResourceIndex(inst.vbSrvIdx)][i0];
    RayVertex v1 = g_vbs[NonUniformResourceIndex(inst.vbSrvIdx)][i1];
    RayVertex v2 = g_vbs[NonUniformResourceIndex(inst.vbSrvIdx)][i2];

    float w0 = 1.0 - bary.x - bary.y;
    float w1 = bary.x;
    float w2 = bary.y;

    outUv = v0.uv * w0 + v1.uv * w1 + v2.uv * w2;

    float3 n0 = RtUnpackOctNormal(v0.octNormal);
    float3 n1 = RtUnpackOctNormal(v1.octNormal);
    float3 n2 = RtUnpackOctNormal(v2.octNormal);
    float3 sn = n0 * w0 + n1 * w1 + n2 * w2;

    float3 gn = cross(v1.pos - v0.pos, v2.pos - v0.pos);
    float gnLenSq = dot(gn, gn);
    outGeomNormal = gnLenSq > 1e-12 ? (gn * rsqrt(gnLenSq)) : float3(0.0, 0.0, 1.0);

    float snLenSq = dot(sn, sn);
    outSmoothNormal = snLenSq > 1e-12 ? (sn * rsqrt(snLenSq)) : outGeomNormal;

    float4 c0 = RtUnpackRgba8(v0.colorBlend);
    float4 c1 = RtUnpackRgba8(v1.colorBlend);
    float4 c2 = RtUnpackRgba8(v2.colorBlend);
    outColorBlend = c0 * w0 + c1 * w1 + c2 * w2;
}

float3 MaterialClassPalette(uint matClass) {
    if (matClass == RT_MAT_CLASS_CONCRETE)      return float3(0.62, 0.62, 0.60);
    if (matClass == RT_MAT_CLASS_STONE_COBBLE)  return float3(0.55, 0.48, 0.40);
    if (matClass == RT_MAT_CLASS_ASPHALT)       return float3(0.20, 0.22, 0.26);
    if (matClass == RT_MAT_CLASS_WOOD)          return float3(0.58, 0.34, 0.14);
    if (matClass == RT_MAT_CLASS_DIRT_SAND)     return float3(0.76, 0.64, 0.38);
    if (matClass == RT_MAT_CLASS_GRASS_MUD)     return float3(0.28, 0.56, 0.20);
    if (matClass == RT_MAT_CLASS_METAL)         return float3(0.45, 0.58, 0.72);
    if (matClass == RT_MAT_CLASS_WEAPON_METAL)  return float3(0.25, 0.42, 0.85);
    if (matClass == RT_MAT_CLASS_GLASS)         return float3(0.18, 0.86, 0.92);
    if (matClass == RT_MAT_CLASS_WATER)         return float3(0.08, 0.44, 0.95);
    if (matClass == RT_MAT_CLASS_FOLIAGE_LEAF)  return float3(0.14, 0.82, 0.26);
    if (matClass == RT_MAT_CLASS_CLOTH_FABRIC)  return float3(0.84, 0.32, 0.42);
    if (matClass == RT_MAT_CLASS_SKIN)          return float3(0.92, 0.66, 0.54);
    if (matClass == RT_MAT_CLASS_PLASTIC_TILE)  return float3(0.78, 0.78, 0.88);
    if (matClass == RT_MAT_CLASS_EMISSIVE)      return float3(1.00, 0.88, 0.18);
    return float3(0.48, 0.42, 0.56); // RT_MAT_CLASS_DEFAULT
}

float3 InstanceMaskColor(RayInstanceInfo inst) {
    if ((inst.flags & RT_INST_FLAG_VIEWMODEL) != 0u)      return float3(0.95, 0.18, 0.18); // 0x10
    if ((inst.flags & RT_INST_FLAG_FP_BODY) != 0u)        return float3(0.95, 0.82, 0.16); // 0x08
    if ((inst.flags & RT_INST_FLAG_DYNAMIC_ACTOR) != 0u)  return float3(0.95, 0.48, 0.12); // 0x04
    if ((inst.flags & RT_INST_FLAG_EMISSIVE_ONLY) != 0u)  return float3(1.00, 0.94, 0.35); // 0x80
    if ((inst.flags & RT_INST_FLAG_STAINED_GLASS) != 0u)  return float3(0.88, 0.20, 0.88); // 0x20
    if ((inst.flags & RT_INST_FLAG_CLEAR_GLASS) != 0u)    return float3(0.14, 0.85, 0.95); // 0x40
    if ((inst.flags & RT_INST_FLAG_FOLIAGE) != 0u)        return float3(0.18, 0.92, 0.28); // 0x02 (animated)
    if ((inst.flags & RT_INST_FLAG_NON_OPAQUE) != 0u)     return float3(0.12, 0.65, 0.35); // 0x02 (static cutout)
    return float3(0.32, 0.48, 0.72);                                                       // 0x01 static opaque
}

float3 HitDistanceRamp(float hitT) {
    // Log-compressed perceptual depth ramp for Source unit ranges (0 .. 8192 units).
    float d = 1.0 - exp(-max(hitT, 0.0) / 768.0);
    float3 c0 = float3(0.98, 0.88, 0.38); // near: warm gold
    float3 c1 = float3(0.86, 0.32, 0.32); // mid-near: coral
    float3 c2 = float3(0.28, 0.24, 0.62); // mid-far: indigo
    float3 c3 = float3(0.05, 0.10, 0.20); // far: deep navy
    if (d < 0.33) return lerp(c0, c1, d * 3.0);
    if (d < 0.66) return lerp(c1, c2, (d - 0.33) * 3.0);
    return lerp(c2, c3, saturate((d - 0.66) * 3.0));
}

void BuildPrimaryRay(uint2 px, uint2 dims, out float3 origin, out float3 dir) {
    float2 uv = (float2(px) + 0.5) / float2(dims);
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);

    bool reversed = g_frame.depthParams.z > 0.5;
    float zNear = reversed ? 0.99 : 0.01;
    float zFar  = reversed ? 0.01 : 0.99;

    float4 hNear = mul(g_frame.invViewProj, float4(ndc, zNear, 1.0));
    float4 hFar  = mul(g_frame.invViewProj, float4(ndc, zFar, 1.0));

    if (abs(hNear.w) > 1e-7 && abs(hFar.w) > 1e-7) {
        float3 pNear = hNear.xyz / hNear.w;
        float3 pFar  = hFar.xyz / hFar.w;
        float3 delta = pFar - pNear;
        float lenSq = dot(delta, delta);
        if (lenSq > 1e-8 && all(isfinite(pNear)) && all(isfinite(delta))) {
            origin = pNear;
            dir = delta * rsqrt(lenSq);
            return;
        }
    }

    // Fallback: direct pinhole basis construction if invViewProj is uninitialized.
    float tanHalfY = max(g_frame.cameraForwardAndFov.w, 0.1);
    float aspect   = max(g_frame.cameraRightAndAspect.w, 0.1);
    origin = g_frame.cameraPosAndTime.xyz;
    dir = normalize(
        g_frame.cameraForwardAndFov.xyz +
        g_frame.cameraRightAndAspect.xyz * (ndc.x * tanHalfY * aspect) +
        g_frame.cameraUpAndNear.xyz * (ndc.y * tanHalfY));
}

float3 SkyMissColor(float3 dir) {
    float h = saturate(dir.z * 0.5 + 0.5);
    float3 ground = float3(0.06, 0.07, 0.09);
    float3 horizon = float3(0.45, 0.58, 0.72);
    float3 zenith = float3(0.12, 0.28, 0.58);
    if (dir.z < 0.0) {
        return lerp(ground, horizon, saturate(1.0 + dir.z * 3.0));
    }
    return lerp(horizon, zenith, pow(saturate(dir.z), 0.55));
}

[numthreads(8, 8, 1)]
void Main(uint3 id : SV_DispatchThreadID) {
    uint width = g_debugParams.y;
    uint height = g_debugParams.z;
    if (id.x >= width || id.y >= height) {
        return;
    }

    float3 rayOrigin;
    float3 rayDir;
    BuildPrimaryRay(id.xy, uint2(width, height), rayOrigin, rayDir);

    RayDesc ray;
    ray.Origin = rayOrigin;
    ray.Direction = rayDir;
    ray.TMin = 0.05;
    ray.TMax = 65536.0;

    uint traceMask = g_debugParams.w != 0u ? g_debugParams.w : RT_TRACE_REFLECTION_OPAQUE;
    uint instCount = g_frame.sceneCounts.x;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_scene, RAY_FLAG_NONE, traceMask, ray);

    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            uint instId = q.CandidateInstanceID();
            if (instId >= instCount) {
                continue;
            }
            RayInstanceInfo inst = g_instances[instId];
            uint matId = ResolveTriMaterialId(inst, q.CandidatePrimitiveIndex());
            RayMaterial mat = g_materials[matId];
            uint matFlags = RtMatFlags(mat);

            if ((matFlags & RT_MAT_FLAG_ALPHA_TEST) != 0u && mat.albedoTint.w > 0.0) {
                float2 uv;
                float3 sn, gn;
                float4 cb;
                FetchTriangleAttrs(inst, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), uv, sn, gn, cb);
                uint albedoTex = RtUnpackLo16(mat.albedo_normalTex);
                float alpha = SampleBindlessTex(albedoTex, uv, RtMatAddrU(mat), RtMatAddrV(mat)).a;
                if (alpha >= mat.albedoTint.w) {
                    q.CommitNonOpaqueTriangleHit();
                }
            } else {
                q.CommitNonOpaqueTriangleHit();
            }
        }
    }

    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
        g_outDebug[id.xy] = float4(SkyMissColor(rayDir), 0.0);
        return;
    }

    uint instId = q.CommittedInstanceID();
    if (instId >= instCount) {
        g_outDebug[id.xy] = float4(1.0, 0.0, 1.0, 1.0);
        return;
    }

    RayInstanceInfo inst = g_instances[instId];
    uint primIdx = q.CommittedPrimitiveIndex();
    float2 bary = q.CommittedTriangleBarycentrics();
    float hitT = q.CommittedRayT();

    float2 uv;
    float3 objSmoothN, objGeomN;
    float4 colorBlend;
    FetchTriangleAttrs(inst, primIdx, bary, uv, objSmoothN, objGeomN, colorBlend);

    float3x4 o2w = q.CommittedObjectToWorld3x4();
    float3 worldN = normalize(mul((float3x3)o2w, objSmoothN));
    if (!all(isfinite(worldN))) {
        worldN = float3(0.0, 0.0, 1.0);
    }
    if (dot(worldN, -rayDir) < 0.0) {
        worldN = -worldN;
    }

    uint matId = ResolveTriMaterialId(inst, primIdx);
    RayMaterial mat = g_materials[matId];
    uint matFlags = RtMatFlags(mat);
    uint matClass = RtMatClass(mat);
    uint addrU = RtMatAddrU(mat);
    uint addrV = RtMatAddrV(mat);

    uint albedoTex   = RtUnpackLo16(mat.albedo_normalTex);
    uint emissiveTex = RtUnpackHi16(mat.roughMetal_emissiveTex);
    uint albedo2Tex  = RtUnpackLo16(mat.albedo2_overrideIdx);

    float4 texSample = SampleBindlessTex(albedoTex, uv, addrU, addrV);
    float3 albedo = texSample.rgb * mat.albedoTint.rgb;

    if ((matFlags & RT_MAT_FLAG_TWO_WAY_BLEND) != 0u && albedo2Tex != RT_INVALID_TEX16) {
        float3 albedo2 = SampleBindlessTex(albedo2Tex, uv, addrU, addrV).rgb * mat.albedoTint.rgb;
        albedo = lerp(albedo, albedo2, saturate(colorBlend.a));
    }

    if ((matFlags & RT_MAT_FLAG_GLASS_STAINED) != 0u && emissiveTex != RT_INVALID_TEX16) {
        float4 glassCol = SampleBindlessTex(emissiveTex, uv, addrU, addrV);
        albedo = glassCol.rgb * mat.albedoTint.rgb;
    }

    float3 emissive = float3(0.0, 0.0, 0.0);
    if ((matFlags & RT_MAT_FLAG_EMISSIVE) != 0u) {
        float3 emSample = (emissiveTex != RT_INVALID_TEX16)
            ? SampleBindlessTex(emissiveTex, uv, addrU, addrV).rgb
            : float3(1.0, 1.0, 1.0);
        emissive = emSample * mat.emissiveHdr;
    }

    uint mode = g_debugParams.x;
    if (mode == RT_DEBUG_NONE) {
        mode = RT_DEBUG_VPK_ALBEDO;
    }

    float3 outColor = float3(0.0, 0.0, 0.0);
    float shadeCue = 0.65 + 0.35 * saturate(dot(worldN, -rayDir));

    if (mode == RT_DEBUG_VPK_ALBEDO) {
        outColor = albedo + emissive;
    } else if (mode == RT_DEBUG_WORLD_NORMAL) {
        outColor = worldN * 0.5 + 0.5;
    } else if (mode == RT_DEBUG_HIT_DISTANCE) {
        outColor = HitDistanceRamp(hitT);
    } else if (mode == RT_DEBUG_MATERIAL_CLASS) {
        outColor = MaterialClassPalette(matClass) * shadeCue;
    } else if (mode == RT_DEBUG_CUTOUT_ALPHA) {
        if ((inst.flags & RT_INST_FLAG_FOLIAGE) != 0u) {
            // Animated swaying foliage: bright emerald-gold weighted by sampled alpha
            outColor = lerp(float3(0.15, 0.55, 0.12), float3(0.45, 1.00, 0.22), texSample.a) * shadeCue;
        } else if ((matFlags & RT_MAT_FLAG_ALPHA_TEST) != 0u) {
            // Static cutout fences/grates/vines: vivid teal-green
            outColor = lerp(float3(0.05, 0.35, 0.32), float3(0.18, 0.92, 0.68), texSample.a) * shadeCue;
        } else if ((matFlags & RT_MAT_FLAG_GLASS_STAINED) != 0u) {
            outColor = albedo * 1.15;
        } else if ((matFlags & (RT_MAT_FLAG_GLASS_CLEAR | RT_MAT_FLAG_WATER)) != 0u) {
            outColor = float3(0.16, 0.65, 0.88) * shadeCue;
        } else {
            float luma = dot(albedo, float3(0.2126, 0.7152, 0.0722));
            outColor = float3(luma, luma, luma) * (0.28 * shadeCue);
        }
    } else if (mode == RT_DEBUG_INSTANCE_MASK) {
        outColor = InstanceMaskColor(inst) * shadeCue;
    } else {
        outColor = albedo + emissive;
    }

    g_outDebug[id.xy] = float4(outColor, 1.0);
}
