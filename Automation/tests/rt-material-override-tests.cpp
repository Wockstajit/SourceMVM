#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include "../../AfxHookSource2/Filmmaker/RtLighting/RtMaterialOverride.h"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace Filmmaker::RtLighting;
using Microsoft::WRL::ComPtr;

namespace {

int g_passCount = 0;

void Check(bool ok, const char *label) {
    if (!ok) {
        std::cerr << "FAIL: " << label << "\n";
        std::exit(1);
    }
    ++g_passCount;
}

bool Near(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps;
}

// IEEE-754 half-float (FP16) helpers for RGBA16F texture upload & readback verification
uint16_t FloatToHalf(float f) {
    uint32_t bits = 0u;
    std::memcpy(&bits, &f, sizeof(bits));
    const uint32_t sign = (bits >> 16u) & 0x8000u;
    int32_t exp = int32_t((bits >> 23u) & 0xFFu) - 127 + 15;
    uint32_t mant = bits & 0x007FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return uint16_t(sign);
        mant |= 0x00800000u;
        const uint32_t shift = uint32_t(14 - exp);
        return uint16_t(sign | (mant >> shift));
    }
    if (exp >= 31) {
        return uint16_t(sign | 0x7C00u);
    }
    return uint16_t(sign | (uint32_t(exp) << 10u) | (mant >> 13u));
}

float HalfToFloat(uint16_t h) {
    const uint32_t sign = uint32_t(h & 0x8000u) << 16u;
    const uint32_t exp = (h >> 10u) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;
    uint32_t bits = 0u;
    if (exp == 0u) {
        if (mant == 0u) {
            bits = sign;
        } else {
            uint32_t m = mant;
            int32_t e = -14;
            while ((m & 0x0400u) == 0u) {
                m <<= 1u;
                --e;
            }
            m &= 0x03FFu;
            bits = sign | (uint32_t(e + 127) << 23u) | (m << 13u);
        }
    } else if (exp == 31u) {
        bits = sign | 0x7F800000u | (mant << 13u);
    } else {
        bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

struct Half4 {
    uint16_t r = 0, g = 0, b = 0, a = 0;
};

Half4 PackHalf4(float r, float g, float b, float a) {
    return {FloatToHalf(r), FloatToHalf(g), FloatToHalf(b), FloatToHalf(a)};
}

RtFloat4 UnpackHalf4(const Half4 &h) {
    return {HalfToFloat(h.r), HalfToFloat(h.g), HalfToFloat(h.b), HalfToFloat(h.a)};
}

bool LoadBinaryFile(const std::string &path, std::vector<uint8_t> &out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f.is_open()) return false;
    const std::streamsize sz = f.tellg();
    if (sz <= 0) return false;
    out.resize(static_cast<size_t>(sz));
    f.seekg(0, std::ios::beg);
    return static_cast<bool>(f.read(reinterpret_cast<char *>(out.data()), sz));
}

// ============================================================================
// CPU Unit Tests
// ============================================================================

void TestAbiAndOctNormalPacking() {
    static_assert(sizeof(RayVertex) == 28, "RayVertex size");
    static_assert(sizeof(RayMaterial) == 64, "RayMaterial size");
    static_assert(sizeof(RayInstanceInfo) == 80, "RayInstanceInfo size");
    static_assert(sizeof(BlendMaterialMeta) == 96, "BlendMaterialMeta size");
    static_assert(sizeof(MaterialOverrideEntry) == 64, "MaterialOverrideEntry size");
    static_assert(sizeof(MaterialWeatherParams) == 96,"MaterialWeatherParams size");
    static_assert(sizeof(MaterialOverrideAuxCB) == 800, "MaterialOverrideAuxCB size");
    static_assert(sizeof(RtLightingFrameParams) == 560, "RtLightingFrameParams size");

    // A lamp's fade and bounce strength ride in the type word, and the word must never read as a NaN.
    const uint32_t lamp = RT_LIGHT_TYPE_SPOT | RT_LIGHT_FLAG_CASTS_SHADOW | RtPackLightShape(0.1f, 1.5f);
    Check((lamp & 0xFFu) == RT_LIGHT_TYPE_SPOT && (lamp & RT_LIGHT_FLAG_CASTS_SHADOW) != 0u,
          "lamp shape leaves the type and flags alone");
    Check(((lamp >> RT_LIGHT_SKIRT_SHIFT) & 127u) == 13u && ((lamp >> RT_LIGHT_BOUNCE_SHIFT) & 127u) == 24u,
          "lamp skirt and bounce scale round-trip");
    Check(RtPackLightShape(1.0f, 1.0f) == RT_LIGHT_SHAPE_DEFAULT, "lamp shape default");
    Check((RtPackLightShape(9.0f, 99.0f) & 0x7F800000u) != 0x7F800000u, "largest lamp shape is a finite float");

    const RtFloat3 testNormals[] = {
        {0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, -1.0f},
        {1.0f, 0.0f, 0.0f},
        {-1.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {0.0f, -1.0f, 0.0f},
        {0.57735f, 0.57735f, 0.57735f},
        {-0.40825f, 0.81650f, -0.40825f},
        {0.3f, -0.4f, 0.866025f},
    };
    for (const RtFloat3 &n : testNormals) {
        const uint32_t packed = RtPackOctNormal8x2O4(n) | RT_MAT_CLASS_STONE_COBBLE | RT_GBUF_FLAG_NO_MATERIAL_AO;
        Check((packed & RT_GBUF_CLASS_MASK) == RT_MAT_CLASS_STONE_COBBLE, "oct8x2 preserves class nibble");
        Check((packed & RT_GBUF_FLAG_NO_MATERIAL_AO) != 0u, "oct8x2 preserves flags");
        const RtFloat3 u = RtUnpackOctNormal8x2O4(packed);
        const float d = n.x * u.x + n.y * u.y + n.z * u.z;
        Check(d > 0.997f, "oct8x2 round-trip accuracy > 0.997");
    }

    // Exact BaseColor recovery across dielectric (F0=0.04), weapon (F0=0.02), and full metal
    const RtFloat3 base{0.62f, 0.41f, 0.23f};
    {
        const float m = 0.0f;
        const RtFloat3 diff{base.x * (1.0f - m), base.y * (1.0f - m), base.z * (1.0f - m)};
        const RtFloat3 spec{0.04f, 0.04f, 0.04f};
        const RtFloat3 rec = RecoverBaseColorFromGBuffer(diff, spec, m, false);
        Check(Near(rec.x, base.x) && Near(rec.y, base.y) && Near(rec.z, base.z), "BaseColor recovery dielectric");
    }
    {
        const float m = 0.35f;
        const RtFloat3 diff{base.x * (1.0f - m), base.y * (1.0f - m), base.z * (1.0f - m)};
        const RtFloat3 spec{RtLerp(0.02f, base.x, m), RtLerp(0.02f, base.y, m), RtLerp(0.02f, base.z, m)};
        const RtFloat3 rec = RecoverBaseColorFromGBuffer(diff, spec, m, true);
        Check(Near(rec.x, base.x) && Near(rec.y, base.y) && Near(rec.z, base.z), "BaseColor recovery weapon F0=0.02");
    }
    {
        const float m = 1.0f;
        const RtFloat3 rec = RecoverBaseColorFromGBuffer({0.0f, 0.0f, 0.0f}, base, m, false);
        Check(Near(rec.x, base.x) && Near(rec.y, base.y) && Near(rec.z, base.z), "BaseColor recovery full metal");
    }

    uint32_t parsed = 0u;
    Check(ParseMaterialClass("stone_cobble", parsed) && parsed == RT_MAT_CLASS_STONE_COBBLE, "ParseMaterialClass canonical");
    Check(ParseMaterialClass("cobble", parsed) && parsed == RT_MAT_CLASS_STONE_COBBLE, "ParseMaterialClass alias");
    Check(ParseMaterialClass("weapon", parsed) && parsed == RT_MAT_CLASS_WEAPON_METAL, "ParseMaterialClass weapon alias");
}

void TestPorosityDarkeningAndZeroMetalDarkening() {
    const RtFloat3 metalCol{0.78f, 0.72f, 0.65f};
    const uint32_t nonPorousClasses[] = {
        RT_MAT_CLASS_METAL,
        RT_MAT_CLASS_WEAPON_METAL,
        RT_MAT_CLASS_GLASS,
        RT_MAT_CLASS_SKIN,
        RT_MAT_CLASS_EMISSIVE,
    };
    for (uint32_t cls : nonPorousClasses) {
        const float ep = EffectivePorosity(DefaultClassPorosity(cls), -1.0f, 0.0f, 0.8f);
        Check(Near(ep, 0.0f, 1e-6f), "non-porous class EffectivePorosity == 0");
        const RtFloat3 wet = ApplyPorosityDarkening(metalCol, ep, 1.0f, 1.0f);
        Check(wet.x == metalCol.x && wet.y == metalCol.y && wet.z == metalCol.z, "non-porous class zero darkening");
    }

    // Even if a material is misclassified as concrete, high metallic (>= 0.55) MUST forbid darkening
    const float highMetalPoro = EffectivePorosity(DefaultClassPorosity(RT_MAT_CLASS_CONCRETE), 0.9f, 0.65f, 0.8f);
    Check(Near(highMetalPoro, 0.0f, 1e-6f), "high metallic overrides porosity to 0");
    const RtFloat3 highMetalWet = ApplyPorosityDarkening(metalCol, highMetalPoro, 1.0f, 1.5f);
    Check(highMetalWet.x == metalCol.x && highMetalWet.y == metalCol.y && highMetalWet.z == metalCol.z,
          "high metallic zero darkening invariant");

    // Porous wood / cobble / concrete / asphalt / cloth MUST darken AND enrich saturation
    const RtFloat3 warmWood{0.55f, 0.34f, 0.18f};
    const float woodPoro = EffectivePorosity(DefaultClassPorosity(RT_MAT_CLASS_WOOD), -1.0f, 0.0f, 0.75f);
    Check(woodPoro > 0.65f, "wood effective porosity > 0.65");
    const RtFloat3 wetWood = ApplyPorosityDarkening(warmWood, woodPoro, 1.0f, 1.0f);
    Check(RtLuma(wetWood) < RtLuma(warmWood) * 0.60f, "wet wood significantly darker");
    const float dryChromaRatio = warmWood.x / warmWood.z;
    const float wetChromaRatio = wetWood.x / wetWood.z;
    Check(wetChromaRatio > dryChromaRatio * 1.4f, "porosity power-law deepens chroma saturation");
}

void TestWetCoatAndPuddlePhysics() {
    Check(Near(RT_WATER_F0, 0.0204f, 1e-4f), "water IOR 1.333 F0 == 0.0204");

    float subR = 0.0f, cW = 0.0f, cR = 0.0f;
    EvaluateWetCoat(0.82f, 0.75f, DefaultClassCoatScale(RT_MAT_CLASS_STONE_COBBLE),
                    0.90f, 1.0f, 0.03f, 0.0f, 0.0f, subR, cW, cR);
    Check(cW >= 0.99f, "puddle CoatWeight reaches 1.0");
    Check(cR >= 0.015f && cR <= 0.05f, "puddle CoatRough in [0.015, 0.05]");
    Check(subR >= 0.55f, "porous puddle keeps rough substrate so RtReflections routes 100% pure CoatLobe");

    // Wind gust broadens coat roughness monotonically
    float subRGust = 0.0f, cWGust = 0.0f, cRGust = 0.0f;
    EvaluateWetCoat(0.82f, 0.75f, DefaultClassCoatScale(RT_MAT_CLASS_STONE_COBBLE),
                    0.90f, 1.0f, 0.03f, 0.8f, 0.0f, subRGust, cWGust, cRGust);
    Check(cRGust > cR + 0.05f, "wind gust increases puddle coat roughness");

    // Cloth fabric stays mostly matte (no plastic wet coat)
    float clothSub = 0.0f, clothW = 0.0f, clothR = 0.0f;
    EvaluateWetCoat(0.90f, 0.95f, DefaultClassCoatScale(RT_MAT_CLASS_CLOTH_FABRIC),
                    1.0f, 0.0f, 0.03f, 0.0f, 0.0f, clothSub, clothW, clothR);
    Check(clothW < 0.20f, "wet cloth coatWeight stays subtle (<0.20)");
    Check(Near(DefaultClassAnisotropy(RT_MAT_CLASS_WOOD), 0.45f), "wood default anisotropy == 0.45");
}

void TestBlendMaterialAndUnlitMicroCavity() {
    BlendMaterialMeta meta{};
    meta.layerClasses = {RT_MAT_CLASS_STONE_COBBLE, RT_MAT_CLASS_DIRT_SAND, RT_MAT_CLASS_METAL, 3u};
    meta.layerPorosity = {0.75f, 0.90f, 0.00f, 6.0f};
    meta.layerAnisotropy = {0.00f, 0.00f, 0.20f, 0.0f};
    meta.layerAvgAlbedo0 = {0.35f, 0.34f, 0.32f, 0.75f}; // cobble
    meta.layerAvgAlbedo1 = {0.18f, 0.12f, 0.08f, 0.92f}; // dark dirt
    meta.layerAvgAlbedo2 = {0.80f, 0.80f, 0.82f, 0.25f}; // bright metal

    uint32_t domClass = 0u;
    float poro = 0.0f, aniso = 0.0f;
    // Equal vertex weights sharpened by bright smooth metal G-Buffer pixel -> snaps to layer 2 (metal)
    InterpolateBlendMaterial(meta, 0.34f, 0.33f, 0.33f, {0.79f, 0.81f, 0.82f}, 0.24f, domClass, poro, aniso);
    Check(domClass == RT_MAT_CLASS_METAL, "BlendMaterialMeta sharpens toward metal layer");
    Check(poro < 0.20f && aniso > 0.12f, "BlendMaterialMeta interpolates metal porosity & anisotropy");

    // Dark rough dirt pixel -> snaps to layer 1 (dirt_sand)
    InterpolateBlendMaterial(meta, 0.34f, 0.33f, 0.33f, {0.17f, 0.11f, 0.08f}, 0.90f, domClass, poro, aniso);
    Check(domClass == RT_MAT_CLASS_DIRT_SAND, "BlendMaterialMeta sharpens toward dirt layer");
    Check(poro > 0.75f, "BlendMaterialMeta dirt porosity > 0.75");

    // Lighting-independent unlit micro-cavity fallback when AO == 1.0 or NO_MATERIAL_AO
    const float cavNoAo = ComputeUnlitMicroCavity(1.0f, false, 0.8f, 0.6f, 0.5f, 1.0f);
    Check(cavNoAo > 0.65f, "unlit micro-cavity fallback fires when AO unavailable");
    const float cavFlatAo = ComputeUnlitMicroCavity(0.998f, true, 0.8f, 0.6f, 0.5f, 1.0f);
    Check(Near(cavFlatAo, cavNoAo), "unlit micro-cavity fallback fires when AO >= 0.995");
    const float cavAuthored = ComputeUnlitMicroCavity(0.25f, true, 0.1f, 0.0f, 0.0f, 1.0f);
    Check(cavAuthored >= 0.74f, "authored AO < 0.995 is preserved");
}

void TestFoliageGlassAndVmSmoothing() {
    const RtFloat4 sss = ComputeFoliageSss({0.20f, 0.45f, 0.15f}, 1.0f, 0.85f, -1.0f);
    Check(Near(sss.x, 0.30f) && Near(sss.y, 0.81f) && Near(sss.z, 0.06f) && Near(sss.w, 0.85f),
          "chlorophyll foliage SSS warm tint");

    Check(Near(ComputeSchlickFresnel(1.0f, 0.04f), 0.04f), "Schlick Fresnel at normal incidence");
    Check(Near(ComputeSchlickFresnel(0.0f, 0.04f), 1.00f), "Schlick Fresnel at grazing incidence");

    const float vmStep = SmoothVmRainExposure(0.0f, 1.0f, 0.35f);
    Check(Near(vmStep, 1.0f - std::exp(-1.0f), 1e-4f), "VM exposure 0.35s exponential smoothing");
}

void TestLiveOverrideStateAndDirtyFlags() {
    RtMaterialOverrideState state;
    Check(state.ConsumeDirtyFlags() != 0u, "initial state starts dirty");
    Check(state.PendingDirtyFlags() == 0u, "ConsumeDirtyFlags clears bits");
    Check(!state.HasActiveOverrides(), "fresh default state has zero active artist overrides");

    const uint64_t g0 = state.Generation();
    state.SetWetness(0.0f); // same as default -> no-op
    Check(state.Generation() == g0 && state.PendingDirtyFlags() == 0u, "idempotent setter is no-op");

    state.SetWetness(0.85f);
    const uint32_t wetDirty = state.ConsumeDirtyFlags();
    Check((wetDirty & RT_DIRTY_MAT_OVERRIDE) != 0u &&
          (wetDirty & RT_DIRTY_REFLECTION_RESET) != 0u &&
          (wetDirty & RT_DIRTY_GI_ALBEDO) != 0u,
          "SetWetness triggers MAT_OVERRIDE | REFLECTION_RESET | GI_ALBEDO");

    state.SetWetRoughnessFloor(0.05f);
    const uint32_t roughDirty = state.ConsumeDirtyFlags();
    Check((roughDirty & RT_DIRTY_REFLECTION_RESET) != 0u && (roughDirty & RT_DIRTY_GI_ALBEDO) == 0u,
          "SetWetRoughnessFloor triggers REFLECTION_RESET without GI_ALBEDO");

    state.SetPorosityStrength(1.25f);
    const uint32_t poroDirty = state.ConsumeDirtyFlags();
    Check((poroDirty & RT_DIRTY_GI_ALBEDO) != 0u && (poroDirty & RT_DIRTY_REFLECTION_RESET) == 0u,
          "SetPorosityStrength triggers GI_ALBEDO without REFLECTION_RESET");

    // Per-class scoped dirty diffs
    MaterialOverrideEntry wood = state.GetClassOverride(RT_MAT_CLASS_WOOD);
    wood.albedoTintGain = {1.15f, 0.90f, 0.80f, 1.0f};
    state.SetClassOverride(RT_MAT_CLASS_WOOD, wood);
    Check(state.HasActiveOverrides(), "class edit enables HasActiveOverrides()");
    const uint32_t albedoOnlyDirty = state.ConsumeDirtyFlags();
    Check((albedoOnlyDirty & RT_DIRTY_GI_ALBEDO) != 0u && (albedoOnlyDirty & RT_DIRTY_REFLECTION_RESET) == 0u,
          "class albedo-only edit avoids unnecessary reflection reset");

    wood.roughMetalPorosity.x = 0.65f;
    state.SetClassOverride(RT_MAT_CLASS_WOOD, wood);
    const uint32_t roughOnlyDirty = state.ConsumeDirtyFlags();
    Check((roughOnlyDirty & RT_DIRTY_REFLECTION_RESET) != 0u && (roughOnlyDirty & RT_DIRTY_GI_ALBEDO) == 0u,
          "class roughness-only edit avoids unnecessary GI albedo reset");

    state.ResetClassOverride(RT_MAT_CLASS_WOOD);
    Check(!state.HasActiveOverrides(), "ResetClassOverride restores HasActiveOverrides() == false");
    state.ConsumeDirtyFlags();

    // Per-material viewport pick slots [16..255] + LRU eviction
    MaterialOverrideEntry pick = NeutralMaterialOverrideEntry();
    pick.albedoTintGain = {0.4f, 0.9f, 0.6f, 1.0f};
    for (uint32_t i = 0u; i < RT_PICK_OVERRIDE_MAX_SLOTS; ++i) {
        const uint32_t slot = state.SetMaterialPickOverride(1000u + i, pick);
        Check(slot == RT_PICK_OVERRIDE_FIRST_SLOT + i, "pick slot fills sequentially [16..255]");
    }
    // Touch material 1000 so material 1001 becomes the LRU victim
    state.SetMaterialPickOverride(1000u, pick);
    const uint32_t evictedSlot = state.SetMaterialPickOverride(9999u, pick);
    Check(evictedSlot == RT_PICK_OVERRIDE_FIRST_SLOT + 1u, "LRU evicts oldest untouched pick slot (1001)");
    Check(state.LookupOverrideSlot(1000u) == RT_PICK_OVERRIDE_FIRST_SLOT, "touched pick slot 1000 retained");
    Check(state.LookupOverrideSlot(1001u) == RT_INVALID_INDEX, "evicted pick slot 1001 removed");
    Check(state.LookupOverrideSlot(9999u) == RT_PICK_OVERRIDE_FIRST_SLOT + 1u, "new pick 9999 mapped");

    std::vector<uint32_t> lut;
    state.BuildMaterialSlotLut(10050u, lut);
    Check(lut[1000u] == RT_PICK_OVERRIDE_FIRST_SLOT && lut[1001u] == RT_INVALID_INDEX &&
          lut[9999u] == RT_PICK_OVERRIDE_FIRST_SLOT + 1u,
          "BuildMaterialSlotLut maps active pick slots accurately");

    Check(state.ClearMaterialPickOverride(9999u), "ClearMaterialPickOverride succeeds");
    Check(state.LookupOverrideSlot(9999u) == RT_INVALID_INDEX, "cleared pick returns RT_INVALID_INDEX");
    Check(state.HasActiveOverrides(), "remaining pick overrides keep HasActiveOverrides() == true");
    state.ClearAllMaterialPickOverrides();
    Check(!state.HasActiveOverrides(), "ClearAllMaterialPickOverrides restores HasActiveOverrides() == false");
}

// ============================================================================
// Live DX12 GPU Compute Verification Test
// ============================================================================

D3D12_HEAP_PROPERTIES MakeHeap(D3D12_HEAP_TYPE type) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = type;
    hp.CreationNodeMask = 1;
    hp.VisibleNodeMask = 1;
    return hp;
}

D3D12_RESOURCE_DESC MakeBufDesc(uint64_t bytes) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = bytes;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return d;
}

