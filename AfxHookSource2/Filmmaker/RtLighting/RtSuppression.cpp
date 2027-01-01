#define NOMINMAX
#include "RtSuppression.h"

#include "../Debug/MvmDebugLog.h"
#include "../Render/RenderPixelResourceBindings.h"
#include "../Render/RenderPixelStateLayer.h"
#include "../Render/RenderPrivateTextureScope.h"
#include "../World/BakedShadowFx.h"
#include "../World/CloudFx.h"
#include "../World/DynamicShadowFx.h"
#include "../World/LightFx.h"
#include "../World/SunFx.h"
#include "../World/WorldEntities.h"
#include "../../ClientEntitySystem.h"
#include "../../Globals.h"
#include "../../SceneSystem.h"
#include "../../SchemaSystem.h"
#include "../../../Deps/release/Detours/src/detours.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/icvar.h"

#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <map>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Filmmaker::RtLighting {
namespace {

using Microsoft::WRL::ComPtr;

// Standard WKPDID_D3DDebugObjectName GUID (defined locally to avoid extra dxguid.lib dependency).
constexpr GUID kD3dDebugObjectNameGuid = {
    0x429b8c22, 0x9188, 0x4b0c, {0x87, 0x42, 0xac, 0xb0, 0xbf, 0x85, 0xc2, 0x00}};

// Private-data tags attached synchronously at CreatePixelShader / CreateVertexShader.
constexpr GUID kRtSuppressionAbiTag = {
    0x9b4e2a17, 0x61c3, 0x4f08, {0xa2, 0x71, 0x5d, 0x83, 0x1e, 0x40, 0xc9, 0x11}};
constexpr GUID kRtBoundaryKindTag = {
    0x31a6c8e4, 0x209d, 0x4c71, {0x9f, 0x04, 0x7b, 0x22, 0xe1, 0x6a, 0x53, 0x28}};
constexpr GUID kRtShaderFamilyTag = {
    0x5d82b1f0, 0x77e4, 0x49b3, {0x8c, 0x19, 0x3a, 0x64, 0xd0, 0x88, 0x2f, 0x47}};

// ============================================================================
// SEH-Safe Leaf Memory Helpers (POD-only; no C++ objects needing unwinding)
// ============================================================================
template <typename T>
bool SehReadField(const unsigned char* base, ptrdiff_t offset, T* outVal) {
    if (!base || offset == 0 || !outVal) return false;
    __try {
        *outVal = *reinterpret_cast<const T*>(base + offset);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename T>
bool SehWriteField(unsigned char* base, ptrdiff_t offset, T value) {
    if (!base || offset == 0) return false;
    __try {
        *reinterpret_cast<T*>(base + offset) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SehReadFloatPtr(const float* ptr, float* outVal) {
    if (!ptr || !outVal) return false;
    __try {
        *outVal = *ptr;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SehWriteFloatPtr(float* ptr, float val) {
    if (!ptr) return false;
    __try {
        *ptr = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ============================================================================
// Layer 0: Engine Takeover, Native Fog, Fake Emissive & Frost Suppression
// ============================================================================
const char* const kGradientFogClasses[] = {
    "env_gradient_fog", "gradient_fog", "C_GradientFog", "C_EnvGradientFog",
};
const char* const kCubemapFogClasses[] = {
    "env_cubemap_fog", "C_EnvCubemapFog",
};

struct GradientFogOffsets {
    bool resolved = false;
    ptrdiff_t fogEnable = 0;
    ptrdiff_t startDisabled = 0;
    ptrdiff_t heightFogEnabled = 0;
    ptrdiff_t needsTextures = 0;
    ptrdiff_t strength = 0;
    ptrdiff_t maxOpacity = 0;
};

struct CubemapFogOffsets {
    bool resolved = false;
    ptrdiff_t active = 0;
    ptrdiff_t startDisabled = 0;
    ptrdiff_t maxOpacity = 0;
    ptrdiff_t startDistance = 0;
    ptrdiff_t endDistance = 0;
    ptrdiff_t heightFogEnabled = 0;
};

struct GradientFogSnap {
    bool taken = false;
    bool fogEnable = false;
    bool startDisabled = false;
    bool heightFogEnabled = false;
    float strength = 1.0f;
    float maxOpacity = 1.0f;
};

struct CubemapFogSnap {
    bool taken = false;
    bool active = false;
    bool startDisabled = false;
    bool heightFogEnabled = false;
    float maxOpacity = 1.0f;
    float startDistance = 0.0f;
    float endDistance = 10000.0f;
};

struct EmissiveMaterialSnap {
    bool hasScale = false;
    bool hasBrightness = false;
    float scale = 0.0f;
    float brightness = 0.0f;
};

// Cooperative Hook_FrostPack detour (zeroes native character/weapon frost ONLY while RT takeover is active).
using FrostPackFn = void*(__fastcall*)(const float* state, float* out);
FrostPackFn g_origFrostPack = nullptr;
bool g_frostHookAttempted = false;
bool g_frostHookInstalled = false;
std::atomic<bool> g_rtFrostSuppressed{false};

void* __fastcall RtHook_FrostPack(const float* state, float* out) {
    void* result = g_origFrostPack ? g_origFrostPack(state, out) : nullptr;
    if (out && g_rtFrostSuppressed.load(std::memory_order_relaxed)) {
        out[0] = 0.0f;
        out[1] = 0.0f;
    }
    return result;
}

void EnsureFrostPackHook() {
    if (g_frostHookAttempted) return;
    g_frostHookAttempted = true;
    HMODULE client = GetModuleHandleA("client.dll");
    const size_t at = client
        ? getAddress(client,
                     "40 53 48 83 EC 30 F3 0F 10 41 0C 48 8B DA F3 0F 10 59 08 F3 0F 10 51 04 "
                     "F3 0F 10 09 48 8B CA F3 0F 11 44 24 20 E8")
        : 0u;
    if (at != 0u) {
        g_origFrostPack = reinterpret_cast<FrostPackFn>(at);
        DetourTransactionBegin();
        DetourUpdateThread(GetCurrentThread());
        DetourAttach(&(PVOID&)g_origFrostPack, RtHook_FrostPack);
        g_frostHookInstalled = (DetourTransactionCommit() == NO_ERROR);
    }
    MvmDebugLog_LinefAlways("rt.suppression.frost", "Hook_FrostPack %s at=%p",
                            g_frostHookInstalled ? "installed" : "unavailable",
                            reinterpret_cast<void*>(at));
}

struct Layer0State {
    bool takeoverActive = false;
    RtSuppressionConfig activeConfig{};
    bool savedBakedShadows = true;
    bool savedDynamicShadows = true;
    bool savedEngineLights = true;
    bool savedSunVisible = true;
    bool cloudsOwned = false;

    // r_csgo_frost_force cvar snapshot (for builds exposing it)
    bool frostCvarResolved = false;
    bool frostCvarHeld = false;
    SOURCESDK::CS2::Cvar_s* frostCvar = nullptr;
    SOURCESDK::uint32 frostCvarIndex = static_cast<SOURCESDK::uint32>(-1);
    int frostOriginalValue = -1;

    // Schema offsets & entity snapshots
    GradientFogOffsets gfOff{};
    CubemapFogOffsets cfOff{};
    std::map<std::pair<CEntityInstance*, int>, GradientFogSnap> gfSnaps;
    std::map<std::pair<CEntityInstance*, int>, CubemapFogSnap> cfSnaps;
    std::map<CMaterial2*, EmissiveMaterialSnap> emissiveSnaps;
    ULONGLONG lastRescanMs = 0u;
    bool fogSuppressed = false;
};

Layer0State g_layer0{};
std::mutex g_layer0Mutex;

void ResolveGradientFogOffsets() {
    auto& o = g_layer0.gfOff;
    if (o.resolved) return;
    const auto& cached = g_clientDllOffsets.C_GradientFog;
    o.fogEnable = cached.m_bFogEnable;
    o.startDisabled = cached.m_bStartDisabled;
    o.heightFogEnabled = cached.m_bHeightFogEnabled;
    o.needsTextures = cached.m_bGradientFogNeedsTextures;
    o.strength = cached.m_flFogStrength;
    o.maxOpacity = cached.m_flFogMaxOpacity;

    for (const char* cls : {"C_GradientFog", "C_EnvGradientFog"}) {
        if (!o.fogEnable) schemaLiveOffset("client.dll", cls, "m_bIsEnabled", &o.fogEnable);
        if (!o.fogEnable) schemaLiveOffset("client.dll", cls, "m_bFogEnable", &o.fogEnable);
        if (!o.startDisabled) schemaLiveOffset("client.dll", cls, "m_bStartDisabled", &o.startDisabled);
        if (!o.heightFogEnabled) schemaLiveOffset("client.dll", cls, "m_bHeightFogEnabled", &o.heightFogEnabled);
        if (!o.needsTextures) schemaLiveOffset("client.dll", cls, "m_bGradientFogNeedsTextures", &o.needsTextures);
        if (!o.strength) schemaLiveOffset("client.dll", cls, "m_flFogStrength", &o.strength);
        if (!o.maxOpacity) schemaLiveOffset("client.dll", cls, "m_flFogMaxOpacity", &o.maxOpacity);
    }
    if (o.fogEnable || o.maxOpacity || o.strength) {
        o.resolved = true;
    }
}

void ResolveCubemapFogOffsets() {
    auto& o = g_layer0.cfOff;
    if (o.resolved) return;
    for (const char* cls : {"C_EnvCubemapFog", "env_cubemap_fog"}) {
        if (!o.active) schemaLiveOffset("client.dll", cls, "m_bActive", &o.active);
        if (!o.startDisabled) schemaLiveOffset("client.dll", cls, "m_bStartDisabled", &o.startDisabled);
        if (!o.maxOpacity) schemaLiveOffset("client.dll", cls, "m_flFogMaxOpacity", &o.maxOpacity);
        if (!o.startDistance) schemaLiveOffset("client.dll", cls, "m_flStartDistance", &o.startDistance);
        if (!o.endDistance) schemaLiveOffset("client.dll", cls, "m_flEndDistance", &o.endDistance);
        if (!o.heightFogEnabled) schemaLiveOffset("client.dll", cls, "m_bHeightFogEnabled", &o.heightFogEnabled);
    }
    if (o.active || o.maxOpacity || o.endDistance || o.startDisabled) {
        o.resolved = true;
    }
}

void ApplyFrostSuppression(bool suppress) {
    EnsureFrostPackHook();
    g_rtFrostSuppressed.store(suppress, std::memory_order_relaxed);

    if (!g_layer0.frostCvarResolved && SOURCESDK::CS2::g_pCVar) {
        g_layer0.frostCvarResolved = true;
        for (SOURCESDK::uint32 i = 0; i < SOURCESDK_CS2_MAX_VALID_CVARS; ++i) {
            SOURCESDK::CS2::Cvar_s* cvar = SOURCESDK::CS2::g_pCVar->GetCvar(i);
            if (!cvar) break;
            if (cvar->m_pszName && std::strcmp(cvar->m_pszName, "r_csgo_frost_force") == 0) {
                if (cvar->m_eVarType == SOURCESDK::CS2::EConVarType_Int32) {
                    g_layer0.frostCvar = cvar;
                    g_layer0.frostCvarIndex = i;
                }
                break;
            }
        }
    }

    if (!g_layer0.frostCvar || !SOURCESDK::CS2::g_pCVar) return;
    if (suppress && !g_layer0.frostCvarHeld) {
        g_layer0.frostOriginalValue = g_layer0.frostCvar->m_Value.m_i32Value;
        g_layer0.frostCvarHeld = true;
        if (g_layer0.frostCvar->m_Value.m_i32Value != 0) {
            SOURCESDK::CS2::CVValue_t oldVal{};
            SOURCESDK::CS2::CVValue_t newVal{};
            oldVal.m_i32Value = g_layer0.frostCvar->m_Value.m_i32Value;
            newVal.m_i32Value = 0;
            g_layer0.frostCvar->m_Value.m_i32Value = 0;
            ++g_layer0.frostCvar->m_iTimesChanged;
            SOURCESDK::CS2::ConVarHandle handle;
            handle.Set(g_layer0.frostCvarIndex);
            SOURCESDK::CS2::g_pCVar->CallChangeCallback(handle, 0, &newVal, &oldVal);
        }
    } else if (!suppress && g_layer0.frostCvarHeld) {
        if (g_layer0.frostCvar->m_Value.m_i32Value != g_layer0.frostOriginalValue) {
            SOURCESDK::CS2::CVValue_t oldVal{};
            SOURCESDK::CS2::CVValue_t newVal{};
            oldVal.m_i32Value = g_layer0.frostCvar->m_Value.m_i32Value;
            newVal.m_i32Value = g_layer0.frostOriginalValue;
            g_layer0.frostCvar->m_Value.m_i32Value = g_layer0.frostOriginalValue;
            ++g_layer0.frostCvar->m_iTimesChanged;
            SOURCESDK::CS2::ConVarHandle handle;
            handle.Set(g_layer0.frostCvarIndex);
            SOURCESDK::CS2::g_pCVar->CallChangeCallback(handle, 0, &newVal, &oldVal);
        }
        g_layer0.frostCvarHeld = false;
    }
}

bool EntityStillLive(CEntityInstance* target, const char* const* classes, size_t classCount) {
    if (!target || !g_pEntityList || !*g_pEntityList || !g_GetEntityFromIndex) return false;
    const int highest = GetHighestEntityIndex();
    for (int i = 0; i <= highest; ++i) {
        auto* ent = static_cast<CEntityInstance*>(g_GetEntityFromIndex(*g_pEntityList, i));
        if (ent == target && WorldEntity_Matches(ent, classes, classCount)) {
            return true;
        }
    }
    return false;
}

void RestoreAllFogEntities() {
    if (!g_layer0.gfSnaps.empty()) {
        const auto& o = g_layer0.gfOff;
        for (const auto& kv : g_layer0.gfSnaps) {
            CEntityInstance* ent = kv.first.first;
            const auto& snap = kv.second;
            if (!snap.taken || !EntityStillLive(ent, kGradientFogClasses,
                                                sizeof(kGradientFogClasses) / sizeof(kGradientFogClasses[0]))) {
                continue;
            }
            auto* base = reinterpret_cast<unsigned char*>(ent);
            SehWriteField(base, o.fogEnable, snap.fogEnable);
            SehWriteField(base, o.startDisabled, snap.startDisabled);
            SehWriteField(base, o.heightFogEnabled, snap.heightFogEnabled);
            SehWriteField(base, o.strength, snap.strength);
            SehWriteField(base, o.maxOpacity, snap.maxOpacity);
            if (o.needsTextures) SehWriteField(base, o.needsTextures, true);
        }
        g_layer0.gfSnaps.clear();
    }

    if (!g_layer0.cfSnaps.empty()) {
        const auto& o = g_layer0.cfOff;
        for (const auto& kv : g_layer0.cfSnaps) {
            CEntityInstance* ent = kv.first.first;
            const auto& snap = kv.second;
            if (!snap.taken || !EntityStillLive(ent, kCubemapFogClasses,
                                                sizeof(kCubemapFogClasses) / sizeof(kCubemapFogClasses[0]))) {
                continue;
            }
            auto* base = reinterpret_cast<unsigned char*>(ent);
            SehWriteField(base, o.active, snap.active);
            SehWriteField(base, o.startDisabled, snap.startDisabled);
            SehWriteField(base, o.heightFogEnabled, snap.heightFogEnabled);
            SehWriteField(base, o.maxOpacity, snap.maxOpacity);
            SehWriteField(base, o.startDistance, snap.startDistance);
            SehWriteField(base, o.endDistance, snap.endDistance);
        }
        g_layer0.cfSnaps.clear();
    }
    g_layer0.fogSuppressed = false;
}

void SuppressAllFogEntities() {
    if (!g_pEntityList || !*g_pEntityList || !g_GetEntityFromIndex) return;
    ResolveGradientFogOffsets();
    ResolveCubemapFogOffsets();

    const int highest = GetHighestEntityIndex();
    for (int i = 0; i <= highest; ++i) {
        auto* ent = static_cast<CEntityInstance*>(g_GetEntityFromIndex(*g_pEntityList, i));
        if (!ent) continue;

        if (WorldEntity_Matches(ent, kGradientFogClasses,
                                sizeof(kGradientFogClasses) / sizeof(kGradientFogClasses[0]))) {
            const auto& o = g_layer0.gfOff;
            if (o.fogEnable || o.maxOpacity || o.strength) {
                const auto key = std::make_pair(ent, ent->GetHandle().ToInt());
                auto& snap = g_layer0.gfSnaps[key];
                auto* base = reinterpret_cast<unsigned char*>(ent);
                if (!snap.taken) {
                    SehReadField(base, o.fogEnable, &snap.fogEnable);
                    SehReadField(base, o.startDisabled, &snap.startDisabled);
                    SehReadField(base, o.heightFogEnabled, &snap.heightFogEnabled);
                    SehReadField(base, o.strength, &snap.strength);
                    SehReadField(base, o.maxOpacity, &snap.maxOpacity);
                    snap.taken = true;
                }
                SehWriteField(base, o.fogEnable, false);
                SehWriteField(base, o.startDisabled, true);
                SehWriteField(base, o.heightFogEnabled, false);
                SehWriteField(base, o.strength, 0.0f);
                SehWriteField(base, o.maxOpacity, 0.0f);
                if (o.needsTextures) SehWriteField(base, o.needsTextures, true);
            }
        } else if (WorldEntity_Matches(ent, kCubemapFogClasses,
                                       sizeof(kCubemapFogClasses) / sizeof(kCubemapFogClasses[0]))) {
            const auto& o = g_layer0.cfOff;
            if (o.active || o.maxOpacity || o.endDistance || o.startDisabled) {
                const auto key = std::make_pair(ent, ent->GetHandle().ToInt());
                auto& snap = g_layer0.cfSnaps[key];
                auto* base = reinterpret_cast<unsigned char*>(ent);
                if (!snap.taken) {
                    SehReadField(base, o.active, &snap.active);
                    SehReadField(base, o.startDisabled, &snap.startDisabled);
                    SehReadField(base, o.heightFogEnabled, &snap.heightFogEnabled);
                    SehReadField(base, o.maxOpacity, &snap.maxOpacity);
                    SehReadField(base, o.startDistance, &snap.startDistance);
                    SehReadField(base, o.endDistance, &snap.endDistance);
                    snap.taken = true;
                }
                SehWriteField(base, o.active, false);
                SehWriteField(base, o.startDisabled, true);
                SehWriteField(base, o.heightFogEnabled, false);
                SehWriteField(base, o.maxOpacity, 0.0f);
                SehWriteField(base, o.startDistance, 1e7f);
                SehWriteField(base, o.endDistance, 1e7f);
            }
        }
    }
    g_layer0.fogSuppressed = true;
}

void RestoreFakeEmissiveMaterials() {
    if (g_layer0.emissiveSnaps.empty()) return;
    if (g_pCResourceSystem) {
        GetMaterialsArrayResult arr{};
        g_pCResourceSystem->GetMaterials(&arr);
        if (arr.pArrMaterials && arr.count > 0 && arr.count < 200000) {
            for (uint64_t i = 0; i < arr.count; ++i) {
                CMaterial2** slot = arr.pArrMaterials[i];
                CMaterial2* mat = slot ? *slot : nullptr;
                if (!mat) continue;
                const auto it = g_layer0.emissiveSnaps.find(mat);
                if (it == g_layer0.emissiveSnaps.end()) continue;
                bool touched = false;
                if (it->second.hasScale) {
                    if (float* p = SceneSystem_FindMaterialParam(mat, "g_flSelfIllumScale")) {
                        touched |= SehWriteFloatPtr(p, it->second.scale);
                    }
                }
                if (it->second.hasBrightness) {
                    if (float* p = SceneSystem_FindMaterialParam(mat, "g_flSelfIllumBrightness")) {
                        touched |= SehWriteFloatPtr(p, it->second.brightness);
                    }
                }
                if (touched) SceneSystem_UpdateMaterial(mat);
            }
        }
    }
    g_layer0.emissiveSnaps.clear();
}

void SuppressFakeEmissiveMaterials() {
    if (!g_pCResourceSystem) return;
    GetMaterialsArrayResult arr{};
    g_pCResourceSystem->GetMaterials(&arr);
    if (!arr.pArrMaterials || arr.count == 0 || arr.count >= 200000) return;

    char nameBuf[256]{};
    for (uint64_t i = 0; i < arr.count; ++i) {
        CMaterial2** slot = arr.pArrMaterials[i];
        CMaterial2* mat = slot ? *slot : nullptr;
        if (!mat || !SceneSystem_MaterialName(mat, nameBuf, sizeof(nameBuf))) continue;
        if (!IsFakeBakedEmissiveMaterial(nameBuf)) continue;

        auto& snap = g_layer0.emissiveSnaps[mat];
        bool touched = false;
        if (float* pScale = SceneSystem_FindMaterialParam(mat, "g_flSelfIllumScale")) {
            if (!snap.hasScale) {
                snap.hasScale = SehReadFloatPtr(pScale, &snap.scale);
            }
            float cur = 0.0f;
            if (SehReadFloatPtr(pScale, &cur) && cur != 0.0f) {
                touched |= SehWriteFloatPtr(pScale, 0.0f);
            }
        }
        if (float* pBright = SceneSystem_FindMaterialParam(mat, "g_flSelfIllumBrightness")) {
            if (!snap.hasBrightness) {
                snap.hasBrightness = SehReadFloatPtr(pBright, &snap.brightness);
            }
            float cur = 0.0f;
            if (SehReadFloatPtr(pBright, &cur) && cur != 0.0f) {
                touched |= SehWriteFloatPtr(pBright, 0.0f);
            }
        }
        if (touched) SceneSystem_UpdateMaterial(mat);
    }
}

// ============================================================================
// Render-Thread Suppression State, Null SRVs/CBs, CB Clone Cache & GlassGBuffer
// ============================================================================
constexpr uint32_t kCb3LightingSlot = 3u;
constexpr uint32_t kCb4ViewSlot = 4u;
constexpr uint32_t kCb2ProbeSlot = 2u;
constexpr uint32_t kSharedLightingSlot = 11u;
constexpr uint32_t kSharedFogSlot = 12u;
constexpr size_t   kMaxCachedCbClones = 32u;
constexpr size_t   kMaxPooledCbPairsPerSize = 32u;

struct CbBufferPair {
    ComPtr<ID3D11Buffer> rawPlain;
    ComPtr<ID3D11Buffer> cbClone;
};

struct CachedCbClone {
    CbBufferPair buffers{};
    uint32_t windowBytes = 0u;
    uint32_t allocBytes = 0u;
    uint64_t lastUsedOrder = 0u;
};

struct RenderSuppressionState {
    ComPtr<ID3D11Device> device;
    FrameBoundaryState boundary{};

    // Device-scoped immutable zero-lighting resources (preserved across OnResize!)
    ComPtr<ID3D11ShaderResourceView> nullBlackTex2DArraySrv;    // t1, t2
    ComPtr<ID3D11ShaderResourceView> nullNeutralBentNormalSrv;  // t3 = (0.5, 0.5, 1.0, 1.0)
    ComPtr<ID3D11ShaderResourceView> nullBlackTex3DSrv;         // probeSlot (1x1x6 black)
    ComPtr<ID3D11ShaderResourceView> nullWhiteTex3DSrv;         // probeOcclusionSlot (1x1x1 white)
    ComPtr<ID3D11ShaderResourceView> nullBlackCubeSrv;          // TextureCube (t0..t127)
    ComPtr<ID3D11ShaderResourceView> nullBlackCubeArraySrv;     // TextureCubeArray (t0..t127)
    ComPtr<ID3D11ShaderResourceView> nullLightRecordsSrv;       // 480B StructuredBuffer (lightSlot)
    ComPtr<ID3D11ShaderResourceView> nullClusterMaskSrv;        // t13 zeroed mask buffer
    ComPtr<ID3D11Buffer>             neutralProbeCb2;           // cb2[3600] valid 1-probe descriptor
    ComPtr<ID3D11Buffer>             staticZeroLightingCb11;    // b11 zero-lit rows (NaN-safe)
    ComPtr<ID3D11Buffer>             staticZeroFogCb12;         // b12 zeroed fog/AO rows

    // Polarity-aware hardware Z-tested frontmost glass pipeline states
    ComPtr<ID3D11DepthStencilState>  glassDssReversed; // GREATER_EQUAL, DepthWriteMask = ALL
    ComPtr<ID3D11DepthStencilState>  glassDssStandard; // LESS_EQUAL,    DepthWriteMask = ALL
    ComPtr<ID3D11BlendState>         glassBlendOpaque; // BlendEnable = FALSE, WriteMask = ALL
    ComPtr<ID3D11PixelShader>        glassCapturePsOverride; // optional 3-MRT glass PS from RtGBuffer

    // Resolution-dependent 1x GlassGBuffer targets:
    //   glassDepthTex       = non-shared R32_TYPELESS (BIND_DEPTH_STENCIL | BIND_SHADER_RESOURCE)
    //   glassDepthSharedTex = 1x R32_FLOAT SHARED_NTHANDLE (copied via PublishGlassDepthForSyncB)
    ComPtr<ID3D11Texture2D>          glassDepthTex;
    ComPtr<ID3D11DepthStencilView>   glassDepthDsv;
    ComPtr<ID3D11ShaderResourceView> glassDepthSrv;
    ComPtr<ID3D11Texture2D>          glassDepthSharedTex;
    ComPtr<ID3D11Texture2D>          glassTintOpacityTex;
    ComPtr<ID3D11RenderTargetView>   glassTintOpacityRtv;
    ComPtr<ID3D11ShaderResourceView> glassTintOpacitySrv;
    ComPtr<ID3D11Texture2D>          glassNormalRoughTex;
    ComPtr<ID3D11RenderTargetView>   glassNormalRoughRtv;
    ComPtr<ID3D11ShaderResourceView> glassNormalRoughSrv;
    ComPtr<ID3D11Texture2D>          glassMotionTex;
    ComPtr<ID3D11RenderTargetView>   glassMotionRtv;
    ComPtr<ID3D11ShaderResourceView> glassMotionSrv;
    GlassGBufferViews                glassViews{};

    // Persistent GPU buffer pool keyed by windowBytes (eliminates per-frame CreateBuffer churn).
    // Returned on EndPresent; GPU buffers released ONLY in Shutdown() / device change.
    std::unordered_map<uint32_t, std::vector<CbBufferPair>> cbBufferPool;
    // Per-frame lookup maps keyed by (ID3D11Buffer*, mutationEpoch, firstConst, numConsts).
    std::unordered_map<CbCloneCacheKey, CachedCbClone, CbCloneCacheKeyHash> cb3Cache;
    std::unordered_map<CbCloneCacheKey, CachedCbClone, CbCloneCacheKeyHash> cb4Cache;
    uint64_t cbUseOrder = 0u;
    bool glassClearedThisFrame = false;
    bool postCompressedHdrFromTonemap = false;
};

RenderSuppressionState g_rt{};
std::atomic<bool> g_suppressionEnabledAtomic{false};
std::atomic<bool> g_nativePostCompressedHdr{false};
std::mutex g_mutationMutex;
CbBufferMutationTracker g_cbMutations;

void CloseSharedHandleSafe(HANDLE& h) {
    if (h != nullptr) {
        CloseHandle(h);
        h = nullptr;
    }
}

void ReturnCbPairToPool(uint32_t windowBytes, CbBufferPair&& pair) {
    if (!pair.rawPlain || !pair.cbClone || windowBytes == 0u) return;
    auto& bucket = g_rt.cbBufferPool[windowBytes];
    if (bucket.size() < kMaxPooledCbPairsPerSize) {
        bucket.push_back(std::move(pair));
    }
}

void RecycleActiveCbCachesToPool() {
    for (auto& kv : g_rt.cb3Cache) {
        ReturnCbPairToPool(kv.second.allocBytes, std::move(kv.second.buffers));
    }
    g_rt.cb3Cache.clear();
    for (auto& kv : g_rt.cb4Cache) {
        ReturnCbPairToPool(kv.second.allocBytes, std::move(kv.second.buffers));
    }
    g_rt.cb4Cache.clear();
}

void ReleaseGlassGBuffer() {
    CloseSharedHandleSafe(g_rt.glassViews.sharedDepthHandle);
    CloseSharedHandleSafe(g_rt.glassViews.sharedTintOpacityHandle);
    CloseSharedHandleSafe(g_rt.glassViews.sharedNormalRoughHandle);
    CloseSharedHandleSafe(g_rt.glassViews.sharedMotionHandle);

    g_rt.glassDepthSrv.Reset();
    g_rt.glassDepthDsv.Reset();
    g_rt.glassDepthTex.Reset();
    g_rt.glassDepthSharedTex.Reset();
    g_rt.glassTintOpacitySrv.Reset();
    g_rt.glassTintOpacityRtv.Reset();
    g_rt.glassTintOpacityTex.Reset();
    g_rt.glassNormalRoughSrv.Reset();
    g_rt.glassNormalRoughRtv.Reset();
    g_rt.glassNormalRoughTex.Reset();
    g_rt.glassMotionSrv.Reset();
    g_rt.glassMotionRtv.Reset();
    g_rt.glassMotionTex.Reset();
    g_rt.glassViews = GlassGBufferViews{};
    g_rt.glassClearedThisFrame = false;
}

void ReleaseAllGpuResources() {
    ReleaseGlassGBuffer();
    g_rt.cb3Cache.clear();
    g_rt.cb4Cache.clear();
    g_rt.cbBufferPool.clear();
    g_rt.nullBlackTex2DArraySrv.Reset();
    g_rt.nullNeutralBentNormalSrv.Reset();
    g_rt.nullBlackTex3DSrv.Reset();
    g_rt.nullWhiteTex3DSrv.Reset();
    g_rt.nullBlackCubeSrv.Reset();
    g_rt.nullBlackCubeArraySrv.Reset();
    g_rt.nullLightRecordsSrv.Reset();
    g_rt.nullClusterMaskSrv.Reset();
    g_rt.neutralProbeCb2.Reset();
    g_rt.staticZeroLightingCb11.Reset();
    g_rt.staticZeroFogCb12.Reset();
    g_rt.glassDssReversed.Reset();
    g_rt.glassDssStandard.Reset();
    g_rt.glassBlendOpaque.Reset();
    g_rt.glassCapturePsOverride.Reset();
    g_rt.postCompressedHdrFromTonemap = false;
    g_nativePostCompressedHdr.store(false, std::memory_order_relaxed);
    g_rt.device.Reset();
}

uint16_t FloatToHalfSimple(float value) {
    uint32_t bits = 0u;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t sign = (bits >> 16u) & 0x8000u;
    const int exp = int((bits >> 23u) & 0xFFu) - 127 + 15;
    const uint32_t mant = (bits >> 13u) & 0x03FFu;
    if (exp <= 0) return uint16_t(sign);
    if (exp >= 31) return uint16_t(sign | 0x7C00u);
    return uint16_t(sign | (uint32_t(exp) << 10u) | mant);
}

bool CreateSharedTex2D(ID3D11Device* device, uint32_t width, uint32_t height, DXGI_FORMAT fmt,
                       UINT bindFlags, ComPtr<ID3D11Texture2D>& outTex, HANDLE& outHandle) {
    RenderPrivateTextureScope privateScope;
    outTex.Reset();
    CloseSharedHandleSafe(outHandle);

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1u;
    desc.ArraySize = 1u;
    desc.Format = fmt;
    desc.SampleDesc.Count = 1u;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = bindFlags;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

    if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &outTex))) {
        ComPtr<IDXGIResource1> dxgiRes;
        if (SUCCEEDED(outTex.As(&dxgiRes))) {
            dxgiRes->CreateSharedHandle(
                nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                nullptr, &outHandle);
        }
        return true;
    }

    // Graceful fallback without SHARED_NTHANDLE if adapter/driver rejects shared depth/format.
    desc.MiscFlags = 0u;
    return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &outTex));
}

bool EnsureNullResources(ID3D11Device* device) {
    if (!device) return false;
    if (g_rt.device.Get() != device) {
        ReleaseAllGpuResources();
        g_rt.device = device;
    }
    if (g_rt.nullBlackTex2DArraySrv && g_rt.glassDssReversed && g_rt.glassDssStandard) {
        return true;
    }

    RenderPrivateTextureScope privateScope;

    // 1. 1x1x1 black Texture2DArray (t1, t2) & neutral bent-normal Texture2DArray (t3 = (0.5, 0.5, 1.0, 1.0))
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 1u;
        td.Height = 1u;
        td.MipLevels = 1u;
        td.ArraySize = 1u;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        const uint16_t blackHalf[4] = {0u, 0u, 0u, 0u};
        D3D11_SUBRESOURCE_DATA initBlack{blackHalf, sizeof(blackHalf), sizeof(blackHalf)};
        ComPtr<ID3D11Texture2D> blackTex;
        D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = td.Format;
        srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        srv.Texture2DArray.MipLevels = 1u;
        srv.Texture2DArray.ArraySize = 1u;
        if (FAILED(device->CreateTexture2D(&td, &initBlack, &blackTex)) ||
            FAILED(device->CreateShaderResourceView(blackTex.Get(), &srv, &g_rt.nullBlackTex2DArraySrv))) {
            return false;
        }

        const uint16_t neutralHalf[4] = {
            FloatToHalfSimple(0.5f), FloatToHalfSimple(0.5f),
            FloatToHalfSimple(1.0f), FloatToHalfSimple(1.0f)};
        D3D11_SUBRESOURCE_DATA initNeutral{neutralHalf, sizeof(neutralHalf), sizeof(neutralHalf)};
        ComPtr<ID3D11Texture2D> neutralTex;
        if (FAILED(device->CreateTexture2D(&td, &initNeutral, &neutralTex)) ||
            FAILED(device->CreateShaderResourceView(neutralTex.Get(), &srv, &g_rt.nullNeutralBentNormalSrv))) {
            return false;
        }
    }

    // 2. 1x1x6 black Texture3D (probeSlot) & 1x1x1 white Texture3D (probeOcclusionSlot = 1.0 NaN guard)
    {
        D3D11_TEXTURE3D_DESC td{};
        td.Width = 1u;
        td.Height = 1u;
        td.Depth = 6u;
        td.MipLevels = 1u;
        td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        const float blackVol[6 * 4] = {};
        D3D11_SUBRESOURCE_DATA initBlack{blackVol, 16u, 16u};
        ComPtr<ID3D11Texture3D> blackVolTex;
        if (FAILED(device->CreateTexture3D(&td, &initBlack, &blackVolTex)) ||
            FAILED(device->CreateShaderResourceView(blackVolTex.Get(), nullptr, &g_rt.nullBlackTex3DSrv))) {
            return false;
        }

        td.Depth = 1u;
        const float whiteVol[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        D3D11_SUBRESOURCE_DATA initWhite{whiteVol, 16u, 16u};
        ComPtr<ID3D11Texture3D> whiteVolTex;
        if (FAILED(device->CreateTexture3D(&td, &initWhite, &whiteVolTex)) ||
            FAILED(device->CreateShaderResourceView(whiteVolTex.Get(), nullptr, &g_rt.nullWhiteTex3DSrv))) {
            return false;
        }
    }

    // 3. 1x1x6 black TextureCube & TextureCubeArray (covers all cube slots across t0..t127!)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 1u;
        td.Height = 1u;
        td.MipLevels = 1u;
        td.ArraySize = 6u;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;

        const uint16_t blackFace[4] = {0u, 0u, 0u, 0u};
        D3D11_SUBRESOURCE_DATA faces[6]{};
        for (int f = 0; f < 6; ++f) {
            faces[f].pSysMem = blackFace;
            faces[f].SysMemPitch = sizeof(blackFace);
            faces[f].SysMemSlicePitch = sizeof(blackFace);
        }
        ComPtr<ID3D11Texture2D> cubeTex;
        if (FAILED(device->CreateTexture2D(&td, faces, &cubeTex))) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC cubeSrv{};
        cubeSrv.Format = td.Format;
        cubeSrv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
        cubeSrv.TextureCube.MipLevels = 1u;
        if (FAILED(device->CreateShaderResourceView(cubeTex.Get(), &cubeSrv, &g_rt.nullBlackCubeSrv))) {
            return false;
        }

        D3D11_SHADER_RESOURCE_VIEW_DESC arrSrv{};
        arrSrv.Format = td.Format;
        arrSrv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
        arrSrv.TextureCubeArray.MipLevels = 1u;
        arrSrv.TextureCubeArray.NumCubes = 1u;
        if (FAILED(device->CreateShaderResourceView(cubeTex.Get(), &arrSrv, &g_rt.nullBlackCubeArraySrv))) {
            return false;
        }
    }

    // 4. 1-element zeroed 480-byte StructuredBuffer (lightSlot) & zeroed cluster mask buffer (t13)
    {
        std::array<uint8_t, kSuppressionLightRecordBytes> zeroLight{};
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = kSuppressionLightRecordBytes;
        bd.Usage = D3D11_USAGE_IMMUTABLE;
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        bd.StructureByteStride = kSuppressionLightRecordBytes;
        D3D11_SUBRESOURCE_DATA init{zeroLight.data(), 0u, 0u};
        ComPtr<ID3D11Buffer> lightBuf;
        D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_UNKNOWN;
        srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        srv.Buffer.NumElements = 1u;
        if (FAILED(device->CreateBuffer(&bd, &init, &lightBuf)) ||
            FAILED(device->CreateShaderResourceView(lightBuf.Get(), &srv, &g_rt.nullLightRecordsSrv))) {
            return false;
        }

        std::array<uint32_t, 64u> zeroMask{};
        D3D11_BUFFER_DESC mbd{};
        mbd.ByteWidth = UINT(zeroMask.size() * sizeof(uint32_t));
        mbd.Usage = D3D11_USAGE_IMMUTABLE;
        mbd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA minit{zeroMask.data(), 0u, 0u};
        ComPtr<ID3D11Buffer> maskBuf;
        D3D11_SHADER_RESOURCE_VIEW_DESC msrv{};
        msrv.Format = DXGI_FORMAT_R32_UINT;
        msrv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        msrv.Buffer.NumElements = UINT(zeroMask.size());
        if (FAILED(device->CreateBuffer(&mbd, &minit, &maskBuf)) ||
            FAILED(device->CreateShaderResourceView(maskBuf.Get(), &msrv, &g_rt.nullClusterMaskSrv))) {
            return false;
        }
    }

    // 5. Immutable neutralProbeCb2 (3600 rows = 57.6 KB), staticZeroLightingCb11 (1992 rows), staticZeroFogCb12 (64 rows)
    {
        std::vector<float> cb2(kSuppressionProbeCb2Rows * 4u, 0.0f);
        constexpr float kInvExtent = 1.0f / 65536.0f;
        // Volume rows 0..6 matching Relight::PackProbe([-32768..+32768], 1)
        cb2[0 * 4 + 0] = kInvExtent; cb2[0 * 4 + 3] = 0.5f;
        cb2[1 * 4 + 1] = kInvExtent; cb2[1 * 4 + 3] = 0.5f;
        cb2[2 * 4 + 2] = kInvExtent; cb2[2 * 4 + 3] = 0.5f;
        cb2[3 * 4 + 0] = 0.5f; cb2[3 * 4 + 1] = 0.5f; cb2[3 * 4 + 2] = 0.5f / 6.0f;
        cb2[4 * 4 + 0] = 0.5f; cb2[4 * 4 + 1] = 0.5f; cb2[4 * 4 + 2] = 0.5f / 6.0f;
        cb2[5 * 4 + 0] = 1.0f; cb2[5 * 4 + 1] = 1.0f; cb2[5 * 4 + 2] = 1.0f;
        cb2[6 * 4 + 0] = 1.0f; cb2[6 * 4 + 1] = 1.0f; cb2[6 * 4 + 2] = 1.0f;

        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = UINT(cb2.size() * sizeof(float));
        bd.Usage = D3D11_USAGE_IMMUTABLE;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA init{cb2.data(), 0u, 0u};
        if (FAILED(device->CreateBuffer(&bd, &init, &g_rt.neutralProbeCb2))) return false;

        const uint32_t cb11Bytes = AlignCbWindowBytes256(kSuppressionOwnedCb3Rows * 16u);
        std::vector<uint8_t> cb11(cb11Bytes, 0u);
        for (const auto& patch : BuildZeroLitCb3Patches(kSuppressionOwnedCb3Rows * 16u, true)) {
            std::memcpy(cb11.data() + patch.offsetBytes, patch.values, patch.sizeBytes);
        }
        bd.ByteWidth = cb11Bytes;
        init.pSysMem = cb11.data();
        if (FAILED(device->CreateBuffer(&bd, &init, &g_rt.staticZeroLightingCb11))) return false;

        std::array<uint8_t, 64u * 16u> cb12{};
        bd.ByteWidth = UINT(cb12.size());
        init.pSysMem = cb12.data();
        if (FAILED(device->CreateBuffer(&bd, &init, &g_rt.staticZeroFogCb12))) return false;
    }

    // 6. Polarity-aware frontmost GlassGBuffer DepthStencilStates & opaque BlendState
    {
        auto makeDss = [&](bool reversed, ComPtr<ID3D11DepthStencilState>& outDss) -> bool {
            const GlassDepthPolicy pol = ComputeGlassDepthPolicy(reversed);
            D3D11_DEPTH_STENCIL_DESC ds{};
            ds.DepthEnable = pol.depthEnable ? TRUE : FALSE;
            ds.DepthWriteMask = pol.depthWriteAll ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
            ds.DepthFunc = pol.useGreaterEqual ? D3D11_COMPARISON_GREATER_EQUAL : D3D11_COMPARISON_LESS_EQUAL;
            ds.StencilEnable = FALSE;
            return SUCCEEDED(device->CreateDepthStencilState(&ds, &outDss));
        };
        if (!makeDss(true, g_rt.glassDssReversed) || !makeDss(false, g_rt.glassDssStandard)) {
            return false;
        }

        D3D11_BLEND_DESC blend{};
        blend.IndependentBlendEnable = FALSE;
        blend.RenderTarget[0].BlendEnable = FALSE;
        blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(device->CreateBlendState(&blend, &g_rt.glassBlendOpaque))) return false;
    }

    return true;
}

bool EnsureGlassGBuffer(ID3D11Device* device, uint32_t width, uint32_t height, bool reversedDepth) {
    if (!device || width == 0u || height == 0u) return false;
    if (g_rt.glassDepthTex && g_rt.glassViews.width == width && g_rt.glassViews.height == height) {
        g_rt.glassViews.reversedDepth = reversedDepth;
        return true;
    }

    ReleaseGlassGBuffer();

    // D3D11 forbids combining D3D11_BIND_DEPTH_STENCIL with D3D11_RESOURCE_MISC_SHARED_NTHANDLE.
    // Allocate glassDepthTex as non-shared R32_TYPELESS (DSV + SRV), and pair it with a
    // separate 1x R32_FLOAT SHARED_NTHANDLE texture populated via PublishGlassDepthForSyncB().
    {
        RenderPrivateTextureScope privateScope;
        D3D11_TEXTURE2D_DESC dd{};
        dd.Width = width;
        dd.Height = height;
        dd.MipLevels = 1u;
        dd.ArraySize = 1u;
        dd.Format = DXGI_FORMAT_R32_TYPELESS;
        dd.SampleDesc.Count = 1u;
        dd.Usage = D3D11_USAGE_DEFAULT;
        dd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        dd.MiscFlags = 0u;
        if (FAILED(device->CreateTexture2D(&dd, nullptr, &g_rt.glassDepthTex))) {
            ReleaseGlassGBuffer();
            return false;
        }
    }
    D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
    dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
    dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    D3D11_SHADER_RESOURCE_VIEW_DESC depthSrvDesc{};
    depthSrvDesc.Format = DXGI_FORMAT_R32_FLOAT;
    depthSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    depthSrvDesc.Texture2D.MipLevels = 1u;
    if (FAILED(device->CreateDepthStencilView(g_rt.glassDepthTex.Get(), &dsvDesc, &g_rt.glassDepthDsv)) ||
        FAILED(device->CreateShaderResourceView(g_rt.glassDepthTex.Get(), &depthSrvDesc, &g_rt.glassDepthSrv))) {
        ReleaseGlassGBuffer();
        return false;
    }

    if (!CreateSharedTex2D(device, width, height, DXGI_FORMAT_R32_FLOAT,
                           D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET,
                           g_rt.glassDepthSharedTex, g_rt.glassViews.sharedDepthHandle)) {
        ReleaseGlassGBuffer();
        return false;
    }

    auto makeColorTarget = [&](DXGI_FORMAT fmt, ComPtr<ID3D11Texture2D>& tex,
                               ComPtr<ID3D11RenderTargetView>& rtv,
                               ComPtr<ID3D11ShaderResourceView>& srv,
                               HANDLE& sharedHandle) -> bool {
        if (!CreateSharedTex2D(device, width, height, fmt,
                               D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                               tex, sharedHandle)) {
            return false;
        }
        return SUCCEEDED(device->CreateRenderTargetView(tex.Get(), nullptr, &rtv)) &&
               SUCCEEDED(device->CreateShaderResourceView(tex.Get(), nullptr, &srv));
    };

    if (!makeColorTarget(DXGI_FORMAT_R16G16B16A16_FLOAT, g_rt.glassTintOpacityTex,
                         g_rt.glassTintOpacityRtv, g_rt.glassTintOpacitySrv,
                         g_rt.glassViews.sharedTintOpacityHandle) ||
        !makeColorTarget(DXGI_FORMAT_R16G16B16A16_FLOAT, g_rt.glassNormalRoughTex,
                         g_rt.glassNormalRoughRtv, g_rt.glassNormalRoughSrv,
                         g_rt.glassViews.sharedNormalRoughHandle) ||
        !makeColorTarget(DXGI_FORMAT_R16G16_FLOAT, g_rt.glassMotionTex,
                         g_rt.glassMotionRtv, g_rt.glassMotionSrv,
                         g_rt.glassViews.sharedMotionHandle)) {
        ReleaseGlassGBuffer();
        return false;
    }

    g_rt.glassViews.depthTex = g_rt.glassDepthTex.Get();
    g_rt.glassViews.depthDsv = g_rt.glassDepthDsv.Get();
    g_rt.glassViews.depthSrv = g_rt.glassDepthSrv.Get();
    g_rt.glassViews.depthSharedTex = g_rt.glassDepthSharedTex.Get();
    g_rt.glassViews.tintOpacityTex = g_rt.glassTintOpacityTex.Get();
    g_rt.glassViews.tintOpacityRtv = g_rt.glassTintOpacityRtv.Get();
    g_rt.glassViews.tintOpacitySrv = g_rt.glassTintOpacitySrv.Get();
    g_rt.glassViews.normalRoughTex = g_rt.glassNormalRoughTex.Get();
    g_rt.glassViews.normalRoughRtv = g_rt.glassNormalRoughRtv.Get();
    g_rt.glassViews.normalRoughSrv = g_rt.glassNormalRoughSrv.Get();
    g_rt.glassViews.motionTex = g_rt.glassMotionTex.Get();
    g_rt.glassViews.motionRtv = g_rt.glassMotionRtv.Get();
    g_rt.glassViews.motionSrv = g_rt.glassMotionSrv.Get();
    g_rt.glassViews.width = width;
    g_rt.glassViews.height = height;
    g_rt.glassViews.reversedDepth = reversedDepth;
    g_rt.glassViews.hasGlassDrawsThisFrame = false;
    return true;
}

void ReadDebugName(ID3D11DeviceChild* obj, char* outBuf, size_t outCap) {
    if (!outBuf || outCap == 0u) return;
    outBuf[0] = '\0';
    if (!obj) return;
    UINT bytes = UINT(outCap - 1u);
    if (SUCCEEDED(obj->GetPrivateData(kD3dDebugObjectNameGuid, &bytes, outBuf))) {
        outBuf[std::min<size_t>(bytes, outCap - 1u)] = '\0';
    }
}

uint32_t GetOrClassifyShaderFamily(ID3D11VertexShader* vs, ID3D11PixelShader* ps) {
    uint32_t vsFamily = kFamilyNone;
    if (vs) {
        UINT sz = sizeof(vsFamily);
        if (FAILED(vs->GetPrivateData(kRtShaderFamilyTag, &sz, &vsFamily)) || sz != sizeof(vsFamily)) {
            char name[128]{};
            ReadDebugName(vs, name, sizeof(name));
            vsFamily = ClassifyShaderFamily(name, nullptr);
            vs->SetPrivateData(kRtShaderFamilyTag, sizeof(vsFamily), &vsFamily);
        }
    }
    uint32_t psFamily = kFamilyNone;
    if (ps) {
        UINT sz = sizeof(psFamily);
        if (FAILED(ps->GetPrivateData(kRtShaderFamilyTag, &sz, &psFamily)) || sz != sizeof(psFamily)) {
            char name[128]{};
            ReadDebugName(ps, name, sizeof(name));
            psFamily = ClassifyShaderFamily(nullptr, name);
            ps->SetPrivateData(kRtShaderFamilyTag, sizeof(psFamily), &psFamily);
        }
    }
    return vsFamily | psFamily;
}

BoundaryShaderKind GetOrClassifyBoundaryKind(ID3D11PixelShader* ps) {
    if (!ps) return BoundaryShaderKind::None;
    uint8_t cached = 0u;
    UINT sz = sizeof(cached);
    if (SUCCEEDED(ps->GetPrivateData(kRtBoundaryKindTag, &sz, &cached)) && sz == sizeof(cached)) {
        return static_cast<BoundaryShaderKind>(cached);
    }
    char name[128]{};
    ReadDebugName(ps, name, sizeof(name));
    const BoundaryShaderKind kind = ClassifyBoundaryShader(name);
    cached = static_cast<uint8_t>(kind);
    ps->SetPrivateData(kRtBoundaryKindTag, sizeof(cached), &cached);
    return kind;
}

bool SamplesLargeSkyEffectCube(ID3D11DeviceContext* ctx, const D3D11_VIEWPORT& vp) {
    if (!ctx || vp.MinDepth < 0.95f - 1e-5f) return false;
    ComPtr<ID3D11ShaderResourceView> srv;
    ctx->PSGetShaderResources(12u, 1u, &srv);
    if (!srv) return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    srv->GetDesc(&sd);
    if (sd.ViewDimension != D3D11_SRV_DIMENSION_TEXTURECUBE &&
        sd.ViewDimension != D3D11_SRV_DIMENSION_TEXTURECUBEARRAY) {
        return false;
    }
    ComPtr<ID3D11Resource> res;
    srv->GetResource(&res);
    ComPtr<ID3D11Texture2D> tex;
    if (!res || FAILED(res.As(&tex))) return false;
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    return td.Width >= 256u && td.Height >= 256u;
}

ID3D11Buffer* AcquireZeroedCb3WindowClone(
    ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Buffer* nativeBuf,
    uint32_t firstConst, uint32_t numConsts, const RtSuppressionConfig& cfg,
    bool includeProbeTransform, uint32_t& outWindowConsts) {
    outWindowConsts = 0u;
    if (!device || !ctx || !nativeBuf) return nullptr;
    const uint8_t profileMask = static_cast<uint8_t>(
        cfg.Cb3ProfileMask() | ((cfg.suppressSun && includeProbeTransform) ? 16u : 0u));
    if (profileMask == 0u) return nullptr;

    D3D11_BUFFER_DESC desc{};
    nativeBuf->GetDesc(&desc);
    const CbCopyBox box = ComputeCbWindowBox(desc.ByteWidth, firstConst, numConsts);
    if (!box.valid) return nullptr;

    uint64_t epoch = 0u;
    {
        std::lock_guard<std::mutex> lock(g_mutationMutex);
        epoch = g_cbMutations.EpochOf(reinterpret_cast<uintptr_t>(nativeBuf));
    }

    const CbCloneCacheKey key{
        reinterpret_cast<uintptr_t>(nativeBuf),
        epoch,
        firstConst,
        box.windowBytes / 16u,
        profileMask,
    };

    auto& cache = g_rt.cb3Cache;
    auto it = cache.find(key);
    if (it != cache.end() && it->second.buffers.cbClone) {
        it->second.lastUsedOrder = ++g_rt.cbUseOrder;
        outWindowConsts = it->second.allocBytes / 16u;
        return it->second.buffers.cbClone.Get();
    }

    // Bounded LRU eviction recycles GPU buffers back into cbBufferPool (zero allocation churn!).
    if (cache.size() >= kMaxCachedCbClones) {
        auto oldest = cache.begin();
        for (auto iter = cache.begin(); iter != cache.end(); ++iter) {
            if (iter->second.lastUsedOrder < oldest->second.lastUsedOrder) {
                oldest = iter;
            }
        }
        ReturnCbPairToPool(oldest->second.allocBytes, std::move(oldest->second.buffers));
        cache.erase(oldest);
    }

    const uint32_t allocBytes = AlignCbWindowBytes256(box.windowBytes);
    if (allocBytes == 0u) return nullptr;

    CachedCbClone entry{};
    entry.windowBytes = box.windowBytes;
    entry.allocBytes = allocBytes;
    entry.lastUsedOrder = ++g_rt.cbUseOrder;

    // Pop pre-allocated (rawPlain, cbClone) pair from persistent device pool keyed by 256B-aligned size.
    auto poolIt = g_rt.cbBufferPool.find(allocBytes);
    if (poolIt != g_rt.cbBufferPool.end() && !poolIt->second.empty()) {
        entry.buffers = std::move(poolIt->second.back());
        poolIt->second.pop_back();
    } else {
        RenderPrivateTextureScope privateScope;
        std::vector<uint8_t> zeroInit(allocBytes, 0u);
        D3D11_SUBRESOURCE_DATA initData{zeroInit.data(), 0u, 0u};
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = allocBytes;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = 0u;
        if (FAILED(device->CreateBuffer(&bd, &initData, &entry.buffers.rawPlain))) return nullptr;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(device->CreateBuffer(&bd, &initData, &entry.buffers.cbClone))) return nullptr;
    }

    // Copy ONLY the active constant-buffer sub-window into offset 0 of rawPlain, and zero any
    // <256B alignment tail so recycled pooled buffers never retain stale bytes past windowBytes.
    const D3D11_BOX srcBox{box.leftByte, 0u, 0u, box.rightByte, 1u, 1u};
    ctx->CopySubresourceRegion(entry.buffers.rawPlain.Get(), 0u, 0u, 0u, 0u, nativeBuf, 0u, &srcBox);
    if (allocBytes > box.windowBytes) {
        alignas(16) static const uint8_t kZeroTail[kD3d11Cb1AlignmentBytes]{};
        const D3D11_BOX tailBox{box.windowBytes, 0u, 0u, allocBytes, 1u, 1u};
        ctx->UpdateSubresource(entry.buffers.rawPlain.Get(), 0u, &tailBox, kZeroTail, 0u, 0u);
    }

    const std::vector<CbRowPatch> patches =
        BuildSelectiveCb3Patches(box.windowBytes, cfg, includeProbeTransform);
    for (const auto& patch : patches) {
        const D3D11_BOX pbox{patch.offsetBytes, 0u, 0u, patch.offsetBytes + patch.sizeBytes, 1u, 1u};
        ctx->UpdateSubresource(entry.buffers.rawPlain.Get(), 0u, &pbox, patch.values, 0u, 0u);
    }
    ctx->CopyResource(entry.buffers.cbClone.Get(), entry.buffers.rawPlain.Get());

    ID3D11Buffer* result = entry.buffers.cbClone.Get();
    outWindowConsts = allocBytes / 16u;
    cache.emplace(key, std::move(entry));
    return result;
}

ID3D11Buffer* AcquireZeroedCb4WindowClone(
    ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Buffer* nativeBuf,
    uint32_t firstConst, uint32_t numConsts, bool suppressSsao, bool suppressFog,
    uint32_t& outWindowConsts) {
    outWindowConsts = 0u;
    if (!device || !ctx || !nativeBuf) return nullptr;
    const uint8_t profileMask = static_cast<uint8_t>((suppressSsao ? 1u : 0u) | (suppressFog ? 2u : 0u));
    if (profileMask == 0u) return nullptr;

    D3D11_BUFFER_DESC desc{};
    nativeBuf->GetDesc(&desc);
    const CbCopyBox box = ComputeCbWindowBox(desc.ByteWidth, firstConst, numConsts);
    if (!box.valid) return nullptr;

    uint64_t epoch = 0u;
    {
        std::lock_guard<std::mutex> lock(g_mutationMutex);
        epoch = g_cbMutations.EpochOf(reinterpret_cast<uintptr_t>(nativeBuf));
    }

    const CbCloneCacheKey key{
        reinterpret_cast<uintptr_t>(nativeBuf),
        epoch,
        firstConst,
        box.windowBytes / 16u,
        profileMask,
    };

    auto& cache = g_rt.cb4Cache;
    auto it = cache.find(key);
    if (it != cache.end() && it->second.buffers.cbClone) {
        it->second.lastUsedOrder = ++g_rt.cbUseOrder;
        outWindowConsts = it->second.allocBytes / 16u;
        return it->second.buffers.cbClone.Get();
    }

    if (cache.size() >= kMaxCachedCbClones) {
        auto oldest = cache.begin();
        for (auto iter = cache.begin(); iter != cache.end(); ++iter) {
            if (iter->second.lastUsedOrder < oldest->second.lastUsedOrder) {
                oldest = iter;
            }
        }
        ReturnCbPairToPool(oldest->second.allocBytes, std::move(oldest->second.buffers));
        cache.erase(oldest);
    }

    const uint32_t allocBytes = AlignCbWindowBytes256(box.windowBytes);
    if (allocBytes == 0u) return nullptr;

    CachedCbClone entry{};
    entry.windowBytes = box.windowBytes;
    entry.allocBytes = allocBytes;
    entry.lastUsedOrder = ++g_rt.cbUseOrder;

    auto poolIt = g_rt.cbBufferPool.find(allocBytes);
    if (poolIt != g_rt.cbBufferPool.end() && !poolIt->second.empty()) {
        entry.buffers = std::move(poolIt->second.back());
        poolIt->second.pop_back();
    } else {
        RenderPrivateTextureScope privateScope;
        std::vector<uint8_t> zeroInit(allocBytes, 0u);
        D3D11_SUBRESOURCE_DATA initData{zeroInit.data(), 0u, 0u};
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = allocBytes;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = 0u;
        if (FAILED(device->CreateBuffer(&bd, &initData, &entry.buffers.rawPlain))) return nullptr;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(device->CreateBuffer(&bd, &initData, &entry.buffers.cbClone))) return nullptr;
    }

