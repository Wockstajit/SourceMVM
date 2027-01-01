#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "RtDirectLight.h"

#include "../Environment/EnvironmentStudioMath.h"
#include "../Relight/RelightEnvironmentMath.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <unordered_map>

// Auto-include CMake DXC-generated SM 6.5 bytecode headers when present in binary dir
#if defined(__has_include)
#  if __has_include("RtDirectSunTraceBytecode.h")
#    include "RtDirectSunTraceBytecode.h"
#    define MVM_HAS_RT_DIRECT_SUN_TRACE_BC 1
#  endif
#  if __has_include("RtDirectSunFilterFallbackBytecode.h")
#    include "RtDirectSunFilterFallbackBytecode.h"
#    define MVM_HAS_RT_DIRECT_SUN_FILTER_BC 1
#  endif
#  if __has_include("RtRestirDiClearGridsBytecode.h")
#    include "RtRestirDiClearGridsBytecode.h"
#    define MVM_HAS_RT_RESTIR_DI_CLEAR_BC 1
#  endif
#  if __has_include("RtRestirDiBinLightsBytecode.h")
#    include "RtRestirDiBinLightsBytecode.h"
#    define MVM_HAS_RT_RESTIR_DI_BIN_BC 1
#  endif
#  if __has_include("RtRestirDiInitialBytecode.h")
#    include "RtRestirDiInitialBytecode.h"
#    define MVM_HAS_RT_RESTIR_DI_INITIAL_BC 1
#  endif
#  if __has_include("RtRestirDiTemporalSpatialBytecode.h")
#    include "RtRestirDiTemporalSpatialBytecode.h"
#    define MVM_HAS_RT_RESTIR_DI_TS_BC 1
#  endif
#  if __has_include("RtRestirDiFinalShadeBytecode.h")
#    include "RtRestirDiFinalShadeBytecode.h"
#    define MVM_HAS_RT_RESTIR_DI_FINAL_BC 1
#  endif
#endif

namespace Filmmaker::RtLighting {
namespace {

using Microsoft::WRL::ComPtr;

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;

// DirectSunConstants layout matching RtDirectSun.hlsl cbuffer b0 (256-byte padded for DX12 CBV)
struct DirectSunCbGpu {
    RtLightingFrameParams frame{};          // 560 B
    HdriLightingParams    hdri{};           // 160 B
    RtFloat4              sunParams{};      //  16 B
    RtFloat4              sunFlagsAndBias{};//  16 B
    uint32_t              cbPad[4]{};       //  16 B -> 768 B total
};
static_assert(sizeof(DirectSunCbGpu) == 768 && (sizeof(DirectSunCbGpu) % 256) == 0, "CBV must be 256-byte aligned");

// RestirDiConstants layout matching RtRestirDi.hlsl cbuffer b0 (256-byte padded for DX12 CBV)
struct RestirDiCbGpu {
    RtLightingFrameParams frame{};                  // 560 B
    RtUint4               gridDims{};               //  16 B
    RtFloat4              worldGridOriginAndSize{}; //  16 B
    RtFloat4              depthSliceParams{};       //  16 B
    RtFloat4              diConfig{};               //  16 B
    RtFloat4              diQuality{};              //  16 B
    RtFloat4              diTuning{};               //  16 B (x=interactiveHeroLights, y=lampSoftnessScale, z=1, w=0)
    uint32_t              cbPad[28]{};              // 112 B -> 768 B total
};
static_assert(sizeof(RestirDiCbGpu) == 768 && (sizeof(RestirDiCbGpu) % 256) == 0, "CBV must be 256-byte aligned");

inline float BitsToFloat(uint32_t bits) {
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(float));
    return f;
}

inline RtFloat3 ToRt(const Environment::Vec3& v) {
    return {v.x, v.y, v.z};
}

inline RtFloat3 SafeNormalize(RtFloat3 v, RtFloat3 fallback = {1.0f, 0.0f, 0.0f}) {
    const float len2 = v.x * v.x + v.y * v.y + v.z * v.z;
    if (!std::isfinite(len2) || len2 < 1e-10f) return fallback;
    const float inv = 1.0f / std::sqrt(len2);
    return {v.x * inv, v.y * inv, v.z * inv};
}

inline float ClampFinite(float v, float lo, float hi, float fallback) {
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

inline D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
}

inline D3D12_RESOURCE_BARRIER UavBarrier(ID3D12Resource* res) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = res;
    return b;
}

inline void SetError(std::string* out, const char* op, HRESULT hr) {
    if (!out) return;
    std::ostringstream oss;
    oss << op << " failed (HRESULT=0x" << std::hex << static_cast<uint32_t>(hr) << ")";
    *out = oss.str();
}

inline RtDirectLightBytecodes ResolveBytecodes(const RtDirectLightBytecodes* overrides) {
    RtDirectLightBytecodes bc{};
#ifdef MVM_HAS_RT_DIRECT_SUN_TRACE_BC
    bc.directSunTrace = {g_RtDirectSunTrace, sizeof(g_RtDirectSunTrace)};
#endif
#ifdef MVM_HAS_RT_DIRECT_SUN_FILTER_BC
    bc.directSunFilterFallback = {g_RtDirectSunFilterFallback, sizeof(g_RtDirectSunFilterFallback)};
#endif
#ifdef MVM_HAS_RT_RESTIR_DI_CLEAR_BC
    bc.clearLightGrids = {g_RtRestirDiClearGrids, sizeof(g_RtRestirDiClearGrids)};
#endif
#ifdef MVM_HAS_RT_RESTIR_DI_BIN_BC
    bc.binLightsToGrids = {g_RtRestirDiBinLights, sizeof(g_RtRestirDiBinLights)};
#endif
#ifdef MVM_HAS_RT_RESTIR_DI_INITIAL_BC
    bc.restirDiInitial = {g_RtRestirDiInitial, sizeof(g_RtRestirDiInitial)};
#endif
#ifdef MVM_HAS_RT_RESTIR_DI_TS_BC
    bc.restirDiTemporalSpatial = {g_RtRestirDiTemporalSpatial, sizeof(g_RtRestirDiTemporalSpatial)};
#endif
#ifdef MVM_HAS_RT_RESTIR_DI_FINAL_BC
    bc.restirDiFinalShade = {g_RtRestirDiFinalShade, sizeof(g_RtRestirDiFinalShade)};
#endif
    if (overrides) {
        if (overrides->directSunTrace.data)          bc.directSunTrace = overrides->directSunTrace;
        if (overrides->directSunFilterFallback.data) bc.directSunFilterFallback = overrides->directSunFilterFallback;
        if (overrides->clearLightGrids.data)         bc.clearLightGrids = overrides->clearLightGrids;
        if (overrides->binLightsToGrids.data)        bc.binLightsToGrids = overrides->binLightsToGrids;
        if (overrides->restirDiInitial.data)         bc.restirDiInitial = overrides->restirDiInitial;
        if (overrides->restirDiTemporalSpatial.data) bc.restirDiTemporalSpatial = overrides->restirDiTemporalSpatial;
        if (overrides->restirDiFinalShade.data)      bc.restirDiFinalShade = overrides->restirDiFinalShade;
    }
    return bc;
}

struct RankedCandidate {
    UnifiedLight   light;
    RtLightAuxData aux;
    uint32_t       stableId = 0u;
    float          priority = 0.0f;
};

} // namespace

uint32_t RtComputeStableLightId(const std::string& identity, const RtFloat3& pos, uint32_t type) {
    uint32_t h = 2166136261u;
    auto mix = [&](uint32_t v) {
        h ^= v;
        h *= 16777619u;
    };
    mix(type & 0xFFu);
    if (!identity.empty()) {
        for (unsigned char c : identity) mix(static_cast<uint32_t>(c));
    } else {
        mix(static_cast<uint32_t>(std::lround(pos.x * 4.0f)));
        mix(static_cast<uint32_t>(std::lround(pos.y * 4.0f)));
        mix(static_cast<uint32_t>(std::lround(pos.z * 4.0f)));
    }
    if ((h & 0xFFFFu) == 0u) h |= 1u; // reserve 0 as unset
    return h;
}

