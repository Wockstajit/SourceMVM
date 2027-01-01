// ============================================================================
// RtAiDenoiserPack.hlsl — Unified SM 6.5 Input-Packing & Re-Composite Shaders
// for NVIDIA DLSS Ray Reconstruction (DLSS-RR) and AMD FSR Ray Regeneration
// (FidelityFX Denoiser 1.2.1).
//
// Compiles cleanly under SM 6.5 (NO -enable-16bit-types, -WX clean):
//   dxc.exe -T cs_6_5 -O3 -WX -E PackDlssRrInputsCS     RtAiDenoiserPack.hlsl
//   dxc.exe -T cs_6_5 -O3 -WX -E PackFsrRrInputsCS      RtAiDenoiserPack.hlsl
//   dxc.exe -T cs_6_5 -O3 -WX -E CompositeFsrRrOutputCS RtAiDenoiserPack.hlsl
//   dxc.exe -T cs_6_5 -O3 -WX -E FinalizeDlssRrOutputCS RtAiDenoiserPack.hlsl
//
// Physically exact handling of:
//   - CS2 [0..0.1] separate-FOV viewmodel depth remapping into camera depth
//   - Sky pixel guide values (DLSS-RR diffuseAlbedo=(0.5,0.5,0.5), N=0, hit=65504;
//     FSR-RR linearDepth=1e6 passthrough outside linearDepthBounds)
//   - Dual-lobe EnvBRDF specular albedo F_traced (base + wet clearcoat/puddle)
//   - Linear-HDR energy conservation & hue-preserving firefly clamping
//   - Pixel-space MV (prevUv-currUv)*dims for DLSS-RR and 3D MV (prevUv-currUv, dViewZ) for FSR-RR
// ============================================================================

#include "RtLightingAbi.h"

static const float RT_AI_FP16_MAX = 65504.0;

// Pack flags (must match RT_AI_PACK_FLAG_* in RtAiDenoiser.h)
static const uint AI_FLAG_HAS_DIRECT_DIFF      = 1u << 0;
static const uint AI_FLAG_HAS_DIRECT_SPEC      = 1u << 1;
static const uint AI_FLAG_HAS_SUN_UNSHADOWED   = 1u << 2;
static const uint AI_FLAG_HAS_SUN_PENUMBRA     = 1u << 3;
static const uint AI_FLAG_HAS_SUN_TRANSLUCENCY = 1u << 4;
static const uint AI_FLAG_HAS_GI_DIFFUSE       = 1u << 5;
static const uint AI_FLAG_HAS_REFL_SPEC        = 1u << 6;
static const uint AI_FLAG_HAS_EMISSIVE         = 1u << 7;
static const uint AI_FLAG_HAS_COAT_MAPS        = 1u << 8;
static const uint AI_FLAG_HAS_PREV_VIEWZ       = 1u << 9;
static const uint AI_FLAG_AO_PRE_APPLIED       = 1u << 10;
static const uint AI_FLAG_COMPOSITE_SPECULAR   = 1u << 11;
static const uint AI_FLAG_EEVEE_MODE           = 1u << 12;
static const uint AI_FLAG_HAS_SPEC_DOMAIN_MASK = 1u << 13;
static const uint AI_FLAG_PRESERVE_SKY_OUT     = 1u << 14;
static const uint AI_FLAG_HAS_SKY_IN_COLOR     = 1u << 15;

cbuffer FrameParamsCB : register(b0, space0) {
    RtLightingFrameParams g_frame;
};

cbuffer AiDenoiserPackCB : register(b1, space0) {
    uint   g_flags;
    uint   g_width;
    uint   g_height;
    uint   g_debugView; // RT_AI_VIEW_* in RtAiDenoiser.h
    float4 g_stabilityParams; // x = reuse, y = store still color, z = still projection, w = store raw rays
    float4 g_tuningParams;     // x=fireflyMaxLuma, y=giBounceGain, z=specIntensity, w=preExposure
    float4 g_roughnessFade;    // x=rFadeStart, y=rFadeEnd, z=coatRoughFloor, w=worldUnitScale
};

// 20 SRV slots (t0..t19, space0) — shared root signature across all 4 entry points
Texture2D<float4> g_srv0  : register(t0,  space0); // Pack: diffuseAo          | CompFsr: denDirectDiff  | FinDlss: dlssOutHdr
Texture2D<float4> g_srv1  : register(t1,  space0); // Pack: specF0Metal        | CompFsr: denDirectSpec  | FinDlss: unused
Texture2D<float4> g_srv2  : register(t2,  space0); // Pack: normalRough        | CompFsr: denIndirDiff   | FinDlss: unused
Texture2D<float4> g_srv3  : register(t3,  space0); // Pack: coatNormWeight     | CompFsr: denIndirSpec   | FinDlss: unused
Texture2D<float4> g_srv4  : register(t4,  space0); // Pack: coatRoughF0Aniso   | CompFsr: diffuseAo      | FinDlss: unused
Texture2D<uint>   g_srv5  : register(t5,  space0); // Pack: matMetaNg          | CompFsr: unused         | FinDlss: matMetaNg
Texture2D<float>  g_srv6  : register(t6,  space0); // Pack: viewZ              | CompFsr: viewZ          | FinDlss: viewZ
Texture2D<float>  g_srv7  : register(t7,  space0); // Pack: prevViewZ          | CompFsr: denSunVis      | FinDlss: sunPenumbra
Texture2D<float>  g_srv8  : register(t8,  space0); // Pack: rawDepth           | CompFsr: unused         | FinDlss: unused
Texture2D<float4> g_srv9  : register(t9,  space0); // Pack: motionVec          | CompFsr: specAlbedo     | FinDlss: motion (pixels)
Texture2D<float4> g_srv10 : register(t10, space0); // Pack: emissive           | CompFsr: emissive       | FinDlss: emissive
Texture2D<float4> g_srv11 : register(t11, space0); // Pack: directDiffuse      | CompFsr: sunUnshadowed  | FinDlss: unused
Texture2D<float4> g_srv12 : register(t12, space0); // Pack: directSpecular     | CompFsr: sunTranslucency| FinDlss: unused
Texture2D<float4> g_srv13 : register(t13, space0); // Pack: sunUnshadowedHdr   | CompFsr: unused         | FinDlss: unused
Texture2D<float>  g_srv14 : register(t14, space0); // Pack: sunPenumbra        | CompFsr: unused         | FinDlss: unused
Texture2D<float4> g_srv15 : register(t15, space0); // Pack: sunTranslucency    | CompFsr: unused         | FinDlss: sunTranslucency
Texture2D<float4> g_srv16 : register(t16, space0); // Pack and FinDlss: giDiffuseHitDist
Texture2D<float4> g_srv17 : register(t17, space0); // Pack and FinDlss: reflSpecHitDist
Texture2D<uint>   g_srv18 : register(t18, space0); // Pack: specDomainMask     | CompFsr: unused         | FinDlss: specDomainMask
Texture2D<float4> g_srv19 : register(t19, space0); // Pack: previous raw ray luminance, material key, viewZ

// 10 UAV slots (u0..u9, space0) — uniform RWTexture2D<float4> (D3D12 legal for write-only stores
// to RGBA16F / R10G10B10A2_UNORM / RG16F / R32F / R16F UAVs; unwritten channels discarded cleanly).
RWTexture2D<float4> g_uav0 : register(u0, space0); // DLSS: noisyColor     | FSR: mv3D               | Comp/Fin: outLitOpaqueHdr
RWTexture2D<float4> g_uav1 : register(u1, space0); // DLSS: diffAlbedo     | FSR: normalsOct10A2     | FinDlss: still history
RWTexture2D<float4> g_uav2 : register(u2, space0); // DLSS: specAlbedo     | FSR: diffAlbedo         | Comp/Fin: (unused)
RWTexture2D<float4> g_uav3 : register(u3, space0); // DLSS: normalsRough   | FSR: specAlbedo         | Comp/Fin: (unused)
RWTexture2D<float4> g_uav4 : register(u4, space0); // DLSS: roughness      | FSR: linearDepth (R32F) | FinDlss:  outSunVis (R16F)
RWTexture2D<float4> g_uav5 : register(u5, space0); // DLSS: depth (R32F)   | FSR: domLightHit (R16F) | Comp/Fin: (unused)
RWTexture2D<float4> g_uav6 : register(u6, space0); // DLSS: mvPx (RG16F)   | FSR: directDiffDemod    | Comp/Fin: (unused)
RWTexture2D<float4> g_uav7 : register(u7, space0); // DLSS: specHit (R16F) | FSR: directSpecDemod    | Comp/Fin: (unused)
RWTexture2D<float4> g_uav8 : register(u8, space0); // DLSS: diffHit (R16F) | FSR: indirectDiffHit    | Comp/Fin: (unused)
RWTexture2D<float4> g_uav9 : register(u9, space0); // FinDlss: new raw ray history | FSR: indirectSpecHit

// ============================================================================
// Math & Sanitization Helpers
// ============================================================================
float Luminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 SanitizeRgb(float3 c) {
    if (!all(isfinite(c)))
        return float3(0.0, 0.0, 0.0);
    return max(c, 0.0);
}

float3 ClampLumaHuePreserving(float3 rgb, float maxLuma) {
    rgb = SanitizeRgb(rgb);
    if (maxLuma <= 0.0)
        return min(rgb, 65000.0);
    float l = Luminance(rgb);
    if (l > maxLuma) {
        float excess     = l - maxLuma;
        float knee       = max(maxLuma * 0.15, 0.01);
        float compressed = maxLuma + (excess * knee) / (knee + excess);
        rgb *= (compressed / max(l, 1e-6));
    }
    return min(rgb, 65000.0);
}