    const D3D11_BOX srcBox{box.leftByte, 0u, 0u, box.rightByte, 1u, 1u};
    ctx->CopySubresourceRegion(entry.buffers.rawPlain.Get(), 0u, 0u, 0u, 0u, nativeBuf, 0u, &srcBox);
    if (allocBytes > box.windowBytes) {
        alignas(16) static const uint8_t kZeroTail[kD3d11Cb1AlignmentBytes]{};
        const D3D11_BOX tailBox{box.windowBytes, 0u, 0u, allocBytes, 1u, 1u};
        ctx->UpdateSubresource(entry.buffers.rawPlain.Get(), 0u, &tailBox, kZeroTail, 0u, 0u);
    }

    const std::vector<CbRowPatch> patches =
        BuildSelectiveCb4Patches(box.windowBytes, suppressSsao, suppressFog);
    for (const auto& patch : patches) {
        const D3D11_BOX pbox{patch.offsetBytes, 0u, 0u, patch.offsetBytes + patch.sizeBytes, 1u, 1u};
        ctx->UpdateSubresource(entry.buffers.rawPlain.Get(), 0u, &pbox, patch.values, 0u, 0u);
    }
    ctx->CopyResource(entry.buffers.cbClone.Get(), entry.buffers.rawPlain.Get());