D3D12_RESOURCE_DESC MakeTexDesc(uint32_t w, uint32_t h, DXGI_FORMAT fmt) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w;
    d.Height = h;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    return d;
}

bool UploadTexture2D(ID3D12Device *dev, ID3D12GraphicsCommandList *cmd,
                     uint32_t w, uint32_t h, DXGI_FORMAT fmt, uint32_t pixelBytes, const void *srcData,
                     ComPtr<ID3D12Resource> &outTex, ComPtr<ID3D12Resource> &outUpload) {
    const auto defHeap = MakeHeap(D3D12_HEAP_TYPE_DEFAULT);
    const auto upHeap = MakeHeap(D3D12_HEAP_TYPE_UPLOAD);
    const auto td = MakeTexDesc(w, h, fmt);
    if (FAILED(dev->CreateCommittedResource(&defHeap, D3D12_HEAP_FLAG_NONE, &td,
                                            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&outTex)))) {
        return false;
    }

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT numRows = 0;
    UINT64 rowBytes = 0, totalBytes = 0;
    dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, &numRows, &rowBytes, &totalBytes);

    const auto ud = MakeBufDesc(totalBytes);
    if (FAILED(dev->CreateCommittedResource(&upHeap, D3D12_HEAP_FLAG_NONE, &ud,
                                            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&outUpload)))) {
        return false;
    }

    uint8_t *mapped = nullptr;
    const D3D12_RANGE zeroRead{0, 0};
    if (FAILED(outUpload->Map(0, &zeroRead, reinterpret_cast<void **>(&mapped)))) return false;
    const auto *src = static_cast<const uint8_t *>(srcData);
    for (uint32_t y = 0; y < h; ++y) {
        std::memcpy(mapped + fp.Offset + y * fp.Footprint.RowPitch, src + y * w * pixelBytes, w * pixelBytes);
    }
    outUpload->Unmap(0, nullptr);

    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
    dstLoc.pResource = outTex.Get();
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dstLoc.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
    srcLoc.pResource = outUpload.Get();
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    srcLoc.PlacedFootprint = fp;

    cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = outTex.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    cmd->ResourceBarrier(1, &b);
    return true;
}

