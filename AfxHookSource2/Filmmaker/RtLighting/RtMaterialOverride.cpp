#include "RtMaterialOverride.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace Filmmaker::RtLighting {

namespace {

inline bool FloatDiffers(float a, float b) {
    return std::fabs(a - b) > 1e-6f;
}

inline float SanitizeFinite(float v, float fallback) {
    return std::isfinite(v) ? v : fallback;
}

inline MaterialOverrideEntry SanitizeEntry(const MaterialOverrideEntry &in) {
    MaterialOverrideEntry e = in;
    e.albedoTintGain.x = std::clamp(SanitizeFinite(e.albedoTintGain.x, 1.0f), 0.0f, 4.0f);
    e.albedoTintGain.y = std::clamp(SanitizeFinite(e.albedoTintGain.y, 1.0f), 0.0f, 4.0f);
    e.albedoTintGain.z = std::clamp(SanitizeFinite(e.albedoTintGain.z, 1.0f), 0.0f, 4.0f);
    e.albedoTintGain.w = std::clamp(SanitizeFinite(e.albedoTintGain.w, 1.0f), 0.0f, 4.0f);

    e.roughMetalPorosity.x = std::clamp(SanitizeFinite(e.roughMetalPorosity.x, 1.0f), 0.0f, 4.0f);
    e.roughMetalPorosity.y = std::clamp(SanitizeFinite(e.roughMetalPorosity.y, 0.0f), -1.0f, 1.0f);
    e.roughMetalPorosity.z = std::clamp(SanitizeFinite(e.roughMetalPorosity.z, 0.0f), -1.0f, 1.0f);
    const float rawPoro = SanitizeFinite(e.roughMetalPorosity.w, -1.0f);
    e.roughMetalPorosity.w = rawPoro < 0.0f ? -1.0f : std::clamp(rawPoro, 0.0f, 1.0f);

    e.coatAnisoWet.x = std::clamp(SanitizeFinite(e.coatAnisoWet.x, 0.0f), -0.9f, 0.9f);
    e.coatAnisoWet.y = std::clamp(SanitizeFinite(e.coatAnisoWet.y, 0.0f), 0.0f, 1.0f);
    e.coatAnisoWet.z = std::clamp(SanitizeFinite(e.coatAnisoWet.z, 1.0f), 0.0f, 4.0f);
    e.coatAnisoWet.w = std::clamp(SanitizeFinite(e.coatAnisoWet.w, 1.0f), 0.0f, 4.0f);

    e.glassFoliage.x = std::clamp(SanitizeFinite(e.glassFoliage.x, 0.28f), 0.02f, 0.98f);
    e.glassFoliage.y = std::clamp(SanitizeFinite(e.glassFoliage.y, 0.025f), 0.01f, 0.25f);
    e.glassFoliage.z = std::clamp(SanitizeFinite(e.glassFoliage.z, 0.55f), 0.0f, 1.0f);
    return e;
}

#ifdef _WIN32

// Two independent 24-descriptor scratch blocks per frame slot: block 0 for MaterialOverrideCS,
// block 1 for VmExposureProbeCS so both can execute in the same command list without overwriting descriptors.
constexpr uint32_t kDescriptorsPerFrameSlot = RtMaterialOverridePass::kExternalScratchDescriptors; // 48
constexpr uint32_t kFallbackBindlessTexSlot = RT_FRAME_RING_SLOTS * kDescriptorsPerFrameSlot;
constexpr uint32_t kFallbackBindlessVbSlot = kFallbackBindlessTexSlot + 1u;
constexpr uint32_t kFallbackBindlessIbSlot = kFallbackBindlessTexSlot + 2u;
constexpr uint32_t kFallbackBindlessTriMatSlot = kFallbackBindlessTexSlot + 3u;
constexpr uint32_t kInternalHeapTotalDescriptors = kFallbackBindlessTriMatSlot + 1u;

inline size_t Align256(size_t bytes) {
    return (bytes + 255u) & ~size_t(255u);
}

inline D3D12_HEAP_PROPERTIES MakeHeapProps(D3D12_HEAP_TYPE type) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = type;
    hp.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    hp.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    hp.CreationNodeMask = 1;
    hp.VisibleNodeMask = 1;
    return hp;
}

inline D3D12_RESOURCE_DESC MakeBufferDesc(uint64_t bytes, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Alignment = 0;
    d.Width = bytes;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.SampleDesc.Count = 1;
    d.SampleDesc.Quality = 0;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = flags;
    return d;
}

inline D3D12_RESOURCE_DESC MakeTex2DDesc(uint32_t w, uint32_t h, DXGI_FORMAT fmt,
                                         D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Alignment = 0;
    d.Width = w;
    d.Height = h;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    d.SampleDesc.Quality = 0;
    d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    d.Flags = flags;
    return d;
}

inline D3D12_CPU_DESCRIPTOR_HANDLE OffsetCpu(D3D12_CPU_DESCRIPTOR_HANDLE base, uint32_t idx, uint32_t stride) {
    base.ptr += SIZE_T(idx) * SIZE_T(stride);
    return base;
}

inline D3D12_GPU_DESCRIPTOR_HANDLE OffsetGpu(D3D12_GPU_DESCRIPTOR_HANDLE base, uint32_t idx, uint32_t stride) {
    base.ptr += UINT64(idx) * UINT64(stride);
    return base;
}

std::string FormatHr(const char *what, HRESULT hr) {
    char buf[160]{};
    std::snprintf(buf, sizeof(buf), "%s failed (HRESULT 0x%08X)", what, static_cast<unsigned>(hr));
    return std::string(buf);
}

#endif // _WIN32

} // namespace

// ============================================================================
// RtMaterialOverrideState
// ============================================================================

RtMaterialOverrideState::RtMaterialOverrideState() {
    ResetAll();
}

void RtMaterialOverrideState::ResetAll() {
    m_weather = DefaultMaterialWeatherParams();
    for (uint32_t c = 0; c < RT_CLASS_OVERRIDE_SLOTS; ++c) {
        m_classOverrides[c] = NeutralMaterialOverrideEntry(c);
    }
    for (auto &slot : m_pickSlots) {
        slot.triMaterialId = RT_INVALID_INDEX;
        slot.lastTouched = 0;
        slot.entry = NeutralMaterialOverrideEntry();
    }
    m_matIdToPickIdx.clear();
    m_lruClock = 1;
    m_dirtyFlags = RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET | RT_DIRTY_GI_ALBEDO;
    ++m_generation;
    ++m_tableGeneration;
}

void RtMaterialOverrideState::MarkDirty(uint32_t bits, bool tableChanged) {
    if (bits == 0u && !tableChanged) return;
    m_dirtyFlags |= bits | RT_DIRTY_MAT_OVERRIDE;
    ++m_generation;
    if (tableChanged) {
        ++m_tableGeneration;
    }
}

uint32_t RtMaterialOverrideState::DiffEntryDirtyFlags(const MaterialOverrideEntry &a, const MaterialOverrideEntry &b) {
    const bool albedoChanged = FloatDiffers(a.albedoTintGain.x, b.albedoTintGain.x) ||
                               FloatDiffers(a.albedoTintGain.y, b.albedoTintGain.y) ||
                               FloatDiffers(a.albedoTintGain.z, b.albedoTintGain.z) ||
                               FloatDiffers(a.albedoTintGain.w, b.albedoTintGain.w);
    const bool roughChanged = FloatDiffers(a.roughMetalPorosity.x, b.roughMetalPorosity.x) ||
                              FloatDiffers(a.roughMetalPorosity.y, b.roughMetalPorosity.y);
    const bool metalChanged = FloatDiffers(a.roughMetalPorosity.z, b.roughMetalPorosity.z);
    const bool poroChanged = FloatDiffers(a.roughMetalPorosity.w, b.roughMetalPorosity.w);
    const bool coatWetChanged = FloatDiffers(a.coatAnisoWet.x, b.coatAnisoWet.x) ||
                                FloatDiffers(a.coatAnisoWet.y, b.coatAnisoWet.y) ||
                                FloatDiffers(a.coatAnisoWet.z, b.coatAnisoWet.z) ||
                                FloatDiffers(a.coatAnisoWet.w, b.coatAnisoWet.w);
    const bool glassChanged = FloatDiffers(a.glassFoliage.x, b.glassFoliage.x) ||
                              FloatDiffers(a.glassFoliage.y, b.glassFoliage.y);
    const bool foliageChanged = FloatDiffers(a.glassFoliage.z, b.glassFoliage.z);
    const bool flagsChanged = RtFloatToBits(a.glassFoliage.w) != RtFloatToBits(b.glassFoliage.w);

    if (!albedoChanged && !roughChanged && !metalChanged && !poroChanged &&
        !coatWetChanged && !glassChanged && !foliageChanged && !flagsChanged) {
        return 0u;
    }

    uint32_t bits = RT_DIRTY_MAT_OVERRIDE;
    if (albedoChanged || metalChanged || poroChanged || foliageChanged || flagsChanged ||
        FloatDiffers(a.coatAnisoWet.z, b.coatAnisoWet.z) || FloatDiffers(a.coatAnisoWet.w, b.coatAnisoWet.w)) {
        bits |= RT_DIRTY_GI_ALBEDO;
    }
    if (roughChanged || metalChanged || coatWetChanged || glassChanged || flagsChanged) {
        bits |= RT_DIRTY_REFLECTION_RESET;
    }
    return bits;
}