    ID3D11Buffer* result = entry.buffers.cbClone.Get();
    outWindowConsts = allocBytes / 16u;
    cache.emplace(key, std::move(entry));
    return result;
}

void QueryConstantBufferWindow(ID3D11DeviceContext* ctx, UINT slot, ComPtr<ID3D11Buffer>& outBuf,
                               UINT& outFirst, UINT& outNum) {
    outBuf.Reset();
    outFirst = 0u;
    outNum = 0u;
    ComPtr<ID3D11DeviceContext1> ctx1;
    if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1)))) {
        ID3D11Buffer* b = nullptr;
        ctx1->PSGetConstantBuffers1(slot, 1u, &b, &outFirst, &outNum);
        outBuf.Attach(b);
        return;
    }
    ctx->PSGetConstantBuffers(slot, 1u, &outBuf);
    if (outBuf) {
        D3D11_BUFFER_DESC bd{};
        outBuf->GetDesc(&bd);
        outNum = bd.ByteWidth / 16u;
    }
}

void BindConstantBufferWindow(ID3D11DeviceContext* ctx, UINT slot, ID3D11Buffer* buf,
                              UINT firstConst, UINT numConsts) {
    // Classic PSSetConstantBuffers handles offset-0 binds (and nullptr) without D3D11.1's
    // 16-constant alignment restriction on pNumConstants, which otherwise silently drops binds
    // on CS2's 1990/1992/2014-constant cb3 and 36/41-constant cb4 buffers (#426 Catch #2).
    if (!buf || firstConst == 0u) {
        ctx->PSSetConstantBuffers(slot, 1u, &buf);
        return;
    }
    ComPtr<ID3D11DeviceContext1> ctx1;
    if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1)))) {
        const UINT alignedFirst = firstConst & ~(kD3d11Cb1AlignmentConsts - 1u);
        const UINT alignedNum =
            AlignCb1NumConstants(numConsts > 0u ? numConsts : kD3d11Cb1MaxConsts);
        ctx1->PSSetConstantBuffers1(slot, 1u, &buf, &alignedFirst, &alignedNum);
        return;
    }
    ctx->PSSetConstantBuffers(slot, 1u, &buf);
}