void BuildUnifiedLightBatch(
    const Relight::Scene& relightScene,
    const Environment::Scene& envScene,
    double demoTime,
    const std::vector<RtLightOverride>& overrides,
    const std::vector<RtEmissiveCard>& emissiveCards,
    RtUnifiedLightBatch& outBatch,
    bool includeBounceOnly,
    float mapLightPowerScale)
{
    outBatch.lights.clear();
    outBatch.aux.clear();
    outBatch.stableIds.clear();

    const float safeMapScale = ClampFinite(mapLightPowerScale, 0.0f, 8.0f, 1.0f);

    std::unordered_map<std::string, const RtLightOverride*> overrideMap;
    overrideMap.reserve(overrides.size());
    for (const auto& ov : overrides) {
        if (!ov.identity.empty()) overrideMap[ov.identity] = &ov;
    }

    std::vector<RankedCandidate> candidates;
    candidates.reserve(relightScene.lights.size() + envScene.objects.size() + emissiveCards.size());

    // 1. Authored map lights & transient VFX emitters from Relight::Scene
    if (relightScene.localLights) {
        for (const auto& src : relightScene.lights) {
            // Skip sceneObject proxies (we convert Environment::Scene::objects directly below
            // so area lights stay TRUE rectangular emitters instead of 4-spot approximations!)
            if (src.sceneObject) continue;
            if (src.bounceOnly && !includeBounceOnly) continue;

            bool enabled = src.enabled;
            Environment::Vec3 srgbColor = src.color;
            float intensityMul = 1.0f;
            float rangeMul = 1.0f;
            float radius = ClampFinite(src.sourceRadius, 1.0f, 256.0f, 16.0f);
            float sizeX = src.sizeX;
            float sizeY = src.sizeY;
            bool castShadows = relightScene.shadows && src.runtimeShadows;
            bool doorwayPortal = false;
            bool twoSided = false;

            const auto ovIt = overrideMap.find(src.identity);
            if (ovIt != overrideMap.end()) {
                const RtLightOverride& ov = *ovIt->second;
                if (ov.hasEnabled) enabled = ov.enabled;
                if (ov.hasColor) srgbColor = {ov.color.x, ov.color.y, ov.color.z};
                intensityMul = ClampFinite(ov.intensityScale, 0.0f, 100.0f, 1.0f);
                rangeMul = ClampFinite(ov.rangeScale, 0.05f, 16.0f, 1.0f);
                if (ov.radiusOverride >= 0.0f) radius = ClampFinite(ov.radiusOverride, 0.5f, 256.0f, radius);
                if (ov.sizeXOverride >= 0.0f) sizeX = ov.sizeXOverride;
                if (ov.sizeYOverride >= 0.0f) sizeY = ov.sizeYOverride;
                if (ov.hasCastShadows) castShadows = ov.castShadows;
                doorwayPortal = ov.doorwayPortal;
                twoSided = ov.twoSided;
            }
            if (!enabled) continue;
            if (!src.transient) intensityMul *= safeMapScale;

            const float authoredRange = ClampFinite(src.range * rangeMul, 1.0f, 10000.0f, 512.0f);
            const float linR = Relight::Linear(std::clamp(srgbColor.x, 0.0f, 1.0f));
            const float linG = Relight::Linear(std::clamp(srgbColor.y, 0.0f, 1.0f));
            const float linB = Relight::Linear(std::clamp(srgbColor.z, 0.0f, 1.0f));
            const float maxLin = (std::max)(linR, (std::max)(linG, linB));
            if (maxLin <= 1e-6f) continue;

            Environment::Vec3 fwd{}, right{}, up{};
            Relight::LightBasis(src.angles, fwd, right, up);
            const RtFloat3 rtFwd = SafeNormalize(ToRt(fwd), {1.0f, 0.0f, 0.0f});
            const RtFloat3 rtRight = SafeNormalize(ToRt(right), {0.0f, 1.0f, 0.0f});

            UnifiedLight u{};
            RtLightAuxData aux{};
            uint32_t lightType = RT_LIGHT_TYPE_SPHERE_AREA;
            uint32_t flags = 0u;
            if (castShadows) flags |= RT_LIGHT_FLAG_CASTS_SHADOW;
            if (src.transient) flags |= RT_LIGHT_FLAG_TRANSIENT_VFX;
            if (doorwayPortal) flags |= RT_LIGHT_FLAG_DOORWAY_PORTAL;
            if (twoSided) flags |= RT_LIGHT_FLAG_TWO_SIDED;
            if (src.bounceOnly) flags |= RT_LIGHT_FLAG_INDIRECT_ONLY;

            const bool isRectOrBarn = (src.kind == "light_rect" || src.kind == "light_barn") &&
                                      (sizeX > 0.25f && sizeY > 0.25f);
            const bool isSpot = (src.kind == "light_spot" || src.hoodedEmitter) && src.outerAngle < 179.5f;

            // Physical falloff range clamp (#335/#384): maps like de_cache author 88/93 lights at range=2048 HU
            // regardless of lumen output, saturating 31-light screen clusters. Cap un-overridden map lights
            // with range > 512 HU where far-field peak irradiance falls below imperceptible threshold
            // (0.010 linear for direct lamps -> <0.4/255 sRGB; 0.004 for bounceOnly GI portals).
            const float flux = (std::max)(0.0f, src.lumens * src.brightnessScale * relightScene.intensity * intensityMul);
            float range = authoredRange;
            if (!src.transient && authoredRange > 512.0f && std::fabs(rangeMul - 1.0f) < 1e-4f) {
                const float peakFlux = maxLin * flux * 10.0f * (isRectOrBarn ? 4.0f : 1.0f);
                if (peakFlux > 1e-4f) {
                    const float minClusterIrr = src.bounceOnly ? 0.004f : 0.010f;
                    const float halfDiag = isRectOrBarn
                        ? std::sqrt(ClampFinite(sizeX, 0.5f, 1024.0f, 16.0f) * ClampFinite(sizeX, 0.5f, 1024.0f, 16.0f) +
                                    ClampFinite(sizeY, 0.5f, 1024.0f, 16.0f) * ClampFinite(sizeY, 0.5f, 1024.0f, 16.0f))
                        : 0.0f;
                    const float physRange = std::sqrt(peakFlux / minClusterIrr) + halfDiag;
                    range = std::clamp(physRange, 192.0f, authoredRange);
                }
            }

            // Physical bulb shadow-disk radius is distinct from near-field attenuation radius
            // (RelightMath.h: sourceRadius defaults to 16 HU purely to clamp 1/d^2 near field;
            // jittering shadow rays across a 32-HU disk pokes straight into metal lamp shades & ceilings).
            const float physicalBulbRadius = src.transient
                ? std::clamp(radius * 0.25f, 1.0f, 4.0f)
                : ((std::isfinite(src.sizeX) && src.sizeX > 0.25f)
                    ? std::clamp(src.sizeX * 0.5f, 1.0f, 4.5f)
                    : 3.0f);
            float packedShadowRad = physicalBulbRadius;

            float powerMetric = 0.0f;
            if (isRectOrBarn) {
                lightType = RT_LIGHT_TYPE_RECT_AREA;
                const float halfW = ClampFinite(sizeX, 0.5f, 1024.0f, 16.0f);
                const float halfH = ClampFinite(sizeY, 0.5f, 1024.0f, 16.0f);
                const float area = 4.0f * halfW * halfH;
                // The same output as a bulb of this flux (RelightMath.h Power: flux * 10 / d^2 in every direction).
                // A flat panel sends it all out of its front with a cosine falloff, and that cosine adds up to
                // pi over the half sphere where the bulb covers 4 pi, so straight ahead the panel is 4 times stronger.
                const float radiance = 4.0f * flux * 10.0f / (std::max)(area, 1.0f);
                if (radiance <= 1e-6f) continue;

                u.colorAndRange = {linR * radiance, linG * radiance, linB * radiance, range};
                u.dirAndConeOrW = {rtFwd.x, rtFwd.y, rtFwd.z, halfW};
                u.rightAndInnerOrH = {rtRight.x, rtRight.y, rtRight.z, halfH};
                aux.housingClearance = std::clamp(
                    (std::max)(Relight::FixtureDepthStart(src) + 6.0f, 12.0f),
                    1.0f, (std::max)(1.0f, range * 0.35f));
                aux.softX = Relight::FixtureFeatherFor(src, ClampFinite(src.softX, 0.0f, 1.0f, 0.25f));
                aux.softY = Relight::FixtureFeatherFor(src, ClampFinite(src.softY, 0.0f, 1.0f, 0.25f));
                packedShadowRad = 0.0f;
                powerMetric = radiance * maxLin * area;
            } else if (isSpot) {
                lightType = RT_LIGHT_TYPE_SPOT;
                // Relight::Power() returns 0 for bounceOnly lights, so compute bounceOnly flux directly (#335).
                const float power = src.bounceOnly
                    ? (flux * 10.0f / (std::max)(radius * radius, 1.0f))
                    : (Relight::Power(src, relightScene.intensity) * intensityMul);
                if (power <= 1e-6f) continue;
                const float outerDeg = std::clamp(src.outerAngle, 1.0f, 179.0f);
                const float innerDeg = std::clamp(src.innerAngle, 0.0f, outerDeg - 0.1f);
                u.colorAndRange = {linR * power, linG * power, linB * power, range};
                u.dirAndConeOrW = {rtFwd.x, rtFwd.y, rtFwd.z, std::cos(outerDeg * kDegToRad)};
                u.rightAndInnerOrH = {rtRight.x, rtRight.y, rtRight.z, std::cos(innerDeg * kDegToRad)};
                // Pull shadow tMax safely short of bulb + metal shade/housing (min 14 HU for map fixtures)
                const float authoredClip = Relight::AuthoredShadowNearClip(src);
                aux.housingClearance = src.transient
                    ? 2.0f
                    : std::clamp((std::max)(authoredClip, (std::max)(physicalBulbRadius + 8.0f, 14.0f)),
                                 1.0f, (std::max)(1.0f, range * 0.35f));
                aux.softX = radius; // spot near-field attenuation radius (matches Relight::Power)
                aux.softY = 0.0f;
                powerMetric = power * maxLin * radius * radius;
            } else {
                lightType = (radius > 1.5f) ? RT_LIGHT_TYPE_SPHERE_AREA : RT_LIGHT_TYPE_POINT;
                const float power = src.bounceOnly
                    ? (flux * 10.0f / (std::max)(radius * radius, 1.0f))
                    : (Relight::Power(src, relightScene.intensity) * intensityMul);
                if (power <= 1e-6f) continue;
                u.colorAndRange = {linR * power, linG * power, linB * power, range};
                u.dirAndConeOrW = {rtFwd.x, rtFwd.y, rtFwd.z, radius};
                u.rightAndInnerOrH = {rtRight.x, rtRight.y, rtRight.z, 0.0f};
                const float authoredClip = Relight::AuthoredShadowNearClip(src);
                aux.housingClearance = src.transient
                    ? 2.0f
                    : std::clamp((std::max)(authoredClip, (std::max)(physicalBulbRadius + 8.0f, 14.0f)),
                                 1.0f, (std::max)(1.0f, range * 0.35f));
                aux.softX = 0.0f;
                aux.softY = 0.0f;
                powerMetric = power * maxLin * radius * radius;
            }

            const RtFloat3 rtPos = ToRt(src.position);
            u.posAndType = {rtPos.x, rtPos.y, rtPos.z, BitsToFloat((lightType & 0xFFu) | flags | RtPackLightShape(src.rangeSkirt, src.bounceScale))};
            const uint32_t stableId = RtComputeStableLightId(src.identity, rtPos, lightType);
            const uint32_t packedRad16 = static_cast<uint32_t>(std::lround(std::clamp(packedShadowRad, 0.0f, 64.0f) * 256.0f)) & 0xFFFFu;
            aux.stableHash16Pad = (stableId & 0xFFFFu) | (packedRad16 << 16u);

            // Prioritize transient VFX emitters & doorway portals when capping at 2048
            if (src.transient) powerMetric += 1e12f;
            if (doorwayPortal) powerMetric += 5e11f;
            candidates.push_back({u, aux, stableId, powerMetric});
        }
    }

    // 2. Artist-placed Environment::Scene studio lights (TRUE area/rect lights — NO 4-spot split!)
    const double safeTime = std::isfinite(demoTime) ? demoTime : 0.0;
    for (const auto& obj : envScene.objects) {
        if (!obj.enabled || !obj.IsLight()) continue;

        const float cue = Environment::StudioCue(obj.studio, safeTime);
        const float range = ClampFinite(obj.range, 1.0f, 10000.0f, 400.0f);
        const float linR = Relight::Linear(std::clamp(obj.color.x, 0.0f, 1.0f));
        const float linG = Relight::Linear(std::clamp(obj.color.y, 0.0f, 1.0f));
        const float linB = Relight::Linear(std::clamp(obj.color.z, 0.0f, 1.0f));
        const float maxLin = (std::max)(linR, (std::max)(linG, linB));
        const float baseIntensity = ClampFinite(obj.intensity * cue, 0.0f, 1e6f, 0.0f);
        if (baseIntensity <= 1e-6f || maxLin <= 1e-6f) continue;

        Environment::Vec3 fwd{}, right{}, up{};
        Relight::LightBasis(obj.angles, fwd, right, up);
        const RtFloat3 rtFwd = SafeNormalize(ToRt(fwd), {1.0f, 0.0f, 0.0f});
        const RtFloat3 rtRight = SafeNormalize(ToRt(right), {0.0f, 1.0f, 0.0f});
        const RtFloat3 rtPos = ToRt(obj.position);

        UnifiedLight u{};
        RtLightAuxData aux{};
        uint32_t lightType = RT_LIGHT_TYPE_SPHERE_AREA;
        uint32_t flags = obj.shadows ? RT_LIGHT_FLAG_CASTS_SHADOW : 0u;

        float studioShadowRad = 0.0f;
        if (obj.kind == "area") {
            lightType = RT_LIGHT_TYPE_RECT_AREA;
            const float halfW = ClampFinite(obj.studio.width * 0.5f, 1.0f, 1024.0f, 32.0f);
            const float halfH = ClampFinite(obj.studio.height * 0.5f, 1.0f, 1024.0f, 32.0f);
            const float area = 4.0f * halfW * halfH;
            // Match ApplySceneObjectLights diffuse energy scale while keeping true rect solid angle
            const float radiance = baseIntensity * range * range / (std::max)(8.0f * kPi * area, 1.0f);
            u.colorAndRange = {linR * radiance, linG * radiance, linB * radiance, range};
            u.dirAndConeOrW = {rtFwd.x, rtFwd.y, rtFwd.z, halfW};
            u.rightAndInnerOrH = {rtRight.x, rtRight.y, rtRight.z, halfH};
            aux.housingClearance = 4.0f;
            aux.softX = 0.15f;
            aux.softY = 0.15f;
        } else if (obj.kind == "spot") {
            lightType = RT_LIGHT_TYPE_SPOT;
            const float radius = ClampFinite(obj.studio.sourceRadius, 1.0f, 128.0f, 8.0f);
            const float power = baseIntensity * range * range / (8.0f * radius * radius);
            const float outerHalf = std::clamp(obj.cone * 0.5f, 1.0f, 89.0f);
            const float cosOuter = std::cos(outerHalf * kDegToRad);
            const float cosInner = (std::min)(0.9999f, cosOuter + 0.12f);
            u.colorAndRange = {linR * power, linG * power, linB * power, range};
            u.dirAndConeOrW = {rtFwd.x, rtFwd.y, rtFwd.z, cosOuter};
            u.rightAndInnerOrH = {rtRight.x, rtRight.y, rtRight.z, cosInner};
            studioShadowRad = std::clamp(radius * 0.25f, 1.0f, 6.0f);
            aux.housingClearance = std::clamp((std::max)(studioShadowRad + 2.0f, 4.0f), 1.0f, (std::max)(1.0f, range * 0.35f));
            aux.softX = radius;
        } else {
            const float radius = ClampFinite(obj.studio.sourceRadius, 1.0f, 256.0f, 16.0f);
            lightType = (radius > 1.5f) ? RT_LIGHT_TYPE_SPHERE_AREA : RT_LIGHT_TYPE_POINT;
            const float power = baseIntensity * range * range / (8.0f * radius * radius);
            u.colorAndRange = {linR * power, linG * power, linB * power, range};
            u.dirAndConeOrW = {rtFwd.x, rtFwd.y, rtFwd.z, radius};
            u.rightAndInnerOrH = {rtRight.x, rtRight.y, rtRight.z, 0.0f};
            studioShadowRad = std::clamp(radius * 0.25f, 1.0f, 6.0f);
            aux.housingClearance = std::clamp((std::max)(studioShadowRad + 2.0f, 4.0f), 1.0f, (std::max)(1.0f, range * 0.35f));
        }

        u.posAndType = {rtPos.x, rtPos.y, rtPos.z, BitsToFloat((lightType & 0xFFu) | flags | RT_LIGHT_SHAPE_DEFAULT)};
        const std::string key = "studio:" + std::to_string(obj.id);
        const uint32_t stableId = RtComputeStableLightId(key, rtPos, lightType);
        const uint32_t packedRad16 = static_cast<uint32_t>(std::lround(std::clamp(studioShadowRad, 0.0f, 64.0f) * 256.0f)) & 0xFFFFu;
        aux.stableHash16Pad = (stableId & 0xFFFFu) | (packedRad16 << 16u);
        candidates.push_back({u, aux, stableId, 2e12f + baseIntensity * range}); // Studio lights always high priority
    }

    // 3. Emissive doorway portals & artist bounce cards
    for (size_t i = 0; i < emissiveCards.size(); ++i) {
        const auto& card = emissiveCards[i];
        if (!card.enabled) continue;
        const float intensity = ClampFinite(card.intensity, 0.0f, 1e6f, 0.0f);
        const float range = ClampFinite(card.range, 1.0f, 10000.0f, 512.0f);
        const float linR = Relight::Linear(std::clamp(card.color.x, 0.0f, 1.0f));
        const float linG = Relight::Linear(std::clamp(card.color.y, 0.0f, 1.0f));
        const float linB = Relight::Linear(std::clamp(card.color.z, 0.0f, 1.0f));
        if (intensity <= 1e-6f || (std::max)(linR, (std::max)(linG, linB)) <= 1e-6f) continue;

        Environment::Vec3 fwd{}, right{}, up{};
        Relight::LightBasis({card.angles.x, card.angles.y, card.angles.z}, fwd, right, up);
        const RtFloat3 rtFwd = SafeNormalize(ToRt(fwd), {1.0f, 0.0f, 0.0f});
        const RtFloat3 rtRight = SafeNormalize(ToRt(right), {0.0f, 1.0f, 0.0f});

        uint32_t flags = 0u;
        if (card.castsShadows)  flags |= RT_LIGHT_FLAG_CASTS_SHADOW;
        if (card.doorwayPortal) flags |= RT_LIGHT_FLAG_DOORWAY_PORTAL;
        if (card.twoSided)      flags |= RT_LIGHT_FLAG_TWO_SIDED;

        UnifiedLight u{};
        u.posAndType = {card.position.x, card.position.y, card.position.z,
                        BitsToFloat((RT_LIGHT_TYPE_EMISSIVE_CARD & 0xFFu) | flags | RT_LIGHT_SHAPE_DEFAULT)};
        u.colorAndRange = {linR * intensity, linG * intensity, linB * intensity, range};
        u.dirAndConeOrW = {rtFwd.x, rtFwd.y, rtFwd.z, ClampFinite(card.halfWidth, 0.5f, 1024.0f, 32.0f)};
        u.rightAndInnerOrH = {rtRight.x, rtRight.y, rtRight.z, ClampFinite(card.halfHeight, 0.5f, 1024.0f, 48.0f)};

        RtLightAuxData aux{};
        aux.housingClearance = 1.0f;
        aux.softX = ClampFinite(card.softX, 0.0f, 1.0f, 0.2f);
        aux.softY = ClampFinite(card.softY, 0.0f, 1.0f, 0.2f);
        const std::string key = !card.identity.empty() ? card.identity : ("card:" + std::to_string(i));
        const uint32_t stableId = RtComputeStableLightId(key, card.position, RT_LIGHT_TYPE_EMISSIVE_CARD);
        aux.stableHash16Pad = (stableId & 0xFFFFu);
        candidates.push_back({u, aux, stableId, 3e12f + intensity});
    }

    if (candidates.size() > kRtMaxUnifiedLights) {
        std::partial_sort(candidates.begin(), candidates.begin() + kRtMaxUnifiedLights, candidates.end(),
                          [](const RankedCandidate& a, const RankedCandidate& b) {
                              return a.priority != b.priority ? a.priority > b.priority : a.stableId < b.stableId;
                          });
        candidates.resize(kRtMaxUnifiedLights);
    }

    outBatch.lights.reserve(candidates.size());
    outBatch.aux.reserve(candidates.size());
    outBatch.stableIds.reserve(candidates.size());
    for (const auto& c : candidates) {
        outBatch.lights.push_back(c.light);
        outBatch.aux.push_back(c.aux);
        outBatch.stableIds.push_back(c.stableId);
    }
}