void RtMaterialOverrideState::SetWetness(float wetness) {
    const float v = RtClamp01(wetness);
    if (!FloatDiffers(m_weather.wetnessPuddle.x, v)) return;
    m_weather.wetnessPuddle.x = v;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET | RT_DIRTY_GI_ALBEDO, false);
}

void RtMaterialOverrideState::SetPuddleCoverage(float coverage) {
    const float v = RtClamp01(coverage);
    if (!FloatDiffers(m_weather.wetnessPuddle.y, v)) return;
    m_weather.wetnessPuddle.y = v;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET | RT_DIRTY_GI_ALBEDO, false);
}

void RtMaterialOverrideState::SetPuddleScale(float scale) {
    const float v = std::clamp(SanitizeFinite(scale, 0.02f), 0.002f, 0.25f);
    if (!FloatDiffers(m_weather.wetnessPuddle.z, v)) return;
    m_weather.wetnessPuddle.z = v;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET, false);
}

void RtMaterialOverrideState::SetPuddleCavityBias(float bias) {
    const float v = RtClamp01(bias);
    if (!FloatDiffers(m_weather.wetnessPuddle.w, v)) return;
    m_weather.wetnessPuddle.w = v;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET, false);
}

void RtMaterialOverrideState::SetPorosityStrength(float strength) {
    const float v = std::clamp(SanitizeFinite(strength, 1.0f), 0.0f, 2.0f);
    if (!FloatDiffers(m_weather.porosityRain.x, v)) return;
    m_weather.porosityRain.x = v;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_GI_ALBEDO, false);
}

void RtMaterialOverrideState::SetWetRoughnessFloor(float roughnessFloor) {
    const float v = std::clamp(SanitizeFinite(roughnessFloor, 0.03f), 0.015f, 0.12f);
    if (!FloatDiffers(m_weather.porosityRain.y, v)) return;
    m_weather.porosityRain.y = v;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET, false);
}

void RtMaterialOverrideState::SetRainRippleStrength(float strength) {
    const float v = std::clamp(SanitizeFinite(strength, 0.45f), 0.0f, 2.0f);
    if (!FloatDiffers(m_weather.porosityRain.z, v)) return;
    m_weather.porosityRain.z = v;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET, false);
}

void RtMaterialOverrideState::SetWallStreakStrength(float strength) {
    const float v = std::clamp(SanitizeFinite(strength, 0.65f), 0.0f, 2.0f);
    if (!FloatDiffers(m_weather.porosityRain.w, v)) return;
    m_weather.porosityRain.w = v;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET | RT_DIRTY_GI_ALBEDO, false);
}

void RtMaterialOverrideState::SetUnderRoofDryness(float dryness) {
    const float v = RtClamp01(dryness);
    if (!FloatDiffers(m_weather.shelterFoliage.x, v)) return;
    m_weather.shelterFoliage.x = v;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET | RT_DIRTY_GI_ALBEDO, false);
}

void RtMaterialOverrideState::SetWindSlantWetness(float slant) {
    const float v = RtClamp01(slant);
    if (!FloatDiffers(m_weather.shelterFoliage.y, v)) return;
    m_weather.shelterFoliage.y = v;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET, false);
}

void RtMaterialOverrideState::SetWindDirection(float x, float y, float z) {
    float wx = SanitizeFinite(x, 1.0f);
    float wy = SanitizeFinite(y, 0.0f);
    float wz = SanitizeFinite(z, 0.0f);
    const float len = std::sqrt(wx * wx + wy * wy + wz * wz);
    if (len < 1e-6f) {
        wx = 1.0f; wy = 0.0f; wz = 0.0f;
    } else {
        wx /= len; wy /= len; wz /= len;
    }
    if (!FloatDiffers(m_weather.windAndDirty.x, wx) &&
        !FloatDiffers(m_weather.windAndDirty.y, wy) &&
        !FloatDiffers(m_weather.windAndDirty.z, wz)) {
        return;
    }
    m_weather.windAndDirty.x = wx;
    m_weather.windAndDirty.y = wy;
    m_weather.windAndDirty.z = wz;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE, false);
}

void RtMaterialOverrideState::SetGroundCover(float r, float g, float b, float amount) {
    const RtFloat4 next{RtClamp01(r), RtClamp01(g), RtClamp01(b), RtClamp01(amount)};
    RtFloat4 &now = m_weather.groundCover;
    const float change = (std::max)({std::fabs(next.x - now.x), std::fabs(next.y - now.y),
                                     std::fabs(next.z - now.z), std::fabs(next.w - now.w)});
    if (change <= 0.0f) return;
    now = next;
    // Snow that builds up slowly must not throw the light history away every frame; the cache follows it.
    MarkDirty(change > 0.1f ? RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET | RT_DIRTY_GI_ALBEDO : RT_DIRTY_MAT_OVERRIDE,
              false);
}

void RtMaterialOverrideState::SetFoliageParams(float warmth, float scatterPower) {
    const float w = RtClamp01(warmth);
    const float p = std::clamp(SanitizeFinite(scatterPower, 5.0f), 1.0f, 16.0f);
    if (!FloatDiffers(m_weather.shelterFoliage.z, w) && !FloatDiffers(m_weather.shelterFoliage.w, p)) return;
    m_weather.shelterFoliage.z = w;
    m_weather.shelterFoliage.w = p;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_GI_ALBEDO, false);
}

void RtMaterialOverrideState::SetGlassParams(float f0, float wave, float rainDrops) {
    const float f = std::clamp(SanitizeFinite(f0, RT_DEFAULT_GLASS_F0), 0.02f, 0.18f);
    const float w = RtClamp01(wave);
    const float r = RtClamp01(rainDrops);
    if (!FloatDiffers(m_weather.glassViewmodel.x, f) &&
        !FloatDiffers(m_weather.glassViewmodel.y, w) &&
        !FloatDiffers(m_weather.glassViewmodel.z, r)) {
        return;
    }
    m_weather.glassViewmodel.x = f;
    m_weather.glassViewmodel.y = w;
    m_weather.glassViewmodel.z = r;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET, false);
}

void RtMaterialOverrideState::SetVmRainExposureFallback(float exposure) {
    const float v = RtClamp01(exposure);
    if (!FloatDiffers(m_weather.glassViewmodel.w, v)) return;
    m_weather.glassViewmodel.w = v;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE, false);
}

void RtMaterialOverrideState::SetClassOverride(uint32_t matClass, const MaterialOverrideEntry &entry) {
    const uint32_t idx = matClass & 0x0Fu;
    const MaterialOverrideEntry clean = SanitizeEntry(entry);
    const uint32_t diff = DiffEntryDirtyFlags(m_classOverrides[idx], clean);
    if (diff == 0u) return;
    m_classOverrides[idx] = clean;
    MarkDirty(diff, true);
}

void RtMaterialOverrideState::ResetClassOverride(uint32_t matClass) {
    SetClassOverride(matClass, NeutralMaterialOverrideEntry(matClass));
}

const MaterialOverrideEntry &RtMaterialOverrideState::GetClassOverride(uint32_t matClass) const {
    return m_classOverrides[matClass & 0x0Fu];
}