void SetLayer0TakeoverLocked(const RtSuppressionConfig& config) {
    if (config.enabled && !g_layer0.takeoverActive) {
        g_layer0.savedBakedShadows = ::Filmmaker::BakedShadowFx_Enabled();
        g_layer0.savedDynamicShadows = ::Filmmaker::DynamicShadowFx_Enabled();
        g_layer0.savedEngineLights = ::Filmmaker::LightFx_SceneLightsEnabled();
        g_layer0.savedSunVisible = ::Filmmaker::SunFx_Visible();
        g_layer0.takeoverActive = true;

        MvmDebugLog_LinefAlways(
            "rt.suppression.layer0",
            "takeover=1 savedBaked=%d savedDyn=%d savedLights=%d savedSun=%d",
            g_layer0.savedBakedShadows ? 1 : 0, g_layer0.savedDynamicShadows ? 1 : 0,
            g_layer0.savedEngineLights ? 1 : 0, g_layer0.savedSunVisible ? 1 : 0);
    }

    if (config.enabled) {
        g_layer0.activeConfig = config;
        const Layer0TakeoverPolicy pol = ComputeLayer0TakeoverPolicy(config);

        // Per-feature Layer 0 switches (#327 §2 / v18b): hot-switching Full <-> Hybrid <-> Eevee
        // cleanly restores any native CS2 feature whose RT replacement bit turned off, and NEVER
        // disables LightFx_SetSceneLightsEnabled or BakedShadowFx while native CS2 sun is active!
        ::Filmmaker::LightFx_SetEnvironmentSunSuppressed(pol.suppressEnvSun);
        ::Filmmaker::DynamicShadowFx_SetEnabled(
            pol.disableDynamicShadows ? false : g_layer0.savedDynamicShadows);
        ::Filmmaker::BakedShadowFx_SetEnabled(
            pol.disableBakedShadows ? false : g_layer0.savedBakedShadows);
        ::Filmmaker::LightFx_SetSceneLightsEnabled(
            pol.disableAllSceneLights ? false : g_layer0.savedEngineLights);
        ::Filmmaker::SunFx_SetVisible(
            pol.hideSunDisc ? false : g_layer0.savedSunVisible);

        if (pol.hideClouds) {
            ::Filmmaker::CloudFx_SetEnvironmentHidden(true);
            g_layer0.cloudsOwned = true;
        } else if (g_layer0.cloudsOwned) {
            ::Filmmaker::CloudFx_SetEnvironmentHidden(false);
            g_layer0.cloudsOwned = false;
        }

        ApplyFrostSuppression(pol.suppressFrost);

        if (pol.suppressFogEntities) {
            SuppressAllFogEntities();
        } else if (g_layer0.fogSuppressed) {
            RestoreAllFogEntities();
        }

        if (pol.suppressFakeEmissives) {
            SuppressFakeEmissiveMaterials();
        } else if (!g_layer0.emissiveSnaps.empty()) {
            RestoreFakeEmissiveMaterials();
        }

        g_layer0.lastRescanMs = GetTickCount64();
        return;
    }

    // Full clean restore when disabled
    g_layer0.activeConfig = RtSuppressionConfig{};
    if (g_layer0.cloudsOwned) {
        ::Filmmaker::CloudFx_SetEnvironmentHidden(false);
        g_layer0.cloudsOwned = false;
    }
    ApplyFrostSuppression(false);
    RestoreAllFogEntities();
    RestoreFakeEmissiveMaterials();

    if (g_layer0.takeoverActive) {
        ::Filmmaker::LightFx_SetEnvironmentSunSuppressed(false);
        ::Filmmaker::BakedShadowFx_SetEnabled(g_layer0.savedBakedShadows);
        ::Filmmaker::DynamicShadowFx_SetEnabled(g_layer0.savedDynamicShadows);
        ::Filmmaker::LightFx_SetSceneLightsEnabled(g_layer0.savedEngineLights);
        ::Filmmaker::SunFx_SetVisible(g_layer0.savedSunVisible);
        g_layer0.takeoverActive = false;

        MvmDebugLog_LinefAlways(
            "rt.suppression.layer0",
            "takeover=0 restoredBaked=%d restoredDyn=%d restoredLights=%d restoredSun=%d",
            g_layer0.savedBakedShadows ? 1 : 0, g_layer0.savedDynamicShadows ? 1 : 0,
            g_layer0.savedEngineLights ? 1 : 0, g_layer0.savedSunVisible ? 1 : 0);
    }
}

} // namespace