bool QueueReadback(ID3D12Device *dev, ID3D12GraphicsCommandList *cmd, ID3D12Resource *tex,
                   ComPtr<ID3D12Resource> &outRb, D3D12_PLACED_SUBRESOURCE_FOOTPRINT &outFp) {
    const auto td = tex->GetDesc();
    UINT numRows = 0;
    UINT64 rowBytes = 0, totalBytes = 0;
    dev->GetCopyableFootprints(&td, 0, 1, 0, &outFp, &numRows, &rowBytes, &totalBytes);

    const auto rbHeap = MakeHeap(D3D12_HEAP_TYPE_READBACK);
    const auto rd = MakeBufDesc(totalBytes);
    if (FAILED(dev->CreateCommittedResource(&rbHeap, D3D12_HEAP_FLAG_NONE, &rd,
                                            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&outRb)))) {
        return false;
    }

    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = tex;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    cmd->ResourceBarrier(1, &b);

    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
    dstLoc.pResource = outRb.Get();
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dstLoc.PlacedFootprint = outFp;

    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
    srcLoc.pResource = tex;
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    srcLoc.SubresourceIndex = 0;

    cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    cmd->ResourceBarrier(1, &b);
    return true;
}

RtFloat4 ReadHalf4Pixel(ID3D12Resource *rb, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT &fp, uint32_t x, uint32_t y) {
    uint8_t *ptr = nullptr;
    Check(SUCCEEDED(rb->Map(0, nullptr, reinterpret_cast<void **>(&ptr))), "Map RGBA16F readback");
    Half4 h{};
    std::memcpy(&h, ptr + fp.Offset + y * fp.Footprint.RowPitch + x * sizeof(Half4), sizeof(Half4));
    rb->Unmap(0, nullptr);
    return UnpackHalf4(h);
}

uint32_t ReadUintPixel(ID3D12Resource *rb, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT &fp, uint32_t x, uint32_t y) {
    uint8_t *ptr = nullptr;
    Check(SUCCEEDED(rb->Map(0, nullptr, reinterpret_cast<void **>(&ptr))), "Map R32_UINT readback");
    uint32_t v = 0u;
    std::memcpy(&v, ptr + fp.Offset + y * fp.Footprint.RowPitch + x * sizeof(uint32_t), sizeof(uint32_t));
    rb->Unmap(0, nullptr);
    return v;
}