uint32_t RtMaterialOverrideState::SetMaterialPickOverride(uint32_t triMaterialId, const MaterialOverrideEntry &entry) {
    if (triMaterialId == RT_INVALID_INDEX) {
        return RT_INVALID_INDEX;
    }
    MaterialOverrideEntry clean = SanitizeEntry(entry);
    const uint32_t flags = RtFloatToBits(clean.glassFoliage.w) | RT_MAT_OVR_FLAG_ACTIVE;
    clean.glassFoliage.w = RtBitsToFloat(flags);

    auto it = m_matIdToPickIdx.find(triMaterialId);
    if (it != m_matIdToPickIdx.end()) {
        PickSlot &slot = m_pickSlots[it->second];
        slot.lastTouched = ++m_lruClock;
        const uint32_t diff = DiffEntryDirtyFlags(slot.entry, clean);
        if (diff != 0u) {
            slot.entry = clean;
            MarkDirty(diff, true);
        }
        return RT_PICK_OVERRIDE_FIRST_SLOT + it->second;
    }

    // Find an unused pick slot or evict least-recently-used slot.
    uint32_t targetIdx = 0u;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0u; i < RT_PICK_OVERRIDE_MAX_SLOTS; ++i) {
        if (m_pickSlots[i].triMaterialId == RT_INVALID_INDEX) {
            targetIdx = i;
            oldest = 0u;
            break;
        }
        if (m_pickSlots[i].lastTouched < oldest) {
            oldest = m_pickSlots[i].lastTouched;
            targetIdx = i;
        }
    }

    if (m_pickSlots[targetIdx].triMaterialId != RT_INVALID_INDEX) {
        m_matIdToPickIdx.erase(m_pickSlots[targetIdx].triMaterialId);
    }

    m_pickSlots[targetIdx].triMaterialId = triMaterialId;
    m_pickSlots[targetIdx].lastTouched = ++m_lruClock;
    m_pickSlots[targetIdx].entry = clean;
    m_matIdToPickIdx[triMaterialId] = targetIdx;
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET | RT_DIRTY_GI_ALBEDO, true);
    return RT_PICK_OVERRIDE_FIRST_SLOT + targetIdx;
}

bool RtMaterialOverrideState::ClearMaterialPickOverride(uint32_t triMaterialId) {
    auto it = m_matIdToPickIdx.find(triMaterialId);
    if (it == m_matIdToPickIdx.end()) return false;
    PickSlot &slot = m_pickSlots[it->second];
    slot.triMaterialId = RT_INVALID_INDEX;
    slot.lastTouched = 0;
    slot.entry = NeutralMaterialOverrideEntry();
    m_matIdToPickIdx.erase(it);
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET | RT_DIRTY_GI_ALBEDO, true);
    return true;
}

void RtMaterialOverrideState::ClearAllMaterialPickOverrides() {
    if (m_matIdToPickIdx.empty()) return;
    for (auto &slot : m_pickSlots) {
        slot.triMaterialId = RT_INVALID_INDEX;
        slot.lastTouched = 0;
        slot.entry = NeutralMaterialOverrideEntry();
    }
    m_matIdToPickIdx.clear();
    MarkDirty(RT_DIRTY_MAT_OVERRIDE | RT_DIRTY_REFLECTION_RESET | RT_DIRTY_GI_ALBEDO, true);
}

uint32_t RtMaterialOverrideState::LookupOverrideSlot(uint32_t triMaterialId) const {
    auto it = m_matIdToPickIdx.find(triMaterialId);
    if (it == m_matIdToPickIdx.end()) return RT_INVALID_INDEX;
    return RT_PICK_OVERRIDE_FIRST_SLOT + it->second;
}

bool RtMaterialOverrideState::HasActiveOverrides() const {
    if (!m_matIdToPickIdx.empty()) {
        return true;
    }
    for (uint32_t c = 0u; c < RT_CLASS_OVERRIDE_SLOTS; ++c) {
        if (DiffEntryDirtyFlags(m_classOverrides[c], NeutralMaterialOverrideEntry(c)) != 0u) {
            return true;
        }
    }
    return false;
}

uint32_t RtMaterialOverrideState::ConsumeDirtyFlags() {
    const uint32_t flags = m_dirtyFlags;
    m_dirtyFlags = 0u;
    return flags;
}

MaterialWeatherParams RtMaterialOverrideState::BuildWeatherParams(uint32_t frameDirtyMask) const {
    MaterialWeatherParams out = m_weather;
    out.windAndDirty.w = RtBitsToFloat(m_dirtyFlags | frameDirtyMask);
    return out;
}

void RtMaterialOverrideState::BuildGpuOverrideTable(
    std::array<MaterialOverrideEntry, RT_MAX_MATERIAL_OVERRIDES> &outTable) const {
    for (uint32_t c = 0u; c < RT_CLASS_OVERRIDE_SLOTS; ++c) {
        outTable[c] = m_classOverrides[c];
    }
    for (uint32_t i = 0u; i < RT_PICK_OVERRIDE_MAX_SLOTS; ++i) {
        outTable[RT_PICK_OVERRIDE_FIRST_SLOT + i] = m_pickSlots[i].entry;
    }
}

void RtMaterialOverrideState::BuildMaterialSlotLut(uint32_t materialCount, std::vector<uint32_t> &outLut) const {
    outLut.assign(materialCount, RT_INVALID_INDEX);
    for (const auto &kv : m_matIdToPickIdx) {
        if (kv.first < materialCount) {
            outLut[kv.first] = RT_PICK_OVERRIDE_FIRST_SLOT + kv.second;
        }
    }
}

#ifdef _WIN32

// ============================================================================
// RtMaterialOverridePass (DX12 Compute + DXR 1.1 Inline RayQuery)
// ============================================================================

RtMaterialOverridePass::RtMaterialOverridePass() = default;

RtMaterialOverridePass::~RtMaterialOverridePass() {
    Shutdown();
}

void RtMaterialOverridePass::Shutdown() {
    for (uint32_t i = 0u; i < RT_FRAME_RING_SLOTS; ++i) {
        if (m_weatherCb[i] && m_weatherCbMapped[i]) {
            m_weatherCb[i]->Unmap(0, nullptr);
        }
        if (m_auxCb[i] && m_auxCbMapped[i]) {
            m_auxCb[i]->Unmap(0, nullptr);
        }
        if (m_overrideTableUpload[i] && m_overrideTableUploadMapped[i]) {
            m_overrideTableUpload[i]->Unmap(0, nullptr);
        }
        if (m_matSlotLutUpload[i] && m_matSlotLutUploadMapped[i]) {
            m_matSlotLutUpload[i]->Unmap(0, nullptr);
        }
        m_weatherCbMapped[i] = nullptr;
        m_auxCbMapped[i] = nullptr;
        m_overrideTableUploadMapped[i] = nullptr;
        m_matSlotLutUploadMapped[i] = nullptr;
        m_weatherCb[i].Reset();
        m_auxCb[i].Reset();
        m_overrideTableUpload[i].Reset();
        m_matSlotLutUpload[i].Reset();
        m_deferredReleases[i].clear();
    }

    m_outDiffuseAO.Reset();
    m_outNormalRough.Reset();
    m_outSpecF0Metal.Reset();
    m_outCoatNormalWeight.Reset();
    m_outCoatRoughF0Aniso.Reset();
    m_outSssTrans.Reset();
    m_outResolvedMat.Reset();
    m_outWidth = 0;
    m_outHeight = 0;

    m_fallbackTex2D.Reset();
    m_fallbackFloatTex2D.Reset();
    m_fallbackUintTex2D.Reset();
    m_fallbackTex3D.Reset();
    m_fallbackBuf.Reset();
    m_fallbackUavBuf.Reset();
    m_fallbackBufState = D3D12_RESOURCE_STATE_COMMON;
    m_fallbackUavBufState = D3D12_RESOURCE_STATE_COMMON;

    m_vmExposureGpu.Reset();
    m_vmExposureState = D3D12_RESOURCE_STATE_COMMON;
    m_matSlotLutGpu.Reset();
    m_matSlotLutState = D3D12_RESOURCE_STATE_COMMON;
    m_matSlotLutCapacity = 0;
    m_matSlotLutCount = 0;
    m_uploadedLutGen = 0;

    m_overrideTableGpu.Reset();
    m_overrideTableState = D3D12_RESOURCE_STATE_COMMON;
    m_uploadedTableGen = 0;

    m_srvUavHeap.Reset();
    m_vmProbePso.Reset();
    m_overridePso.Reset();
    m_rootSig.Reset();
    m_device.Reset();
    m_descSize = 0;
    m_ready = false;
}