// ============================================================================
// Zero-Heap-Allocation Per-Draw Scratch Storage
// ============================================================================
struct DrawSuppressionScope::Impl {
    bool inUse = false;
    bool srvsBound = false;
    bool cb2Replaced = false;
    bool cb3Replaced = false;
    bool cb4Replaced = false;
    bool cb11Replaced = false;
    bool cb12Replaced = false;
    bool glassOmReplaced = false;

    RenderPixelResourceBindings srvBindings{};

    ComPtr<ID3D11Buffer> prevCb2;
    UINT prevCb2First = 0u, prevCb2Num = 0u;

    ComPtr<ID3D11Buffer> prevCb3;
    UINT prevCb3First = 0u, prevCb3Num = 0u;

    ComPtr<ID3D11Buffer> prevCb4;
    UINT prevCb4First = 0u, prevCb4Num = 0u;

    ComPtr<ID3D11Buffer> prevCb11;
    ComPtr<ID3D11Buffer> prevCb12;

    // Saved OM & optional glass PS state for frontmost GlassGBuffer capture
    bool glassPsReplaced = false;
    ComPtr<ID3D11PixelShader> prevGlassPs;
    std::array<ComPtr<ID3D11RenderTargetView>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> prevRtvs{};
    ComPtr<ID3D11DepthStencilView> prevDsv;
    ComPtr<ID3D11DepthStencilState> prevDss;
    UINT prevStencilRef = 0u;
    ComPtr<ID3D11BlendState> prevBlend;
    float prevBlendFactor[4] = {};
    UINT prevSampleMask = 0xFFFFFFFFu;