void BuildPrevToCurrLightRemap(
    const std::vector<uint32_t>& prevStableIds,
    const std::vector<uint32_t>& currStableIds,
    std::vector<uint32_t>& outRemap)
{
    outRemap.assign(kRtMaxUnifiedLights, RT_INVALID_INDEX);
    if (prevStableIds.empty() || currStableIds.empty()) return;

    std::unordered_map<uint32_t, uint32_t> currMap;
    currMap.reserve(currStableIds.size() * 2);
    for (uint32_t i = 0; i < currStableIds.size() && i < kRtMaxUnifiedLights; ++i) {
        currMap.emplace(currStableIds[i], i);
    }
    for (uint32_t i = 0; i < prevStableIds.size() && i < kRtMaxUnifiedLights; ++i) {
        const auto it = currMap.find(prevStableIds[i]);
        if (it != currMap.end()) {
            outRemap[i] = it->second;
        }
    }
}

RtDirectLightVramEstimate EstimateDirectLightVram(uint32_t width, uint32_t height, bool fullResDi) {
    RtDirectLightVramEstimate e{};
    const uint64_t pixels = uint64_t(width) * uint64_t(height);
    const uint32_t tilesX = (width + kRtScreenTileSize - 1u) / kRtScreenTileSize;
    const uint32_t tilesY = (height + kRtScreenTileSize - 1u) / kRtScreenTileSize;
    const uint64_t screenClusterBytes = uint64_t(tilesX) * tilesY * kRtScreenZSlices * kRtClusterStrideU32 * 4ull;
    const uint64_t worldGridBytes = uint64_t(kRtWorldGridX) * kRtWorldGridY * kRtWorldGridZ * kRtWorldCellStrideU32 * 4ull;
    const uint64_t lightTableBytes = uint64_t(kRtMaxUnifiedLights) * (sizeof(UnifiedLight) + sizeof(RtLightAuxData) + 4ull);
    e.lightAndGridBytes = screenClusterBytes + worldGridBytes + lightTableBytes + kRtVmNearbyStrideU32 * 4ull;

    // IN_PENUMBRA (2B) + IN_TRANSLUCENCY (4B) + sunVisOut (2B) + sunUnshadowedHdr (8B) = 16 B/px
    e.sunSigmaBytes = pixels * 16ull;

    // 2x ping-pong reservoirs (24 B each) at half-res (default) or full-res
    const uint64_t diW = fullResDi ? width : ((width + 1u) / 2u);
    const uint64_t diH = fullResDi ? height : ((height + 1u) / 2u);
    e.restirDiBytes = diW * diH * sizeof(RtDiReservoirGpu) * 2ull;
    e.totalBytes = e.lightAndGridBytes + e.sunSigmaBytes + e.restirDiBytes;
    return e;
}

// ============================================================================
// RtDirectLightPass DX12 Implementation
// ============================================================================

RtDirectLightPass::~RtDirectLightPass() {
    Shutdown();
}

bool RtDirectLightPass::CreateBuffer(
    uint64_t bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES initialState,
    D3D12_RESOURCE_FLAGS flags, ComPtr<ID3D12Resource>& out, std::string* errorOut)
{
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = heap;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = (std::max)(bytes, uint64_t(256));
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = flags;
    const HRESULT hr = m_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initialState, nullptr, IID_PPV_ARGS(&out));
    if (FAILED(hr)) {
        SetError(errorOut, "RtDirectLight::CreateBuffer", hr);
        return false;
    }
    return true;
}

bool RtDirectLightPass::CreateTexture2D(
    uint32_t w, uint32_t h, DXGI_FORMAT fmt, D3D12_RESOURCE_STATES initialState,
    D3D12_RESOURCE_FLAGS flags, ComPtr<ID3D12Resource>& out, std::string* errorOut)
{
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = (std::max)(w, 1u);
    rd.Height = (std::max)(h, 1u);
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = fmt;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rd.Flags = flags;
    const HRESULT hr = m_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initialState, nullptr, IID_PPV_ARGS(&out));
    if (FAILED(hr)) {
        SetError(errorOut, "RtDirectLight::CreateTexture2D", hr);
        return false;
    }
    return true;
}

bool RtDirectLightPass::CreateRootSignatures(std::string* errorOut) {
    auto buildSig = [&](UINT srvCount, UINT uavCount, ComPtr<ID3D12RootSignature>& outSig) -> bool {
        D3D12_DESCRIPTOR_RANGE1 srvRange{};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = srvCount;
        srvRange.BaseShaderRegister = 1;
        srvRange.RegisterSpace = 0;
        srvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

        D3D12_DESCRIPTOR_RANGE1 uavRange{};
        uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uavRange.NumDescriptors = uavCount;
        uavRange.BaseShaderRegister = 0;
        uavRange.RegisterSpace = 0;
        uavRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

        D3D12_DESCRIPTOR_RANGE1 bindlessRanges[4]{};
        for (UINT s = 0; s < 4; ++s) {
            bindlessRanges[s].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            bindlessRanges[s].NumDescriptors = UINT_MAX;
            bindlessRanges[s].BaseShaderRegister = 0;
            bindlessRanges[s].RegisterSpace = s + 1;
            bindlessRanges[s].Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
        }

        D3D12_ROOT_PARAMETER1 params[8]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor = {0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE};
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[1].Descriptor = {0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE}; // TLAS t0
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable = {1, &srvRange};
        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[3].DescriptorTable = {1, &uavRange};
        for (UINT s = 0; s < 4; ++s) {
            params[4 + s].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[4 + s].DescriptorTable = {1, &bindlessRanges[s]};
        }

        D3D12_STATIC_SAMPLER_DESC samplers[3]{};
        const D3D12_TEXTURE_ADDRESS_MODE modes[3] = {
            D3D12_TEXTURE_ADDRESS_MODE_WRAP,
            D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
            D3D12_TEXTURE_ADDRESS_MODE_MIRROR,
        };
        for (UINT s = 0; s < 3; ++s) {
            samplers[s].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
            samplers[s].AddressU = modes[s];
            samplers[s].AddressV = modes[s];
            samplers[s].AddressW = modes[s];
            samplers[s].MaxLOD = D3D12_FLOAT32_MAX;
            samplers[s].ShaderRegister = s;
            samplers[s].RegisterSpace = 0;
            samplers[s].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        }

        D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
        desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
        desc.Desc_1_1.NumParameters = 8;
        desc.Desc_1_1.pParameters = params;
        desc.Desc_1_1.NumStaticSamplers = 3;
        desc.Desc_1_1.pStaticSamplers = samplers;
        desc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

        ComPtr<ID3DBlob> sigBlob, errBlob;
        HRESULT hr = D3D12SerializeVersionedRootSignature(&desc, &sigBlob, &errBlob);
        if (FAILED(hr)) {
            if (errorOut && errBlob) {
                *errorOut = std::string(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize());
            } else {
                SetError(errorOut, "D3D12SerializeVersionedRootSignature", hr);
            }
            return false;
        }
        hr = m_device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&outSig));
        if (FAILED(hr)) {
            SetError(errorOut, "CreateRootSignature", hr);
            return false;
        }
        return true;
    };

    // Sun pass: SRV t1..t12 (12), UAV u0..u5 (6: penumbra, translucency, sunVis, directDiff, directSpec, sunUnshadowedHdr)
    // DI pass:  SRV t1..t20 (20), UAV u0..u5 (6)
    return buildSig(12, 6, m_sunRootSig) && buildSig(20, 6, m_diRootSig);
}