bool RtMaterialOverridePass::Initialize(ID3D12Device5 *device,
                                        const void *overrideCsBytecode, size_t overrideCsBytes,
                                        const void *vmProbeCsBytecode, size_t vmProbeCsBytes) {
    Shutdown();
    m_lastError.clear();

    if (!device || !overrideCsBytecode || overrideCsBytes == 0) {
        m_lastError = "RtMaterialOverridePass::Initialize requires valid ID3D12Device5 and MaterialOverrideCS DXIL bytecode";
        return false;
    }

    m_device = device;
    m_descSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    if (!CreateRootSignature() || !CreateStaticBuffers() || !CreateFallbackResources()) {
        Shutdown();
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
    psoDesc.pRootSignature = m_rootSig.Get();
    psoDesc.CS = {overrideCsBytecode, overrideCsBytes};
    HRESULT hr = m_device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&m_overridePso));
    if (FAILED(hr)) {
        m_lastError = FormatHr("CreateComputePipelineState(MaterialOverrideCS)", hr);
        Shutdown();
        return false;
    }

    if (vmProbeCsBytecode && vmProbeCsBytes > 0) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC vmPsoDesc{};
        vmPsoDesc.pRootSignature = m_rootSig.Get();
        vmPsoDesc.CS = {vmProbeCsBytecode, vmProbeCsBytes};
        hr = m_device->CreateComputePipelineState(&vmPsoDesc, IID_PPV_ARGS(&m_vmProbePso));
        if (FAILED(hr)) {
            m_lastError = FormatHr("CreateComputePipelineState(VmExposureProbeCS)", hr);
            Shutdown();
            return false;
        }
    }

    m_ready = true;
    return true;
}

bool RtMaterialOverridePass::CreateRootSignature() {
    D3D12_DESCRIPTOR_RANGE1 srvRange{};
    srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors = kPassSrvCount;
    srvRange.BaseShaderRegister = 1; // t1..t17
    srvRange.RegisterSpace = 0;
    srvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
    srvRange.OffsetInDescriptorsFromTableStart = 0;

    D3D12_DESCRIPTOR_RANGE1 uavRange{};
    uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors = kPassUavCount;
    uavRange.BaseShaderRegister = 0; // u0..u6
    uavRange.RegisterSpace = 0;
    uavRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
    uavRange.OffsetInDescriptorsFromTableStart = 0;

    D3D12_DESCRIPTOR_RANGE1 bindlessTexRange{};
    bindlessTexRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    bindlessTexRange.NumDescriptors = UINT_MAX;
    bindlessTexRange.BaseShaderRegister = 0; // t0, space1
    bindlessTexRange.RegisterSpace = 1;
    bindlessTexRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
    bindlessTexRange.OffsetInDescriptorsFromTableStart = 0;

    D3D12_DESCRIPTOR_RANGE1 bindlessVbRange{};
    bindlessVbRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    bindlessVbRange.NumDescriptors = UINT_MAX;
    bindlessVbRange.BaseShaderRegister = 0; // t0, space2 (StructuredBuffer<RayVertex>[])
    bindlessVbRange.RegisterSpace = 2;
    bindlessVbRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
    bindlessVbRange.OffsetInDescriptorsFromTableStart = 0;

    D3D12_DESCRIPTOR_RANGE1 bindlessIbRange{};
    bindlessIbRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    bindlessIbRange.NumDescriptors = UINT_MAX;
    bindlessIbRange.BaseShaderRegister = 0; // t0, space3 (StructuredBuffer<uint>[])
    bindlessIbRange.RegisterSpace = 3;
    bindlessIbRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
    bindlessIbRange.OffsetInDescriptorsFromTableStart = 0;

    D3D12_DESCRIPTOR_RANGE1 bindlessTriMatRange{};
    bindlessTriMatRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    bindlessTriMatRange.NumDescriptors = UINT_MAX;
    bindlessTriMatRange.BaseShaderRegister = 0; // t0, space4 (ByteAddressBuffer[])
    bindlessTriMatRange.RegisterSpace = 4;
    bindlessTriMatRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
    bindlessTriMatRange.OffsetInDescriptorsFromTableStart = 0;

    D3D12_ROOT_PARAMETER1 params[11]{};
    // 0: b0 FrameParams CBV
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor = {0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // 1: b1 WeatherParams CBV
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[1].Descriptor = {1, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // 2: b2 AuxCB CBV
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[2].Descriptor = {2, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE};
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // 3: t0 TLAS Root SRV
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[3].Descriptor = {0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE};
    params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // 4: t1..t17 SRV Descriptor Table
    params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[4].DescriptorTable = {1, &srvRange};
    params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // 5: u0..u6 UAV Descriptor Table
    params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[5].DescriptorTable = {1, &uavRange};
    params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // 6: u7 VmExposureProbeCS Root UAV
    params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[6].Descriptor = {7, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE};
    params[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // 7: t0, space1 Bindless Texture2D[]
    params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[7].DescriptorTable = {1, &bindlessTexRange};
    params[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // 8: t0, space2 Bindless StructuredBuffer<RayVertex>[]
    params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[8].DescriptorTable = {1, &bindlessVbRange};
    params[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // 9: t0, space3 Bindless StructuredBuffer<uint>[]
    params[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[9].DescriptorTable = {1, &bindlessIbRange};
    params[9].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // 10: t0, space4 Bindless ByteAddressBuffer[]
    params[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[10].DescriptorTable = {1, &bindlessTriMatRange};
    params[10].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC samplers[3]{};
    // s0: linear wrap
    samplers[0].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samplers[0].AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samplers[0].AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samplers[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samplers[0].MaxLOD = D3D12_FLOAT32_MAX;
    samplers[0].ShaderRegister = 0;
    samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // s1: linear clamp
    samplers[1].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samplers[1].AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[1].AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[1].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[1].MaxLOD = D3D12_FLOAT32_MAX;
    samplers[1].ShaderRegister = 1;
    samplers[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // s2: shelter map comparison linear border (white outside shelter bounds)
    samplers[2].Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
    samplers[2].AddressU = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    samplers[2].AddressV = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    samplers[2].AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    samplers[2].ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    samplers[2].BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;
    samplers[2].MaxLOD = D3D12_FLOAT32_MAX;
    samplers[2].ShaderRegister = 2;
    samplers[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{};
    rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    rsDesc.Desc_1_1.NumParameters = _countof(params);
    rsDesc.Desc_1_1.pParameters = params;
    rsDesc.Desc_1_1.NumStaticSamplers = _countof(samplers);
    rsDesc.Desc_1_1.pStaticSamplers = samplers;
    rsDesc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    Microsoft::WRL::ComPtr<ID3DBlob> sigBlob, errBlob;
    HRESULT hr = D3D12SerializeVersionedRootSignature(&rsDesc, &sigBlob, &errBlob);
    if (FAILED(hr)) {
        m_lastError = FormatHr("D3D12SerializeVersionedRootSignature", hr);
        if (errBlob && errBlob->GetBufferPointer()) {
            m_lastError += ": ";
            m_lastError.append(static_cast<const char *>(errBlob->GetBufferPointer()), errBlob->GetBufferSize());
        }
        return false;
    }

    hr = m_device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(),
                                       IID_PPV_ARGS(&m_rootSig));
    if (FAILED(hr)) {
        m_lastError = FormatHr("CreateRootSignature", hr);
        return false;
    }
    return true;
}

bool RtMaterialOverridePass::CreateStaticBuffers() {
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = kInternalHeapTotalDescriptors;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    HRESULT hr = m_device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_srvUavHeap));
    if (FAILED(hr)) {
        m_lastError = FormatHr("CreateDescriptorHeap(RtMaterialOverridePass)", hr);
        return false;
    }

    const auto defaultHeap = MakeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
    const auto uploadHeap = MakeHeapProps(D3D12_HEAP_TYPE_UPLOAD);

    const uint64_t tableBytes = uint64_t(RT_MAX_MATERIAL_OVERRIDES) * sizeof(MaterialOverrideEntry);
    const auto tableDesc = MakeBufferDesc(tableBytes);
    hr = m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &tableDesc,
                                           D3D12_RESOURCE_STATE_COMMON, nullptr,
                                           IID_PPV_ARGS(&m_overrideTableGpu));
    if (FAILED(hr)) {
        m_lastError = FormatHr("CreateCommittedResource(overrideTableGpu)", hr);
        return false;
    }
    m_overrideTableState = D3D12_RESOURCE_STATE_COMMON;

    const auto vmExpDesc = MakeBufferDesc(64u, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    hr = m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &vmExpDesc,
                                           D3D12_RESOURCE_STATE_COMMON, nullptr,
                                           IID_PPV_ARGS(&m_vmExposureGpu));
    if (FAILED(hr)) {
        m_lastError = FormatHr("CreateCommittedResource(vmExposureGpu)", hr);
        return false;
    }
    m_vmExposureState = D3D12_RESOURCE_STATE_COMMON;

    const auto weatherCbDesc = MakeBufferDesc(Align256(sizeof(MaterialWeatherParams)));
    const auto auxCbDesc = MakeBufferDesc(Align256(sizeof(MaterialOverrideAuxCB)));
    const D3D12_RANGE zeroRead{0, 0};

    for (uint32_t i = 0u; i < RT_FRAME_RING_SLOTS; ++i) {
        hr = m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &tableDesc,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&m_overrideTableUpload[i]));
        if (FAILED(hr)) {
            m_lastError = FormatHr("CreateCommittedResource(overrideTableUpload)", hr);
            return false;
        }
        hr = m_overrideTableUpload[i]->Map(0, &zeroRead, reinterpret_cast<void **>(&m_overrideTableUploadMapped[i]));
        if (FAILED(hr)) {
            m_lastError = FormatHr("Map(overrideTableUpload)", hr);
            return false;
        }

        hr = m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &weatherCbDesc,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&m_weatherCb[i]));
        if (FAILED(hr)) {
            m_lastError = FormatHr("CreateCommittedResource(weatherCb)", hr);
            return false;
        }
        hr = m_weatherCb[i]->Map(0, &zeroRead, reinterpret_cast<void **>(&m_weatherCbMapped[i]));
        if (FAILED(hr)) {
            m_lastError = FormatHr("Map(weatherCb)", hr);
            return false;
        }
        const MaterialWeatherParams defWeather = DefaultMaterialWeatherParams();
        std::memcpy(m_weatherCbMapped[i], &defWeather, sizeof(defWeather));

        hr = m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &auxCbDesc,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&m_auxCb[i]));
        if (FAILED(hr)) {
            m_lastError = FormatHr("CreateCommittedResource(auxCb)", hr);
            return false;
        }
        hr = m_auxCb[i]->Map(0, &zeroRead, reinterpret_cast<void **>(&m_auxCbMapped[i]));
        if (FAILED(hr)) {
            m_lastError = FormatHr("Map(auxCb)", hr);
            return false;
        }
        MaterialOverrideAuxCB zeroAux{};
        std::memcpy(m_auxCbMapped[i], &zeroAux, sizeof(zeroAux));
    }

    // Pre-allocate the material override LUT for up to 8192 materials (32 KiB) once at init
    // so standard CS2 maps incur zero mid-frame GPU buffer reallocations.
    if (!EnsureMatSlotLutCapacity(kDefaultMatSlotLutCapacity, 0u)) {
        return false;
    }

    return true;
}