void RunGpuComputeTests(const std::string &csPath, const std::string &vmCsPath) {
    std::vector<uint8_t> csBytes, vmBytes;
    if (!LoadBinaryFile(csPath, csBytes) || !LoadBinaryFile(vmCsPath, vmBytes)) {
        std::cout << "SKIP GPU test: DXIL bytecode not found (" << csPath << ")\n";
        return;
    }

    // Enable D3D12 Debug Layer when installed so any resource barrier or descriptor hazard is caught.
    ComPtr<ID3D12Debug> d3dDebug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&d3dDebug)))) {
        d3dDebug->EnableDebugLayer();
    }

    ComPtr<IDXGIFactory6> factory;
    Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "CreateDXGIFactory1");

    ComPtr<ID3D12Device5> dev;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> cand;
        if (factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                IID_PPV_ARGS(&cand)) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        ComPtr<ID3D12Device5> testDev;
        D3D12_FEATURE_DATA_D3D12_OPTIONS5 caps{};
        if (SUCCEEDED(D3D12CreateDevice(cand.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&testDev))) &&
            SUCCEEDED(testDev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &caps, sizeof(caps))) &&
            caps.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1) {
            dev = testDev;
            break;
        }
    }
    if (!dev) {
        std::cout << "SKIP GPU test: no DXR 1.1 hardware adapter\n";
        return;
    }

    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    Check(SUCCEEDED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))), "CreateCommandQueue");

    ComPtr<ID3D12CommandAllocator> alloc;
    Check(SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))),
          "CreateCommandAllocator");

    ComPtr<ID3D12GraphicsCommandList4> cmd;
    Check(SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr,
                                           IID_PPV_ARGS(&cmd))),
          "CreateCommandList");

    ComPtr<ID3D12Fence> fence;
    Check(SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))), "CreateFence");
    HANDLE fenceEvt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Check(fenceEvt != nullptr, "CreateEvent");
    uint64_t fenceVal = 0;

    auto SubmitAndWait = [&]() {
        Check(SUCCEEDED(cmd->Close()), "cmd->Close");
        ID3D12CommandList *lists[] = {cmd.Get()};
        queue->ExecuteCommandLists(1, lists);
        ++fenceVal;
        Check(SUCCEEDED(queue->Signal(fence.Get(), fenceVal)), "queue->Signal");
        if (fence->GetCompletedValue() < fenceVal) {
            Check(SUCCEEDED(fence->SetEventOnCompletion(fenceVal, fenceEvt)), "SetEventOnCompletion");
            WaitForSingleObject(fenceEvt, INFINITE);
        }
        Check(SUCCEEDED(alloc->Reset()), "alloc->Reset");
        Check(SUCCEEDED(cmd->Reset(alloc.Get(), nullptr)), "cmd->Reset");
    };

    constexpr uint32_t W = 16u, H = 16u;
    RtMaterialOverridePass pass;
    Check(pass.Initialize(dev.Get(), csBytes.data(), csBytes.size(), vmBytes.data(), vmBytes.size()),
          "RtMaterialOverridePass::Initialize");
    Check(pass.ResizeOutputs(W, H), "RtMaterialOverridePass::ResizeOutputs");

    // Build synthetic 16x16 unlit G-Buffer exercising every branch of MaterialOverrideCS:
    //   y=0..1:  Sky (reversed-Z rawDepth = 0.0)
    //   y=2..5:  Wet cobble floor (rawAo=1.0, NO_MATERIAL_AO) with dark mortar groove at x=8 + inward normal tilt
    //   y=6..7:  Wet wood planks (porosity darkening + clearcoat + 0.45 anisotropy)
    //   y=8..9:  Wet bare metal (metallic=1.0 -> ZERO albedo darkening + glossy water clearcoat!)
    //   y=10..11: Viewmodel weapon steel (depth=0.05 in [0,0.1] -> ZERO puddles + VM isolation!)
    //   y=12..13: Architectural glass (low roughness, Fresnel F0, transmittance)
    //   y=14..15: Backlit tree foliage (chlorophyll warm SSS, zero puddles)
    std::vector<Half4> diffAo(W * H), normRough(W * H), specMetal(W * H);
    std::vector<uint32_t> matMeta(W * H, 0u);
    std::vector<float> depth(W * H, 0.5f);

    const uint32_t upNg = RtPackOctNormal8x2O4({0.0f, 0.0f, 1.0f});
    // CS2 EmitGeoNormalAndMetaO4 computes cross(ddx_fine(P), ddy_fine(P)) = (0, 0, -1) on floors (+Y screen down)!
    const uint32_t cs2FlippedFloorNg = RtPackOctNormal8x2O4({0.0f, 0.0f, -1.0f});
    const uint32_t pitchedRoofNg = RtPackOctNormal8x2O4({0.0f, -0.391f, 0.920f}); // ~23 deg pitched terracotta roof
    const uint32_t fwdNg = RtPackOctNormal8x2O4({0.0f, -1.0f, 0.0f});

    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            const uint32_t idx = y * W + x;
            if (y < 2u) {
                // Sky: row 0 = cleared 0.0, row 1 = CS2 reversed-Z far plane 0.05 (normD == 0.0)
                diffAo[idx] = PackHalf4(0.1f, 0.2f, 0.4f, 1.0f);
                normRough[idx] = PackHalf4(0.0f, 0.0f, 1.0f, 1.0f);
                specMetal[idx] = PackHalf4(0.0f, 0.0f, 0.0f, 0.0f);
                matMeta[idx] = upNg;
                depth[idx] = (y == 0u) ? 0.0f : 0.05f;
            } else if (y < 6u) {
                // Wet cobble with dark rough mortar crevice at x=8 and opposing inward normal tilts at x=7,9
                const bool mortar = (x == 8u);
                const float lum = mortar ? 0.14f : 0.48f;
                const float rgh = mortar ? 0.92f : 0.68f;
                float nx = 0.0f, nz = 1.0f;
                if (x == 7u) { nx = 0.48f; nz = 0.877f; }
                if (x == 9u) { nx = -0.48f; nz = 0.877f; }
                diffAo[idx] = PackHalf4(lum, lum * 0.96f, lum * 0.90f, 1.0f);
                normRough[idx] = PackHalf4(nx, 0.0f, nz, rgh);
                specMetal[idx] = PackHalf4(0.04f, 0.04f, 0.04f, 0.0f);
                // Pack CS2's exact flipped (0,0,-1) screen-space ddx/ddy floor N_g on cobbles to prove orientation fix!
                matMeta[idx] = cs2FlippedFloorNg | RT_MAT_CLASS_STONE_COBBLE | RT_GBUF_FLAG_NO_MATERIAL_AO;
                depth[idx] = 0.525f; // normD = (0.525 - 0.05) / 0.95 = 0.50 -> world z = 0
            } else if (y < 8u) {
                // Wet dirt/soil open-sky regression (x < 2, y==7) + wet wooden deck planks (2..13) + 23-deg pitched roof (x>=14, y==7)
                if (y == 7u && x >= 14u) {
                    diffAo[idx] = PackHalf4(0.45f, 0.24f, 0.14f, 0.95f);
                    normRough[idx] = PackHalf4(0.0f, -0.391f, 0.920f, 0.72f);
                    specMetal[idx] = PackHalf4(0.04f, 0.04f, 0.04f, 0.0f);
                    matMeta[idx] = pitchedRoofNg | RT_MAT_CLASS_STONE_COBBLE;
                    depth[idx] = 0.525f;
                } else if (y == 7u && x < 2u) {
                    // Wet porous dirt/soil in open courtyard (x=0..1 -> worldX=-7.5..-6.5, open sky in Pass 3!)
                    diffAo[idx] = PackHalf4(0.16f, 0.14f, 0.12f, 0.95f);
                    normRough[idx] = PackHalf4(0.0f, 0.0f, 1.0f, 0.90f);
                    specMetal[idx] = PackHalf4(0.04f, 0.04f, 0.04f, 0.0f);
                    matMeta[idx] = upNg | RT_MAT_CLASS_DIRT_SAND;
                    depth[idx] = 0.525f;
                } else {
                    diffAo[idx] = PackHalf4(0.55f, 0.34f, 0.18f, 0.90f);
                    normRough[idx] = PackHalf4(0.0f, 0.0f, 1.0f, 0.72f);
                    specMetal[idx] = PackHalf4(0.04f, 0.04f, 0.04f, 0.0f);
                    matMeta[idx] = upNg | RT_MAT_CLASS_WOOD;
                    depth[idx] = 0.525f;
                }
            } else if (y < 10u) {
                // Wet bare metal (x < 12) + matte/rusted painted steel regression (x >= 12, y == 9, #324/#337)
                if (y == 9u && x >= 12u) {
                    diffAo[idx] = PackHalf4(0.30f, 0.22f, 0.18f, 0.95f);
                    normRough[idx] = PackHalf4(0.0f, -1.0f, 0.0f, 0.72f);
                    specMetal[idx] = PackHalf4(0.05f, 0.05f, 0.05f, 0.15f);
                    matMeta[idx] = fwdNg | RT_MAT_CLASS_METAL;
                    depth[idx] = 0.525f;
                } else {
                    diffAo[idx] = PackHalf4(0.0f, 0.0f, 0.0f, 1.0f);
                    normRough[idx] = PackHalf4(0.0f, 0.0f, 1.0f, 0.45f);
                    specMetal[idx] = PackHalf4(0.76f, 0.72f, 0.66f, 1.0f);
                    matMeta[idx] = upNg | RT_MAT_CLASS_METAL;
                    depth[idx] = 0.525f;
                }
            } else if (y < 12u) {
                // Viewmodel weapon steel (x < 12) + first-person woven cloth sleeve regression pixels (x >= 12)
                // in [0, 0.1] depth range with rawD=0.03 < world minDepth=0.05!
                if (x >= 12u && y == 10u) {
                    // Regression test (#247 P1 #2): wet first-person cloth sleeve MUST stay matte fabric
                    // (ZERO glossy wet-PVC clearcoat, outSubRough >= 0.70, outSpecF0 <= 0.05, gentle wet darkening)
                    diffAo[idx] = PackHalf4(0.08f, 0.09f, 0.14f, 0.95f);
                    normRough[idx] = PackHalf4(0.0f, 0.0f, 1.0f, 0.62f);
                    specMetal[idx] = PackHalf4(0.09f, 0.09f, 0.09f, 0.0f);
                    matMeta[idx] = upNg | ((x >= 14u) ? RT_MAT_CLASS_DEFAULT : RT_MAT_CLASS_CLOTH_FABRIC)
                                 | RT_GBUF_FLAG_VIEWMODEL | RT_GBUF_FLAG_DYNAMIC_ACTOR;
                    depth[idx] = 0.03f;
                } else if (x >= 12u && y == 11u) {
                    // Regression test (#257/#258): false-metallic sheen sleeve sweeping rough=[0.38, 0.45, 0.52, 0.62]
                    // MUST NEVER flip discontinuously into isVmWeapon chrome OR 54x black-ink navy crush!
                    static constexpr float kSweepR[4] = {0.38f, 0.45f, 0.52f, 0.62f};
                    diffAo[idx] = PackHalf4(0.025f, 0.035f, 0.055f, 0.95f);
                    normRough[idx] = PackHalf4(0.0f, 0.0f, 1.0f, kSweepR[x - 12u]);
                    specMetal[idx] = PackHalf4(0.35f, 0.35f, 0.35f, 0.80f);
                    matMeta[idx] = upNg | RT_MAT_CLASS_CLOTH_FABRIC | RT_GBUF_FLAG_VIEWMODEL | RT_GBUF_FLAG_DYNAMIC_ACTOR;
                    depth[idx] = 0.03f;
                } else {
                    diffAo[idx] = PackHalf4(0.0f, 0.0f, 0.0f, 1.0f);
                    normRough[idx] = PackHalf4(0.0f, 0.0f, 1.0f, 0.35f);
                    specMetal[idx] = PackHalf4(0.68f, 0.68f, 0.70f, 1.0f);
                    matMeta[idx] = upNg | RT_MAT_CLASS_WEAPON_METAL | RT_GBUF_FLAG_VIEWMODEL | RT_GBUF_FLAG_WEAPON_F0_02;
                    depth[idx] = 0.03f;
                }
            } else if (y < 14u) {
                // Clean translucent glass (x < 8), frosted/dirty translucent glass (x=8..9, #324),
                // opaque parallax window WITHOUT GLASS_PROXY (x=10..11, #335), and CT cloth-sheen (x >= 12)!
                if (x >= 12u) {
                    // Regression test for #194: dark navy CT jumpsuit with bright CS2 cloth sheen o3.rgb = 0.42
                    // (x=12..13: M=0.0 dielectric sheen; x=14..15: M=0.79 false metallic from SolveMetallicExact!)
                    // BOTH MUST stay deep navy blue in outDiffuse & low dielectric F0 (NEVER pale silver-grey!)
                    diffAo[idx] = PackHalf4(0.02f, 0.04f, 0.10f, 0.95f);
                    normRough[idx] = PackHalf4(0.0f, -1.0f, 0.0f, 0.78f);
                    specMetal[idx] = PackHalf4(0.42f, 0.42f, 0.42f, (x >= 14u) ? 0.79f : 0.0f);
                    matMeta[idx] = fwdNg | RT_MAT_CLASS_SKIN | RT_GBUF_FLAG_DYNAMIC_ACTOR | RT_GBUF_FLAG_SKINNED;
                    depth[idx] = 0.525f;
                } else if (x >= 10u) {
                    // Opaque StaticOpaque parallax window misclassified as RT_MAT_CLASS_GLASS (NO GLASS_PROXY!):
                    // MUST NOT get 0.16x black crush or forced 0.022 mirror static (#335/#337)!
                    diffAo[idx] = PackHalf4(0.40f, 0.42f, 0.38f, 0.95f);
                    normRough[idx] = PackHalf4(0.0f, -1.0f, 0.0f, 0.58f);
                    specMetal[idx] = PackHalf4(0.04f, 0.04f, 0.04f, 0.0f);
                    matMeta[idx] = fwdNg | RT_MAT_CLASS_GLASS;
                    depth[idx] = 0.525f;
                } else if (x >= 8u) {
                    // Dirty/frosted genuine translucent glass (rawRough=0.65, camera-facing Ng=(0,+1,0) vs tilted Ns):
                    // MUST preserve dirty roughness in [0.16, 0.24] & flatten paneNormal toward Ng (0.08 blend)!
                    const uint32_t camFacingNg = RtPackOctNormal8x2O4({0.0f, 1.0f, 0.0f});
                    diffAo[idx] = PackHalf4(0.24f, 0.28f, 0.30f, 1.0f);
                    normRough[idx] = PackHalf4(0.50f, 0.866f, 0.0f, 0.65f);
                    specMetal[idx] = PackHalf4(0.04f, 0.04f, 0.04f, 0.0f);
                    matMeta[idx] = camFacingNg | RT_MAT_CLASS_GLASS | RT_GBUF_FLAG_GLASS_PROXY;
                    depth[idx] = 0.525f;
                } else {
                    diffAo[idx] = PackHalf4(0.18f, 0.24f, 0.26f, 1.0f);
                    normRough[idx] = PackHalf4(0.0f, -1.0f, 0.0f, 0.12f);
                    specMetal[idx] = PackHalf4(0.04f, 0.04f, 0.04f, 0.0f);
                    matMeta[idx] = fwdNg | RT_MAT_CLASS_GLASS | RT_GBUF_FLAG_GLASS_PROXY;
                    depth[idx] = 0.525f;
                }
            } else {
                // Backlit tree foliage leaf
                diffAo[idx] = PackHalf4(0.20f, 0.45f, 0.12f, 1.0f);
                normRough[idx] = PackHalf4(0.0f, 0.0f, 1.0f, 0.65f);
                specMetal[idx] = PackHalf4(0.04f, 0.04f, 0.04f, 0.0f);
                matMeta[idx] = upNg | RT_MAT_CLASS_FOLIAGE_LEAF | RT_GBUF_FLAG_FOLIAGE;
                depth[idx] = 0.525f;
            }
        }
    }

    ComPtr<ID3D12Resource> texDiff, upDiff, texNorm, upNorm, texSpec, upSpec, texMeta, upMeta, texDepth, upDepth;
    Check(UploadTexture2D(dev.Get(), cmd.Get(), W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, sizeof(Half4),
                          diffAo.data(), texDiff, upDiff),
          "Upload inDiffuseAO");
    Check(UploadTexture2D(dev.Get(), cmd.Get(), W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, sizeof(Half4),
                          normRough.data(), texNorm, upNorm),
          "Upload inNormalRough");
    Check(UploadTexture2D(dev.Get(), cmd.Get(), W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, sizeof(Half4),
                          specMetal.data(), texSpec, upSpec),
          "Upload inSpecF0Metal");
    Check(UploadTexture2D(dev.Get(), cmd.Get(), W, H, DXGI_FORMAT_R32_UINT, sizeof(uint32_t),
                          matMeta.data(), texMeta, upMeta),
          "Upload inMatMetaNg");
    Check(UploadTexture2D(dev.Get(), cmd.Get(), W, H, DXGI_FORMAT_R32_FLOAT, sizeof(float),
                          depth.data(), texDepth, upDepth),
          "Upload inDepth");

    // FrameParams CB: close-up 16x16 Hammer-unit patch at z=0 (~0.75 unit/px realistic 1080p cobble footprint)
    RtLightingFrameParams frame{};
    frame.invViewProj.m[0][0] = 8.0f;
    frame.invViewProj.m[1][1] = 8.0f;
    frame.invViewProj.m[2][2] = -40.0f;
    frame.invViewProj.m[2][3] = 20.0f;
    frame.invViewProj.m[3][3] = 1.0f;
    frame.vmInvViewProj = frame.invViewProj;
    frame.cameraPosAndTime = {0.0f, 0.0f, 24.0f, 2.5f};
    frame.prevCameraPosAndDt = {0.0f, 0.0f, 24.0f, 0.016f};
    frame.cameraForwardAndFov = {0.0f, 1.0f, 0.0f, 0.25f};
    frame.depthParams = {0.05f, 0.95f, 1.0f, 0.1f}; // CS2 exact reversed-Z [0.05, 1.0] world, [0, 0.1] VM
    frame.renderDims = {W, H, 1u, 0u};
    frame.modeAndFlags = {0u, 0u, RT_DIRTY_CAMERA_CUT, 0u};

    const auto upHeap = MakeHeap(D3D12_HEAP_TYPE_UPLOAD);
    const auto frameCbDesc = MakeBufDesc((sizeof(RtLightingFrameParams) + 255u) & ~255u);
    ComPtr<ID3D12Resource> frameCb;
    Check(SUCCEEDED(dev->CreateCommittedResource(&upHeap, D3D12_HEAP_FLAG_NONE, &frameCbDesc,
                                                 D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                 IID_PPV_ARGS(&frameCb))),
          "Create frameCb");
    void *frameMapped = nullptr;
    const D3D12_RANGE zeroRead{0, 0};
    Check(SUCCEEDED(frameCb->Map(0, &zeroRead, &frameMapped)), "Map frameCb");
    std::memcpy(frameMapped, &frame, sizeof(frame));
    frameCb->Unmap(0, nullptr);

    // Dispatch 1: Heavy rain & puddles (wetness=0.95, puddleCoverage=0.95)
    RtMaterialOverrideState state;
    state.SetWetness(0.95f);
    state.SetPuddleCoverage(0.95f);
    state.SetPuddleCavityBias(0.45f);
    state.SetWetRoughnessFloor(0.03f);
    state.SetGlassParams(0.055f, 0.0f, 0.0f);
    state.SetFoliageParams(0.80f, 5.0f);

    MaterialOverrideAuxCB aux{};
    aux.flagsAndCounts.x = RT_MAT_AUX_HAS_VM_PROBE_BUF | RT_MAT_AUX_IS_RAINING;

    Check(pass.UploadState(cmd.Get(), 0u, state, aux, 16u), "UploadState pass 1");

    RtMaterialOverrideInputs inputs{};
    inputs.frameCbVa = frameCb->GetGPUVirtualAddress();
    inputs.inDiffuseAO = texDiff.Get();
    inputs.inNormalRough = texNorm.Get();
    inputs.inSpecF0Metal = texSpec.Get();
    inputs.inMatMetaNg = texMeta.Get();
    inputs.inDepth = texDepth.Get();
    inputs.width = W;
    inputs.height = H;
    inputs.frameSlot = 0u;

    // Exercise VmExposureProbeCS AND MaterialOverrideCS in the same command list!
    Check(pass.DispatchVmExposureProbe(cmd.Get(), inputs), "DispatchVmExposureProbe pass 1");
    Check(pass.Dispatch(cmd.Get(), inputs, pass.OwnedOutputs()), "Dispatch MaterialOverrideCS pass 1");

    const RtMaterialOverrideOutputs outs = pass.OwnedOutputs();
    ComPtr<ID3D12Resource> rbDiff, rbNorm, rbSpec, rbCoatNW, rbCoatRFA, rbSss, rbRes;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fpDiff{}, fpNorm{}, fpSpec{}, fpCoatNW{}, fpCoatRFA{}, fpSss{}, fpRes{};
    Check(QueueReadback(dev.Get(), cmd.Get(), outs.outDiffuseAO, rbDiff, fpDiff), "Readback u0");
    Check(QueueReadback(dev.Get(), cmd.Get(), outs.outNormalRough, rbNorm, fpNorm), "Readback u1");
    Check(QueueReadback(dev.Get(), cmd.Get(), outs.outSpecF0Metal, rbSpec, fpSpec), "Readback u2");
    Check(QueueReadback(dev.Get(), cmd.Get(), outs.outCoatNormalWeight, rbCoatNW, fpCoatNW), "Readback u3");
    Check(QueueReadback(dev.Get(), cmd.Get(), outs.outCoatRoughF0Aniso, rbCoatRFA, fpCoatRFA), "Readback u4");
    Check(QueueReadback(dev.Get(), cmd.Get(), outs.outSssTrans, rbSss, fpSss), "Readback u5");
    Check(QueueReadback(dev.Get(), cmd.Get(), outs.outResolvedMat, rbRes, fpRes), "Readback u6");

    SubmitAndWait();

    // 1. Sky pixels: cleared (4, 0) AND CS2 reversed-Z far plane 0.05 (4, 1) passed through untouched
    {
        const RtFloat4 cNW0 = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 4, 0);
        const uint32_t res0 = ReadUintPixel(rbRes.Get(), fpRes, 4, 0);
        const RtFloat4 cNW1 = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 4, 1);
        const uint32_t res1 = ReadUintPixel(rbRes.Get(), fpRes, 4, 1);
        Check(Near(cNW0.w, 0.0f, 1e-3f) && res0 == 0xFFFFu, "GPU sky early-out (rawD=0.0)");
        Check(Near(cNW1.w, 0.0f, 1e-3f) && res1 == 0xFFFFu, "GPU sky early-out (CS2 far plane rawD=0.05)");
    }

    // 2. Cobble mortar groove (8, 3) vs cobble crown (4, 3): 5x5 LDS unlit micro-cavity + CS2 flipped N_g puddle test!
    {
        const RtFloat4 mortarDiff = ReadHalf4Pixel(rbDiff.Get(), fpDiff, 8, 3);
        const RtFloat4 crownDiff = ReadHalf4Pixel(rbDiff.Get(), fpDiff, 4, 3);
        const RtFloat4 crownCoatNW = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 4, 3);
        const RtFloat4 crownCoatRFA = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, 4, 3);
        Check(mortarDiff.w < crownDiff.w - 0.08f, "GPU 5x5 LDS unlit micro-cavity detects dark cobble mortar when AO=1.0");
        Check(crownDiff.x < 0.35f, "GPU wet cobble darkened by porosity");
        float maxPuddle = 0.0f;
        float puddleCoatW = 0.0f, puddleCoatR = 1.0f, puddleNz = 0.0f;
        for (uint32_t px = 0; px < W; ++px) {
            const RtFloat4 rfa = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, px, 3);
            const RtFloat4 nw  = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, px, 3);
            if (rfa.w > maxPuddle) { maxPuddle = rfa.w; puddleCoatW = nw.w; puddleCoatR = rfa.x; puddleNz = nw.z; }
        }
        std::cout << "  [CS2 flipped N_g cobble row3] crown(4,3) puddle=" << crownCoatRFA.w
                  << " coatW=" << crownCoatNW.w << " coatR=" << crownCoatRFA.x << " Nz=" << crownCoatNW.z
                  << " | rowMax puddle=" << maxPuddle << " coatW=" << puddleCoatW << " coatR=" << puddleCoatR << " Nz=" << puddleNz << "\n";
        Check(maxPuddle > 0.50f && puddleCoatW > 0.90f && puddleCoatR <= 0.05f && puddleNz > 0.90f,
              "GPU CS2 flipped (0,0,-1) floor N_g oriented to +Z -> active flat mirror puddles (puddleMask>0.5, N_coat=+Z)!");
    }

    // 3. Wet wood plank (4, 6): porosity darkened, pure CoatLobe mirror puddle routing (subRough >= 0.55), wood anisotropy 0.45
    {
        const RtFloat4 woodDiff = ReadHalf4Pixel(rbDiff.Get(), fpDiff, 4, 6);
        const RtFloat4 woodNorm = ReadHalf4Pixel(rbNorm.Get(), fpNorm, 4, 6);
        const RtFloat4 woodCoatNW = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 4, 6);
        const RtFloat4 woodCoatRFA = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, 4, 6);
        Check(woodDiff.x < 0.36f && woodDiff.z < 0.09f, "GPU wet wood darkened with deeper chroma");
        Check(woodNorm.w >= 0.55f, "GPU wet wood keeps rough substrate (>=0.55) for pure CoatLobe RT reflections");
        Check(woodCoatNW.w > 0.70f, "GPU wet wood acquires strong clearcoat");
        Check(woodCoatRFA.y >= RT_WATER_F0 - 0.002f && woodCoatRFA.y <= 0.058f, "GPU wet wood CoatF0 in [0.0204, 0.055]");
        Check(Near(woodCoatRFA.z, 0.45f, 0.01f), "GPU wood anisotropy == 0.45");

        // Regression test (#244 P2): 23-deg pitched terracotta roof MUST NOT pool standing puddles (puddleMask == 0)!
        const RtFloat4 roofCoatRFA = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, 14, 7);
        Check(Near(roofCoatRFA.w, 0.0f, 1e-3f), "GPU 23-deg pitched terracotta roof has zero standing puddles");
    }

    // 4. Wet bare metal (4, 8): ZERO metal albedo darkening + glossy water clearcoat!
    {
        const RtFloat4 metalSpec = ReadHalf4Pixel(rbSpec.Get(), fpSpec, 4, 8);
        const RtFloat4 metalCoatNW = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 4, 8);
        const RtFloat4 metalCoatRFA = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, 4, 8);
        Check(Near(metalSpec.x, 0.76f, 0.006f) && Near(metalSpec.y, 0.72f, 0.006f) &&
              Near(metalSpec.z, 0.66f, 0.006f) && Near(metalSpec.w, 1.0f, 0.005f),
              "GPU wet metal ZERO albedo darkening invariant");
        Check(metalCoatNW.w > 0.70f && metalCoatRFA.y >= RT_WATER_F0 - 0.002f && metalCoatRFA.y <= 0.058f,
              "GPU wet metal still gets glossy water clearcoat");
    }

    // 5. Viewmodel weapon steel (4, 10) + first-person woven cloth sleeve regression (12 & 14, 10)
    {
        const RtFloat4 vmSpec = ReadHalf4Pixel(rbSpec.Get(), fpSpec, 4, 10);
        const RtFloat4 vmCoatNW = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 4, 10);
        const RtFloat4 vmCoatRFA = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, 4, 10);
        Check(Near(vmCoatRFA.w, 0.0f, 1e-3f), "GPU viewmodel strictly isolated: puddleMask == 0");
        Check(Near(vmSpec.x, 0.68f, 0.006f) && Near(vmSpec.z, 0.70f, 0.006f),
              "GPU viewmodel weapon metal zero darkening");
        Check(vmCoatNW.w > 0.50f && vmCoatRFA.x <= 0.12f,
              "GPU viewmodel weapon receives wet sheen from VmExposureProbeCS");

        for (uint32_t sx : {12u, 14u}) {
            const RtFloat4 slDiff = ReadHalf4Pixel(rbDiff.Get(), fpDiff, sx, 10);
            const RtFloat4 slNorm = ReadHalf4Pixel(rbNorm.Get(), fpNorm, sx, 10);
            const RtFloat4 slSpec = ReadHalf4Pixel(rbSpec.Get(), fpSpec, sx, 10);
            const RtFloat4 slCoatNW = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, sx, 10);
            const RtFloat4 slCoatRFA = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, sx, 10);
            Check(Near(slCoatNW.w, 0.0f, 1e-3f) && Near(slCoatRFA.w, 0.0f, 1e-3f),
                  "GPU viewmodel cloth sleeve has ZERO glossy wet-PVC clearcoat & ZERO puddles");
            Check(slNorm.w >= 0.70f && slSpec.x <= 0.05f,
                  "GPU viewmodel cloth sleeve stays matte fabric with clamped dielectric F0");
            Check(slDiff.z < 0.11f && slDiff.z > 0.06f,
                  "GPU viewmodel wet cloth sleeve darkens gently without black-ink crush");
        }

        // Continuity regression (#257/#258): dark navy cloth sleeve with false sheen metallic sweeping rough 0.38..0.62
        float prevSubR = 0.0f;
        float prevDiffB = 0.0f;
        for (uint32_t sx = 12u; sx < 16u; ++sx) {
            const RtFloat4 swDiff = ReadHalf4Pixel(rbDiff.Get(), fpDiff, sx, 11);
            const RtFloat4 swNorm = ReadHalf4Pixel(rbNorm.Get(), fpNorm, sx, 11);
            const RtFloat4 swCoatNW = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, sx, 11);
            const RtFloat4 swCoatRFA = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, sx, 11);
            Check(swCoatNW.w < 0.25f && swCoatRFA.x >= 0.40f && Near(swCoatRFA.w, 0.0f, 1e-3f),
                  "GPU viewmodel CLOTH_FABRIC NEVER promoted to glossy isVmWeapon steel!");
            Check(swDiff.z >= 0.020f && swDiff.z > swDiff.x * 1.8f,
                  "GPU dark navy viewmodel sleeve retains rich blue chroma (no 54x black-ink crush!)");
            if (sx > 12u) {
                Check(swNorm.w >= prevSubR - 0.01f, "GPU sleeve roughness transitions monotonically across fold contour");
                Check(std::fabs(swDiff.z - prevDiffB) < 0.015f, "GPU sleeve diffuse has zero binary crease cliff");
            }
            prevSubR = swNorm.w;
            prevDiffB = swDiff.z;
        }
    }

    // 6. Architectural glass (4, 12), dirty/frosted glass (8, 12), opaque parallax window (10, 12),
    //    matte/rusted steel (12, 9), and SAS CT dynamic actor cloth-sheen regression (12 & 14, 12)
    {
        const RtFloat4 glassNorm = ReadHalf4Pixel(rbNorm.Get(), fpNorm, 4, 12);
        const RtFloat4 glassCoatNW = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 4, 12);
        const RtFloat4 glassCoatRFA = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, 4, 12);
        const RtFloat4 glassSss = ReadHalf4Pixel(rbSss.Get(), fpSss, 4, 12);
        Check(glassNorm.w >= 0.55f && glassCoatRFA.x <= 0.03f && glassCoatNW.w >= 0.99f,
              "GPU glass uses pure single-lobe CoatLobe mirror routing (subRough>=0.55, coatRough<=0.03, coatWeight=1)");
        Check(Near(glassCoatRFA.y, 0.055f, 0.003f), "GPU glass live F0 override");
        Check(Near(glassSss.w, 0.28f, 0.01f), "GPU glass transmittance packed into u5.a");

        // Dirty/frosted translucent glass (#324/#337): preserves dirty roughness 0.022..0.24 & flat 0.08 paneNormal!
        const RtFloat4 dirtyGlassNW  = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 8, 12);
        const RtFloat4 dirtyGlassRFA = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, 8, 12);
        Check(dirtyGlassNW.w >= 0.99f && dirtyGlassRFA.x >= 0.16f && dirtyGlassRFA.x <= 0.245f,
              "GPU frosted translucent glass preserves dirty roughness in [0.16, 0.24] (never clobbered to 0.022!)");
        Check(std::fabs(dirtyGlassNW.x) < 0.06f && dirtyGlassNW.y > 0.99f,
              "GPU frosted glass flattens paneNormal strongly toward worldNg (0.08 blend)");

        // Opaque parallax window without GLASS_PROXY (#335/#337): NEVER 0.16x black-crushed or forced 0.022 mirror!
        const RtFloat4 opaqueWinDiff = ReadHalf4Pixel(rbDiff.Get(), fpDiff, 10, 12);
        const RtFloat4 opaqueWinRFA  = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, 10, 12);
        Check(opaqueWinDiff.x >= 0.36f && opaqueWinDiff.y >= 0.38f,
              "GPU opaque parallax window preserves full unlit diffuse (ZERO 0.16x black crush!)");
        Check(opaqueWinRFA.y < 0.05f,
              "GPU opaque parallax window never trips IsGlassSurface mirror F0 (>0.056)");

        // Matte/rusted painted steel (#324/#337): even when soaking wet, keeps rough substrate (>=0.55) under coat!
        const RtFloat4 rustedNorm = ReadHalf4Pixel(rbNorm.Get(), fpNorm, 12, 9);
        Check(rustedNorm.w >= 0.55f, "GPU wet matte/rusted steel keeps rough substrate (>=0.55, never halved to 0.34!)");

        for (uint32_t cx : {12u, 14u}) {
            const RtFloat4 ctDiff = ReadHalf4Pixel(rbDiff.Get(), fpDiff, cx, 12);
            const RtFloat4 ctSpec = ReadHalf4Pixel(rbSpec.Get(), fpSpec, cx, 12);
            const RtFloat4 ctCoatNW = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, cx, 12);
            const RtFloat4 ctCoatRFA = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, cx, 12);
            Check(Near(ctDiff.x, 0.02f, 0.005f) && Near(ctDiff.y, 0.04f, 0.005f) && Near(ctDiff.z, 0.10f, 0.005f),
                  "GPU CT bot dark navy uniform stays rich deep navy (ZERO cloth-sheen silver-grey washout!)");
            Check(ctSpec.x <= 0.085f && ctSpec.y <= 0.085f && ctSpec.z <= 0.085f && ctSpec.w <= 0.01f,
                  "GPU CT bot cloth-sheen F0 & false metallic clamped cleanly to dielectric fabric");
            Check(ctCoatNW.w < 0.20f && Near(ctCoatRFA.w, 0.0f, 1e-3f),
                  "GPU CT bot rough cloth stays non-plastic with zero puddles even in heavy rain");
        }
    }

    // 7. Backlit foliage leaf (4, 14): chlorophyll warm SSS + zero puddles
    {
        const RtFloat4 leafCoatRFA = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, 4, 14);
        const RtFloat4 leafSss = ReadHalf4Pixel(rbSss.Get(), fpSss, 4, 14);
        Check(Near(leafCoatRFA.w, 0.0f, 1e-3f), "GPU foliage never forms puddles");
        Check(leafSss.w >= 0.80f && leafSss.y > leafSss.z * 5.0f, "GPU foliage vibrant warm chlorophyll SSS");
    }

    // Dispatch 2: Live artist class override disables wetness on wood + applies warm tint
    MaterialOverrideEntry dryWood = NeutralMaterialOverrideEntry(RT_MAT_CLASS_WOOD);
    dryWood.albedoTintGain = {1.25f, 0.75f, 0.50f, 1.0f};
    dryWood.glassFoliage.w = RtBitsToFloat(RT_MAT_OVR_FLAG_DISABLE_WETNESS);
    state.SetClassOverride(RT_MAT_CLASS_WOOD, dryWood);

    inputs.frameSlot = 1u;
    Check(pass.UploadState(cmd.Get(), 1u, state, aux, 16u), "UploadState pass 2 (live override)");
    Check(pass.Dispatch(cmd.Get(), inputs, pass.OwnedOutputs()), "Dispatch MaterialOverrideCS pass 2");
    Check(QueueReadback(dev.Get(), cmd.Get(), outs.outDiffuseAO, rbDiff, fpDiff), "Readback u0 pass 2");
    Check(QueueReadback(dev.Get(), cmd.Get(), outs.outCoatNormalWeight, rbCoatNW, fpCoatNW), "Readback u3 pass 2");
    Check(QueueReadback(dev.Get(), cmd.Get(), outs.outCoatRoughF0Aniso, rbCoatRFA, fpCoatRFA), "Readback u4 pass 2");
    SubmitAndWait();

    {
        const RtFloat4 woodDiff2 = ReadHalf4Pixel(rbDiff.Get(), fpDiff, 4, 6);
        const RtFloat4 woodCoatNW2 = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 4, 6);
        const RtFloat4 woodCoatRFA2 = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, 4, 6);
        Check(Near(woodCoatNW2.w, 0.0f, 1e-3f) && Near(woodCoatRFA2.w, 0.0f, 1e-3f),
              "GPU live class override immediately disables wood wetness & puddles");
        Check(Near(woodDiff2.x, 0.55f * 1.25f, 0.015f) && Near(woodDiff2.y, 0.34f * 0.75f, 0.015f),
              "GPU live class override immediately updates wood albedo tint");
    }

    // Dispatch 3: Regression test for canonical 4-space bindless ABI (#158) with REAL DXR 1.1 BLAS + TLAS!
    // Exercises TraceRayInline -> g_bindlessTriMat (space4 RAW) -> g_bindlessIb (space3 StructuredBuffer<uint>)
    // -> g_bindlessVb (space2 StructuredBuffer<RayVertex>) -> BlendMaterialMeta + externalBindlessHeap (48 scratch)!
    {
        auto UploadBuf = [&](const void *data, uint64_t bytes, ComPtr<ID3D12Resource> &outDef,
                             ComPtr<ID3D12Resource> &outUp, D3D12_RESOURCE_STATES afterState) -> bool {
            const auto defH = MakeHeap(D3D12_HEAP_TYPE_DEFAULT);
            const auto upH = MakeHeap(D3D12_HEAP_TYPE_UPLOAD);
            const auto bd = MakeBufDesc(bytes);
            if (FAILED(dev->CreateCommittedResource(&defH, D3D12_HEAP_FLAG_NONE, &bd,
                                                    D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&outDef))))
                return false;
            if (FAILED(dev->CreateCommittedResource(&upH, D3D12_HEAP_FLAG_NONE, &bd,
                                                    D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&outUp))))
                return false;
            void *p = nullptr;
            if (FAILED(outUp->Map(0, &zeroRead, &p))) return false;
            std::memcpy(p, data, static_cast<size_t>(bytes));
            outUp->Unmap(0, nullptr);
            cmd->CopyBufferRegion(outDef.Get(), 0, outUp.Get(), 0, bytes);
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = outDef.Get();
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            b.Transition.StateAfter = afterState;
            cmd->ResourceBarrier(1, &b);
            return true;
        };

        // Ground quad at z = 0 spanning [-32, 32]^2 + roof eave at z = 12 spanning x in [1.0, 32.0]
        // Tests 5-ray soft DXR rain cone: open courtyard (x=-5.5) -> feathered eave (x=+0.5) -> bone-dry indoors (x=+6.5)!
        const uint32_t octUp = RtPackOctNormal(0.0f, 0.0f, 1.0f);
        const RayVertex quadVerts[8] = {
            {{-32.0f, -32.0f,  0.0f}, {0.0f, 0.0f}, octUp, 0x80000000u},
            {{ 32.0f, -32.0f,  0.0f}, {1.0f, 0.0f}, octUp, 0x80000000u},
            {{ 32.0f,  32.0f,  0.0f}, {1.0f, 1.0f}, octUp, 0x80000000u},
            {{-32.0f,  32.0f,  0.0f}, {0.0f, 1.0f}, octUp, 0x80000000u},
            {{  1.0f, -32.0f, 12.0f}, {0.0f, 0.0f}, octUp, 0x00000000u},
            {{ 32.0f, -32.0f, 12.0f}, {1.0f, 0.0f}, octUp, 0x00000000u},
            {{ 32.0f,  32.0f, 12.0f}, {1.0f, 1.0f}, octUp, 0x00000000u},
            {{  1.0f,  32.0f, 12.0f}, {0.0f, 1.0f}, octUp, 0x00000000u},
        };
        const uint32_t quadIndices[12] = {0u, 1u, 2u, 0u, 2u, 3u, 4u, 5u, 6u, 4u, 6u, 7u};
        const uint16_t quadTriMats[4] = {7u, 7u, 7u, 7u}; // padded to multiple of 4 bytes

        std::vector<RayMaterial> rtMats(8u);
        rtMats[7].albedo_normalTex = RtPackU16Pair(RT_INVALID_TEX16, RT_INVALID_TEX16);
        rtMats[7].roughMetal_emissiveTex = RtPackU16Pair(RT_INVALID_TEX16, RT_INVALID_TEX16);
        rtMats[7].albedo2_overrideIdx = RtPackU16Pair(RT_INVALID_TEX16, RT_INVALID_TEX16);
        rtMats[7].flagsAndClass = RtPackMatFlagsAndClass(0u, RT_MAT_CLASS_STONE_COBBLE);
        rtMats[7].albedoTint = {1.0f, 1.0f, 1.0f, 0.5f};
        rtMats[7].roughnessScale = 0.7f;
        rtMats[7].blendMetaIdx = 0u;

        BlendMaterialMeta blendMeta{};
        blendMeta.layerClasses = {RT_MAT_CLASS_STONE_COBBLE, RT_MAT_CLASS_DIRT_SAND, RT_MAT_CLASS_DEFAULT, 2u};
        blendMeta.layerPorosity = {0.75f, 0.90f, 0.0f, 4.0f};
        blendMeta.layerAnisotropy = {0.0f, 0.0f, 0.0f, 0.0f};
        blendMeta.layerAvgAlbedo0 = {0.48f, 0.46f, 0.43f, 0.68f};
        blendMeta.layerAvgAlbedo1 = {0.14f, 0.13f, 0.12f, 0.92f};

        RayInstanceInfo instInfo{};
        instInfo.vbSrvIdx = 0u;      // space2: StructuredBuffer<RayVertex>
        instInfo.ibSrvIdx = 1u;      // space3: StructuredBuffer<uint>
        instInfo.triMatSrvIdx = 2u;  // space4: ByteAddressBuffer (RAW)
        instInfo.uniformMatId = 7u;
        instInfo.flags = RT_INST_FLAG_INDEXED;

        ComPtr<ID3D12Resource> vbDef, vbUp, ibDef, ibUp, tmDef, tmUp, instDef, instUp, matDef, matUp, bmDef, bmUp;
        Check(UploadBuf(quadVerts, sizeof(quadVerts), vbDef, vbUp, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), "Upload VB");
        Check(UploadBuf(quadIndices, sizeof(quadIndices), ibDef, ibUp, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), "Upload IB");
        Check(UploadBuf(quadTriMats, sizeof(quadTriMats), tmDef, tmUp, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), "Upload TriMats");
        Check(UploadBuf(&instInfo, sizeof(instInfo), instDef, instUp, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), "Upload RayInstanceInfo");
        Check(UploadBuf(rtMats.data(), rtMats.size() * sizeof(RayMaterial), matDef, matUp, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), "Upload RayMaterials");
        Check(UploadBuf(&blendMeta, sizeof(blendMeta), bmDef, bmUp, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), "Upload BlendMeta");

        // Build BLAS + TLAS for ground quad
        D3D12_RAYTRACING_GEOMETRY_DESC geomDesc{};
        geomDesc.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geomDesc.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        geomDesc.Triangles.VertexBuffer = {vbDef->GetGPUVirtualAddress(), sizeof(RayVertex)};
        geomDesc.Triangles.VertexCount = 8u;
        geomDesc.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        geomDesc.Triangles.IndexBuffer = ibDef->GetGPUVirtualAddress();
        geomDesc.Triangles.IndexCount = 12u;
        geomDesc.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS blasIn{};
        blasIn.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        blasIn.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        blasIn.NumDescs = 1u;
        blasIn.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        blasIn.pGeometryDescs = &geomDesc;

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO blasPre{};
        dev->GetRaytracingAccelerationStructurePrebuildInfo(&blasIn, &blasPre);

        auto MakeUavBuf = [&](uint64_t bytes, D3D12_RESOURCE_STATES st, ComPtr<ID3D12Resource> &out) -> bool {
            const auto defH = MakeHeap(D3D12_HEAP_TYPE_DEFAULT);
            auto bd = MakeBufDesc((std::max)(bytes, uint64_t(256u)));
            bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            return SUCCEEDED(dev->CreateCommittedResource(&defH, D3D12_HEAP_FLAG_NONE, &bd, st, nullptr, IID_PPV_ARGS(&out)));
        };

        ComPtr<ID3D12Resource> blasRes, blasScratch;
        Check(MakeUavBuf(blasPre.ResultDataMaxSizeInBytes, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, blasRes), "Create BLAS");
        Check(MakeUavBuf(blasPre.ScratchDataSizeInBytes, D3D12_RESOURCE_STATE_COMMON, blasScratch), "Create BLAS scratch");

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC blasBuild{};
        blasBuild.DestAccelerationStructureData = blasRes->GetGPUVirtualAddress();
        blasBuild.Inputs = blasIn;
        blasBuild.ScratchAccelerationStructureData = blasScratch->GetGPUVirtualAddress();
        cmd->BuildRaytracingAccelerationStructure(&blasBuild, 0, nullptr);

        D3D12_RESOURCE_BARRIER blasBar{};
        blasBar.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        blasBar.UAV.pResource = blasRes.Get();
        cmd->ResourceBarrier(1, &blasBar);

        D3D12_RAYTRACING_INSTANCE_DESC tlasInst{};
        tlasInst.Transform[0][0] = 1.0f;
        tlasInst.Transform[1][1] = 1.0f;
        tlasInst.Transform[2][2] = 1.0f;
        tlasInst.InstanceID = 0u;
        tlasInst.InstanceMask = RT_MASK_STATIC_OPAQUE;
        tlasInst.AccelerationStructure = blasRes->GetGPUVirtualAddress();

        ComPtr<ID3D12Resource> tlasInstBuf;
        const auto tlasInstDesc = MakeBufDesc(sizeof(tlasInst));
        Check(SUCCEEDED(dev->CreateCommittedResource(&upHeap, D3D12_HEAP_FLAG_NONE, &tlasInstDesc,
                                                     D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                     IID_PPV_ARGS(&tlasInstBuf))),
              "Create TLAS instance desc buffer");
        void *tlasInstPtr = nullptr;
        Check(SUCCEEDED(tlasInstBuf->Map(0, &zeroRead, &tlasInstPtr)), "Map TLAS instance desc");
        std::memcpy(tlasInstPtr, &tlasInst, sizeof(tlasInst));
        tlasInstBuf->Unmap(0, nullptr);

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasIn{};
        tlasIn.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        tlasIn.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        tlasIn.NumDescs = 1u;
        tlasIn.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        tlasIn.InstanceDescs = tlasInstBuf->GetGPUVirtualAddress();

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tlasPre{};
        dev->GetRaytracingAccelerationStructurePrebuildInfo(&tlasIn, &tlasPre);

        ComPtr<ID3D12Resource> tlasRes, tlasScratch;
        Check(MakeUavBuf(tlasPre.ResultDataMaxSizeInBytes, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, tlasRes), "Create TLAS");
        Check(MakeUavBuf(tlasPre.ScratchDataSizeInBytes, D3D12_RESOURCE_STATE_COMMON, tlasScratch), "Create TLAS scratch");

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC tlasBuild{};
        tlasBuild.DestAccelerationStructureData = tlasRes->GetGPUVirtualAddress();
        tlasBuild.Inputs = tlasIn;
        tlasBuild.ScratchAccelerationStructureData = tlasScratch->GetGPUVirtualAddress();
        cmd->BuildRaytracingAccelerationStructure(&tlasBuild, 0, nullptr);

        D3D12_RESOURCE_BARRIER tlasBar{};
        tlasBar.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        tlasBar.UAV.pResource = tlasRes.Get();
        cmd->ResourceBarrier(1, &tlasBar);

        // Update frameCb with sceneCounts = {1 instance, 8 materials, ...} and RT_QUALITY_HIGH (5-ray rain cone)
        frame.sceneCounts = {1u, 8u, 0u, 0u};
        frame.modeAndFlags = {RT_QUALITY_HIGH, 0u, RT_DIRTY_CAMERA_CUT, 0u};
        Check(SUCCEEDED(frameCb->Map(0, &zeroRead, &frameMapped)), "Map frameCb pass 3");
        std::memcpy(frameMapped, &frame, sizeof(frame));
        frameCb->Unmap(0, nullptr);

        // External shared heap: [0..47] pass scratch, [48] Texture2D (space1), [49..51] geo bindless (VB, IB, TriMat)
        D3D12_DESCRIPTOR_HEAP_DESC ehd{};
        ehd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        ehd.NumDescriptors = RtMaterialOverridePass::kExternalScratchDescriptors + 4u;
        ehd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        ComPtr<ID3D12DescriptorHeap> extHeap;
        Check(SUCCEEDED(dev->CreateDescriptorHeap(&ehd, IID_PPV_ARGS(&extHeap))), "Create external bindless heap");

        const uint32_t inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        auto cpuBase = extHeap->GetCPUDescriptorHandleForHeapStart();
        auto gpuBase = extHeap->GetGPUDescriptorHandleForHeapStart();

        D3D12_SHADER_RESOURCE_VIEW_DESC tSrv{};
        tSrv.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        tSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        tSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        tSrv.Texture2D.MipLevels = 1;
        dev->CreateShaderResourceView(texDiff.Get(), &tSrv, {cpuBase.ptr + SIZE_T(48u) * inc});

        // Geo bindless base = slot 49: [0]=VB StructuredBuffer<RayVertex>, [1]=IB StructuredBuffer<uint>, [2]=TriMat RAW
        D3D12_SHADER_RESOURCE_VIEW_DESC vbSrv{};
        vbSrv.Format = DXGI_FORMAT_UNKNOWN;
        vbSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        vbSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        vbSrv.Buffer.NumElements = 8u;
        vbSrv.Buffer.StructureByteStride = sizeof(RayVertex);
        dev->CreateShaderResourceView(vbDef.Get(), &vbSrv, {cpuBase.ptr + SIZE_T(49u) * inc});

        D3D12_SHADER_RESOURCE_VIEW_DESC ibSrv{};
        ibSrv.Format = DXGI_FORMAT_UNKNOWN;
        ibSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        ibSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        ibSrv.Buffer.NumElements = 12u;
        ibSrv.Buffer.StructureByteStride = sizeof(uint32_t);
        dev->CreateShaderResourceView(ibDef.Get(), &ibSrv, {cpuBase.ptr + SIZE_T(50u) * inc});

        D3D12_SHADER_RESOURCE_VIEW_DESC tmSrv{};
        tmSrv.Format = DXGI_FORMAT_R32_TYPELESS;
        tmSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        tmSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        tmSrv.Buffer.NumElements = 2u;
        tmSrv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        dev->CreateShaderResourceView(tmDef.Get(), &tmSrv, {cpuBase.ptr + SIZE_T(51u) * inc});

        MaterialOverrideAuxCB auxTlas = aux;
        auxTlas.flagsAndCounts.x |= RT_MAT_AUX_HAS_TLAS;

        RtMaterialOverrideInputs extInputs = inputs;
        extInputs.tlasVa = tlasRes->GetGPUVirtualAddress();
        extInputs.instancesBuf = instDef.Get();
        extInputs.instanceCount = 1u;
        extInputs.materialsBuf = matDef.Get();
        extInputs.materialCount = 8u;
        extInputs.blendMetasBuf = bmDef.Get();
        extInputs.blendMetaCount = 1u;
        extInputs.frameSlot = 2u;
        extInputs.externalBindlessHeap = extHeap.Get();
        extInputs.externalPassScratchCpu = cpuBase;
        extInputs.externalPassScratchGpu = gpuBase;
        extInputs.bindlessTexTable = {gpuBase.ptr + UINT64(48u) * inc};
        extInputs.bindlessBufTable = {gpuBase.ptr + UINT64(49u) * inc};

        // Re-enable wetness on wood & zero wind slant so roof eave penumbra test at z=12 is symmetric around x=+1.0
        state.ResetClassOverride(RT_MAT_CLASS_WOOD);
        state.SetWindSlantWetness(0.0f);
        state.SetPuddleCoverage(0.0f);

        Check(pass.UploadState(cmd.Get(), 2u, state, auxTlas, RtMaterialOverridePass::kDefaultMatSlotLutCapacity),
              "UploadState pass 3 (TLAS + 8192 LUT)");
        Check(pass.DispatchVmExposureProbe(cmd.Get(), extInputs),
              "DispatchVmExposureProbe pass 3 (externalBindlessHeap +24)");
        Check(pass.Dispatch(cmd.Get(), extInputs, pass.OwnedOutputs()),
              "Dispatch MaterialOverrideCS pass 3 (DXR TLAS + 4-space bindless BlendMaterialMeta + 5-ray soft eave)");
        Check(QueueReadback(dev.Get(), cmd.Get(), outs.outDiffuseAO, rbDiff, fpDiff), "Readback u0 pass 3");
        Check(QueueReadback(dev.Get(), cmd.Get(), outs.outCoatNormalWeight, rbCoatNW, fpCoatNW), "Readback u3 pass 3");
        Check(QueueReadback(dev.Get(), cmd.Get(), outs.outCoatRoughF0Aniso, rbCoatRFA, fpCoatRFA), "Readback u4 pass 3");
        Check(QueueReadback(dev.Get(), cmd.Get(), outs.outResolvedMat, rbRes, fpRes), "Readback u6 pass 3");
        SubmitAndWait();

        const RtFloat4 vmCoatNW3 = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 4, 10);
        const RtFloat4 vmCoatRFA3 = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, 4, 10);
        Check(vmCoatNW3.w > 0.50f && Near(vmCoatRFA3.w, 0.0f, 1e-3f),
              "GPU externalBindlessHeap runs VmExposureProbeCS + MaterialOverrideCS cleanly in one cmd list");

        // Soft 5-ray DXR roof eave penumbra regression (#213):
        // x=2 (worldX=-5.5, open sky) -> fully wet; x=8 (worldX=+0.5, eave edge x=+1.0) -> intermediate feather;
        // x=15 (worldX=+7.5, deep under roof z=12) -> 100% bone dry indoors!
        const RtFloat4 openWoodCoat   = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 2, 6);
        const RtFloat4 eaveWoodCoat   = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 8, 6);
        const RtFloat4 indoorWoodCoat = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 15, 6);
        const RtFloat4 openWoodDiff   = ReadHalf4Pixel(rbDiff.Get(), fpDiff, 2, 6);
        const RtFloat4 eaveWoodDiff   = ReadHalf4Pixel(rbDiff.Get(), fpDiff, 8, 6);
        const RtFloat4 indoorWoodDiff = ReadHalf4Pixel(rbDiff.Get(), fpDiff, 15, 6);
        Check(openWoodCoat.w > 0.70f, "GPU 5-ray DXR roof test: open courtyard fully wet");
        Check(eaveWoodCoat.w > 0.15f && eaveWoodCoat.w < openWoodCoat.w - 0.08f,
              "GPU 5-ray DXR roof test: soft feathered eave penumbra (no binary cutoff!)");
        Check(Near(indoorWoodCoat.w, 0.0f, 1e-3f), "GPU 5-ray DXR roof test: deep indoors 100% bone dry");
        Check(openWoodDiff.x < eaveWoodDiff.x && eaveWoodDiff.x < indoorWoodDiff.x,
              "GPU 5-ray DXR roof test: smooth monotonic diffuse wetness gradient across roof eave");

        // Non-puddle wet dirt/soil regression (#245/#247): in Pass 3 (puddleCoverage == 0, wetness == 0.95),
        // open-sky dirt/cobble blend (0, 7) sharpens strongly toward DIRT_SAND (baseSoilFactor ~0.78) and
        // MUST stay rough damp earth (coatW < 0.45, coatR > 0.22) instead of glossy 0.07-rough mirror lacquer!
        const RtFloat4 dirtPass3Diff = ReadHalf4Pixel(rbDiff.Get(), fpDiff, 0, 7);
        const RtFloat4 dirtPass3NW   = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 0, 7);
        const RtFloat4 dirtPass3RFA  = ReadHalf4Pixel(rbCoatRFA.Get(), fpCoatRFA, 0, 7);
        Check(dirtPass3Diff.x < 0.10f, "GPU non-puddle wet dirt still darkens richly by soil porosity");
        Check(dirtPass3NW.w > 0.05f && dirtPass3NW.w < 0.45f && dirtPass3RFA.x > 0.22f &&
              Near(dirtPass3RFA.w, 0.0f, 1e-3f),
              "GPU non-puddle wet dirt stays rough damp earth (smooth blend soilFactor, zero epoxy lacquer!)");
        Check(DefaultClassCoatScale(RT_MAT_CLASS_DIRT_SAND) <= 0.25f &&
              DefaultClassCoatScale(RT_MAT_CLASS_GRASS_MUD) <= 0.22f,
              "CPU/GPU dirt & grass DefaultClassCoatScale restrained to damp matte earth");

        const uint32_t snappedCobble = ReadUintPixel(rbRes.Get(), fpRes, 4, 3);
        const uint32_t snappedMortar = ReadUintPixel(rbRes.Get(), fpRes, 8, 3);
        Check((snappedCobble & 0xFFFFu) == 7u && ((snappedCobble >> 16u) & 0xFu) == RT_MAT_CLASS_STONE_COBBLE,
              "GPU DXR 4-space bindless RayQuery snaps triMatId=7 + BlendMaterialMeta cobble crown");
        Check((snappedMortar & 0xFFFFu) == 7u && ((snappedMortar >> 16u) & 0xFu) == RT_MAT_CLASS_DIRT_SAND,
              "GPU DXR 4-space bindless RayQuery snaps triMatId=7 + BlendMaterialMeta sharpens dark mortar to dirt layer");

        // Dispatch 4: Dry static snap bypass (#321 #5) + RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA (#335) + RT_QUALITY_PERF 1-ray!
        {
            // 4a. Dry + zero active overrides + valid G-Buffer -> static snap bypassed (0 TLAS snap rays, triMatId==0xFFFF)!
            state.SetWetness(0.0f);
            state.SetPuddleCoverage(0.0f);
            Check(!state.HasActiveOverrides(), "Pass 4a state has zero active overrides");
            frame.modeAndFlags = {RT_QUALITY_PERF, 0u, RT_DIRTY_CAMERA_CUT, 0u};
            Check(SUCCEEDED(frameCb->Map(0, &zeroRead, &frameMapped)), "Map frameCb pass 4a");
            std::memcpy(frameMapped, &frame, sizeof(frame));
            frameCb->Unmap(0, nullptr);

            extInputs.frameSlot = 0u;
            Check(pass.UploadState(cmd.Get(), 0u, state, auxTlas, RtMaterialOverridePass::kDefaultMatSlotLutCapacity),
                  "UploadState pass 4a (dry snap bypass)");
            Check(pass.Dispatch(cmd.Get(), extInputs, pass.OwnedOutputs()),
                  "Dispatch MaterialOverrideCS pass 4a (dry static snap bypass)");
            Check(QueueReadback(dev.Get(), cmd.Get(), outs.outDiffuseAO, rbDiff, fpDiff), "Readback u0 pass 4a");
            Check(QueueReadback(dev.Get(), cmd.Get(), outs.outNormalRough, rbNorm, fpNorm), "Readback u1 pass 4a");
            Check(QueueReadback(dev.Get(), cmd.Get(), outs.outCoatNormalWeight, rbCoatNW, fpCoatNW), "Readback u3 pass 4a");
            Check(QueueReadback(dev.Get(), cmd.Get(), outs.outResolvedMat, rbRes, fpRes), "Readback u6 pass 4a");
            SubmitAndWait();

            const uint32_t dryCobbleRes = ReadUintPixel(rbRes.Get(), fpRes, 4, 3);
            const RtFloat4 dryMortarDiff = ReadHalf4Pixel(rbDiff.Get(), fpDiff, 8, 3);
            const RtFloat4 drySkyCoatNW  = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 4, 0);
            const RtFloat4 dryRustedNorm = ReadHalf4Pixel(rbNorm.Get(), fpNorm, 12, 9);
            Check((dryCobbleRes & 0xFFFFu) == 0xFFFFu,
                  "GPU dry static snap bypass (#321 #5): 0 TLAS snap rays fired when dry & no active overrides");
            Check(Near(dryMortarDiff.w, 1.0f, 1e-3f) && Near(dryMortarDiff.x, 0.14f, 0.005f),
                  "GPU dry LDS bypass (#395 #4): skips 12x12 LDS halo & 5x5 micro-cavity cleanly on dry frames");
            Check(Near(drySkyCoatNW.w, 0.0f, 1e-3f),
                  "GPU dry LDS bypass preserves clean sky early-out");
            Check(Near(dryRustedNorm.w, 0.72f, 0.01f),
                  "GPU dry matte/rusted steel (#324/#337) preserves exact authored roughness 0.72 untouched");

            // 4b. RT_QUALITY_PERF 1-ray rain cone + RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA cold-fallback roughness recovery:
            // Mark material 7 with RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA and normalTex=0 (extHeap slot 48 = texDiff,
            // where texDiff(x,y).a == 0.90 on y=6 wood -> fallback reads normalTex.a * roughnessScale!)
            rtMats[7].albedo_normalTex = RtPackU16Pair(RT_INVALID_TEX16, 0u);
            rtMats[7].flagsAndClass = RtPackMatFlagsAndClass(RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA, RT_MAT_CLASS_STONE_COBBLE);
            rtMats[7].roughnessScale = 0.50f;
            rtMats[7].blendMetaIdx = RT_INVALID_INDEX;
            ComPtr<ID3D12Resource> matDef4, matUp4;
            Check(UploadBuf(rtMats.data(), rtMats.size() * sizeof(RayMaterial), matDef4, matUp4,
                            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                  "Upload RayMaterials pass 4b (ROUGH_IN_NORMAL_ALPHA)");
            // Stamp RT_GBUF_FLAG_FALLBACK_HEUR on pixel (4, 6) so cold-compile VPK fallback runs even when dry!
            std::vector<uint32_t> metaFb = matMeta;
            metaFb[6u * W + 4u] = upNg | RT_MAT_CLASS_WOOD | RT_GBUF_FLAG_FALLBACK_HEUR;
            ComPtr<ID3D12Resource> texMetaFb, upMetaFb;
            Check(UploadTexture2D(dev.Get(), cmd.Get(), W, H, DXGI_FORMAT_R32_UINT, sizeof(uint32_t),
                                  metaFb.data(), texMetaFb, upMetaFb),
                  "Upload fallback meta pass 4b");

            RtMaterialOverrideInputs fbInputs = extInputs;
            fbInputs.materialsBuf = matDef4.Get();
            fbInputs.inMatMetaNg = texMetaFb.Get();
            fbInputs.frameSlot = 1u;
            Check(pass.UploadState(cmd.Get(), 1u, state, auxTlas, RtMaterialOverridePass::kDefaultMatSlotLutCapacity),
                  "UploadState pass 4b (dry fallback normalTex.a)");
            Check(pass.Dispatch(cmd.Get(), fbInputs, pass.OwnedOutputs()),
                  "Dispatch MaterialOverrideCS pass 4b (dry fallback normalTex.a)");
            Check(QueueReadback(dev.Get(), cmd.Get(), outs.outNormalRough, rbNorm, fpNorm), "Readback u1 pass 4b");
            Check(QueueReadback(dev.Get(), cmd.Get(), outs.outResolvedMat, rbRes, fpRes), "Readback u6 pass 4b");
            SubmitAndWait();

            const uint32_t fbRes = ReadUintPixel(rbRes.Get(), fpRes, 4, 6);
            const RtFloat4 fbNorm = ReadHalf4Pixel(rbNorm.Get(), fpNorm, 4, 6);
            Check((fbRes & 0xFFFFu) == 7u, "GPU cold-compile fallback pixel still snaps even on dry frame");
            // texDiff(u,v).a in [0.90..1.0] * roughnessScale(0.50) -> rawRough in [0.44, 0.51] (vs default 0.72!)
            Check(fbNorm.w >= 0.40f && fbNorm.w <= 0.52f,
                  "GPU RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA reads normalTex.a * roughnessScale cleanly!");

            // 4c. Verify RT_QUALITY_PERF 1-ray rain cone (open sky wet, deep indoors bone dry)
            state.SetWetness(0.95f);
            extInputs.frameSlot = 2u;
            Check(pass.UploadState(cmd.Get(), 2u, state, auxTlas, RtMaterialOverridePass::kDefaultMatSlotLutCapacity),
                  "UploadState pass 4c (PERF 1-ray rain cone)");
            Check(pass.Dispatch(cmd.Get(), extInputs, pass.OwnedOutputs()),
                  "Dispatch MaterialOverrideCS pass 4c (PERF 1-ray rain cone)");
            Check(QueueReadback(dev.Get(), cmd.Get(), outs.outCoatNormalWeight, rbCoatNW, fpCoatNW), "Readback u3 pass 4c");
            SubmitAndWait();

            const RtFloat4 perfOpen   = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 2, 6);
            const RtFloat4 perfIndoor = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 15, 6);
            Check(perfOpen.w > 0.70f && Near(perfIndoor.w, 0.0f, 1e-3f),
                  "GPU RT_QUALITY_PERF 1-ray rain cone: open courtyard wet & deep indoors bone dry");

            // 4d. Verify RT_QUALITY_BALANCED 3-ray rain cone (open wet, soft eave penumbra, deep indoors dry)
            frame.modeAndFlags = {RT_QUALITY_BALANCED, 0u, RT_DIRTY_CAMERA_CUT, 0u};
            Check(SUCCEEDED(frameCb->Map(0, &zeroRead, &frameMapped)), "Map frameCb pass 4d");
            std::memcpy(frameMapped, &frame, sizeof(frame));
            frameCb->Unmap(0, nullptr);
            extInputs.frameSlot = 0u;
            Check(pass.UploadState(cmd.Get(), 0u, state, auxTlas, RtMaterialOverridePass::kDefaultMatSlotLutCapacity),
                  "UploadState pass 4d (BALANCED 3-ray rain cone)");
            Check(pass.Dispatch(cmd.Get(), extInputs, pass.OwnedOutputs()),
                  "Dispatch MaterialOverrideCS pass 4d (BALANCED 3-ray rain cone)");
            Check(QueueReadback(dev.Get(), cmd.Get(), outs.outCoatNormalWeight, rbCoatNW, fpCoatNW), "Readback u3 pass 4d");
            SubmitAndWait();

            const RtFloat4 balOpen   = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 2, 6);
            const RtFloat4 balEave   = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 8, 6);
            const RtFloat4 balIndoor = ReadHalf4Pixel(rbCoatNW.Get(), fpCoatNW, 15, 6);
            Check(balOpen.w > 0.70f && balEave.w > 0.15f && balEave.w < balOpen.w - 0.05f &&
                  Near(balIndoor.w, 0.0f, 1e-3f),
                  "GPU RT_QUALITY_BALANCED 3-ray rain cone: open wet, feathered eave, deep indoors bone dry");
        }
    }

    CloseHandle(fenceEvt);
    pass.Shutdown();

    // Assert zero D3D12 Debug Layer errors/warnings if InfoQueue is available.
    ComPtr<ID3D12InfoQueue> infoQueue;
    if (SUCCEEDED(dev.As(&infoQueue))) {
        const UINT64 msgCount = infoQueue->GetNumStoredMessages();
        uint32_t errCount = 0;
        for (UINT64 i = 0; i < msgCount; ++i) {
            SIZE_T len = 0;
            infoQueue->GetMessage(i, nullptr, &len);
            std::vector<uint8_t> buf(len);
            auto *msg = reinterpret_cast<D3D12_MESSAGE *>(buf.data());
            if (SUCCEEDED(infoQueue->GetMessage(i, msg, &len))) {
                if (msg->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION ||
                    msg->Severity == D3D12_MESSAGE_SEVERITY_ERROR) {
                    std::cerr << "D3D12 ERROR [" << msg->ID << "]: " << msg->pDescription << "\n";
                    ++errCount;
                }
            }
        }
        Check(errCount == 0u, "D3D12 Debug Layer zero errors");
    }

    std::cout << "GPU DX12 compute tests PASSED (MaterialOverrideCS + VmExposureProbeCS)\n";
}

} // namespace

int main(int argc, char **argv) {
    TestAbiAndOctNormalPacking();
    TestPorosityDarkeningAndZeroMetalDarkening();
    TestWetCoatAndPuddlePhysics();
    TestBlendMaterialAndUnlitMicroCavity();
    TestFoliageGlassAndVmSmoothing();
    TestLiveOverrideStateAndDirtyFlags();

    std::string csPath = "RtMaterialOverrideCS.cso";
    std::string vmCsPath = "RtVmExposureProbeCS.cso";
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg.rfind("--cs=", 0) == 0) csPath = arg.substr(5);
        if (arg.rfind("--vmcs=", 0) == 0) vmCsPath = arg.substr(7);
    }
    RunGpuComputeTests(csPath, vmCsPath);

    std::cout << "ALL PASS (" << g_passCount << " assertions)\n";
    return 0;
}