bool IsSkyViewZ(float z) {
    return !isfinite(z) || z <= 0.0 || z >= 50000.0;
}

float3 SafeNormalize(float3 v, float3 fallback) {
    float l2 = dot(v, v);
    if (!all(isfinite(v)) || l2 <= 1e-10)
        return fallback;
    return v * rsqrt(l2);
}

// Analytical GGX EnvBRDF (matches NVIDIA DLSS-RR SpecularAlbedo spec & RtReflections.hlsl)
float3 EnvBRDFApprox(float3 f0, float linearRoughness, float NdotV) {
    float4 c0   = float4(-1.0, -0.0275, -0.572, 0.022);
    float4 c1   = float4( 1.0,  0.0425,  1.04, -0.04);
    float4 r    = linearRoughness * c0 + c1;
    float  a004 = min(r.x * r.x, exp2(-9.28 * saturate(NdotV))) * r.x + r.y;
    float2 ab   = float2(-1.04, 1.04) * a004 + r.zw;
    return saturate(f0 * ab.x + saturate(50.0 * f0.g) * ab.y);
}

float3 FresnelSchlick(float3 f0, float NdotV) {
    float m  = 1.0 - saturate(NdotV);
    float m2 = m * m;
    return f0 + (1.0 - f0) * (m2 * m2 * m);
}

// Octahedral encoding in [0, 1] matching NrdPackNormalRoughness10A2 & AMD FFX Denoiser 1.2.1
float4 PackOctNormalRoughnessMat10A2(float3 nWorld, float linearRoughness, uint matId2Bit) {
    float3 n = SafeNormalize(nWorld, float3(0.0, 0.0, 1.0));
    float  invL1 = 1.0 / (abs(n.x) + abs(n.y) + abs(n.z));
    float2 oct = n.xy * invL1;
    if (n.z < 0.0) {
        oct = (1.0 - abs(oct.yx)) * float2(oct.x >= 0.0 ? 1.0 : -1.0, oct.y >= 0.0 ? 1.0 : -1.0);
    }
    float2 encOct = saturate(oct * 0.5 + 0.5);
    float  encR   = saturate(linearRoughness);
    float  encId  = float(matId2Bit & 3u) * (1.0 / 3.0);
    return float4(encOct.x, encOct.y, encR, encId);
}

// Reconstruct world position respecting CS2 world vs [0, 0.1] viewmodel depth projection.
float3 ReconstructWorldPos(int2 px, int2 dims, float rawDepth, float viewZ, bool isViewmodel) {
    float2 uv  = (float2(px) + 0.5) / max(float2(dims), float2(1.0, 1.0));
    float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    if (isViewmodel) {
        float  vmMax = max(g_frame.depthParams.w, 1e-4);
        float4 h     = mul(g_frame.vmInvViewProj, float4(ndc, saturate(rawDepth / vmMax), 1.0));
        float4 eye   = mul(g_frame.vmInvViewProj, float4(0.0, 0.0, 1.0, 0.0));
        if (abs(h.w) > 1e-8 && abs(eye.w) > 1e-8 && all(isfinite(h)) && all(isfinite(eye))) {
            return g_frame.cameraPosAndTime.xyz + (h.xyz / h.w) - (eye.xyz / eye.w);
        }
    }
    float4 hMid = mul(g_frame.invViewProj, float4(ndc, 0.5, 1.0));
    if (abs(hMid.w) > 1e-6 && all(isfinite(hMid))) {
        float3 dir = (hMid.xyz / hMid.w) - g_frame.cameraPosAndTime.xyz;
        float  l2  = dot(dir, dir);
        if (l2 > 1e-10 && all(isfinite(dir))) {
            float3 rayDir   = dir * rsqrt(l2);
            float  cosTheta = max(dot(rayDir, g_frame.cameraForwardAndFov.xyz), 0.05);
            return g_frame.cameraPosAndTime.xyz + rayDir * (viewZ / cosTheta);
        }
    }
    return g_frame.cameraPosAndTime.xyz + g_frame.cameraForwardAndFov.xyz * viewZ;
}

// Remaps CS2 [0..0.1] viewmodel depth into main-camera [0..1] normalized HW depth so DLSS-RR
// never mistakes a foreground weapon at rawDepth=0.05 for far reversed-Z background!
float RemapDepthForDlss(int2 px, int2 dims, float rawDepth, float viewZ, bool isViewmodel, bool reversedZ) {
    float nearP = max(g_frame.cameraUpAndNear.w, 0.1);
    if (!isViewmodel) {
        float span  = max(g_frame.depthParams.y, 1e-6);
        float normD = saturate((rawDepth - g_frame.depthParams.x) / span);
        bool rawLooksEmpty = !isfinite(rawDepth) || (reversedZ ? (normD <= 1e-7) : (normD >= 1.0 - 1e-7));
        if (!rawLooksEmpty) {
            return clamp(normD, 1e-6, 0.999999);
        }
        float dAnalytic = saturate(nearP / max(viewZ, nearP));
        return reversedZ ? clamp(dAnalytic, 1e-6, 0.999999) : clamp(1.0 - dAnalytic, 1e-6, 0.999999);
    }

    float3 pVm  = ReconstructWorldPos(px, dims, rawDepth, viewZ, true);
    float4 clip = mul(g_frame.viewProj, float4(pVm, 1.0));
    float  dVm;
    if (clip.w > 1e-4 && all(isfinite(clip))) {
        dVm = saturate(clip.z / clip.w);
    } else {
        float dAnalytic = saturate(nearP / max(viewZ, nearP));
        dVm = reversedZ ? dAnalytic : (1.0 - dAnalytic);
    }
    return reversedZ ? clamp(dVm, 1e-4, 0.999999) : clamp(dVm, 1e-6, 0.9999);
}

// Analytical previous-frame linear ViewZ delta (PrevLinearDepth - CurrLinearDepth) for FSR-RR B channel.
float ComputeDeltaViewZ(int2 px, int2 dims, float viewZ, float2 mvUv, bool isViewmodel) {
    if (isViewmodel) {
        return 0.0;
    }
    if ((g_flags & AI_FLAG_HAS_PREV_VIEWZ) != 0u) {
        float2 currUv = (float2(px) + 0.5) / max(float2(dims), float2(1.0, 1.0));
        float2 prevUv = currUv + mvUv;
        if (all(prevUv > 0.0) && all(prevUv < 1.0)) {
            int2 pq = clamp(int2(prevUv * float2(dims)), int2(0, 0), dims - 1);
            float pz = g_srv7.Load(int3(pq, 0));
            if (!IsSkyViewZ(pz)) {
                return clamp(pz - viewZ, -65000.0, 65000.0);
            }
        }
    }
    float3 camDelta = g_frame.cameraPosAndTime.xyz - g_frame.prevCameraPosAndDt.xyz;
    if (dot(camDelta, camDelta) < 1e-6 && dot(mvUv, mvUv) < 1e-8) {
        return 0.0;
    }
    float4 prevMidH = mul(g_frame.prevInvViewProj, float4(0.0, 0.0, 0.5, 1.0));
    if (abs(prevMidH.w) < 1e-6 || !all(isfinite(prevMidH))) {
        return 0.0;
    }
    float3 prevDir = (prevMidH.xyz / prevMidH.w) - g_frame.prevCameraPosAndDt.xyz;
    float  prevL2  = dot(prevDir, prevDir);
    if (prevL2 < 1e-10 || !all(isfinite(prevDir))) {
        return 0.0;
    }
    float3 prevFwd = prevDir * rsqrt(prevL2);
    float3 worldP  = ReconstructWorldPos(px, dims, 0.5, viewZ, false);
    float  prevZ   = dot(worldP - g_frame.prevCameraPosAndDt.xyz, prevFwd);
    return (isfinite(prevZ) && prevZ > 0.05) ? clamp(prevZ - viewZ, -65000.0, 65000.0) : 0.0;
}

// Both SSR and DXR write the first-hit distance in world units, including
// fractions of a unit. Zero indicates a missing sample.
float WorldSpecHitDist(float d) {
    return isfinite(d) ? clamp(d, 0.0, RT_AI_FP16_MAX) : 0.0;
}

// Quality-tier-matched metallic roughness fade (exact parity with RtReflections.hlsl)
void ComputeEffectiveRoughnessFade(float metallic, out float effStart, out float effEnd) {
    uint quality = g_frame.modeAndFlags.x;
    if (quality == RT_QUALITY_OFFLINE) {
        effStart = 1.0;
        effEnd   = 1.01;
        return;
    }
    float metalStart = 0.52;
    float metalEnd   = 0.70;
    if (quality == RT_QUALITY_PERF) {
        metalStart = 0.36;
        metalEnd   = 0.52;
    } else if (quality >= RT_QUALITY_HIGH) {
        metalStart = 0.72;
        metalEnd   = 0.92;
    }
    float m = saturate(metallic);
    effStart = lerp(g_roughnessFade.x, max(g_roughnessFade.x, metalStart), m);
    effEnd   = max(lerp(g_roughnessFade.y, max(g_roughnessFade.y, metalEnd), m), effStart + 0.02);
}