bool RtMaterialOverridePass::CreateFallbackResources() {
    const auto defaultHeap = MakeHeapProps(D3D12_HEAP_TYPE_DEFAULT);

    const auto tex2dDesc = MakeTex2DDesc(1u, 1u, DXGI_FORMAT_R8G8B8A8_UNORM);
    HRESULT hr = m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &tex2dDesc,
                                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                   IID_PPV_ARGS(&m_fallbackTex2D));
    if (FAILED(hr)) {
        m_lastError = FormatHr("CreateCommittedResource(fallbackTex2D)", hr);
        return false;
    }

    const auto floatTex2dDesc = MakeTex2DDesc(1u, 1u, DXGI_FORMAT_R32_FLOAT);
    hr = m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &floatTex2dDesc,
                                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                           IID_PPV_ARGS(&m_fallbackFloatTex2D));
    if (FAILED(hr)) {
        m_lastError = FormatHr("CreateCommittedResource(fallbackFloatTex2D)", hr);
        return false;
    }

    const auto uintTex2dDesc = MakeTex2DDesc(1u, 1u, DXGI_FORMAT_R32_UINT);
    hr = m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &uintTex2dDesc,
                                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                           IID_PPV_ARGS(&m_fallbackUintTex2D));
    if (FAILED(hr)) {
        m_lastError = FormatHr("CreateCommittedResource(fallbackUintTex2D)", hr);
        return false;
    }

    D3D12_RESOURCE_DESC tex3dDesc{};
    tex3dDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    tex3dDesc.Width = 1;
    tex3dDesc.Height = 1;
    tex3dDesc.DepthOrArraySize = 1;
    tex3dDesc.MipLevels = 1;
    tex3dDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    tex3dDesc.SampleDesc.Count = 1;
    tex3dDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    hr = m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &tex3dDesc,
                                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                           IID_PPV_ARGS(&m_fallbackTex3D));
    if (FAILED(hr)) {
        m_lastError = FormatHr("CreateCommittedResource(fallbackTex3D)", hr);
        return false;
    }

    const auto bufDesc = MakeBufferDesc(256u);
    hr = m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &bufDesc,
                                           D3D12_RESOURCE_STATE_COMMON, nullptr,
                                           IID_PPV_ARGS(&m_fallbackBuf));
    if (FAILED(hr)) {
        m_lastError = FormatHr("CreateCommittedResource(fallbackBuf)", hr);
        return false;
    }

    const auto uavBufDesc = MakeBufferDesc(64u, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    hr = m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &uavBufDesc,
                                           D3D12_RESOURCE_STATE_COMMON, nullptr,
                                           IID_PPV_ARGS(&m_fallbackUavBuf));
    if (FAILED(hr)) {
        m_lastError = FormatHr("CreateCommittedResource(fallbackUavBuf)", hr);
        return false;
    }

    // Write static fallback descriptors for bindless space1 (Texture2D), space2 (StructuredBuffer<RayVertex>),
    // space3 (StructuredBuffer<uint>), and space4 (ByteAddressBuffer).
    const D3D12_CPU_DESCRIPTOR_HANDLE heapStart = m_srvUavHeap->GetCPUDescriptorHandleForHeapStart();

    D3D12_SHADER_RESOURCE_VIEW_DESC texSrv{};
    texSrv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    texSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    texSrv.Texture2D.MipLevels = 1;
    m_device->CreateShaderResourceView(m_fallbackTex2D.Get(), &texSrv,
                                       OffsetCpu(heapStart, kFallbackBindlessTexSlot, m_descSize));

    D3D12_SHADER_RESOURCE_VIEW_DESC vbSrv{};
    vbSrv.Format = DXGI_FORMAT_UNKNOWN;
    vbSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    vbSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    vbSrv.Buffer.NumElements = 1u;
    vbSrv.Buffer.StructureByteStride = sizeof(RayVertex);
    m_device->CreateShaderResourceView(m_fallbackBuf.Get(), &vbSrv,
                                       OffsetCpu(heapStart, kFallbackBindlessVbSlot, m_descSize));

    D3D12_SHADER_RESOURCE_VIEW_DESC ibSrv{};
    ibSrv.Format = DXGI_FORMAT_UNKNOWN;
    ibSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    ibSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    ibSrv.Buffer.NumElements = 1u;
    ibSrv.Buffer.StructureByteStride = sizeof(uint32_t);
    m_device->CreateShaderResourceView(m_fallbackBuf.Get(), &ibSrv,
                                       OffsetCpu(heapStart, kFallbackBindlessIbSlot, m_descSize));

    D3D12_SHADER_RESOURCE_VIEW_DESC rawBufSrv{};
    rawBufSrv.Format = DXGI_FORMAT_R32_TYPELESS;
    rawBufSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    rawBufSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    rawBufSrv.Buffer.NumElements = 256u / 4u;
    rawBufSrv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    m_device->CreateShaderResourceView(m_fallbackBuf.Get(), &rawBufSrv,
                                       OffsetCpu(heapStart, kFallbackBindlessTriMatSlot, m_descSize));

    return true;
}