    void Reset() {
        srvsBound = false;
        cb2Replaced = cb3Replaced = cb4Replaced = cb11Replaced = cb12Replaced = false;
        glassOmReplaced = false;
        glassPsReplaced = false;
        prevGlassPs.Reset();
        prevCb2.Reset();
        prevCb3.Reset();
        prevCb4.Reset();
        prevCb11.Reset();
        prevCb12.Reset();
        for (auto& rtv : prevRtvs) rtv.Reset();
        prevDsv.Reset();
        prevDss.Reset();
        prevBlend.Reset();
        prevStencilRef = 0u;
        prevSampleMask = 0xFFFFFFFFu;
        inUse = false;
    }
};

DrawSuppressionScope::Impl* DrawSuppressionScope::AcquireScratch() {
    constexpr size_t kScopeStackDepth = 4u;
    thread_local DrawSuppressionScope::Impl scopePool[kScopeStackDepth]{};
    for (auto& slot : scopePool) {
        if (!slot.inUse) {
            slot.inUse = true;
            return &slot;
        }
    }
    return nullptr;
}

// ============================================================================
// Public Layer 0 Implementation (Main Thread)
// ============================================================================
void SetLayer0Takeover(const RtSuppressionConfig& config) {
    std::lock_guard<std::mutex> lock(g_layer0Mutex);
    SetLayer0TakeoverLocked(config);
}

void SetLayer0Takeover(bool enabled, bool suppressFrost, bool hideClouds) {
    SetLayer0Takeover(MakeFullSuppressionConfig(enabled, suppressFrost, hideClouds));
}

void RunLayer0MainThreadFrame(const RtSuppressionConfig& config) {
    std::lock_guard<std::mutex> lock(g_layer0Mutex);
    if (!config.enabled) {
        if (g_layer0.takeoverActive || g_layer0.fogSuppressed || !g_layer0.emissiveSnaps.empty() ||
            g_rtFrostSuppressed.load(std::memory_order_relaxed)) {
            SetLayer0TakeoverLocked(RtSuppressionConfig{});
        }
        return;
    }

    if (!g_layer0.takeoverActive || g_layer0.activeConfig != config) {
        SetLayer0TakeoverLocked(config);
        return;
    }

    // Periodic rescan catches late-spawned fog controllers and late-loaded fake-emissive materials.
    const ULONGLONG now = GetTickCount64();
    if (now - g_layer0.lastRescanMs >= 1000u) {
        g_layer0.lastRescanMs = now;
        const Layer0TakeoverPolicy pol = ComputeLayer0TakeoverPolicy(config);
        if (pol.suppressFogEntities) {
            SuppressAllFogEntities();
        }
        if (pol.suppressFakeEmissives) {
            SuppressFakeEmissiveMaterials();
        }
    }
}

void RunLayer0MainThreadFrame(bool active, bool suppressFrost, bool hideClouds) {
    RunLayer0MainThreadFrame(MakeFullSuppressionConfig(active, suppressFrost, hideClouds));
}

void OnLayer0LevelInit() {
    std::lock_guard<std::mutex> lock(g_layer0Mutex);
    // Discard pointers belonging to the unloaded map without dereferencing freed memory.
    g_layer0.gfSnaps.clear();
    g_layer0.cfSnaps.clear();
    g_layer0.emissiveSnaps.clear();
    g_layer0.fogSuppressed = false;
    g_layer0.lastRescanMs = 0u;
    if (g_layer0.takeoverActive) {
        SetLayer0TakeoverLocked(RtSuppressionConfig{});
    }
}

bool IsLayer0TakeoverActive() {
    std::lock_guard<std::mutex> lock(g_layer0Mutex);
    return g_layer0.takeoverActive;
}

Layer0Status GetLayer0Status() {
    std::lock_guard<std::mutex> lock(g_layer0Mutex);
    Layer0Status s{};
    s.takeoverActive = g_layer0.takeoverActive;
    s.fogSuppressed = g_layer0.fogSuppressed;
    s.frostSuppressed = g_rtFrostSuppressed.load(std::memory_order_relaxed);
    s.gradientFogCount = static_cast<int>(g_layer0.gfSnaps.size());
    s.cubemapFogCount = static_cast<int>(g_layer0.cfSnaps.size());
    s.fakeEmissiveCount = static_cast<int>(g_layer0.emissiveSnaps.size());
    return s;
}

// ============================================================================
// Public Layer 1/2 Registration & Mutation Tracking (Render Thread)
// ============================================================================
void NotePixelShaderCreated(ID3D11PixelShader* ps, const void* bytecode, size_t bytes) {
    if (!ps || !bytecode || bytes < 32u) return;
    SuppressionAbiInfo info{};
    AnalyzePixelShaderAbi(bytecode, bytes, &info);
    // Synchronous Frame-0 tagging: ZERO cold-start derivation leak window!
    ps->SetPrivateData(kRtSuppressionAbiTag, sizeof(info), &info);

    char name[128]{};
    ReadDebugName(ps, name, sizeof(name));
    if (name[0] != '\0') {
        const uint8_t bkind = static_cast<uint8_t>(ClassifyBoundaryShader(name));
        ps->SetPrivateData(kRtBoundaryKindTag, sizeof(bkind), &bkind);
        const uint32_t fam = ClassifyShaderFamily(nullptr, name);
        ps->SetPrivateData(kRtShaderFamilyTag, sizeof(fam), &fam);
    }
}

bool GetPixelShaderAbi(ID3D11PixelShader* ps, SuppressionAbiInfo& outInfo) {
    outInfo = SuppressionAbiInfo{};
    if (!ps) return false;
    UINT sz = sizeof(outInfo);
    return SUCCEEDED(ps->GetPrivateData(kRtSuppressionAbiTag, &sz, &outInfo)) && sz == sizeof(outInfo);
}

void NoteVertexShaderCreated(ID3D11VertexShader* vs, const char* debugName) {
    if (!vs) return;
    const uint32_t fam = ClassifyShaderFamily(debugName, nullptr);
    vs->SetPrivateData(kRtShaderFamilyTag, sizeof(fam), &fam);
}

void NoteBufferMutation(ID3D11Resource* resource) {
    if (!resource || !g_suppressionEnabledAtomic.load(std::memory_order_relaxed)) return;
    D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    resource->GetType(&dim);
    if (dim != D3D11_RESOURCE_DIMENSION_BUFFER) return;
    ComPtr<ID3D11Buffer> buf;
    if (FAILED(resource->QueryInterface(IID_PPV_ARGS(&buf))) || !buf) return;
    D3D11_BUFFER_DESC bd{};
    buf->GetDesc(&bd);
    if ((bd.BindFlags & D3D11_BIND_CONSTANT_BUFFER) == 0u) return;

    std::lock_guard<std::mutex> lock(g_mutationMutex);
    g_cbMutations.NoteMutation(reinterpret_cast<uintptr_t>(buf.Get()));
}

void NoteBufferDestroyed(ID3D11Resource* resource) {
    if (!resource) return;
    // Bump monotonic epoch (instead of resetting to 0) so pointer-address reuse within
    // the same frame can never collide with an earlier cached CB clone (ABA-safe).
    std::lock_guard<std::mutex> lock(g_mutationMutex);
    g_cbMutations.NoteMutation(reinterpret_cast<uintptr_t>(resource));
}

// ============================================================================
// Public Stage A-F Frame Boundary Orchestration & GlassGBuffer Management
// ============================================================================
void BeginFrame(ID3D11Device* device, ID3D11DeviceContext* ctx, const RtSuppressionConfig& config,
                uint32_t renderWidth, uint32_t renderHeight, bool reversedDepth) {
    g_suppressionEnabledAtomic.store(config.enabled, std::memory_order_relaxed);
    g_rt.boundary.BeginPresent(config, reversedDepth);
    g_rt.glassClearedThisFrame = false;
    g_rt.glassViews.hasGlassDrawsThisFrame = false;

    if (!config.enabled || !device) return;
    if (!EnsureNullResources(device)) {
        g_suppressionEnabledAtomic.store(false, std::memory_order_relaxed);
        g_rt.boundary.enabled = false;
        g_rt.boundary.config.enabled = false;
        return;
    }
    if (config.captureGlass && renderWidth > 0u && renderHeight > 0u) {
        EnsureGlassGBuffer(device, renderWidth, renderHeight, reversedDepth);
    }
    (void)ctx;
}

void BeginFrame(ID3D11Device* device, ID3D11DeviceContext* ctx, bool enabled,
                uint32_t renderWidth, uint32_t renderHeight, bool reversedDepth) {
    BeginFrame(device, ctx, MakeFullSuppressionConfig(enabled), renderWidth, renderHeight, reversedDepth);
}

bool IsNativePostCompressedHdr() {
    return g_nativePostCompressedHdr.load(std::memory_order_relaxed);
}

const RtSuppressionConfig& GetActiveSuppressionConfig() {
    return g_rt.boundary.config;
}

void SetGlassCapturePixelShader(ID3D11PixelShader* glassCapturePs) {
    g_rt.glassCapturePsOverride = glassCapturePs;
}

