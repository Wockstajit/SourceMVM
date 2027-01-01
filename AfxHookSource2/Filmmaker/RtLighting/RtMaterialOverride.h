#pragma once
#ifndef AFX_RT_MATERIAL_OVERRIDE_H
#define AFX_RT_MATERIAL_OVERRIDE_H

#include "RtLightingAbi.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <d3d12.h>
#include <wrl/client.h>
#endif

namespace Filmmaker::RtLighting {

// ============================================================================
// Material Override Flags (stored asfloat in MaterialOverrideEntry::glassFoliage.w)
// ============================================================================
static constexpr uint32_t RT_MAT_OVR_FLAG_ACTIVE            = 1u << 0;
static constexpr uint32_t RT_MAT_OVR_FLAG_DISABLE_WETNESS   = 1u << 1;
static constexpr uint32_t RT_MAT_OVR_FLAG_FORCE_GLASS       = 1u << 2;
static constexpr uint32_t RT_MAT_OVR_FLAG_FORCE_FOLIAGE     = 1u << 3;
static constexpr uint32_t RT_MAT_OVR_FLAG_CUSTOM_ANISOTROPY = 1u << 4;
static constexpr uint32_t RT_MAT_OVR_FLAG_CUSTOM_GLASS      = 1u << 5;
static constexpr uint32_t RT_MAT_OVR_FLAG_CUSTOM_FOLIAGE    = 1u << 6;

// Auxiliary runtime flags for MaterialOverrideAuxCB::flagsAndCounts.x
static constexpr uint32_t RT_MAT_AUX_HAS_TLAS          = 1u << 0;
static constexpr uint32_t RT_MAT_AUX_HAS_WEATHER_COVER = 1u << 1;
static constexpr uint32_t RT_MAT_AUX_HAS_SHELTER_MAP   = 1u << 2;
static constexpr uint32_t RT_MAT_AUX_HAS_RAIN_MAPS     = 1u << 3;
static constexpr uint32_t RT_MAT_AUX_HAS_DROPLETS      = 1u << 4;
static constexpr uint32_t RT_MAT_AUX_HAS_WIND_FLUID    = 1u << 5;
static constexpr uint32_t RT_MAT_AUX_HAS_VM_PROBE_BUF  = 1u << 6;
static constexpr uint32_t RT_MAT_AUX_DXR_SKY_RAY       = 1u << 7;
static constexpr uint32_t RT_MAT_AUX_IS_RAINING           = 1u << 8;
static constexpr uint32_t RT_MAT_AUX_HAS_MAT_SLOT_LUT     = 1u << 9;
static constexpr uint32_t RT_MAT_AUX_HAS_ACTIVE_OVERRIDES = 1u << 10;

// Water dielectric Fresnel at normal incidence: ((1.333 - 1) / (1.333 + 1))^2
static constexpr float RT_WATER_F0 = 0.0204f;
static constexpr float RT_DEFAULT_GLASS_F0 = 0.14f;
static constexpr uint32_t RT_CLASS_OVERRIDE_SLOTS = 16u;
static constexpr uint32_t RT_PICK_OVERRIDE_FIRST_SLOT = RT_CLASS_OVERRIDE_SLOTS;
static constexpr uint32_t RT_PICK_OVERRIDE_MAX_SLOTS = RT_MAX_MATERIAL_OVERRIDES - RT_CLASS_OVERRIDE_SLOTS;
static constexpr uint32_t RT_MAX_FOOT_STEPS = 32u;

// Auxiliary GPU constant buffer (b2) shared between MaterialOverrideCS and VmExposureProbeCS.
struct MaterialOverrideAuxCB {
    RtFloat4x4 shelterMatrix;                 //   0..63: world -> top-down shelter clip
    RtFloat4   shelterInfo;                   //  64..79: x=ready(1/0), y=resolution, z=worldLift, w=worldUnitsPerTexel
    RtFloat4   coverLow;                      //  80..95: xyz=voxel min corner, w=ready(1/0)
    RtFloat4   coverScale;                    //  96..111: xyz=voxels per world unit, w=gustAmount
    RtFloat4   coverSize;                     // 112..127: xyz=voxel counts, w=rainIntensity (0..1)
    RtFloat4   windFluidWindow;               // 128..143: xy=min corner, zw=1/size
    RtUint4    flagsAndCounts;                // 144..159: x=RT_MAT_AUX_*, y=footStepCount, z=matLutCount, w=reserved
    RtFloat4   footSteps[RT_MAX_FOOT_STEPS];  // 160..671: xyz=step world pos, w=step clock time
    RtFloat4   footImpact[RT_MAX_FOOT_STEPS / 4u]; // 672..799: 4 impact strengths per float4
};
static_assert(sizeof(MaterialOverrideAuxCB) == 800, "MaterialOverrideAuxCB ABI must be 800 bytes");

// ============================================================================
// Pure CPU Math Mirrors (bit-exact contract with RtMaterialOverride.hlsl)
// ============================================================================

inline float RtClamp01(float v) {
    if (!std::isfinite(v)) return 0.0f;
    return std::clamp(v, 0.0f, 1.0f);
}

inline float RtMatSmoothstep(float edge0, float edge1, float x) {
    if (edge1 <= edge0) return x >= edge1 ? 1.0f : 0.0f;
    const float t = RtClamp01((x - edge0) / (edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

inline float RtLerp(float a, float b, float t) {
    return a + (b - a) * t;
}

inline RtFloat3 RtLerp3(const RtFloat3 &a, const RtFloat3 &b, float t) {
    return {RtLerp(a.x, b.x, t), RtLerp(a.y, b.y, t), RtLerp(a.z, b.z, t)};
}

inline float RtLuma(const RtFloat3 &c) {
    return c.x * 0.2126f + c.y * 0.7152f + c.z * 0.0722f;
}

inline float RtBitsToFloat(uint32_t u) {
    float f = 0.0f;
    static_assert(sizeof(float) == sizeof(uint32_t));
    std::memcpy(&f, &u, sizeof(float));
    return f;
}

inline uint32_t RtFloatToBits(float f) {
    uint32_t u = 0u;
    std::memcpy(&u, &f, sizeof(uint32_t));
    return u;
}

// 16-bit snorm8x2 octahedral normal packing matching G-Buffer o4[31:16] (#44).
// Suffixed O4 to avoid overload collision with RtGBufferMath.h's uint16_t hi16 helper.
inline uint32_t RtPackOctNormal8x2O4(const RtFloat3 &nIn) {
    float nx = nIn.x, ny = nIn.y, nz = nIn.z;
    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (!std::isfinite(len) || len < 1e-8f) {
        nx = 0.0f; ny = 0.0f; nz = 1.0f;
    } else {
        nx /= len; ny /= len; nz /= len;
    }
    const float invL1 = 1.0f / (std::fabs(nx) + std::fabs(ny) + std::fabs(nz));
    float ox = nx * invL1;
    float oy = ny * invL1;
    if (nz < 0.0f) {
        const float tx = (1.0f - std::fabs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
        const float ty = (1.0f - std::fabs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
        ox = tx;
        oy = ty;
    }
    const int32_t qx = std::clamp(int32_t(std::lround(ox * 127.0f)), -127, 127);
    const int32_t qy = std::clamp(int32_t(std::lround(oy * 127.0f)), -127, 127);
    const uint32_t bx = uint32_t(uint8_t(int8_t(qx)));
    const uint32_t by = uint32_t(uint8_t(int8_t(qy)));
    return (bx | (by << 8u)) << 16u;
}

inline RtFloat3 RtUnpackOctNormal8x2O4(uint32_t gbufO4) {
    const int8_t ix = int8_t((gbufO4 >> 16u) & 0xFFu);
    const int8_t iy = int8_t((gbufO4 >> 24u) & 0xFFu);
    float ox = (std::max)(-1.0f, float(ix) * (1.0f / 127.0f));
    float oy = (std::max)(-1.0f, float(iy) * (1.0f / 127.0f));
    float oz = 1.0f - std::fabs(ox) - std::fabs(oy);
    if (oz < 0.0f) {
        const float tx = (1.0f - std::fabs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
        const float ty = (1.0f - std::fabs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
        ox = tx;
        oy = ty;
    }
    const float invLen = 1.0f / std::sqrt(ox * ox + oy * oy + oz * oz);
    return {ox * invLen, oy * invLen, oz * invLen};
}

// Per-class canonical physical defaults (exact mirror of HLSL ClassBasePorosity / ClassBaseAnisotropy).
inline float DefaultClassPorosity(uint32_t matClass) {
    switch (matClass & 0x0Fu) {
    case RT_MAT_CLASS_CONCRETE:     return 0.80f;
    case RT_MAT_CLASS_STONE_COBBLE: return 0.75f;
    case RT_MAT_CLASS_ASPHALT:      return 0.85f;
    case RT_MAT_CLASS_WOOD:         return 0.70f;
    case RT_MAT_CLASS_DIRT_SAND:    return 0.90f;
    case RT_MAT_CLASS_GRASS_MUD:    return 0.88f;
    case RT_MAT_CLASS_METAL:        return 0.00f;
    case RT_MAT_CLASS_WEAPON_METAL: return 0.00f;
    case RT_MAT_CLASS_GLASS:        return 0.00f;
    case RT_MAT_CLASS_WATER:        return 0.00f;
    case RT_MAT_CLASS_FOLIAGE_LEAF: return 0.20f;
    case RT_MAT_CLASS_CLOTH_FABRIC: return 0.95f;
    case RT_MAT_CLASS_SKIN:         return 0.00f;
    case RT_MAT_CLASS_PLASTIC_TILE: return 0.12f;
    case RT_MAT_CLASS_EMISSIVE:     return 0.00f;
    default:                        return 0.50f;
    }
}

inline float DefaultClassAnisotropy(uint32_t matClass) {
    switch (matClass & 0x0Fu) {
    case RT_MAT_CLASS_WOOD:         return 0.45f;
    case RT_MAT_CLASS_WEAPON_METAL: return 0.28f;
    case RT_MAT_CLASS_METAL:        return 0.18f;
    default:                        return 0.00f;
    }
}

inline float DefaultClassCoatScale(uint32_t matClass) {
    switch (matClass & 0x0Fu) {
    case RT_MAT_CLASS_CLOTH_FABRIC: return 0.14f; // Fabric soaks deeply instead of turning mirror-glossy
    case RT_MAT_CLASS_DIRT_SAND:    return 0.24f; // Permeable soil stays rough damp earth outside standing puddles
    case RT_MAT_CLASS_GRASS_MUD:    return 0.20f; // Grass/turf/mud stays matte outside broken-up mud puddles
    case RT_MAT_CLASS_FOLIAGE_LEAF: return 0.60f;
    case RT_MAT_CLASS_SKIN:         return 0.45f;
    case RT_MAT_CLASS_EMISSIVE:     return 0.25f;
    default:                        return 1.00f;
    }
}

inline const char *MaterialClassName(uint32_t matClass) {
    static constexpr const char *kNames[16] = {
        "default", "concrete", "stone_cobble", "asphalt",
        "wood", "dirt_sand", "grass_mud", "metal",
        "weapon_metal", "glass", "water", "foliage_leaf",
        "cloth_fabric", "skin", "plastic_tile", "emissive",
    };
    return kNames[matClass & 0x0Fu];
}

inline bool ParseMaterialClass(const std::string &name, uint32_t &outClass) {
    for (uint32_t i = 0; i < 16u; ++i) {
        if (name == MaterialClassName(i)) {
            outClass = i;
            return true;
        }
    }
    if (name == "cobble" || name == "stone" || name == "brick") { outClass = RT_MAT_CLASS_STONE_COBBLE; return true; }
    if (name == "foliage" || name == "leaf") { outClass = RT_MAT_CLASS_FOLIAGE_LEAF; return true; }
    if (name == "cloth" || name == "fabric") { outClass = RT_MAT_CLASS_CLOTH_FABRIC; return true; }
    if (name == "weapon") { outClass = RT_MAT_CLASS_WEAPON_METAL; return true; }
    if (name == "dirt" || name == "sand") { outClass = RT_MAT_CLASS_DIRT_SAND; return true; }
    if (name == "plastic" || name == "tile") { outClass = RT_MAT_CLASS_PLASTIC_TILE; return true; }
    return false;
}

inline MaterialOverrideEntry NeutralMaterialOverrideEntry(uint32_t matClass = RT_MAT_CLASS_DEFAULT) {
    MaterialOverrideEntry e{};
    e.albedoTintGain = {1.0f, 1.0f, 1.0f, 1.0f};
    e.roughMetalPorosity = {1.0f, 0.0f, 0.0f, -1.0f}; // porosity < 0 => auto class default
    e.coatAnisoWet = {DefaultClassAnisotropy(matClass), 0.0f, 1.0f, 1.0f};
    e.glassFoliage = {
        0.28f, // default dark architectural glass transmittance
        0.025f, // default glass roughness
        0.85f, // default backlit foliage translucency
        RtBitsToFloat(0u),
    };
    return e;
}

inline MaterialWeatherParams DefaultMaterialWeatherParams() {
    MaterialWeatherParams w{};
    w.wetnessPuddle = {0.0f, 0.0f, 0.02f, 0.35f};
    w.porosityRain = {1.0f, 0.03f, 0.45f, 0.65f};
    w.shelterFoliage = {1.0f, 0.65f, 0.82f, 5.0f};
    w.glassViewmodel = {RT_DEFAULT_GLASS_F0, 0.08f, 0.50f, 0.0f};
    w.windAndDirty = {1.0f, 0.0f, 0.0f, RtBitsToFloat(0u)};
    return w;
}

// Effective porosity modulated by unlit metallic & roughness (strictly 0 on metals).
inline float EffectivePorosity(float basePorosity, float overridePorosity, float rawMetallic, float rawRoughness) {
    const float base = overridePorosity >= 0.0f ? RtClamp01(overridePorosity) : RtClamp01(basePorosity);
    const float nonMetal = 1.0f - RtMatSmoothstep(0.15f, 0.55f, rawMetallic);
    const float roughGate = RtMatSmoothstep(0.12f, 0.72f, rawRoughness);
    return base * nonMetal * roughGate;
}

// Physically grounded porosity-based diffuse albedo darkening (total internal reflection in water film).
// Metals (effectivePorosity == 0) are guaranteed mathematically invariant.
inline RtFloat3 ApplyPorosityDarkening(const RtFloat3 &linearBaseColor, float effectivePorosity,
                                       float soakWeight, float porosityStrength) {
    const float phi = RtClamp01(effectivePorosity * (std::max)(0.0f, porosityStrength));
    const float w = RtClamp01(soakWeight);
    if (phi <= 1e-6f || w <= 1e-6f) {
        return linearBaseColor;
    }
    const float power = 1.0f + 0.95f * phi;
    const float scale = 1.0f - 0.40f * phi;
    auto darken = [&](float c) -> float {
        const float clamped = (std::max)(0.0f, c);
        const float soaked = std::pow(clamped, power) * scale;
        return RtLerp(clamped, soaked, w);
    };
    return {darken(linearBaseColor.x), darken(linearBaseColor.y), darken(linearBaseColor.z)};
}

// Exact algebraic BaseColor recovery from G-Buffer DiffuseColor + SpecularF0 (#44).
inline RtFloat3 RecoverBaseColorFromGBuffer(const RtFloat3 &diffuseColor, const RtFloat3 &specularF0,
                                            float metallic, bool weaponF002) {
    const float f0Diel = weaponF002 ? 0.02f : 0.04f;
    const float u = 1.0f - RtClamp01(metallic);
    return {
        RtClamp01(diffuseColor.x + specularF0.x - f0Diel * u),
        RtClamp01(diffuseColor.y + specularF0.y - f0Diel * u),
        RtClamp01(diffuseColor.z + specularF0.z - f0Diel * u),
    };
}

// Safe analysis BaseColor recovery that NEVER leaks dielectric SpecularF0 (e.g. cloth sheen) into diffuse.
inline RtFloat3 RecoverSafeAnalysisBaseColor(const RtFloat3 &diffuseColor, const RtFloat3 &specularF0,
                                             float metallic) {
    const float m = RtClamp01(metallic);
    const float invU = 1.0f / (std::max)(1.0f - m, 0.08f);
    const RtFloat3 fromDiff{
        RtClamp01(diffuseColor.x * invU),
        RtClamp01(diffuseColor.y * invU),
        RtClamp01(diffuseColor.z * invU),
    };
    const RtFloat3 spec{RtClamp01(specularF0.x), RtClamp01(specularF0.y), RtClamp01(specularF0.z)};
    return RtLerp3(fromDiff, spec, RtMatSmoothstep(0.35f, 0.75f, m));
}

// Dual-lobe wet substrate roughness + water clearcoat (CoatF0 = 0.0204 thin film, up to 0.045 standing puddles).
// Keeps porous dielectric substrate rough (>= 0.56) under a wet coat so RtReflections routes 100% pure CoatLobe rays!
inline void EvaluateWetCoat(float dryRoughness, float effectivePorosity, float coatScale,
                            float filmWetness, float puddleMask, float wetRoughnessFloor,
                            float gustRoughness, float coatBoost,
                            float &outSubRough, float &outCoatWeight, float &outCoatRough) {
    const float rDry = std::clamp(dryRoughness, 0.02f, 1.0f);
    const float pFloor = std::clamp(wetRoughnessFloor, 0.015f, 0.12f);
    const float wFilm = RtClamp01(filmWetness);
    const float wPud = RtClamp01(puddleMask);

    const float filmCoat = wFilm * (1.0f - 0.12f * effectivePorosity) * coatScale;
    outCoatWeight = RtClamp01((std::max)(filmCoat, wPud) + (std::max)(0.0f, coatBoost));

    // Preserve rough substrate on porous dielectrics so clearcoat owns 100% of glossy specular rays
    const float minPorousSub = (effectivePorosity > 0.08f && outCoatWeight > 0.15f) ? 0.56f : pFloor;
    const float wetSubTarget = (std::min)(rDry, (std::max)(minPorousSub, 0.16f + 0.45f * effectivePorosity));
    outSubRough = RtLerp(rDry, wetSubTarget, (std::max)(wFilm, wPud));
    if (effectivePorosity > 0.08f && outCoatWeight > 0.15f) {
        outSubRough = (std::max)(outSubRough, 0.56f);
    }

    const float thinFilmRough = std::clamp(0.035f + 0.085f * effectivePorosity * (1.0f - 0.55f * wFilm), pFloor, 0.18f);
    const float puddleRough = std::clamp(pFloor, 0.015f, 0.045f);
    outCoatRough = std::clamp(RtLerp(thinFilmRough, puddleRough, wPud) +
                              RtClamp01(gustRoughness) * 0.18f, 0.015f, 0.60f);
}

// Multi-layer csgo_environment_blend / 2way / 3layer interpolation with unlit albedo/roughness sharpening.
inline void InterpolateBlendMaterial(const BlendMaterialMeta &meta, float w0In, float w1In, float w2In,
                                     const RtFloat3 &unlitAlbedo, float rawRoughness,
                                     uint32_t &outDominantClass, float &outPorosity, float &outAnisotropy) {
    const uint32_t layerCount = std::clamp(meta.layerClasses.w, 1u, 3u);
    const uint32_t classes[3] = {meta.layerClasses.x & 0x0Fu, meta.layerClasses.y & 0x0Fu, meta.layerClasses.z & 0x0Fu};
    const float porosities[3] = {meta.layerPorosity.x, meta.layerPorosity.y, meta.layerPorosity.z};
    const float anisos[3] = {meta.layerAnisotropy.x, meta.layerAnisotropy.y, meta.layerAnisotropy.z};
    const RtFloat4 avg[3] = {meta.layerAvgAlbedo0, meta.layerAvgAlbedo1, meta.layerAvgAlbedo2};
    const float sharpness = std::clamp(meta.layerPorosity.w, 0.0f, 16.0f);

    float w[3] = {(std::max)(0.0f, w0In), layerCount > 1u ? (std::max)(0.0f, w1In) : 0.0f,
                  layerCount > 2u ? (std::max)(0.0f, w2In) : 0.0f};
    const float wSum = w[0] + w[1] + w[2];
    if (wSum <= 1e-5f) {
        w[0] = 1.0f; w[1] = 0.0f; w[2] = 0.0f;
    } else {
        w[0] /= wSum; w[1] /= wSum; w[2] /= wSum;
    }

    if (layerCount > 1u && sharpness > 0.01f) {
        float refined[3] = {0.0f, 0.0f, 0.0f};
        float rSum = 0.0f;
        for (uint32_t i = 0; i < layerCount; ++i) {
            if (w[i] <= 1e-4f) continue;
            const float dr = unlitAlbedo.x - avg[i].x;
            const float dg = unlitAlbedo.y - avg[i].y;
            const float db = unlitAlbedo.z - avg[i].z;
            const float dRough = rawRoughness - avg[i].w;
            const float dist2 = dr * dr + dg * dg + db * db + 0.35f * dRough * dRough;
            refined[i] = w[i] * std::exp(-dist2 * sharpness);
            rSum += refined[i];
        }
        if (rSum > 1e-6f) {
            for (uint32_t i = 0; i < layerCount; ++i) w[i] = refined[i] / rSum;
        }
    }

    uint32_t best = 0u;
    for (uint32_t i = 1u; i < layerCount; ++i) {
        if (w[i] > w[best]) best = i;
    }
    outDominantClass = classes[best];
    outPorosity = RtClamp01(porosities[0] * w[0] + porosities[1] * w[1] + porosities[2] * w[2]);
    outAnisotropy = std::clamp(anisos[0] * w[0] + anisos[1] * w[1] + anisos[2] * w[2], -0.9f, 0.9f);
}

// Lighting-independent unlit micro-cavity fusion (used when GBuffer.AO >= 0.995 or NO_MATERIAL_AO).
inline float ComputeUnlitMicroCavity(float materialAo, bool hasMaterialAo, float normalConcavity,
                                     float relAlbedoDrop, float roughBump, float detailFade) {
    const float derived = RtClamp01(0.55f * RtClamp01(normalConcavity) +
                                    0.30f * RtClamp01(relAlbedoDrop) +
                                    0.15f * RtClamp01(roughBump)) * RtClamp01(detailFade);
    const bool aoValid = hasMaterialAo && materialAo < 0.995f;
    return aoValid ? (std::max)(RtClamp01(1.0f - materialAo), 0.50f * derived) : derived;
}

// Backlit translucent foliage chlorophyll subsurface color + transmission weight.
inline RtFloat4 ComputeFoliageSss(const RtFloat3 &linearBaseColor, float foliageWarmth,
                                  float baseTranslucency, float overrideTranslucency) {
    const float warmth = RtClamp01(foliageWarmth);
    const float rMul = RtLerp(1.15f, 1.50f, warmth);
    const float gMul = RtLerp(1.15f, 1.80f, warmth);
    const float bMul = RtLerp(0.90f, 0.40f, warmth);
    const float trans = overrideTranslucency >= 0.0f ? RtClamp01(overrideTranslucency) : RtClamp01(baseTranslucency);
    return {
        (std::max)(0.0f, linearBaseColor.x * rMul),
        (std::max)(0.0f, linearBaseColor.y * gMul),
        (std::max)(0.0f, linearBaseColor.z * bMul),
        trans,
    };
}

inline float ComputeSchlickFresnel(float nDotV, float f0) {
    const float m = 1.0f - RtClamp01(nDotV);
    const float m2 = m * m;
    return f0 + (1.0f - f0) * (m2 * m2 * m);
}

// Exponential ~0.35s viewmodel rain exposure smoothing (matches VmExposureProbeCS).
inline float SmoothVmRainExposure(float prevExposure, float targetExposure, float dt) {
    if (!(dt > 0.0f) || !std::isfinite(dt)) return RtClamp01(targetExposure);
    const float alpha = 1.0f - std::exp(-dt / 0.35f);
    return RtClamp01(RtLerp(RtClamp01(prevExposure), RtClamp01(targetExposure), alpha));
}

// ============================================================================
// Live Artist Material Override State & Scoped Dirty-Flag Invalidation
// ============================================================================
class RtMaterialOverrideState {
  public:
    RtMaterialOverrideState();

    void ResetAll();

    // Global weather & surface controls (each sets minimal RT_DIRTY_* flags)
    void SetWetness(float wetness);
    void SetPuddleCoverage(float coverage);
    void SetPuddleScale(float scale);
    void SetPuddleCavityBias(float bias);
    void SetPorosityStrength(float strength);
    void SetWetRoughnessFloor(float roughnessFloor);
    void SetRainRippleStrength(float strength);
    void SetWallStreakStrength(float strength);
    void SetUnderRoofDryness(float dryness);
    void SetWindSlantWetness(float slant);
    void SetWindDirection(float x, float y, float z);
    // Lying snow or sand that ray hits are covered with (RtGroundCover.hlsli). amount 0 = none.
    void SetGroundCover(float r, float g, float b, float amount);
    void SetFoliageParams(float warmth, float scatterPower);
    void SetGlassParams(float f0, float wave, float rainDrops);
    void SetVmRainExposureFallback(float exposure);

    // Per-class overrides (slots [0..15])
    void SetClassOverride(uint32_t matClass, const MaterialOverrideEntry &entry);
    void ResetClassOverride(uint32_t matClass);
    const MaterialOverrideEntry &GetClassOverride(uint32_t matClass) const;

    // Per-material viewport pick overrides (slots [16..255], LRU eviction if full)
    uint32_t SetMaterialPickOverride(uint32_t triMaterialId, const MaterialOverrideEntry &entry);
    bool ClearMaterialPickOverride(uint32_t triMaterialId);
    void ClearAllMaterialPickOverrides();
    uint32_t LookupOverrideSlot(uint32_t triMaterialId) const; // returns [16..255] or RT_INVALID_INDEX

    // Dirty flag & generation inspection
    bool HasActiveOverrides() const;
    uint32_t PendingDirtyFlags() const { return m_dirtyFlags; }
    uint32_t ConsumeDirtyFlags();
    uint64_t Generation() const { return m_generation; }
    bool NeedsGpuTableUpload(uint64_t uploadedGen) const { return m_tableGeneration != uploadedGen; }
    uint64_t TableGeneration() const { return m_tableGeneration; }

    // GPU payload builders
    MaterialWeatherParams BuildWeatherParams(uint32_t frameDirtyMask = 0u) const;
    void BuildGpuOverrideTable(std::array<MaterialOverrideEntry, RT_MAX_MATERIAL_OVERRIDES> &outTable) const;
    void BuildMaterialSlotLut(uint32_t materialCount, std::vector<uint32_t> &outLut) const;

    const MaterialWeatherParams &Weather() const { return m_weather; }

  private:
    struct PickSlot {
        uint32_t triMaterialId = RT_INVALID_INDEX;
        uint64_t lastTouched = 0;
        MaterialOverrideEntry entry{};
    };

    void MarkDirty(uint32_t bits, bool tableChanged);
    static uint32_t DiffEntryDirtyFlags(const MaterialOverrideEntry &before, const MaterialOverrideEntry &after);

    MaterialWeatherParams m_weather{};
    std::array<MaterialOverrideEntry, RT_CLASS_OVERRIDE_SLOTS> m_classOverrides{};
    std::array<PickSlot, RT_PICK_OVERRIDE_MAX_SLOTS> m_pickSlots{};
    std::unordered_map<uint32_t, uint32_t> m_matIdToPickIdx;
    uint32_t m_dirtyFlags = RT_DIRTY_MAT_OVERRIDE;
    uint64_t m_generation = 1;
    uint64_t m_tableGeneration = 1;
    uint64_t m_lruClock = 1;
};

#ifdef _WIN32

// ============================================================================
// DX12 Compute Pass Controller: RtMaterialOverridePass
// ============================================================================

struct RtMaterialOverrideInputs {
    D3D12_GPU_VIRTUAL_ADDRESS tlasVa = 0;           // t0 (optional when RT_MAT_AUX_HAS_TLAS is clear)
    D3D12_GPU_VIRTUAL_ADDRESS frameCbVa = 0;        // b0 (RtLightingFrameParams)

    ID3D12Resource *inDiffuseAO = nullptr;          // t1 (RGBA16F)
    ID3D12Resource *inNormalRough = nullptr;        // t2 (RGBA16F)
    ID3D12Resource *inSpecF0Metal = nullptr;        // t3 (RGBA16F)
    ID3D12Resource *inMatMetaNg = nullptr;          // t4 (R32_UINT)
    ID3D12Resource *inDepth = nullptr;              // t5 (R32_FLOAT / R24_UNORM_X8)
    DXGI_FORMAT depthSrvFormat = DXGI_FORMAT_R32_FLOAT;

    ID3D12Resource *instancesBuf = nullptr;         // t6 (RayInstanceInfo[])
    uint32_t instanceCount = 0;
    ID3D12Resource *materialsBuf = nullptr;         // t7 (RayMaterial[])
    uint32_t materialCount = 0;
    ID3D12Resource *blendMetasBuf = nullptr;        // t8 (BlendMaterialMeta[])
    uint32_t blendMetaCount = 0;

    // Optional weather / environment textures (nullptr binds safe 1x1 fallback SRV)
    ID3D12Resource *weatherCoverTex3D = nullptr;    // t10 (RGBA8 Texture3D)
    ID3D12Resource *shelterMapTex = nullptr;        // t11 (R32F Texture2D)
    ID3D12Resource *rainGroundTex = nullptr;        // t12 (RGBA16F Texture2D)
    ID3D12Resource *rainRunsTex = nullptr;          // t13 (RGBA16F Texture2D)
    ID3D12Resource *gameDropletsTex = nullptr;      // t14 (RGBA8 Texture2D)
    ID3D12Resource *windFluidTex = nullptr;         // t15 (RGBA16F Texture2D)

    // Optional shared CBV_SRV_UAV descriptor heap (when caller supplies canonical 4-space bindless tables:
    // space1=Texture2D[], space2=StructuredBuffer<RayVertex>[], space3=StructuredBuffer<uint>[],
    // space4=ByteAddressBuffer[] — bindlessBufTable is bound to spaces 2, 3, and 4 matching RtRayScene).
    // D3D12 allows only one CBV_SRV_UAV heap bound per dispatch: when externalBindlessHeap is non-null,
    // pass a contiguous 48-descriptor scratch range (kExternalScratchDescriptors: [0..23] MaterialOverrideCS,
    // [24..47] VmExposureProbeCS) inside that same heap via externalPassScratchCpu/Gpu so both dispatches
    // can run on the same command list without overwriting each other's descriptors.
    // When externalBindlessHeap is null, the pass uses its internal heap with safe 1-descriptor fallbacks.
    ID3D12DescriptorHeap *externalBindlessHeap = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE externalPassScratchCpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE externalPassScratchGpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessTexTable{};
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessBufTable{};

    // Optional per-dispatch override for b2 (if null, uses the MaterialOverrideAuxCB uploaded by UploadState).
    const MaterialOverrideAuxCB *auxOverride = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t frameSlot = 0;
};

struct RtMaterialOverrideOutputs {
    ID3D12Resource *outDiffuseAO = nullptr;         // u0 (RGBA16F)
    ID3D12Resource *outNormalRough = nullptr;       // u1 (RGBA16F)
    ID3D12Resource *outSpecF0Metal = nullptr;       // u2 (RGBA16F)
    ID3D12Resource *outCoatNormalWeight = nullptr;  // u3 (RGBA16F): xyz=CoatNormal, w=CoatWeight
    ID3D12Resource *outCoatRoughF0Aniso = nullptr;  // u4 (RGBA16F): x=CoatRough, y=CoatF0, z=Aniso, w=puddleMask
    ID3D12Resource *outSssTrans = nullptr;          // u5 (RGBA16F): rgb=SSSColor/GlassTint, a=TransWeight/GlassTrans
    ID3D12Resource *outResolvedMat = nullptr;       // u6 (R32_UINT): [15:0]=triMatId, [19:16]=class, [31:20]=flags
};

class RtMaterialOverridePass {
  public:
    RtMaterialOverridePass();
    ~RtMaterialOverridePass();
    RtMaterialOverridePass(const RtMaterialOverridePass &) = delete;
    RtMaterialOverridePass &operator=(const RtMaterialOverridePass &) = delete;

    static constexpr uint32_t kPassSrvCount = 17u;                                    // t1..t17
    static constexpr uint32_t kPassUavCount = 7u;                                     // u0..u6
    static constexpr uint32_t kSingleDispatchDescriptors = kPassSrvCount + kPassUavCount; // 24
    static constexpr uint32_t kExternalScratchDescriptors = kSingleDispatchDescriptors * 2u; // 48 (Override + VmProbe)
    static constexpr uint32_t kDefaultMatSlotLutCapacity = 8192u;                     // 32 KiB pre-allocated LUT

    // Initializes DX12 root signature, PSOs, upload rings, and fallback null descriptors.
    // vmProbeCsBytecode may be nullptr if viewmodel exposure is driven from CPU WeatherCoverAt.
    bool Initialize(ID3D12Device5 *device,
                    const void *overrideCsBytecode, size_t overrideCsBytes,
                    const void *vmProbeCsBytecode = nullptr, size_t vmProbeCsBytes = 0);
    void Shutdown();

    // Allocates/resizes owned output UAV textures (u0..u6) when caller wants pass-owned targets.
    bool ResizeOutputs(uint32_t width, uint32_t height);
    RtMaterialOverrideOutputs OwnedOutputs() const;

    // Uploads dirty MaterialOverrideTable[256], MaterialWeatherParams CB, MaterialOverrideAuxCB,
    // and triMaterialId -> overrideSlot LUT for `frameSlot`.
    bool UploadState(ID3D12GraphicsCommandList4 *cmd, uint32_t frameSlot,
                     const RtMaterialOverrideState &state, const MaterialOverrideAuxCB &aux,
                     uint32_t sceneMaterialCount, uint32_t extraDirtyFlags = 0u);

    // Optional 1-thread DXR sky-exposure probe at camera + forward * 16 (RT_TRACE_RAIN_ROOF 0x67).
    bool DispatchVmExposureProbe(ID3D12GraphicsCommandList4 *cmd, const RtMaterialOverrideInputs &inputs);

    // Dispatches MaterialOverrideCS (8x8 threadgroups) over full-res G-Buffer.
    bool Dispatch(ID3D12GraphicsCommandList4 *cmd, const RtMaterialOverrideInputs &inputs,
                  const RtMaterialOverrideOutputs &outputs);

    // GPU resource exposing MaterialOverrideTable[256] for downstream DXR shaders (SHaRC, Reflections, Direct).
    ID3D12RootSignature *RootSignature() const { return m_rootSig.Get(); }
    ID3D12Resource *OverrideTableBuffer() const { return m_overrideTableGpu.Get(); }
    ID3D12Resource *WeatherParamsBuffer(uint32_t frameSlot) const;
    ID3D12Resource *VmExposureBuffer() const { return m_vmExposureGpu.Get(); }
    bool IsReady() const { return m_ready; }
    const std::string &LastError() const { return m_lastError; }

  private:
    bool CreateRootSignature();
    bool CreateStaticBuffers();
    bool CreateFallbackResources();
    bool EnsureMatSlotLutCapacity(uint32_t requiredCount, uint32_t frameSlot);
    void TransitionResource(ID3D12GraphicsCommandList4 *cmd, ID3D12Resource *res,
                            D3D12_RESOURCE_STATES &trackedState, D3D12_RESOURCE_STATES targetState);
    void WritePassDescriptors(const RtMaterialOverrideInputs &inputs, const RtMaterialOverrideOutputs *outputs,
                              D3D12_CPU_DESCRIPTOR_HANDLE baseCpu, bool bindVmExposureAsSrv);

    Microsoft::WRL::ComPtr<ID3D12Device5> m_device;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_overridePso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_vmProbePso;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_srvUavHeap;
    uint32_t m_descSize = 0;

    // Live override table (GPU default + 3-slot upload staging)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_overrideTableGpu;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_overrideTableUpload[RT_FRAME_RING_SLOTS];
    uint8_t *m_overrideTableUploadMapped[RT_FRAME_RING_SLOTS]{};
    D3D12_RESOURCE_STATES m_overrideTableState = D3D12_RESOURCE_STATE_COMMON;
    uint64_t m_uploadedTableGen = 0;

    // triMaterialId -> overrideSlot LUT (grow-only, GPU default + upload)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_matSlotLutGpu;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_matSlotLutUpload[RT_FRAME_RING_SLOTS];
    uint8_t *m_matSlotLutUploadMapped[RT_FRAME_RING_SLOTS]{};
    D3D12_RESOURCE_STATES m_matSlotLutState = D3D12_RESOURCE_STATE_COMMON;
    uint32_t m_matSlotLutCapacity = 0;
    uint32_t m_matSlotLutCount = 0;
    uint64_t m_uploadedLutGen = 0;
    // Deferred GPU resource releases kept alive until the same ring frameSlot is reused after fence wait.
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> m_deferredReleases[RT_FRAME_RING_SLOTS];

    // Per-frame-slot constant buffers (upload heap, persistently mapped)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_weatherCb[RT_FRAME_RING_SLOTS];
    Microsoft::WRL::ComPtr<ID3D12Resource> m_auxCb[RT_FRAME_RING_SLOTS];
    uint8_t *m_weatherCbMapped[RT_FRAME_RING_SLOTS]{};
    uint8_t *m_auxCbMapped[RT_FRAME_RING_SLOTS]{};

    // 1-element RWStructuredBuffer<float4> holding smoothed viewmodel rain exposure
    Microsoft::WRL::ComPtr<ID3D12Resource> m_vmExposureGpu;
    D3D12_RESOURCE_STATES m_vmExposureState = D3D12_RESOURCE_STATE_COMMON;

    // 1x1 fallback textures & fallback buffers so unbound optional inputs never fault or alias states
    Microsoft::WRL::ComPtr<ID3D12Resource> m_fallbackTex2D;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_fallbackFloatTex2D;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_fallbackUintTex2D;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_fallbackTex3D;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_fallbackBuf;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_fallbackUavBuf;
    D3D12_RESOURCE_STATES m_fallbackBufState = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES m_fallbackUavBufState = D3D12_RESOURCE_STATE_COMMON;

    // Owned output UAV textures (u0..u6)
    uint32_t m_outWidth = 0;
    uint32_t m_outHeight = 0;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_outDiffuseAO;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_outNormalRough;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_outSpecF0Metal;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_outCoatNormalWeight;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_outCoatRoughF0Aniso;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_outSssTrans;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_outResolvedMat;

    bool m_ready = false;
    std::string m_lastError;
};

#endif // _WIN32

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_MATERIAL_OVERRIDE_H