bool RtMaterialOverridePass::EnsureMatSlotLutCapacity(uint32_t requiredCount, uint32_t frameSlot) {
    if (requiredCount <= m_matSlotLutCapacity && m_matSlotLutGpu) {
        return true;
    }
    const uint32_t newCap = (std::max)(kDefaultMatSlotLutCapacity, requiredCount + (requiredCount >> 2u));
    const uint64_t bytes = uint64_t(newCap) * sizeof(uint32_t);
    const auto defaultHeap = MakeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
    const auto uploadHeap = MakeHeapProps(D3D12_HEAP_TYPE_UPLOAD);
    const auto bufDesc = MakeBufferDesc(bytes);
    const D3D12_RANGE zeroRead{0, 0};

    Microsoft::WRL::ComPtr<ID3D12Resource> newGpu;
    HRESULT hr = m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &bufDesc,
                                                   D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                   IID_PPV_ARGS(&newGpu));
    if (FAILED(hr)) {
        m_lastError = FormatHr("CreateCommittedResource(matSlotLutGpu)", hr);
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D12Resource> newUploads[RT_FRAME_RING_SLOTS];
    uint8_t *newMapped[RT_FRAME_RING_SLOTS]{};
    for (uint32_t i = 0u; i < RT_FRAME_RING_SLOTS; ++i) {
        hr = m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bufDesc,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&newUploads[i]));
        if (FAILED(hr)) {
            m_lastError = FormatHr("CreateCommittedResource(matSlotLutUpload)", hr);
            return false;
        }
        hr = newUploads[i]->Map(0, &zeroRead, reinterpret_cast<void **>(&newMapped[i]));
        if (FAILED(hr)) {
            m_lastError = FormatHr("Map(matSlotLutUpload)", hr);
            return false;
        }
    }

    // Keep replaced GPU/upload buffers alive across in-flight ring frames until this ring slot cycles back.
    auto &deferBucket = m_deferredReleases[frameSlot % RT_FRAME_RING_SLOTS];
    if (m_matSlotLutGpu) {
        deferBucket.push_back(std::move(m_matSlotLutGpu));
    }
    for (uint32_t i = 0u; i < RT_FRAME_RING_SLOTS; ++i) {
        if (m_matSlotLutUpload[i] && m_matSlotLutUploadMapped[i]) {
            m_matSlotLutUpload[i]->Unmap(0, nullptr);
        }
        if (m_matSlotLutUpload[i]) {
            deferBucket.push_back(std::move(m_matSlotLutUpload[i]));
        }
        m_matSlotLutUpload[i] = std::move(newUploads[i]);
        m_matSlotLutUploadMapped[i] = newMapped[i];
    }

    m_matSlotLutGpu = std::move(newGpu);
    m_matSlotLutState = D3D12_RESOURCE_STATE_COMMON;
    m_matSlotLutCapacity = newCap;
    m_uploadedLutGen = 0; // Force fresh upload into resized buffer
    return true;
}

void RtMaterialOverridePass::TransitionResource(ID3D12GraphicsCommandList4 *cmd, ID3D12Resource *res,
                                                D3D12_RESOURCE_STATES &trackedState,
                                                D3D12_RESOURCE_STATES targetState) {
    if (!cmd || !res || trackedState == targetState) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = trackedState;
    b.Transition.StateAfter = targetState;
    cmd->ResourceBarrier(1, &b);
    trackedState = targetState;
}