bool ClearGlassGBuffer(ID3D11DeviceContext* ctx, ID3D11Texture2D* opaqueDepthSeed) {
    if (!ctx || !g_rt.glassDepthDsv || !g_rt.glassNormalRoughRtv ||
        !g_rt.glassTintOpacityRtv || !g_rt.glassMotionRtv) {
        return false;
    }
    bool seededFromOpaque = false;
    // On MSAA or D24_UNORM_S8_UINT frames, callers pass RtGBuffer's resolved 1x R32_FLOAT
    // depth here so behind-wall glass is hardware Early-Z culled cleanly.
    if (opaqueDepthSeed && g_rt.glassDepthTex) {
        D3D11_TEXTURE2D_DESC src{}, dst{};
        opaqueDepthSeed->GetDesc(&src);
        g_rt.glassDepthTex->GetDesc(&dst);
        if (src.Width == dst.Width && src.Height == dst.Height &&
            src.SampleDesc.Count == 1u && src.ArraySize == 1u &&
            (src.Format == DXGI_FORMAT_R32_TYPELESS || src.Format == DXGI_FORMAT_D32_FLOAT ||
             src.Format == DXGI_FORMAT_R32_FLOAT)) {
            ctx->CopyResource(g_rt.glassDepthTex.Get(), opaqueDepthSeed);
            seededFromOpaque = true;
        }
    }
    if (!seededFromOpaque) {
        const GlassDepthPolicy pol = ComputeGlassDepthPolicy(g_rt.boundary.reversedDepth);
        ctx->ClearDepthStencilView(g_rt.glassDepthDsv.Get(), D3D11_CLEAR_DEPTH, pol.clearDepth, 0u);
    }
    const float zero4[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    ctx->ClearRenderTargetView(g_rt.glassTintOpacityRtv.Get(), zero4);
    ctx->ClearRenderTargetView(g_rt.glassNormalRoughRtv.Get(), zero4);
    ctx->ClearRenderTargetView(g_rt.glassMotionRtv.Get(), zero4);
    g_rt.glassClearedThisFrame = true;
    g_rt.glassViews.hasGlassDrawsThisFrame = false;
    return true;
}

bool PublishGlassDepthForSyncB(ID3D11DeviceContext* ctx) {
    if (!ctx || !g_rt.glassDepthTex || !g_rt.glassDepthSharedTex) {
        return false;
    }
    if (!g_rt.glassClearedThisFrame) {
        return false;
    }
    // Legal D3D11 CopyResource between matching 1x R32_TYPELESS and R32_FLOAT SHARED_NTHANDLE.
    ctx->CopyResource(g_rt.glassDepthSharedTex.Get(), g_rt.glassDepthTex.Get());
    return true;
}

const GlassGBufferViews& GetGlassGBufferViews() {
    return g_rt.glassViews;
}

void MarkTranslucentsBegan() {
    g_rt.boundary.translucentsBegan = true;
}

bool OnBeforeMaybeDrawSmoke(ID3D11DeviceContext* ctx) {
    if (!g_suppressionEnabledAtomic.load(std::memory_order_relaxed)) return false;
    if (ctx) {
        PixelStateLayer::Flush(PixelStateLayer::End::Targets);
    }
    return g_rt.boundary.OnBeforeMaybeDrawSmoke();
}

void MarkSyncAComplete(ID3D11DeviceContext* ctx) {
    g_rt.boundary.MarkSyncAComplete();
    if (ctx && g_rt.boundary.enabled && g_rt.boundary.config.captureGlass &&
        !g_rt.glassClearedThisFrame) {
        ClearGlassGBuffer(ctx);
    }
}

bool OnPixelShaderBound(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps) {
    if (!g_suppressionEnabledAtomic.load(std::memory_order_relaxed) || !ps) return false;
    const BoundaryShaderKind kind = GetOrClassifyBoundaryKind(ps);
    if (kind == BoundaryShaderKind::None) return false;

    if (kind == BoundaryShaderKind::Tonemap) {
        SuppressionAbiInfo ppAbi{};
        if (GetPixelShaderAbi(ps, ppAbi)) {
            g_rt.postCompressedHdrFromTonemap = true;
            g_nativePostCompressedHdr.store((ppAbi.flags & kAbiCompressedHdr) != 0u,
                                            std::memory_order_relaxed);
        }
    }

    const bool triggerSyncB = g_rt.boundary.OnBoundaryPixelShaderBound(kind);
    if (triggerSyncB || IsHardUiOrOverlayBoundary(kind)) {
        if (ctx) {
            PixelStateLayer::Flush(PixelStateLayer::End::Shader);
        }
    }
    return triggerSyncB;
}

void MarkSyncBComplete() {
    g_rt.boundary.MarkSyncBComplete();
}

void OnBeforeUi(ID3D11DeviceContext* ctx) {
    if (ctx) {
        PixelStateLayer::Flush(PixelStateLayer::End::Present);
    }
    g_rt.boundary.OnBeforeUi();
}

void EndPresent(ID3D11DeviceContext* ctx) {
    if (ctx) {
        PixelStateLayer::Flush(PixelStateLayer::End::Present);
    }
    g_rt.boundary.EndPresent();
    // Recycle GPU buffers into cbBufferPool; clear ONLY per-frame lookup maps (zero CreateBuffer churn).
    RecycleActiveCbCachesToPool();
    {
        std::lock_guard<std::mutex> lock(g_mutationMutex);
        g_cbMutations.Clear();
    }
}

const FrameBoundaryState& GetBoundaryState() {
    return g_rt.boundary;
}

void OnResize(uint32_t newWidth, uint32_t newHeight) {
    // Guardrail #1: recreate ONLY resolution-dependent GlassGBuffer; keep device singletons intact.
    ReleaseGlassGBuffer();
    if (g_rt.device && newWidth > 0u && newHeight > 0u &&
        g_suppressionEnabledAtomic.load(std::memory_order_relaxed) &&
        g_rt.boundary.config.captureGlass) {
        EnsureGlassGBuffer(g_rt.device.Get(), newWidth, newHeight, g_rt.boundary.reversedDepth);
    }
}

void Shutdown() {
    // Guardrail #5: full GPU resource & handle teardown on render thread.
    g_suppressionEnabledAtomic.store(false, std::memory_order_relaxed);
    g_rt.boundary.EndPresent();
    g_rt.boundary.enabled = false;
    ReleaseAllGpuResources();
    {
        std::lock_guard<std::mutex> lock(g_mutationMutex);
        g_cbMutations.Clear();
    }
}

// ============================================================================
// RAII Per-Draw Suppression & Frontmost Glass Capture Scope
// ============================================================================
DrawSuppressionScope::DrawSuppressionScope(ID3D11DeviceContext* ctx, bool enabled) {
    // Zero idle cost when disabled or outside active pre-tonemap world window.
    if (!enabled || !ctx || !g_suppressionEnabledAtomic.load(std::memory_order_relaxed)) {
        return;
    }
    if (!g_rt.boundary.enabled || g_rt.boundary.beforeUiFiredThisPresent) {
        return;
    }

    // Immediate context only (deferred contexts are instrumented separately; never corrupt them).
    if (ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        return;
    }

    ComPtr<ID3D11PixelShader> ps;
    ctx->PSGetShader(&ps, nullptr, nullptr);
    if (!ps) return;

    const BoundaryShaderKind bkind = GetOrClassifyBoundaryKind(ps.Get());
    if (bkind == BoundaryShaderKind::Tonemap &&
        g_rt.boundary.stage == RenderStage::StageE_SyncB_Tonemap) {
        m_result.route = DrawRoute::TonemapReplaceBoundary;
        m_result.skipNativeDraw = g_rt.boundary.config.replaceTonemap;
        if (m_result.skipNativeDraw) {
            ++g_rt.boundary.skippedDraws;
        }
        return;
    }
    if (IsHardUiOrOverlayBoundary(bkind) || !g_rt.boundary.IsSuppressionAllowed()) {
        ++g_rt.boundary.uiExcludedDraws;
        return;
    }

    // Query viewport
    D3D11_VIEWPORT vp{};
    UINT vpCount = 1u;
    ctx->RSGetViewports(&vpCount, &vp);
    if (vpCount == 0u) return;

    // Query bound color RTVs & blend state
    ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, nullptr);
    ComPtr<ID3D11BlendState> blend;
    ctx->OMGetBlendState(&blend, nullptr, nullptr);
    D3D11_BLEND_DESC blendDesc{};
    if (blend) blend->GetDesc(&blendDesc);

    bool hasColor = false;
    UINT activeRtvCount = 0u;
    for (UINT i = 0u; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
        if (rtvs[i]) {
            ++activeRtvCount;
            const auto& rt = blendDesc.RenderTarget[blendDesc.IndependentBlendEnable ? i : 0u];
            if (!blend || rt.RenderTargetWriteMask != 0u) {
                hasColor = true;
            }
            rtvs[i]->Release();
        }
    }

    const auto& rt0 = blendDesc.RenderTarget[0];
    const bool isBlendEnabled = blend && rt0.BlendEnable != FALSE;
    const bool isAdditive = isBlendEnabled &&
                            rt0.DestBlend == D3D11_BLEND_ONE &&
                            (rt0.SrcBlend == D3D11_BLEND_ONE || rt0.SrcBlend == D3D11_BLEND_SRC_ALPHA);

    ComPtr<ID3D11VertexShader> vs;
    ctx->VSGetShader(&vs, nullptr, nullptr);

    ComPtr<ID3D11GeometryShader> gs;
    ComPtr<ID3D11HullShader> hs;
    ComPtr<ID3D11DomainShader> ds;
    ctx->GSGetShader(&gs, nullptr, nullptr);
    ctx->HSGetShader(&hs, nullptr, nullptr);
    ctx->DSGetShader(&ds, nullptr, nullptr);

    DrawClassificationInput in{};
    GetPixelShaderAbi(ps.Get(), in.abi);
    in.boundaryKind = bkind;
    in.shaderFamily = GetOrClassifyShaderFamily(vs.Get(), ps.Get());
    in.viewport = ClassifyViewport(vp.Width, vp.Height, vp.MinDepth, vp.MaxDepth);
    in.hasColorTarget = hasColor;
    in.isBlendEnabled = isBlendEnabled;
    in.isAdditiveBlend = isAdditive;
    in.hasExtraStages = (gs || hs || ds);
    in.isMboitTarget = (activeRtvCount >= 2u && isBlendEnabled);
    if ((in.shaderFamily & kFamilyEffects) != 0u && vp.MinDepth >= 0.95f - 1e-5f) {
        in.samplesSkyEffectCube = SamplesLargeSkyEffectCube(ctx, vp);
    }

    m_result = ClassifyDraw(in, g_rt.boundary);
    if (m_result.route == DrawRoute::Passthrough) {
        return;
    }
    if (m_result.skipNativeDraw) {
        ++g_rt.boundary.skippedDraws;
        return;
    }

    if (m_result.route == DrawRoute::OpaqueSuppressAndGBuffer) {
        g_rt.boundary.OnOpaqueColorDraw();
        ++g_rt.boundary.opaqueSuppressedDraws;
        // Early Frame-0 compressed-HDR hint from opaque lit shaders before first post_process.vfx_ps bind.
        if (!g_rt.postCompressedHdrFromTonemap &&
            (in.abi.flags & kAbiCb3Lighting) != 0u &&
            (in.abi.flags & kAbiCompressedHdr) != 0u) {
            g_nativePostCompressedHdr.store(true, std::memory_order_relaxed);
        }
    } else if (m_result.route == DrawRoute::DecalSuppressAlbedo) {
        ++g_rt.boundary.decalSuppressedDraws;
    } else if (m_result.route == DrawRoute::SmokeRelight) {
        ++g_rt.boundary.smokeRelitDraws;
    }

    RtSuppressionConfig cfg = g_rt.boundary.config;
    if (m_result.keepNativeReflections) cfg.suppressSpec = false;
    const bool hasCb4 = (in.abi.cb4Count >= 2u) || ((in.abi.flags & kAbiValidProgram) == 0u);
    const bool doCb4Ssao = m_result.suppressSsaoInputs && cfg.suppressGi && hasCb4;
    const bool doCb4Fog = m_result.suppressFogInputs && cfg.suppressFog &&
                          ((in.abi.flags & kAbiFogRead) != 0u);
    const bool doSrvCubemapFog = m_result.suppressFogInputs && cfg.suppressFog &&
                                 IsCubemapFogSlot(kSuppressionCubemapFogSlot, in.abi) &&
                                 in.abi.cubeSlots.Test(kSuppressionCubemapFogSlot);
    if (!m_result.suppressLightingInputs && !doCb4Ssao && !doCb4Fog &&
        !doSrvCubemapFog && !m_result.redirectToGlassGBuffer) {
        return;
    }

    ComPtr<ID3D11Device> device;
    ctx->GetDevice(&device);
    if (!device || !EnsureNullResources(device.Get())) {
        return;
    }

    Impl* impl = AcquireScratch();
    if (!impl) return;
    m_impl = impl;
    m_ctx = ctx;

    // ------------------------------------------------------------------------
    // Selective Layer 2 SRV & CB Neutralization (#327 §2 Doorway-Shadow Invariant)
    //   - suppressSun:         t1, t3 (with GI), probeOcclusionSlot, cb2, cb3[0..3,21,1177..1182,1945..1947,1953]
    //   - suppressLocalLights: lightSlot, clusterMaskSlot, cb3[6,19,22..23]
    //   - suppressGi:          t2, probeSlot, probeCandidateSlots, cb3[7..9,18], cb4[1.x] SSAO
    //   - suppressSpec:        non-fog cubeSlots, cubeArraySlots (t10), cb3[20,25..33]
    //   - suppressFog:         cubemap fog t12, cb4[0.z,25.w,33.w], cb12
    // ------------------------------------------------------------------------
    if (m_result.suppressLightingInputs || doSrvCubemapFog) {
        UINT slots[64]{};
        ID3D11ShaderResourceView* views[64]{};
        unsigned count = 0u;
        auto pushSrv = [&](UINT slot, ID3D11ShaderResourceView* view) {
            if (view && slot < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT && count < 64u) {
                slots[count] = slot;
                views[count] = view;
                ++count;
            }
        };

        if (m_result.suppressLightingInputs) {
            // Baked lightmap Texture2DArray slots t1..t3:
            //   t1 = baked direct (ONLY when suppressSun — kept in Eevee!)
            //   t2 = baked irradiance (when suppressGi — zeroed in Eevee & Full RT!)
            //   t3 = geometric bent-normal (kept whenever t1 is kept so Eevee direct lightmap isn't flattened!)
            if (cfg.suppressSun && (in.abi.lightmapArrayMask & 1u) != 0u) {
                pushSrv(1u, g_rt.nullBlackTex2DArraySrv.Get());
            }
            if (cfg.suppressGi && (in.abi.lightmapArrayMask & 2u) != 0u) {
                pushSrv(2u, g_rt.nullBlackTex2DArraySrv.Get());
            }
            if (cfg.suppressSun && cfg.suppressGi && (in.abi.lightmapArrayMask & 4u) != 0u) {
                pushSrv(3u, g_rt.nullNeutralBentNormalSrv.Get());
            }

            // Un-gated irradiance probe Texture3D (suppressGi) & sun-occlusion Texture3D (suppressSun ONLY!)
            if (cfg.suppressGi && in.abi.hasProbeSlot) {
                pushSrv(in.abi.probeSlot, g_rt.nullBlackTex3DSrv.Get());
            }
            if (cfg.suppressSun && in.abi.hasProbeOcclusionSlot) {
                pushSrv(in.abi.probeOcclusionSlot, g_rt.nullWhiteTex3DSrv.Get());
            }
            if (cfg.suppressGi && (in.abi.flags & kAbiProbeAmbiguous) != 0u) {
                in.abi.probeCandidateSlots.ForEachSet([&](uint32_t s) {
                    if ((in.abi.hasProbeSlot && s == in.abi.probeSlot) ||
                        (in.abi.hasProbeOcclusionSlot && s == in.abi.probeOcclusionSlot)) {
                        return;
                    }
                    pushSrv(s, g_rt.nullBlackTex3DSrv.Get());
                });
            }

            // TextureCubeArray (t10) reflection probes (ONLY when suppressSpec!)
            if (cfg.suppressSpec) {
                in.abi.cubeArraySlots.ForEachSet([&](uint32_t s) {
                    pushSrv(s, g_rt.nullBlackCubeArraySrv.Get());
                });
            }

            // Direct clustered light StructuredBuffer (480B) & cluster bitmask (t13) (ONLY when suppressLocalLights!)
            if (cfg.suppressLocalLights) {
                if (in.abi.hasLightSlot) {
                    pushSrv(in.abi.lightSlot, g_rt.nullLightRecordsSrv.Get());
                }
                if (in.abi.clusterMaskSlot != 0u) {
                    pushSrv(in.abi.clusterMaskSlot, g_rt.nullClusterMaskSrv.Get());
                }
            }
        }

        // TextureCube declarations across t0..t127: split t12 cubemap fog (gated on suppressFog)
        // from reflection cubes (gated on suppressSpec) so Hybrid/Fog-OFF never zeroes CS2 fog!
        in.abi.cubeSlots.ForEachSet([&](uint32_t s) {
            const bool isFogCube = IsCubemapFogSlot(s, in.abi);
            if (isFogCube ? doSrvCubemapFog : (m_result.suppressLightingInputs && cfg.suppressSpec)) {
                pushSrv(s, g_rt.nullBlackCubeSrv.Get());
            }
        });

        if (count > 0u) {
            impl->srvBindings.Bind(ctx, count, slots, views);
            impl->srvsBound = true;
        }
    }

    if (m_result.suppressLightingInputs) {
        // Neutral cb2[3600] probe table ONLY when suppressSun == true (Eevee preserves real cb2
        // probe bounds so probeOcclusionSlot keeps doorway sun shadows on dynamic actors & props!).
        if (cfg.suppressSun && (in.abi.flags & kAbiProbeBuffer) != 0u && g_rt.neutralProbeCb2) {
            QueryConstantBufferWindow(ctx, kCb2ProbeSlot, impl->prevCb2, impl->prevCb2First, impl->prevCb2Num);
            ID3D11Buffer* cb2 = g_rt.neutralProbeCb2.Get();
            BindConstantBufferWindow(ctx, kCb2ProbeSlot, cb2, 0u, kSuppressionProbeCb2Rows);
            impl->cb2Replaced = true;
        }

        // Selective cb3 via profile-keyed sub-range-safe mutation-tracked clone.
        if (cfg.Cb3ProfileMask() != 0u &&
            ((in.abi.flags & (kAbiCb3Lighting | kAbiSunDirection | kAbiSunRadiance | kAbiSmokeShader)) != 0u ||
             in.abi.hasLightSlot)) {
            QueryConstantBufferWindow(ctx, kCb3LightingSlot, impl->prevCb3, impl->prevCb3First, impl->prevCb3Num);
            if (impl->prevCb3) {
                uint32_t winConsts = 0u;
                ID3D11Buffer* clone = AcquireZeroedCb3WindowClone(
                    device.Get(), ctx, impl->prevCb3.Get(), impl->prevCb3First, impl->prevCb3Num,
                    cfg, (in.abi.flags & kAbiProbeBuffer) != 0u, winConsts);
                if (clone) {
                    BindConstantBufferWindow(ctx, kCb3LightingSlot, clone, 0u, winConsts);
                    impl->cb3Replaced = true;
                }
            }
            // Bind static zeroed b11 only when full lighting suppression is active
            if (cfg.suppressSun && cfg.suppressLocalLights && cfg.suppressGi && cfg.suppressSpec) {
                ctx->PSGetConstantBuffers(kSharedLightingSlot, 1u, &impl->prevCb11);
                ID3D11Buffer* cb11 = g_rt.staticZeroLightingCb11.Get();
                ctx->PSSetConstantBuffers(kSharedLightingSlot, 1u, &cb11);
                impl->cb11Replaced = true;
            }
        }
    }

    // Selective Layer 2 cb4 Neutralization: splits CS2 SSAO (suppressGi -> cb4[0].z, cb4[1].x)
    // from CS2 Fog (suppressFog -> cb4[25].w, cb4[33].w + b12).
    if (doCb4Ssao || doCb4Fog) {
        QueryConstantBufferWindow(ctx, kCb4ViewSlot, impl->prevCb4, impl->prevCb4First, impl->prevCb4Num);
        if (impl->prevCb4) {
            uint32_t winConsts = 0u;
            ID3D11Buffer* clone = AcquireZeroedCb4WindowClone(
                device.Get(), ctx, impl->prevCb4.Get(), impl->prevCb4First, impl->prevCb4Num,
                doCb4Ssao, doCb4Fog, winConsts);
            if (clone) {
                BindConstantBufferWindow(ctx, kCb4ViewSlot, clone, 0u, winConsts);
                impl->cb4Replaced = true;
            }
        }
        if (doCb4Fog) {
            ctx->PSGetConstantBuffers(kSharedFogSlot, 1u, &impl->prevCb12);
            ID3D11Buffer* cb12 = g_rt.staticZeroFogCb12.Get();
            ctx->PSSetConstantBuffers(kSharedFogSlot, 1u, &cb12);
            impl->cb12Replaced = true;
        }
    }

    // ------------------------------------------------------------------------
    // Hardware Z-Tested Frontmost GlassGBuffer Redirect (Suppresses Native MBOIT Write!)
    // ------------------------------------------------------------------------
    if (m_result.redirectToGlassGBuffer) {
        if (!g_rt.glassDepthDsv) {
            EnsureGlassGBuffer(device.Get(), static_cast<uint32_t>(vp.Width),
                               static_cast<uint32_t>(vp.Height), g_rt.boundary.reversedDepth);
        }
        if (g_rt.glassDepthDsv && g_rt.glassNormalRoughRtv &&
            g_rt.glassTintOpacityRtv && g_rt.glassMotionRtv) {
            if (!g_rt.glassClearedThisFrame) {
                ClearGlassGBuffer(ctx);
            }

            ID3D11RenderTargetView* savedRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
            ID3D11DepthStencilView* savedDsv = nullptr;
            ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, savedRtvs, &savedDsv);
            for (UINT i = 0u; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
                impl->prevRtvs[i].Attach(savedRtvs[i]);
            }
            impl->prevDsv.Attach(savedDsv);
            ctx->OMGetDepthStencilState(&impl->prevDss, &impl->prevStencilRef);
            ctx->OMGetBlendState(&impl->prevBlend, impl->prevBlendFactor, &impl->prevSampleMask);

            // #324 Fix 1: When glassCapturePsOverride == nullptr, bind ONLY 1 RTV
            // (glassTintOpacityRtv) + glassDepthDsv so multi-RT MBOIT csgo_glass.vfx_ps
            // can NEVER write absorbance moments b1..b4 into glassNormalRough (o1) or
            // glassMotion (o2), while preserving exact discard-carved glassDepth!
            if (g_rt.glassCapturePsOverride) {
                ID3D11RenderTargetView* glassRtvs[3] = {
                    g_rt.glassTintOpacityRtv.Get(),
                    g_rt.glassNormalRoughRtv.Get(),
                    g_rt.glassMotionRtv.Get(),
                };
                ctx->OMSetRenderTargets(3u, glassRtvs, g_rt.glassDepthDsv.Get());
                impl->prevGlassPs = ps;
                ctx->PSSetShader(g_rt.glassCapturePsOverride.Get(), nullptr, 0u);
                impl->glassPsReplaced = true;
            } else {
                ID3D11RenderTargetView* singleRtv = g_rt.glassTintOpacityRtv.Get();
                ctx->OMSetRenderTargets(1u, &singleRtv, g_rt.glassDepthDsv.Get());
            }

            ID3D11DepthStencilState* glassDss = g_rt.boundary.reversedDepth
                ? g_rt.glassDssReversed.Get()
                : g_rt.glassDssStandard.Get();
            ctx->OMSetDepthStencilState(glassDss, 0u);

            const float oneFactor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
            ctx->OMSetBlendState(g_rt.glassBlendOpaque.Get(), oneFactor, 0xFFFFFFFFu);

            impl->glassOmReplaced = true;
            g_rt.boundary.glassCapturedThisPresent = true;
            ++g_rt.boundary.glassCapturedDraws;
            g_rt.glassViews.hasGlassDrawsThisFrame = true;
        }
    }

    m_active = impl->srvsBound || impl->cb2Replaced || impl->cb3Replaced ||
               impl->cb4Replaced || impl->cb11Replaced || impl->cb12Replaced ||
               impl->glassOmReplaced;
}