// Dual-lobe specular albedo F_traced & active reflection lobe normal/roughness
void EvaluateSurfaceGuides(
    int2 px, int2 dims, float rawDepth, float viewZ, uint matMeta, bool isViewmodel,
    out float3 outDiffAlbedo, out float outMatAo,
    out float3 outSpecAlbedo, out float3 outActiveN, out float outActiveRough,
    out float outMetallic, out uint outMatId2Bit, out float3 outTracedWeight)
{
    float4 diffAo   = g_srv0.Load(int3(px, 0));
    float4 specF0M  = g_srv1.Load(int3(px, 0));
    float4 normR    = g_srv2.Load(int3(px, 0));

    outDiffAlbedo = saturate(SanitizeRgb(diffAo.rgb));
    outMatAo      = isfinite(diffAo.a) ? saturate(diffAo.a) : 1.0;

    float3 F0_base = saturate(SanitizeRgb(specF0M.rgb));
    outMetallic    = isfinite(specF0M.a) ? saturate(specF0M.a) : 0.0;

    float3 P = ReconstructWorldPos(px, dims, rawDepth, viewZ, isViewmodel);
    float3 V = SafeNormalize(g_frame.cameraPosAndTime.xyz - P, -g_frame.cameraForwardAndFov.xyz);

    float3 N_base = SafeNormalize(normR.xyz, V);
    if (dot(N_base, V) < -0.15) N_base = -N_base;
    float  r_base = isfinite(normR.w) ? clamp(normR.w, 0.02, 1.0) : 0.65;

    float  NdotV_base = saturate(dot(N_base, V));
    float3 F_base_brdf = EnvBRDFApprox(F0_base, r_base, NdotV_base);
    float3 F_coat_brdf = float3(0.0, 0.0, 0.0);
    float coatFade = 0.0;

    outActiveN     = N_base;
    outActiveRough = r_base;

    uint dmask = ((g_flags & AI_FLAG_HAS_SPEC_DOMAIN_MASK) != 0u) ? g_srv18.Load(int3(px, 0)) : 0u;

    if ((g_flags & AI_FLAG_HAS_COAT_MAPS) != 0u) {
        float4 coatNW = g_srv3.Load(int3(px, 0));
        float4 coatRF = g_srv4.Load(int3(px, 0));
        float  coatWeight = isfinite(coatNW.w) ? saturate(coatNW.w) : 0.0;
        if (coatWeight > 0.02) {
            float3 N_coat     = SafeNormalize(coatNW.xyz, N_base);
            if (dot(N_coat, V) < -0.15) N_coat = -N_coat;
            float  r_coat     = isfinite(coatRF.x) ? clamp(coatRF.x, max(g_roughnessFade.z, 0.015), 1.0) : r_base;
            float  puddleMask = isfinite(coatRF.w) ? saturate(coatRF.w) : 0.0;
            float  puddleF0   = lerp(0.0204, 0.036, puddleMask);
            float  coatF0s    = clamp(max(isfinite(coatRF.y) ? coatRF.y : 0.0204, puddleF0), 0.0204, 0.16);
            float3 coatF0     = float3(coatF0s, coatF0s, coatF0s);
            float  NdotV_coat = saturate(dot(N_coat, V));
            float  F_coat_val = FresnelSchlick(coatF0, NdotV_coat).x;

            F_coat_brdf = coatWeight * EnvBRDFApprox(coatF0, r_coat, NdotV_coat);
            float submerged = lerp(1.0, 0.12, saturate(max(puddleMask, coatWeight * 0.85)) * (1.0 - outMetallic));
            F_base_brdf = (1.0 - coatWeight * F_coat_val) * EnvBRDFApprox(F0_base * submerged, r_base, NdotV_base);
            coatFade = 1.0 - smoothstep(g_roughnessFade.x, g_roughnessFade.y, r_coat);

            // Match the actual first-hit layer. Interpolating a rough stone
            // normal with a smooth film describes a ray we never traced.
            bool useCoat = (g_flags & AI_FLAG_HAS_SPEC_DOMAIN_MASK) != 0u
                         ? (dmask & RT_SPEC_MASK_COAT_LOBE) != 0u
                         : (coatWeight > 0.25 && r_coat < r_base);
            if (useCoat) {
                outActiveN = N_coat;
                outActiveRough = r_coat;
            }
        }
    }

    outSpecAlbedo = saturate(F_base_brdf + F_coat_brdf);
    float fadeStart, fadeEnd;
    ComputeEffectiveRoughnessFade(outMetallic, fadeStart, fadeEnd);
    float baseFade = 1.0 - smoothstep(fadeStart, fadeEnd, r_base);
    // Keep the substrate on the smooth fallback when only the coat
    // was traced. ResolveReflectionsCS uses the same split for SVGF.
    if ((g_flags & AI_FLAG_HAS_SPEC_DOMAIN_MASK) == 0u)
        outTracedWeight = outSpecAlbedo * (1.0 - smoothstep(fadeStart, fadeEnd, outActiveRough));
    else if ((dmask & RT_SPEC_MASK_GLASS) != 0u)
        outTracedWeight = outSpecAlbedo;
    else if ((dmask & RT_SPEC_MASK_DUAL) != 0u)
        outTracedWeight = outSpecAlbedo * max(baseFade, coatFade);
    else if ((dmask & RT_SPEC_MASK_COAT_LOBE) != 0u)
        outTracedWeight = F_coat_brdf * coatFade;
    else
        outTracedWeight = F_base_brdf * baseFade;

    // 2-bit material domain ID matching NrdPackNormalRoughness10A2 & FSR-RR material type
    outMatId2Bit = 0u;
    if (isViewmodel || (dmask & RT_SPEC_MASK_VIEWMODEL) != 0u)
        outMatId2Bit = 1u;
    else if ((dmask & (RT_SPEC_MASK_COAT_LOBE | RT_SPEC_MASK_GLASS)) != 0u || (matMeta & RT_GBUF_FLAG_GLASS_PROXY) != 0u)
        outMatId2Bit = 2u;
    else if ((matMeta & RT_GBUF_FLAG_FOLIAGE) != 0u)
        outMatId2Bit = 3u;
}

// ----------------------------------------------------------------------------
// Trimmed-Top-1 Depth/Ng/Domain-Gated 4-Tap L1-Cached Spatial Firefly Suppressor
//   - Drops the single brightest cardinal neighbor (max1) when >= 2 valid
//     neighbors exist, anchoring the ceiling to max2 + sigmaScale * stdL + minFloor.
//   - Crushes isolated 1x1 & adjacent-pair 100x-500x sky-doorway / lamp spikes
//     on dark APC, metal counters, ceiling rafters, and wet puddles while keeping
//     1px bright specular edges, mirrors, and >=3px highlights 100% intact!
//   - Unified 4-tap stride=1 cross stays 100% L1-resident inside 8x8 threadgroups
//     and early-outs with 0 neighbor loads whenever center luminance <= minFloor!
// ----------------------------------------------------------------------------
struct FireflyAccum {
    float sumL;
    float sumL2;
    float max1;
    float max2;
    float count;
};

FireflyAccum InitFireflyAccum() {
    FireflyAccum a;
    a.sumL = 0.0; a.sumL2 = 0.0;
    a.max1 = 0.0; a.max2 = 0.0;
    a.count = 0.0;
    return a;
}

void PushFireflySample(inout FireflyAccum a, float l) {
    a.sumL  += l;
    a.sumL2 += l * l;
    if (l >= a.max1)     { a.max2 = a.max1; a.max1 = l; }
    else if (l > a.max2) { a.max2 = l; }
    a.count += 1.0;
}

// Unpack snorm8x2 geometric normal N_g from RT_MatMeta_Ng[31:16] (matches RtSvgf/RtReflections)
float3 UnpackGBufGeoNormal(uint matMetaNg) {
    int ix = int((matMetaNg >> 16u) << 24u) >> 24;
    int iy = int(matMetaNg) >> 24;
    float2 o = max(float2(-1.0, -1.0), float2(ix, iy) * (1.0 / 127.0));
    float3 n = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    return SafeNormalize(n, float3(0.0, 0.0, 1.0));
}

bool NormalNeighborCompatible(float3 currN, float3 currNg, bool hasCurrNg,
                              float3 qN, uint qMeta, float minDotNoNg) {
    bool hasQNg = ((qMeta >> 16u) != 0u) || (qN.z > 0.5);
    if (hasCurrNg && hasQNg) {
        float3 qNg = UnpackGBufGeoNormal(qMeta);
        return (dot(currNg, qNg) >= 0.78) && (dot(currN, qN) >= 0.35);
    }
    return dot(currN, qN) >= minDotNoNg;
}

float FinishFireflyCeiling(FireflyAccum a, float sigmaScale, float refMaxScale, float minFloor, float hardCap) {
    if (a.count < 2.0)
        return -1.0;
    float trimSum, trimSum2, trimCount;
    if (a.count >= 3.0) {
        trimSum   = max(0.0, a.sumL  - a.max1);
        trimSum2  = max(0.0, a.sumL2 - a.max1 * a.max1);
        trimCount = a.count - 1.0;
    } else {
        // 2-neighbor thin geometry (1px ceiling trusses / steel railings): drop max1, anchor to max2
        trimSum   = a.max2;
        trimSum2  = a.max2 * a.max2;
        trimCount = 1.0;
    }
    float meanL   = trimSum / max(trimCount, 1.0);
    float varL    = max(0.0, trimSum2 / max(trimCount, 1.0) - meanL * meanL);
    float ceiling = max(a.max2 * refMaxScale, meanL + sigmaScale * sqrt(varL)) + minFloor;
    return (hardCap > 0.0) ? min(ceiling, hardCap) : ceiling;
}