bool RtDirectLightPass::CreatePipelines(const RtDirectLightBytecodes& codes, std::string* errorOut) {
    auto makePso = [&](ID3D12RootSignature* rs, const RtBytecodeSpan& bc, ComPtr<ID3D12PipelineState>& out, const char* name) -> bool {
        if (!bc.data || !bc.size) return true; // Optional until DXC headers are linked
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = rs;
        pd.CS = {bc.data, bc.size};
        const HRESULT hr = m_device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&out));
        if (FAILED(hr)) {
            SetError(errorOut, name, hr);
            return false;
        }
        return true;
    };

    return makePso(m_sunRootSig.Get(), codes.directSunTrace,          m_sunTracePso,      "PSO(TraceDirectSun)")
        && makePso(m_sunRootSig.Get(), codes.directSunFilterFallback, m_sunFilterPso,     "PSO(FilterDirectSunFallback)")
        && makePso(m_diRootSig.Get(),  codes.clearLightGrids,         m_clearGridsPso,    "PSO(ClearLightGrids)")
        && makePso(m_diRootSig.Get(),  codes.binLightsToGrids,        m_binLightsPso,     "PSO(BinLightsToGrids)")
        && makePso(m_diRootSig.Get(),  codes.restirDiInitial,         m_diInitialPso,     "PSO(RestirDiInitial)")
        && makePso(m_diRootSig.Get(),  codes.restirDiTemporalSpatial, m_diTempSpatialPso, "PSO(RestirDiTemporalSpatial)")
        && makePso(m_diRootSig.Get(),  codes.restirDiFinalShade,      m_diFinalShadePso,  "PSO(RestirDiFinalShade)");
}

bool RtDirectLightPass::CreateStaticLightBuffers(std::string* errorOut) {
    const uint64_t lightsBytes = uint64_t(kRtMaxUnifiedLights) * sizeof(UnifiedLight);
    const uint64_t auxBytes    = uint64_t(kRtMaxUnifiedLights) * sizeof(RtLightAuxData);
    const uint64_t remapBytes  = uint64_t(kRtMaxUnifiedLights) * sizeof(uint32_t);
    const uint64_t worldBytes  = uint64_t(kRtWorldGridX) * kRtWorldGridY * kRtWorldGridZ * kRtWorldCellStrideU32 * sizeof(uint32_t);
    const uint64_t vmBytes     = uint64_t(kRtVmNearbyStrideU32) * sizeof(uint32_t);

    if (!CreateBuffer(lightsBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_NONE, m_lightsGpu, errorOut) ||
        !CreateBuffer(auxBytes,    D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_NONE, m_auxGpu, errorOut) ||
        !CreateBuffer(remapBytes,  D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_NONE, m_remapGpu, errorOut) ||
        !CreateBuffer(worldBytes,  D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_worldGridGpu, errorOut) ||
        !CreateBuffer(vmBytes,     D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_vmNearbyGpu, errorOut)) {
        return false;
    }

    for (uint32_t s = 0; s < RT_FRAME_RING_SLOTS; ++s) {
        if (!CreateBuffer(lightsBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, m_slots[s].lightsUpload, errorOut) ||
            !CreateBuffer(auxBytes,    D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, m_slots[s].auxUpload, errorOut) ||
            !CreateBuffer(remapBytes,  D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, m_slots[s].remapUpload, errorOut) ||
            !CreateBuffer(sizeof(DirectSunCbGpu), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, m_slots[s].sunCbUpload, errorOut) ||
            !CreateBuffer(sizeof(RestirDiCbGpu),  D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, m_slots[s].diCbUpload, errorOut)) {
            return false;
        }
    }
    return true;
}

bool RtDirectLightPass::Initialize(ID3D12Device5* device, const RtDirectLightBytecodes* overrides, std::string* errorOut) {
    Shutdown();
    if (!device) {
        if (errorOut) *errorOut = "RtDirectLightPass::Initialize: null device";
        return false;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS opts{};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opts, sizeof(opts))) &&
        !opts.TypedUAVLoadAdditionalFormats) {
        if (errorOut) *errorOut = "RtDirectLightPass::Initialize: GPU lacks TypedUAVLoadAdditionalFormats (RGBA16F UAV read-modify-write)";
        return false;
    }
    m_device = device;
    m_descSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    // Local descriptor heap for staging Sun + DI pass SRVs/UAVs (3 slots x kRtDirectDescPerSlot descriptors)
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = RT_FRAME_RING_SLOTS * kRtDirectDescPerSlot;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    const HRESULT hr = m_device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_localHeap));
    if (FAILED(hr)) {
        SetError(errorOut, "CreateDescriptorHeap(RtDirectLight)", hr);
        Shutdown();
        return false;
    }

    const RtDirectLightBytecodes codes = ResolveBytecodes(overrides);
    if (!CreateRootSignatures(errorOut) ||
        !CreatePipelines(codes, errorOut) ||
        !CreateStaticLightBuffers(errorOut)) {
        Shutdown();
        return false;
    }

    m_initialized = true;
    return true;
}

void RtDirectLightPass::Shutdown() {
    m_initialized = false;
    m_hasHistory = false;
    m_deferSunShadowMod = false;
    m_width = m_height = m_diWidth = m_diHeight = m_screenTilesX = m_screenTilesY = 0u;
    m_activeLightCount = 0u;
    m_allocatedVramBytes = 0u;
    m_prevStableIds.clear();
    m_remapScratch.clear();

    m_inPenumbra.Reset();
    m_inTranslucency.Reset();
    m_sunVisRaw.Reset();
    m_sunVisOut.Reset();
    m_directDiffuse.Reset();
    m_directSpecular.Reset();
    m_sunUnshadowedHdr.Reset();
    m_reservoirs[0].Reset();
    m_reservoirs[1].Reset();
    m_reservoirTemp.Reset();
    m_screenClustersGpu.Reset();

    m_lightsGpu.Reset();
    m_auxGpu.Reset();
    m_remapGpu.Reset();
    m_worldGridGpu.Reset();
    m_vmNearbyGpu.Reset();
    for (auto& slot : m_slots) slot = RingSlot{};

    m_localHeap.Reset();
    m_sunTracePso.Reset();
    m_sunFilterPso.Reset();
    m_clearGridsPso.Reset();
    m_binLightsPso.Reset();
    m_diInitialPso.Reset();
    m_diTempSpatialPso.Reset();
    m_diFinalShadePso.Reset();
    m_sunRootSig.Reset();
    m_diRootSig.Reset();
    m_device.Reset();
}

bool RtDirectLightPass::EnsureResolution(uint32_t width, uint32_t height, bool fullResDi, std::string* errorOut) {
    if (!m_initialized || width == 0u || height == 0u) return false;
    if (m_width == width && m_height == height && m_fullResDi == fullResDi && m_inPenumbra) {
        return true;
    }

    m_inPenumbra.Reset();
    m_inTranslucency.Reset();
    m_sunVisRaw.Reset();
    m_sunVisOut.Reset();
    m_directDiffuse.Reset();
    m_directSpecular.Reset();
    m_sunUnshadowedHdr.Reset();
    m_reservoirs[0].Reset();
    m_reservoirs[1].Reset();
    m_reservoirTemp.Reset();
    m_screenClustersGpu.Reset();

    const uint32_t diW = fullResDi ? width : ((width + 1u) / 2u);
    const uint32_t diH = fullResDi ? height : ((height + 1u) / 2u);
    const uint32_t tilesX = (width + kRtScreenTileSize - 1u) / kRtScreenTileSize;
    const uint32_t tilesY = (height + kRtScreenTileSize - 1u) / kRtScreenTileSize;
    const uint64_t screenClusterBytes = uint64_t(tilesX) * tilesY * kRtScreenZSlices * kRtClusterStrideU32 * sizeof(uint32_t);
    const uint64_t reservoirBytes = uint64_t(diW) * diH * sizeof(RtDiReservoirGpu);

    if (!CreateTexture2D(width, height, DXGI_FORMAT_R16_FLOAT,          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_inPenumbra, errorOut) ||
        !CreateTexture2D(width, height, DXGI_FORMAT_R8G8B8A8_UNORM,     D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_inTranslucency, errorOut) ||
        !CreateTexture2D(width, height, DXGI_FORMAT_R16_FLOAT,          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_sunVisRaw, errorOut) ||
        !CreateTexture2D(width, height, DXGI_FORMAT_R16_FLOAT,          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_sunVisOut, errorOut) ||
        !CreateTexture2D(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_directDiffuse, errorOut) ||
        !CreateTexture2D(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_directSpecular, errorOut) ||
        !CreateTexture2D(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_sunUnshadowedHdr, errorOut) ||
        !CreateBuffer(screenClusterBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_screenClustersGpu, errorOut) ||
        !CreateBuffer(reservoirBytes,     D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_reservoirs[0], errorOut) ||
        !CreateBuffer(reservoirBytes,     D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_reservoirs[1], errorOut) ||
        !CreateBuffer(reservoirBytes,     D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_reservoirTemp, errorOut)) {
        return false;
    }

    m_width = width;
    m_height = height;
    m_diWidth = diW;
    m_diHeight = diH;
    m_screenTilesX = tilesX;
    m_screenTilesY = tilesY;
    m_fullResDi = fullResDi;
    m_hasHistory = false;
    m_reservoirHistory = 0u;

    const RtDirectLightVramEstimate est = EstimateDirectLightVram(width, height, fullResDi);
    m_allocatedVramBytes = est.totalBytes;
    return true;
}

bool RtDirectLightPass::UploadLightBatch(uint32_t ringSlot, const RtUnifiedLightBatch& batch, std::string* errorOut) {
    if (!m_initialized) return false;
    const uint32_t slotIdx = ringSlot % RT_FRAME_RING_SLOTS;
    RingSlot& slot = m_slots[slotIdx];

    const uint32_t count = static_cast<uint32_t>((std::min)(batch.lights.size(), size_t(kRtMaxUnifiedLights)));
    slot.lightCount = count;
    m_activeLightCount = count;

    BuildPrevToCurrLightRemap(m_prevStableIds, batch.stableIds, m_remapScratch);
    m_prevStableIds.assign(batch.stableIds.begin(), batch.stableIds.begin() + count);

    auto copyToUpload = [&](ID3D12Resource* res, const void* src, size_t bytes, const char* op) -> bool {
        if (bytes == 0) return true;
        void* mapped = nullptr;
        D3D12_RANGE empty{};
        const HRESULT hr = res->Map(0, &empty, &mapped);
        if (FAILED(hr)) {
            SetError(errorOut, op, hr);
            return false;
        }
        std::memcpy(mapped, src, bytes);
        res->Unmap(0, nullptr);
        return true;
    };

    if (count > 0u) {
        if (!copyToUpload(slot.lightsUpload.Get(), batch.lights.data(), size_t(count) * sizeof(UnifiedLight), "Map(lightsUpload)") ||
            !copyToUpload(slot.auxUpload.Get(),    batch.aux.data(),    size_t(count) * sizeof(RtLightAuxData), "Map(auxUpload)")) {
            return false;
        }
    }
    if (!copyToUpload(slot.remapUpload.Get(), m_remapScratch.data(), m_remapScratch.size() * sizeof(uint32_t), "Map(remapUpload)")) {
        return false;
    }
    return true;
}