bool RtMaterialOverridePass::ResizeOutputs(uint32_t width, uint32_t height) {
    if (!m_device || width == 0 || height == 0) {
        m_lastError = "ResizeOutputs requires initialized device and non-zero dimensions";
        return false;
    }
    if (width == m_outWidth && height == m_outHeight && m_outDiffuseAO) {
        return true;
    }

    const auto defaultHeap = MakeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
    const auto rgba16f = MakeTex2DDesc(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                       D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    const auto r32u = MakeTex2DDesc(width, height, DXGI_FORMAT_R32_UINT,
                                    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

    auto makeTex = [&](const D3D12_RESOURCE_DESC &desc, Microsoft::WRL::ComPtr<ID3D12Resource> &dst,
                       const char *name) -> bool {
        Microsoft::WRL::ComPtr<ID3D12Resource> tex;
        HRESULT hr = m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                       IID_PPV_ARGS(&tex));
        if (FAILED(hr)) {
            m_lastError = FormatHr(name, hr);
            return false;
        }
        dst = std::move(tex);
        return true;
    };

    Microsoft::WRL::ComPtr<ID3D12Resource> t0, t1, t2, t3, t4, t5, t6;
    if (!makeTex(rgba16f, t0, "outDiffuseAO") ||
        !makeTex(rgba16f, t1, "outNormalRough") ||
        !makeTex(rgba16f, t2, "outSpecF0Metal") ||
        !makeTex(rgba16f, t3, "outCoatNormalWeight") ||
        !makeTex(rgba16f, t4, "outCoatRoughF0Aniso") ||
        !makeTex(rgba16f, t5, "outSssTrans") ||
        !makeTex(r32u, t6, "outResolvedMat")) {
        return false;
    }

    m_outDiffuseAO = std::move(t0);
    m_outNormalRough = std::move(t1);
    m_outSpecF0Metal = std::move(t2);
    m_outCoatNormalWeight = std::move(t3);
    m_outCoatRoughF0Aniso = std::move(t4);
    m_outSssTrans = std::move(t5);
    m_outResolvedMat = std::move(t6);
    m_outWidth = width;
    m_outHeight = height;
    return true;
}

RtMaterialOverrideOutputs RtMaterialOverridePass::OwnedOutputs() const {
    RtMaterialOverrideOutputs out{};
    out.outDiffuseAO = m_outDiffuseAO.Get();
    out.outNormalRough = m_outNormalRough.Get();
    out.outSpecF0Metal = m_outSpecF0Metal.Get();
    out.outCoatNormalWeight = m_outCoatNormalWeight.Get();
    out.outCoatRoughF0Aniso = m_outCoatRoughF0Aniso.Get();
    out.outSssTrans = m_outSssTrans.Get();
    out.outResolvedMat = m_outResolvedMat.Get();
    return out;
}

ID3D12Resource *RtMaterialOverridePass::WeatherParamsBuffer(uint32_t frameSlot) const {
    return m_weatherCb[frameSlot % RT_FRAME_RING_SLOTS].Get();
}

bool RtMaterialOverridePass::UploadState(ID3D12GraphicsCommandList4 *cmd, uint32_t frameSlot,
                                         const RtMaterialOverrideState &state, const MaterialOverrideAuxCB &aux,
                                         uint32_t sceneMaterialCount, uint32_t extraDirtyFlags) {
    if (!m_ready || !cmd) {
        m_lastError = "UploadState requires initialized pass and valid command list";
        return false;
    }

    const uint32_t slot = frameSlot % RT_FRAME_RING_SLOTS;
    // Safe to release resources retired when this same ring slot was last recorded (fence already completed).
    m_deferredReleases[slot].clear();

    // 1. Upload MaterialWeatherParams (b1)
    const MaterialWeatherParams weather = state.BuildWeatherParams(extraDirtyFlags);
    std::memcpy(m_weatherCbMapped[slot], &weather, sizeof(weather));

    // 2. Upload MaterialOverrideTable[256] (t9) whenever state table generation changed
    if (state.NeedsGpuTableUpload(m_uploadedTableGen)) {
        std::array<MaterialOverrideEntry, RT_MAX_MATERIAL_OVERRIDES> table{};
        state.BuildGpuOverrideTable(table);
        const uint64_t bytes = sizeof(table);
        std::memcpy(m_overrideTableUploadMapped[slot], table.data(), bytes);
        TransitionResource(cmd, m_overrideTableGpu.Get(), m_overrideTableState, D3D12_RESOURCE_STATE_COPY_DEST);
        cmd->CopyBufferRegion(m_overrideTableGpu.Get(), 0, m_overrideTableUpload[slot].Get(), 0, bytes);
        TransitionResource(cmd, m_overrideTableGpu.Get(), m_overrideTableState,
                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        m_uploadedTableGen = state.TableGeneration();
    }

    // 3. Upload triMaterialId -> overrideSlot LUT (t17) when scene has materials
    MaterialOverrideAuxCB cleanAux = aux;
    if (sceneMaterialCount > 0u) {
        if (!EnsureMatSlotLutCapacity(sceneMaterialCount, slot)) {
            return false;
        }
        if (m_uploadedLutGen != state.TableGeneration() || m_matSlotLutCount != sceneMaterialCount) {
            std::vector<uint32_t> lut;
            state.BuildMaterialSlotLut(sceneMaterialCount, lut);
            const uint64_t bytes = uint64_t(sceneMaterialCount) * sizeof(uint32_t);
            std::memcpy(m_matSlotLutUploadMapped[slot], lut.data(), bytes);
            TransitionResource(cmd, m_matSlotLutGpu.Get(), m_matSlotLutState, D3D12_RESOURCE_STATE_COPY_DEST);
            cmd->CopyBufferRegion(m_matSlotLutGpu.Get(), 0, m_matSlotLutUpload[slot].Get(), 0, bytes);
            TransitionResource(cmd, m_matSlotLutGpu.Get(), m_matSlotLutState,
                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_uploadedLutGen = state.TableGeneration();
            m_matSlotLutCount = sceneMaterialCount;
        }
        cleanAux.flagsAndCounts.x |= RT_MAT_AUX_HAS_MAT_SLOT_LUT;
        cleanAux.flagsAndCounts.z = sceneMaterialCount;
    } else {
        cleanAux.flagsAndCounts.x &= ~RT_MAT_AUX_HAS_MAT_SLOT_LUT;
        cleanAux.flagsAndCounts.z = 0u;
    }
    if (state.HasActiveOverrides()) {
        cleanAux.flagsAndCounts.x |= RT_MAT_AUX_HAS_ACTIVE_OVERRIDES;
    } else {
        cleanAux.flagsAndCounts.x &= ~RT_MAT_AUX_HAS_ACTIVE_OVERRIDES;
    }

    // 4. Upload MaterialOverrideAuxCB (b2)
    std::memcpy(m_auxCbMapped[slot], &cleanAux, sizeof(cleanAux));
    return true;
}

void RtMaterialOverridePass::WritePassDescriptors(const RtMaterialOverrideInputs &inputs,
                                                  const RtMaterialOverrideOutputs *outputs,
                                                  D3D12_CPU_DESCRIPTOR_HANDLE baseCpu,
                                                  bool bindVmExposureAsSrv) {
    auto writeTex2D = [&](uint32_t srvIdx, ID3D12Resource *res, ID3D12Resource *fallback,
                          DXGI_FORMAT overrideFmt = DXGI_FORMAT_UNKNOWN) {
        ID3D12Resource *target = res ? res : fallback;
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = (res && overrideFmt != DXGI_FORMAT_UNKNOWN) ? overrideFmt : target->GetDesc().Format;
        d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Texture2D.MipLevels = target->GetDesc().MipLevels;
        m_device->CreateShaderResourceView(target, &d, OffsetCpu(baseCpu, srvIdx, m_descSize));
    };

    auto writeStructBuf = [&](uint32_t srvIdx, ID3D12Resource *res, uint32_t stride, uint32_t count) {
        ID3D12Resource *target = (res && count > 0u) ? res : m_fallbackBuf.Get();
        const uint32_t elems = (res && count > 0u) ? count : 1u;
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_UNKNOWN;
        d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Buffer.FirstElement = 0;
        d.Buffer.NumElements = elems;
        d.Buffer.StructureByteStride = stride;
        m_device->CreateShaderResourceView(target, &d, OffsetCpu(baseCpu, srvIdx, m_descSize));
    };

    // SRVs t1..t17 (offsets 0..16)
    writeTex2D(0u, inputs.inDiffuseAO, m_fallbackTex2D.Get());                                   // t1
    writeTex2D(1u, inputs.inNormalRough, m_fallbackTex2D.Get());                                 // t2
    writeTex2D(2u, inputs.inSpecF0Metal, m_fallbackTex2D.Get());                                 // t3
    writeTex2D(3u, inputs.inMatMetaNg, m_fallbackUintTex2D.Get(), DXGI_FORMAT_R32_UINT);         // t4
    writeTex2D(4u, inputs.inDepth, m_fallbackFloatTex2D.Get(), inputs.depthSrvFormat);           // t5
    writeStructBuf(5u, inputs.instancesBuf, sizeof(RayInstanceInfo), inputs.instanceCount);      // t6
    writeStructBuf(6u, inputs.materialsBuf, sizeof(RayMaterial), inputs.materialCount);          // t7
    writeStructBuf(7u, inputs.blendMetasBuf, sizeof(BlendMaterialMeta), inputs.blendMetaCount);  // t8
    writeStructBuf(8u, m_overrideTableGpu.Get(), sizeof(MaterialOverrideEntry),
                   RT_MAX_MATERIAL_OVERRIDES);                                                   // t9

    // t10: Texture3D weatherCover
    {
        ID3D12Resource *target = inputs.weatherCoverTex3D ? inputs.weatherCoverTex3D : m_fallbackTex3D.Get();
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = target->GetDesc().Format;
        d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Texture3D.MipLevels = target->GetDesc().MipLevels;
        m_device->CreateShaderResourceView(target, &d, OffsetCpu(baseCpu, 9u, m_descSize));
    }

    writeTex2D(10u, inputs.shelterMapTex, m_fallbackFloatTex2D.Get(), DXGI_FORMAT_R32_FLOAT);    // t11
    writeTex2D(11u, inputs.rainGroundTex, m_fallbackTex2D.Get());                                // t12
    writeTex2D(12u, inputs.rainRunsTex, m_fallbackTex2D.Get());                                  // t13
    writeTex2D(13u, inputs.gameDropletsTex, m_fallbackTex2D.Get());                              // t14
    writeTex2D(14u, inputs.windFluidTex, m_fallbackTex2D.Get());                                 // t15
    writeStructBuf(15u, bindVmExposureAsSrv ? m_vmExposureGpu.Get() : nullptr,
                   sizeof(RtFloat4), 1u);                                                        // t16
    writeStructBuf(16u, m_matSlotLutGpu.Get(), sizeof(uint32_t), m_matSlotLutCount);             // t17

    // UAVs u0..u6 (offsets 17..23); write valid null UAV descriptors when outputs == nullptr
    auto writeUav = [&](uint32_t uavOffset, ID3D12Resource *res, DXGI_FORMAT fmt) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
        d.Format = res ? res->GetDesc().Format : fmt;
        d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        m_device->CreateUnorderedAccessView(res, nullptr, &d,
                                            OffsetCpu(baseCpu, kPassSrvCount + uavOffset, m_descSize));
    };
    writeUav(0u, outputs ? outputs->outDiffuseAO : nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT);
    writeUav(1u, outputs ? outputs->outNormalRough : nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT);
    writeUav(2u, outputs ? outputs->outSpecF0Metal : nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT);
    writeUav(3u, outputs ? outputs->outCoatNormalWeight : nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT);
    writeUav(4u, outputs ? outputs->outCoatRoughF0Aniso : nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT);
    writeUav(5u, outputs ? outputs->outSssTrans : nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT);
    writeUav(6u, outputs ? outputs->outResolvedMat : nullptr, DXGI_FORMAT_R32_UINT);
}

bool RtMaterialOverridePass::DispatchVmExposureProbe(ID3D12GraphicsCommandList4 *cmd,
                                                     const RtMaterialOverrideInputs &inputs) {
    if (!m_ready || !m_vmProbePso || !cmd || inputs.frameCbVa == 0) {
        m_lastError = "DispatchVmExposureProbe requires initialized vmProbePso, command list, and frameCbVa";
        return false;
    }

    const uint32_t slot = inputs.frameSlot % RT_FRAME_RING_SLOTS;
    if (inputs.auxOverride) {
        std::memcpy(m_auxCbMapped[slot], inputs.auxOverride, sizeof(MaterialOverrideAuxCB));
    }
    if (inputs.tlasVa == 0) {
        auto *auxDst = reinterpret_cast<MaterialOverrideAuxCB *>(m_auxCbMapped[slot]);
        auxDst->flagsAndCounts.x &= ~(RT_MAT_AUX_HAS_TLAS | RT_MAT_AUX_DXR_SKY_RAY);
    }

    D3D12_CPU_DESCRIPTOR_HANDLE passCpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE passGpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE bindTexGpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE bindVbGpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE bindIbGpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE bindTriMatGpu{};
    ID3D12DescriptorHeap *heapToBind = nullptr;

    if (inputs.externalBindlessHeap) {
        if (inputs.externalPassScratchCpu.ptr == 0 || inputs.externalPassScratchGpu.ptr == 0) {
            m_lastError = "externalBindlessHeap requires externalPassScratchCpu/Gpu (48 descriptors: kExternalScratchDescriptors)";
            return false;
        }
        heapToBind = inputs.externalBindlessHeap;
        // Write VmExposureProbeCS descriptors into the upper 24-descriptor block [24..47] so MaterialOverrideCS
        // at [0..23] never overwrites them when both execute in the same command list.
        passCpu = OffsetCpu(inputs.externalPassScratchCpu, kSingleDispatchDescriptors, m_descSize);
        passGpu = OffsetGpu(inputs.externalPassScratchGpu, kSingleDispatchDescriptors, m_descSize);
        bindTexGpu = inputs.bindlessTexTable;
        bindVbGpu = inputs.bindlessBufTable;
        bindIbGpu = inputs.bindlessBufTable;
        bindTriMatGpu = inputs.bindlessBufTable;
    } else {
        heapToBind = m_srvUavHeap.Get();
        const uint32_t slotBase = slot * kDescriptorsPerFrameSlot + kSingleDispatchDescriptors;
        passCpu = OffsetCpu(m_srvUavHeap->GetCPUDescriptorHandleForHeapStart(), slotBase, m_descSize);
        passGpu = OffsetGpu(m_srvUavHeap->GetGPUDescriptorHandleForHeapStart(), slotBase, m_descSize);
        bindTexGpu = OffsetGpu(m_srvUavHeap->GetGPUDescriptorHandleForHeapStart(), kFallbackBindlessTexSlot, m_descSize);
        bindVbGpu = OffsetGpu(m_srvUavHeap->GetGPUDescriptorHandleForHeapStart(), kFallbackBindlessVbSlot, m_descSize);
        bindIbGpu = OffsetGpu(m_srvUavHeap->GetGPUDescriptorHandleForHeapStart(), kFallbackBindlessIbSlot, m_descSize);
        bindTriMatGpu = OffsetGpu(m_srvUavHeap->GetGPUDescriptorHandleForHeapStart(), kFallbackBindlessTriMatSlot, m_descSize);
    }

    WritePassDescriptors(inputs, nullptr, passCpu, false);

    TransitionResource(cmd, m_fallbackBuf.Get(), m_fallbackBufState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    TransitionResource(cmd, m_overrideTableGpu.Get(), m_overrideTableState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (m_matSlotLutGpu) {
        TransitionResource(cmd, m_matSlotLutGpu.Get(), m_matSlotLutState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    TransitionResource(cmd, m_vmExposureGpu.Get(), m_vmExposureState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    cmd->SetDescriptorHeaps(1, &heapToBind);
    cmd->SetComputeRootSignature(m_rootSig.Get());
    cmd->SetPipelineState(m_vmProbePso.Get());

    cmd->SetComputeRootConstantBufferView(0, inputs.frameCbVa);
    cmd->SetComputeRootConstantBufferView(1, m_weatherCb[slot]->GetGPUVirtualAddress());
    cmd->SetComputeRootConstantBufferView(2, m_auxCb[slot]->GetGPUVirtualAddress());
    cmd->SetComputeRootShaderResourceView(3, inputs.tlasVa != 0 ? inputs.tlasVa : m_fallbackBuf->GetGPUVirtualAddress());
    cmd->SetComputeRootDescriptorTable(4, passGpu);
    cmd->SetComputeRootDescriptorTable(5, OffsetGpu(passGpu, kPassSrvCount, m_descSize));
    cmd->SetComputeRootUnorderedAccessView(6, m_vmExposureGpu->GetGPUVirtualAddress());
    cmd->SetComputeRootDescriptorTable(7, bindTexGpu);
    cmd->SetComputeRootDescriptorTable(8, bindVbGpu);
    cmd->SetComputeRootDescriptorTable(9, bindIbGpu);
    cmd->SetComputeRootDescriptorTable(10, bindTriMatGpu);

    cmd->Dispatch(1, 1, 1);

    D3D12_RESOURCE_BARRIER uavBarrier{};
    uavBarrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    uavBarrier.UAV.pResource = m_vmExposureGpu.Get();
    cmd->ResourceBarrier(1, &uavBarrier);

    TransitionResource(cmd, m_vmExposureGpu.Get(), m_vmExposureState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    return true;
}

bool RtMaterialOverridePass::Dispatch(ID3D12GraphicsCommandList4 *cmd,
                                      const RtMaterialOverrideInputs &inputs,
                                      const RtMaterialOverrideOutputs &outputs) {
    if (!m_ready || !cmd || inputs.frameCbVa == 0 || inputs.width == 0 || inputs.height == 0) {
        m_lastError = "RtMaterialOverridePass::Dispatch requires initialized pass, command list, frameCbVa, and non-zero size";
        return false;
    }
    if (!outputs.outDiffuseAO || !outputs.outNormalRough || !outputs.outSpecF0Metal ||
        !outputs.outCoatNormalWeight || !outputs.outCoatRoughF0Aniso ||
        !outputs.outSssTrans || !outputs.outResolvedMat) {
        m_lastError = "RtMaterialOverridePass::Dispatch requires all 7 output UAV resources (u0..u6)";
        return false;
    }

    const uint32_t slot = inputs.frameSlot % RT_FRAME_RING_SLOTS;
    if (inputs.auxOverride) {
        std::memcpy(m_auxCbMapped[slot], inputs.auxOverride, sizeof(MaterialOverrideAuxCB));
    }
    if (inputs.tlasVa == 0) {
        auto *auxDst = reinterpret_cast<MaterialOverrideAuxCB *>(m_auxCbMapped[slot]);
        auxDst->flagsAndCounts.x &= ~(RT_MAT_AUX_HAS_TLAS | RT_MAT_AUX_DXR_SKY_RAY);
    }

    D3D12_CPU_DESCRIPTOR_HANDLE passCpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE passGpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE bindTexGpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE bindVbGpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE bindIbGpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE bindTriMatGpu{};
    ID3D12DescriptorHeap *heapToBind = nullptr;

    if (inputs.externalBindlessHeap) {
        if (inputs.externalPassScratchCpu.ptr == 0 || inputs.externalPassScratchGpu.ptr == 0) {
            m_lastError = "externalBindlessHeap requires externalPassScratchCpu/Gpu (48 descriptors: kExternalScratchDescriptors)";
            return false;
        }
        heapToBind = inputs.externalBindlessHeap;
        passCpu = inputs.externalPassScratchCpu;
        passGpu = inputs.externalPassScratchGpu;
        bindTexGpu = inputs.bindlessTexTable;
        bindVbGpu = inputs.bindlessBufTable;
        bindIbGpu = inputs.bindlessBufTable;
        bindTriMatGpu = inputs.bindlessBufTable;
    } else {
        heapToBind = m_srvUavHeap.Get();
        const uint32_t slotBase = slot * kDescriptorsPerFrameSlot;
        passCpu = OffsetCpu(m_srvUavHeap->GetCPUDescriptorHandleForHeapStart(), slotBase, m_descSize);
        passGpu = OffsetGpu(m_srvUavHeap->GetGPUDescriptorHandleForHeapStart(), slotBase, m_descSize);
        bindTexGpu = OffsetGpu(m_srvUavHeap->GetGPUDescriptorHandleForHeapStart(), kFallbackBindlessTexSlot, m_descSize);
        bindVbGpu = OffsetGpu(m_srvUavHeap->GetGPUDescriptorHandleForHeapStart(), kFallbackBindlessVbSlot, m_descSize);
        bindIbGpu = OffsetGpu(m_srvUavHeap->GetGPUDescriptorHandleForHeapStart(), kFallbackBindlessIbSlot, m_descSize);
        bindTriMatGpu = OffsetGpu(m_srvUavHeap->GetGPUDescriptorHandleForHeapStart(), kFallbackBindlessTriMatSlot, m_descSize);
    }

    TransitionResource(cmd, m_fallbackBuf.Get(), m_fallbackBufState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    TransitionResource(cmd, m_fallbackUavBuf.Get(), m_fallbackUavBufState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    TransitionResource(cmd, m_overrideTableGpu.Get(), m_overrideTableState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (m_matSlotLutGpu) {
        TransitionResource(cmd, m_matSlotLutGpu.Get(), m_matSlotLutState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    TransitionResource(cmd, m_vmExposureGpu.Get(), m_vmExposureState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    WritePassDescriptors(inputs, &outputs, passCpu, true);

    cmd->SetDescriptorHeaps(1, &heapToBind);
    cmd->SetComputeRootSignature(m_rootSig.Get());
    cmd->SetPipelineState(m_overridePso.Get());

    cmd->SetComputeRootConstantBufferView(0, inputs.frameCbVa);
    cmd->SetComputeRootConstantBufferView(1, m_weatherCb[slot]->GetGPUVirtualAddress());
    cmd->SetComputeRootConstantBufferView(2, m_auxCb[slot]->GetGPUVirtualAddress());
    cmd->SetComputeRootShaderResourceView(3, inputs.tlasVa != 0 ? inputs.tlasVa : m_fallbackBuf->GetGPUVirtualAddress());
    cmd->SetComputeRootDescriptorTable(4, passGpu);
    cmd->SetComputeRootDescriptorTable(5, OffsetGpu(passGpu, kPassSrvCount, m_descSize));
    cmd->SetComputeRootUnorderedAccessView(6, m_fallbackUavBuf->GetGPUVirtualAddress());
    cmd->SetComputeRootDescriptorTable(7, bindTexGpu);
    cmd->SetComputeRootDescriptorTable(8, bindVbGpu);
    cmd->SetComputeRootDescriptorTable(9, bindIbGpu);
    cmd->SetComputeRootDescriptorTable(10, bindTriMatGpu);

    const uint32_t gx = (inputs.width + 7u) / 8u;
    const uint32_t gy = (inputs.height + 7u) / 8u;
    cmd->Dispatch(gx, gy, 1u);
    return true;
}

#endif // _WIN32

} // namespace Filmmaker::RtLighting