uint DomainKeyFromMetaMask(uint matMeta, uint dmask) {
    uint key = dmask & (RT_SPEC_MASK_VIEWMODEL | RT_SPEC_MASK_COAT_LOBE | RT_SPEC_MASK_GLASS);
    if ((matMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u) key |= RT_SPEC_MASK_VIEWMODEL;
    if ((matMeta & RT_GBUF_FLAG_GLASS_PROXY) != 0u) key |= RT_SPEC_MASK_GLASS;
    return key;
}

static const float kGiRayFloor = 0.16;
static const float kSpecRayFloor = 0.06;
static const float kCheckerHole = -1.0;
static const float kNoReflection = -2.0;
static const uint kRaySkipMeta = RT_GBUF_FLAG_VIEWMODEL | RT_GBUF_FLAG_DYNAMIC_ACTOR |
    RT_GBUF_FLAG_SKINNED | RT_GBUF_FLAG_DISOCCLUDED | RT_GBUF_FLAG_FOLIAGE;

bool StaticRayReceiver(uint meta, uint mask) {
    return (meta & kRaySkipMeta) == 0u && (mask & RT_SPEC_MASK_DYNAMIC_HIT) == 0u;
}

uint RawRayKey(uint meta, uint mask) {
    uint layer = DomainKeyFromMetaMask(meta, mask) | (mask & RT_SPEC_MASK_DUAL);
    return (meta & RT_GBUF_CLASS_MASK) | (layer << 4u) |
           ((g_flags & AI_FLAG_HAS_GI_DIFFUSE) != 0u ? 1024u : 0u);
}

// Reproject the outlier test only. This never blends color into a moving
// frame. Read one matching texel so a bright neighbor cannot leak across a lip.
float2 PreviousRayLuminance(int2 px, int2 dims, float viewZ, float2 mvPx,
                            uint meta, uint mask, float2 current) {
    if (g_stabilityParams.x < 0.5 || !StaticRayReceiver(meta, mask) || !all(isfinite(mvPx)))
        return current;
    bool still = g_stabilityParams.z > 0.5;
    if (still && dot(mvPx, mvPx) >= 0.01) return current;

    // StaticVelocity outputs unjittered previous UV minus current UV.
    float2 prevCenter = float2(px) + 0.5 + mvPx +
                        g_frame.jitterAndShutter.zw - g_frame.jitterAndShutter.xy;
    if (any(prevCenter < 0.0) || any(prevCenter >= float2(dims))) return current;
    int2 q = int2(prevCenter);
    float4 prev = g_srv19.Load(int3(q, 0));
    if (!all(isfinite(prev)) || prev.w <= 0.0 || prev.z != float(RawRayKey(meta, mask)))
        return current;

    float expectedZ = viewZ;
    float extra = 0.0;
    if (!still) {
        // Linear view depth changes even under a pure turn. The last row of
        // the captured perspective matrix points along the prior view axis.
        float3 p = ReconstructWorldPos(px, dims, 0.5, viewZ, false);
        float3 prevFwd = SafeNormalize(g_frame.prevViewProj[3].xyz, g_frame.cameraForwardAndFov.xyz);
        expectedZ = dot(p - g_frame.prevCameraPosAndDt.xyz, prevFwd);
        if (!isfinite(expectedZ) || expectedZ <= 0.05) return current;
        // Allow for nearest-texel rounding on sloped receivers.
        float offset = length(prevCenter - (float2(q) + 0.5));
        extra = min(0.75, expectedZ * (6.0 * offset / max(float(dims.y), 1.0)));
    }
    if (abs(prev.w - expectedZ) > 0.0015 * expectedZ + extra) return current;

    // The performance checkerboard alternates every frame. A missing sample
    // is not a dark ray. For a skipped texel, check the preceding frame's
    // traced neighbors on this surface before suppressing a highlight.
    if (prev.y == kCheckerHole && current.y > kSpecRayFloor) {
        static const int2 taps[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
        [unroll]
        for (int k = 0; k < 4; ++k) {
            int2 t = q + taps[k];
            if (any(t < 0) || any(t >= dims)) continue;
            float4 neighbor = g_srv19.Load(int3(t, 0));
            if (neighbor.z == prev.z && neighbor.w > 0.0 && all(isfinite(neighbor)) &&
                abs(neighbor.w - prev.w) <= max(0.5, 0.02 * prev.w))
                prev.y = max(prev.y, neighbor.y);
        }
    }
    if (prev.y < 0.0) prev.y = current.y;
    return prev.xy;
}

// ============================================================================
// Entry 1: PackDlssRrInputsCS
//   Packs all SourceMVM G-Buffer & noisy RT channels into exact NVIDIA DLSS-RR
//   (DLSS-D) linear-HDR inputs in a single compute pass:
//     u0: packedNoisyColor       (RGBA16F)
//     u1: packedDiffuseAlbedo    (RGBA16F, sky=(0.5,0.5,0.5,1))
//     u2: packedSpecularAlbedo   (RGBA16F, EnvBRDF F_traced, sky=0)
//     u3: packedNormalsRoughness (RGBA16F, world N.xyz + rough.w, sky=0)
//     u4: packedRoughness        (R16F,    linear roughness)
//     u5: packedDepth            (R32F,    remapped HW depth [0..1])
//     u6: packedMotionVectorsPx  (RG16F,   pixel-space (prevUv-currUv)*dims)
//     u7: packedSpecHitDist      (R16F,    world specular hit dist, sky=65504)
//     u8: packedDiffHitDist      (R16F,    world diffuse hit dist,  sky=65504)
// ============================================================================
[numthreads(8, 8, 1)]
void PackDlssRrInputsCS(uint3 tid : SV_DispatchThreadID) {
    int2 dims = int2(g_width, g_height);
    int2 px   = int2(tid.xy);
    if (any(px >= dims))
        return;

    bool  reversedZ = (g_frame.depthParams.z > 0.5);
    float viewZ     = g_srv6.Load(int3(px, 0));
    float rawDepth  = g_srv8.Load(int3(px, 0));
    uint  matMeta   = g_srv5.Load(int3(px, 0));
    bool  isVm      = (matMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;

    float2 rawMvUv = g_srv9.Load(int3(px, 0)).xy;
    float2 mvUv    = all(isfinite(rawMvUv)) ? rawMvUv : float2(0.0, 0.0);
    float2 mvPx    = mvUv * float2(dims);

    if (IsSkyViewZ(viewZ)) {
        float3 skyColor = ((g_flags & (AI_FLAG_HAS_SKY_IN_COLOR | AI_FLAG_HAS_EMISSIVE))
                           == (AI_FLAG_HAS_SKY_IN_COLOR | AI_FLAG_HAS_EMISSIVE))
                        ? ClampLumaHuePreserving(g_srv10.Load(int3(px, 0)).rgb, 0.0)
                        : float3(0.0, 0.0, 0.0);
        g_uav0[px] = float4(skyColor, 1.0);
        g_uav1[px] = float4(0.5, 0.5, 0.5, 1.0); // DLSS-RR sky diffuse albedo guide (#382)
        g_uav2[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_uav3[px] = float4(0.0, 0.0, 0.0, 0.0); // DLSS-RR sky normal/roughness = 0
        g_uav4[px] = float4(1.0, 0.0, 0.0, 0.0);
        g_uav5[px] = float4(reversedZ ? 0.0 : 1.0, 0.0, 0.0, 0.0);
        g_uav6[px] = float4(mvPx, 0.0, 0.0);
        g_uav7[px] = float4(RT_AI_FP16_MAX, 0.0, 0.0, 0.0);
        g_uav8[px] = float4(RT_AI_FP16_MAX, 0.0, 0.0, 0.0);
        return;
    }

    float3 diffAlbedo, specAlbedo, activeN, tracedWeight;
    float  matAo, activeRough, metallic;
    uint   matId2Bit;
    EvaluateSurfaceGuides(
        px, dims, rawDepth, viewZ, matMeta, isVm,
        diffAlbedo, matAo, specAlbedo, activeN, activeRough, metallic, matId2Bit, tracedWeight);

    uint   currDmask  = ((g_flags & AI_FLAG_HAS_SPEC_DOMAIN_MASK) != 0u) ? g_srv18.Load(int3(px, 0)) : 0u;
    uint   currDomain = DomainKeyFromMetaMask(matMeta, currDmask);
    bool   hasCurrNg  = ((matMeta >> 16u) != 0u) || (activeN.z > 0.5);
    float3 currNg     = hasCurrNg ? UnpackGBufGeoNormal(matMeta) : activeN;
    float  hardCap    = (g_tuningParams.x > 0.0) ? g_tuningParams.x : 24.0;

    // 1. Direct Sun (pre-shadow linear HDR * raw visibility or stained-glass RGB transmittance)
    float3 sunHdr = float3(0.0, 0.0, 0.0);
    if ((g_flags & AI_FLAG_HAS_SUN_UNSHADOWED) != 0u) {
        float3 sunUnsh = SanitizeRgb(g_srv13.Load(int3(px, 0)).rgb);
        float3 sunFac  = float3(1.0, 1.0, 1.0);
        if ((g_flags & AI_FLAG_HAS_SUN_TRANSLUCENCY) != 0u) {
            sunFac = saturate(SanitizeRgb(g_srv15.Load(int3(px, 0)).rgb));
        } else if ((g_flags & AI_FLAG_HAS_SUN_PENUMBRA) != 0u) {
            float rawPen = g_srv14.Load(int3(px, 0));
            float vis    = (!isfinite(rawPen) || rawPen >= 65000.0) ? 1.0 : 0.0;
            sunFac = float3(vis, vis, vis);
        }
        sunHdr = sunUnsh * sunFac;
    }

    // 2. Direct Local Lights (ReSTIR DI), Indirect Diffuse GI (full-res 1x1 into AI denoiser),
    //    and Indirect Specular Reflections (with Perf checkerboard RT_SPEC_MASK_UNTRACED fill).
    bool hasDirectDiff = (g_flags & AI_FLAG_HAS_DIRECT_DIFF) != 0u;
    bool hasDirectSpec = (g_flags & AI_FLAG_HAS_DIRECT_SPEC) != 0u;
    bool hasGiDiff     = (g_flags & AI_FLAG_HAS_GI_DIFFUSE) != 0u;
    bool hasReflSpec   = (g_flags & AI_FLAG_HAS_REFL_SPEC) != 0u;

    float3 directDiffIrr = hasDirectDiff ? ClampLumaHuePreserving(g_srv11.Load(int3(px, 0)).rgb, hardCap) : float3(0.0, 0.0, 0.0);
    float3 directSpecRad = hasDirectSpec ? ClampLumaHuePreserving(g_srv12.Load(int3(px, 0)).rgb, hardCap) : float3(0.0, 0.0, 0.0);
    float3 giIrr         = float3(0.0, 0.0, 0.0);
    float  diffHitDist   = RT_AI_FP16_MAX;
    if (hasGiDiff) {
        float4 giSample = g_srv16.Load(int3(px, 0));
        giIrr = ClampLumaHuePreserving(giSample.rgb, hardCap);
        if (isfinite(giSample.a) && giSample.a > 0.0) {
            diffHitDist = clamp(giSample.a, 0.0, RT_AI_FP16_MAX);
        }
    }

    float3 reflDemod   = float3(0.0, 0.0, 0.0);
    float  specHitDist = RT_AI_FP16_MAX;
    bool   tracedPixel = false;
    bool   isUntraced  = false;
    if (hasReflSpec) {
        float4 reflSample = g_srv17.Load(int3(px, 0));
        reflDemod         = ClampLumaHuePreserving(reflSample.rgb, hardCap);
        float reflRawHit  = reflSample.a;

        // Perf half-res checkerboard fill: reconstruct RT_SPEC_MASK_UNTRACED pixels from 4-connected traced neighbors
        isUntraced = ((currDmask & RT_SPEC_MASK_UNTRACED) != 0u);
        if (isUntraced) {
            static const int2 kOff4[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
            float3 sumC = float3(0.0, 0.0, 0.0);
            float  sumH = 0.0, sumW = 0.0;
            [unroll]
            for (int k = 0; k < 4; ++k) {
                int2 q = clamp(px + kOff4[k], int2(0, 0), dims - 1);
                uint qDm = g_srv18.Load(int3(q, 0));
                if ((qDm & RT_SPEC_MASK_UNTRACED) != 0u)
                    continue;
                uint qMeta = g_srv5.Load(int3(q, 0));
                if (DomainKeyFromMetaMask(qMeta, qDm) != currDomain ||
                    ((qDm ^ currDmask) & RT_SPEC_MASK_DUAL) != 0u ||
                    ((qMeta ^ matMeta) & (RT_GBUF_CLASS_MASK | RT_GBUF_FLAG_DYNAMIC_ACTOR)) != 0u)
                    continue;
                float qz = g_srv6.Load(int3(q, 0));
                if (IsSkyViewZ(qz) || abs(qz - viewZ) > max(2.5, 0.06 * viewZ))
                    continue;
                float4 qNR = g_srv2.Load(int3(q, 0));
                float3 qN  = SafeNormalize(qNR.xyz, activeN);
                if ((currDomain & RT_SPEC_MASK_COAT_LOBE) != 0u && (g_flags & AI_FLAG_HAS_COAT_MAPS) != 0u)
                    qN = SafeNormalize(g_srv3.Load(int3(q, 0)).xyz, qN);
                float  nw  = pow(saturate(dot(activeN, qN)), 8.0);
                if (nw < 0.05)
                    continue;
                float4 qs = g_srv17.Load(int3(q, 0));
                if (!isfinite(qs.a) || qs.a <= 0.0) continue;
                sumC += ClampLumaHuePreserving(qs.rgb, hardCap) * nw;
                sumH += qs.a * nw;
                sumW += nw;
            }
            if (sumW > 1e-4) {
                reflDemod  = sumC / sumW;
                reflRawHit = sumH / sumW;
            }
        }

        specHitDist = WorldSpecHitDist(reflRawHit);
        // A ray into darkness is still a valid sample. A zero distance
        // means no ray was available, including a failed checkerboard fill.
        tracedPixel = specHitDist > 0.0;
    }

    // 3. Share the cardinal neighbor loads across the four light terms.
    float specT     = saturate((activeRough - 0.05) / 0.25);
    float minFlrDD  = 0.025;
    float minFlrDS  = lerp(0.030, 0.012, specT);

    float lDD   = hasDirectDiff ? Luminance(directDiffIrr) : 0.0;
    float lDS   = hasDirectSpec ? Luminance(directSpecRad) : 0.0;

    bool checkDD   = lDD   > minFlrDD;
    bool checkDS   = lDS   > minFlrDS;

    // Keep the same radiance response during pans and at rest. History
    // stores the raw sample, so a persistent highlight passes on frame two.
    float2 rayLum = float2(Luminance(giIrr), Luminance(reflDemod));
    float2 prevLum = rayLum;
    if (all(isfinite(rawMvUv)) && (rayLum.x > kGiRayFloor || rayLum.y > kSpecRayFloor))
        prevLum = PreviousRayLuminance(px, dims, viewZ, mvPx, matMeta, currDmask, rayLum);
    bool checkGI = hasGiDiff && rayLum.x > 6.0 * prevLum.x + kGiRayFloor;
    bool checkRefl = tracedPixel && rayLum.y > 6.0 * prevLum.y + kSpecRayFloor;
    if (checkDD || checkDS || checkGI || checkRefl) {
        // On the half-res checkerboard the actual rays are on diagonals.
        static const int2 taps[8] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1),
                                      int2(-1,-1), int2(1,-1), int2(-1,1), int2(1,1) };
        int tapCount = checkRefl && g_frame.modeAndFlags.x == RT_QUALITY_PERF ? 8 : 4;
        FireflyAccum accDD   = InitFireflyAccum();
        FireflyAccum accDS   = InitFireflyAccum();
        float2 maxRayLum = 0.0;
        uint2 rayNeighbors = 0u;
        float zTol   = max(3.0, 0.09 * viewZ);

        [loop]
        for (int k = 0; k < tapCount; ++k) {
            int2 q = clamp(px + taps[k], int2(0, 0), dims - 1);
            float qz = g_srv6.Load(int3(q, 0));
            if (IsSkyViewZ(qz) || abs(qz - viewZ) > zTol)
                continue;
            uint qMeta  = g_srv5.Load(int3(q, 0));
            uint qDmask = ((g_flags & AI_FLAG_HAS_SPEC_DOMAIN_MASK) != 0u) ? g_srv18.Load(int3(q, 0)) : 0u;
            if (DomainKeyFromMetaMask(qMeta, qDmask) != currDomain)
                continue;
            float4 qNR = g_srv2.Load(int3(q, 0));
            float3 qN  = SafeNormalize(qNR.xyz, activeN);
            if ((currDomain & RT_SPEC_MASK_COAT_LOBE) != 0u && (g_flags & AI_FLAG_HAS_COAT_MAPS) != 0u)
                qN = SafeNormalize(g_srv3.Load(int3(q, 0)).xyz, qN);
            if (!NormalNeighborCompatible(activeN, currNg, hasCurrNg, qN, qMeta, 0.68))
                continue;

            if (checkDD && k < 4)
                PushFireflySample(accDD, Luminance(ClampLumaHuePreserving(g_srv11.Load(int3(q, 0)).rgb, hardCap)));
            if (checkDS && k < 4)
                PushFireflySample(accDS, Luminance(ClampLumaHuePreserving(g_srv12.Load(int3(q, 0)).rgb, hardCap)));
            // A single supporting neighbor is enough to keep a real line
            // or glint. Never treat an unrelated surface as dark evidence.
            if ((checkGI || checkRefl) && any(q != px) && StaticRayReceiver(qMeta, qDmask) &&
                ((qMeta ^ matMeta) & RT_GBUF_CLASS_MASK) == 0u &&
                abs(qz - viewZ) <= max(0.5, 0.02 * viewZ)) {
                if (checkGI && k < 4) {
                    maxRayLum.x = max(maxRayLum.x, Luminance(SanitizeRgb(g_srv16.Load(int3(q, 0)).rgb)));
                    ++rayNeighbors.x;
                }
                if (checkRefl && (qDmask & RT_SPEC_MASK_UNTRACED) == 0u &&
                    ((qDmask ^ currDmask) & RT_SPEC_MASK_DUAL) == 0u) {
                    float4 qRay = g_srv17.Load(int3(q, 0));
                    if (qRay.a > 0.0) {
                        maxRayLum.y = max(maxRayLum.y, Luminance(SanitizeRgb(qRay.rgb)));
                        ++rayNeighbors.y;
                    }
                }
            }
        }

        if (checkGI && rayNeighbors.x >= 2u)
            giIrr *= RtIsolatedRayScale(rayLum.x, prevLum.x, maxRayLum.x, kGiRayFloor);
        if (checkRefl && rayNeighbors.y >= 2u)
            reflDemod *= RtIsolatedRayScale(rayLum.y, prevLum.y, maxRayLum.y, kSpecRayFloor);
        if (checkDD) {
            float cDD = FinishFireflyCeiling(accDD, 2.0, 1.40, minFlrDD, hardCap);
            if (cDD > 0.0 && lDD > cDD) directDiffIrr = ClampLumaHuePreserving(directDiffIrr, cDD);
        }
        if (checkDS) {
            float cDS = FinishFireflyCeiling(accDS, lerp(3.0, 1.9, specT), lerp(1.80, 1.40, specT), minFlrDS, hardCap);
            if (cDS > 0.0 && lDS > cDS) directSpecRad = ClampLumaHuePreserving(directSpecRad, cDS);
        }
    }

    float  aoMul = ((g_flags & AI_FLAG_AO_PRE_APPLIED) != 0u) ? 1.0 : matAo;
    float3 giHdr = hasGiDiff ? (giIrr * diffAlbedo * aoMul * max(g_tuningParams.y, 0.0)) : float3(0.0, 0.0, 0.0);

    // 4. Emissive (noise-free, never spatially clamped)
    float3 emissiveHdr = ((g_flags & AI_FLAG_HAS_EMISSIVE) != 0u)
                       ? SanitizeRgb(g_srv10.Load(int3(px, 0)).rgb)
                       : float3(0.0, 0.0, 0.0);

    // 5. Energy-conserving dual-lobe EnvBRDF reflection modulation & smooth fallback
    float3 baseLitHdr = sunHdr + directDiffIrr * diffAlbedo + directSpecRad + giHdr + emissiveHdr;
    float3 reflHdr    = float3(0.0, 0.0, 0.0);
    if (hasReflSpec) {
        float3 smoothIbl;
        if (metallic > 0.35 && tracedPixel) {
            smoothIbl = reflDemod * matAo;
        } else {
            float3 safeAlb = max(diffAlbedo, float3(0.18, 0.18, 0.18));
            float3 approxIrrad = min(baseLitHdr / safeAlb, float3(3.0, 3.0, 3.0));
            smoothIbl = approxIrrad * (0.45 * matAo);
        }
        float3 rayWeight = tracedPixel ? min(tracedWeight, specAlbedo) : 0.0;
        reflHdr = (rayWeight * reflDemod + (specAlbedo - rayWeight) * smoothIbl) * max(g_tuningParams.z, 0.0);
    }

    float3 combinedNoisy = ((g_flags & AI_FLAG_EEVEE_MODE) != 0u)
                         ? giHdr
                         : (baseLitHdr + reflHdr);
    combinedNoisy = ClampLumaHuePreserving(combinedNoisy, g_tuningParams.x);
    if (g_debugView == 2u)      combinedNoisy = giIrr;
    else if (g_debugView == 3u) combinedNoisy = reflDemod;
    else if (g_debugView == 4u) combinedNoisy = directSpecRad;

    float remappedDepth = RemapDepthForDlss(px, dims, rawDepth, viewZ, isVm, reversedZ);

    g_uav0[px] = float4(combinedNoisy, 1.0);
    g_uav1[px] = float4(diffAlbedo, matAo);
    g_uav2[px] = float4(specAlbedo, 1.0);
    g_uav3[px] = float4(activeN, activeRough);
    g_uav4[px] = float4(activeRough, 0.0, 0.0, 0.0);
    g_uav5[px] = float4(remappedDepth, 0.0, 0.0, 0.0);
    g_uav6[px] = float4(mvPx, 0.0, 0.0);
    g_uav7[px] = float4(specHitDist * g_roughnessFade.w, 0.0, 0.0, 0.0);
    g_uav8[px] = float4(diffHitDist * g_roughnessFade.w, 0.0, 0.0, 0.0);
}

// ============================================================================
// Entry 2: PackFsrRrInputsCS
//   Packs all SourceMVM G-Buffer & decoupled RT channels into exact AMD FSR
//   Ray Regeneration (FidelityFX Denoiser 1.2.1) inputs in a single pass:
//     u0: packedMotionVectors3D      (RGBA16F: RG=prevUv-currUv, B=dViewZ, A=1)
//     u1: packedNormalsOct10A2       (R10G10B10A2_UNORM: RG=octN, B=rough, A=matType/3)
//     u2: packedDiffuseAlbedo        (RGBA16F: linear non-encoded RGB, AO.a)
//     u3: packedSpecularAlbedo       (RGBA16F: linear non-encoded EnvBRDF F_traced)
//     u4: packedLinearDepth          (R32F:    +viewZ, sky=1e6 -> FFX passthrough)
//     u5: packedDominantLightHitDist (R16F:    [0, 65504], 65504=exposed)
//     u6: packedDirectDiffuseDemod   (RGBA16F: demodulated direct diffuse)
//     u7: packedDirectSpecularDemod  (RGBA16F: demodulated direct specular)
//     u8: packedIndirectDiffuseHit   (RGBA16F: demodulated indirect diffuse + world hitDist)
//     u9: packedIndirectSpecWorldHit (RGBA16F: demodulated indirect specular + world hitDist)
// ============================================================================
[numthreads(8, 8, 1)]
void PackFsrRrInputsCS(uint3 tid : SV_DispatchThreadID) {
    int2 dims = int2(g_width, g_height);
    int2 px   = int2(tid.xy);
    if (any(px >= dims))
        return;

    float viewZ    = g_srv6.Load(int3(px, 0));
    float rawDepth = g_srv8.Load(int3(px, 0));
    uint  matMeta  = g_srv5.Load(int3(px, 0));
    bool  isVm     = (matMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;

    float2 rawMvUv = g_srv9.Load(int3(px, 0)).xy;
    float2 mvUv    = all(isfinite(rawMvUv)) ? rawMvUv : float2(0.0, 0.0);

    if (IsSkyViewZ(viewZ)) {
        g_uav0[px] = float4(mvUv, 0.0, 1.0);
        g_uav1[px] = PackOctNormalRoughnessMat10A2(float3(0.0, 0.0, 1.0), 1.0, 0u);
        g_uav2[px] = float4(0.0, 0.0, 0.0, 1.0);
        g_uav3[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_uav4[px] = float4(1.0e6, 0.0, 0.0, 0.0); // Outside linearDepthBounds -> FFX passthrough
        g_uav5[px] = float4(RT_AI_FP16_MAX, 0.0, 0.0, 0.0);
        g_uav6[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_uav7[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_uav8[px] = float4(0.0, 0.0, 0.0, RT_AI_FP16_MAX);
        g_uav9[px] = float4(0.0, 0.0, 0.0, RT_AI_FP16_MAX);
        return;
    }

    float3 diffAlbedo, specAlbedo, activeN, tracedWeight;
    float  matAo, activeRough, metallic;
    uint   matId2Bit;
    EvaluateSurfaceGuides(
        px, dims, rawDepth, viewZ, matMeta, isVm,
        diffAlbedo, matAo, specAlbedo, activeN, activeRough, metallic, matId2Bit, tracedWeight);
    float4 baseNRFsr    = g_srv2.Load(int3(px, 0));
    float  baseRoughFsr = isfinite(baseNRFsr.w) ? clamp(baseNRFsr.w, 0.02, 1.0) : activeRough;
    bool   isCoatDomFsr = ((g_flags & AI_FLAG_HAS_COAT_MAPS) != 0u) && (g_srv3.Load(int3(px, 0)).w > 0.25);

    float dViewZ = ComputeDeltaViewZ(px, dims, viewZ, mvUv, isVm);

    uint   currDmask  = ((g_flags & AI_FLAG_HAS_SPEC_DOMAIN_MASK) != 0u) ? g_srv18.Load(int3(px, 0)) : 0u;
    uint   currDomain = DomainKeyFromMetaMask(matMeta, currDmask);
    bool   hasCurrNg  = ((matMeta >> 16u) != 0u) || (activeN.z > 0.5);
    float3 currNg     = hasCurrNg ? UnpackGBufGeoNormal(matMeta) : activeN;
    float  hardCap    = (g_tuningParams.x > 0.0) ? g_tuningParams.x : 24.0;

    bool hasDirectDiff = (g_flags & AI_FLAG_HAS_DIRECT_DIFF) != 0u;
    bool hasDirectSpec = (g_flags & AI_FLAG_HAS_DIRECT_SPEC) != 0u;
    bool hasGiDiff     = (g_flags & AI_FLAG_HAS_GI_DIFFUSE) != 0u;
    bool hasReflSpec   = (g_flags & AI_FLAG_HAS_REFL_SPEC) != 0u;

    // Direct Diffuse (already demodulated by diffuseAlbedo in RtDirectLight)
    float3 directDiff = hasDirectDiff ? ClampLumaHuePreserving(g_srv11.Load(int3(px, 0)).rgb, hardCap) : float3(0.0, 0.0, 0.0);

    // Direct Specular (clamped prior to demodulation by max(specAlbedo, 0.02))
    float3 rawDirectSpec = hasDirectSpec ? ClampLumaHuePreserving(g_srv12.Load(int3(px, 0)).rgb, hardCap) : float3(0.0, 0.0, 0.0);

    // Indirect Diffuse GI (demodulated irradiance + world hit distance)
    float3 giIrr       = float3(0.0, 0.0, 0.0);
    float  diffHitDist = RT_AI_FP16_MAX;
    if (hasGiDiff) {
        float4 giSample = g_srv16.Load(int3(px, 0));
        giIrr = ClampLumaHuePreserving(giSample.rgb, hardCap);
        if (isfinite(giSample.a) && giSample.a > 0.0) {
            diffHitDist = clamp(giSample.a, 0.0, RT_AI_FP16_MAX);
        }
    }

    // Indirect Specular Reflections (demodulated radiance + world hit distance + Perf checkerboard fill)
    float3 indirSpec   = float3(0.0, 0.0, 0.0);
    float  specHitDist = RT_AI_FP16_MAX;
    bool   isUntraced  = false;
    if (hasReflSpec) {
        float4 reflSample = g_srv17.Load(int3(px, 0));
        indirSpec         = ClampLumaHuePreserving(reflSample.rgb, hardCap);
        float reflRawHit  = reflSample.a;

        isUntraced = ((currDmask & RT_SPEC_MASK_UNTRACED) != 0u);
        if (isUntraced) {
            static const int2 kOff4Fsr[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
            float3 sumC = float3(0.0, 0.0, 0.0);
            float  sumH = 0.0, sumW = 0.0;
            [unroll]
            for (int k = 0; k < 4; ++k) {
                int2 q = clamp(px + kOff4Fsr[k], int2(0, 0), dims - 1);
                uint qDm = g_srv18.Load(int3(q, 0));
                if ((qDm & RT_SPEC_MASK_UNTRACED) != 0u)
                    continue;
                uint qMeta = g_srv5.Load(int3(q, 0));
                if (DomainKeyFromMetaMask(qMeta, qDm) != currDomain ||
                    ((qDm ^ currDmask) & RT_SPEC_MASK_DUAL) != 0u ||
                    ((qMeta ^ matMeta) & (RT_GBUF_CLASS_MASK | RT_GBUF_FLAG_DYNAMIC_ACTOR)) != 0u)
                    continue;
                float qz = g_srv6.Load(int3(q, 0));
                if (IsSkyViewZ(qz) || abs(qz - viewZ) > max(2.5, 0.06 * viewZ))
                    continue;
                float4 qNR = g_srv2.Load(int3(q, 0));
                float3 qN  = SafeNormalize(qNR.xyz, activeN);
                if ((currDomain & RT_SPEC_MASK_COAT_LOBE) != 0u && (g_flags & AI_FLAG_HAS_COAT_MAPS) != 0u)
                    qN = SafeNormalize(g_srv3.Load(int3(q, 0)).xyz, qN);
                float  nw  = pow(saturate(dot(activeN, qN)), 8.0);
                if (nw < 0.05)
                    continue;
                float4 qs = g_srv17.Load(int3(q, 0));
                if (!isfinite(qs.a) || qs.a <= 0.0) continue;
                sumC += ClampLumaHuePreserving(qs.rgb, hardCap) * nw;
                sumH += qs.a * nw;
                sumW += nw;
            }
            if (sumW > 1e-4) {
                indirSpec  = sumC / sumW;
                reflRawHit = sumH / sumW;
            }
        }
        specHitDist = WorldSpecHitDist(reflRawHit);
    }

    // Unified L1-cached 4-tap cardinal cross firefly suppressor for FSR-RR with exact minFloor early-out
    float specT     = saturate((activeRough - 0.05) / 0.25);
    float rT        = saturate((activeRough - 0.04) / 0.25);
    float minFlrDD  = 0.025;
    float minFlrDS  = lerp(0.030, 0.012, specT);
    float minFlrGI  = 0.020;
    float minFlrRef = lerp(0.035, 0.012, rT);

    float lDD   = hasDirectDiff ? Luminance(directDiff)    : 0.0;
    float lDS   = hasDirectSpec ? Luminance(rawDirectSpec) : 0.0;
    float lGI   = hasGiDiff     ? Luminance(giIrr)         : 0.0;
    float lRefl = (hasReflSpec && !isUntraced) ? Luminance(indirSpec) : 0.0;

    bool checkDD   = lDD   > minFlrDD;
    bool checkDS   = lDS   > minFlrDS;
    bool checkGI   = lGI   > minFlrGI;
    bool checkRefl = lRefl > minFlrRef;

    if (checkDD || checkDS || checkGI || checkRefl) {
        static const int2 kCross4Fsr[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
        FireflyAccum accDD   = InitFireflyAccum();
        FireflyAccum accDS   = InitFireflyAccum();
        FireflyAccum accGI   = InitFireflyAccum();
        FireflyAccum accSpec = InitFireflyAccum();
        float hitSum = 0.0, hitCnt = 0.0;
        float zTol   = max(3.0, 0.09 * viewZ);

        [loop]
        for (int k = 0; k < 4; ++k) {
            int2 q = clamp(px + kCross4Fsr[k], int2(0, 0), dims - 1);
            float qz = g_srv6.Load(int3(q, 0));
            if (IsSkyViewZ(qz) || abs(qz - viewZ) > zTol)
                continue;
            uint qMeta  = g_srv5.Load(int3(q, 0));
            uint qDmask = ((g_flags & AI_FLAG_HAS_SPEC_DOMAIN_MASK) != 0u) ? g_srv18.Load(int3(q, 0)) : 0u;
            if (DomainKeyFromMetaMask(qMeta, qDmask) != currDomain)
                continue;
            float4 qNR = g_srv2.Load(int3(q, 0));
            float3 qN  = SafeNormalize(qNR.xyz, activeN);
            if (!NormalNeighborCompatible(activeN, currNg, hasCurrNg, qN, qMeta, 0.68))
                continue;

            if (checkDD)
                PushFireflySample(accDD, Luminance(ClampLumaHuePreserving(g_srv11.Load(int3(q, 0)).rgb, hardCap)));
            if (checkDS)
                PushFireflySample(accDS, Luminance(ClampLumaHuePreserving(g_srv12.Load(int3(q, 0)).rgb, hardCap)));
            if (checkGI)
                PushFireflySample(accGI, Luminance(ClampLumaHuePreserving(g_srv16.Load(int3(q, 0)).rgb, hardCap)));

            if (checkRefl && (qDmask & RT_SPEC_MASK_UNTRACED) == 0u) {
                float qR = isfinite(qNR.w) ? clamp(qNR.w, 0.02, 1.0) : baseRoughFsr;
                bool coatOk = true;
                if ((g_flags & AI_FLAG_HAS_COAT_MAPS) != 0u) {
                    coatOk = ((g_srv3.Load(int3(q, 0)).w > 0.25) == isCoatDomFsr);
                }
                if (coatOk && abs(qR - baseRoughFsr) <= 0.25) {
                    float4 qs = g_srv17.Load(int3(q, 0));
                    PushFireflySample(accSpec, Luminance(ClampLumaHuePreserving(qs.rgb, hardCap)));
                    float qh = WorldSpecHitDist(qs.a);
                    if (qh > 0.0 && qh < 65000.0) {
                        hitSum += qh;
                        hitCnt += 1.0;
                    }
                }
            }
        }

        if (checkDD) {
            float cDD = FinishFireflyCeiling(accDD, 2.0, 1.40, minFlrDD, hardCap);
            if (cDD > 0.0 && lDD > cDD) directDiff = ClampLumaHuePreserving(directDiff, cDD);
        }
        if (checkDS) {
            float cDS = FinishFireflyCeiling(accDS, lerp(3.0, 1.9, specT), lerp(1.80, 1.40, specT), minFlrDS, hardCap);
            if (cDS > 0.0 && lDS > cDS) rawDirectSpec = ClampLumaHuePreserving(rawDirectSpec, cDS);
        }
        if (checkGI) {
            float cGI = FinishFireflyCeiling(accGI, 2.0, 1.35, minFlrGI, hardCap);
            if (cGI > 0.0 && lGI > cGI) giIrr = ClampLumaHuePreserving(giIrr, cGI);
        }
        if (checkRefl) {
            float cSpec = FinishFireflyCeiling(accSpec, lerp(3.5, 1.85, rT), lerp(2.0, 1.35, rT), minFlrRef, hardCap);
            if (cSpec > 0.0 && lRefl > cSpec) {
                indirSpec = ClampLumaHuePreserving(indirSpec, cSpec);
                if (lRefl > cSpec * 1.5 && hitCnt >= 2.0) {
                    specHitDist = min(specHitDist, hitSum / hitCnt);
                }
            }
        }
    }

    float3 directSpecDemod = hasDirectSpec
                           ? min(rawDirectSpec / max(specAlbedo, float3(0.02, 0.02, 0.02)), 65000.0)
                           : float3(0.0, 0.0, 0.0);
    float  aoMul     = ((g_flags & AI_FLAG_AO_PRE_APPLIED) != 0u) ? 1.0 : matAo;
    float3 indirDiff = hasGiDiff ? (giIrr * aoMul) : float3(0.0, 0.0, 0.0);

    // Dominant Light (Sun) hit distance: [0, 65504], 65504 = fully exposed
    float domLightHit = RT_AI_FP16_MAX;
    if ((g_flags & AI_FLAG_HAS_SUN_PENUMBRA) != 0u) {
        float rawPen = g_srv14.Load(int3(px, 0));
        domLightHit = (!isfinite(rawPen) || rawPen >= 65000.0)
                    ? RT_AI_FP16_MAX
                    : clamp(rawPen, 0.0, RT_AI_FP16_MAX - 4.0);
    }

    g_uav0[px] = float4(mvUv, dViewZ, 1.0);
    g_uav1[px] = PackOctNormalRoughnessMat10A2(activeN, activeRough, matId2Bit);
    g_uav2[px] = float4(diffAlbedo, matAo);
    g_uav3[px] = float4(specAlbedo, 1.0);
    g_uav4[px] = float4(max(viewZ, 0.01), 0.0, 0.0, 0.0);
    g_uav5[px] = float4(domLightHit, 0.0, 0.0, 0.0);
    g_uav6[px] = float4(directDiff, 1.0);
    g_uav7[px] = float4(directSpecDemod, 1.0);
    g_uav8[px] = float4(indirDiff, diffHitDist * g_roughnessFade.w);
    g_uav9[px] = float4(indirSpec, specHitDist * g_roughnessFade.w);
}

// ============================================================================
// Entry 3: CompositeFsrRrOutputCS
//   Re-modulates & composites AMD FSR Ray Regeneration denoised per-signal
//   outputs into unfogged linear HDR `u0` (outLitOpaqueHdr).
//     t0:  denoisedDirectDiffuse
//     t1:  denoisedDirectSpecular
//     t2:  denoisedIndirectDiffuse
//     t3:  denoisedIndirectSpecular
//     t4:  gbufDiffuseAo (linear DiffuseColor.rgb, AO.a)
//     t6:  gbufViewZ
//     t7:  denoisedSunVis (R16F [0..1])
//     t9:  packedSpecularAlbedo (EnvBRDF F_traced)
//     t10: gbufEmissive
//     t11: sunUnshadowedHdr
//     t12: sunTranslucency (optional stained glass RGB)
//     u0:  outLitOpaqueHdr (RGBA16F)
// ============================================================================
[numthreads(8, 8, 1)]
void CompositeFsrRrOutputCS(uint3 tid : SV_DispatchThreadID) {
    int2 dims = int2(g_width, g_height);
    int2 px   = int2(tid.xy);
    if (any(px >= dims))
        return;

    float viewZ = g_srv6.Load(int3(px, 0));
    if (IsSkyViewZ(viewZ)) {
        if ((g_flags & AI_FLAG_PRESERVE_SKY_OUT) == 0u) {
            float3 skyEmis = ((g_flags & AI_FLAG_HAS_EMISSIVE) != 0u)
                           ? SanitizeRgb(g_srv10.Load(int3(px, 0)).rgb)
                           : float3(0.0, 0.0, 0.0);
            g_uav0[px] = float4(min(skyEmis, 65000.0), 1.0);
        }
        return;
    }

    float3 diffAlbedo = saturate(SanitizeRgb(g_srv4.Load(int3(px, 0)).rgb));
    float3 specAlbedo = saturate(SanitizeRgb(g_srv9.Load(int3(px, 0)).rgb));

    float3 indirectDiffHdr = float3(0.0, 0.0, 0.0);
    if ((g_flags & AI_FLAG_HAS_GI_DIFFUSE) != 0u) {
        indirectDiffHdr = SanitizeRgb(g_srv2.Load(int3(px, 0)).rgb) * diffAlbedo * max(g_tuningParams.y, 0.0);
    }

    if ((g_flags & AI_FLAG_EEVEE_MODE) != 0u) {
        g_uav0[px] = float4(min(indirectDiffHdr, 65000.0), 1.0);
        return;
    }

    float3 directDiffHdr = ((g_flags & AI_FLAG_HAS_DIRECT_DIFF) != 0u)
                         ? (SanitizeRgb(g_srv0.Load(int3(px, 0)).rgb) * diffAlbedo)
                         : float3(0.0, 0.0, 0.0);

    float3 directSpecHdr = ((g_flags & AI_FLAG_HAS_DIRECT_SPEC) != 0u)
                         ? (SanitizeRgb(g_srv1.Load(int3(px, 0)).rgb) * max(specAlbedo, float3(0.02, 0.02, 0.02)))
                         : float3(0.0, 0.0, 0.0);

    float3 indirectSpecHdr = ((g_flags & (AI_FLAG_HAS_REFL_SPEC | AI_FLAG_COMPOSITE_SPECULAR))
                              == (AI_FLAG_HAS_REFL_SPEC | AI_FLAG_COMPOSITE_SPECULAR))
                           ? (SanitizeRgb(g_srv3.Load(int3(px, 0)).rgb) * specAlbedo * max(g_tuningParams.z, 0.0))
                           : float3(0.0, 0.0, 0.0);

    float3 sunHdr = float3(0.0, 0.0, 0.0);
    if ((g_flags & AI_FLAG_HAS_SUN_UNSHADOWED) != 0u) {
        float3 sunUnsh = SanitizeRgb(g_srv11.Load(int3(px, 0)).rgb);
        float  vis     = ((g_flags & AI_FLAG_HAS_SUN_PENUMBRA) != 0u)
                       ? saturate(g_srv7.Load(int3(px, 0)))
                       : 1.0;
        float3 sunFac  = float3(vis, vis, vis);
        if ((g_flags & AI_FLAG_HAS_SUN_TRANSLUCENCY) != 0u) {
            float3 trans = saturate(SanitizeRgb(g_srv12.Load(int3(px, 0)).rgb));
            sunFac = min(trans, float3(vis, vis, vis));
        }
        sunHdr = sunUnsh * sunFac;
    }

    float3 emissiveHdr = ((g_flags & AI_FLAG_HAS_EMISSIVE) != 0u)
                       ? SanitizeRgb(g_srv10.Load(int3(px, 0)).rgb)
                       : float3(0.0, 0.0, 0.0);

    float3 finalHdr = directDiffHdr + directSpecHdr + indirectDiffHdr + indirectSpecHdr + sunHdr + emissiveHdr;
    g_uav0[px] = float4(clamp(SanitizeRgb(finalHdr), 0.0, 65000.0), 1.0);
}

// ============================================================================
// Entry 4: FinalizeDlssRrOutputCS
//   Sanitizes DLSS-RR output (zero NaN/Inf/negative), respects sky preservation
//   when SkyBackdropCS runs post-denoiser, and populates outSunVis (u4) for
//   downstream Sync A MBOIT SmokeDirectAtlas when requested.
//     t0:  dlssOutputHdr
//     t6:  gbufViewZ
//     t7:  sunPenumbra (optional R16F)
//     u0:  outLitOpaqueHdr (RGBA16F)
//     u4:  outSunVis (optional R16F)
// ============================================================================
[numthreads(8, 8, 1)]
void FinalizeDlssRrOutputCS(uint3 tid : SV_DispatchThreadID) {
    int2 dims = int2(g_width, g_height);
    int2 px   = int2(tid.xy);
    if (any(px >= dims))
        return;

    float viewZ = g_srv6.Load(int3(px, 0));
    bool  isSky = IsSkyViewZ(viewZ);

    if ((g_flags & AI_FLAG_HAS_SUN_PENUMBRA) != 0u) {
        float rawPen = g_srv7.Load(int3(px, 0));
        float vis    = (isSky || !isfinite(rawPen) || rawPen >= 65000.0) ? 1.0 : 0.0;
        if (!isSky && (g_flags & AI_FLAG_HAS_SUN_TRANSLUCENCY) != 0u)
            vis = saturate(g_srv15.Load(int3(px, 0)).a);
        g_uav4[px] = float4(vis, 0.0, 0.0, 0.0);
    }

    // The pack dispatch is finished reading the preceding frame. Save
    // unfiltered inputs now, even after a camera move, without a second
    // history allocation or an in-place cross-thread read/write hazard.
    if (g_stabilityParams.w > 0.5) {
        uint meta = g_srv5.Load(int3(px, 0));
        uint mask = (g_flags & AI_FLAG_HAS_SPEC_DOMAIN_MASK) != 0u ? g_srv18.Load(int3(px, 0)) : 0u;
        float4 raw = 0.0;
        if (!isSky && StaticRayReceiver(meta, mask)) {
            float cap = g_tuningParams.x > 0.0 ? g_tuningParams.x : 24.0;
            if ((g_flags & AI_FLAG_HAS_GI_DIFFUSE) != 0u)
                raw.x = Luminance(ClampLumaHuePreserving(g_srv16.Load(int3(px, 0)).rgb, cap));
            raw.y = kNoReflection;
            if ((g_flags & AI_FLAG_HAS_REFL_SPEC) != 0u) {
                float4 spec = g_srv17.Load(int3(px, 0));
                if ((mask & RT_SPEC_MASK_UNTRACED) != 0u)
                    raw.y = kCheckerHole;
                else if (isfinite(spec.a) && spec.a > 0.0)
                    raw.y = Luminance(ClampLumaHuePreserving(spec.rgb, cap));
            }
            raw.zw = float2(float(RawRayKey(meta, mask)), viewZ);
        }
        g_uav9[px] = raw;
    }
    bool storeStill = g_stabilityParams.y > 0.5;
    if (isSky && (g_flags & AI_FLAG_PRESERVE_SKY_OUT) != 0u) {
        if (storeStill) g_uav1[px] = 0.0;
        return;
    }

    float3 dlssRgb = SanitizeRgb((g_debugView != 0u ? g_srv1.Load(int3(px, 0)) : g_srv0.Load(int3(px, 0))).rgb);
    if (storeStill) {
        uint meta = g_srv5.Load(int3(px, 0));
        uint spec = ((g_flags & AI_FLAG_HAS_SPEC_DOMAIN_MASK) != 0u) ? g_srv18.Load(int3(px, 0)) : 0u;
        float2 mv = g_srv9.Load(int3(px, 0)).xy;
        bool vm = (meta & RT_GBUF_FLAG_VIEWMODEL) != 0u;
        bool eligible = !isSky && viewZ > 0.0 && viewZ < 65000.0 && all(isfinite(mv)) &&
            (spec & RT_SPEC_MASK_DYNAMIC_HIT) == 0u &&
            (meta & (RT_GBUF_FLAG_DISOCCLUDED | RT_GBUF_FLAG_WATER | RT_GBUF_FLAG_FOLIAGE)) == 0u &&
            (vm || (meta & (RT_GBUF_FLAG_DYNAMIC_ACTOR | RT_GBUF_FLAG_SKINNED)) == 0u);
        // Each thread only reads and updates its own pixel. Signed depth
        // distinguishes weapon and world, even at the same linear depth.
        float signedZ = vm ? -viewZ : viewZ;
        if (eligible && g_stabilityParams.x > 0.5) {
            float4 prev = g_uav1[px];
            if (all(isfinite(prev)) && prev.a != 0.0) {
                float3 diff = abs(prev.rgb - dlssRgb);
                float contrast = max(diff.r, max(diff.g, diff.b)) /
                                 (0.01 + max(Luminance(prev.rgb), Luminance(dlssRgb)));
                float w = RtStillHistoryWeight(length(mv), abs(prev.a - signedZ), viewZ, contrast);
                dlssRgb = lerp(dlssRgb, prev.rgb, w);
            }
        }
        g_uav1[px] = float4(min(dlssRgb, 65000.0), eligible ? signedZ : 0.0);
    }
    g_uav0[px] = float4(min(dlssRgb, 65000.0), 1.0);
}