bool RtDirectLightPass::RecordUploadLightsOnly(
    ID3D12GraphicsCommandList4* cmd,
    uint32_t ringSlot,
    bool binWorldGrid,
    const RtDirectLightDispatchDesc* gridDesc,
    std::string* errorOut)
{
    if (!m_initialized || !cmd) {
        if (errorOut) *errorOut = "RtDirectLightPass::RecordUploadLightsOnly: not initialized";
        return false;
    }
    const uint32_t slotIdx = ringSlot % RT_FRAME_RING_SLOTS;
    RingSlot& slot = m_slots[slotIdx];
    const uint32_t lightCount = slot.lightCount;
    m_activeLightCount = lightCount;
    m_deferSunShadowMod = false;
    m_hasHistory = false;

    const bool runGridBin = binWorldGrid && gridDesc != nullptr && m_clearGridsPso != nullptr;
    if (runGridBin) {
        if (!EnsureResolution(gridDesc->frame.renderDims.x, gridDesc->frame.renderDims.y, gridDesc->fullResDi, errorOut)) {
            return false;
        }
    }

    // 1. Copy ring-slot light buffers -> GPU DEFAULT heap (~0.05 ms)
    {
        D3D12_RESOURCE_BARRIER toCopy[3] = {
            Transition(m_lightsGpu.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST),
            Transition(m_auxGpu.Get(),    D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST),
            Transition(m_remapGpu.Get(),  D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST),
        };
        cmd->ResourceBarrier(3, toCopy);
        if (lightCount > 0u) {
            cmd->CopyBufferRegion(m_lightsGpu.Get(), 0, slot.lightsUpload.Get(), 0, uint64_t(lightCount) * sizeof(UnifiedLight));
            cmd->CopyBufferRegion(m_auxGpu.Get(),    0, slot.auxUpload.Get(),    0, uint64_t(lightCount) * sizeof(RtLightAuxData));
        }
        cmd->CopyBufferRegion(m_remapGpu.Get(), 0, slot.remapUpload.Get(), 0, uint64_t(kRtMaxUnifiedLights) * sizeof(uint32_t));

        const D3D12_RESOURCE_STATES postCopyState = runGridBin
            ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
            : D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_BARRIER postCopy[3] = {
            Transition(m_lightsGpu.Get(), D3D12_RESOURCE_STATE_COPY_DEST, postCopyState),
            Transition(m_auxGpu.Get(),    D3D12_RESOURCE_STATE_COPY_DEST, postCopyState),
            Transition(m_remapGpu.Get(),  D3D12_RESOURCE_STATE_COPY_DEST, postCopyState),
        };
        cmd->ResourceBarrier(3, postCopy);
    }

    if (!runGridBin) {
        return true;
    }

    // 2. Optional lightweight ClearLightGrids + BinLightsToGrids for WorldLightGrid consumers
    //    (Reflections / Volumetrics in Hybrid mode when Direct Local Lights are OFF — 0.00 ms rays!)
    const RtDirectLightDispatchDesc& desc = *gridDesc;
    const float cellSize = kRtDefaultWorldCellSize;
    const float halfX = float(kRtWorldGridX) * 0.5f * cellSize;
    const float halfY = float(kRtWorldGridY) * 0.5f * cellSize;
    const float halfZ = float(kRtWorldGridZ) * 0.5f * cellSize;
    m_lastWorldGridOriginAndSize = {
        std::floor((desc.frame.cameraPosAndTime.x - halfX) / cellSize) * cellSize,
        std::floor((desc.frame.cameraPosAndTime.y - halfY) / cellSize) * cellSize,
        std::floor((desc.frame.cameraPosAndTime.z - halfZ) / cellSize) * cellSize,
        cellSize,
    };
    const float zNear = (std::max)(desc.clusterZNear, 1.0f);
    const float zFar  = (std::max)(desc.clusterZFar, zNear + 64.0f);
    const float logZScale = float(kRtScreenZSlices) / std::log2(zFar / zNear);

    RestirDiCbGpu diCb{};
    diCb.frame = desc.frame;
    diCb.frame.modeAndFlags.w = lightCount;
    diCb.frame.sceneCounts.x = (desc.instanceCount > 0u) ? desc.instanceCount : desc.frame.sceneCounts.x;
    diCb.frame.sceneCounts.y = (desc.materialCount > 0u) ? desc.materialCount : desc.frame.sceneCounts.y;
    diCb.gridDims = {m_diWidth, m_diHeight, m_screenTilesX, m_screenTilesY};
    diCb.worldGridOriginAndSize = m_lastWorldGridOriginAndSize;
    diCb.depthSliceParams = {zNear, zFar, logZScale, ClampFinite(desc.biasScale, 0.25f, 4.0f, 1.0f)};
    diCb.diConfig = {1.0f, 1.0f, 16.0f, 0.0f};
    diCb.diQuality = {1.0f, 1.0f, 1.0f, 1.0f};
    diCb.diTuning = {1.0f, ClampFinite(desc.lampSoftnessScale, 0.0f, 5.0f, 1.0f), 1.0f, 0.0f};
    void* mapped = nullptr;
    D3D12_RANGE empty{};
    if (SUCCEEDED(slot.diCbUpload->Map(0, &empty, &mapped))) {
        std::memcpy(mapped, &diCb, sizeof(diCb));
        slot.diCbUpload->Unmap(0, nullptr);
    }

    ID3D12DescriptorHeap* activeHeap = m_localHeap.Get();
    D3D12_CPU_DESCRIPTOR_HANDLE baseCpu = m_localHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE baseGpu = m_localHeap->GetGPUDescriptorHandleForHeapStart();
    baseCpu.ptr += SIZE_T(slotIdx * kRtDirectDescPerSlot) * m_descSize;
    baseGpu.ptr += UINT64(slotIdx * kRtDirectDescPerSlot) * m_descSize;
    if (desc.shaderVisibleHeap && desc.passDescCpuBase.ptr && desc.passDescGpuBase.ptr) {
        activeHeap = desc.shaderVisibleHeap;
        baseCpu = desc.passDescCpuBase;
        baseGpu = desc.passDescGpuBase;
    }
    auto cpuAt = [&](uint32_t idx) -> D3D12_CPU_DESCRIPTOR_HANDLE {
        return {baseCpu.ptr + SIZE_T(idx) * m_descSize};
    };
    auto gpuAt = [&](uint32_t idx) -> D3D12_GPU_DESCRIPTOR_HANDLE {
        return {baseGpu.ptr + UINT64(idx) * m_descSize};
    };
    auto makeNullTexSrv = [&](DXGI_FORMAT fmt, uint32_t idx) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = fmt;
        sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Texture2D.MipLevels = 1;
        m_device->CreateShaderResourceView(nullptr, &sd, cpuAt(idx));
    };
    auto makeStructSrv = [&](ID3D12Resource* r, uint32_t numElems, uint32_t stride, uint32_t idx) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (r) {
            sd.Format = DXGI_FORMAT_UNKNOWN;
            sd.Buffer.NumElements = (std::max)(numElems, 1u);
            sd.Buffer.StructureByteStride = stride;
        } else {
            sd.Format = DXGI_FORMAT_R32_UINT;
            sd.Buffer.NumElements = 1u;
            sd.Buffer.StructureByteStride = 0u;
        }
        m_device->CreateShaderResourceView(r, &sd, cpuAt(idx));
    };
    auto makeStructUav = [&](ID3D12Resource* r, uint32_t numElems, uint32_t stride, uint32_t idx) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        if (r) {
            ud.Format = DXGI_FORMAT_UNKNOWN;
            ud.Buffer.NumElements = (std::max)(numElems, 1u);
            ud.Buffer.StructureByteStride = stride;
        } else {
            ud.Format = DXGI_FORMAT_R32_UINT;
            ud.Buffer.NumElements = 1u;
            ud.Buffer.StructureByteStride = 0u;
        }
        m_device->CreateUnorderedAccessView(r, nullptr, &ud, cpuAt(idx));
    };
    auto makeNullTexUav = [&](DXGI_FORMAT fmt, uint32_t idx) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = fmt;
        ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        m_device->CreateUnorderedAccessView(nullptr, nullptr, &ud, cpuAt(idx));
    };

    const uint32_t clusterWords = m_screenTilesX * m_screenTilesY * kRtScreenZSlices * kRtClusterStrideU32;
    const uint32_t worldWords   = kRtWorldGridX * kRtWorldGridY * kRtWorldGridZ * kRtWorldCellStrideU32;

    for (uint32_t i = 24u; i <= 34u; ++i) {
        const DXGI_FORMAT fmt = (i == 24u || i == 33u) ? DXGI_FORMAT_R32_FLOAT
            : ((i == 26u || i == 34u) ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16G16B16A16_FLOAT);
        makeNullTexSrv(fmt, i);
    }
    makeStructSrv(nullptr, 1u, 0u, 35);
    makeStructSrv(nullptr, 1u, 0u, 36);
    makeStructSrv(m_lightsGpu.Get(), kRtMaxUnifiedLights, sizeof(UnifiedLight), 37);
    makeStructSrv(m_auxGpu.Get(),    kRtMaxUnifiedLights, sizeof(RtLightAuxData), 38);
    makeStructSrv(m_remapGpu.Get(),  kRtMaxUnifiedLights, sizeof(uint32_t), 39);
    makeStructSrv(nullptr, 1u, 0u, 40);
    makeStructSrv(nullptr, 1u, 0u, 41);
    makeStructSrv(nullptr, 1u, 0u, 42);
    makeStructSrv(nullptr, 1u, 0u, 43);

    makeStructUav(m_screenClustersGpu.Get(), clusterWords, sizeof(uint32_t), 44);
    makeStructUav(m_worldGridGpu.Get(),      worldWords, sizeof(uint32_t), 45);
    makeStructUav(m_vmNearbyGpu.Get(),       kRtVmNearbyStrideU32, sizeof(uint32_t), 46);
    makeStructUav(nullptr, 1u, 0u, 47);
    makeNullTexUav(DXGI_FORMAT_R16G16B16A16_FLOAT, 48);
    makeNullTexUav(DXGI_FORMAT_R16G16B16A16_FLOAT, 49);

    ID3D12DescriptorHeap* heaps[] = {activeHeap};
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetComputeRootSignature(m_diRootSig.Get());
    cmd->SetComputeRootConstantBufferView(0, slot.diCbUpload->GetGPUVirtualAddress());
    cmd->SetComputeRootShaderResourceView(1, desc.tlasGpuVa);
    cmd->SetComputeRootDescriptorTable(2, gpuAt(24));
    cmd->SetComputeRootDescriptorTable(3, gpuAt(44));

    D3D12_RESOURCE_BARRIER gridToUav[3] = {
        Transition(m_screenClustersGpu.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        Transition(m_worldGridGpu.Get(),      D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        Transition(m_vmNearbyGpu.Get(),       D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
    };
    cmd->ResourceBarrier(3, gridToUav);

    const uint32_t maxCells = (std::max)(
        m_screenTilesX * m_screenTilesY * kRtScreenZSlices,
        kRtWorldGridX * kRtWorldGridY * kRtWorldGridZ);
    cmd->SetPipelineState(m_clearGridsPso.Get());
    cmd->Dispatch((maxCells + 63u) / 64u, 1u, 1u);

    if (lightCount > 0u && m_binLightsPso) {
        D3D12_RESOURCE_BARRIER cleared[3] = {
            UavBarrier(m_screenClustersGpu.Get()),
            UavBarrier(m_worldGridGpu.Get()),
            UavBarrier(m_vmNearbyGpu.Get()),
        };
        cmd->ResourceBarrier(3, cleared);
        cmd->SetPipelineState(m_binLightsPso.Get());
        const uint32_t totalScreenClusters = m_screenTilesX * m_screenTilesY * kRtScreenZSlices;
        const uint32_t totalWorldCells = kRtWorldGridX * kRtWorldGridY * kRtWorldGridZ;
        const uint32_t binThreads = (std::max)(lightCount, (std::max)(totalScreenClusters, totalWorldCells));
        cmd->Dispatch((binThreads + 63u) / 64u, 1u, 1u);
    }

    D3D12_RESOURCE_BARRIER allCommon[6] = {
        Transition(m_screenClustersGpu.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON),
        Transition(m_worldGridGpu.Get(),      D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON),
        Transition(m_vmNearbyGpu.Get(),       D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON),
        Transition(m_lightsGpu.Get(),         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
        Transition(m_auxGpu.Get(),            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
        Transition(m_remapGpu.Get(),          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
    };
    cmd->ResourceBarrier(6, allCommon);
    return true;
}

bool RtDirectLightPass::RecordSyncA(
    ID3D12GraphicsCommandList4* cmd,
    uint32_t ringSlot,
    const RtDirectLightDispatchDesc& desc,
    std::string* errorOut)
{
    if (!m_initialized || !cmd) {
        if (errorOut) *errorOut = "RtDirectLightPass::RecordSyncA: not initialized";
        return false;
    }
    if (!desc.enableSunTrace && !desc.enableLocalLights) {
        return RecordUploadLightsOnly(cmd, ringSlot, /*binWorldGrid=*/true, &desc, errorOut);
    }
    if (!desc.tlasGpuVa || !desc.depthRes || !desc.normalRoughnessRes || !desc.matMetaNgRes) {
        if (errorOut) *errorOut = "RtDirectLightPass::RecordSyncA: missing required resources";
        return false;
    }
    if (!EnsureResolution(desc.frame.renderDims.x, desc.frame.renderDims.y, desc.fullResDi, errorOut)) {
        return false;
    }
    if (desc.enableSunTrace && !m_sunTracePso) {
        if (errorOut) *errorOut = "RtDirectLightPass::RecordSyncA: shader bytecodes not loaded";
        return false;
    }

    const uint32_t slotIdx = ringSlot % RT_FRAME_RING_SLOTS;
    RingSlot& slot = m_slots[slotIdx];
    const uint32_t lightCount = slot.lightCount;

    // 1. Copy ring-slot light buffers -> GPU DEFAULT heap
    {
        D3D12_RESOURCE_BARRIER toCopy[3] = {
            Transition(m_lightsGpu.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST),
            Transition(m_auxGpu.Get(),    D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST),
            Transition(m_remapGpu.Get(),  D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST),
        };
        cmd->ResourceBarrier(3, toCopy);
        if (lightCount > 0u) {
            cmd->CopyBufferRegion(m_lightsGpu.Get(), 0, slot.lightsUpload.Get(), 0, uint64_t(lightCount) * sizeof(UnifiedLight));
            cmd->CopyBufferRegion(m_auxGpu.Get(),    0, slot.auxUpload.Get(),    0, uint64_t(lightCount) * sizeof(RtLightAuxData));
        }
        cmd->CopyBufferRegion(m_remapGpu.Get(), 0, slot.remapUpload.Get(), 0, uint64_t(kRtMaxUnifiedLights) * sizeof(uint32_t));
        D3D12_RESOURCE_BARRIER toSrv[3] = {
            Transition(m_lightsGpu.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            Transition(m_auxGpu.Get(),    D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            Transition(m_remapGpu.Get(),  D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        cmd->ResourceBarrier(3, toSrv);
    }

    // 2. Populate DirectSun & RestirDi CBVs
    const uint32_t effInstanceCount = (desc.instanceCount > 0u) ? desc.instanceCount : desc.frame.sceneCounts.x;
    const uint32_t effMaterialCount = (desc.materialCount > 0u) ? desc.materialCount : desc.frame.sceneCounts.y;
    const bool isOffline = (desc.frame.modeAndFlags.x == RT_QUALITY_OFFLINE);
    const bool runSunTrace = desc.enableSunTrace && (m_sunTracePso != nullptr);
    const bool runLocalShade = desc.enableLocalLights && (m_diFinalShadePso != nullptr);
    const bool deferSunShadowMod = runSunTrace && desc.useExternalSigmaDenoiser && !isOffline;
    m_deferSunShadowMod = deferSunShadowMod;
    {
        DirectSunCbGpu sunCb{};
        sunCb.frame = desc.frame;
        sunCb.frame.modeAndFlags.w = lightCount;
        sunCb.frame.sceneCounts.x = effInstanceCount;
        sunCb.frame.sceneCounts.y = effMaterialCount;
        sunCb.hdri = desc.hdri;
        // Physically crisp sun angular half-angle: default 0.55 deg (0.0096 rad), clamped [0.11 deg .. 2.52 deg]
        // so explicit user `sun_angle` (0..5 deg full diameter) works cleanly while guarding huge HDRI sun blobs.
        constexpr float kDefaultSunHalfRad = 0.0096f;
        constexpr float kMinSunHalfRad     = 0.0020f;
        constexpr float kMaxSunHalfRad     = 0.0440f;
        const float rawTan = sunCb.hdri.sunDirAndRadius.w;
        const float clampedHalfRad = (std::isfinite(rawTan) && rawTan > 1e-5f)
            ? std::clamp(std::atan(rawTan), kMinSunHalfRad, kMaxSunHalfRad)
            : kDefaultSunHalfRad;
        sunCb.hdri.sunDirAndRadius.w = std::tan(clampedHalfRad);
        const uint32_t effSunSamples = ((deferSunShadowMod && !desc.useFractionalSunVisibility) || (!isOffline && desc.frame.modeAndFlags.x == RT_QUALITY_PERF))
            ? 1u
            : std::clamp(desc.sunSamples, 1u, 16u);
        sunCb.sunParams = {
            float(effSunSamples),
            ClampFinite(desc.sunSoftnessScale, 0.0f, 4.0f, 1.0f),
            ClampFinite(desc.sunMaxRayDist, 256.0f, 65536.0f, 16384.0f),
            0.0f,
        };
        uint32_t sunFlags = (1u << 4); // RT_SUN_FLAG_USE_VM_GUARD always active for viewmodels (#51)
        if (desc.enableParticleShadows) sunFlags |= (1u << 0);
        if (desc.enableStainedGlass)    sunFlags |= (1u << 1);
        if (isOffline)                  sunFlags |= (1u << 2);
        if (desc.nrdOctNormalEncoding)  sunFlags |= (1u << 3);
        if (deferSunShadowMod)          sunFlags |= (1u << 5); // RT_SUN_FLAG_DEFER_SHADOW_MOD
        sunCb.sunFlagsAndBias = {
            ClampFinite(desc.biasScale, 0.25f, 4.0f, 1.0f),
            1.0f,
            ClampFinite(desc.backlitSssStrength, 0.0f, 4.0f, 1.0f),
            BitsToFloat(sunFlags),
        };
        void* p = nullptr;
        D3D12_RANGE empty{};
        if (SUCCEEDED(slot.sunCbUpload->Map(0, &empty, &p))) {
            std::memcpy(p, &sunCb, sizeof(sunCb));
            slot.sunCbUpload->Unmap(0, nullptr);
        }

        // Camera-centered snapped world grid origin (reused by RTGI / Reflections / Volumetrics)
        const float cellSize = kRtDefaultWorldCellSize;
        const float halfX = float(kRtWorldGridX) * 0.5f * cellSize;
        const float halfY = float(kRtWorldGridY) * 0.5f * cellSize;
        const float halfZ = float(kRtWorldGridZ) * 0.5f * cellSize;
        m_lastWorldGridOriginAndSize = {
            std::floor((desc.frame.cameraPosAndTime.x - halfX) / cellSize) * cellSize,
            std::floor((desc.frame.cameraPosAndTime.y - halfY) / cellSize) * cellSize,
            std::floor((desc.frame.cameraPosAndTime.z - halfZ) / cellSize) * cellSize,
            cellSize,
        };

        const float zNear = (std::max)(desc.clusterZNear, 1.0f);
        const float zFar  = (std::max)(desc.clusterZFar, zNear + 64.0f);
        const float logZScale = float(kRtScreenZSlices) / std::log2(zFar / zNear);

        uint32_t diFlags = runSunTrace ? (1u << 7) : 0u; // RT_DI_FLAG_ADDITIVE_TO_SUN only when sun wrote DirectDiffuse/Spec
        if (!m_fullResDi)               diFlags |= (1u << 0);
        if (desc.enableParticleShadows) diFlags |= (1u << 1);
        if (desc.enableStainedGlass)    diFlags |= (1u << 2);
        if (desc.nrdOctNormalEncoding)  diFlags |= (1u << 3);
        if (desc.enableDiTemporal && m_hasHistory) diFlags |= (1u << 4);
        if (desc.enableDiSpatial)       diFlags |= (1u << 5);
        if (isOffline || (desc.pathTracedLamps && !desc.previewLamps)) diFlags |= (1u << 6);
        if (!isOffline && desc.previewLamps) diFlags |= (1u << 8);

        // Tiered interactive hero-light cap (#321 #1 / #337 #9):
        //   Perf = Top-1 + 1 RIS tail (max 2 rays/px)
        //   Balanced = Top-2 + 1 RIS tail (max 3 rays/px)
        //   High = Top-4 + 1 RIS tail (max 5 rays/px)
        uint32_t effInteractiveHeroes = desc.interactiveHeroLights;
        if (effInteractiveHeroes == 0u) {
            switch (desc.frame.modeAndFlags.x) {
                case RT_QUALITY_PERF:     effInteractiveHeroes = 1u; break;
                case RT_QUALITY_BALANCED: effInteractiveHeroes = 2u; break;
                case RT_QUALITY_HIGH:
                default:                  effInteractiveHeroes = 4u; break;
            }
        }
        effInteractiveHeroes = std::clamp(effInteractiveHeroes, 1u, 4u);

        RestirDiCbGpu diCb{};
        diCb.frame = desc.frame;
        diCb.frame.modeAndFlags.w = lightCount;
        diCb.frame.sceneCounts.x = effInstanceCount;
        diCb.frame.sceneCounts.y = effMaterialCount;
        diCb.gridDims = {m_diWidth, m_diHeight, m_screenTilesX, m_screenTilesY};
        diCb.worldGridOriginAndSize = m_lastWorldGridOriginAndSize;
        diCb.depthSliceParams = {zNear, zFar, logZScale, ClampFinite(desc.biasScale, 0.25f, 4.0f, 1.0f)};
        diCb.diConfig = {
            float(std::clamp(desc.diInitialCandidates, 1u, 16u)),
            float(std::clamp(desc.diSpatialNeighbors, 1u, 6u)),
            ClampFinite(desc.diSpatialRadiusPx, 2.0f, 48.0f, 16.0f),
            BitsToFloat(diFlags),
        };
        diCb.diQuality = {
            0.0f,
            ClampFinite(desc.backlitSssStrength, 0.0f, 4.0f, 1.0f),
            float(std::clamp(desc.diMaxTemporalM, 1u, 64u)),
            float(std::clamp(desc.offlineHeroLights, 1u, 15u)),
        };
        diCb.diTuning = {
            float(effInteractiveHeroes),
            ClampFinite(desc.lampSoftnessScale, 0.0f, 5.0f, 1.0f),
            1.0f,
            0.0f,
        };
        if (SUCCEEDED(slot.diCbUpload->Map(0, &empty, &p))) {
            std::memcpy(p, &diCb, sizeof(diCb));
            slot.diCbUpload->Unmap(0, nullptr);
        }
    }

    // 3. Populate per-slot descriptor tables (68 descriptors used <= kRtDirectDescPerSlot=72:
    //    [0..11]  Sun SRVs t1..t12
    //    [12..17] Sun Trace UAVs u0..u5 (u2 = sunVisRaw, u5 = sunUnshadowedHdr)
    //    [18..23] Sun Filter UAVs u0..u5 (u2 = sunVisOut; null UAVs on unused slots)
    //    [24..43] DI SRVs t1..t20 (t19 = prevReservoirs, t20 = reservoirTemp)
    //    [44..49] DI Grid UAVs u0..u5 (ClearLightGrids / BinLightsToGrids: u0..u2 grids, u3..u5 null)
    //    [50..55] DI Initial UAVs u0..u5 (RestirDiInitial: u3 = reservoirTemp, others null)
    //    [56..61] DI TemporalSpatial UAVs u0..u5 (RestirDiTemporalSpatial: u3 = reservoirs[currHist], others null)
    //    [62..67] DI FinalShade UAVs u0..u5 (RestirDiFinalShade: u4 = directDiffuse, u5 = directSpecular, others null)
    //    Zero simultaneous SRV/UAV state conflicts across all 7 compute dispatches!
    //    When caller supplies a unified shaderVisibleHeap + passDescCpuBase/GpuBase, write directly
    //    into that single heap so bindless tables 4..7 and pass tables 2..3 share one CBV_SRV_UAV heap.)
    ID3D12DescriptorHeap* activeHeap = m_localHeap.Get();
    D3D12_CPU_DESCRIPTOR_HANDLE baseCpu = m_localHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE baseGpu = m_localHeap->GetGPUDescriptorHandleForHeapStart();
    baseCpu.ptr += SIZE_T(slotIdx * kRtDirectDescPerSlot) * m_descSize;
    baseGpu.ptr += UINT64(slotIdx * kRtDirectDescPerSlot) * m_descSize;

    if (desc.shaderVisibleHeap && desc.passDescCpuBase.ptr && desc.passDescGpuBase.ptr) {
        activeHeap = desc.shaderVisibleHeap;
        baseCpu = desc.passDescCpuBase;
        baseGpu = desc.passDescGpuBase;
    }

    auto cpuAt = [&](uint32_t idx) -> D3D12_CPU_DESCRIPTOR_HANDLE {
        return {baseCpu.ptr + SIZE_T(idx) * m_descSize};
    };
    auto gpuAt = [&](uint32_t idx) -> D3D12_GPU_DESCRIPTOR_HANDLE {
        return {baseGpu.ptr + UINT64(idx) * m_descSize};
    };
    auto makeTexSrv = [&](ID3D12Resource* r, DXGI_FORMAT fallbackFmt, uint32_t idx) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        DXGI_FORMAT fmt = fallbackFmt;
        if (r) {
            const DXGI_FORMAT resFmt = r->GetDesc().Format;
            if (resFmt == DXGI_FORMAT_R32_TYPELESS || resFmt == DXGI_FORMAT_D32_FLOAT) {
                fmt = DXGI_FORMAT_R32_FLOAT;
            } else if (resFmt != DXGI_FORMAT_UNKNOWN) {
                fmt = resFmt;
            }
        }
        sd.Format = fmt;
        sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Texture2D.MipLevels = 1;
        m_device->CreateShaderResourceView(r, &sd, cpuAt(idx));
    };
    auto makeStructSrv = [&](ID3D12Resource* r, uint32_t numElems, uint32_t stride, uint32_t idx) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (r) {
            sd.Format = DXGI_FORMAT_UNKNOWN;
            sd.Buffer.NumElements = (std::max)(numElems, 1u);
            sd.Buffer.StructureByteStride = stride;
        } else {
            sd.Format = DXGI_FORMAT_R32_UINT;
            sd.Buffer.NumElements = 1u;
            sd.Buffer.StructureByteStride = 0u;
        }
        m_device->CreateShaderResourceView(r, &sd, cpuAt(idx));
    };
    auto makeTexUav = [&](ID3D12Resource* r, DXGI_FORMAT fmt, uint32_t idx) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = fmt;
        ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        m_device->CreateUnorderedAccessView(r, nullptr, &ud, cpuAt(idx));
    };
    auto makeStructUav = [&](ID3D12Resource* r, uint32_t numElems, uint32_t stride, uint32_t idx) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        if (r) {
            ud.Format = DXGI_FORMAT_UNKNOWN;
            ud.Buffer.NumElements = (std::max)(numElems, 1u);
            ud.Buffer.StructureByteStride = stride;
        } else {
            ud.Format = DXGI_FORMAT_R32_UINT;
            ud.Buffer.NumElements = 1u;
            ud.Buffer.StructureByteStride = 0u;
        }
        m_device->CreateUnorderedAccessView(r, nullptr, &ud, cpuAt(idx));
    };

    const uint32_t clusterWords = m_screenTilesX * m_screenTilesY * kRtScreenZSlices * kRtClusterStrideU32;
    const uint32_t worldWords   = kRtWorldGridX * kRtWorldGridY * kRtWorldGridZ * kRtWorldCellStrideU32;
    const uint32_t diCount      = m_diWidth * m_diHeight;
    const uint32_t prevHist     = m_reservoirHistory;
    const uint32_t currHist     = 1u - prevHist;

    // Sun SRVs [0..11] -> t1..t12
    makeTexSrv(desc.depthRes,            DXGI_FORMAT_R32_FLOAT,          0);
    makeTexSrv(desc.normalRoughnessRes,  DXGI_FORMAT_R16G16B16A16_FLOAT, 1);
    makeTexSrv(desc.matMetaNgRes,        DXGI_FORMAT_R32_UINT,           2);
    makeTexSrv(desc.diffuseAoRes,        DXGI_FORMAT_R16G16B16A16_FLOAT, 3);
    makeTexSrv(desc.specF0MetalRes,      DXGI_FORMAT_R16G16B16A16_FLOAT, 4);
    makeTexSrv(desc.coatNormalWeightRes, DXGI_FORMAT_R16G16B16A16_FLOAT, 5);
    makeTexSrv(desc.coatRoughF0AnisoRes, DXGI_FORMAT_R16G16B16A16_FLOAT, 6);
    makeTexSrv(desc.sssParamsRes,        DXGI_FORMAT_R16G16B16A16_FLOAT, 7);
    makeStructSrv(desc.instancesRes,     effInstanceCount, sizeof(RayInstanceInfo), 8);
    makeStructSrv(desc.materialsRes,     effMaterialCount, sizeof(RayMaterial), 9);
    makeTexSrv(m_inPenumbra.Get(),       DXGI_FORMAT_R16_FLOAT,         10);
    makeTexSrv(m_sunVisRaw.Get(),        DXGI_FORMAT_R16_FLOAT,         11);

    // Sun Trace UAVs [12..17] -> u0..u5 (u2 = sunVisRaw, u5 = sunUnshadowedHdr)
    makeTexUav(m_inPenumbra.Get(),       DXGI_FORMAT_R16_FLOAT,          12);
    makeTexUav(m_inTranslucency.Get(),   DXGI_FORMAT_R8G8B8A8_UNORM,     13);
    makeTexUav(m_sunVisRaw.Get(),        DXGI_FORMAT_R16_FLOAT,          14);
    makeTexUav(m_directDiffuse.Get(),    DXGI_FORMAT_R16G16B16A16_FLOAT, 15);
    makeTexUav(m_directSpecular.Get(),   DXGI_FORMAT_R16G16B16A16_FLOAT, 16);
    makeTexUav(m_sunUnshadowedHdr.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 17);

    // Sun Filter UAVs [18..23] -> u0..u5 (u2 = sunVisOut; unused slots bound as null Texture2D UAVs)
    makeTexUav(nullptr,                 DXGI_FORMAT_R16_FLOAT,          18);
    makeTexUav(nullptr,                 DXGI_FORMAT_R8G8B8A8_UNORM,     19);
    makeTexUav(m_sunVisOut.Get(),       DXGI_FORMAT_R16_FLOAT,          20);
    makeTexUav(nullptr,                 DXGI_FORMAT_R16G16B16A16_FLOAT, 21);
    makeTexUav(nullptr,                 DXGI_FORMAT_R16G16B16A16_FLOAT, 22);
    makeTexUav(nullptr,                 DXGI_FORMAT_R16G16B16A16_FLOAT, 23);

    // DI SRVs [24..43] -> t1..t20
    makeTexSrv(desc.depthRes,            DXGI_FORMAT_R32_FLOAT,          24);
    makeTexSrv(desc.normalRoughnessRes,  DXGI_FORMAT_R16G16B16A16_FLOAT, 25);
    makeTexSrv(desc.matMetaNgRes,        DXGI_FORMAT_R32_UINT,           26);
    makeTexSrv(desc.diffuseAoRes,        DXGI_FORMAT_R16G16B16A16_FLOAT, 27);
    makeTexSrv(desc.specF0MetalRes,      DXGI_FORMAT_R16G16B16A16_FLOAT, 28);
    makeTexSrv(desc.coatNormalWeightRes, DXGI_FORMAT_R16G16B16A16_FLOAT, 29);
    makeTexSrv(desc.coatRoughF0AnisoRes, DXGI_FORMAT_R16G16B16A16_FLOAT, 30);
    makeTexSrv(desc.sssParamsRes,        DXGI_FORMAT_R16G16B16A16_FLOAT, 31);
    makeTexSrv(desc.motionVectorsRes,    DXGI_FORMAT_R16G16B16A16_FLOAT, 32);
    makeTexSrv(desc.prevDepthRes ? desc.prevDepthRes : desc.depthRes, DXGI_FORMAT_R32_FLOAT, 33);
    makeTexSrv(desc.prevMatMetaNgRes ? desc.prevMatMetaNgRes : desc.matMetaNgRes, DXGI_FORMAT_R32_UINT, 34);
    makeStructSrv(desc.instancesRes,     effInstanceCount, sizeof(RayInstanceInfo), 35);
    makeStructSrv(desc.materialsRes,     effMaterialCount, sizeof(RayMaterial), 36);
    makeStructSrv(m_lightsGpu.Get(),     kRtMaxUnifiedLights, sizeof(UnifiedLight), 37);
    makeStructSrv(m_auxGpu.Get(),        kRtMaxUnifiedLights, sizeof(RtLightAuxData), 38);
    makeStructSrv(m_remapGpu.Get(),      kRtMaxUnifiedLights, sizeof(uint32_t), 39);
    makeStructSrv(m_screenClustersGpu.Get(), clusterWords, sizeof(uint32_t), 40);
    makeStructSrv(m_vmNearbyGpu.Get(),   kRtVmNearbyStrideU32, sizeof(uint32_t), 41);
    makeStructSrv(m_reservoirs[prevHist].Get(), diCount, sizeof(RtDiReservoirGpu), 42);
    makeStructSrv(m_reservoirTemp.Get(), diCount, sizeof(RtDiReservoirGpu), 43);

    // DI Grid UAVs [44..49] -> u0..u5 (ClearLightGrids / BinLightsToGrids)
    makeStructUav(m_screenClustersGpu.Get(), clusterWords, sizeof(uint32_t), 44);
    makeStructUav(m_worldGridGpu.Get(),      worldWords, sizeof(uint32_t), 45);
    makeStructUav(m_vmNearbyGpu.Get(),       kRtVmNearbyStrideU32, sizeof(uint32_t), 46);
    makeStructUav(nullptr, 1u, 0u, 47);
    makeTexUav(nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT, 48);
    makeTexUav(nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT, 49);

    // DI Initial UAVs [50..55] -> u0..u5 (RestirDiInitial: u3 = reservoirTemp)
    makeStructUav(nullptr, 1u, 0u, 50);
    makeStructUav(nullptr, 1u, 0u, 51);
    makeStructUav(nullptr, 1u, 0u, 52);
    makeStructUav(m_reservoirTemp.Get(), diCount, sizeof(RtDiReservoirGpu), 53);
    makeTexUav(nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT, 54);
    makeTexUav(nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT, 55);

    // DI TemporalSpatial UAVs [56..61] -> u0..u5 (RestirDiTemporalSpatial: u3 = reservoirs[currHist])
    makeStructUav(nullptr, 1u, 0u, 56);
    makeStructUav(nullptr, 1u, 0u, 57);
    makeStructUav(nullptr, 1u, 0u, 58);
    makeStructUav(m_reservoirs[currHist].Get(), diCount, sizeof(RtDiReservoirGpu), 59);
    makeTexUav(nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT, 60);
    makeTexUav(nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT, 61);

    // DI FinalShade UAVs [62..67] -> u0..u5 (RestirDiFinalShade: u4 = directDiffuse, u5 = directSpecular)
    makeStructUav(nullptr, 1u, 0u, 62);
    makeStructUav(nullptr, 1u, 0u, 63);
    makeStructUav(nullptr, 1u, 0u, 64);
    makeStructUav(nullptr, 1u, 0u, 65);
    makeTexUav(m_directDiffuse.Get(),  DXGI_FORMAT_R16G16B16A16_FLOAT, 66);
    makeTexUav(m_directSpecular.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 67);

    const D3D12_GPU_DESCRIPTOR_HANDLE sunSrvGpu       = gpuAt(0);
    const D3D12_GPU_DESCRIPTOR_HANDLE sunTraceUavGpu  = gpuAt(12);
    const D3D12_GPU_DESCRIPTOR_HANDLE sunFilterUavGpu = gpuAt(18);
    const D3D12_GPU_DESCRIPTOR_HANDLE diSrvGpu        = gpuAt(24);
    const D3D12_GPU_DESCRIPTOR_HANDLE diGridUavGpu    = gpuAt(44);
    const D3D12_GPU_DESCRIPTOR_HANDLE diInitUavGpu    = gpuAt(50);
    const D3D12_GPU_DESCRIPTOR_HANDLE diTsUavGpu      = gpuAt(56);
    const D3D12_GPU_DESCRIPTOR_HANDLE diShadeUavGpu   = gpuAt(62);

    ID3D12DescriptorHeap* heaps[] = {activeHeap};
    cmd->SetDescriptorHeaps(1, heaps);

    // 4. Direct Sun Trace Pass (0.00 ms when enableSunTrace == false)
    if (runSunTrace) {
        cmd->SetComputeRootSignature(m_sunRootSig.Get());
        cmd->SetComputeRootConstantBufferView(0, slot.sunCbUpload->GetGPUVirtualAddress());
        cmd->SetComputeRootShaderResourceView(1, desc.tlasGpuVa);
        cmd->SetComputeRootDescriptorTable(2, sunSrvGpu);
        cmd->SetComputeRootDescriptorTable(3, sunTraceUavGpu);
        if (desc.bindlessTexTable.ptr)    cmd->SetComputeRootDescriptorTable(4, desc.bindlessTexTable);
        if (desc.bindlessVbTable.ptr)     cmd->SetComputeRootDescriptorTable(5, desc.bindlessVbTable);
        if (desc.bindlessIbTable.ptr)     cmd->SetComputeRootDescriptorTable(6, desc.bindlessIbTable);
        if (desc.bindlessTriMatTable.ptr) cmd->SetComputeRootDescriptorTable(7, desc.bindlessTriMatTable);

        cmd->SetPipelineState(m_sunTracePso.Get());
        cmd->Dispatch((m_width + 7u) / 8u, (m_height + 7u) / 8u, 1u);

        D3D12_RESOURCE_BARRIER sunDone[6] = {
            UavBarrier(m_inPenumbra.Get()),
            UavBarrier(m_inTranslucency.Get()),
            UavBarrier(m_sunVisRaw.Get()),
            UavBarrier(m_directDiffuse.Get()),
            UavBarrier(m_directSpecular.Get()),
            UavBarrier(m_sunUnshadowedHdr.Get()),
        };
        cmd->ResourceBarrier(6, sunDone);

        // Copy or fallback-filter sunVisRaw -> sunVisOut for Sync A forward smoke/particles
        if (desc.useExternalSigmaDenoiser || !m_sunFilterPso) {
            D3D12_RESOURCE_BARRIER preCopy[2] = {
                Transition(m_sunVisRaw.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE),
                Transition(m_sunVisOut.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST),
            };
            cmd->ResourceBarrier(2, preCopy);
            cmd->CopyResource(m_sunVisOut.Get(), m_sunVisRaw.Get());
            D3D12_RESOURCE_BARRIER postCopy[2] = {
                Transition(m_sunVisRaw.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                Transition(m_sunVisOut.Get(), D3D12_RESOURCE_STATE_COPY_DEST,   D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            };
            cmd->ResourceBarrier(2, postCopy);
        } else {
            D3D12_RESOURCE_BARRIER toFilterSrv[2] = {
                Transition(m_inPenumbra.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                Transition(m_sunVisRaw.Get(),  D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            };
            cmd->ResourceBarrier(2, toFilterSrv);
            cmd->SetComputeRootDescriptorTable(3, sunFilterUavGpu); // u2 = m_sunVisOut!
            cmd->SetPipelineState(m_sunFilterPso.Get());
            cmd->Dispatch((m_width + 7u) / 8u, (m_height + 7u) / 8u, 1u);
            D3D12_RESOURCE_BARRIER restoreSun[3] = {
                UavBarrier(m_sunVisOut.Get()),
                Transition(m_inPenumbra.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                Transition(m_sunVisRaw.Get(),  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            };
            cmd->ResourceBarrier(3, restoreSun);
        }
    }

    // 5. Light Cluster Grids + Local DI Shading (or Offline Stratified MIS)
    // Always clear/bin shared grids so downstream RTGI/Reflections/Volumetrics read current WorldLightGrid.
    if (m_clearGridsPso) {
        cmd->SetComputeRootSignature(m_diRootSig.Get());
        cmd->SetComputeRootConstantBufferView(0, slot.diCbUpload->GetGPUVirtualAddress());
        cmd->SetComputeRootShaderResourceView(1, desc.tlasGpuVa);
        cmd->SetComputeRootDescriptorTable(2, diSrvGpu);
        cmd->SetComputeRootDescriptorTable(3, diGridUavGpu);
        if (desc.bindlessTexTable.ptr)    cmd->SetComputeRootDescriptorTable(4, desc.bindlessTexTable);
        if (desc.bindlessVbTable.ptr)     cmd->SetComputeRootDescriptorTable(5, desc.bindlessVbTable);
        if (desc.bindlessIbTable.ptr)     cmd->SetComputeRootDescriptorTable(6, desc.bindlessIbTable);
        if (desc.bindlessTriMatTable.ptr) cmd->SetComputeRootDescriptorTable(7, desc.bindlessTriMatTable);

        D3D12_RESOURCE_BARRIER gridToUav[3] = {
            Transition(m_screenClustersGpu.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            Transition(m_worldGridGpu.Get(),      D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            Transition(m_vmNearbyGpu.Get(),       D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        };
        cmd->ResourceBarrier(3, gridToUav);

        const uint32_t maxCells = (std::max)(
            m_screenTilesX * m_screenTilesY * kRtScreenZSlices,
            kRtWorldGridX * kRtWorldGridY * kRtWorldGridZ);
        cmd->SetPipelineState(m_clearGridsPso.Get());
        cmd->Dispatch((maxCells + 63u) / 64u, 1u, 1u);

        if (lightCount > 0u && m_binLightsPso) {
            D3D12_RESOURCE_BARRIER cleared[3] = {
                UavBarrier(m_screenClustersGpu.Get()),
                UavBarrier(m_worldGridGpu.Get()),
                UavBarrier(m_vmNearbyGpu.Get()),
            };
            cmd->ResourceBarrier(3, cleared);

            cmd->SetPipelineState(m_binLightsPso.Get());
            const uint32_t totalScreenClusters = m_screenTilesX * m_screenTilesY * kRtScreenZSlices;
            const uint32_t totalWorldCells = kRtWorldGridX * kRtWorldGridY * kRtWorldGridZ;
            const uint32_t binThreads = (std::max)(lightCount, (std::max)(totalScreenClusters, totalWorldCells));
            cmd->Dispatch((binThreads + 63u) / 64u, 1u, 1u);
        }

        const bool needClearZeroShade = (!runSunTrace && runLocalShade && lightCount == 0u);
        if (runLocalShade && (lightCount > 0u || needClearZeroShade)) {
            D3D12_RESOURCE_BARRIER gridsReady[3] = {
                Transition(m_screenClustersGpu.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                Transition(m_worldGridGpu.Get(),      D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                Transition(m_vmNearbyGpu.Get(),       D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            };
            cmd->ResourceBarrier(3, gridsReady);

            // Interactive RestirDiFinalShade evaluates Tiered Deterministic Hero Lights (Perf=1,
            // Balanced=2, High=4) + exact pHat-weighted RIS Tail directly at full resolution.
            constexpr bool kRunHalfResRestir = false;
            const bool ranRestir = kRunHalfResRestir && (lightCount > 0u);
            if constexpr (kRunHalfResRestir) {
                if (ranRestir) {
                    D3D12_RESOURCE_BARRIER resInitPrep[3] = {
                        Transition(m_reservoirTemp.Get(),        D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                        Transition(m_reservoirs[prevHist].Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                        Transition(m_reservoirs[currHist].Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                    };
                    cmd->ResourceBarrier(3, resInitPrep);

                    cmd->SetComputeRootDescriptorTable(3, diInitUavGpu);
                    cmd->SetPipelineState(m_diInitialPso.Get());
                    cmd->Dispatch((m_diWidth + 7u) / 8u, (m_diHeight + 7u) / 8u, 1u);

                    D3D12_RESOURCE_BARRIER initToTs = Transition(m_reservoirTemp.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    cmd->ResourceBarrier(1, &initToTs);

                    // Switch table 3 -> diTsUavGpu so u3 writes m_reservoirs[currHist] while t19 reads m_reservoirTemp
                    cmd->SetComputeRootDescriptorTable(3, diTsUavGpu);
                    cmd->SetPipelineState(m_diTempSpatialPso.Get());
                    cmd->Dispatch((m_diWidth + 7u) / 8u, (m_diHeight + 7u) / 8u, 1u);

                    D3D12_RESOURCE_BARRIER tsDone[2] = {
                        Transition(m_reservoirs[currHist].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE),
                        Transition(m_reservoirTemp.Get(),        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
                    };
                    cmd->ResourceBarrier(2, tsDone);
                    cmd->CopyResource(m_reservoirTemp.Get(), m_reservoirs[currHist].Get());
                    D3D12_RESOURCE_BARRIER readyForShade[3] = {
                        Transition(m_reservoirTemp.Get(),        D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                        Transition(m_reservoirs[currHist].Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON),
                        Transition(m_reservoirs[prevHist].Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
                    };
                    cmd->ResourceBarrier(3, readyForShade);

                    m_reservoirHistory = currHist;
                    m_hasHistory = true;
                } else {
                    m_hasHistory = false;
                }
            } else {
                m_hasHistory = false;
            }

            // Full-res final shade (additive onto DirectDiffuse & DirectSpecular when sun ran; u0..u3 null!)
            cmd->SetComputeRootDescriptorTable(3, diShadeUavGpu);
            cmd->SetPipelineState(m_diFinalShadePso.Get());
            cmd->Dispatch((m_width + 7u) / 8u, (m_height + 7u) / 8u, 1u);

            D3D12_RESOURCE_BARRIER diDone[6] = {
                UavBarrier(m_directDiffuse.Get()),
                UavBarrier(m_directSpecular.Get()),
                Transition(m_screenClustersGpu.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
                Transition(m_worldGridGpu.Get(),      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
                Transition(m_vmNearbyGpu.Get(),       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
                Transition(m_reservoirTemp.Get(),     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
            };
            cmd->ResourceBarrier(ranRestir ? 6 : 5, diDone);
        } else {
            // Local DI disabled or 0 lights (with sun active): return grids straight to COMMON
            D3D12_RESOURCE_BARRIER gridsCommon[3] = {
                Transition(m_screenClustersGpu.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON),
                Transition(m_worldGridGpu.Get(),      D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON),
                Transition(m_vmNearbyGpu.Get(),       D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON),
            };
            cmd->ResourceBarrier(3, gridsCommon);
            m_hasHistory = false;
        }
    }

    // Return light buffers to COMMON for next frame's copy
    D3D12_RESOURCE_BARRIER lightsCommon[3] = {
        Transition(m_lightsGpu.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
        Transition(m_auxGpu.Get(),    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
        Transition(m_remapGpu.Get(),  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
    };
    cmd->ResourceBarrier(3, lightsCommon);
    return true;
}

} // namespace Filmmaker::RtLighting
