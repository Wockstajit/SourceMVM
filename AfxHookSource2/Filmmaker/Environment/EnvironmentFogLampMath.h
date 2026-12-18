#pragma once
#include "../Relight/RelightLiteGridMath.h"
#include <limits>

namespace Filmmaker::Environment {
using FogLampRow = std::array<float, 4>;
inline constexpr size_t kFogLampRows = 8;
// Half of the widest height-fog step (24000-unit sky ray with 32 live steps).
// The grid indexes the middle of a step, so it must also find lights along that step.
inline constexpr float kFogLampStepPadding = 384.f;
struct FogLampGrid {
    std::vector<FogLampRow> rows;
    std::vector<uint32_t> cells;
};

inline void AppendFogLamp(std::vector<FogLampRow>& rows, const Relight::LiteLamp& l) {
    rows.push_back({l.position.x, l.position.y, l.position.z, l.soft});
    rows.push_back({l.radiance.x, l.radiance.y, l.radiance.z, l.fixture ? 1.f : 0.f});
    if (l.fixture) {
        rows.push_back({l.origin.x, l.origin.y, l.origin.z, l.nearFade});
        rows.push_back({l.farFade, l.edgeX, l.edgeY, l.reach});
    } else {
        rows.push_back({l.forward.x, l.forward.y, l.forward.z, l.windowScale});
        rows.push_back({l.windowBias, l.coneBias, l.coneScale, l.reach});
    }
    for (size_t row = 0; row < l.projection.size(); row += 4) {
        rows.push_back({l.projection[row], l.projection[row+1], l.projection[row+2], l.projection[row+3]});
    }
}

inline std::vector<FogLampRow> FogEffectLampRows(const Relight::Scene& scene) {
    std::vector<FogLampRow> rows;
    for (const auto& light : scene.lights) {
        if (!light.transient) continue;
        Relight::LiteLamp lamp;
        if (Relight::ReadLiteLamp(light, Relight::ToRecord(light, scene.enabled ? scene.intensity : 1.f), lamp))
            AppendFogLamp(rows, lamp);
    }
    return rows;
}

// Fog samples the lamps that reach its world-space cell. The wet-ground lamp list is
// camera-relative and leaves out distant fixtures and broad emitters by design.
inline FogLampGrid BuildFogLampGrid(const Relight::Scene& scene) {
    if (scene.enabled && !scene.localLights) return {};
    const float inf = std::numeric_limits<float>::infinity();
    Vec3 low{inf, inf, inf}, high{-inf, -inf, -inf};
    std::vector<Relight::LiteLamp> lamps;
    for (auto light : scene.lights) {
        if (light.sceneObject || light.viewmodelEmitter || light.bounceOnly || light.transient) continue;
        if (!scene.enabled) light.enabled = true;
        Relight::LiteLamp lamp;
        if (!Relight::ReadLiteLamp(light, Relight::ToRecord(light, scene.enabled ? scene.intensity : 1.f), lamp)) continue;
        const auto p = lamp.position;
        const float r = lamp.reach+kFogLampStepPadding;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
        low = {(std::min)(low.x, p.x-r), (std::min)(low.y, p.y-r), (std::min)(low.z, p.z-r)};
        high = {(std::max)(high.x, p.x+r), (std::max)(high.y, p.y+r), (std::max)(high.z, p.z+r)};
        lamps.push_back(lamp);
    }
    if (lamps.empty()) return {};

    // Bound the largest axis to 24 cells, including on maps with long-range fill lights.
    const auto extent = high - low;
    const float cell = (std::max)(256.f, (std::max)({extent.x, extent.y, extent.z}) / 24.f);
    auto bins = Relight::BinLiteLamps(lamps, low, high, cell, kFogLampStepPadding);
    FogLampGrid grid;
    grid.rows.reserve(2 + lamps.size() * kFogLampRows);
    grid.rows.push_back({low.x, low.y, low.z, 1.f / cell});
    grid.rows.push_back({float(bins.nx), float(bins.ny), float(bins.nz), float(bins.start.size())});
    for (const auto& lamp : lamps) AppendFogLamp(grid.rows, lamp);
    grid.cells = std::move(bins.start);
    grid.cells.insert(grid.cells.end(), bins.items.begin(), bins.items.end());
    return grid;
}
} // namespace Filmmaker::Environment