DrawSuppressionScope::~DrawSuppressionScope() {
    if (!m_impl) return;
    Impl* impl = m_impl;
    if (m_ctx) {
        if (impl->glassPsReplaced) {
            m_ctx->PSSetShader(impl->prevGlassPs.Get(), nullptr, 0u);
        }
        if (impl->glassOmReplaced) {
            ID3D11RenderTargetView* restoreRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
            for (UINT i = 0u; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
                restoreRtvs[i] = impl->prevRtvs[i].Get();
            }
            m_ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,
                                      restoreRtvs, impl->prevDsv.Get());
            m_ctx->OMSetDepthStencilState(impl->prevDss.Get(), impl->prevStencilRef);
            m_ctx->OMSetBlendState(impl->prevBlend.Get(), impl->prevBlendFactor, impl->prevSampleMask);
        }
        if (impl->cb12Replaced) {
            ID3D11Buffer* b = impl->prevCb12.Get();
            m_ctx->PSSetConstantBuffers(kSharedFogSlot, 1u, &b);
        }
        if (impl->cb4Replaced) {
            BindConstantBufferWindow(m_ctx, kCb4ViewSlot, impl->prevCb4.Get(),
                                     impl->prevCb4First, impl->prevCb4Num);
        }
        if (impl->cb11Replaced) {
            ID3D11Buffer* b = impl->prevCb11.Get();
            m_ctx->PSSetConstantBuffers(kSharedLightingSlot, 1u, &b);
        }
        if (impl->cb3Replaced) {
            BindConstantBufferWindow(m_ctx, kCb3LightingSlot, impl->prevCb3.Get(),
                                     impl->prevCb3First, impl->prevCb3Num);
        }
        if (impl->cb2Replaced) {
            BindConstantBufferWindow(m_ctx, kCb2ProbeSlot, impl->prevCb2.Get(),
                                     impl->prevCb2First, impl->prevCb2Num);
        }
        if (impl->srvsBound) {
            impl->srvBindings.Restore(m_ctx);
        }
    }
    impl->Reset();
    m_impl = nullptr;
    m_ctx = nullptr;
    m_active = false;
}

} // namespace Filmmaker::RtLighting
